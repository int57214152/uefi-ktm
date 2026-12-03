/** @file
  Publish the FAT initrd from a Mu-Silicium FDT handoff as a read-only block device.

  SPDX-License-Identifier: BSD-2-Clause
**/

#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/FdtLib.h>
#include <Library/HobLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/MemoryMapHelperLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Protocol/BlockIo.h>
#include <Protocol/DevicePath.h>
#include "KtmInitrdPolicy.h"

// KTM board-only adapter of the pinned shared RAMdisk driver. Do not trust
// an incoming pointer until both factory region and current EFI ownership agree.
STATIC EFI_MEMORY_REGION_DESCRIPTOR mKernel;
STATIC UINT64 mMap[4096];

// ABL concatenates vendor fragments, generic ramdisk and sometimes bootconfig.
// Locate only our explicit envelope, not an arbitrary FAT-looking signature.
STATIC EFI_STATUS LocatePayload (UINT64 Start, UINTN Size, UINT64 *Payload, UINTN *Length, UINT32 *Crc) {
  UINT8 *Base = (VOID *)(UINTN)Start, *Candidate;
  UINT8 Header[KTM_RD_HEADER_SIZE];
  UINTN Offset = 0, At, Bytes, Found = 0;
  UINT32 Expected, Actual, HeaderCrc;
  EFI_STATUS Status;
  if (Size < KTM_RD_HEADER_SIZE) { return EFI_NOT_FOUND; }
  while (Offset <= Size - KTM_RD_HEADER_SIZE) {
    Candidate = ScanMem8 (Base + Offset, Size - KTM_RD_HEADER_SIZE - Offset + 1, 'U');
    if (Candidate == NULL) { break; }
    At = (UINTN)(Candidate - Base); Offset = At + 1;
    if (CompareMem (Candidate, mKtmRdMagic, sizeof (mKtmRdMagic)) != 0) { continue; }
    if (!KtmEnvelopeFields (Candidate, Size - At, &Bytes, &Expected)) { return EFI_COMPROMISED_DATA; }
    CopyMem (Header, Candidate, sizeof (Header));
    HeaderCrc = ReadUnaligned32 ((UINT32 *)(Header + 36));
    ZeroMem (Header + 36, 4);
    Status = gBS->CalculateCrc32 (Header, sizeof (Header), &Actual);
    if (EFI_ERROR (Status) || Actual != HeaderCrc) { return EFI_CRC_ERROR; }
    Status = gBS->CalculateCrc32 (Candidate + KTM_RD_HEADER_SIZE, Bytes, &Actual);
    if (EFI_ERROR (Status) || Actual != Expected) { return EFI_CRC_ERROR; }
    if (++Found != 1) { return EFI_COMPROMISED_DATA; }
    *Payload = Start + At + KTM_RD_HEADER_SIZE; *Length = Bytes; *Crc = Expected;
    // A valid FAT payload is data, not a source of nested header candidates.
    Offset = At + KTM_RD_HEADER_SIZE + Bytes;
  }
  return Found == 1 ? EFI_SUCCESS : EFI_NOT_FOUND;
}

STATIC BOOLEAN ReservedRange (UINT64 Address, UINT64 Length) {
  EFI_STATUS Status;
  UINTN Size = sizeof (mMap), Key, Stride, Offset;
  UINT32 Version;
  UINT64 Cursor = Address, End, RegionEnd, Previous;
  EFI_MEMORY_DESCRIPTOR *D;
  if (!KtmRangeWithin (mKernel.Address, mKernel.Length, Address, Length)) { return FALSE; }
  End = Address + Length;
  Status = gBS->GetMemoryMap (&Size, (VOID *)mMap, &Key, &Stride, &Version);
  if (EFI_ERROR (Status) || Stride < sizeof (*D) || Size % Stride != 0) { return FALSE; }
  while (Cursor < End) {
    Previous = Cursor;
    for (Offset = 0; Offset < Size; Offset += Stride) {
      D = (VOID *)((UINT8 *)mMap + Offset);
      if (D->NumberOfPages > (MAX_UINT64 - D->PhysicalStart) / EFI_PAGE_SIZE) { return FALSE; }
      RegionEnd = D->PhysicalStart + EFI_PAGES_TO_SIZE (D->NumberOfPages);
      if (D->PhysicalStart <= Cursor && Cursor < RegionEnd) {
        if (D->Type != EfiReservedMemoryType) { return FALSE; }
        Cursor = MIN (End, RegionEnd); break;
      }
    }
    if (Cursor == Previous) { return FALSE; }
  }
  return TRUE;
}

