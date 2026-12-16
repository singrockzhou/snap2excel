#!/usr/bin/env bash
# P3 构建 + 运行（Windows / MSYS2 MinGW g++）
#
# 工具链：本机已装配在 E:/mingw64/ucrt64（GCC 16.2.0，MSYS2 包手动组装，
# 见 README「编译器安装」一节）。g++ 全静态编译，exe 不依赖任何运行库 DLL。
#
# 用法: bash build.sh [g++路径] [工作目录]
set -e
cd "$(dirname "$0")"

GXX="${1:-/e/mingw64/ucrt64/bin/g++}"
RUNDIR="${2:-E:/s2e_p3}"

echo "[build] $GXX -O2 -std=c++17 -static ..."
"$GXX" -O2 -std=c++17 -Wall -static \
    -o validate_p2.exe validate_p2.cpp mslite_runner.cpp

echo "[build] OK -> validate_p2.exe"
echo "[run]"
./validate_p2.exe "$RUNDIR"
