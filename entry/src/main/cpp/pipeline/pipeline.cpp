// pipeline.cpp —— 表格识别流水线总控实现（见 pipeline.h）。
#include "pipeline.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>

#include "imgproc.h"
#include "ocr_det.h"
#include "ocr_rec.h"

namespace pipeline {

using imgproc::Image;
using imgproc::JoinPath;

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
    const float scale_x = static_cast<float>(ocr::DetPostprocessor::kDetW) / img.w;
    const float scale_y = static_cast<float>(ocr::DetPostprocessor::kDetH) / img.h;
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
        ocr::DetPostprocessor::kDetH, ocr::DetPostprocessor::kDetW, scale_x, scale_y);
    det_outs.clear();
    std::fprintf(stderr, "[trace] det post ok, %zu boxes\n", det_res.boxes.size());
    res.detMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t_det).count();
    res.n_boxes = static_cast<int>(det_res.boxes.size());

    // ---- 3. rec（裁剪 + 竖排旋转 + CTC）----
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
        std::vector<float> rec_in;
        int rw = 0;
        ocr::RecPostprocessor::Preprocess(crop, &rec_in, &rw);
        std::vector<mslite::Model::OutputBuffer> rec_outs;
        if (!rec_.Run({{0, rec_in.data()}}, &rec_outs, &err) || rec_outs.empty()) {
            res.error = "rec 推理失败: " + err;
            return res;
        }
        std::fprintf(stderr, "[trace] rec run ok: %s\n", mslite::ShapeToString(rec_outs[0].info).c_str());
        // 输出 [1,T,C]（time-major）
        const mslite::TensorInfo &oi = rec_outs[0].info;
        if (oi.shape.size() != 3 || oi.shape[1] <= 0 || oi.shape[2] <= 0) {
            res.error = "rec 输出 shape 异常: " + mslite::ShapeToString(oi);
            return res;
        }
        const int t_len = static_cast<int>(oi.shape[1]);
        const int c_len = static_cast<int>(oi.shape[2]);
        table::DetRecItem item;
        item.cx = b.cx();
        item.cy = b.cy();
        item.text = ocr::RecPostprocessor::CtcDecode(
            reinterpret_cast<const float *>(rec_outs[0].bytes.data()), t_len, c_len, rec_charset_);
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
