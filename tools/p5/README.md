# P5 · 导出三格式（XLSX/Word/PDF）+ 鸿蒙 PC 适配

> 完成日期：2026-12-17。核心交付：识别结果 → `table_export.xlsx / .docx / .pdf`，
> 无第三方库（自写 minimal ZIP/OOXML/PDF writer，纯 C++ 与 pipeline 同风格）；
> ArkTS 侧 DocumentViewPicker 另存；`deviceTypes` 增加 `2in1` + UI 宽屏居中适配。

## 实现方案（关键决策）

| 格式 | 实现 | 说明 |
|---|---|---|
| XLSX | 自写 minimal OOXML：`[Content_Types]`/rels/workbook/sheet1（inlineStr + 数值格） | 数值判定 `^-?\d+(\.\d+)?$`（≤15 位）→ 数值单元格，"16.00" 落库为数值 16 |
| DOCX | minimal OOXML：`word/document.xml` 单表 `w:tbl` + 全边框 | 基础表格，不带样式/合并单元格 |
| PDF | 自写最小 PDF writer：原图 → stb JPEG(q90) → DCTDecode 嵌入 A4 页等比居中 | 无字体嵌入依赖（见问题清单 #1） |
| 容器 | 自写 ZIP writer（STORE + CRC32） | OOXML 规范允许 stored 条目；XLSX 3.2KB / DOCX 4.2KB |

代码：`entry/src/main/cpp/pipeline/table_export.{h,cpp}`（约 430 行）；
NAPI：`exportTable(imagePath, modelDir, format, outDir)` → Promise<输出文件路径>；
UI：识别结果区下方三按钮（绿 XLSX / 蓝 Word / 红 PDF）→ 生成至 cacheDir →
DocumentViewPicker 保存。导出为无状态设计：独立重跑识别（设备约 1s），避免缓存一致性问题。

## 验证结果

### 主机（Windows，同一份源码）
- `host_validate.exe export`：xlsx 3259B / docx 4212B / pdf 33603B，magic 全 PASS
- `tools/p5/check_exports.py`：ZIP CRC + XML well-formed + 内容抽查全 PASS；
  PDF xref 偏移逐条精确 + A4 + DCTDecode
- **openpyxl 真实打开 xlsx**：`[('姓名','产品','数量','金额'),('张三','笔记本',2,16.0),...]`
  ——数值类型正确、文本完整

### 真机（HarmonyOS 7.0 / MLN-AL00）
- 识别链路：5 行 × 4 列全对（P4 已验证口径）
- 导出真机自动化验证：设备 USB 断连未执行完，待重连补测（`tools/p5/device_ui.py`
  已备好 dumpLayout 定位 + uitest 点击的自动化脚本）

## 新增/修改文件

- `entry/src/main/cpp/pipeline/table_export.{h,cpp}`（新增）+ `stb_image_write.h`（v1.19）
- `entry/src/main/cpp/napi/ocr_napi.cpp`：`exportTable`（async work，模式同 recognizeTable）
- `entry/src/main/cpp/types/libentry/Index.d.ts`：`exportTable` 声明
- `entry/src/main/ets/services/OcrService.ets`：`exportFile(imageUri, format, context)`
- `entry/src/main/ets/pages/Index.ets`：三格式导出按钮 + picker 另存 + PC 宽屏 760vp 居中
- `entry/src/main/module.json5`：deviceTypes 增加 `2in1`
- `tools/p4/host_validate.cpp`：`export` 阶段；`tools/p5/check_exports.py`、`tools/p5/device_ui.py`

## 问题与假设清单（供逐项确认）

1. **PDF 为"截图图片页"而非矢量文本表格**：中文矢量文本需 CJK TTF 嵌入
   （libharu/字体子集化），复杂度高；当前实现把原图高质量嵌入 A4，
   文字不可选中/检索。若需可检索文本层，后续引入 libharu + 系统字体升级。
2. **XLSX/DOCX 用自写 writer 而非 libxlsxwriter/三方库**：免 zlib/三方移植，
   产物已过 zipfile/openpyxl 校验；未压缩（STORE）文件略大，Excel/WPS 兼容性
   已按 OOXML 最小集实现，建议真机 WPS 打开终验。
3. **导出时重新识别**（约 1s）而非缓存上次结果：无状态、简单、不会与图片
   切换产生陈旧数据；代价是点导出多等 1 秒。
4. **数值判定**：`16.00`→数值、`60.30`→数值；纯长数字串（如手机号/单号）
   也会被写成数值类型，Excel 会显示成科学计数法——如需按文本保留需按列语义判定。
5. **PC（2in1）适配范围**：deviceTypes + 宽屏内容列 760vp 居中；未做
   多窗口/键鼠细节与 PC 专属布局；PC 安装需在 PC 上重新自动签名（现有签名材料
   绑定手机 UDID）。
6. **合并单元格未表达**：P2 结构解码有 `<td>` 位置信息但 PipelineResult 只存
   行列文本，XLSX/DOCX 均为逐格铺开；"合计"行的空格以空单元格呈现。
   如需 colspan/merge，需扩展 PipelineResult 携带 span 信息。
7. **PDF 单图单页**：多图合并 PDF 未实现（P5 范围外的 P6 候选）。
8. **picker 在 PC 自由窗口下的表现**未实测（无 PC 设备）。
9. **DocumentViewPicker 取消选择**（用户点返回）时，文件仍留在 cacheDir，
   UI 提示"已生成（未选择保存位置）"，不清理临时文件。
