// SPDX-License-Identifier: BSD-2-Clause-Patent
// Stage one of USB snapshot export: inspect interfaces without taking ownership.
#include <Uefi.h>
#include <Protocol/AdvancedLogger.h>
#include <Library/AdvancedLoggerAccessLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/BaseLib.h>
#include <Library/DebugLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/PrintLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Protocol/UniXNUMenuPlugin.h>

// GUIDs from QcomPkg.dec. The old vendor USB descriptor typedefs conflict with
// this Mu_Basecore's newer USB headers. Only the documented ABI prefix is read;
// do not import a conflicting descriptor stack or call an unqualified vtable.
extern EFI_GUID gEfiUsbfnIoProtocolGuid;
extern EFI_GUID gEfiUsbDeviceProtocolGuid;

#define SNAPSHOT_LIMIT (256 * 1024)
STATIC EFI_HANDLE mImage;

STATIC EFI_STATUS
Snapshot (OUT UINTN *Length, OUT UINT32 *Crc)
{
  ADVANCED_LOGGER_ACCESS_MESSAGE_LINE_ENTRY Line;
  EFI_STATUS Status;
  UINT8 *Data;
  UINTN Count;
  *Length = 0;
  *Crc = 0;
  Data = AllocatePool (SNAPSHOT_LIMIT);
  if (Data == NULL) { return EFI_OUT_OF_RESOURCES; }
  ZeroMem (&Line, sizeof (Line));
  Status = EFI_ABORTED;
  for (Count = 0; Count < 65536; Count++) {
    Status = AdvancedLoggerAccessLibGetNextFormattedLine (&Line);
    if (Status == EFI_END_OF_FILE) {
      Status = gBS->CalculateCrc32 (Data, *Length, Crc);
      break;
    }
    if (EFI_ERROR (Status)) { break; }
    if (Line.MessageLen > SNAPSHOT_LIMIT - *Length) {
      Status = EFI_BAD_BUFFER_SIZE;
      break;
    }
    if (Line.MessageLen != 0) {
      CopyMem (Data + *Length, Line.Message, Line.MessageLen);
      *Length += Line.MessageLen;
    }
  }
  if (Count == 65536) { Status = EFI_ABORTED; }
  AdvancedLoggerAccessLibReset (&Line);
  FreePool (Data);
  return Status;
}

STATIC UINTN
Inspect (IN EFI_GUID *Guid, IN BOOLEAN FunctionProtocol)
{
  EFI_STATUS Status;
  EFI_HANDLE *Handles;
  EFI_OPEN_PROTOCOL_INFORMATION_ENTRY *Users;
  VOID *Interface;
  UINTN Count, Index, UserCount, User;
  Handles = NULL;
  Count = 0;
  Status = gBS->LocateHandleBuffer (ByProtocol, Guid, NULL, &Count, &Handles);
  DEBUG ((DEBUG_LOAD, "USBPROBE: %a locate=%r count=%u\n",
          FunctionProtocol ? "UsbfnIo" : "UsbDevice", Status, (UINT32)Count));
  if (EFI_ERROR (Status)) { return 0; }
  for (Index = 0; Index < Count; Index++) {
    Interface = NULL;
    Status = gBS->HandleProtocol (Handles[Index], Guid, &Interface);
    if (EFI_ERROR (Status) || Interface == NULL) {
      DEBUG ((DEBUG_LOAD, "USBPROBE: interface %u read=%r\n", (UINT32)Index, Status));
      continue;
    }
    // Read only the documented ABI revision prefix. No USB method is called.
    if (FunctionProtocol) {
      DEBUG ((DEBUG_LOAD, "USBPROBE: fn[%u] revision=%x\n",
              (UINT32)Index, ReadUnaligned32 ((CONST UINT32 *)Interface)));
    } else {
      DEBUG ((DEBUG_LOAD, "USBPROBE: device[%u] revision=%lx\n",
              (UINT32)Index, ReadUnaligned64 ((CONST UINT64 *)Interface)));
    }
    Users = NULL;
    UserCount = 0;
    Status = gBS->OpenProtocolInformation (Handles[Index], Guid, &Users, &UserCount);
    if (!EFI_ERROR (Status)) {
      for (User = 0; User < UserCount; User++) {
        DEBUG ((DEBUG_LOAD, "USBPROBE: %a[%u] open attributes=%x count=%u\n",
                FunctionProtocol ? "fn" : "device", (UINT32)Index,
                Users[User].Attributes, Users[User].OpenCount));
      }
    }
    if (Users != NULL) { FreePool (Users); }
  }
  FreePool (Handles);
  return Count;
}

