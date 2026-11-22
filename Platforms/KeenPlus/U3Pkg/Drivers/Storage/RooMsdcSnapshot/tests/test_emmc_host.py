#!/usr/bin/env python3
"""Run actual eMMC routines against fake MMIO. Not a hardware speed test."""
from pathlib import Path
import subprocess
import tempfile

source = (Path(__file__).resolve().parents[1] / 'RooMsdcSnapshot.c').read_text()
prefix = source[source.index('// Register layout'):source.index('// Fixed diagnostic limits:')]
read = source[source.index('STATIC EFI_STATUS EFIAPI\nRooRead'):source.index('STATIC UINT8 GptEntries')]
prelude = r'''
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <assert.h>
#include <string.h>
#define STATIC static
#define CONST const
#define VOID void
#define EFIAPI
#define TRUE 1
#define FALSE 0
typedef uint8_t UINT8;
typedef uint32_t UINT32;
typedef uint64_t UINT64;
typedef size_t UINTN;
typedef int BOOLEAN;
typedef UINT64 EFI_LBA;
typedef int EFI_STATUS;
#define EFI_SUCCESS 0
#define EFI_DEVICE_ERROR 1
#define EFI_INVALID_PARAMETER 2
#define EFI_NO_MEDIA 3
#define EFI_MEDIA_CHANGED 4
#define EFI_BAD_BUFFER_SIZE 5
#define EFI_NOT_READY 6
#define EFI_WRITE_PROTECTED 7
#define EFI_ERROR(x) ((x) != 0)
#define DEBUG(x) do {} while (0)
static UINT64 now;
static UINT32 irq, pos, length, commands[64], fifo_words;
static int active, fault, preflight_busy, writing, prg;
static UINT8 written[131072];
static UINT64 GetPerformanceCounterProperties(UINT64 *a, UINT64 *b) { *a=0; *b=UINT64_MAX; return 1000000000; }
static UINT64 GetPerformanceCounter(void) { now += 1000000; return now; }
static UINT64 GetTimeInNanoSecond(UINT64 t) { return t; }
static void MicroSecondDelay(UINTN us) { now += us*1000; }
static UINT32 MmioRead32(UINTN addr) {
  switch(addr - 0x11230000U) {
  case 0x0c: return irq;
  case 0x3c: return preflight_busy ? 1 : 0;
  case 0x40: if (fault == 5) return 1U << 22; if (prg > 0) { --prg; return 7U << 9; } return 0x900;
  case 0x14: return writing ? (fault == 6 ? 128U << 16 : 0) : (active && pos < length ? 64 : 0);
  case 0x1c: assert(active && pos < length); pos+=4; ++fifo_words; return 0x12345678;
  default: return 0;
  }
}
static void MmioWrite32(UINTN addr, UINT32 v) {
  switch(addr - 0x11230000U) {
  case 0x0c: irq &= ~v; break;
  case 0x50: length=v*512; break;
  case 0x18: assert(writing && pos+4<=length); written[pos++]=v; written[pos++]=v>>8; written[pos++]=v>>16; written[pos++]=v>>24; if (pos==length) { irq |= fault==7 ? 1U<<15 : 1U<<12; prg=2; } break;
  case 0x34:
    ++commands[v & 63];
    irq |= (fault == 3) ? 0 : (1U << 8);
    if ((v & 63) == 24 || (v & 63) == 25) { pos=0; writing=1; assert(v & (1U<<13)); }
    if ((v & 63) == 17) {
      pos=0; active=1; irq |= 1U << 12;
    }
    if ((v & 63) == 18) {
      pos=0;
      assert((v & (3U << 11)) == (2U << 11));
      assert((v & ((3U << 28) | (1U << 13))) == 0);
      assert(commands[23]);
      active=1;
      // Command-ready and transfer-complete can be asserted together.
      irq |= fault == 1 ? (1U << 15) : (1U << 12);
      if (fault == 2) length=512; // premature completion / short FIFO
    }
    break;
  }
}
static void MmioOr32(UINTN addr, UINT32 v) { MmioWrite32(addr, MmioRead32(addr) | v); }
'''
stubs = r'''
typedef struct { int unused; } EFI_BLOCK_IO_PROTOCOL;
static struct { BOOLEAN MediaPresent; UINT32 MediaId, BlockSize; EFI_LBA LastBlock; BOOLEAN ReadOnly; } Media = { TRUE, 1, 512, 0xffffffffULL, FALSE };
static EFI_BLOCK_IO_PROTOCOL BlockIo;
static BOOLEAN IoFailed, WriteGate;
static UINT64 WriteRequests, WriteBytes, WriteErrors, NextWriteStats = 8ULL*1024*1024;
static BOOLEAN AcquireIo(void) { return TRUE; }
static void ReleaseIo(void) {}
static BOOLEAN ReadSector(UINT32 lba, UINT8 *buf) { UINT32 r; return SendCommand(13U | (1U<<7),1U<<16,&r) && CardReady(r) && ReadBlock(17,lba,buf); }
'''
tests = r'''
static void reset(int f) {
  now=0; irq=pos=length=fifo_words=0; active=preflight_busy=IoFailed=writing=prg=0; fault=f; WriteGate=TRUE; Media.ReadOnly=FALSE;
  memset(commands,0,sizeof commands);
  ReadRequests=ReadBytes=ReadNs=ReadErrors=Cmd17Count=Cmd18Count=0;
}
int main(void) {
  UINT8 buf[131072 + 2];
  reset(0); memset(buf,0,sizeof buf);
  assert(RooRead(&BlockIo,1,1024,65536,buf+1)==EFI_SUCCESS);
  assert(commands[23]==1 && commands[18]==1 && commands[13]==2);
  assert(pos==65536 && fifo_words==16384 && ReadBytes==65536);
  assert(buf[0]==0 && buf[65537]==0);
  assert(buf[1]==0x78 && buf[2]==0x56 && buf[3]==0x34 && buf[4]==0x12);
  reset(0); assert(RooRead(&BlockIo,1,1024,131072,buf+1)==EFI_SUCCESS);
  assert(commands[18]==2 && commands[23]==2 && ReadBytes==131072);
  reset(0); assert(RooRead(&BlockIo,1,1024,512,buf+1)==EFI_SUCCESS);
  assert(commands[17]==1 && commands[18]==0);
  reset(0); assert(RooRead(&BlockIo,1,1024,66048,buf+1)==EFI_SUCCESS);
  assert(commands[18]==1 && commands[17]==1 && ReadBytes==66048);
  reset(1); assert(RooRead(&BlockIo,1,1024,1024,buf)==EFI_DEVICE_ERROR);
  assert(IoFailed && ReadBytes==0 && ReadErrors==1);
  { UINT32 n=commands[18]; assert(RooRead(&BlockIo,1,1024,1024,buf)==EFI_DEVICE_ERROR); assert(commands[18]==n); }
  reset(2); assert(!ReadMultiple(1024,2,buf)); assert(now>=2000000000ULL);
  reset(3); assert(!ReadMultiple(1024,2,buf)); assert(now>=1000000000ULL);
  reset(5); assert(!ReadMultiple(1024,2,buf)); assert(commands[18]==0);
  reset(0); preflight_busy=1; assert(!ReadMultiple(1024,2,buf)); assert(commands[18]==0);
  reset(0); assert(!ReadMultiple(1024,129,buf)); assert(commands[18]==0);
  reset(0); assert(RooRead(&BlockIo,1,0xffffffffULL,1024,buf)==EFI_INVALID_PARAMETER);
  assert(commands[18]==0);
  reset(0); assert(RooRead(&BlockIo,1,0,513,buf)==EFI_BAD_BUFFER_SIZE);
  assert(RooRead(&BlockIo,1,0,0,NULL)==EFI_SUCCESS);
  assert(RooRead(&BlockIo,1,0,512,NULL)==EFI_INVALID_PARAMETER);
  reset(0); assert(!ReadMultiple(1024,1,buf));
  reset(0); for (int i=0;i<65536;i++) buf[i+1]=(UINT8)i;
  assert(RooWrite(&BlockIo,1,PE_FIRST,512,buf+1)==EFI_SUCCESS);
  assert(commands[24]==1 && !memcmp(buf+1,written,512) && commands[13]>=4);
  reset(0); assert(RooWrite(&BlockIo,1,PE_FIRST+PE_BLOCKS-128,65536,buf+1)==EFI_SUCCESS);
  assert(commands[25]==1 && commands[23]==1 && !memcmp(buf+1,written,65536));
  reset(0); assert(RooWrite(&BlockIo,1,PE_FIRST-1,512,buf)==EFI_WRITE_PROTECTED);
  assert(RooWrite(&BlockIo,1,PE_FIRST+PE_BLOCKS-1,1024,buf)==EFI_WRITE_PROTECTED);
  assert(RooWrite(&BlockIo,1,0,0,NULL)==EFI_SUCCESS && commands[13]==0);
  WriteGate=FALSE; assert(RooWrite(&BlockIo,1,PE_FIRST,512,buf)==EFI_WRITE_PROTECTED && commands[13]==0);
  reset(6); assert(RooWrite(&BlockIo,1,PE_FIRST,512,buf)==EFI_DEVICE_ERROR && IoFailed);
  assert(RooFlush(&BlockIo)==EFI_DEVICE_ERROR);
  reset(7); assert(RooWrite(&BlockIo,1,PE_FIRST,512,buf)==EFI_DEVICE_ERROR && IoFailed);
  reset(5); assert(RooWrite(&BlockIo,1,PE_FIRST,512,buf)==EFI_DEVICE_ERROR && IoFailed && commands[24]==0);
  reset(0); prg=2; assert(RooFlush(&BlockIo)==EFI_SUCCESS && commands[13]==3);
  puts("PASS: production read/write, unaligned bytes, bounds, FIFO timeout, R1/data errors, PRG, flush, fail-closed");
}
'''
with tempfile.TemporaryDirectory(prefix='u3-emmc-host-') as d:
    c = Path(d) / 'test.c'
    exe = Path(d) / 'test'
    c.write_text(prelude + prefix + stubs + read + tests)
    subprocess.run(['gcc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter', '-fsanitize=undefined', '-o', str(exe), str(c)], check=True)
    subprocess.run([str(exe)], check=True)
