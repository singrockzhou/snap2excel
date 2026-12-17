cmake_minimum_required(VERSION 3.5.0)
project(Snap2ExcelHarmony)

# 流水线代码按 C++17 编写（类内 constexpr static 依赖 C++17 的隐式 inline 语义）
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(NATIVERENDER_ROOT_PATH ${CMAKE_CURRENT_SOURCE_DIR})

# ---- libharu（PDF 矢量导出，vendor 源码编译静态库，零外部依赖）----
file(GLOB HARU_SOURCES ${NATIVERENDER_ROOT_PATH}/third_party/libharu/src/*.c)
add_library(hpdf STATIC ${HARU_SOURCES})
target_include_directories(hpdf PUBLIC
    ${NATIVERENDER_ROOT_PATH}/third_party/libharu/include
    ${NATIVERENDER_ROOT_PATH}/third_party/libharu/config
)
target_compile_options(hpdf PRIVATE -O2 -w)

include_directories(
    ${NATIVERENDER_ROOT_PATH}
    ${NATIVERENDER_ROOT_PATH}/include
    ${NATIVERENDER_ROOT_PATH}/pipeline
    ${NATIVERENDER_ROOT_PATH}/third_party/libharu/include
    ${NATIVERENDER_ROOT_PATH}/third_party/libharu/config
)

add_library(entry SHARED
    napi/ocr_napi.cpp
    pipeline/pipeline.cpp
    pipeline/doc_enhance.cpp
    pipeline/table_structure.cpp
    pipeline/doc_layout.cpp
    pipeline/table_export.cpp
    pipeline/ocr_det.cpp
    pipeline/ocr_rec.cpp
    pipeline/imgproc.cpp
    pipeline/mslite_runner.cpp
)

find_library(hilog-lib hilog_ndk.z)
find_library(ace-lib ace_ndk.z)
find_library(napi-lib ace_napi.z)
# MindSpore Lite NDK（HarmonyOS NEXT 系统库，无需额外依赖）
find_library(mslite-lib mindspore_lite_ndk)

target_link_libraries(entry PUBLIC
    ${hilog-lib}
    ${ace-lib}
    ${napi-lib}
    ${mslite-lib}
    hpdf
)

# TODO(P5):
# 1. 引入 libxlsxwriter（或自实现最小 xlsx writer）编译进本库，提供 native xlsx 导出。
# 2. cls_s.ms 已在流水线中加载（ocr/cls），方向分类接入 PipelineConfig 开关。
