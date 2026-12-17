#!/usr/bin/env bash
# P4/P5 主机验证构建（Windows, MinGW g++ 静态链接）
# 用法: bash build_host.sh [g++路径] [gcc路径] [ar路径]
#
# ⚠ 坑：g++ 会调用 ucrt64/x86_64-w64-mingw32/bin/as.exe，它依赖 ucrt64/bin 下的
#   libintl-8.dll 等（gettext-runtime）。PATH 不含 ucrt64/bin 时 as.exe 报
#   STATUS_DLL_NOT_FOUND(0xC0000135) 启动失败，g++ 只表现为"静默退出 rc=1 无输出"。
#   PowerShell 已验证修复；bash 下若失败请改用：
#   powershell -c "$env:PATH='E:\mingw64\ucrt64\bin;'+$env:PATH; & E:\mingw64\ucrt64\bin\g++.exe ..."
#
# 另：WorkBuddy 沙箱内运行 MinGW 工具链会吞掉子进程输出/产物，构建类命令需在
#   沙箱外（dangerouslyDisableSandbox）执行。
#
# P5b：table_export 引入 libharu（vendor 源码，先 gcc 编为静态库再链接）。
# ⚠ 坑：MinGW ar 处理不了中文路径（gcc/g++ 可以）——先在 ASCII 路径（如
#   E:/s2e_p4/arwork）打包，再引用该 .a。
set -e
cd "$(dirname "$0")"

GXX="${1:-/e/mingw64/ucrt64/bin/g++}"
GCC="${2:-/e/mingw64/ucrt64/bin/gcc}"
AR="${3:-/e/mingw64/ucrt64/bin/ar}"
SRC="../../entry/src/main/cpp"
HARU="$SRC/third_party/libharu"
ARWORK="E:/s2e_p4/arwork"   # ASCII 路径（ar 中文路径会报 No such file）

# ---- libharu 静态库 ----
mkdir -p obj "$ARWORK"
HARU_OBJS=""
for f in "$HARU"/src/*.c; do
    o="obj/haru_$(basename "${f%.c}").o"
    "$GCC" -std=c99 -O2 -w \
        -I"$HARU/include" -I"$HARU/config" \
        -c "$f" -o "$o"
    HARU_OBJS="$HARU_OBJS $o"
done
cp obj/haru_*.o "$ARWORK/"
rm -f "$ARWORK/libhpdf.a"
(cd "$ARWORK" && "$AR" rcs libhpdf.a haru_*.o)

"$GXX" -std=c++17 -O2 -static \
  -I"$SRC" \
  -I"$HARU/include" -I"$HARU/config" \
  host_validate.cpp \
  "$SRC/pipeline/pipeline.cpp" \
  "$SRC/pipeline/table_structure.cpp" \
  "$SRC/pipeline/doc_layout.cpp" \
  "$SRC/pipeline/table_export.cpp" \
  "$SRC/pipeline/ocr_det.cpp" \
  "$SRC/pipeline/ocr_rec.cpp" \
  "$SRC/pipeline/imgproc.cpp" \
  "$SRC/pipeline/mslite_runner.cpp" \
  "$ARWORK/libhpdf.a" \
  -o host_validate.exe

echo "BUILD OK -> host_validate.exe"
