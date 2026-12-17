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

---

# P5c（2026-12-17）：P5 问题清单全项落地

用户回复"所列问题，全部实现"——第 1、6 项已于 P5b 完成，本节覆盖其余各项。

## 清单3：导出缓存（原"导出时重新识别"）

- `ocr_napi.cpp`：进程级缓存 `map<image_path+'\x1f'+model_dir, PipelineResult>`（容量 8，
  超限整体清空）。`recognizeTable` 成功后写入；`exportTable`/`exportMultiPdf` 命中直接
  复用，未命中才重跑。真机验证：自测识别后点导出，hilog 仅 "export ok"（无重复识别）。

## 清单4：长数字串列语义判定

- `table_export.cpp ComputeTextColumns`：列级判定——≥60% 非空值为纯数字长串
  （≥8 位、无符号无小数点）→ 整列按文本写。占比口径天然兼容中文表头行
  （"电话"不是数字串但只占 1/N）。
- 第一版"整列全部为数字串"被表头"电话"否决（check_exports 抓到 B 列仍写成数值），
  改占比后通过。
- 验证：openpyxl 读回 numeric_export.xlsx——电话列 type='s' 且值原样 11 位，
  金额列 type='n'（16.0/60.3/3）。

## 清单7：多图合并 PDF

- PDF 层重构：`ExportPdfVector`（单文件）→ `AddVectorPage`（向既有 doc 追加一页）+
  `AddScreenshotPage`（libharu `HPDF_LoadJpegImageFromMem` 嵌原图 JPEG，替换原自写
  单页 PDF writer）+ `ProbeCjkFont`（每候选独立 doc 探测，胜出字体重载进正式 doc）。
  字体探测与页面容器解耦：无字体时全部页仍可走截图降级。
- `ExportMultiPdf(results, image_paths, out_path)`：每图一页，矢量页优先、逐页降级；
  `ExportResultToPdf` 变为单页包装。
- NAPI `exportMultiPdf(imagePaths[], modelDir, outDir)` → Promise<路径>；ArkTS 图片
  多选（`PhotoSelectOptions.maxSelectNumber = 9`；此 SDK 的 `select(option, count)`
  重载不存在，count 参数会错配到回调版重载）→ >1 张时 UI 出现"导出合并 PDF（N 张）"，
  "开始识别"逐张识别全部入缓存，导出零重复识别。
- 主机验证 `host_validate multipdf`：3 页合成场景（2 矢量 + 1 无 bbox 截图降级），
  pypdf 读回 pages=3，页1/2 文本提取 "A1 B1 C1…/甲 乙 丙…"（中文矢量），页3 无文本层
  （截图页），结构校验 check_exports.py --multipdf PASS。

## 清单9：cacheDir 临时文件全生命周期清理

- ArkTS `cleanExportTmp`：aboutToAppear 清残留；picker 取消（uris 空）与保存成功后
  都删除本次临时文件（原行为是"取消后保留并提示路径"）。
- 真机验证：导出前 cacheDir 无 table_export.pdf → 点导出 PDF → picker 弹出
  （文件名 snap2excel_*.pdf 可见）→ Back 取消 → cacheDir 中 table_export.pdf 已删除。

## 清单5：PC 宽窗双栏

- `onAreaChange` 判宽（>700vp）→ 双栏布局：左侧操作流（标题/预览/按钮/消息），
  右侧结果预览与导出按钮；手机单栏不变。未做多窗口/键鼠细节（无 PC 设备，见遗留）。

## 其他踩坑

- `@kit.CoreFileKit` 不导出 `DocumentViewPicker`/`DocumentSaveOptions` 顶层名——
  必须走 `picker.DocumentViewPicker` 命名空间（P5 修过一次，P5c 重写 Index.ets 又踩，
  已记入源码）。
- 模块级函数内 `err as ESObject` 触发 arkts-no-any-unknown；沿用 P5 的 catch 内联
  三元链写法。
- 合成测试数据传参 `const char *const rows[3][3]` 传单行数组导致读越界
  （std::string from null 崩溃）——gdb 定位。

## 遗留（供确认）

1. 真机 WPS 打开 XLSX/DOCX 终验（清单2）——无法自动化，需人工打开确认。
2. PC 设备安装与 picker 自由窗口表现（清单5/8）——签名材料绑定手机 UDID，
   需在 PC 上重新自动签名后实测；宽屏双栏已实现但未经真机 PC 验证。
3. 多图合并 PDF 真机实测（相册需 ≥2 张表格图）——C++/NAPI/ArkTS 全链路已被主机
   multipdf 阶段与合成数据覆盖，真机仅差 UI 多选人工操作。
4. 数值列语义是启发式：整列大整数（≥8 位无小数点）会被当 ID 列按文本写。

