// pipeline.cpp —— 表格识别流水线总控实现（见 pipeline.h）。
#include "pipeline.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>

#include "imgproc.h"
#include "doc_layout.h"
#include "ocr_det.h"
#include "ocr_rec.h"

namespace pipeline {

using imgproc::Image;
using imgproc::JoinPath;

namespace {

// ---- rec 单段推理（Preprocess + Run + CTC），供整行/分段识别共用 ----
bool RecOnce(mslite::Model &rec, const Image &crop, const std::vector<std::string> &charset,
             std::string *text, std::string *err) {
    std::vector<float> in;
    int rw = 0;
    ocr::RecPostprocessor::Preprocess(crop, &in, &rw);
    std::vector<mslite::Model::OutputBuffer> outs;
    if (!rec.Run({{0, in.data()}}, &outs, err) || outs.empty()) return false;
    const mslite::TensorInfo &oi = outs[0].info;
    if (oi.shape.size() != 3 || oi.shape[1] <= 0 || oi.shape[2] <= 0) {
        if (err) *err = "rec 输出 shape 异常: " + mslite::ShapeToString(oi);
        return false;
    }
    *text = ocr::RecPostprocessor::CtcDecode(
        reinterpret_cast<const float *>(outs[0].bytes.data()),
        static_cast<int>(oi.shape[1]), static_cast<int>(oi.shape[2]), charset);
    return true;
}

bool IsContByte(unsigned char c) { return (c & 0xC0) == 0x80; }

/** 分段识别结果拼接：找 acc 尾部与 next 头部最长重复段（≥2 字符，且拼接点
 *  是 next 的 UTF-8 字符边界）去重合并。切分可能损伤边界字符，依次尝试
 *  精确重叠 → acc 去尾 1 字符 → next 去首 1 字符；全部失败直接拼接。 */
std::string MergeRecSegments(const std::string &acc, const std::string &next) {
    // 尝试：offset_next ∈ {0,1}（段首受损跳过），offset_acc ∈ {0,1}（段尾受损丢弃）
    for (int off_n = 0; off_n <= 1; ++off_n) {
        if (off_n == 1 && (next.size() < 4 || IsContByte(static_cast<unsigned char>(next[1])))) continue;
        const std::string n2 = off_n == 0 ? next : next.substr(1);
        for (int off_a = 0; off_a <= 1; ++off_a) {
            if (off_a == 1 && acc.size() < 4) continue;
            const std::string a2 = off_a == 0 ? acc : acc.substr(0, acc.size() - 1);
            const size_t kmax = std::min(a2.size(), n2.size());
            for (size_t k = kmax; k >= 2; --k) {
                if (IsContByte(static_cast<unsigned char>(n2[k]))) continue; // 字符边界检查
                if (a2.compare(a2.size() - k, k, n2, 0, k) == 0)
                    return off_a == 0 ? (a2 + n2.substr(k)) : (a2 + ' ' + n2.substr(k));
            }
        }
    }
    return acc + next;
}

/** 垂直投影谷底：[lo, hi] 内暗像素计数最少的列（字符间隙处投影低）。
 *  用于把 rec 分段切分点落在字符间隙，避免切坏字符。 */
int FindValleyX(const Image &crop, int lo, int hi) {
    lo = std::max(0, lo);
    hi = std::min(crop.w - 1, hi);
    if (lo > hi) return (lo + hi) / 2;
    int best_x = (lo + hi) / 2, best_cnt = INT_MAX;
    for (int x = lo; x <= hi; ++x) {
        int cnt = 0;
        for (int y = 0; y < crop.h; ++y) {
            const uint8_t *p = crop.data.data() + (static_cast<size_t>(y) * crop.w + x) * 3;
            const int gray = (p[0] + p[1] + p[2]) / 3;
            if (gray < 150) ++cnt;
        }
        if (cnt < best_cnt) {
            best_cnt = cnt;
            best_x = x;
        }
    }
    return best_x;
}

/** 一行文本识别（P6）：等效宽 ≤ 320 直识；超宽行（文档长句，等效宽可达
 *  900+，直接压缩到 320 会字形崩坏导致漏字/粘连）按等效宽 300 分段、
 *  段间重叠 48（约 4~5 个字符供文本对齐），切分点吸附到字符间隙（垂直
 *  投影谷底），逐段识别后按重叠去重拼接。 */
std::string RecLineText(mslite::Model &rec, const Image &crop,
                        const std::vector<std::string> &charset, std::string *err) {
    const double equiv = static_cast<double>(crop.w) * ocr::RecPostprocessor::kRecH /
                         std::max(crop.h, 1);
    if (equiv <= ocr::RecPostprocessor::kRecW) {
        std::string t;
        if (!RecOnce(rec, crop, charset, &t, err)) return "";
        return t;
    }
    // 分段（原图像素口径），切分点吸附字符间隙
    const double px_per_equiv = crop.h / static_cast<double>(ocr::RecPostprocessor::kRecH);
    const int seg_w = static_cast<int>(300.0 * px_per_equiv);
    const int step = std::max(1, static_cast<int>(236.0 * px_per_equiv)); // 300-64 等效
    const int search = std::max(6, static_cast<int>(0.5f * crop.h));
    std::string acc;
    int x = 0;
    while (x < crop.w) {
        int w = std::min(seg_w, crop.w - x);
        // 末段过短（等效 < 100）→ 左移起点并入前段，保证识别质量
        const int remain_equiv = static_cast<int>((crop.w - x) / px_per_equiv);
        if (remain_equiv < 100 && x > 0) {
            x = std::max(0, crop.w - seg_w);
            w = crop.w - x;
        }
        // 后续段：起点吸附到 x±search 内的投影谷底（字符间隙）
        if (x > 0 && x + w < crop.w) {
            const int vx = FindValleyX(crop, x - search, x + search);
            w = std::min(crop.w - vx, seg_w + (x - vx > 0 ? x - vx : 0));
            x = vx;
            w = std::min(w, crop.w - x);
        }
        const Image seg = imgproc::CropRect(crop, x, 0, w, crop.h);
        std::string t;
        if (!RecOnce(rec, seg, charset, &t, err)) return "";
        acc = acc.empty() ? t : MergeRecSegments(acc, t);
        if (x + w >= crop.w) break;
        x += step;
    }
    return acc;
}

} // namespace

bool TablePipeline::Init(const std::string &modelDir, int thread_num) {
    model_dir_ = modelDir;
#ifdef _WIN32
    // Windows 主机验证：DLL 与模型同目录（tools/p4 运行目录）
    if (!mslite::LoadRuntime(JoinPath(modelDir, "libmindspore-lite.dll").c_str())) {
        init_err_ = "MindSpore Lite 运行时加载失败 (libmindspore-lite.dll)";
        return false;
    }
#else
    // OHOS NDK：CMake 已链接 libmindspore_lite_ndk.so，符号静态绑定
    if (!mslite::LoadRuntime(nullptr)) {
        init_err_ = "MindSpore Lite 运行时加载失败";
        return false;
    }
#endif
    struct Entry {
        const char *file;
        mslite::Model *model;
    };
    const Entry entries[] = {
        {"det_s.ms", &det_},
        {"cls_s.ms", &cls_},
        {"rec_s.ms", &rec_},
        {"slanet_encoder_s.ms", &encoder_},
        {"slanet_step_s.ms", &step_},
    };
    std::vector<std::string> failures;
    for (const Entry &e : entries) {
        // 每模型独立 context（设备 2.7 引擎：context 由首个 model 独占，共享即 rc=-3）
        mslite::MSContextHandle ctx = mslite::CreateContext(thread_num);
        if (!ctx) {
            failures.push_back(std::string(e.file) + ": MSContextCreate 失败");
            continue;
        }
        ctxs_.push_back(ctx);
        std::string err;
        if (!e.model->BuildFromFile(JoinPath(modelDir, e.file), ctx, &err)) {
            failures.push_back(std::string(e.file) + ": " + err);
        }
    }
    if (!failures.empty()) {
        // 汇总全部失败模型（真机诊断：一次看到所有不兼容的模型）
        std::string joined;
        for (size_t i = 0; i < failures.size(); ++i) {
            if (i) joined += " | ";
            joined += failures[i];
        }
        init_err_ = joined;
        return false;
    }
    // 字典
    if (!imgproc::ReadTextLines(JoinPath(modelDir, "ppocr_keys_v1.txt"), &rec_charset_) ||
        rec_charset_.empty()) {
        init_err_ = "ppocr_keys_v1.txt 读取失败";
        return false;
    }
    if (!imgproc::ReadTextLines(JoinPath(modelDir, "dict.txt"), &dict_tokens_) || dict_tokens_.empty()) {
        init_err_ = "dict.txt（结构字典）读取失败";
        return false;
    }
    ready_ = true;
    return true;
}

PipelineResult TablePipeline::Recognize(const std::string &image_path) {
    PipelineResult res;
    res.engine = "self-mslite";
    const auto t_all = std::chrono::steady_clock::now();
    if (!ready_) {
        res.error = init_err_.empty() ? "pipeline not initialized" : init_err_;
        return res;
    }

    // ---- 1. 解码 ----
    std::fprintf(stderr, "[trace] decode begin\n");
    const Image img = imgproc::LoadImageBGR(image_path);
    if (!img.ok()) {
        res.error = "图片解码失败: " + image_path;
        return res;
    }
    std::fprintf(stderr, "[trace] decode ok %dx%d\n", img.w, img.h);

    // ---- 2. det ----
    std::vector<float> det_in;
    ocr::DetPostprocessor::Preprocess(img, &det_in);
    std::fprintf(stderr, "[trace] det preprocess ok\n");
    // letterbox 是等比缩放（左上对齐、右/下补零），坐标回映射必须用同一比例。
    // P6 修复：此前 x/y 分别除以 kDetW/img.w 与 kDetH/img.h，非方形图上 x 坐标
    // 全部失真（test_table.png 接近方形，历次验证未暴露）。
    const float det_ratio =
        std::min(static_cast<float>(ocr::DetPostprocessor::kDetH) / img.h,
                 static_cast<float>(ocr::DetPostprocessor::kDetW) / img.w);
    std::vector<mslite::Model::OutputBuffer> det_outs;
    const auto t_det = std::chrono::steady_clock::now();
    std::string err;
    if (!det_.Run({{0, det_in.data()}}, &det_outs, &err) || det_outs.empty()) {
        res.error = "det 推理失败: " + err;
        return res;
    }
    std::fprintf(stderr, "[trace] det run ok\n");
    // det 输出 (1,H,W,1)/(1,1,H,W) 都压成 H*W
    const size_t prob_num = det_outs[0].bytes.size() / sizeof(float);
    if (prob_num < static_cast<size_t>(ocr::DetPostprocessor::kDetH) * ocr::DetPostprocessor::kDetW) {
        res.error = "det 输出尺寸异常: " + mslite::ShapeToString(det_outs[0].info);
        return res;
    }
    const ocr::DetOutput det_res = ocr::DetPostprocessor::Postprocess(
        reinterpret_cast<const float *>(det_outs[0].bytes.data()),
        ocr::DetPostprocessor::kDetH, ocr::DetPostprocessor::kDetW, det_ratio, det_ratio);
    det_outs.clear();
    std::fprintf(stderr, "[trace] det post ok, %zu boxes\n", det_res.boxes.size());
    res.detMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t_det).count();
    res.n_boxes = static_cast<int>(det_res.boxes.size());