STATIC EFI_STATUS EFIAPI
Run (IN UNIXNU_MENU_PLUGIN_PROTOCOL *This, IN EFI_GRAPHICS_OUTPUT_PROTOCOL *Gop,
     IN CONST UNIXNU_PLUGIN_RECT *Content, IN UNIXNU_MENU_PLUGIN_DRAW_STATUS DrawStatus)
{
  EFI_STATUS Status;
  EFI_INPUT_KEY Key;
  EFI_EVENT Timer, Events[2];
  UINTN FnCount, DeviceCount, Length, EventCount, Which;
  UINT32 Crc;
  CHAR16 Message[128];
  (VOID)Gop; (VOID)Content;
  DEBUG ((DEBUG_LOAD, "USBPROBE: begin, inspection only, no controller takeover\n"));
  FnCount = Inspect (&gEfiUsbfnIoProtocolGuid, TRUE);
  DeviceCount = Inspect (&gEfiUsbDeviceProtocolGuid, FALSE);
  Status = Snapshot (&Length, &Crc);
  DEBUG ((DEBUG_LOAD, "USBPROBE: snapshot=%r bytes=%u crc32=%08x limit=%u\n",
          Status, (UINT32)Length, Crc, (UINT32)SNAPSHOT_LIMIT));
  UnicodeSPrint (Message, sizeof (Message), L"USB fn:%u device:%u log:%u CRC:%08x (%r); Vol/Power: return",
                 (UINT32)FnCount, (UINT32)DeviceCount, (UINT32)Length, Crc, Status);
  if (DrawStatus != NULL) { DrawStatus (This, 0, Message); }
  Status = gBS->CreateEvent (EVT_TIMER, TPL_CALLBACK, NULL, NULL, &Timer);
  if (EFI_ERROR (Status)) { return Status; }
  Status = gBS->SetTimer (Timer, TimerRelative, 300000000ULL);
  if (EFI_ERROR (Status)) { gBS->CloseEvent (Timer); return Status; }
  Events[0] = Timer; EventCount = 1;
  if (gST->ConIn != NULL) { Events[EventCount++] = gST->ConIn->WaitForKey; }
  for (;;) {
    Status = gBS->WaitForEvent (EventCount, Events, &Which);
    if (EFI_ERROR (Status) || Which == 0) { break; }
    if (!EFI_ERROR (gST->ConIn->ReadKeyStroke (gST->ConIn, &Key))) {
      // Phone Power is SCAN_SUSPEND/RIGHT, not necessarily Enter. Both volume
      // keys can also leave this read-only information page.
      if (Key.UnicodeChar != 0 || Key.ScanCode != 0) { break; }
    }
  }
  gBS->CloseEvent (Timer);
  DEBUG ((DEBUG_LOAD, "USBPROBE: end, controller state unchanged\n"));
  return EFI_SUCCESS;
}

STATIC UNIXNU_MENU_PLUGIN_PROTOCOL mPlugin = {
  UNIXNU_MENU_PLUGIN_PROTOCOL_SIGNATURE, UNIXNU_MENU_PLUGIN_PROTOCOL_VERSION,
  L"USB log interface probe", Run
};

EFI_STATUS EFIAPI
UsbLogProbeDxeEntry (IN EFI_HANDLE ImageHandle, IN EFI_SYSTEM_TABLE *SystemTable)
{
  (VOID)SystemTable;
  mImage = ImageHandle;
  return gBS->InstallProtocolInterface (&mImage, &gUniXNUMenuPluginProtocolGuid,
                                       EFI_NATIVE_INTERFACE, &mPlugin);
}
