# P3 · C++ NDK 移植（已完成 ✅）

> 目标：把 `p2/validate_mindir_p2.py` 逐行移植成 C++，作为鸿蒙 NDK 侧推理接入的蓝本。
> 完成日期：2026-12-16

## 最终结果

| 验证项 | C++ 实测 | Python 参照 |
|---|---|---|
| encoder MindIR vs ORT max diff | **5.305e-5** | 5.305e-5（逐位一致） |
| step 循环 vs 原整模型 probs / bbox | **5.55e-6 / 2.967e-5** | 5.55e-6 / 2.967e-5（逐位一致） |
| 结构解码 | 31 步 eos，30 token | 一致 |
| 端到端 HTML | 与 Python `final_table.html` 逐字节一致 | — |
| GT 比对 | **20/20 全命中** | 20/20 |
| 全流程耗时（含模型加载） | 131.5 ms | — |
| 稳定性 | **连续 13 次 PASS** | — |

结论：**C++ MindIR 调用序列（make_session → build → SetData → Predict → GetOutputs）移植完成，
数值与 Python 版逐位一致，端到端输出一致，P3 验收通过。**
下一步 P4：HarmonyOS NDK 真机运行（det/cls/rec + 表格全流水线接入 `entry/src/main/cpp/pipeline/`）。

## 文件清单

| 文件 | 说明 |
|---|---|
| `mslite_runner.h/.cpp` | **MindSpore Lite C API 封装（鸿蒙 NDK 蓝本）**：LoadRuntime（Win=LoadLibraryExW / OHOS=extern 绑定 `-lmindspore_lite_ndk`）、CreateContext、Model::BuildFromFile、Model::Run（现场取句柄→SetData→Predict→现场取输出→深拷贝） |
| `validate_p2.cpp` | 主验证程序：stb_image 读 PNG、488 画布预处理、encoder 前向、C++ 自回归循环、softmax、结构解码、bbox 重标定、单元格分配、HTML、GT 比对 |
| `stb_image.h` | header-only 图片解码（v2.34，公共领域） |
| `dump_ref.py` | 准备脚本：把模型/参考数据/运行库 dump 到 `E:/s2e_p3`（纯 ASCII 目录） |
| `build.sh` | 一键构建+运行 |
| `CMakeLists.txt` | Windows（动态加载）/ OHOS（`-lmindspore_lite_ndk`，`MSLITE_STATIC_BIND`）双平台构建 |
| `diag_resize.py` | 诊断脚本：cv2 定点插值 vs 浮点 bilinear 差异分析 |
| `msys2pkgs/` | 编译器安装包缓存（可删） |
| 运行目录 `E:/s2e_p3/` | 模型 2 个、参考 bin 4 个、detrec.txt、gt.txt、dict.txt、MSLite 全套 DLL、`final_table_cpp.html`（输出） |

## 编译 & 运行

```bash
# 1) 准备数据（一次性）
cd tools/p3 && /c/Users/zhou_/.workbuddy/binaries/python/envs/ocr_env/Scripts/python.exe dump_ref.py

# 2) 构建 + 运行
bash build.sh          # 或手动: g++ -O2 -std=c++17 -static -o validate_p2.exe validate_p2.cpp mslite_runner.cpp
```

## 编译器安装（本机无编译器时的 MSYS2 手动组装法）

GitHub 下载 WinLibs 仅 ~28KB/s，改用华为云 MSYS2 镜像（~750KB/s）手动组装最小工具链：

```
需要的包（mingw/ucrt64/，版本以镜像目录为准）：
gcc, binutils, crt, headers, gmp, isl, mpc, mpfr, zlib, zstd,
winpthreads-git（静态库 libpthread.a）, libwinpthread-git（DLL）,
gettext-runtime（libintl-8.dll）, libiconv, windows-default-manifest
```

解压合并后**目录必须命名为 `ucrt64` 并放在某根目录下一层**（gcc 配置了
`--with-sysroot=/ucrt64`，按自身路径推导 sysroot），例如 `E:/mingw64/ucrt64/bin/g++.exe`。
包是 `.pkg.tar.zst`，用 Python 3.14 内置 `compression.zstd + tarfile` 解压。

## 踩坑清单（P4 鸿蒙 NDK 移植必须遵守）

1. **句柄生命周期是 Windows 上最大的坑**：`MSModelGetInputs/GetOutputs` 每次调用返回的
   `handle_list` 数组可能被重新分配；首次 `MSModelPredict` 后张量对象可能被重建。
   **跨调用持有句柄/数据指针 = use-after-free**，症状是随机位置 SEGV（0xC0000005）/
   fail-fast（0xC0000409），且与线程数无关。
   **正确模式**（`Model::Run` 已封装，python 版天然如此所以从不崩）：
   每次推理都是"现场 GetInputs → SetData → Predict → 现场 GetOutputs → **立即深拷贝输出**"。
2. **`MSModelDestroy` 在 Windows 运行时上会崩溃**（P1 坑 7"pure virtual method called"的
   另一面）：验证程序与 python 版一致**全程不销毁模型**，进程退出前不调任何 MSLite 接口。
   鸿蒙 NDK 上需复测 destroy 是否安全（大概率安全，现象是 Windows 特有）。
3. **libmindspore-lite.dll 依赖链**：除 MinGW 运行库（libgcc/libstdc++/libssp/libwinpthread）
   外还依赖 libmindspore_glog/core/ops 等 DLL，需全部与主 DLL 同目录，并用
   `SetDllDirectoryW(dll目录)` 把该目录加入依赖搜索路径（python 侧等价于 `add_dll_directory`）。
4. **C++ bilinear vs cv2.resize**：OpenCV INTER_LINEAR 是定点插值，与标准浮点 bilinear
   存在 ~0.72 灰阶（归一化后 ~0.0123）的固有差异，会传播到模型输出（encoder diff ~3e-3）。
   对齐验证必须用**同一份预处理输入**（enc_input.bin）做 apples-to-apples 比较；
   真机端用 C++ 预处理即可，无需与 cv2 对齐。
5. **预处理细节**：488 画布、BGR 通道序（stb 的 RGB 需换序）、ImageNet mean/std 作用在
   BGR 平面序上、bilinear 用半像素中心 `(dst+0.5)*scale_inv-0.5` 且只钳制索引不钳制坐标。
6. **控制台/路径**：exe 输出前 `SetConsoleOutputCP(65001)`；工作目录必须纯 ASCII
   （MSLite Windows C API 按 ACP 解析路径，BuildFromFile 内部已做 UTF-8→ACP 转换兜底）。

## OHOS NDK 映射（P4 接入点）

- `mslite_runner.h/.cpp` 直接可编译进鸿蒙工程：CMake 加
  `target_compile_definitions(... MSLITE_STATIC_BIND)` + `target_link_libraries(... libmindspore_lite_ndk.so)`；
  `LoadRuntime(nullptr)` 时走 extern 绑定分支（OHOS 无动态加载需求）。
- `entry/src/main/cpp/pipeline/` 的 stub 在 P4 替换为：
  ResourceMgr 读 `.ms` 模型 → `Model::BuildFromFile`（rawfile 路径）→ det/cls/rec 用 P1
  同款 NHWC 喂数模式 → 表格结构用本目录 encoder+step 循环 → `PipelineResult`。
- 崩溃两铁律在 OHOS 上仍建议遵守（现场取句柄+立即拷贝；destroy 行为真机复测）。
