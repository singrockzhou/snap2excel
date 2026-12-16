# P1 · ONNX 验证与 MindIR 转换（已完成 ✅）

> 目标：PP-OCR mobile det/rec 在本机 ONNX Runtime 跑通端到端识别，转成 MindIR，
> 并用 MindSpore Lite 运行时（与鸿蒙 NDK 同一套）验证推理数值对齐。
> 完成日期：2026-12-16

## 最终结果

| 验证项 | 结果 |
|---|---|
| ONNX 端到端（det→透视裁剪→rec→CTC） | **18/18 单元格全部命中**，123 ms（x86 CPU） |
| ONNX → MindIR 转换 | det/rec/cls 三模型 `CONVERT RESULT SUCCESS:0` |
| MindIR 性能（benchmark，4 线程 x86 CPU） | det 28.2 ms / rec 10.5 ms / cls 1.0 ms |
| MindIR vs ORT 数值对齐（C API 实测） | det max diff **6.4e-5**，前景像素完全一致；rec max diff **5.9e-5**，CTC 解码正确解出「姓名」 |

结论：**MindIR 转换无数值损失，MindSpore Lite 运行时推理通过，P1 验收通过。**
下一步 P2：接入 SLANet 表格结构模型，HarmonyOS NDK 真机运行。

## 模型文件

| 文件 | 大小 | 说明 |
|---|---|---|
| `mindir/det_s.ms` | 2.3 MB | 静态输入 1,3,352,640（NHWC） |
| `mindir/rec_s.ms` | 10.6 MB | 静态输入 1,3,48,320（NHWC） |
| `mindir/cls_s.ms` | 0.5 MB | 静态输入 1,3,48,182 |
| `mindir/det_v3.ms` 等 | — | 动态 shape 版：可转换成功，但 Windows 运行时 kernel 执行失败，见坑 5 |
| `onnx/` | det 2.4M / rec 11M / cls 572K | RapidOCR 转换的 PaddleOCR 官方 v3 mobile 模型 |

## 关键结论（鸿蒙端 C++ 实现必须遵守）

1. **MindIR 输入是 NHWC**（converter 自动从 NCHW 转置）：C++ 预处理输出的内存排布
   必须是 H×W×C 交错格式，不能直接喂 NCHW，否则输出乱序（症状：det 概率图错位、rec 乱码）。
2. **动态 shape 模型 Prepare 成功但 kernel 执行失败**（Windows 运行时；鸿蒙 NDK 版本未测）。
   生产方案：转换时用 `--inputShape` 固定 shape，多宽度分档（rec 用画布补边到 320/480/640，
   与 PaddleOCR 官方 rec 预处理按 batch 最大宽高比生成画布的策略一致）。
3. **det 输入 H/W 必须是 32 的倍数**：右侧/下侧补边；框坐标回映只除 resize 比例，补边不参与缩放。
4. **`cv2.boxPoints` 点序不保证从左上角开始**：透视裁剪前必须重排为 [左上,右上,右下,左下]。
5. **rec 字典**：索引 0 = blank，1..6623 = ppocr_keys_v1.txt，6624 = 空格；模型元数据
   `character` 内嵌同一字典可校验。
6. **Windows C API 路径编码**：`MSModelBuildFromFile` 等接口的 `char*` 按 ANSI(GBK) 处理，
   含中文路径需 `path.encode('mbcs')` 或使用纯 ASCII 路径（鸿蒙 NDK 无此问题）。
7. **同进程加载第二个模型会触发 C++ 运行时崩溃**（"pure virtual method called"，
   Windows 运行时现象；鸿蒙 NDK 需在 P2 复测）。当前验证脚本按 det/rec 分进程执行。

## 环境搭建记录（Windows 上跑通 converter 的完整过程）

- **converter 来源**：`mindspore-lite-2.11.0-win-x64.zip` 官网 Windows 包自带
  `tools/converter/converter/converter_lite.exe`（pip 无 Windows 版 mindspore_lite，WSL 被本机策略禁用）
- **依赖修复**（converter_lite.exe 及全部 libmindspore DLL 放同目录后可加载）：
  - `libgcc_s_seh-1.dll`、`libstdc++-6.dll`：MSYS2 `gcc-libs 16.1.0-7`（16.x 的 libstdc++ 删除了
    `__emutls_v._ZSt11__once_call` 等符号会导致加载失败，**必须用 GCC 14 的 libstdc++**，已存 `libstdc14.dll`）
  - `libssp-0.dll`：新版 MSYS2 已移除，从 `mindspore-lite-1.9.0-win-x64.zip` 的 `tools/converter/lib/` 提取
  - `libwinpthread-1.dll`：Git for Windows `mingw64/bin` 自带
- **验证脚本**：`validate_mindir.py` 用 ctypes 走 C API（与鸿蒙 NDK 完全相同的调用序列：
  MSContext → MSModelBuildFromFile → MSTensorSetData → MSModelPredict）

## 文件清单

| 文件 | 说明 |
|---|---|
| `models/` | PaddleOCR 官方推理模型（pdmodel/pdiparams，v4 det/rec + v2 cls） |
| `onnx/` | ONNX 模型（RapidOCR 转换的官方 v3 det/rec/cls） |
| `ppocr_keys_v1.txt` | rec 字典（6623 字） |
| `make_test_image.py` / `test_table.png` / `test_table_gt.json` | 测试图与标准答案 |
| `validate_onnx.py` | ONNX 端到端验证（onnxruntime） |
| `validate_mindir.py` | MindIR C API 推理验证（用法：`python validate_mindir.py det` / `rec`） |
| `convert_mindir.sh` | MindIR 转换脚本（Linux 版写法参考） |
| `mindspore-lite-2.11.0-win-x64/` | converter + benchmark 运行环境（含修好的 DLL） |

## 下一步（P2）

- [ ] SLANet_plus 表格结构模型转 MindIR（表格第二段流水线）
- [ ] HarmonyOS NDK（libmindspore-lite_ndk.so）真机加载 det_s/rec_s.ms，确认动态 shape 支持情况与多模型共存
- [ ] C++ 端实现与本验证相同的预处理/后处理（注意上面 7 条结论，尤其 NHWC）
- [ ] 性能基准：真机 CPU/NPU（Neural Network Runtime）耗时对比
