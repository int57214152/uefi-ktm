/**
  Copyright (c) 2012-2013, ARM Limited. All rights reserved.
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Library/PrintLib.h>
#include <Library/SerialPortLib.h>

#include "Sec.h"

VOID
SecCommonExceptionEntry (
  IN UINT32 Type,
  IN UINTN  LR,
  IN UINTN  Syndrome,
  IN UINTN  FaultAddress,
  IN UINTN  CallerLr,
  IN UINTN  SavedPstate,
  IN UINTN  CurrentEl,
  IN UINTN  EntrySp)
{
  CHAR8 Buffer[100];
  UINTN CharCount;

  // Set Exception Message
  switch (Type) {
    case EXCEPT_AARCH64_SYNCHRONOUS_EXCEPTIONS:
      CharCount = AsciiSPrint (Buffer, sizeof (Buffer), "Synchronous Exception at 0x%llx\n", LR);
      break;

    case EXCEPT_AARCH64_IRQ:
      CharCount = AsciiSPrint (Buffer, sizeof (Buffer), "IRQ Exception at 0x%llx\n", LR);
      break;

    case EXCEPT_AARCH64_FIQ:
      CharCount = AsciiSPrint (Buffer, sizeof (Buffer), "FIQ Exception at 0x%llx\n", LR);
      break;

    case EXCEPT_AARCH64_SERROR:
      CharCount = AsciiSPrint (Buffer, sizeof (Buffer), "SError/Abort Exception at 0x%llx\n", LR);
      break;

    default:
      CharCount = AsciiSPrint (Buffer, sizeof (Buffer), "Unknown Exception at 0x%llx\n", LR);
      break;
  }

  // Show Exception Message
  SerialPortWrite ((UINT8 *)Buffer, CharCount);

  CharCount = AsciiSPrint (Buffer, sizeof (Buffer), "KTM R3 CurrentEL=0x%lx\n", CurrentEl);
  SerialPortWrite ((UINT8 *)Buffer, CharCount);
  CharCount = AsciiSPrint (Buffer, sizeof (Buffer), "KTM R3 ESR=0x%lx\n", Syndrome);
  SerialPortWrite ((UINT8 *)Buffer, CharCount);
  CharCount = AsciiSPrint (Buffer, sizeof (Buffer), "KTM R3 FAR=0x%lx\n", FaultAddress);
  SerialPortWrite ((UINT8 *)Buffer, CharCount);
  CharCount = AsciiSPrint (Buffer, sizeof (Buffer), "KTM R3 LR=0x%lx\n", CallerLr);
  SerialPortWrite ((UINT8 *)Buffer, CharCount);
  CharCount = AsciiSPrint (Buffer, sizeof (Buffer), "KTM R3 SPSR=0x%lx\n", SavedPstate);
  SerialPortWrite ((UINT8 *)Buffer, CharCount);
  CharCount = AsciiSPrint (Buffer, sizeof (Buffer), "KTM R3 SPentry=0x%lx\n", EntrySp);
  SerialPortWrite ((UINT8 *)Buffer, CharCount);

  // CPU Dead Loop
  CpuDeadLoop ();
}
