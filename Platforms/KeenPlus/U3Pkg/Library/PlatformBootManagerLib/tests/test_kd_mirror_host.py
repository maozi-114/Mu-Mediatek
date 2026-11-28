#!/usr/bin/env python3
"""Host test of the U3KD:F console mirror (UART writes and events mocked)."""
from pathlib import Path
import re
import subprocess
import tempfile

src = (Path(__file__).resolve().parents[1] / 'U3KdConsoleMirror.c').read_text()
src = re.sub(r'^#include.*$', '', src, flags=re.M)
# EDK2 CHAR16 is 16-bit; host wchar_t is 32-bit, so use U"" in the test.
src = src.replace('L"', 'u"')
stub = r'''
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <uchar.h>
#include <assert.h>
#define STATIC static
#define U(s) u##s
#define CONST const
#define VOID void
#define EFIAPI
#define EFI_ERROR(s) ((s) != 0)
#define EFI_SUCCESS 0
#define EFI_NOT_READY 1
#define EVT_SIGNAL_EXIT_BOOT_SERVICES 0x80000200
#define TPL_NOTIFY 16
typedef size_t UINTN;
typedef uint8_t UINT8;
typedef uint32_t UINT32;
typedef char16_t CHAR16;
typedef int BOOLEAN;
#define TRUE 1
#define FALSE 0
typedef int EFI_STATUS;
typedef void *EFI_EVENT;
typedef struct EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL;
typedef EFI_STATUS (*EFI_TEXT_STRING)(EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *, CHAR16 *);
struct EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL { EFI_TEXT_STRING OutputString; };
typedef struct { EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *ConOut; } EFI_SYSTEM_TABLE;
typedef struct {
  EFI_STATUS (*CreateEvent)(UINT32, UINTN, void (*)(EFI_EVENT, void *), void *, EFI_EVENT *);
} EFI_BOOT_SERVICES;
static EFI_SYSTEM_TABLE st, *gST = &st;
static EFI_BOOT_SERVICES bs, *gBS = &bs;
static char uart[4096];
static UINTN uart_len;
static int core_calls;
static char last_console[4096];
static EFI_STATUS core_output(EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *This, CHAR16 *String) {
  (void)This;
  ++core_calls;
  for (UINTN i = 0; String[i]; ++i) last_console[i] = (char)String[i];
  last_console[0] = last_console[0];
  return EFI_SUCCESS;
}
static UINT32 MmioRead32(UINTN a) { assert(a == 0x11002014); return 0x60; }
static void MmioWrite32(UINTN a, UINT32 v) {
  assert(a == 0x11002000); assert(uart_len < sizeof(uart) - 1);
  uart[uart_len++] = (char)v; uart[uart_len] = 0;
}
static void (*exit_cb)(EFI_EVENT, void *);
static EFI_STATUS create_event(UINT32 type, UINTN tpl, void (*cb)(EFI_EVENT, void *),
                               void *ctx, EFI_EVENT *out) {
  assert(type == EVT_SIGNAL_EXIT_BOOT_SERVICES && tpl == TPL_NOTIFY);
  exit_cb = cb; (void)ctx; *out = (EFI_EVENT)1; return EFI_SUCCESS;
}
'''
test = r'''
int main(void) {
  static CHAR16 plain[] = u"Windows Boot Manager";
  static CHAR16 marker[] = u"U3KD:F 00000008 C000000F\r\n";
  static CHAR16 long_marker[] = u"U3KD:F 0123456789abcdef";
  bs.CreateEvent = create_event;
  st.ConOut = (EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *)calloc(1, sizeof(EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL));
  st.ConOut->OutputString = core_output;
  U3InstallKdConsoleMirror();
  assert(bs.CreateEvent == create_event);
  assert(st.ConOut->OutputString == KdMirrorOutput);
  // Non-matching strings never reach UART but still reach the real console.
  assert(st.ConOut->OutputString(st.ConOut, plain) == EFI_SUCCESS);
  assert(uart_len == 0 && core_calls == 1);
  // Matching string is mirrored once and still forwarded.
  assert(st.ConOut->OutputString(st.ConOut, marker) == EFI_SUCCESS);
  assert(strcmp(uart, "U3KD:F 00000008 C000000F\r\n") == 0);
  assert(core_calls == 2);
  // Long marker is bounded, and the real console still receives it.
  uart_len = 0; uart[0] = 0;
  assert(st.ConOut->OutputString(st.ConOut, long_marker) == EFI_SUCCESS);
  assert(strlen(uart) == 23);
  // Idempotent install: a second call must not double-wrap.
  U3InstallKdConsoleMirror();
  assert(st.ConOut->OutputString == KdMirrorOutput);
  // After ExitBootServices the hook is removed and UART is never touched again.
  exit_cb(0, NULL);
  assert(st.ConOut->OutputString == core_output);
  uart_len = 0; uart[0] = 0;
  assert(st.ConOut->OutputString(st.ConOut, marker) == EFI_SUCCESS);
  assert(uart_len == 0 && core_calls == 4);
  puts("PASS: mirror forwards all strings, mirrors only U3KD:F, bounds length,"
       " installs once, unhooks at ExitBootServices");
}
'''
with tempfile.TemporaryDirectory(prefix='u3-kdmirror-') as d:
    c, exe = Path(d) / 'test.c', Path(d) / 'test'
    c.write_text(stub + src + test)
    subprocess.run(['gcc', '-std=c11', '-Wall', '-Werror', '-Wno-unused-function',
                    '-fsanitize=address,undefined', '-o', str(exe), str(c)], check=True)
    subprocess.run([str(exe)], check=True)
