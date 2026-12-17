# P4 · C++ 流水线接入鸿蒙 NDK（主机验证 ✅ + 真机验证 ✅）

> 目标：把 P1~P3 验证过的 Python 流水线全部移植成 C++（无 OpenCV 依赖），
> 写进鸿蒙工程 `entry/src/main/cpp/pipeline/`，NAPI 直通；同一份源码在 Windows
> 上编译为主机验证程序，与 Python 逐位对齐后再上真机——把"移植正确性"与
> "平台差异"解耦。完成日期：2026-12-16；真机验证：2026-12-17

## 真机验证结果（HarmonyOS 7.0.0.130，MLN-AL00，arm64）

| 验证项 | 结果 |
|---|---|
| 内置测试图自测 | **完成：5 行 × 4 列**（表头+3 数据行+合计，与测试图完全一致） |
| 全流程耗时 | **955~1060 ms**（5 模型 arm64 CPU 初始化含模型复制，随包内置开箱即用） |
| 稳定性 | 复测多次 PASS |
| 桌面图标/打包 | 签名 HAP（hvigor 命令行构建）安装启动正常 |

**真机端专属坑（Windows 主机暴露不出来）：**

1. **MSContext 不能跨模型共享**（最隐蔽）：设备 2.7 引擎规定 context 归第一个
   Build 的模型独占，第二个模型起全部 `rc=-3 PARAM_INVALID`，hilog 报
   `"context is owned by other model"`。Windows 2.11 运行时允许共享，故主机验证
   全绿真机全挂。修复：每模型独立 `CreateContext`（句柄与模型同生命周期，不销毁）。
2. **设备引擎版本 2.7.0 < 转换器 2.11.0**：加载时 hilog 有版本告警
   `GenerateModelByVersion# ... is later than the inference engine version`。
   当前实测 2.11 转的模型在修掉 context 问题后可正常推理，告警可暂时忽略；
   如后续遇到算子不兼容，用 ≤2.7 的 converter 重转模型。
3. **设备端报错必须看 hilog**：C API 只返回 rc 码，具体原因在
   `hdc shell hilog` 的 `MS_LITE` tag 里（错误原文一次说破，比猜测高效得多）。

## 最终结果（Windows 主机，libmindspore-lite.dll，静态链接 g++）

| 验证项 | 结果 |
|---|---|
| det MindIR vs ORT（det_input.bin 严格对齐） | max diff **6.4e-5**，前景像素 13232/13232 完全一致 |
| 表格结构 encoder/step（enc_input 严格对齐） | enc diff **5.3e-5**、bbox diff **3.0e-5**、31 步 eos（与 P3 完全一致） |
| **e2e 全流水线**（stb 解码→det→rec→结构→分配） | **GT 20/20 全命中**（含 2 个结构性空格），与 P2/P3 Python 口径一致 |
| e2e 稳定性 | 连续 5 次 PASS；det 5 次、table 3 次 PASS |
| e2e 耗时（x86 CPU 4 线程） | 全流程 **~340 ms**（det 33 + rec 240 + table 55），5 模型 init 60~80 ms |
| det 框数（letterbox 352×640） | 18 框，与 Python 960 口径一致 |

真机差异项（待测）：arm64 NDK 的 `libmindspore_lite_ndk.so` 加载、Neural Network Runtime 加速、
arm CPU 实际耗时。

## 交付物

| 文件 | 说明 |
|---|---|
| `entry/src/main/cpp/pipeline/pipeline.h/.cpp` | 总控：`TablePipeline::Init(modelDir)` 5 模型常驻 + `Recognize(path)` |
| `entry/src/main/cpp/pipeline/mslite_runner.h/.cpp` | MSLite C API 封装（P3 移植；Windows 动态加载 / OHOS 静态绑定分支） |
| `entry/src/main/cpp/pipeline/imgproc.h/.cpp` | 最小图像库（stb 解码/bilinear/裁剪/旋转/IO），替代 OpenCV |
| `entry/src/main/cpp/pipeline/ocr_det.h/.cpp` | det letterbox(352×640) + DB 后处理（阈值→膨胀→8 连通域→unclip） |
| `entry/src/main/cpp/pipeline/ocr_rec.h/.cpp` | rec 48×320 画布预处理 + CTC 解码；cls 方向分类（预留） |
| `entry/src/main/cpp/pipeline/table_structure.h/.cpp` | encoder/step 自回归 + 结构解码 + 单元格分配（P3 移植） |
| `entry/src/main/cpp/napi/ocr_napi.cpp` | `recognizeTable(imagePath, modelDir)` 真 Promise；模型单例常驻 |
| `entry/src/main/cpp/CMakeLists.txt` | 链接 `libmindspore_lite_ndk.so`（`find_library(mindspore_lite_ndk)`） |
| `entry/src/main/ets/services/ModelManager.ets` | rawfile(models/) → 沙箱 filesDir/models 首启复制 |
| `entry/src/main/ets/services/OcrService.ets` | 相册 URI 拷贝到缓存 + file:// 剥离 → native |
| `entry/src/main/resources/rawfile/models/` | 5 个模型 + 2 字典（约 21 MB，随包内置） |
| `tools/p4/host_validate.cpp` | 主机验证 harness（det/table/init5/e2e 四阶段） |
| `tools/p4/prep_data.py` | 组装 E:/s2e_p4（模型/字典/GT/参考 bin） |
| `tools/p4/build_host.sh` | 主机构建（g++ -static；⚠ PATH 坑见下） |

