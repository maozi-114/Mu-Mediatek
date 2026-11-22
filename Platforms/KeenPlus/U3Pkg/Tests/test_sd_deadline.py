#!/usr/bin/env python3
"""Compile the driver's actual deadline helpers with a deterministic counter."""
from pathlib import Path
import subprocess
import tempfile

source = (Path(__file__).resolve().parents[1] / 'Drivers/Storage/RooMsdcSd/RooMsdcSd.c').read_text()
helpers = source[source.index('typedef struct { UINT64 Start'):source.index('#define CMD_NS')]
program = r'''
#include <stdint.h>
#include <assert.h>
typedef uint64_t UINT64;
typedef int BOOLEAN;
#define STATIC static
#define CONST const
#define TRUE 1
#define FALSE 0
static UINT64 a, b, now;
static UINT64 GetPerformanceCounterProperties(UINT64 *x, UINT64 *y) { *x=a; *y=b; return 1000000000; }
static UINT64 GetPerformanceCounter(void) { return now; }
static UINT64 GetTimeInNanoSecond(UINT64 x) { return x; }
''' + helpers + r'''
int main(void) {
  SD_DEADLINE d;
  a=0; b=99; now=95; d=Deadline(10); now=4; assert(ElapsedNs(&d)==9 && !Expired(&d)); now=5; assert(Expired(&d));
  a=99; b=0; now=4; d=Deadline(10); now=95; assert(ElapsedNs(&d)==9 && !Expired(&d)); now=94; assert(Expired(&d));
  a=0; b=99; now=10; d=Deadline(10); now=25; assert(Expired(&d));
  return 0;
}
'''
with tempfile.TemporaryDirectory() as tmp:
    c = Path(tmp) / 'test.c'
    c.write_text(program)
    subprocess.run(['cc', '-std=c11', '-Wall', '-Werror', str(c), '-o', str(Path(tmp)/'test')], check=True)
    subprocess.run([str(Path(tmp)/'test')], check=True)
print('SD counter deadline tests passed')
