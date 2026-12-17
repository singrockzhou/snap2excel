// doc_layout.h —— 文档模式（P6）：非表格版式的版面分析与层级分类。
//
// 背景：SLANet 是表格结构模型，对句子列表/规划书等文档会输出单列或两列
// 伪表格，文本被硬塞进大块单元格（行列错乱、顺序丢失）。文档模式不再
// 依赖结构解码结果拼网格，而是直接用 det/rec 文本块做版面分析：
//   1. IsDocLayout  —— 判定是否文档版式（结构列数 + det 框左对齐聚焦度）；
//   2. BuildParagraphs —— 行聚类（同 y 文本块合并）→ 折行合并成段落 →
//      按字号/居中/编号特征分类（标题/副标题/节标题/列表项/正文），
//      保持原图自上而下的阅读顺序与缩进层级。
#pragma once

#include <string>
#include <vector>

#include "pipeline.h"
#include "table_structure.h"

namespace pipeline {

/** 判定输入是否为文档版式（非表格）。
 *  规则（保守，宁可保持表格路径也别把真表格误判成文档）：
 *  1. 结构解码 n_cols <= 1：单列"表格"必为文档（真表格至少 2 列）；
 *  2. 多列但单元格数远少于文本块数且文本块左对齐聚焦（x0 集中在 1~2 个
 *     列位，文档特征；真表格各列 x0 分散）→ 文档。 */
bool IsDocLayout(const table::StructureResult &s, const std::vector<table::DetRecItem> &items,
                 int img_w);

/** det/rec 文本块 → 段落列表（保序、层级分类）。
 *  img_w 为原图宽（居中判定用）。输出已过滤空段。 */
void BuildParagraphs(const std::vector<table::DetRecItem> &items, int img_w,
                     std::vector<DocParagraph> *out);

/** 几何网格重建兜底（P6）：SLANet 结构解析失败（n_cols<=1，复杂表/多列表
 *  mobile 模型力所不及）但 det 框呈现稳定多列对齐时，用行聚类 + 列位聚类
 *  重建网格（无合并信息，行列与文本保序保位）。
 *  成功（行≥3 且 列≥2 且 平均每行块数≥1.5）返回 true 并填充 rows/cells/cols。 */
bool RebuildGridByGeometry(const std::vector<table::DetRecItem> &items, int img_w,
                           std::vector<std::vector<std::string>> *rows,
                           std::vector<CellInfo> *cells, int *n_cols);

} // namespace pipeline
