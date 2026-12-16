# P3 C++ 验证程序（validate_mindir_p2.cpp 移植）
# Windows: cmake -G "MinGW Makefiles" 或直接用 build.sh 里的 g++ 命令
# OHOS:    用 DevEco NDK 工具链编译，target_link_libraries 换成 libmindspore_lite_ndk.so
cmake_minimum_required(VERSION 3.15)
project(validate_p2 CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_executable(validate_p2
    validate_p2.cpp
    mslite_runner.cpp
)

if(WIN32)
    # Windows 验证环境：动态加载 libmindspore-lite.dll，无需链接导入库
    target_compile_definitions(validate_p2 PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
    # 全静态链接自身运行库，exe 不依赖 GCC 运行时 DLL
    target_link_options(validate_p2 PRIVATE -static)
else()
    # OHOS / Linux：直接绑定 NDK 导出符号
    target_compile_definitions(validate_p2 PRIVATE MSLITE_STATIC_BIND)
    find_library(MSLITE_NDK_LIB mindspore_lite_ndk PATHS ${MSLITE_NDK_LIB_DIR} REQUIRED)
    target_link_libraries(validate_p2 PRIVATE ${MSLITE_NDK_LIB})
endif()
