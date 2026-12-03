// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <Uefi.h>
#include <Protocol/AdvancedLogger.h>
#include <Protocol/UsbFunctionIo.h>
#include <Protocol/UniXNUMenuPlugin.h>
#include <Library/AdvancedLoggerAccessLib.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/PrintLib.h>
#include <Library/TimerLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include "Descriptors.h"

#define LIMIT (256 * 1024)
#define DMA_SIZE 4096
STATIC EFI_HANDLE mImage;
STATIC BOOLEAN mPoisoned;
STATIC VOID *mRetainedDma, *mRetainedLog;

STATIC EFI_STATUS Collect (OUT UINT8 **Data, OUT UINTN *Length, OUT UINT32 *Crc) {
  ADVANCED_LOGGER_ACCESS_MESSAGE_LINE_ENTRY Line;
  EFI_STATUS Status = EFI_ABORTED;
  UINTN Count;
  *Data = AllocatePool (LIMIT); *Length = 0;
  if (*Data == NULL) { return EFI_OUT_OF_RESOURCES; }
  ZeroMem (&Line, sizeof (Line));
  for (Count = 0; Count < 65536; Count++) {
    Status = AdvancedLoggerAccessLibGetNextFormattedLine (&Line);
    if (Status == EFI_END_OF_FILE) {
      Status = *Length ? gBS->CalculateCrc32 (*Data, *Length, Crc) : EFI_NOT_FOUND;
      break;
    }
    if (EFI_ERROR (Status)) { break; }
    if (Line.MessageLen > LIMIT - *Length) { Status = EFI_BAD_BUFFER_SIZE; break; }
    if (Line.MessageLen) { CopyMem (*Data + *Length, Line.Message, Line.MessageLen); *Length += Line.MessageLen; }
  }
  if (Count == 65536) { Status = EFI_ABORTED; }
  AdvancedLoggerAccessLibReset (&Line);
  if (EFI_ERROR (Status)) { FreePool (*Data); *Data = NULL; }
  return Status;
}

typedef struct {
  EFI_USBFN_IO_PROTOCOL *Io;
  UINT8 *Dma, *Log;
  UINTN LogSize, Sent;
  UINT8 Header[32];
  UINTN Phase, Queued;
  BOOLEAN Zlp, Configured, AckPending, Acked;
} SESSION;

// Phases: 0 idle; 1 data IN; 2 optional IN ZLP; 3 status OUT; 4 status IN.
STATIC EFI_STATUS Queue (SESSION *S, UINTN Phase, BOOLEAN In, UINTN Length) {
  EFI_STATUS Status;
  UINTN Size = Length;
  S->Phase = Phase; S->Queued = Length;
  Status = S->Io->Transfer (S->Io, 0, In ? EfiUsbEndpointDirectionHostIn : EfiUsbEndpointDirectionHostOut, &Size, S->Dma);
  if (EFI_ERROR (Status) || Size != Length) { return EFI_ERROR (Status) ? Status : EFI_PROTOCOL_ERROR; }
  return EFI_SUCCESS;
}

STATIC EFI_STATUS Reply (SESSION *S, CONST VOID *Data, UINTN Length, UINT16 Requested) {
  Length = MIN (Length, Requested);
  if (Length > DMA_SIZE) { return EFI_BAD_BUFFER_SIZE; }
  if (Length) { CopyMem (S->Dma, Data, Length); }
  S->Zlp = Length != 0 && Length < Requested && Length % 64 == 0;
  return Queue (S, 1, TRUE, Length);
}

STATIC EFI_STATUS Stall (SESSION *S) {
  EFI_STATUS Status;
  BOOLEAN Stalled = TRUE;
  Status = S->Io->SetEndpointStallState (S->Io, 0, EfiUsbEndpointDirectionHostIn, &Stalled);
  if (EFI_ERROR (Status)) { return Status; }
  return S->Io->SetEndpointStallState (S->Io, 0, EfiUsbEndpointDirectionHostOut, &Stalled);
}

