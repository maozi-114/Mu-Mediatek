#!/bin/bash
set -e
cd /home/maozi/Mu-Mediatek
for p in Build/U3Pkg-AARCH64/DEBUG_GCC5/AARCH64/U3Pkg/PrePi/PeiUniCore Build/U3Pkg-AARCH64/DEBUG_GCC5/AARCH64/MdeModulePkg/Core/Dxe/DxeMain; do
  echo "=== $p"
  grep -E '_PCD_VALUE_Pcd(DebugPropertyMask|DebugPrintErrorLevel|FixedDebugPrintErrorLevel|UartDefaultBaudRate) ' "$p/DEBUG/AutoGen.c"
  grep -m 2 'MtkUartSerialPortLib' "$p/GNUmakefile"
  if grep -q 'BaseSerialPortLibNull' "$p/GNUmakefile"; then exit 1; fi
done
