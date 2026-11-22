#!/bin/bash
set -eu
SRC=$(cd "$(dirname "$0")/.." && pwd)
D=$(mktemp -d)
trap 'rm -rf "$D"' EXIT
mkdir -p "$D/Guid" "$D/Library"
cat > "$D/Uefi.h" <<'EOF'
#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
typedef uint8_t UINT8; typedef uint32_t UINT32; typedef uint64_t UINT64; typedef size_t UINTN; typedef int BOOLEAN; typedef char CHAR8; typedef void VOID; typedef int EFI_STATUS;
typedef struct { UINT32 Type; UINT64 PhysicalStart, VirtualStart, NumberOfPages, Attribute; } EFI_MEMORY_DESCRIPTOR;
typedef struct { int a; } EFI_GUID;
typedef struct { EFI_GUID VendorGuid; void *VendorTable; } EFI_CONFIGURATION_TABLE;
typedef struct { UINTN NumberOfTableEntries; EFI_CONFIGURATION_TABLE *ConfigurationTable; } SYSTEM_TABLE;
typedef struct { EFI_STATUS (*GetMemoryMap)(UINTN*,void*,UINTN*,UINTN*,UINT32*); } BOOT_SERVICES;
extern SYSTEM_TABLE *gST; extern BOOT_SERVICES *gBS;
#define STATIC static
#define CONST const
#define TRUE 1
#define FALSE 0
#define MAX_UINTN SIZE_MAX
#define MAX_UINT64 UINT64_MAX
#define EFI_PAGE_SHIFT 12
#define EFI_MEMORY_RP 0x2000
#define EfiLoaderCode 1
#define EfiLoaderData 2
#define EfiBootServicesCode 3
#define EfiBootServicesData 4
#define EfiRuntimeServicesCode 5
#define EfiRuntimeServicesData 6
#define EfiConventionalMemory 7
#define EfiACPIReclaimMemory 9
#define EfiACPIMemoryNVS 10
#define EFI_BUFFER_TOO_SMALL 5
#define EFI_ERROR(x) ((x)!=0)
#define DEBUG_WARN 1
#define DEBUG(x) do {} while(0)
#define EFI_ACPI_20_TABLE_GUID {2}
#define ACPI_10_TABLE_GUID {1}
#define CopyMem memcpy
#define CompareMem memcmp
#define CompareGuid(x,y) ((x)->a == (y)->a)
#define AllocatePool malloc
#define FreePool free
EOF
for x in Guid/Acpi.h Library/BaseMemoryLib.h Library/DebugLib.h Library/MemoryAllocationLib.h Library/UefiBootServicesTableLib.h; do touch "$D/$x"; done
cat > "$D/test.c" <<'EOF'
#include <assert.h>
#include <stdio.h>
#include "U3AcpiProbe.c"
SYSTEM_TABLE *gST; BOOT_SERVICES *gBS;
static EFI_MEMORY_DESCRIPTOR mock_desc;
static EFI_STATUS mock_map(UINTN *size, void *map, UINTN *key, UINTN *stride, UINT32 *version) {
  *stride=sizeof(mock_desc); *key=1; *version=1;
  if (!map || *size < sizeof(mock_desc)) { *size=sizeof(mock_desc); return EFI_BUFFER_TOO_SMALL; }
  memcpy(map,&mock_desc,sizeof(mock_desc)); *size=sizeof(mock_desc); return 0;
}
int main(void) {
  UINT8 *p = calloc(1, 8192); UINT32 len, n; U3_MAP map;
  EFI_MEMORY_DESCRIPTOR d = { .Type=EfiACPIReclaimMemory, .PhysicalStart=(UINTN)p, .NumberOfPages=2 };
  map.Map=&d; map.Size=sizeof(d); map.Stride=sizeof(d);
  assert(U3Readable(&map,(UINTN)p,36));
  assert(!U3Readable(&map,0,36));
  assert(!U3Readable(&map,UINT64_MAX-4,36));
  assert(!U3Readable(&map,(UINTN)p+8190,36));
  d.Type=0; assert(!U3Readable(&map,(UINTN)p,36)); d.Type=EfiACPIReclaimMemory;
  d.Attribute=EFI_MEMORY_RP; assert(!U3Readable(&map,(UINTN)p,36)); d.Attribute=0;
  memcpy(p,"DSDT",4); n=36; memcpy(p+4,&n,4); p[9]=(UINT8)(0-U3Sum(p,36));
  assert(U3Table(&map,(UINTN)p,"DSDT",&len) && len==36);
  assert(!U3Table(&map,(UINTN)p,"FACP",&len));
  p[10]++; assert(!U3Table(&map,(UINTN)p,NULL,&len)); p[10]--;
  n=35; memcpy(p+4,&n,4); assert(!U3Table(&map,(UINTN)p,NULL,&len));
  n=65537; memcpy(p+4,&n,4); assert(!U3Table(&map,(UINTN)p,NULL,&len));
  n=8193; memcpy(p+4,&n,4); assert(!U3Table(&map,(UINTN)p,NULL,&len));
  assert(!U3Table(&map,0,NULL,&len));
  d.PhysicalStart=UINT64_MAX-100; d.NumberOfPages=1; assert(!U3Readable(&map,UINT64_MAX-90,36));
  {
    EFI_CONFIGURATION_TABLE config = { .VendorGuid={2}, .VendorTable=p };
    SYSTEM_TABLE st = { .NumberOfTableEntries=1, .ConfigurationTable=&config };
    BOOT_SERVICES bs = { .GetMemoryMap=mock_map };
    UINT8 *root=p+128; UINT64 addr=(UINTN)root;
    gST=&st; gBS=&bs; mock_desc.Type=EfiACPIReclaimMemory;
    mock_desc.PhysicalStart=(UINTN)p; mock_desc.NumberOfPages=2; mock_desc.Attribute=0;
    memset(p,0,8192); memcpy(p,"RSD PTR ",8); p[15]=2; n=36; memcpy(p+20,&n,4);
    memcpy(p+24,&addr,8); p[8]=(UINT8)(0-U3Sum(p,20)); p[32]=(UINT8)(0-U3Sum(p,36));
    memcpy(root,"XSDT",4); n=44; memcpy(root+4,&n,4); root[9]=(UINT8)(0-U3Sum(root,n));
    U3AcpiProbe(); /* valid root with null entry */
    root[9]++; U3AcpiProbe(); /* bad checksum */
    n=35; memcpy(root+4,&n,4); U3AcpiProbe(); /* short root */
    n=36+129*8; memcpy(root+4,&n,4); root[9]=0; root[9]=(UINT8)(0-U3Sum(root,n)); U3AcpiProbe();
    n=4097; memcpy(p+20,&n,4); U3AcpiProbe(); /* oversized RSDP */
  }
  free(p); puts("U3 ACPI bounds/checksum tests passed");
}
EOF
cc -std=c11 -Wall -Wextra -Wno-unused-but-set-variable -Wno-unused-parameter -I "$D" -I "$SRC" "$D/test.c" -o "$D/test"
"$D/test"
