#include <Library/DebugLib.h>
#include <Library/BaseLib.h>
#include <Library/ConfigurationMapLib.h>
#include <Library/ConfigurationMapHelperLib.h>
#include <Library/MemoryMapHelperLib.h>
#include <Library/SerialPortLib.h>

#include "ShimLibraries/EFIShim.h"
#include "ShimLibraries/EFISerialPort.h"
#include "ShimLibraries/EFIUefiConfig.h"
#include "PlatformPei.h"

STATIC
EFI_STATUS
EFIAPI
KtmLocateMemoryRegionByName (
  IN CHAR8 *RegionName,
  OUT EFI_MEMORY_REGION_DESCRIPTOR *Descriptor)
{
  EFI_STATUS Status;
  Status = LocateMemoryRegionByName (RegionName, Descriptor);
  if ((RegionName != NULL) && !AsciiStriCmp (RegionName, "CPU_Vectors")) {
    DEBUG ((EFI_D_WARN, "KTM R3 vector call: %r\n", Status));
    if (!EFI_ERROR (Status) && (Descriptor != NULL)) {
      DEBUG ((EFI_D_WARN, "KTM R3 vector addr: 0x%lx\n", Descriptor->Address));
      DEBUG ((EFI_D_WARN, "KTM R3 vector size: 0x%lx\n", Descriptor->Length));
    }
  }
  return Status;
}

//
// UEFI Config Library
//
EFI_UEFI_CONFIG_LIBRARY
ConfigLib = {
  0x10002,
  KtmLocateMemoryRegionByName,
  LocateConfigurationEntryString,
  LocateConfigurationEntry32,
  LocateConfigurationEntry64, 
  LocateMemoryRegionByAddress
};

//
// Serial Port Library
//
EFI_SERIAL_PORT_LIBRARY
SioLib = {
  0x10001,
  SerialPortRead,
  SerialPortWrite,
  SerialPortPoll,
  SerialPortDrain,
  SerialPortFlush,
  SerialPortControl,
  SerialPortSetAttributes
};

EFI_STATUS
ShimInstallLib (
  IN CHAR8  *LibName,
  IN UINT32  LibVersion,
  IN VOID   *LibIntf)
{
  return EFI_SUCCESS;
}

EFI_SHIM_LIBRARY_INSTANCE_DATA
gShimLibraryInstanceData[] = {
  // Library Instance Name, Library Instance Pointer
  {"UEFI Config Lib", &ConfigLib},
  {"SerialPort Lib",  &SioLib}
};

EFI_STATUS
ShimLoadLib (
  IN  CHAR8   *LibName,
  IN  UINT32   LibVersion,
  OUT VOID   **LibIntf)
{
  // Very Parameters
  if (LibName == NULL || LibIntf == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  // Go thru each Shim Library Instance
  for (UINT8 i = 0; i < ARRAY_SIZE (gShimLibraryInstanceData); i++) {
    // Compare Library Instance Names
    if (AsciiStriCmp (LibName, gShimLibraryInstanceData[i].LibName)) {
      continue;
    }

    // Pass Library Instance
    if (!AsciiStriCmp (LibName, "UEFI Config Lib")) {
      DEBUG ((EFI_D_WARN, "KTM R3 cfg load rev: 0x%x\n", LibVersion));
      DEBUG ((EFI_D_WARN, "KTM R3 cfg table: %p\n", gShimLibraryInstanceData[i].LibIntf));
      DEBUG ((EFI_D_WARN, "KTM R3 cfg getter: %p\n", KtmLocateMemoryRegionByName));
    }
    *LibIntf = gShimLibraryInstanceData[i].LibIntf;

    return EFI_SUCCESS;
  }

  return EFI_NOT_FOUND;
}
