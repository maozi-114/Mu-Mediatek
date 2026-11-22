#!/usr/bin/env python3
"""Host test of EBS wrapper lifetime and retry; sysreg reads are mocked."""
from pathlib import Path
import re
import subprocess
import tempfile

src = (Path(__file__).resolve().parents[1] / 'U3HandoffProbe.c').read_text()
src = re.sub(r'^#include.*$', '', src, flags=re.M)
src = re.sub(r'__asm__ volatile \("mrs %0, [^"]+" : "=r" \((\w+)\)\);', r'\1 = 0;', src)
stub = r'''
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <assert.h>
#define STATIC static
#define CONST const
#define VOID void
#define EFIAPI
#define EFI_ERROR(s) ((s) != 0)
typedef size_t UINTN;
typedef uint64_t UINT64;
typedef uint8_t UINT8;
typedef uint32_t UINT32;
typedef char CHAR8;
typedef void *EFI_HANDLE;
typedef int EFI_STATUS;
typedef EFI_STATUS (*EFI_EXIT_BOOT_SERVICES)(EFI_HANDLE,UINTN);
typedef struct { UINT32 CRC32; UINTN HeaderSize; } HDR;
typedef struct {
  HDR Hdr;
  EFI_EXIT_BOOT_SERVICES ExitBootServices;
  EFI_STATUS (*CalculateCrc32)(void *,UINTN,UINT32 *);
} EFI_BOOT_SERVICES;
static EFI_BOOT_SERVICES bs, *gBS;
static int fail_exit, call_count;
static char output[16384];
static UINTN out_count;
static UINT32 MmioRead32(UINTN a) { return a == 0x11002014 ? 0x60 : 0; }
static void MmioWrite32(UINTN a,UINT32 v) {
 assert(a == 0x11002000); assert(out_count < sizeof(output)-1);
 output[out_count++]=(char)v; output[out_count]=0;
}
static UINTN AsciiSPrint(char *b,UINTN n,const char *format,...) {
 // Format conversion is supplied by EDK2 in firmware, not libc printf.
 (void)format; snprintf(b,n,"snapshot\r\n"); return strlen(b);
}
static EFI_STATUS crc(void *p,UINTN n,UINT32 *v) {
 assert(p==&bs && n==sizeof(bs)); *v=1234; return 0;
}
static EFI_STATUS core(EFI_HANDLE h,UINTN k) {
 (void)h; assert(k==42); ++call_count;
 if(fail_exit) return 2;
 memset(&bs,0,sizeof(bs)); gBS=NULL; return 0;
}
'''
test = r'''
int main(void) {
 gBS=&bs; bs.Hdr.HeaderSize=sizeof(bs); bs.ExitBootServices=core; bs.CalculateCrc32=crc;
 U3InstallHandoffProbe(); assert(bs.Hdr.CRC32==1234);
 EFI_EXIT_BOOT_SERVICES exit_fn=bs.ExitBootServices;
 U3InstallHandoffProbe(); assert(mOriginalExitBootServices==core);
 fail_exit=1; assert(exit_fn(NULL,42)==2); assert(gBS==&bs);
 assert(strstr(output,"CORE_RETURN_SUCCESS")==NULL);
 fail_exit=0; assert(exit_fn(NULL,42)==0); assert(gBS==NULL);
 assert(call_count==2);
 assert(strstr(output,"CORE_RETURN_SUCCESS")!=NULL);
 assert(strstr(output,"RETURN_TO_LOADER")!=NULL);
 puts("PASS: EBS retry, CRC update, success after gBS/table zeroed, return marker");
}
'''
with tempfile.TemporaryDirectory(prefix='u3-handoff-') as d:
    c, exe = Path(d)/'test.c', Path(d)/'test'
    c.write_text(stub + src + test)
    subprocess.run(['gcc','-std=c11','-Wall','-Werror','-Wno-unused-but-set-variable','-fsanitize=undefined','-o',str(exe),str(c)],check=True)
    subprocess.run([str(exe)],check=True)