// Mu-Silicium SEC stores the incoming x0 value in this HOB as a UINT64.
STATIC CONST EFI_GUID mEntryArgHobGuid = {
  0xDAEE82E6, 0x8090, 0x4E72, { 0xBF, 0xB9, 0x78, 0xC1, 0x3C, 0xD4, 0xE3, 0x59 }
};

STATIC
UINT64
ReadCells (
  IN CONST VOID  *Data,
  IN UINT32      Cells
  )
{
  if (Cells == 2) {
    return Fdt64ToCpu (ReadUnaligned64 (Data));
  }

  return Fdt32ToCpu (ReadUnaligned32 (Data));
}

#define RAM_BLOCK_SIZE  512

#pragma pack(1)
typedef struct {
  VENDOR_DEVICE_PATH          Vendor;
  EFI_DEVICE_PATH_PROTOCOL    End;
} RAM_BLOCK_DEVICE_PATH;
#pragma pack()

STATIC RAM_BLOCK_DEVICE_PATH  mDevicePath = {
  {
    { HARDWARE_DEVICE_PATH, HW_VENDOR_DP, { (UINT8)sizeof (VENDOR_DEVICE_PATH), (UINT8)(sizeof (VENDOR_DEVICE_PATH) >> 8) } },
    { 0xA9C6827C, 0x1BD8, 0x410C, { 0x88, 0x5A, 0xC4, 0x65, 0x00, 0xF7, 0xD8, 0x36 } }
  },
  { END_DEVICE_PATH_TYPE, END_ENTIRE_DEVICE_PATH_SUBTYPE, { sizeof (EFI_DEVICE_PATH_PROTOCOL), 0 } }
};

STATIC UINT8                    *mRamBase;
STATIC EFI_BLOCK_IO_MEDIA       mMedia;

