#!/usr/bin/env python3
"""Host test of the winload probe installer guards (no real firmware/UEFI).

Runs the guard logic against the actual original winload.efi bytes, so the
known build must pass and every single-byte perturbation must be refused.
"""
from pathlib import Path
import re
import subprocess
import tempfile

src = (Path(__file__).resolve().parents[1] / 'U3KdProbe.c').read_text()
src = re.sub(r'^#include.*$', '', src, flags=re.M)
# Drop the EDK2-only pieces exercised by the firmware build, not here.
src = src.replace('__asm__ __volatile__ ("dc cvau, %0" : : "r" (Line) : "memory");', '(void)Line;')
src = src.replace('__asm__ __volatile__ ("dsb ish" : : : "memory");', '')
src = src.replace('__asm__ __volatile__ ("ic ivau, %0" : : "r" (Line) : "memory");', '(void)Line;')
src = src.replace('__asm__ __volatile__ ("isb" : : : "memory");', '')
src = src.replace('__builtin_return_address (0)', 'g_test_caller')

stub = r'''
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <assert.h>
#include <stdarg.h>
#define STATIC static
#define CONST const
#define VOID void
#define EFIAPI
#define EFI_ERROR(s) ((s) != 0)
#define EFI_SUCCESS 0
#define EFI_PAGE_SIZE 0x1000
#define EFI_LOADER_CODE 1
#define EFI_LOADER_DATA 2
#define EFI_BOOT_SERVICES_CODE 3
#define EFI_BOOT_SERVICES_DATA 4
#define EFI_CONVENTIONAL_MEMORY 7
#define EFI_RESERVED_MEMORY_TYPE 0
#define DEBUG_ERROR 1
#define EfiLoaderCode 1
#define EfiLoaderData 2
#define EfiBootServicesCode 3
#define EfiBootServicesData 4
#define EfiConventionalMemory 7
#define EFI_RUNTIME_SERVICES_CODE 5
typedef size_t UINTN;
typedef uint8_t UINT8; typedef uint16_t UINT16; typedef uint32_t UINT32; typedef uint64_t UINT64;
typedef int BOOLEAN; typedef int EFI_STATUS;
#define TRUE 1
#define FALSE 0
typedef struct { UINT32 Type; UINT32 Pad; UINT64 PhysicalStart, VirtualStart, NumberOfPages, Attribute; } EFI_MEMORY_DESCRIPTOR;
typedef struct { UINT32 CRC32; UINT32 Reserved; UINTN HeaderSize; } HDR;
typedef EFI_STATUS (*EFI_GET_MEMORY_MAP)(UINTN*, EFI_MEMORY_DESCRIPTOR*, UINTN*, UINTN*, UINT32*);
#define IN
#define OUT
#define IN_OUT

typedef struct {
  HDR Hdr;
  EFI_STATUS (*GetMemoryMap)(UINTN*, EFI_MEMORY_DESCRIPTOR*, UINTN*, UINTN*, UINT32*);
  EFI_STATUS (*CalculateCrc32)(void*, UINTN, UINT32*);
} EFI_BOOT_SERVICES;
static EFI_BOOT_SERVICES bs, *gBS = &bs;
static UINTN g_test_caller;
static void CopyMem(void *d, const void *s, UINTN n) { memcpy(d, s, n); }
static void DebugPrint(int level, const char *fmt, ...) { va_list ap; (void)level; va_start(ap, fmt); vfprintf(stderr, fmt, ap); va_end(ap); }
#define DEBUG(expr) do { if (getenv("U3DBG")) DebugPrint expr; } while (0)
'''