STATIC EFI_STATUS Setup (SESSION *S, EFI_USB_DEVICE_REQUEST *R) {
  UINTN Type = R->Value >> 8, Index = R->Value & 255;
  UINT32 Offset;
  UINT8 Small[32];
  DEBUG ((DEBUG_LOAD, "USBEXPORT: setup type=%02x req=%02x value=%04x index=%04x len=%u phase=%u\n",
          R->RequestType, R->Request, R->Value, R->Index, R->Length, (UINT32)S->Phase));
  // Abort an ambiguous/preempted session rather than reuse a DMA buffer whose
  // prior completion has not been observed. No untracked asynchronous reuse.
  if (S->Phase) { return EFI_PROTOCOL_ERROR; }
  if ((R->RequestType == 0xc0 || R->RequestType == 0xc1) && R->Request == 0x20 && R->Value == 0) {
    if (R->Index == 4) { return Reply (S, mCompat, sizeof (mCompat), R->Length); }
    if (R->Index == 5) { return Reply (S, mProperties, sizeof (mProperties), R->Length); }
  }
  if (S->Configured && R->RequestType == 0xc0 && R->Request == 0x50 && R->Value == 0 && R->Index == 0) {
    return Reply (S, S->Header, sizeof (S->Header), R->Length);
  }
  if (S->Configured && R->RequestType == 0xc0 && R->Request == 0x51 && R->Length <= DMA_SIZE) {
    Offset = (UINT32)R->Value | ((UINT32)R->Index << 16);
    if (Offset >= S->LogSize) { return Stall (S); }
    S->Sent += MIN ((UINTN)R->Length, S->LogSize - Offset);
    return Reply (S, S->Log + Offset, S->LogSize - Offset, R->Length);
  }
  if (S->Configured && R->RequestType == 0xc0 && R->Request == 0x53 && R->Length == 8 &&
      ((UINT32)R->Value | ((UINT32)R->Index << 16)) == ReadUnaligned32 ((UINT32 *)(S->Header + 20))) {
    CopyMem (Small, "DONE", 4); CopyMem (Small + 4, S->Header + 20, 4);
    S->AckPending = TRUE; return Reply (S, Small, 8, 8);
  }
  if ((R->RequestType == 0x80 || R->RequestType == 0x81) && R->Request == 6) {
    if (Type == 1 && Index == 0) { return Reply (S, mDevice, sizeof (mDevice), R->Length); }
    if (Type == 2 && Index == 0) { return Reply (S, mConfig, sizeof (mConfig), R->Length); }
    if (Type == 6 && Index == 0) { return Reply (S, mQualifier, sizeof (mQualifier), R->Length); }
    if (Type == 7 && Index == 0) {
      CopyMem (Small, mConfig, sizeof (mConfig)); Small[1] = 7;
      Small[22] = mConfig[22] == 0 ? 64 : 0; Small[23] = mConfig[23] == 2 ? 0 : 2;
      return Reply (S, Small, sizeof (mConfig), R->Length);
    }
    if (Type == 3) {
      switch (Index) {
        case 0: return Reply (S, mLanguage, sizeof (mLanguage), R->Length);
        case 1: return Reply (S, mManufacturer, sizeof (mManufacturer), R->Length);
        case 2: return Reply (S, mProduct, sizeof (mProduct), R->Length);
        case 0xee: return Reply (S, mOsString, sizeof (mOsString), R->Length);
      }
    }
  }
  if ((R->RequestType & 0xfc) == 0x80 && R->Request == 0 && R->Value == 0 && R->Length == 2) {
    ZeroMem (Small, 2); return Reply (S, Small, 2, 2);
  }
  if (R->RequestType == 0x80 && R->Request == 8 && R->Length == 1) {
    Small[0] = S->Configured ? 1 : 0; return Reply (S, Small, 1, 1);
  }
  if (R->RequestType == 0x81 && R->Request == 10 && R->Index == 0 && R->Length == 1) {
    Small[0] = 0; return Reply (S, Small, 1, 1);
  }
  if (R->Length == 0 && R->Index == 0) {
    if (R->RequestType == 0 && R->Request == 5 && R->Value <= 127) { return Queue (S, 4, TRUE, 0); }
    if (R->RequestType == 0 && R->Request == 9 && R->Value <= 1) {
      S->Configured = R->Value == 1; return Queue (S, 4, TRUE, 0);
    }
    if (R->RequestType == 1 && R->Request == 11 && R->Value == 0) { return Queue (S, 4, TRUE, 0); }
  }
  return Stall (S);
}

