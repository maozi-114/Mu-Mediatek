#include <Library/DebugLib.h>
#include <Library/IoLib.h>
#include <Library/PlatformPrePiLib.h>

#include "PlatformUtils.h"

#define U3_MTK_WDT_MODE        0x10007000U
#define U3_MTK_WDT_MODE_ENABLE BIT0
#define U3_MTK_WDT_MODE_KEY    0x22000000U

VOID
PlatformInitialize (
  VOID
  )
{
  UINT32  ModeBefore;
  UINT32  ModeAfter;

  ModeBefore = MmioRead32 (U3_MTK_WDT_MODE);
  MmioWrite32 (
    U3_MTK_WDT_MODE,
    (ModeBefore & ~U3_MTK_WDT_MODE_ENABLE) | U3_MTK_WDT_MODE_KEY
    );
  ModeAfter = MmioRead32 (U3_MTK_WDT_MODE);
  DEBUG ((DEBUG_INFO, "[U3:WDT] mode before/after=0x%08x/0x%08x\n", ModeBefore, ModeAfter));
}