    // ---- 3. rec（裁剪 + 竖排旋转 + CTC；超宽行走分段识别，P6）----
    std::vector<table::DetRecItem> detrec;
    detrec.reserve(det_res.boxes.size());
    const auto t_rec = std::chrono::steady_clock::now();
    for (const ocr::DetBox &b : det_res.boxes) {
        Image crop = imgproc::CropRect(img, b.x, b.y, b.w, b.h);
        std::fprintf(stderr, "[trace] crop box(%d,%d,%d,%d) -> %dx%d", b.x, b.y, b.w, b.h, crop.w, crop.h);
        if (crop.h / static_cast<float>(std::max(crop.w, 1)) > 1.5f) {
            crop = imgproc::Rotate90CCW(crop); // 竖排 → 横排（P1/P2 口径）
            std::fprintf(stderr, " rotated -> %dx%d", crop.w, crop.h);
        }
        std::fprintf(stderr, "\n");
        table::DetRecItem item;
        item.cx = b.cx();
        item.cy = b.cy();
        item.x0 = static_cast<float>(b.x);
        item.y0 = static_cast<float>(b.y);
        item.x1 = static_cast<float>(b.x + b.w);
        item.y1 = static_cast<float>(b.y + b.h);
        item.text = RecLineText(rec_, crop, rec_charset_, &err);
        detrec.push_back(std::move(item));
    }
    std::fprintf(stderr, "[trace] rec loop ok, %zu items\n", detrec.size());
    res.recMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t_rec).count();

    // ---- 4. 表格结构（encoder + step 自回归 + 单元格分配）----
    const auto t_tab = std::chrono::steady_clock::now();
    std::vector<float> x488;
    double ratio = 0;
    if (!table::Preprocess488(img, &x488, &ratio)) {
        res.error = "488 画布预处理失败";
        return res;
    }
    table::StructureResult sres;
    sres.orig_max = std::max(img.h, img.w);
    if (!table::Structurize(encoder_, step_, x488, dict_tokens_, &sres, &err)) {
        res.error = "表格结构解码失败: " + err;
        return res;
    }
    std::fprintf(stderr, "[trace] structurize ok, steps=%d\n", sres.n_steps);

    // ---- 4b. 版式分流（P6）：文档/几何兜底/表格三路 ----
    // 结构成功（SLANet 产出 ≥2 列网格）→ 原表格路径（合并单元格信息只在这里有）；
    // 结构失败但 det 框呈现稳定多列 → 几何网格重建（无合并信息，行列保位）；
    // 否则按文档版式处理（段落层级）。
    const bool struct_ok = sres.n_cols >= 2 && sres.cells.size() >= 2;
    std::vector<std::vector<std::string>> geo_rows;
    std::vector<CellInfo> geo_cells;
    int geo_cols = 0;
    if (!struct_ok && RebuildGridByGeometry(detrec, img.w, &geo_rows, &geo_cells, &geo_cols)) {
        res.rows = std::move(geo_rows);
        res.cells = std::move(geo_cells);
        res.cols = geo_cols;
        res.is_doc = false;
        res.tableMs =
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t_tab).count();
        res.costMs =
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t_all).count();
        std::fprintf(stderr, "[trace] geometry grid rebuild ok, %zu rows x %d cols\n",
                     res.rows.size(), res.cols);
        return res;
    }
    if (IsDocLayout(sres, detrec, img.w)) {
        BuildParagraphs(detrec, img.w, &res.paragraphs);
        res.is_doc = true;
        res.cols = 1;
        res.rows.clear();
        res.cells.clear();
        res.rows.reserve(res.paragraphs.size());
        res.cells.reserve(res.paragraphs.size());
        int ri = 0;
        for (const DocParagraph &p : res.paragraphs) {
            res.rows.push_back({p.text});
            CellInfo ci;
            ci.row = ri;
            ci.col = 0;
            ci.text = p.text;
            // 段落外接框 → 8 值 bbox（PDF 文档矢量还原用）
            ci.bbox = {p.x0, p.y0, p.x1, p.y0, p.x1, p.y1, p.x0, p.y1};
            res.cells.push_back(std::move(ci));
            ++ri;
        }
        res.tableMs =
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t_tab).count();
        res.costMs =
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t_all).count();
        std::fprintf(stderr, "[trace] doc mode ok, %zu paragraphs\n", res.paragraphs.size());
        return res;
    }

    table::AssignTexts(detrec, &sres);
    std::fprintf(stderr, "[trace] assign ok, rows=%zu\n", sres.rows.size());
    res.tableMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t_tab).count();

    // ---- 5. 汇总 ----
    res.rows = std::move(sres.rows);
    res.n_steps = sres.n_steps;
    res.cols = sres.n_cols; // 网格列数（含合并展开）
    res.cells.reserve(sres.cells.size());
    for (const auto &c : sres.cells) {
        CellInfo ci;
        ci.row = c.row;
        ci.col = c.col;
        ci.rowspan = c.rowspan;
        ci.colspan = c.colspan;
        ci.text = c.text;
        ci.bbox = c.bbox;
        res.cells.push_back(std::move(ci));
    }
    res.costMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t_all).count();
    return res;
}

} // namespace pipeline
