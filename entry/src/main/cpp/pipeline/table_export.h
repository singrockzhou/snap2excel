// table_export.h —— 识别结果导出（P5/P5b）：XLSX / DOCX / PDF。
//
// 设计（与 pipeline 的"纯 C++"风格一致，ZIP/XML 自写，PDF 用 libharu）：
//   ZIP  ：最小 ZIP writer（STORE 不压缩 + CRC32），XLSX/DOCX 的 OOXML 容器；
//   XLSX ：minimal OOXML（inlineStr + 数值格 + mergeCells 合并单元格）；
//   DOCX ：minimal OOXML（w:tbl 边框样式 + gridSpan/vMerge 合并单元格）；
//   PDF  ：libharu 矢量还原（P5b）——按识别 bbox 重绘表格边框，文本为嵌入
//          子集 TrueType 的中文矢量文字（UTF-8 编码 / Identity-H，可复制可搜
//          索）；字体运行时从系统目录探测（设备 HarmonyOS Sans → Windows
//          simhei）。无 bbox 或无可用字体时降级为原截图 JPEG 嵌 A4 页
//          （同一 doc 内逐页降级，ExportMultiPdf 支持多图合并每图一页）。
//
// 双平台：纯字节流 + stdio，Windows 主机验证（tools/p4 host_validate）与
// OHOS 设备（NAPI 传 cacheDir）共用同一实现。
#pragma once

#include "pipeline.h"

#include <string>

namespace pipeline {

/** 把识别结果导出为文件。
 *  format: "xlsx" | "docx"（均支持合并单元格）
 *  out_path: 完整输出路径
 *  返回 false 时 err 给出原因。 */
bool ExportResultToFile(const PipelineResult &result, const std::string &format,
                        const std::string &out_path, std::string *err);

/** PDF 导出：优先 libharu 矢量还原（表格边框 + 中文矢量文本，需 result.cells
 *  含 bbox 且系统有可用中文字体），失败降级为原截图 JPEG 嵌 A4 页。
 *  image_path 为识别时的原图（BGR 解码口径与 pipeline 一致）。 */
bool ExportResultToPdf(const PipelineResult &result, const std::string &image_path,
                       const std::string &out_path, std::string *err);

/** 多图合并 PDF（清单7）：每张图一页——首选矢量还原页，无 bbox/无字体/解码
 *  失败的页逐页降级为原截图 JPEG 页。字体只探测一次、多页共用同一 doc。
 *  results 与 image_paths 一一对应（image_paths 可更短，缺图页必须矢量成功）。
 *  返回 false 时 err 给出原因；页级降级不算失败（err 为空）。 */
bool ExportMultiPdf(const std::vector<PipelineResult> &results,
                    const std::vector<std::string> &image_paths,
                    const std::string &out_path, std::string *err);

} // namespace pipeline
