#!/usr/bin/env bash
# doc_enhance 主机验证构建（P11）。MinGW g++；链接 imgproc + doc_enhance
# （stb_image_write 的 IMPLEMENTATION 由本测试程序提供，无需 table_export/libharu）。
# 用法: bash build_test_doc_enhance.sh
# ⚠ WorkBuddy 沙箱会吞 MinGW 子进程输出，需在沙箱外执行；PATH 需含 ucrt64/bin。
set -e
cd "$(dirname "$0")"

GXX="${1:-/e/mingw64/ucrt64/bin/g++}"
SRC="../../entry/src/main/cpp"

"$GXX" -std=c++17 -O2 -static \
  -I"$SRC" \
  test_doc_enhance.cpp \
  "$SRC/pipeline/doc_enhance.cpp" \
  "$SRC/pipeline/imgproc.cpp" \
  -o test_doc_enhance.exe

echo "BUILD OK -> test_doc_enhance.exe"