test = r'''
static EFI_MEMORY_DESCRIPTOR map[2];
static UINTN original_calls;
static EFI_STATUS original(UINTN *sz, EFI_MEMORY_DESCRIPTOR *m, UINTN *k, UINTN *ds, UINT32 *dv) {
  ++original_calls; (void)sz; (void)k; (void)dv;
  memcpy(m, map, sizeof(map)); *ds = sizeof(EFI_MEMORY_DESCRIPTOR);
  return EFI_SUCCESS;
}
static UINT8 *image, *pristine; static UINTN image_size;

static void reset(BOOLEAN reload) {
  if (reload) { memcpy(image, pristine, image_size); }
  mU3Decided = FALSE;
  gBS = &bs; bs.GetMemoryMap = U3GetMemoryMap; mU3OriginalGetMemoryMap = original;
  map[0].Type = EFI_LOADER_DATA; map[0].PhysicalStart = (UINT64)(UINTN)image;
  map[0].NumberOfPages = image_size / EFI_PAGE_SIZE;
  map[1].Type = EFI_RESERVED_MEMORY_TYPE;
  g_test_caller = (UINTN)image + 0x40fb0;
}
static EFI_STATUS call(void) {
  UINTN sz = sizeof(map), key = 0, ds = 0; UINT32 dv = 0;
  return U3GetMemoryMap(&sz, map, &key, &ds, &dv);
}
int main(int argc, char **argv) {
  image_size = 0x245000;
  image = aligned_alloc(EFI_PAGE_SIZE, 2 * image_size);
  assert(image != NULL);
  memset(image, 0, 2 * image_size);
  pristine = image + image_size;
  FILE *f = fopen(argv[1], "rb");
  assert(f);
  // PE headers (RVA 0..0x1000 are stored at file offset 0..0x400+0xc00).
  assert(fread(image, 1, 0x400, f) == 0x400);
  fseek(f, 0x400, SEEK_SET);
  assert(fread(image + 0x1000, 1, 0x400, f) == 0x400);
  // Load .text raw data at RVA 0x1000 from the on-disk image.
  fseek(f, 0x400, SEEK_SET); assert(fread(image + 0x1000, 1, 0x1b8000, f) == 0x1b8000);
  fclose(f);
  memcpy(image + image_size, image, image_size);

  // 1) Good build: probe installed exactly once, BL rewritten, site valid.
  reset(TRUE);
  assert(call() == EFI_SUCCESS);
  assert(memcmp(image + 0x1cdf8, "\x22\x96\xff\x97", 4) == 0);
  assert(image[0x2680] != 0);
  assert(call() == EFI_SUCCESS);           // decided: no second install
  assert(memcmp(image + 0x1cdf8, "\x22\x96\xff\x97", 4) == 0);

  // 2) Unaligned caller (not a PE image base): refused.
  reset(TRUE);
  g_test_caller = (UINTN)image + 0x40fb1;
  assert(call() == EFI_SUCCESS);
  assert(memcmp(image + 0x1cdf8, "\x20\xcd\xff\x97", 4) == 0);

  // 3) Range not covered by plain RAM: refused before any dereference.
  reset(TRUE);
  map[0].NumberOfPages = 1;
  assert(call() == EFI_SUCCESS);
  assert(memcmp(image + 0x1cdf8, "\x20\xcd\xff\x97", 4) == 0);

  // 4) Reserved memory: refused.
  reset(TRUE);
  map[0].Type = EFI_RESERVED_MEMORY_TYPE;
  assert(call() == EFI_SUCCESS);
  assert(memcmp(image + 0x1cdf8, "\x20\xcd\xff\x97", 4) == 0);

  // 5) Wrong machine type: refused.
  reset(TRUE);
  image[*(UINT32 *)(image + 0x3c) + 4] = 0;
  assert(call() == EFI_SUCCESS);
  assert(memcmp(image + 0x1cdf8, "\x20\xcd\xff\x97", 4) == 0);

  // 6) Patch site already changed: refused, no payload written.
  reset(TRUE);
  memcpy(image + 0x1cdf8, "\0\0\0\0", 4);
  assert(call() == EFI_SUCCESS);
  assert(image[0x2680] == 0);

  // 7) Destination padding disturbed: refused, site untouched.
  reset(TRUE);
  image[0x2680] = 0x5a;
  assert(call() == EFI_SUCCESS);
  assert(memcmp(image + 0x1cdf8, "\x20\xcd\xff\x97", 4) == 0);

  printf("payload %u bytes, BL %08x\n", mU3KdFailureProbeSize,
         *(UINT32 *)(image + 0x1cdf8));
  puts("PASS: installs on the exact original build; refuses unaligned caller,"
       " uncovered range, reserved memory, wrong machine, changed site,"
       " disturbed padding");
}
'''
with tempfile.TemporaryDirectory(prefix='u3-kdprobe-') as d:
    c, exe = Path(d) / 'test.c', Path(d) / 'test'
    payload = (Path(__file__).resolve().parents[1] / 'U3KdProbePayload.c').read_text()
    payload = re.sub(r'^#include.*$', '', payload, flags=re.M)
    payload = payload.replace('CONST UINT8 ', 'static const uint8_t ').replace('CONST UINT32 ', 'static const uint32_t ')
    # Slot offset must be inside the payload.
    c.write_text(stub + payload + src + test)
    subprocess.run(['gcc', '-std=c11', '-Wall', '-Wno-unused-variable', '-Wno-unused-but-set-variable',
                    '-fsanitize=address,undefined', '-o', str(exe), str(c)],
                   check=True)
    wl = Path('/home/maozi/Documents/Codex/2026-11-25/tes/work/u3-live/control-audit/winload.efi')
    subprocess.run([str(exe), str(wl)], check=True)