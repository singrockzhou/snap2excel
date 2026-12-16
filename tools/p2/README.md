# P2 · SLANet_plus 表格结构模型 → MindIR ✅

**结论：SLANet_plus 无法直接转 MindIR（解码器是 ONNX Loop 自回归循环），已通过"单步拆分"架构解决并全量验收通过。** 端到端流水线（det → rec → 表格结构 → 单元格文本填充）在 MindSpore Lite C API 上 20/20 单元格全部正确。

## 结果总览

| 验证项 | 结果 |
|---|---|
| ONNX Loop 转 MindIR | ❌ 原生不支持（`Loop`/`If` 均在 UNSUPPORTED 列表） |
| 拆分方案等价性 | ✅ probs max diff 5.5e-6，bbox 3e-6（vs 原整模型 ORT） |
| encoder MindIR | ✅ 5.4MB，C API 推理 28ms（x86 4 线程），vs ORT max diff 5.3e-5 |
| step MindIR | ✅ 2.2MB，单步 0.17ms，31 步解码共 ~11ms，序列与原模型逐 token 一致 |
| 端到端（det+rec+结构+填充） | ✅ 20/20 单元格（含 2 个空格）与 test_table_gt.json 完全一致 |

产物：`slanet_encoder_s.ms`（编码器）+ `slanet_step_s.ms`（解码单步）+ 结构字典 `table_structure_dict_embedded.txt`。

## 为什么必须拆分

原 ONNX 的解码器是自回归 GRU 循环，paddle2onnx 导出为 `Loop` 算子（1024 次上限，循环体 235 节点，内含 `If`）。MindSpore Lite 2.11 converter 明确不支持 `Loop`；探测实验证明除 `If` 外循环体所有算子（OneHot/ScatterElements/Range/Tile/Expand 等）都支持，但 `If` 同样不支持且无法绕过 → 整体展开和整体转换两条路都死。

**解决方案：单步拆分**
- `slanet_encoder.onnx`：外层图主干（MobileNetV3 backbone + attention 特征），输入 `x[1,3,488,488]` → `features[1,256,96]`
- `slanet_step.onnx`：解码单步（OneHot token 嵌入 → attention → GRU cell → 结构 logits[50] + bbox[8] + argmax），自回归循环由 C++ 驱动

## 语义推导（拆分正确性的依据，实测验证）

1. **eos 锁存器可删**：循环体内的 `If` 只做两件事——遇到 token 49（eos）置位锁存器、维护循环终止条件。循环语义 = "emit eos 即退出"，C++ 侧 `if (next_token == 49) break;` 完全等价。
2. **散写缓冲链可删**：原模型用 ScatterElements 把每步 logits/bbox/token 写进 [b,500,·] 预分配缓冲。单步模型直接输出每步的 `logits[1,50]` / `bbox[1,8]`，缓冲改由 C++ 追加。
3. **原模型终止判断滞后一行**：emit eos 后原循环还会多跑一步（输出多一行 'sos' 垃圾数据），下游解码器遇 eos 即停，永不消费该行 → 拆分版 31 行 vs 原版 32 行，语义等价（数值对比取重叠区间）。
4. **状态集**：hidden `[1,256]` float32（初始零）、prev_token `[1]` int32（初始 0=sos）。token 表 = 模型元数据内嵌 48 token + `sos`(0)/`eos`(49)，已导出为 `table_structure_dict_embedded.txt`。

## 踩坑清单（P3 C++ 移植必须遵守）

1. **HardSwish 必须替换**：MSLite 2.11 缺 HSwish 原语（96 处警告），需用 `x·Clip(x+3,0,6)/6` 等价替换（`fix_hardswish.py` 已处理，替换后 vs ORT diff 1.9e-6）。
2. **encoder 输入是 NHWC** `[1,488,488,3]`，C++ 预处理按 HWC 交错排布喂内存（与 P1 det/rec 同一坑）。
3. **step 模型输入**：`features[1,256,96]` / `hidden[1,256]` / `prev_token[1]`（int32），转 MindIR 时用 `--inputShape=features:1,256,96;hidden:1,256;prev_token:1` 固定。
4. **结构 bbox 是 488 画布归一化坐标**（4 点 8 值）：`x_orig = x·488/ratio`（ratio = 488/max(h,w)，均匀缩放，补边区除外）。rapid_table 的两步缩放（×(w,h) 再 ×(488/(w·ratio))）与此等价。
5. **bbox 行按"步索引"与 td token 对应**，不是按单元格计数对应——第 i 个 td token 用第 i 步的 bbox 行。
6. **单步模型循环 500 次上限**（原模型 max_len=500），遇 eos 提前退出。
7. 单元格文本匹配用"文本框中心 → 包含它的单元格中中心最近者"+ 全表最近兜底（数字/窄文本框常落在单元格 bbox 之外）。
8. rec 裁剪图高宽比 > 1.5 需逆时针旋转 90°（竖排数字"1"这类窄框），否则 CTC 解出空串。

## C++ 伪代码（鸿蒙 NDK 参照）

```cpp
// 1. encoder（一次）
auto feats = encoder.predict(x_nhwc_488);            // [1,256,96]
// 2. 解码循环
float hidden[256] = {0}; int prev_token[1] = {0};    // sos
std::vector<Row> rows;
for (int step = 0; step < 500; ++step) {
    auto out = step.predict(feats, hidden, prev_token);
    rows.push_back({out.logits, out.bbox});           // 收集每步
    hidden = out.new_hidden; prev_token = out.next_token;
    if (prev_token[0] == 49) break;                   // eos
}
// 3. 后处理：softmax(logits rows) → argmax → token 序列（遇 eos 截断）→ HTML 结构
// 4. bbox 换算原图坐标 → 文本填充 → HTML 表格
```

## 文件清单

| 文件 | 说明 |
|---|---|
| `slanet_plus.onnx` | 原始整模型（ModelScope RapidAI/RapidTable，7.5MB） |
| `build_split.py` | 拆图脚本（encoder / step 抽取 + 重命名） |
| `fix_hardswish.py` | HardSwish → Clip 算术替换 |
| `make_probe.py` | MSLite 算子支持度探测图（证明 Loop/If 是仅有的阻断点） |
| `slanet_encoder_s.ms` / `slanet_step_s.ms` | **MindIR 交付模型** |
| `validate_split.py` | ONNX 拆分等价性验证（PASS） |
| `validate_mindir_p2.py` | **端到端验收**：MindIR C API 全流水线 vs GT（PASS） |
| `final_table.html` | 端到端识别结果（与 GT 20/20 一致） |

## 性能与 P3 展望

x86 4 线程：encoder 28ms + 解码循环 ~11ms ≈ 39ms/张（不含 det/rec 123ms）。真机 arm64 上 MindSpore Lite 走 NNRT/NPU 加速 encoder 是下一步优化点；解码循环本身极轻（单步 0.17ms）。

P3 任务：把 `validate_mindir_p2.py` 的调用序列移植为 `entry/src/main/cpp/pipeline/` 的 C++ 实现（NAPI 已有骨架），模型文件放入 rawfile 按需下载。
