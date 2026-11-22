#!/usr/bin/env python3
"""Exercise the real polling/data routines against scripted MMIO and time."""
from pathlib import Path
import subprocess, tempfile
s = (Path(__file__).resolve().parents[1] / 'Drivers/Storage/RooMsdcSd/RooMsdcSd.c').read_text()
helpers = s[s.index('typedef struct { UINT64 Start'):s.index('STATIC UINT32 Rca;')]
read = s[s.index('STATIC BOOLEAN CardReadyUntil'):s.index('// CLK_CFG_3')]
prefix = r'''
#include <stdint.h>
#include <stddef.h>
#include <assert.h>
typedef uint8_t UINT8; typedef uint32_t UINT32; typedef uint64_t UINT64; typedef char CHAR8; typedef int BOOLEAN;
#define STATIC static
#define CONST const
#define VOID void
#define TRUE 1
#define FALSE 0
#define DEBUG(x) ((void)0)
#define DEBUG_WARN 0
#define DEBUG_VERBOSE 0
#define REG(x) (x)
#define CMD_BITS 0x700U
#define R1_ERRORS 0xfff9a080U
static UINT64 tick;
static int mode, active, cmd, stop_seen, commands, bytes, done_sent;
static UINT32 arg, total;
static UINT64 GetPerformanceCounterProperties(UINT64 *a, UINT64 *b) { *a=0; *b=UINT64_MAX; return 1000000000; }
static UINT64 GetPerformanceCounter(void) { return tick; }
static UINT64 GetTimeInNanoSecond(UINT64 t) { return t; }
static void MicroSecondDelay(UINT32 us) { (void)us; tick += 100000; }
static UINT32 MmioRead32(UINT32 a) {
  if (a==0x3c) return mode==5 && stop_seen ? 1 : 0;
  if (a==0x40) return cmd==13 ? (mode==6 && stop_seen ? 0 : 0x900) : 0;
  if (a==0x0c) {
    if (active==1) return mode==1 && cmd==18 ? 0 : 0x100;
    if (active==2) {
      if (mode==3) return 1U<<14;
      if (mode==4) return 1U<<15;
      if (!done_sent && (mode==2 || bytes==(int)total)) { done_sent=1; return 1U<<12; }
    }
    return 0;
  }
  if (a==0x14) return active==2 && mode!=2 && bytes<(int)total ? 64 : 0;
  if (a==0x1c) { bytes+=4; return 0x44332211; }
  return 0;
}
static void MmioWrite32(UINT32 a, UINT32 v) {
  if (a==0x50) total=v*512;
  if (a==0x38) arg=v;
  if (a==0x34) { cmd=v&63; commands++; active=1; if(cmd==12) stop_seen=1; }
  if (a==0x0c && (v&CMD_BITS)) { active=(cmd==17 || cmd==18 || cmd==51) ? 2 : 0; }
}
static void MmioOr32(UINT32 a, UINT32 b) { (void)a; (void)b; }
'''
main = r'''
int main(void) {
  UINT8 buf[65537]; int m;
  for(m=0;m<=6;m++) {
    mode=m; active=cmd=stop_seen=commands=bytes=done_sent=0; tick=0; Rca=1;
    if(m==0) { assert(ReadMultiple(123,128,buf+1)); assert(bytes==65536 && stop_seen); assert(buf[1]==0x11 && buf[65536]==0x44); }
    else { assert(!ReadMultiple(123,128,buf+1)); assert(TraceReported); if(m>=5) assert(stop_seen); }
  }
  return 0;
}
'''
# Silence unused symbols only in this isolated extraction.
with tempfile.TemporaryDirectory() as t:
    c=Path(t)/'test.c'; c.write_text(prefix+helpers+'\nstatic UINT32 Rca;\n'+read+main)
    subprocess.run(['cc','-std=c11','-Wall','-Werror','-Wno-unused-function','-Wno-unused-parameter','-Wno-unused-but-set-variable',str(c),'-o',str(Path(t)/'test')],check=True)
    subprocess.run([str(Path(t)/'test')],check=True)
print('SD MMIO mock tests passed')
