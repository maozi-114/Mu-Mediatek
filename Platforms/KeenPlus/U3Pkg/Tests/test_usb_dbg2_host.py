#!/usr/bin/env python3
"""Exercise the production DBG2 publisher with real UEFI/ACPI headers."""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
workspace = root.parents[2]
source = root / 'Drivers/RooUsbDevice/U3UsbDbg2.c'
test = r'''
#include <Uefi.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Protocol/AcpiTable.h>
#include <assert.h>
#include <string.h>
#include <stdio.h>
#define ZeroMem(b,n) memset((b),0,(n))
#define CopyMem(d,s,n) memcpy((d),(s),(n))
#undef DEBUG
#define DEBUG(x) do {} while (0)
#include "SOURCE"
EFI_GUID gEfiAcpiTableProtocolGuid;
static EFI_BOOT_SERVICES Services;
EFI_BOOT_SERVICES *gBS = &Services;
static EFI_ACPI_TABLE_PROTOCOL Acpi;
static int Found = 0, Installed = 0;
static EFI_STATUS InstallStatus;
static EFI_STATUS EFIAPI Locate(EFI_GUID *Guid, VOID *Registration, VOID **Result) {
  (void)Registration;
  assert(Guid == &gEfiAcpiTableProtocolGuid);
  if (!Found) return EFI_NOT_FOUND;
  *Result = &Acpi;
  return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI Install(EFI_ACPI_TABLE_PROTOCOL *This, VOID *Buffer, UINTN Size, UINTN *Key) {
  U3_USB_DBG2 *t = Buffer;
  UINT8 sum = 0;
  assert(This == &Acpi && Size == 84);
  assert(t->Header.Header.Signature == SIGNATURE_32('D','B','G','2'));
  assert(t->Header.Header.Length == Size && t->Header.Header.Revision == 0);
  assert(t->Header.OffsetDbgDeviceInfo == 44 && t->Header.NumberDbgDeviceInfo == 1);
  assert(t->Device.Length == 40 && t->Device.NumberofGenericAddressRegisters == 1);
  assert(t->Device.BaseAddressRegisterOffset == 22 && t->Device.AddressSizeOffset == 34);
  assert(t->Device.NameSpaceStringOffset == 38 && t->Device.NameSpaceStringLength == 2);
  assert(t->Device.PortType == 0x8003 && t->Device.PortSubtype == 0x0721);
  assert(t->Register.AddressSpaceId == 0 && t->Register.Address == 0x11200000);
  assert(t->RegisterLength == 0x10000 && t->Namespace[0] == '.' && t->Namespace[1] == 0);
  for (UINTN i=0;i<Size;i++) sum = (UINT8)(sum + ((UINT8 *)Buffer)[i]);
  assert(sum == 0);
  Installed++;
  *Key = 1;
  return InstallStatus;
}
int main(void) {
  Services.LocateProtocol = Locate;
  Acpi.InstallAcpiTable = Install;
  assert(U3UsbPublishDbg2() == EFI_NOT_FOUND && Installed == 0);
  Found = 1;
  InstallStatus = EFI_OUT_OF_RESOURCES;
  assert(U3UsbPublishDbg2() == EFI_OUT_OF_RESOURCES && Installed == 1);
  InstallStatus = EFI_SUCCESS;
  assert(U3UsbPublishDbg2() == EFI_SUCCESS && Installed == 2);
  puts("PASS: production DBG2 offsets, MMIO resource, checksum, protocol and install failures");
  return 0;
}
'''
with tempfile.TemporaryDirectory(prefix='u3-usb-dbg2-') as temp:
    c, exe = Path(temp)/'test.c', Path(temp)/'test'
    c.write_text(test.replace('"SOURCE"', '"' + str(source) + '"'))
    inc = workspace/'Mu_Basecore/MdePkg/Include'
    subprocess.run(['gcc', '-std=c11', '-fshort-wchar', '-Wall', '-Wextra', '-Werror',
                    '-I'+str(inc), '-I'+str(inc/'X64'), str(c), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
