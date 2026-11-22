#!/usr/bin/env python3
"""Compile and exercise the U3 driver's actual mode initializer and QueryMode."""
from pathlib import Path
import subprocess
import tempfile

source = (Path(__file__).resolve().parents[1] / "Drivers/GraphicsConsoleDxe/GraphicsConsole.c").read_text()
init = source[source.index("EFI_STATUS\nInitializeGraphicsConsoleTextMode ("):source.index("\n}", source.index("EFI_STATUS\nInitializeGraphicsConsoleTextMode (")) + 2]
query_start = source.index("EFI_STATUS\nEFIAPI\nGraphicsConsoleConOutQueryMode (")
query = source[query_start:source.index("\n}", query_start) + 2]
prefix = r"""
#include <stdint.h>
#include <stdlib.h>
#include <assert.h>
#include <stdio.h>
typedef size_t UINTN; typedef uint32_t UINT32; typedef intptr_t INTN;
typedef int EFI_STATUS; typedef int EFI_TPL;
#define IN
#define OUT
#define EFIAPI
#define EFI_GLYPH_WIDTH 8
#define EFI_GLYPH_HEIGHT 19
#define EFI_SUCCESS 0
#define EFI_INVALID_PARAMETER 1
#define EFI_OUT_OF_RESOURCES 2
#define EFI_UNSUPPORTED 3
#define TPL_NOTIFY 1
#define ASSERT assert
#define AllocateZeroPool(n) calloc(1,n)
#define DEBUG_CODE_BEGIN() if (0) {
#define DEBUG_CODE_END() }
#define DEBUG(x) ((void)0)
#define DEBUG_INFO 0
typedef struct { UINTN Columns, Rows; INTN DeltaX, DeltaY; UINT32 GopWidth, GopHeight, GopModeNumber; } GRAPHICS_CONSOLE_MODE_DATA;
GRAPHICS_CONSOLE_MODE_DATA mGraphicsConsoleModeData[] = {{100,31,0,0,0,0,0},{128,40,0,0,0,0,0},{160,42,0,0,0,0,0},{240,56,0,0,0,0,0},{0,0,0,0,0,0,0}};
typedef struct { int MaxMode; } TEXT_MODE;
typedef struct { TEXT_MODE *Mode; } EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL;
typedef struct { GRAPHICS_CONSOLE_MODE_DATA *ModeData; } GRAPHICS_CONSOLE_DEV;
GRAPHICS_CONSOLE_DEV device;
#define GRAPHICS_CONSOLE_CON_OUT_DEV_FROM_THIS(x) (&device)
static EFI_TPL raise_tpl(EFI_TPL x) {return x;}
static void restore_tpl(EFI_TPL x) {(void)x;}
struct { EFI_TPL (*RaiseTPL)(EFI_TPL); void (*RestoreTPL)(EFI_TPL); } boot = {raise_tpl,restore_tpl}, *gBS=&boot;
"""
test = r"""
int main(void) {
  const unsigned dims[][2] = {{480,640},{640,480},{800,600},{7,640},{480,18}};
  for (unsigned k=0;k<5;k++) {
    UINTN count=0; GRAPHICS_CONSOLE_MODE_DATA *m=NULL;
    EFI_STATUS s=InitializeGraphicsConsoleTextMode(dims[k][0],dims[k][1],7,&count,&m);
    if (k>=3) {assert(s==EFI_UNSUPPORTED); continue;}
    assert(s==EFI_SUCCESS && count>=2);
    TEXT_MODE tm={(int)count}; EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL output={&tm}; device.ModeData=m;
    assert(m[0].Columns==(k==0?60:80)); assert(m[0].Rows==(k==0?33:25));
    for (UINTN i=0;i<count;i++) {
      UINTN cols=0,rows=0; s=GraphicsConsoleConOutQueryMode(&output,i,&cols,&rows);
      if (!m[i].Columns || !m[i].Rows) { assert(s==EFI_UNSUPPORTED); continue; }
      assert(s==EFI_SUCCESS && cols==m[i].Columns && rows==m[i].Rows);
      assert(m[i].DeltaX>=0 && m[i].DeltaY>=0);
      assert((UINTN)m[i].DeltaX+cols*8<=dims[k][0]);
      assert((UINTN)m[i].DeltaY+rows*19<=dims[k][1]);
      assert(m[i].GopWidth==dims[k][0] && m[i].GopHeight==dims[k][1] && m[i].GopModeNumber==7);
    }
    assert(m[1].Columns==0 && m[1].Rows==0);
    UINTN c,r; assert(GraphicsConsoleConOutQueryMode(&output,count,&c,&r)==EFI_UNSUPPORTED);
    free(m);
  }
  puts("console mode initializer/query bounds: PASS");
}
"""
with tempfile.TemporaryDirectory() as d:
    c=Path(d)/"test.c"; exe=Path(d)/"test"; c.write_text(prefix+init+"\n"+query+test)
    subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", str(c), "-o", str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
