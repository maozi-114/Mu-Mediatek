#!/bin/bash
cd /home/maozi/Mu-Mediatek
export WORKSPACE=$PWD
export PACKAGES_PATH="$PWD:$PWD/Platforms/KeenPlus:$PWD/Mu_Basecore:$PWD/Common/Mu:$PWD/Common/Mu_Tiano_Plus:$PWD/Common/Mu_OEM_Sample:$PWD/Features/DFCI:$PWD/Silicon/Arm/Mu_Tiano:$PWD/Silicon/Mediatek"
export EDK_TOOLS_PATH=$PWD/Mu_Basecore/BaseTools
export PATH=$EDK_TOOLS_PATH/BinWrappers/PosixLike:$EDK_TOOLS_PATH/Source/C/bin:$PATH
export GCC5_AARCH64_PREFIX=aarch64-linux-gnu-
export CONF_PATH=$PWD/Conf
build -p U3Pkg/U3.dsc -a AARCH64 -b DEBUG -t GCC5 -n 4 -D FD_BASE=0x50000000 -D FD_SIZE=0x00700000 -D FD_BLOCKS=0x700 > BuildLogs/u3-build-debug-uart.log 2>&1
s=$?
tail -25 BuildLogs/u3-build-debug-uart.log
echo BUILD_EXIT=$s
exit $s