STATIC EFI_STATUS Pump (SESSION *S) {
  EFI_USBFN_MESSAGE M;
  EFI_USBFN_MESSAGE_PAYLOAD P;
  EFI_STATUS Status;
  UINTN Size = sizeof (P);
  Status = S->Io->EventHandler (S->Io, &M, &Size, &P);
  if (Status == EFI_NOT_READY) { return EFI_SUCCESS; }
  if (EFI_ERROR (Status)) { return Status; }
  if (M == EfiUsbMsgSetupPacket) {
    if (Size < sizeof (P.udr)) { return EFI_PROTOCOL_ERROR; }
    return Setup (S, &P.udr);
  }
  if (M == EfiUsbMsgBusEventSpeed) {
    if (Size < sizeof (P.ubs) || (P.ubs != UsbBusSpeedFull && P.ubs != UsbBusSpeedHigh)) { return EFI_UNSUPPORTED; }
    DEBUG ((DEBUG_LOAD, "USBEXPORT: bus speed=%u\n", (UINT32)P.ubs));
    mConfig[22] = P.ubs == UsbBusSpeedFull ? 64 : 0;
    mConfig[23] = P.ubs == UsbBusSpeedFull ? 0 : 2;
  }
  if (M == EfiUsbMsgBusEventReset || M == EfiUsbMsgBusEventDetach) {
    DEBUG ((DEBUG_LOAD, "USBEXPORT: reset/detach message=%u phase=%u\n", (UINT32)M, (UINT32)S->Phase));
    if (S->Phase) { return EFI_ABORTED; }
    S->Configured = FALSE;
  }
  if (M == EfiUsbMsgEndpointStatusChangedRx || M == EfiUsbMsgEndpointStatusChangedTx) {
    if (Size < sizeof (P.utr)) { return EFI_PROTOCOL_ERROR; }
    if (P.utr.EndpointIndex != 0) { return EFI_SUCCESS; }
    if (S->Phase == 0 || P.utr.Buffer != S->Dma || P.utr.TransferStatus != UsbTransferStatusComplete || P.utr.BytesTransferred != S->Queued) { return EFI_PROTOCOL_ERROR; }
    if ((S->Phase == 3) != (M == EfiUsbMsgEndpointStatusChangedRx)) { return EFI_PROTOCOL_ERROR; }
    if (S->Phase == 1 && S->Zlp) { S->Zlp = FALSE; return Queue (S, 2, TRUE, 0); }
    if (S->Phase == 1 || S->Phase == 2) { return Queue (S, 3, FALSE, 0); }
    S->Phase = 0;
    if (S->AckPending) { S->Acked = TRUE; }
  }
  return EFI_SUCCESS;
}