STATIC
EFI_STATUS
EFIAPI
RamBlockReset (
  IN EFI_BLOCK_IO_PROTOCOL  *This,
  IN BOOLEAN                ExtendedVerification
  )
{
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
RamBlockRead (
  IN  EFI_BLOCK_IO_PROTOCOL  *This,
  IN  UINT32                 MediaId,
  IN  EFI_LBA                Lba,
  IN  UINTN                  BufferSize,
  OUT VOID                   *Buffer
  )
{
  if (Buffer == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  if (MediaId != mMedia.MediaId) {
    return EFI_MEDIA_CHANGED;
  }

  if ((BufferSize % RAM_BLOCK_SIZE) != 0) {
    return EFI_BAD_BUFFER_SIZE;
  }

  if ((Lba > mMedia.LastBlock) || ((BufferSize / RAM_BLOCK_SIZE) > (mMedia.LastBlock + 1 - Lba))) {
    return EFI_INVALID_PARAMETER;
  }

  CopyMem (Buffer, mRamBase + Lba * RAM_BLOCK_SIZE, BufferSize);
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
RamBlockWrite (
  IN EFI_BLOCK_IO_PROTOCOL  *This,
  IN UINT32                 MediaId,
  IN EFI_LBA                Lba,
  IN UINTN                  BufferSize,
  IN VOID                   *Buffer
  )
{
  return EFI_WRITE_PROTECTED;
}

STATIC
EFI_STATUS
EFIAPI
RamBlockFlush (
  IN EFI_BLOCK_IO_PROTOCOL  *This
  )
{
  return EFI_SUCCESS;
}

STATIC EFI_BLOCK_IO_PROTOCOL  mBlockIo = {
  EFI_BLOCK_IO_PROTOCOL_REVISION,
  &mMedia,
  RamBlockReset,
  RamBlockRead,
  RamBlockWrite,
  RamBlockFlush
};

STATIC
EFI_STATUS
PublishInitrd (
  IN CONST VOID  *Fdt,
  IN UINT64      Dtb,
  IN UINTN       DtbSize
  )
{
  EFI_STATUS  Status;
  INT32       Chosen;
  CONST VOID  *StartProp;
  CONST VOID  *EndProp;
  INT32       StartLength;
  INT32       EndLength;
  UINT64      Start;
  UINT64      End;
  EFI_HANDLE  Handle;
  UINTN       Rounded, Pages, PayloadSize;
  UINT64      Payload;
  UINT32      SourceCrc, CopyCrc;

  Chosen = FdtPathOffset (Fdt, "/chosen");
  if (Chosen < 0) {
    DEBUG ((DEBUG_ERROR, "UNIXNURAMDISK: no /chosen\n"));
    return EFI_NOT_FOUND;
  }

  StartProp = FdtGetProp (Fdt, Chosen, "linux,initrd-start", &StartLength);
  EndProp   = FdtGetProp (Fdt, Chosen, "linux,initrd-end", &EndLength);
  if ((StartProp == NULL) || (EndProp == NULL) ||
      ((StartLength != 4) && (StartLength != 8)) || ((EndLength != 4) && (EndLength != 8)))
  {
    DEBUG ((DEBUG_ERROR, "UNIXNURAMDISK: no initrd in /chosen\n"));
    return EFI_NOT_FOUND;
  }

  Start = ReadCells (StartProp, StartLength / 4);
  End   = ReadCells (EndProp, EndLength / 4);
  if (End <= Start) {
    DEBUG ((DEBUG_ERROR, "UNIXNURAMDISK: empty initrd 0x%lx-0x%lx\n", Start, End));
    return EFI_COMPROMISED_DATA;
  }

  if (!KtmSectorSize (End - Start, &Rounded) || !ReservedRange (Start, End - Start) ||
      (Start < Dtb + DtbSize && Dtb < End)) {
    DEBUG ((DEBUG_LOAD, "KTM R14: reject initrd source 0x%lx-0x%lx (range/ownership/overlap)\n", Start, End));
    return EFI_SECURITY_VIOLATION;
  }
  DEBUG ((DEBUG_LOAD, "KTM R14: combined initrd reserved source=0x%lx-0x%lx\n", Start, End));
  Status = LocatePayload (Start, (UINTN)(End - Start), &Payload, &PayloadSize, &SourceCrc);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_LOAD, "KTM R14: payload envelope=%r; refusing vendor initrd as FAT\n", Status));
    return Status;
  }
  Rounded = PayloadSize;
  Pages = EFI_SIZE_TO_PAGES (Rounded);
  mRamBase = AllocatePages (Pages);
  if (mRamBase == NULL) { return EFI_OUT_OF_RESOURCES; }
  // Copy only declared bytes. Sector and page tails belong to this allocation
  // and are zeroed; never read beyond the bootloader's actual initrd end.
  ZeroMem (mRamBase, EFI_PAGES_TO_SIZE (Pages));
  CopyMem (mRamBase, (VOID *)(UINTN)Payload, PayloadSize);
  Status = gBS->CalculateCrc32 (mRamBase, PayloadSize, &CopyCrc);
  if (EFI_ERROR (Status) || SourceCrc != CopyCrc) {
    FreePages (mRamBase, Pages); mRamBase = NULL;
    return EFI_CRC_ERROR;
  }
  DEBUG ((DEBUG_LOAD, "KTM R14: FAT envelope offset=0x%lx source=0x%lx owned-copy=%p bytes=%u crc=%08x verified\n",
          Payload - Start - KTM_RD_HEADER_SIZE, Payload, mRamBase, (UINT32)PayloadSize, SourceCrc));
  mMedia.MediaId          = 1;
  mMedia.RemovableMedia   = FALSE;
  mMedia.MediaPresent     = TRUE;
  mMedia.LogicalPartition = FALSE;
  mMedia.ReadOnly         = TRUE;
  mMedia.WriteCaching     = FALSE;
  mMedia.BlockSize        = RAM_BLOCK_SIZE;
  mMedia.IoAlign          = 1;
  mMedia.LastBlock        = Rounded / RAM_BLOCK_SIZE - 1;

  Handle = NULL;
  Status = gBS->InstallMultipleProtocolInterfaces (
                  &Handle,
                  &gEfiDevicePathProtocolGuid,
                  &mDevicePath,
                  &gEfiBlockIoProtocolGuid,
                  &mBlockIo,
                  NULL
                  );
  DEBUG ((DEBUG_LOAD, "KTM R14: owned initrd block device %p size 0x%lx %r\n", mRamBase, (UINT64)Rounded, Status));
  if (EFI_ERROR (Status)) { FreePages (mRamBase, Pages); mRamBase = NULL; }
  return Status;
}

