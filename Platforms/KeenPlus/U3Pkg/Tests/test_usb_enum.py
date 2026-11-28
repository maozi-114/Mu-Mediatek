#!/usr/bin/env python3
"""Compile and execute actual diagnostic EP0 source, not a Python USB model."""
import pathlib
import subprocess
import tempfile

source = pathlib.Path(__file__).resolve().parents[1] / 'Drivers/RooUsbDevice/U3UsbEnumTest.c'
with tempfile.TemporaryDirectory() as tmp:
    p = pathlib.Path(tmp)
    (p / 'Library').mkdir()
    (p / 'Uefi.h').write_text('''#include <stdint.h>
#include <stddef.h>
typedef void VOID; typedef uint8_t UINT8; typedef uint16_t UINT16;
typedef uint32_t UINT32; typedef uint64_t UINT64; typedef int BOOLEAN;
#define STATIC static
#define CONST const
#define TRUE 1
#define FALSE 0
''')
    (p / 'Library/IoLib.h').write_text('''UINT8 MmioRead8(UINT32); UINT16 MmioRead16(UINT32);
void MmioWrite8(UINT32,UINT8); void MmioWrite16(UINT32,UINT16);
''')
    (p / 'Library/TimerLib.h').write_text('''UINT64 GetPerformanceCounter(void);
UINT64 GetPerformanceCounterProperties(UINT64 *,UINT64 *);
UINT64 GetTimeInNanoSecond(UINT64); void MicroSecondDelay(unsigned long);
''')
    (p / 'Library/DebugLib.h').write_text('#define DEBUG_ERROR 1\n#define DEBUG(x) ((void)0)\n')
    harness = r'''
#include <assert.h>
#include <string.h>
#include <stdio.h>
#define U3_USB_ENUM_SELF_TEST 1
#include "SOURCE"
static UINT8 power=0x21, indexv=7, address, events, devctl=0x98;
static UINT16 csr, txe, rxe; static UINT8 usbe;
static UINT8 in[256], out[256]; static unsigned ip, count, op;
static UINT64 clockv; static unsigned delays, counter_bad, counter_down, host_pending;
UINT8 MmioRead8(UINT32 a) {
 switch(a-BASE) {
 case 0:return address;case 1:return power;case 0x0e:return indexv;
 case 0x0a:return events;
 case 0x60:return devctl;case 0x18:assert(indexv==0);return count;
 case 0x20:assert(indexv==0 && ip<count);return in[ip++];
 default:assert(0);return 0;
 }
}
UINT16 MmioRead16(UINT32 a) {
 switch(a-BASE) {case 0x12:assert(!indexv);return csr;case 2:case 4:return 0;default:assert(0);return 0;}
}
void MmioWrite8(UINT32 a,UINT8 v) {
 switch(a-BASE) {case 0:address=v;break;case 1:power=v;break;case 0x0e:indexv=v;break;
 case 0x0b:usbe=v;break;
 case 0x0a:events&=(UINT8)~v;break;case 0x20:assert(!indexv && op<sizeof out);out[op++]=v;break;
 default:assert(0);}
}
void MmioWrite16(UINT32 a,UINT16 v) {
 switch(a-BASE) {
 case 2: return; case 4: return; case 6:txe=v;return;case 8:rxe=v;return;
 case 0x12:
  assert(!indexv);
  if(v&ACKRX) {csr&=~RXREADY;count=ip=0;}
  if(v&ACKSETUP) csr&=~SETUPEND;
  if(v&FLUSH) {csr=0;op=0;return;}
  /* CSR0 command semantics, DATAEND held until mock host status ACK. */
  csr=(csr&(RXREADY|SETUPEND))|(v&(TXREADY|DATAEND|SENDSTALL));return;
 default:assert(0);
 }
}
UINT64 GetPerformanceCounterProperties(UINT64 *f,UINT64 *l) {*f=counter_down?~0ULL:0;*l=counter_down?0:~0ULL;return 1000000;}
UINT64 GetPerformanceCounter(void) {return counter_down?~0ULL-clockv:clockv;}
UINT64 GetTimeInNanoSecond(UINT64 t) {return t*1000;}
void MicroSecondDelay(unsigned long n) {
 if(!counter_bad)clockv+=n;
 ++delays;
 if(host_pending && delays==1) {
  UINT8 p[8]={0,5,99,0,0,0,0,0};memcpy(in,p,8);count=8;ip=0;csr=RXREADY;
 }
 if(host_pending && delays>2) assert(!address && csr==DATAEND);
}
static void setup(ENUM_STATE *s,unsigned type,unsigned req,unsigned val,unsigned idx,unsigned len) {
 UINT8 p[8]={type,req,val,val>>8,idx,idx>>8,len,len>>8};
 memcpy(in,p,8);count=8;ip=0;csr=RXREADY;op=0;EnumPoll(s);
}
static void ack(void) {csr=0;op=0;}
static void clean(ENUM_STATE *s) {
 EnumCleanup(s,7);assert(!(power&0x40) && !address && !txe && !rxe && !usbe && indexv==7);
 assert(!s->Configuration && !s->Sending && !s->Pending && !csr);
}
int main(void) {
 ENUM_STATE s={0};
 setup(&s,0,5,42,0,0);assert(s.Pending==1 && !address && csr==DATAEND);
 EnumPoll(&s);assert(!address && s.Pending); /* no premature address on TXREADY=0 */
 ack();EnumPoll(&s);assert(address==42 && !s.Pending);
 setup(&s,0x80,6,0x100,0,8);assert(s.Sending && !op);
 EnumPoll(&s);assert(op==8 && out[0]==18 && out[1]==1 && out[7]==64 && csr==(TXREADY|DATAEND));
 ack();setup(&s,0x80,6,0x100,0,255);EnumPoll(&s);
 assert(op==18 && out[8]==255 && out[9]==255 && out[10]==1 && out[11]==0);
 ack();setup(&s,0x80,6,0x200,0,255);EnumPoll(&s);
 assert(op==18 && out[2]==18 && out[13]==0 && out[14]==0xff);
 ack();setup(&s,0x80,6,0x300,0,255);EnumPoll(&s);assert(op==4 && out[2]==9 && out[3]==4);
 ack();setup(&s,0x80,6,0x302,0x409,255);EnumPoll(&s);assert(op==26 && out[0]==op && out[1]==3);
 ack();setup(&s,0,9,1,0,0);assert(!s.Configuration && s.Pending==2);
 EnumPoll(&s);assert(!s.Configuration);ack();EnumPoll(&s);assert(s.Configuration==1);
 setup(&s,0x80,8,0,0,1);EnumPoll(&s);assert(op==1 && out[0]==1);
 ack();setup(&s,0x80,0,0,0,2);EnumPoll(&s);assert(op==2 && !out[0] && !out[1]);
 ack();setup(&s,0x81,0,0,0,2);EnumPoll(&s);assert(op==2 && !out[0]);
 ack();setup(&s,0x82,0,0,0x80,2);EnumPoll(&s);assert(op==2);
 ack();setup(&s,0x21,0x22,1,0,0);assert(csr==SENDSTALL && !s.Pending);
 csr=SENTSTALL;EnumPoll(&s);assert(!csr);
 setup(&s,0,5,128,0,0);assert(csr==SENDSTALL);
 setup(&s,0x80,6,0x600,0,10);EnumPoll(&s);assert(op==10 && out[1]==6 && out[7]==64);
 ack();setup(&s,0x80,6,0x700,0,255);EnumPoll(&s);assert(op==18 && out[1]==7 && out[2]==18);
 ack();setup(&s,0x80,6,0x800,0,10);assert(csr==SENDSTALL);
 setup(&s,0x80,6,0x301,0,10);assert(csr==SENDSTALL); /* wrong language */
 setup(&s,0x80,8,0,1,1);assert(csr==SENDSTALL);
 setup(&s,0,9,2,0,0);assert(csr==SENDSTALL);
 /* Abort pending status with SETUPEND, never commit address. */
 s.Configuration=0;setup(&s,0,5,55,0,0);csr=SETUPEND;EnumPoll(&s);assert(address==42 && !s.Pending);
 setup(&s,0,5,55,0,0);events=4;EnumPoll(&s);
 assert(!address && !s.Configuration && !s.Pending && !s.Sending && s.Resets==1);
 /* Malformed setup, reset in data phase, and disconnect. */
 count=7;csr=RXREADY;EnumPoll(&s);assert(csr==SENDSTALL);
 setup(&s,0x80,6,0x100,0,18);events=4;EnumPoll(&s);assert(!s.Sending);
 s.Configuration=1;address=12;events=0x20;EnumPoll(&s);assert(!s.Configuration && !address);
 /* Exercise multi-packet and terminating ZLP machinery with actual source. */
 {UINT8 d[128]={0};EnumReply(&s,d,128,255);EnumPoll(&s);assert(op==64 && csr==TXREADY);
 ack();EnumPoll(&s);assert(op==64 && csr==TXREADY);ack();EnumPoll(&s);assert(op==0 && csr==(TXREADY|DATAEND));}
 clean(&s);
 U3UsbRunEnumTest();assert(delays==150000 && clockv==15000000);clean(&s);
 clockv=0;delays=0;counter_down=1;U3UsbRunEnumTest();assert(delays==150000);clean(&s);
 clockv=0;delays=0;counter_bad=1;U3UsbRunEnumTest();assert(delays==150000);clean(&s);
 delays=0;clockv=0;counter_bad=0;counter_down=0;host_pending=1;
 U3UsbRunEnumTest();assert(delays==150000);clean(&s);host_pending=0;
 delays=0;devctl=0x9c;U3UsbRunEnumTest();assert(!delays);clean(&s);
 puts("production EP0 descriptors/deferred status/stall/reset/timeout/cleanup: PASS");
}
'''.replace('SOURCE', str(source))
    (p / 'test.c').write_text(harness)
    subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-fsanitize=undefined',
                    '-I', str(p), str(p / 'test.c'), '-o', str(p / 'test')], check=True)
    subprocess.run([str(p / 'test')], check=True)
    # OFF builds compile no descriptor/state machine/attachment marker.
    subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-I', str(p),
                    '-c', str(source), '-o', str(p / 'disabled.o')], check=True)
    assert b'ffff:0001 EP0 attached' not in (p / 'disabled.o').read_bytes()