STATIC EFI_STATUS EFIAPI Run (UNIXNU_MENU_PLUGIN_PROTOCOL *This, EFI_GRAPHICS_OUTPUT_PROTOCOL *Gop,
  CONST UNIXNU_PLUGIN_RECT *Content, UNIXNU_MENU_PLUGIN_DRAW_STATUS DrawStatus) {
  SESSION S;
  EFI_STATUS Status, StopStatus;
  EFI_HANDLE *Handles = NULL, Handle = NULL;
  EFI_OPEN_PROTOCOL_INFORMATION_ENTRY *Users = NULL;
  UINTN Count, User, UserCount, MaxTransfer;
  UINT64 StartedAt;
  UINT32 Crc;
  BOOLEAN Started = FALSE, Opened = FALSE;
  EFI_INPUT_KEY Key;
  CHAR16 Message[120];
  EFI_USB_ENDPOINT_DESCRIPTOR *Ep = (VOID *)(mConfig + 18);
  // Keep the full descriptor graph valid even if StopController fails.
  // mPoisoned then prevents a later run from mutating these pointers.
  STATIC EFI_USB_ENDPOINT_DESCRIPTOR *Eps[1];
  STATIC EFI_USB_INTERFACE_INFO If, *Ifs[1];
  STATIC EFI_USB_CONFIG_INFO Config, *Configs[1];
  STATIC EFI_USB_DEVICE_INFO Device;
  (VOID)Gop; (VOID)Content;
  if (mPoisoned) { return EFI_DEVICE_ERROR; }
  ZeroMem (&S, sizeof (S));
  Status = Collect (&S.Log, &S.LogSize, &Crc);
  if (EFI_ERROR (Status)) { return Status; }
  Status = gBS->LocateHandleBuffer (ByProtocol, &gEfiUsbFunctionIoProtocolGuid, NULL, &Count, &Handles);
  if (EFI_ERROR (Status) || Count != 1) { Status = EFI_NOT_FOUND; goto Done; }
  Handle = Handles[0];
  Status = gBS->OpenProtocolInformation (Handle, &gEfiUsbFunctionIoProtocolGuid, &Users, &UserCount);
  if (EFI_ERROR (Status)) { goto Done; }
  for (User = 0; User < UserCount; User++) {
    if (Users[User].Attributes & (EFI_OPEN_PROTOCOL_BY_DRIVER | EFI_OPEN_PROTOCOL_BY_CHILD_CONTROLLER | EFI_OPEN_PROTOCOL_EXCLUSIVE)) { Status = EFI_ACCESS_DENIED; goto Done; }
  }
  Status = gBS->OpenProtocol (Handle, &gEfiUsbFunctionIoProtocolGuid, (VOID **)&S.Io, mImage, Handle, EFI_OPEN_PROTOCOL_BY_DRIVER);
  if (EFI_ERROR (Status)) { goto Done; } Opened = TRUE;
  if (S.Io->Revision != 0x10003) { Status = EFI_UNSUPPORTED; goto Done; }
  Status = S.Io->StartController (S.Io);
  DEBUG ((DEBUG_LOAD, "USBEXPORT: StartController=%r\n", Status));
  if (EFI_ERROR (Status)) { goto Done; } Started = TRUE;
  Status = S.Io->GetMaxTransferSize (S.Io, &MaxTransfer);
  if (EFI_ERROR (Status) || MaxTransfer < DMA_SIZE) { Status = EFI_UNSUPPORTED; goto Done; }
  Status = S.Io->AllocateTransferBuffer (S.Io, DMA_SIZE, (VOID **)&S.Dma);
  if (EFI_ERROR (Status)) { goto Done; }
  Eps[0] = Ep; If.InterfaceDescriptor = (VOID *)(mConfig + 9); If.EndpointDescriptorTable = Eps;
  Ifs[0] = &If; Config.ConfigDescriptor = (VOID *)mConfig; Config.InterfaceInfoTable = Ifs;
  Configs[0] = &Config; Device.DeviceDescriptor = (VOID *)mDevice; Device.ConfigInfoTable = Configs;
  CopyMem (S.Header, "UXLG0001", 8);
  WriteUnaligned64 ((UINT64 *)(S.Header + 8), GetPerformanceCounter ());
  WriteUnaligned32 ((UINT32 *)(S.Header + 16), (UINT32)S.LogSize);
  WriteUnaligned32 ((UINT32 *)(S.Header + 20), Crc);
  Status = S.Io->ConfigureEnableEndpoints (S.Io, &Device);
  DEBUG ((DEBUG_LOAD, "USBEXPORT: Configure=%r bytes=%u crc=%08x\n", Status, (UINT32)S.LogSize, Crc));
  if (EFI_ERROR (Status)) { goto Done; }
  if (DrawStatus) { DrawStatus (This, 0, L"USB export: waiting for PC; Vol/Power cancels"); }
  StartedAt = GetTimeInNanoSecond (GetPerformanceCounter ());
  while (GetTimeInNanoSecond (GetPerformanceCounter ()) - StartedAt < 120000000000ULL) {
    Status = Pump (&S);
    if (EFI_ERROR (Status)) {
      DEBUG ((DEBUG_LOAD, "USBEXPORT: event failure=%r phase=%u queued=%u\n", Status, (UINT32)S.Phase, (UINT32)S.Queued));
      break;
    }
    if (S.Acked) { break; }
    if (gST->ConIn && !EFI_ERROR (gST->ConIn->ReadKeyStroke (gST->ConIn, &Key)) &&
        (Key.UnicodeChar != 0 || Key.ScanCode != 0)) { Status = EFI_ABORTED; break; }
    gBS->Stall (1000);
  }
  if (!EFI_ERROR (Status) && !S.Acked) { Status = EFI_TIMEOUT; }
Done:
  if (Started) {
    S.Io->AbortTransfer (S.Io, 0, EfiUsbEndpointDirectionHostIn);
    S.Io->AbortTransfer (S.Io, 0, EfiUsbEndpointDirectionHostOut);
    StopStatus = S.Io->StopController (S.Io);
    DEBUG ((DEBUG_LOAD, "USBEXPORT: Stop=%r requested_bytes=%u result=%r\n", StopStatus, (UINT32)S.Sent, Status));
    if (EFI_ERROR (StopStatus)) {
      // DMA ownership could not be proven released. Keep buffers/claim alive.
      mPoisoned = TRUE; mRetainedDma = S.Dma; mRetainedLog = S.Log;
      S.Dma = NULL; S.Log = NULL; Opened = FALSE; Status = StopStatus;
    }
  }
  if (S.Dma) { S.Io->FreeTransferBuffer (S.Io, S.Dma); }
  if (Opened) { gBS->CloseProtocol (Handle, &gEfiUsbFunctionIoProtocolGuid, mImage, Handle); }
  if (Users) { FreePool (Users); } if (Handles) { FreePool (Handles); } if (S.Log) { FreePool (S.Log); }
  UnicodeSPrint (Message, sizeof (Message), L"USB export: %r; PC CRC ACK: %s", Status, S.Acked ? L"yes" : L"no");
  if (DrawStatus) { DrawStatus (This, 0, Message); }
  return Status;
}
STATIC UNIXNU_MENU_PLUGIN_PROTOCOL mPlugin = {UNIXNU_MENU_PLUGIN_PROTOCOL_SIGNATURE,
  UNIXNU_MENU_PLUGIN_PROTOCOL_VERSION, L"USB log export (experimental)", Run};
EFI_STATUS EFIAPI UsbLogExportDxeEntry (EFI_HANDLE ImageHandle, EFI_SYSTEM_TABLE *SystemTable) {
  (VOID)SystemTable; mImage = ImageHandle;
  return gBS->InstallProtocolInterface (&mImage, &gUniXNUMenuPluginProtocolGuid, EFI_NATIVE_INTERFACE, &mPlugin);
}
