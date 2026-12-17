# Snap2Excel-PP · HarmonyOS（鸿蒙版工程骨架）

把表格截图 / 照片离线还原成 Excel 的鸿蒙原生应用。本仓库是基于
[Snap2Excel-PP](https://github.com/x500x/Snap2Excel-PP)（Windows 桌面版，Apache-2.0）的移动端重写骨架，
可行性分析与竞品研究见 [`docs/可行性分析与竞品研究.md`](docs/可行性分析与竞品研究.md)。

## 技术路线（已定）

```
ArkTS (ArkUI) ──NAPI──> C++ 识别流水线 (NDK, arm64-v8a)
                            │
                     MindSpore Lite（ohpm 官方包）
                     PP-OCR ONNX ─→ MindIR（paddle2onnx + converter_lite）
                     NPU 加速：Neural Network Runtime
```

- 推理引擎：MindSpore Lite（HarmonyOS NEXT 原生支持）
- 端侧模型：PP-OCR mobile det/cls/rec + SLANet mobile（合计约 15~25 MB），RT-DETR 需轻量替代
- VLM（1.2B）端侧砍掉，异形表后续走云端 API
- xlsx 导出：libxlsxwriter 编译进 NDK；"写入 WPS"改为系统分享
- 核心卖点保留：**全离线识别，数据不出设备**

## 目录结构

```
├── AppScope/                      应用级配置与图标
├── docs/                          可行性分析与竞品研究
├── entry/
│   ├── src/main/ets/
│   │   ├── entryability/EntryAbility.ets
│   │   ├── pages/Index.ets        主页：选图 → 识别 → 表格预览
│   │   ├── services/
│   │   │   ├── OcrService.ets     ArkTS ↔ NAPI 桥
│   │   │   └── ModelManager.ets   模型按需下载/SHA-256 校验（占位）
│   │   └── viewmodel/TableResult.ets
│   ├── src/main/cpp/
│   │   ├── napi/ocr_napi.cpp      NAPI 入口（异步 Promise，模型单例常驻）
│   │   ├── pipeline/              真实识别流水线（P4：det/cls/rec + SLANet，MindSpore Lite）
│   │   ├── types/libentry/        .d.ts 接口声明
│   │   └── CMakeLists.txt         链接 libmindspore_lite_ndk.so
│   └── src/main/module.json5
├── build-profile.json5
├── hvigorfile.ts
└── oh-package.json5
```

## 打开与运行

1. DevEco Studio 5.0+ 打开工程根目录（API 12 / HarmonyOS NEXT）。
2. 真机或模拟器直接运行：**识别走真实 MindSpore Lite 流水线**（det/cls/rec + SLANet 表格结构，
   模型随包内置 rawfile/models/，约 21 MB，首次启动复制到沙箱）。
3. 首次构建需要 hvigor 在线同步依赖（@ohos/hypium 等）。

## 路线图

| 阶段 | 目标 |
|---|---|
| P0（本骨架） | 打通 ArkUI → NAPI → C++ 链路，mock 数据渲染表格 |
| P1 · POC ✅ | ONNX 端到端 18/18 命中；MindIR 转换成功；MindSpore Lite 运行时推理数值对齐（详见 tools/p1/README.md） |
| P2 ✅ | SLANet_plus 单步拆分转 MindIR（Loop 阻断已解决）；端到端流水线 20/20 单元格与标准答案一致（详见 tools/p2/README.md）；RT-DETR 替代仍待定 |
| P3 ✅ | validate_mindir_p2.py 移植成 C++（mslite_runner + validate_p2，13 次运行全部 PASS，数值与 Python 逐位一致，全流程 131ms；详见 tools/p3/README.md）——此即鸿蒙 NDK 推理接入蓝本 |
| P4 ✅ | C++ 流水线接入鸿蒙 NDK：det/cls/rec + 表格全流水线纯 C++（无 OpenCV）写入 entry/src/main/cpp/pipeline/，NAPI/ArkTS/CMake 全部接通，模型随包内置；主机验证 e2e GT 20/20（det 6.4e-5 / encoder 5.3e-5 / bbox 3.0e-5，连续 5 次 PASS，详见 tools/p4/README.md）；真机验证 ✅（HarmonyOS 7.0 / MLN-AL00：5 行 × 4 列全对，955~1060 ms，含图标设计；关键坑：MSContext 每模型独占 + 设备引擎 2.7.0 版本告警，详见 tools/p4/README.md） |
| P5 ✅ | 导出三格式（自写 minimal OOXML/PDF writer，无三方库）：XLSX（数值/文本格，openpyxl 验证）/ Word（w:tbl）/ PDF（截图 JPEG 嵌 A4）；NAPI exportTable + DocumentViewPicker 另存；PC 适配 deviceTypes+=2in1 + 宽屏 760vp 居中（详见 tools/p5/README.md） |
| P5b ✅ | 合并单元格（解析结构 token 中的 colspan/rowspan → 稠密网格 + 锚点 cells）：XLSX mergeCells / DOCX gridSpan+vMerge / PDF 按 bbox 重绘表格；PDF 升级 libharu 矢量还原——嵌入系统 TrueType 子集（设备 HarmonyOS Sans → 主机 simhei，逐候选独立 doc 探测）+ Identity-H/UTF-8 + ToUnicode，中文矢量文本可复制可检索，无字体/无 bbox 时降级截图 JPEG 嵌 A4；libharu 2.4.4 vendor 进 third_party 源码编译（零外部依赖，双平台同源）；主机验证：e2e 导出 PDF 文本 pypdf 提取与识别结果一致、合并区间 A1:B1+D2:D3 经 openpyxl 校验、真机导出 PDF 生成成功（详见 tools/p5/README.md P5b 节） |
| P5c ✅ | P5 问题清单全项落地：① 识别结果缓存（进程级 map，键=imagePath+modelDir，容量 8）——导出命中缓存零重复识别；② XLSX 长数字串列语义判定（≥60% 非空值为 ≥8 位纯数字串 → 整列按文本，openpyxl 确认电话列 type=s 原样保留、金额列 type=n）；③ 多图合并 PDF（ExportMultiPdf 每图一页：矢量页优先、截图页逐页降级，pypdf 验证 3 页双矢量中文+1 截图页）；④ UI 图片多选（maxSelectNumber=9，>1 张出现"导出合并 PDF"）+ 多张逐张识别；⑤ cacheDir 临时文件全生命周期清理（取消/保存后均删除，真机验证取消后 table_export.pdf 已删）；⑥ PC 宽窗（>700vp）双栏布局。待实测：真机 WPS 打开 XLSX/DOCX 终验、PC 设备安装（签名绑定手机 UDID）、多图合并真机实测（路径已被主机 multipdf 阶段覆盖） |
| P6 ✅ | 复杂版式分流修复（用户三张测试图驱动）：① **det 坐标回映射修复**——letterbox 等比缩放此前 x/y 分别除以不同比例，非方形图 x 坐标全部失真（test_table.png 接近方形，历史验证未暴露）；② **rec 超宽行分段识别**——文档长句等效宽 900+ 被压缩到 320 导致字形崩坏漏字，改为等效宽 300 分段+字符间隙切分（垂直投影谷底）+重叠去重拼接；③ **版式三路分流**——结构成功走表格路径（合并单元格）/ 结构失败但多列对齐走几何网格重建（行聚类+列位聚类，无合并信息）/ 文档版式走段落路径（行聚类→折行合并→层级分类：标题/副标题/节标题/列表/正文，保持原顺序与缩进）；④ 导出侧：DOCX 段落流（居中/加粗/缩进样式）、PDF 文档矢量页（标题居中、缩进保持、长段自动换行）、XLSX 单列保序；NAPI/ArkTS 传 isDoc+paragraphs+paragraphTypes，UI 文档模式段落预览。主机验证：余额表 18×6 网格重建、Unit2 句子 14 段、规划书 6 段层级正确，check_exports --doc 9/9（pypdf 文本层关键词命中、python-docx 样式断言）、e2e GT 20/20 无回归、p5c 回归 PASS（详见 tools/p5/README.md P6 节） |
| P7 ✅ | 英文识别修复（2026-12-17 晚）：① CTC 空格类（索引 6624）不再丢弃，恢复英文词间空格；② blank 步空格概率（≥0.05，前后非 blank 字符均 ASCII）补漏检词界（electric guitar / to enjoy / in our…）；③ 分段拼接对空格豁免边缘残片过滤；④ 像素空白列补 ASCII↔汉字间空格（仅汉字表意文字，≥0.30×行高，修复 "Unit 2 重点句子"）；⑤ NormalizeSpaces 规范化（折叠空格/去中文间空格/编号前缀补空格）；⑥ 文档模式英文译文行独立成段并保留缩进（DOCX 按 x0 缩进、PDF 沿用 x0 定位）。验证：sentences 26 段（12 组中文句+英文译文行）与原图逐行一致、PDF 文本层可提取；plan 6 段 / balance 16×5 无回归；check_exports --doc 9/9、e2e 20/20、p5c PASS；HAP v0.6.4 构建成功 |
| P8 ✅ | Excel 截图还原（2026-12-17 晚）：① 小字识别双变体（原图 / 去网格线+紧裁墨迹）+ 财报词表重排，单字准确率 51.9%→97.2%；② 数值规范化（分隔符/空格修复，写数值+#,##0.00）；③ 财报/表头词表纠错（编辑距离吸附+漏字子序列+按列门控，防普通表误改）；④ 版式样式采样（网格线检测→列宽行高、背景众数色、字色、对齐缩进、字号、加粗规则、表头识别）→ styles.xml 完整样式 xlsx（合并/边框/填充/字体/数字格式）；⑤ 真机 v0.6.5 导出 xlsx 与主机一致。验证：目标截图 105/108 格一致、check_exports --doc 9/9、e2e 20/20、p5c PASS |
| P8.1 ✅ | 高框拆分 + 数值格放大投票（2026-12-17 晚）：① det 把上下相邻两行小字并成的高框（右上角“会企01表/单位：元” 33px～2×行高，rec 整框只读出 1 字符）按水平投影空白带拆回多行子框（宽 <4% 图宽的宽框不拆，防截图行号栏误拆）→ 表结构恢复为 37 行：A1:F1 标题 + 行2 F=会企01表 + 行3 F=单位：元；② 小字数值格三候选逐位投票（灰度去 ClearType 彩边 / 三通道最大值+1.3x / 原色+1.5x）纠正 10px 数字 3/8、6/5 混淆及紧裁变体误读（“2,838,535.93”、“1,030,096.69”、“4,730,096.69”、“106,963,488.82” 等）；③ 日期规范化 NormalizeCnDate + 日期多候选投票（“202646月30日”→“2026年6月30日”）；④ CorrectLabelText 精确命中时返回全角化归一文本（"单位:元"→"单位：元"）。验证：目标截图 37×6、221/222 格与 GT 一致（余 1 格公司名）；真机 v0.6.6 导出一致；check_exports --doc 9/9、e2e 20/20、p5c PASS |
| P10.1 ✅ | 产品定名（2026-12-17 晚，v0.7.1）：产品显示名定为「截图识表」——改 AppScope string.json app_name（桌面/应用市场名）、Index.ets 主界面标题，版本标识升级为 v0.7.1（versionCode 1000002）；TAG 日志标签与导出文件名前缀 snap2excel_ 保持不变（工程代号不动，不影响升级）。真机验证：主界面标题/版本行显示「截图识表」，界面无 Snap2Excel 残留，会员入口正常 |\n| P10.2 ✅ | 首页布局重构 + PC 适配（2026-12-17 晚，v0.7.1）：① 卡片化重设计——页头（标题+副标题一行+会员徽章/入口）、输入卡（虚线空态引导整卡可点选图、图片预览+多图横向缩略条可切换预览、免费/会员 chips、状态行含 LoadingProgress、统一按钮体系：白底描边次级+主蓝主级）、结果卡（结果类型徽章、表格/段落预览限高滚动、导出组：Excel 主蓝整行+Word/PDF/合并 PDF 次级白底）、底部版本号；② PC（2in1）宽窗适配：onAreaChange 判宽 >700vp 双栏布局（左输入流/右结果导出，各栏独立 Scroll），窄屏单列滚动 maxWidth 760 居中；③ 业务逻辑（识别/导出/会员/付费墙）全部保留未动。真机验证：窄屏截图达标；强制双栏渲染验证宽屏结构正常后回退 |\n| P10.3 ✅ | 付费墙风格统一（2026-12-17 晚，v0.7.1）：按新首页卡片风格重构 PaywallOverlay——标题行加「一次买断·非订阅」chip 与 ✕ 关闭；价格区改主蓝渐变卡（限时早鸟价白徽章 + ¥18 白色大字 + 划线正常价 ¥28 + 档位说明）；权益条目改 ✓ 列表卡；立即开通改主蓝按钮、恢复购买改白底描边；遮罩加深。购买/恢复/自动续导逻辑未动。真机验证：付费墙渲染正常、关闭回主界面正常 |\n| P10.4 ✅ | 副标题换行 + 早鸟截止日（2026-12-17 晚，v0.7.1）：① 页头副标题拆两行「离线识别表格截图」「一键转 Excel / Word / PDF」；② 早鸟价截止 2027 年 2 月 28 日：MembershipService.isEarlyBird() 改为开关 && 日期判断（2027-02-28 全天有效、2027-03-01 00:00 起自动切正常价 ¥28 与对应商品 ID，无需再手工改开关），导出 EARLY_BIRD_END_TEXT 供 UI 显示；付费墙价格卡说明改为「早鸟优惠截止 2027年2月28日，按早鸟价购买，恢复购买同价」。真机验证：副标题两行、付费墙截止文案正确 |\n| P11 ✅ | 拍照输入·进阶版（2026-12-17 晚，v1.7.2）：① 免费拍照输入（cameraPicker PHOTO 后摄，免权限声明）：拍得照片拷沙箱 → native `doc_enhance` 增强（自动文档检测：Otsu 亮区最大连通域极值四角 + 几何校验；透视矫正：DLT 单应 + 逐像素逆映射双线性；去阴影：降采样局部最大背景光场 + 白纸归一化，增益钳制）→ 输出 camera_enhanced.jpg 走既有识别/导出流程；检测不可信自动降级（仅去阴影），增强步骤永不阻塞链路；② 付费墙权益新增「拍照输入自动矫正与去阴影，识别免费」与「后续新增的功能，会员一律免费使用」，空态文案同步；③ 版本号升至 v1.7.2（versionCode 1000004，后续在此版本号上递增）。验证：host 合成斜拍+阴影图——四角检测平均误差 2.8px、矫正内容与真值差 MAD 14、去阴影后 4×4 块亮度标准差 22.5→8.8，全部通过（tools/p11/test_doc_enhance.cpp）；真机 cameraPicker 拍照→增强→预览全链路跑通（hilog enhance photo ok），付费墙/首页三按钮（拍照/选图/开始识别）渲染正常 |\n| P10.5 ✅ | 启动静默恢复·多端互通（2026-12-17 晚，v0.7.2）：MembershipService 新增 silentRestore()（queryOwnedPurchases 查华为账号下已购会员订单，命中即写本地权益；未登录/网络异常/未开通内购等一律静默跳过仅记日志，不弹窗不报错）；两处调用：① Index.aboutToAppear 启动后本地无权益时后台查询、命中自动点亮并提示"已自动恢复会员权益"；② openPaywall 打开付费墙时静默查询、命中直接 applyMember 跳过付费墙（由导出 Excel 触发时自动续接导出）；付费墙脚注补充"会员权益跟随华为账号：多设备登录同一账号自动同步"。版本 v0.7.2/1000003。真机验证：首页/付费墙正常，hilog 确认未开通内购时 silent restore skipped code=1001860002 静默跳过、UI 无感知；真实跨设备恢复待 AGC 配置商品后端到端验证 |\n| P9 | 系统分享直达；ModelManager 按需下载落地；rec 多宽度分档、图像清理、跨页合并 |
| P12 ✅ | 平板/折叠屏适配（2026-12-17 晚，v1.7.3）：① 断点常量化 BP_WIDE=700vp（≥700 开双栏：折叠屏展开态/平板竖屏/PC 宽窗，onAreaChange 动态响应折叠/展开与自由多窗缩放，切换不丢状态）；② 超宽限宽居中 BP_CONTENT_MAX=1120vp（平板横屏/Mate XT 三折叠展开/2in1 大窗：双栏区与页头 constraintSize 限宽居中，避免卡片无限拉伸）；③ 宽屏图片预览 maxHeight 360→420；④ module.json5 deviceTypes 已含 phone/tablet/2in1，普通 ability 默认窗口自适应（resizeable 字段仅元服务可用，无需声明）；付费墙已限宽 560、窄屏单栏限宽 760 保持不变。验证：真机单栏回归正常（v1.7.3），临时断点强制双栏验证切换与布局正常后回退；Pura X 阔折叠实机已验证（2026-12-17 晚）：内屏展开 2584x1828px(~738vp) 双栏正常 |
| P13 ✅ | 竖折外屏适配（2026-12-17 晚，v1.7.4）：① 极窄断点 BP_COMPACT=340vp（竖折外屏 ~260-320vp 触发；直板手机竖屏 360vp 不误触）——onAreaChange 动态响应外屏展开/合起切换；② compact 布局：页头标题 20 号+会员按钮「开通 ¥18」、chips 纵排防溢出、按钮行两行化（拍照/选图一行+开始识别整行）、空态与付费墙 padding 收紧、价格字号 34、预览 maxHeight 220；③ 验证：真机 360vp 宽恰好暴露阈值 360 误触发（1260px/3.5≈360），调 340 后直板回归正常；compact 版真机截屏验证页头/chips/按钮/付费墙全部渲染正常（阈值临时 500 强制触发）|
| P10 ✅ | 界面与付费权限（2026-12-17 晚，v0.7.0）：① 主界面移除“内置测试图识别”“内置文档自测”两个按钮及对应代码；② 识别（截图/图片）与 Word、PDF（含合并多图 PDF）导出保持免费；③ 导出 Excel（.xlsx）为一次性买断会员功能：未开通点击弹付费墙（早鸟价 ¥18 / 正常价 ¥28 同时展示，主价按 `EARLY_BIRD_ACTIVE` 档位，非订阅、不自动续费），购买成功后自动续接导出；④ `MembershipService`：preferences 持久化权益（重启保留），IAP Kit 非消耗型商品（`snap2excel_vip_early` / `snap2excel_vip_std`）购买 + finishPurchase 确认 + 恢复购买（queryOwnedPurchases）+ 错误码中文提示；⑤ 商品 ID 与价格需在 AGC 后台同步配置并开通内购服务后真实支付才可用（当前真机点击返回 1001860001/1001860002 并友好提示）。验证：mock 购买链路真机解锁→自动导出 xlsx 成功（5×4，与识别一致）→重启保留会员；非会员 Word 导出免费且正常保存；正式版主界面无自测按钮、付费墙价格/文案正确 |

## 协议与致谢

- 本仓库沿用 Apache-2.0（与上游 Snap2Excel-PP 一致）
- 上游模型均为 PaddleOCR 系（Apache-2.0），感谢 PaddlePaddle / MinerU 社区

