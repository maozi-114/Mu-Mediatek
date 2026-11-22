#!/usr/bin/env python3
"""Exercise production USB preparation using address/width checking MMIO mocks."""
import pathlib, subprocess, tempfile
ROOT = pathlib.Path(__file__).resolve().parents[1]
SOURCE = ROOT / 'Drivers/RooUsbDevice/RooUsbDevice.c'
with tempfile.TemporaryDirectory() as tmp:
    p = pathlib.Path(tmp)
    (p/'Library').mkdir()
    (p/'Uefi.h').write_text("""#pragma once
#include <stdint.h>
#include <stddef.h>
typedef void VOID; typedef void *EFI_HANDLE; typedef struct {int x;} EFI_SYSTEM_TABLE;
typedef uint8_t UINT8; typedef uint32_t UINT32; typedef uint16_t UINT16; typedef int BOOLEAN; typedef int EFI_STATUS; typedef unsigned EFI_TPL; typedef void *EFI_EVENT; typedef char CHAR8;
#define CONST const
#define TPL_NOTIFY 16
#define TPL_CALLBACK 8
typedef struct { uint32_t a; uint16_t b,c; uint8_t d[8]; } EFI_GUID;
#define EVT_NOTIFY_SIGNAL 0x200
#define EVT_SIGNAL_EXIT_BOOT_SERVICES 0x201
#define IN
#define EFIAPI
#define STATIC static
#define TRUE 1
#define FALSE 0
#define EFI_SUCCESS 0
#define EFI_NOT_READY 1
#define EFI_UNSUPPORTED 2
#define EFI_DEVICE_ERROR 3
#define EFI_ERROR(x) ((x)!=0)
""")
    (p/'Library/DebugLib.h').write_text('#define DEBUG_WARN 1\n#define DEBUG_ERROR 2\nvoid DebugCapture(unsigned, const char*, ...);\n#define DEBUG(x) DebugCapture x\n')
    (p/'Library/IoLib.h').write_text('#include <stdint.h>\nuint32_t MmioRead32(uint32_t); void MmioWrite32(uint32_t,uint32_t); uint8_t MmioRead8(uint32_t); uint16_t MmioRead16(uint32_t); void MmioWrite8(uint32_t,uint8_t); void MmioWrite16(uint32_t,uint16_t);\n')
    (p/'Library/TimerLib.h').write_text('void MicroSecondDelay(unsigned long);\n')
    (p/'Library/UefiBootServicesTableLib.h').write_text('typedef struct { EFI_TPL (*RaiseTPL)(EFI_TPL); void (*RestoreTPL)(EFI_TPL); EFI_STATUS (*CreateEvent)(UINT32, EFI_TPL, void *, void *, void **); EFI_STATUS (*CreateEventEx)(UINT32, EFI_TPL, void *, void *, EFI_GUID *, void **); } MOCK_BS; extern MOCK_BS *gBS;\n')
    harness = r"""
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "SOURCE"
void U3UsbRunEnumTest(void) {} /* disabled production default */
static unsigned logs, entry_logs, failures;
void DebugCapture(unsigned level, const char *fmt, ...) {assert(level==DEBUG_ERROR);++logs;if(strstr(fmt,"entry"))++entry_logs;if(strstr(fmt,"fail="))++failures;}
static unsigned io, published, ready, wacs, pending, bad_rail, bad_pll, gate_bad, phy_io, fm[5], tpl;
static EFI_TPL Raise(EFI_TPL t) { assert(t==TPL_NOTIFY && !tpl); tpl=t; return 4; }
static void Restore(EFI_TPL t) { assert(t==4 && tpl==TPL_NOTIFY); tpl=0; }
static EFI_STATUS CreateEvent(unsigned type, EFI_TPL tplv, void *fn, void *ctx, void **ev) { assert(type==EVT_SIGNAL_EXIT_BOOT_SERVICES && tplv==TPL_CALLBACK && fn!=0 && ctx==0 && ev!=0); *ev=(void *)fn; return EFI_SUCCESS; }
static EFI_STATUS CreateEventEx(unsigned type, EFI_TPL tplv, void *fn, void *ctx, EFI_GUID *guid, void **ev) { assert(type==EVT_NOTIFY_SIGNAL && tplv==TPL_CALLBACK && fn && !ctx && guid && guid->a==0x7ce88fb3 && ev); *ev=fn; return EFI_SUCCESS; }
static MOCK_BS bs={Raise,Restore,CreateEvent,CreateEventEx}; MOCK_BS *gBS=&bs;
static unsigned cfg=1U<<23, infra=1U<<8, phy[64], controller_io, detach_bad;
static uint16_t dma[8]; static uint32_t qmu[16], qgcsr=0x01ff01ff, qimr;
static int dma_hold=-1, qmu_hold=-1, qenable_hold, qirq_hold;
static int qi(uint32_t a) {
 if(a>=0x11200810 && a<=0x11200880 && !((a-0x11200810)%16)) return (a-0x11200810)/16;
 if(a>=0x11200a00 && a<=0x11200a70 && !((a-0x11200a00)%16)) return 8+(a-0x11200a00)/16;
 return -1;
}
static uint8_t power=0x70, devctl=0xa1, intrusbe=0xff, faddr=42;
static uint16_t intrtxe=0xffff, intrrxe=0xffff;
uint8_t MmioRead8(uint32_t a) {
 ++controller_io; assert(phy_io);
 switch(a) {case 0x11200001:return power;case 0x11200060:return devctl;case 0x1120000b:return intrusbe;case 0x11200000:return faddr;default:assert(0);return 0;}
}
void MmioWrite8(uint32_t a,uint8_t v) {
 ++controller_io; assert(phy_io);
 switch(a) {case 0x11200001:assert(v==0x30);if(!detach_bad)power=v;break;case 0x11200060:assert(v==0xa0);devctl=v;break;case 0x1120000b:assert(!v);intrusbe=v;break;case 0x11200000:assert(!v);faddr=v;break;default:assert(0);}
}
uint16_t MmioRead16(uint32_t a) {
 ++controller_io;assert(phy_io);
 if(a>=0x11200204 && a<=0x11200274 && !((a-0x11200204)%16)) return dma[(a-0x11200204)/16];
 if(qi(a)>=0) return qmu[qi(a)];
 assert(a==0x11200006 || a==0x11200008);return a==0x11200006?intrtxe:intrrxe;
}
void MmioWrite16(uint32_t a,uint16_t v) {
 ++controller_io;assert(phy_io && !v);
 if(a>=0x11200204 && a<=0x11200274 && !((a-0x11200204)%16)) {unsigned i=(a-0x11200204)/16;if((int)i!=dma_hold)dma[i]=0;return;}
 assert(a==0x11200006 || a==0x11200008);if(a==0x11200006)intrtxe=v;else intrrxe=v;
}

uint32_t MmioRead32(uint32_t a) {
 ++io; assert(!(a&3));
 if(qi(a)>=0) return qmu[qi(a)];
 if(a==0x11200b00) return qgcsr;
 if(a==0x11200c04) return qimr;
 if(a==0x1000dc24) { assert(tpl==TPL_NOTIFY); return ready ? (1U<<22)|(pending? (6U<<16)|(bad_rail?0:0xc000):0) : 0; }
 if(a==0x11c501ac) return 0x12;
 if(a>=0x11cc0100 && a<=0x11cc0110) return a==0x11cc0110? fm[4]|1:fm[(a-0x11cc0100)/4];
 if(a==0x1000c26c) return bad_pll?0:1;
 if(a==0x1000c278) return 1;
 if(a==0x1000c270) return 0x1234;
 if(a==0x10000090) return cfg;
 if(a==0x10001090) return gate_bad?(1U<<8):infra;
 ++phy_io; assert(a>=0x11cc0800 && a<0x11cc0900); return phy[(a-0x11cc0800)/4];
}
void MmioWrite32(uint32_t a,uint32_t v) {
 ++io; assert(!(a&3));
 if(qi(a)>=0) { assert(v==4 && (qmu[qi(a)]&0x8000));if(qi(a)!=qmu_hold)qmu[qi(a)]=0;return;}
 if(a==0x11200b00) {assert((v&~0x00ff00ffU)==0x01000100U);if(!qenable_hold)qgcsr=v;return;}
 if(a==0x11200c0c) {assert(v==0x1e03ffffU);if(!qirq_hold)qimr|=v;return;}
 if(a==0x1000dc20) {assert(tpl==TPL_NOTIFY); assert(!(v&0x80000000U)); assert((v>>16)==(0x19acU>>1)); pending=1; ++wacs; return;}
 if(a==0x1000dc28) {assert(v==1); pending=0; return;}
 if(a==0x10000098) {cfg&=~v;return;}
 if(a==0x10000094) {cfg|=v;return;}
 if(a==0x10000004) {assert(v==(1U<<22));return;}
 if(a==0x10001084) {infra&=~v;return;}
 if(a>=0x11cc0100 && a<=0x11cc0110) {fm[(a-0x11cc0100)/4]=v;return;}
 ++phy_io; assert(a>=0x11cc0800 && a<0x11cc0900); phy[(a-0x11cc0800)/4]=v;
}
void MicroSecondDelay(unsigned long n) {assert(n==1 || n==10 || n==30 || n==50 || n==800);}
EFI_STATUS EFIAPI U3UsbPublishDbg2(VOID) {for(int i=0;i<8;i++)assert(!(dma[i]&9));for(int i=0;i<16;i++)assert(!(qmu[i]&0x8000));assert(!(qgcsr&0xff00ff));assert(power==0x30 && devctl==0xa0 && !intrusbe && !faddr && !intrtxe && !intrrxe);++published;return EFI_SUCCESS;}
int main(void) {
 assert(RooUsbDeviceEntry(0,0)==EFI_NOT_READY && phy_io==0 && published==0 && !tpl);
 ready=1; bad_rail=1; io=0;
 assert(RooUsbDeviceEntry(0,0)==EFI_NOT_READY && io<10 && phy_io==0 && published==0 && !tpl);
 bad_rail=0; bad_pll=1; io=0;
 assert(RooUsbDeviceEntry(0,0)==EFI_NOT_READY && io<12 && phy_io==0 && published==0);
 bad_pll=0; gate_bad=1;
 assert(RooUsbDeviceEntry(0,0)==EFI_DEVICE_ERROR && phy_io==0 && published==0);
 gate_bad=0;
 assert(controller_io==0);
 detach_bad=1;
 assert(RooUsbDeviceEntry(0,0)==EFI_DEVICE_ERROR && published==0);
 detach_bad=0;
 for(int i=0;i<8;i++) { dma[i]=0x6f; }
 for(int i=0;i<16;i++) { qmu[i]=0x8000; }
 assert(RooUsbDeviceEntry(0,0)==EFI_SUCCESS && published==1 && !tpl);
 assert((cfg&((1U<<16)|(1U<<23)))==(1U<<16) && infra==0);
 assert((phy[0x18/4]&(3U<<30))==(1U<<30));
 assert((phy[0x18/4]&(0xfU|(1U<<23)|(1U<<20)))==(2U|(1U<<20)));
 assert((phy[0x68/4]&((1U<<26)|(1U<<18)|(1U<<3)|(3U<<4)))==0);
 assert((phy[0x6c/4]&((1U<<9)|(1U<<1)))==((1U<<9)|(1U<<1)));
 assert((phy[4/4]&(0x1fU<<19))==(0x12U<<19));
 assert((phy[0x14/4]&((7U<<12)|(1U<<15)))==(4U<<12));
 assert((fm[0]&(1U<<24))==0 && (fm[4]&(1U<<8))==0 && wacs==5);
 fm[3]=186;
 assert(RooUsbDeviceEntry(0,0)==EFI_SUCCESS && published==2);
 assert((phy[0x14/4]&(7U<<12))==(4U<<12));
 dma_hold=7;dma[7]=9;
 assert(RooUsbDeviceEntry(0,0)==EFI_DEVICE_ERROR && published==2);
 dma_hold=-1;qmu_hold=13;qmu[13]=0x8000;
 assert(RooUsbDeviceEntry(0,0)==EFI_DEVICE_ERROR && published==2);
 qmu_hold=-1;qenable_hold=1;qgcsr=0x01ff01ff;
 assert(RooUsbDeviceEntry(0,0)==EFI_DEVICE_ERROR && published==2);
 qenable_hold=0;qirq_hold=1;qimr=0;
 assert(RooUsbDeviceEntry(0,0)==EFI_DEVICE_ERROR && published==2);
 qirq_hold=0;
 assert(RooUsbDeviceEntry(0,0)==EFI_SUCCESS && published==3);
 assert(entry_logs==12 && failures==9 && logs==24);
 puts("PASS: production rail/PLL/gate rejection before PHY/DBG2; WACS2 serialized; original TPHY init/device/power/efuse/calibration; clock polarity; detached byte/word MUSB handoff; detach readback failure withholds DBG2; HSDMA/QMU inherited-active stop, stuck DMA/queue/enable/IRQ fails closed; ready publishes DBG2");
}
""".replace('SOURCE', str(SOURCE))
    (p/'main.c').write_text(harness)
    exe=p/'usb-test'
    subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-fsanitize=undefined','-I',str(p),str(p/'main.c'),'-o',str(exe)],check=True)
    subprocess.run([str(exe)],check=True,timeout=5)