## 编译与运行（主机验证）

```powershell
$env:PATH = "E:\mingw64\ucrt64\bin;" + $env:PATH   # ⚠ 必须：as.exe 依赖 ucrt64/bin 的 DLL
Set-Location E:\鸿蒙APP\Snap2Excel-PP\tools\p4
g++ -std=c++17 -O2 -static -I..\..\entry\src\main\cpp host_validate.cpp `
  ..\..\entry\src\main\cpp\pipeline\*.cpp所列七文件 -o host_validate.exe
Set-Location E:\s2e_p4
E:\鸿蒙APP\Snap2Excel-PP\tools\p4\host_validate.exe det    # det 严格对齐
E:\鸿蒙APP\Snap2Excel-PP\tools\p4\host_validate.exe table  # 结构严格对齐
E:\鸿蒙APP\Snap2Excel-PP\tools\p4\host_validate.exe e2e    # 全流水线 GT 20/20
```

## 真机部署步骤（DevEco Studio）

1. DevEco Studio 5.0+ 打开工程根目录，hvigor 在线同步依赖。
2. `entry/src/main/resources/rawfile/models/` 已内置全部模型，无需额外下载。
3. 真机运行：选图 → 开始识别。首次调用会把模型复制到沙箱 `filesDir/models`（约 1~2 秒），
   之后 `TablePipeline::Init` 一次构建 5 模型常驻进程。
4. 若 `libmindspore_lite_ndk.so` 符号缺失报 link/load 错误：检查 API 12+（该系统库随镜像提供），
   `mslite_runner.cpp` 的 `MSLITE_STATIC_BIND` 分支符号签名与官方 `model_c.h` 一致。

## 踩坑清单（P4 新增，鸿蒙 C++ 必须遵守）

1. **主机验证救了真机两次**：
   - `Rotate90CCW` 坐标映射写错（`src.h-1-x` 应为 `src.w-1-x`），竖排文本框堆越界写 →
     2 次推理后 fail-fast(0xC0000409)。真机上表现为"随机崩溃"，主机验证当场拦住。
   - rec 画布填充按线性偏移拷贝（应按行对齐 320 列），识别全乱码。python `xin[:,:,:,0:rw]=r`
     的语义是"每行偏移 320"，不能线性展开。
2. **MSLite 多模型同进程**：P1 记录的"第二个模型崩溃"在 2.11.0 Windows 运行时不复现
   （本阶段同进程 5 模型 + 多次 Predict 稳定）。`TablePipeline` 仍是单例常驻不销毁。
3. **进程退出阶段 fail-fast**（0xC0000409）：主体验证程序输出全部打印完毕后、进程退出时
   触发，属 Windows 运行时退出清理问题（P1 坑 7 另一面）。不影响验证结果；真机模型常驻
   进程不重建，无影响。
4. **CTC 空格索引**：6624=空格（i-1 越过字典尾），端到端口径是**跳过**而不是插占位符，
   否则金额栏出现 "16.?00"。
5. **MSYS2 工具链 PATH 坑**：g++ 调用的 as.exe（x86_64-w64-mingw32/bin）依赖 ucrt64/bin 的
   libintl-8.dll；PATH 不含时 as 启动失败（0xC0000135），g++ 表现为"静默 rc=1 无输出"。
   另外 WorkBuddy 沙箱会吞子进程输出/产物，构建命令需沙箱外执行。
6. **det 静态输入 352×640 letterbox**：等比缩放进画布（允许放大），右/下补零；坐标回映射
   除以整画布比例（scale=640/ow、352/oh）。18 框与 Python 960 动态口径一致，质量无损。
7. **rec 只有 320 单档**：超宽文本行压缩到 320（等比→内容宽 min(320, ceil(48·w/h))），
   超长行识别质量下降；320/480/640 多档模型是 P5 优化项（converter_lite 可随时补转）。
8. **cls_s.ms 已加载但未启用**：当前用宽高比 (>1.5) 判竖排旋转（P1/P2 口径），cls 180°
   判断留作 PipelineConfig 开关（模型已在 Init 里构建，开销 0.5MB/加载一次）。

## 与 Python 版的差异说明

- det/结构 bbox 严格对齐（6.4e-5 / 3.0e-5）；图像预处理为浮点 bilinear vs cv2 定点
  （全图差 ~0.0123 归一化域，P3 结论），e2e 端到端 GT 仍 20/20。
- det 后处理用 8 连通域 + 轴对齐 bbox（替代 cv2.findContours/minAreaRect），表格截图
  口径下框数与命中一致；旋转文本框（非轴对齐）待真机实测后评估是否补 minAreaRect。

## 下一步（P5）

- [x] DevEco 真机跑通 e2e（arm64 CPU 955~1060 ms；NPU/NNRT 加速另测）
- [ ] arm64 性能优化：det/rec 分阶段耗时剖析（hilog 隐私脱敏，需埋点细化）、NNRT/NPU 加速
- [ ] xlsx 导出（libxlsxwriter 编译进 NDK）+ 系统分享；ModelManager 按需下载落地
- [ ] rec 多宽度分档（480/640）；图像清理（去章/去水印）、多图批量