EFI_STATUS
EFIAPI
UniXNURamDiskDxeEntry (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_HOB_GUID_TYPE  *Hob;
  UINT64             Dtb;
  UINTN              DtbSize;
  VOID               *FdtCopy;
  EFI_STATUS         Status;

  Hob = GetFirstGuidHob (&mEntryArgHobGuid);
  if (Hob == NULL) {
    DEBUG ((DEBUG_ERROR, "UNIXNURAMDISK: no entry argument HOB\n"));
    return EFI_SUCCESS;
  }

  if (GET_GUID_HOB_DATA_SIZE (Hob) < sizeof (UINT64)) {
    return EFI_COMPROMISED_DATA;
  }

  Dtb = ReadUnaligned64 ((CONST UINT64 *)GET_GUID_HOB_DATA (Hob));
  ZeroMem (&mKernel, sizeof (mKernel));
  Status = LocateMemoryRegionByName ("Kernel", &mKernel);
  if (EFI_ERROR (Status) || mKernel.MemoryType != EfiReservedMemoryType ||
      mKernel.ResourceType != EFI_RESOURCE_SYSTEM_MEMORY || (Dtb & 7) != 0 ||
      !ReservedRange (Dtb, sizeof (FDT_HEADER))) {
    DEBUG ((DEBUG_LOAD, "KTM R14: reject FDT header x0=0x%lx; not reserved Kernel memory\n", Dtb));
    return EFI_SECURITY_VIOLATION;
  }
  if (FdtCheckHeader ((VOID *)(UINTN)Dtb) != 0) { return EFI_COMPROMISED_DATA; }
  DtbSize = FdtTotalSize ((VOID *)(UINTN)Dtb);
  if (DtbSize < sizeof (FDT_HEADER) || DtbSize > 4 * 1024 * 1024 || !ReservedRange (Dtb, DtbSize)) {
    return EFI_SECURITY_VIOLATION;
  }
  FdtCopy = AllocateCopyPool (DtbSize, (VOID *)(UINTN)Dtb);
  if (FdtCopy == NULL) { return EFI_OUT_OF_RESOURCES; }
  DEBUG ((DEBUG_LOAD, "KTM R14: FDT source=0x%lx bytes=%u Kernel=0x%lx+0x%lx reserved; parsing owned copy\n",
          Dtb, (UINT32)DtbSize, mKernel.Address, mKernel.Length));
  Status = PublishInitrd (FdtCopy, Dtb, DtbSize);
  FreePool (FdtCopy);
  DEBUG ((DEBUG_LOAD, "KTM R14: payload publication=%r\n", Status));
  return Status;
}
