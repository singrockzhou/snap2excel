// table_export.h —— 识别结果导出（P5）：XLSX / DOCX / PDF。
//
// 设计（无第三方库，与 pipeline 的"纯 C++"风格一致）：
//   ZIP  ：最小 ZIP writer（STORE 不压缩 + CRC32），XLSX/DOCX 的 OOXML 容器；
//   XLSX ：minimal OOXML（inlineStr + 数值单元格），Excel/WPS 直接打开；
//   DOCX ：minimal OOXML（w:tbl 基础表格边框样式）；
//   PDF  ：自写最小 PDF writer，识别前原始截图以 JPEG(DCTDecode) 等比
//          居中嵌入 A4 页（截图转 PDF 的行业基线做法；中文矢量文本需
//          CJK 字体嵌入，见 tools/p5/README.md 问题清单）。
//
// 双平台：纯字节流 + stdio，Windows 主机验证（tools/p4 host_validate）与
// OHOS 设备（NAPI 传 cacheDir）共用同一实现。
#pragma once

#include "pipeline.h"

#include <string>

namespace pipeline {

/** 把识别结果导出为文件。
 *  format: "xlsx" | "docx"
 *  out_path: 完整输出路径
 *  返回 false 时 err 给出原因。 */
bool ExportResultToFile(const PipelineResult &result, const std::string &format,
                        const std::string &out_path, std::string *err);

/** 原始截图嵌入 PDF 专用：result 不含图像，需单独传入。
 *  image_path 为识别时的原图（BGR 解码口径与 pipeline 一致）。 */
bool ExportResultToPdf(const PipelineResult &result, const std::string &image_path,
                       const std::string &out_path, std::string *err);

} // namespace pipeline