## P6：复杂版式分流（2026-12-17 下午）

用户反馈：输入结构稍复杂（句子列表/带层级文档/复杂合并表）时结果失效。
三张真实测试图（账户余额表 / Unit 2 重点句子 / 人力资源规划书）驱动修复。

### 定位的根因

1. **det 坐标回映射 bug（老 bug，非方形图暴露）**：det letterbox 是等比缩放，
   但回映射 x/y 分别除以 `kDetW/img.w`、`kDetH/img.h`——竖高图上 x 全部压缩
   失真。test_table.png 接近方形，P1~P5 全部 GT 验证恰好没暴露。修复：单一
   等比 ratio。修复后 e2e GT 仍 20/20（无回归）。
2. **rec 超宽行压缩崩坏**：`Preprocess` 把等效宽 >320 的行压缩到 320 画布，
   文档长句（等效宽 900+）字形 3 倍压扁 → "Asarockmusiclov" 类粘连漏字。
   修复：`RecLineText` 分段识别——等效宽 300/段、段间重叠 64、切分点吸附
   垂直投影谷底（字符间隙，`FindValleyX`）、CTC 文本重叠去重拼接
   （`MergeRecSegments`：精确重叠 → acc 去尾/next 去首 1 字符容错）。
3. **SLANet 对非表格硬套表格结构**：文档图输出单列/两列伪表，文本被塞进
   大块单元格。修复：版式三路分流（见下）。

### 版式三路分流（pipeline.cpp 步骤 4b）

- 结构成功（n_cols≥2 且 cells≥2）→ 原表格路径（colspan/rowspan 只在这里有）；
- 结构失败但 det 框多列对齐 → **几何网格重建** `RebuildGridByGeometry`
  （doc_layout.cpp）：行聚类 + x0 列位聚类（相邻差 <0.8×行高）+ 列频率过滤
  （≥30% 行）+ 平均每行块数 ≥1.5 才触发；产出无合并信息的网格（行列保位）。
  余额表实测 18 行 × 6 列（截图自带 Excel 界面边缘会混入少量噪声行）；
- 其余（单列/左对齐聚焦）→ **文档模式** `BuildParagraphs`：行聚类（cy 聚合、
  组内 x0 排序拼接）→ 折行合并成段落（编号/符号开头强制断段；前段尾非终结
  标点放宽行距；字号相近才合并，标题不吸并）→ 层级分类（h≥1.3×中位数=标题 /
  首段居中短文本=标题 / h≥1.08 且居中=副标题 / "一、"=节标题 / 编号•=列表 /
  其余=正文），保持原图阅读顺序与缩进。

### 导出侧

- DOCX `ExportDocxDocument`：段落流（无 w:tbl），标题居中加粗 18pt、副标题
  居中 14pt、节标题加粗 15pt、列表缩进 420 twips、正文 12pt；
- PDF `AddDocVectorPage`：按段落 bbox 版式重绘（无表格边框），标题/副标题
  页面居中、其余按识别 x0 缩进，字号按行高比例映射（clamp 6~26pt），
  长段逐字符自动换行不截断；
- XLSX：文档模式 rows 即单列网格，现有路径直接可用；
- NAPI recognizeTable 返回 isDoc/paragraphs/paragraphTypes；
  ArkTS TableResult 扩展 + Index.ets 文档模式段落预览（标题居中加粗、列表缩进）。

### 验证（tools/p4 host_validate doc + check_exports.py --doc）

- balance：is_doc=0，几何重建 18×6，xlsx/docx/pdf 三格式 PASS；
- sentences：is_doc=1，14 段（标题+说明+12 句，中英文各归本句，序号列表）；
- plan：is_doc=1，6 段（标题/节标题/4 个 bullet 各一段，折行完整合并）；
- check_exports --doc 9/9：python-docx 断言段落样式（居中+加粗）、
  pypdf 文本层关键词命中（sentences 3/3、plan 4/4）、矢量 PDF 结构精确；
- 回归：e2e GT 20/20、numeric/multipdf（p5c）PASS；
- OHOS 构建：hvigor assembleHap BUILD SUCCESSFUL（C++ 新文件 doc_layout.cpp +
  NAPI + ArkTS 全链编译，签名 HAP 产出）。

### 已知上限（记录，不修）

- rec 精度：mobile SVTR 对小字英文仍有误识（"Righat"/"Bejing"/重复片段）——
  分段拼接只能消结构错误，字符精度受模型上限约束；
- det 连框：紧密居中的标题+副标题偶发连成一个框（DBNet 特性），层级会粗化；
- 几何重建无合并信息（复杂表的 rowspan 需 SLANet 结构成功才有）；
- 截图自带的窗口边缘 UI 元素（Excel 行号列标）会混入识别结果。

