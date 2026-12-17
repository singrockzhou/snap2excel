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

---

# P5b（2026-12-17）：合并单元格 + PDF libharu 矢量还原

按用户确认清单第 1、6 项实施：

## 合并单元格（colspan/rowspan）

- 结构字典本就含 `colspan="2".."20"` / `rowspan="2".."20"` token，模型能输出合并信息，
  原 `AssignTexts` 只数 `<td>` 丢掉了 span。
- `table_structure.cpp AssignTexts` 重写：解析 `<td` / ` colspan="N"` / ` rowspan="N"` /
  `>` token 流 → 锚点单元格（row/col/rowspan/colspan/step/bbox/text）+ 稠密网格
  （覆盖位置为空串）。`StructureResult`/`PipelineResult` 增加 `cells`、`n_cols`。
- 导出：
  - XLSX：`<mergeCells>`（A1 1-based 引用区间，锚点 + 区间即可，覆盖格不写值）
  - DOCX：锚点 `<w:gridSpan>` + `<w:vMerge w:val="restart"/>`，rowspan 覆盖位补
    `<w:vMerge/>` 续格（同行 colspan 覆盖位随锚点 gridSpan 隐去），每行总跨度一致
- 主机验证：合成 3×4（A1:B1 colspan=2 + D2:D3 rowspan=2）→ openpyxl
  读回 merged_cells `{A1:B1, D2:D3}` 正确；DOCX gridSpan=2 + vMerge=2 正确。
  已修 bug：mergeCell ref 首版误用 0-based 行列号。

## PDF libharu 矢量还原（原第 1 条升级）

- libharu 2.4.4 vendor 进 `entry/src/main/cpp/third_party/libharu`（src/include/LICENSE，
  手写最小 `config/hpdf_config.h`，关 zlib/png，零外部依赖），CMake 静态库（OHOS）+
  gcc 静态库（MinGW 主机）双平台同源编译。
- 字体：运行时逐候选探测系统 TTF（设备 `/system/fonts/HarmonyOS_Sans_SC*.ttf` →
  主机 `C:/Windows/Fonts/simhei.ttf`），`HPDF_LoadTTFontFromFile(embed=TRUE)` 嵌子集，
  `HPDF_UseUTFEncodings`（UTF-8 → Identity-H）+ 自动 ToUnicode → 中文矢量文本，
  可复制可检索。无可用字体/无 bbox → 降级为 P5 截图 JPEG 嵌 A4（代码保留）。
- 版式：按识别 bbox 等比缩放水平居中排 A4，锚点格画边框矩形（首行浅灰底），
  数字右对齐/文本左对齐，过宽先缩字号（9→5.5pt）再按 UTF-8 字符边界截断加省略号。
- 关键坑：
  1. libharu 的 HPDF_Doc 一旦出错即进入失效态——首个候选字体 ENOENT 后，后续候选全部
     报 HPDF_INVALID_DOCUMENT。解法：每个候选字体独立建 doc，成功者保留复用。
  2. MinGW ar 处理不了中文路径（gcc/g++ 反而可以）——先在 ASCII 路径（E:/s2e_p4/arwork）
     打包 libhpdf.a 再链接。
  3. 版本宏不要在手写 hpdf_config.h 里重复定义（与 hpdf_version.h 冲突）。
- 主机验证（tools/p4 host_validate）：
  - `export`：e2e 识别结果 → PDF 320KB 矢量产物，pypdf 文本提取
    "姓名 产品 数量 金额 张三 笔记本 2 16.00 …" 与识别结果完全一致
  - `merge`（新增合成合并场景阶段）：三格式 PASS + check_exports.py --merge 全 PASS
  - check_exports.py 升级：自动识别矢量/截图 PDF（FontFile2 → 矢量校验：
    Identity-H + ToUnicode + BT/ET + 无 DCTDecode）
- 真机（MLN-AL00 已重连）：新 HAP 安装 → 自测识别 5×4（1050ms）→ 导出 PDF：
  native 生成成功（UI 确认 "PDF 文档 已生成"），picker 弹出正常；返回取消后状态正确
  （清单第 9 条行为验证）。沙箱文件权限限制无法拉回 PDF 做内容字节级校验，
  与主机同源代码已验证（风险见下）。
- 已知非阻塞现象：Windows 主机 host_validate 各阶段逻辑 PASS 但进程退出时偶发
  堆损坏（0xC0000374）——P5 HEAD 版同样复现，属 mslite Windows 运行时退出清理
  已知问题（P1 坑 7 同源），与本次改动无关，验收以输出文本为准。

## 遗留风险（更新原清单）

1. 真机 PDF 内容未做字节级校验（沙箱权限拉不出文件）；字体用 HarmonyOS Sans
   与主机 simhei 不同，若 HarmonyOS Sans 为 CFF/OTF 变体会使矢量路径失败并静默
   降级为截图 PDF（UI 无法区分）——建议真机 WPS 打开 PDF 能选中文字即矢量生效。
2. P5 清单其余项不变：数值/长数字串按列语义判定（4）、导出重识别（3）、
   多图单页 PDF（7）、PC 实测（8）、cacheDir 清理（9）。
