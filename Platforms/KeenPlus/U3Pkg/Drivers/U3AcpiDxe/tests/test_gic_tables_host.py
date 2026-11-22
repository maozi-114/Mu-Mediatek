#!/usr/bin/env python3
"""Exercise production table initialization using the actual Mu ACPI headers."""
from pathlib import Path
import subprocess
import tempfile

src = Path(__file__).resolve().parents[1] / 'U3AcpiDxe.c'
workspace = src.parents[5]
s = src.read_text()
layout = s[s.index('typedef struct {'):s.index('STATIC VOID\nInitHeader')]
header = s[s.index('STATIC VOID\nInitHeader'):s.index('STATIC EFI_STATUS\nInstall')]
init = s[s.index('  InitHeader (&Fadt->Header'):s.index('  Count = 0;')]
pre = r'''
#include <Uefi.h>
#include <IndustryStandard/Acpi65.h>
#include <assert.h>
#include <stdio.h>
#include <string.h>
#define CopyMem memcpy
#define DEBUG(x) do {} while(0)
'''
body = r'''
int main(void) {
  EFI_ACPI_6_5_FIXED_ACPI_DESCRIPTION_TABLE f = {0}, *Fadt = &f;
  EFI_ACPI_6_5_GENERIC_TIMER_DESCRIPTION_TABLE t = {0}, *Gtdt = &t;
  U3_MADT m = {0}, *Madt = &m;
  UINTN Index;
'''
checks = r'''
  assert(sizeof(m)==724 && m.Header.Header.Length==724);
  assert(m.Header.Header.Revision==5);
  for (Index=0; Index<8; Index++) {
    const UINT8 *p = (const UINT8 *)&m.Cpu[Index];
    UINT32 pmu, maint; UINT64 mpidr;
    assert(m.Cpu[Index].Type==11 && m.Cpu[Index].Length==80);
    assert(m.Cpu[Index].CPUInterfaceNumber==Index);
    assert(m.Cpu[Index].AcpiProcessorUid==Index);
    assert(m.Cpu[Index].Flags==1);
    memcpy(&pmu,p+20,4); memcpy(&maint,p+56,4); memcpy(&mpidr,p+68,8);
    assert(pmu==23 && maint==25);
    assert(mpidr==((Index/4)<<8 | Index%4));
    assert(m.Cpu[Index].ParkingProtocolVersion==0 && m.Cpu[Index].ParkedAddress==0);
    assert(m.Cpu[Index].GICRBaseAddress==0);
    assert(m.Cpu[Index].PhysicalBaseAddress==0 && m.Cpu[Index].GICH==0 && m.Cpu[Index].GICV==0);
    assert(m.Cpu[Index].SpeOverflowInterrupt==0);
  }
  assert((UINT8 *)&m.Distributor-(UINT8 *)&m==684);
  assert(m.Distributor.Type==12 && m.Distributor.Length==24);
  assert(m.Distributor.PhysicalBaseAddress==0xc000000 && m.Distributor.GicVersion==3);
  assert((UINT8 *)&m.Redistributor-(UINT8 *)&m==708);
  assert(m.Redistributor.Type==14 && m.Redistributor.Length==16);
  assert(m.Redistributor.DiscoveryRangeBaseAddress==0xc100000);
  assert(m.Redistributor.DiscoveryRangeLength==0x200000);
  assert(t.Header.Length==104 && t.Header.Revision==3);
  assert(t.SecurePL1TimerGSIV==29 && t.NonSecurePL1TimerGSIV==30);
  assert(t.VirtualTimerGSIV==27 && t.NonSecurePL2TimerGSIV==26);
  assert(t.SecurePL1TimerFlags==2 && t.NonSecurePL1TimerFlags==2);
  assert(t.VirtualTimerFlags==2 && t.NonSecurePL2TimerFlags==2);
  assert(t.CntControlBasePhysicalAddress==MAX_UINT64 && t.CntReadBasePhysicalAddress==MAX_UINT64);
  assert(f.ArmBootArch==1 && f.Flags==EFI_ACPI_6_5_HW_REDUCED_ACPI);
  puts("PASS: actual Acpi65 layouts, 8 UID/MPIDR, PMU23/maintenance25 offsets, GICD/GICR, GTDT, PSCI");
}
'''
with tempfile.TemporaryDirectory(prefix='u3-gic-tables-') as d:
    c, exe = Path(d)/'test.c', Path(d)/'test'
    c.write_text(pre + layout + header + body + init + checks)
    include = workspace/'Mu_Basecore'/'MdePkg'/'Include'
    subprocess.run(['gcc','-std=c11','-fshort-wchar','-Wall','-Werror','-I'+str(include),'-I'+str(include/'X64'),str(c),'-o',str(exe)],check=True)
    subprocess.run([str(exe)],check=True)