## P6.1：rec 分段拼接字符级对齐（2026-12-17 傍晚）

用户反馈导出文档里出现"栏：/非：/车："等乱码字（规划书段首）。
根因：rec 长行分段时**段尾**按 300 等效宽硬切进字符中间（段首吸附了字符间隙，
段尾没有），半个字被 rec 认成偏旁/乱码字（栏/非/车/氵/纟/月）；旧的文本重叠
去重拼接对齐失败时直接拼接，伪影留了下来。

修复（pipeline.cpp `RecLineText`）：
- 段尾也吸附字符间隙；谷底阈值放宽到 h/4（小字号抗锯齿间隙 3~5 灰像素）
- 段内裁切边（非行首尾）上 margin < 0.15h 的残片字丢弃（邻段重叠区有完整读数）
- 段间拼接改「位置 + 编辑距离对齐合并」：每段 rec 输出带时间步，线性映射回行内 x；
  重叠区（窗口 ±0.6h 松弛）两段字序列 DP 对齐（替换代价 2=删+插，回溯优先对齐、
  取离裁切边更远的读数）——相同字只留一次、错字取可靠者，不再依赖两段文本一致
- 行尾末字压在 content_w 边界被填充区过滤误删 → 容差 1 时间步
- 调试：环境变量 S2E_REC_DEBUG=1 打印每行分段与逐字 x 轨迹

验证：规划书/句子文档接缝伪影清零（仅剩模型级误识如"新酬"）；
check_exports --doc 9/9；e2e 20/20；p5c PASS；真机 v0.6.2 内置文档自测 6 段、
导出 docx 6 段 0 表格文本干净。

## P7：英文识别修复——空格恢复 + 词间距补全 + 行结构保持（2026-12-17 傍晚）

用户反馈：英文内容导出乱码、错词、单词粘连无空格（"AsarockmusicloverIplaythe..."）。

### 根因

1. **空格类被丢弃**：rec 模型输出 C=6625（0=blank，1..6623=ppocr_keys_v1.txt，
   6624=空格 use_space_char）。`CtcDecode` / `RecOncePos` 把 `best-1 >= charset.size()`
   直接跳过 → 空格永远不输出，英文单词全部粘连。
2. **空格类漏检**：模型对部分词间空格只在 blank 步给出次高概率（0.05~0.5，
   argmax 是 blank），argmax 解码仍会漏空格（electric guitar / to enjoy / in our…）。
3. **分段切点丢空格**：分段切点常吸附在词间空格谷底，空格贴裁切边被
   edge_drop 残片过滤丢弃（"electricguitar"）。
4. **中英之间空格**：模型对 ASCII↔汉字间空格不敏感（"Unit 2 重点句子" 的 2|重）。
5. **换行结构丢失**：文档模式把中文句和下方缩进的英文译文行合并成同一段，
   原图的两行结构被压平。

### 修复

- `ocr_rec.cpp` `CtcDecode` / `pipeline.cpp` `RecOncePos`：
  - 空格类（idx == charset.size()）输出 ' '；
  - blank 步空格概率 ≥0.05 且前后最近非 blank 字符均为 ASCII 时补空格
    （用 prev_char 跨多个 blank 步判定；中文块里该概率只出现在数字/标点
    边界，规则限定 ASCII-ASCII 不误伤中文）；
  - `NormalizeSpaces`：折叠连续空格、去首尾；删除两个非 ASCII 字符之间的
    空格（汉字间不插空格）；列表编号 "1.作为" → "1. 作为"。
- `RecLineText`：统一走带字位置路径（单段也走）；段边残片过滤对空格豁免
  （两侧段都保留时由 AlignMerge 去重）；合并后按像素空白列宽补
  ASCII↔汉字间空格（仅汉字表意文字 U+4E00..9FFF，全角标点有右侧留白不参与；
  空白 ≥0.30×行高）。
- `doc_layout.cpp` `BuildParagraphs`：前段以句末标点（。！？.!?，不含分号）
  结束且下一行右缩进 >0.8×正文行高 → 独立成段（英文译文行保留换行与缩进）；
  副标题增加短文本限制（n_chars≤30），避免满宽长句被误判居中副标题。
- `table_export.cpp` `ExportDocxDocument`：非居中段落统一按 x0 相对左基准
  换算缩进（1px≈15 twips），英文行缩进 345 twips 与原文一致；PDF 矢量页
  沿用 x0 定位，自然保持缩进。

### 验证

- sentences 26 段：标题 + 说明 + 12 组「中文句 / 英文译文行」独立成段，
  英文全句空格正确（electric guitar / to enjoy / hobby together / in our /
  over/ more），与原图逐行一致；PDF 文本层逐行可提取。
