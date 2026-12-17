// hpdf_config.h —— libharu 最小配置（手写，替代 CMake 生成的 hpdf_config.h.cmake）。
// 策略：关闭 zlib/png 可选依赖，库零外部依赖，随工程源码直接编译静态库。
#ifndef _HPDF_CONFIG_H
#define _HPDF_CONFIG_H

// 版本宏由 include/hpdf_version.h 定义，此处不再重复

/* 可选依赖：关闭（如需 PNG 嵌图再开启 LIBHPDF_HAVE_LIBPNG/LIBHPDF_HAVE_ZLIB） */
/* #define LIBHPDF_HAVE_ZLIB */
/* #define LIBHPDF_HAVE_LIBPNG */
/* #define LIBHPDF_DEBUG */
/* #define LIBHPDF_DEBUG_TRACE */

#ifdef _WIN32
#define HPDF_STDCALL
#endif

#endif /* _HPDF_CONFIG_H */
