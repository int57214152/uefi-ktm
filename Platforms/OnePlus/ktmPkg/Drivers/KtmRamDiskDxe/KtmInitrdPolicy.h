// SPDX-License-Identifier: BSD-2-Clause
// Pure bounds policy, also compiled directly by the host fault tests.
STATIC BOOLEAN KtmRangeWithin (UINT64 Base, UINT64 Size, UINT64 Address, UINT64 Length) {
  return Size != 0 && Length != 0 && Base <= MAX_UINT64 - Size &&
         Address >= Base && Address - Base < Size && Length <= Size - (Address - Base);
}

STATIC BOOLEAN KtmSectorSize (UINT64 Length, UINTN *Rounded) {
  if (Length == 0 || Length > MAX_UINTN - 511) { return FALSE; }
  *Rounded = ((UINTN)Length + 511) & ~(UINTN)511;
  return TRUE;
}

#define KTM_RD_HEADER_SIZE 64
STATIC CONST UINT8 mKtmRdMagic[16] = "UNIXNU-KTM-RD01";
STATIC BOOLEAN KtmEnvelopeFields (CONST UINT8 *Data, UINTN Available, UINTN *Length, UINT32 *Crc) {
  UINT64 Size;
  UINTN Index;
  if (Available < KTM_RD_HEADER_SIZE || CompareMem (Data, mKtmRdMagic, 16) != 0 ||
      ReadUnaligned32 ((CONST UINT32 *)(Data + 16)) != 1 ||
      ReadUnaligned32 ((CONST UINT32 *)(Data + 20)) != KTM_RD_HEADER_SIZE) { return FALSE; }
  Size = ReadUnaligned64 ((CONST UINT64 *)(Data + 24));
  if (Size < 1024 * 1024 || Size > Available - KTM_RD_HEADER_SIZE || (Size & 511) != 0) { return FALSE; }
  for (Index = 40; Index < KTM_RD_HEADER_SIZE; Index++) { if (Data[Index] != 0) { return FALSE; } }
  *Length = (UINTN)Size;
  *Crc = ReadUnaligned32 ((CONST UINT32 *)(Data + 32));
  return TRUE;
}