- plan 6 段（bullet 折行仍完整合并）；balance 表格 16×5 不变。
- `check_exports.py --doc` 9/9 PASS；e2e 20/20；p5c PASS；HAP v0.6.4 构建成功。
- 已知上限：mobile rec 汉字近形误识（着→署、薪→新）为模型精度上限。

### 调试

- `S2E_REC_DEBUG=1`：打印分段与逐字 x 轨迹；
- `S2E_DOC_DEBUG=1`（host_validate doc）：打印段落 x0/y0/height。

## P8：Excel 截图还原——表格样式采样导出 + 小字识别提准 + 词表纠错（2026-12-17 晚）

用户要求：用 App 本身把资产负债表截图还原为 xlsx，单元格内容/结构/合并/对齐/字体/颜色/边框/背景/数字格式尽量与原图一致。

### 识别提准

- **小字双变体 + 词表重排（RecLineText 单段行，crop.h ≤ 22px）**：
  同一裁剪跑两次 rec——A 原图；B 去网格线（整行/整列 ≥80% 暗像素涂白）+ 按墨迹
  外接框紧裁（+1px 边距，小字占满 48 高画布）。两读数分别算「到财报词表
  kLexicon 的最小编辑距离」：距离小者胜（可被词表纠正的读数更可信），相同按
  平均置信度；非词表文本（数字/英文）优先 B，普通中文文本（文档句）保留 A。
  单字准确率 51.9% → 60.2%，叠加词表与重排后 97.2%。
- **数值规范化 `ParseNumericText`**：清空格、全角标点归一，末段两位数字判小数、
  其余分隔符判千分位（"2.333,535.93" → "2,333,535.93"）；xlsx 写 <v> 纯数字 +
  `#,##0.00` 格式。
- **财报/通用表格词表纠错 `CorrectLabelText`**：内置资产负债表/利润表/通用表头
  词表（约 150 条）；编辑距离吸附（L≤2→1，≤4→2，≤9→3，≥10→4，唯一最佳）+ 漏字
  子序列兜底（"产计"→"资产总计"、"预计负"→"预计负债"）；冒号/括号全角归一、
  "编制单位：" 前缀近形纠正、日期末字 "30月"→"30日"。
  **按列门控**：仅当该列 ≥25% 中文单元格原始读数与词表距离 ≤1（标准条目列）才
  启用，避免普通商品表误改（e2e "笔记本" 被吸成 "股本" 的回归已修复）。

### 样式采样与导出（`CaptureTableVisual` + `ExportXlsx` 重写）

- 网格线检测：表格包围盒内暗像素占比 ≥55% 的行/列 → 列边界 xs、行边界 ys
  （缺左/右外框时用文字外缘补齐）；校验与行列数一致后启用样式模式。
- 逐格采样：背景众数色（量化 5bit 后回算均值，精确还原 #50ABA1 / #CDE6DB /
  #EAF1F1 等）；文字色按与背景对比取黑/白；对齐按文字 bbox 相对单元格矩形
  判左/中/右并算缩进（1 级≈16px）；数值右对齐；字号：标题 16pt、表头 11pt、
  正文 10pt、表头信息 9pt；加粗：标题/表头/冒号结尾（分类行）/含合计·总计·小计；
  表头行 = 深色背景行（亮度 <180，白字加粗居中）；表头及以上行无边框、表头及
  以下全细黑边框；列宽 px→(px-5)/7、行高 px×0.75pt。
- xlsx 生成 styles.xml（numFmts 164 `#,##0.00`、动态 fonts/fills/borders/cellXfs、
  对齐/缩进），sheet 写 cols/rows ht/cell s 索引，数值 <v> 纯数字；文档模式与
  无样式场景保持原裸导出路径（回归无影响）。
- 真机 v0.6.5 实测（内置测试图临时换为资产负债表截图）：36 行×6 列，5804 ms，
  导出 xlsx 拉回校验与主机一致：合并 A1:F1、6 列列宽 24/13/13/25.6/13/13、
  表头白字加粗青绿底、标签列浅绿底、数值列隔行浅灰绿、细黑框、数字 #,##0.00。

### 验证

- 目标截图（与手工还原 GT 逐格比对）：105/108 格完全一致（97.2%）；剩余 3 格
  为 10px 下 3/8 字形混淆的数字（2,838,535.93 读成 2,333,535.93；1,030,096.69
  与 4,730,096.69 的 3 读成 8），多预处理变体一致误读，属源图像素上限。
- 回归：check_exports --doc 9/9 PASS、e2e 20/20 PASS、p5c PASS；
  doc sentences 26 段 / plan 6 段与 P7 输出一致。
- 已知：右上角 "会企01表 / 单位：元" 因 det 把两行合成一个 33px 高框并被
  rec 读成 "F"（单字母边缘过滤）而缺失；公司名 "顺义-汽车销售" 仍误识。
