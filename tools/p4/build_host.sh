#!/usr/bin/env bash
# P4 主机验证构建（Windows, MinGW g++ 静态链接）
# 用法: bash build_host.sh [g++路径]
#
# ⚠ 坑：g++ 会调用 ucrt64/x86_64-w64-mingw32/bin/as.exe，它依赖 ucrt64/bin 下的
#   libintl-8.dll 等（gettext-runtime）。PATH 不含 ucrt64/bin 时 as.exe 报
#   STATUS_DLL_NOT_FOUND(0xC0000135) 启动失败，g++ 只表现为"静默退出 rc=1 无输出"。
#   PowerShell 已验证修复；bash 下若失败请改用：
#   powershell -c "$env:PATH='E:\mingw64\ucrt64\bin;'+$env:PATH; & E:\mingw64\ucrt64\bin\g++.exe ..."
#
# 另：WorkBuddy 沙箱内运行 MinGW 工具链会吞掉子进程输出/产物，构建类命令需在
#   沙箱外（dangerouslyDisableSandbox）执行。
set -e
cd "$(dirname "$0")"

GXX="${1:-/e/mingw64/ucrt64/bin/g++}"
SRC="../../entry/src/main/cpp"

"$GXX" -std=c++17 -O2 -static \
  -I"$SRC" \
  host_validate.cpp \
  "$SRC/pipeline/pipeline.cpp" \
  "$SRC/pipeline/table_structure.cpp" \
  "$SRC/pipeline/ocr_det.cpp" \
  "$SRC/pipeline/ocr_rec.cpp" \
  "$SRC/pipeline/imgproc.cpp" \
  "$SRC/pipeline/mslite_runner.cpp" \
  -o host_validate.exe

echo "BUILD OK -> host_validate.exe"
