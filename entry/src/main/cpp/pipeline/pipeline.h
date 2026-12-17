// pipeline.h —— 表格识别流水线总控（P4）。
//
// 完整流水线（P1+P2+P3 验证口径的 C++ 整合）：
//   图片解码(stb) → det letterbox(352x640) → det_s.ms(DBNet)
//   → DB 后处理(阈值/膨胀/连通域/unclip) → 文本框裁剪(+竖排旋转)
//   → rec_s.ms(SVTR, 320 画布) + CTC 解码 → 488 画布预处理
//   → slanet_encoder_s.ms + slanet_step_s.ms 自回归结构解码
//   → 单元格分配 → 行列文本
//
// 双平台：
//   OHOS NDK：模型/字典从应用沙箱目录加载（ModelManager 预先复制到位），
//             MSLite 符号静态绑定 libmindspore_lite_ndk.so；
//   Windows  ：同一份代码编译为 host 验证程序（tools/p4），动态加载
//             libmindspore-lite.dll。
#pragma once

#include <string>
#include <vector>

#include "mslite_runner.h"
#include "table_structure.h"

namespace pipeline {

/** 锚点单元格（P5b：含合并 span 与 bbox，导出合并单元格与 PDF 矢量还原用）。
 *  被合并覆盖的位置不在 cells 中，导出层按 rowspan/colspan 展开。 */
struct CellInfo {
    int row = 0, col = 0;
    int rowspan = 1, colspan = 1;
    std::string text;          // UTF-8
    std::vector<float> bbox;   // 8 值原图坐标；空 = 无（PDF 矢量还原不可用时走截图兜底）
};

// ---- 文档模式（P6）----
// 非表格版式（句子列表/带标题与列表的文档）不再硬套表格结构：识别后按
// det/rec 文本块聚类成行、合并折行成段落，并按几何特征分类，导出层按
// 类型还原层级样式（标题居中、节标题加粗、列表缩进、正文平铺）。
enum DocParaType {
    DOC_BODY = 0,      // 正文
    DOC_TITLE = 1,     // 大标题（字号显著大于正文）
    DOC_SUBTITLE = 2,  // 副标题（次大字号且水平居中）
    DOC_HEADING = 3,   // 节标题（"一、""（一）"等章节序号开头）
    DOC_LIST = 4,      // 列表项（"1." "•"等编号/符号开头）
};

struct DocParagraph {
    std::string text;      // UTF-8（折行已合并，无换行符）
    int type = DOC_BODY;
    float x0 = 0, y0 = 0, x1 = 0, y1 = 0; // 段落外接框（原图坐标）
    float height = 0;      // 首行文本高度（字号依据）
};

/** 表格单元格视觉样式（P8：从原图采样/推断，供 XLSX 还原格式）。 */
struct CellVisual {
    std::string bg;   // 背景填充 RRGGBB（空 = 无填充）
    std::string fg;   // 文字颜色 RRGGBB（空 = 默认黑）
    bool bold = false;
    int align = -1;   // -1 默认, 0 左, 1 居中, 2 右
    int indent = 0;   // 左缩进级别
    int font_pt = 0;  // 字号（0 = 默认）
    bool numeric = false; // 数值单元格（#,##0.00）
};

/** 表格版式样式集合（仅表格模式且检测到网格线/单元格几何时有效）。 */
struct SheetVisual {
    bool valid = false;
    int n_cols = 0, n_rows = 0;
    std::vector<float> col_w, row_h;   // 像素列宽/行高
    std::vector<CellVisual> cells;     // n_rows * n_cols
    int header_row = -1;
};

struct PipelineResult {
    std::vector<std::vector<std::string>> rows; // 稠密二维网格（合并覆盖位置为空串）
    int cols = 0;                               // 网格列数（n_cols）
    std::vector<CellInfo> cells;                // 锚点单元格（结构顺序）
    SheetVisual visual;                         // 表格样式（P8）
    // 文档模式（is_doc=true 时有效；rows/cells 为每段一行的单列网格，保序）
    bool is_doc = false;
    std::vector<DocParagraph> paragraphs;
    long long costMs = 0;
    std::string engine; // self-mslite / mock
    std::string error;  // 非空 = 失败原因
    // 诊断信息
    int n_boxes = 0;   // det 文本框数
    int n_steps = 0;   // 结构解码步数
    double detMs = 0, recMs = 0, tableMs = 0;
};

class TablePipeline {
public:
    TablePipeline() = default;
    ~TablePipeline() = default;
    TablePipeline(const TablePipeline &) = delete;
    TablePipeline &operator=(const TablePipeline &) = delete;

    /** 加载 MSLite 运行时并构建 5 个模型（det/cls/rec/encoder/step）。
     *  modelDir 需含：det_s.ms cls_s.ms rec_s.ms slanet_encoder_s.ms slanet_step_s.ms
     *                ppocr_keys_v1.txt dict.txt
     *  线程数默认 4（鸿蒙大核场景可调 3~4）。 */
    bool Init(const std::string &modelDir, int thread_num = 4);

    bool ready() const { return ready_; }
    const std::string &initError() const { return init_err_; }

    /** 识别一张图片（本地文件路径）。线程安全：外部需串行调用（NAPI 异步队列已保证）。 */
    PipelineResult Recognize(const std::string &image_path);

private:
    bool ready_ = false;
    std::string init_err_;
    std::string model_dir_;
    std::vector<std::string> rec_charset_; // 6623 项（ppocr_keys_v1.txt）
    std::vector<std::string> dict_tokens_; // 48 项结构字典

    // 设备端 2.7 引擎规定 context 归首个 model 独占（"context is owned by other model"），
    // 因此每个模型必须独立 context；句柄需与模型同生命周期，保存在此（不销毁，随进程回收）。
    std::vector<mslite::MSContextHandle> ctxs_;
    // Windows 运行时上 Destroy 不安全（P1 坑 7 / P3 实测），与验证程序一致：
    // 模型随进程生命周期持有，不做显式销毁（OHOS 上亦建议随进程回收）。
    mslite::Model det_, cls_, rec_, encoder_, step_;
};

} // namespace pipeline

// ---- 导出（P5，实现在 table_export.cpp）----
namespace pipeline {
/** 识别结果 → XLSX / DOCX 文件（format: "xlsx"|"docx"）。 */
bool ExportResultToFile(const PipelineResult &result, const std::string &format,
                        const std::string &out_path, std::string *err = nullptr);
/** 识别结果 + 原始截图 → PDF（矢量还原页优先，截图 JPEG 页逐页降级）。 */
bool ExportResultToPdf(const PipelineResult &result, const std::string &image_path,
                       const std::string &out_path, std::string *err = nullptr);
/** 多图合并 PDF（P5c）：每图一页，矢量还原页优先、截图页逐页降级；
 *  image_paths 可短于 results，缺图页必须矢量成功。 */
bool ExportMultiPdf(const std::vector<PipelineResult> &results,
                    const std::vector<std::string> &image_paths,
                    const std::string &out_path, std::string *err = nullptr);
} // namespace pipeline
