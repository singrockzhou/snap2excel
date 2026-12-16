// table_structure.cpp —— SLANet_plus 表格结构解码实现（见 table_structure.h）。
// 自 tools/p3/validate_p2.cpp 移植，13 次 PASS 的逻辑原样保留。
#include "table_structure.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>

namespace table {

namespace {

// NCHW -> NHWC（converter 产出的 MindIR 图像输入为 NHWC）
void NchwToNhwc(const std::vector<float> &x, int cdim, int hw, std::vector<float> *out) {
    out->assign(x.size(), 0.0f);
    for (int c = 0; c < cdim; ++c)
        for (int i = 0; i < hw; ++i)
            (*out)[static_cast<size_t>(i) * cdim + c] = x[static_cast<size_t>(c) * hw + i];
}

bool ein_nchw(const mslite::TensorInfo &t) {
    return t.shape.size() == 4 && t.shape[1] == 3 && t.shape[3] != 3;
}

// ---------- bbox 几何助手（P3 原样） ----------
float EvenMin(const std::vector<float> &b) {
    return std::min(std::min(b[0], b[2]), std::min(b[4], b[6]));
}
float EvenMax(const std::vector<float> &b) {
    return std::max(std::max(b[0], b[2]), std::max(b[4], b[6]));
}
float OddMin(const std::vector<float> &b) {
    return std::min(std::min(b[1], b[3]), std::min(b[5], b[7]));
}
float OddMax(const std::vector<float> &b) {
    return std::max(std::max(b[1], b[3]), std::max(b[5], b[7]));
}
float EvenMean(const std::vector<float> &b) { return (b[0] + b[2] + b[4] + b[6]) / 4; }
float OddMean(const std::vector<float> &b) { return (b[1] + b[3] + b[5] + b[7]) / 4; }

struct CellBox {
    int row = 0;
    std::vector<float> bbox; // 8 值，原图坐标
};

} // namespace

bool Preprocess488(const imgproc::Image &img, std::vector<float> *x, double *ratio) {
    if (!img.ok()) return false;
    const double r = static_cast<double>(kCanvas) / std::max(img.h, img.w);
    if (ratio) *ratio = r;
    const int rh = static_cast<int>(img.h * r);
    const int rw = static_cast<int>(img.w * r);
    const float kMean[3] = {0.485f, 0.456f, 0.406f}; // 作用在 BGR 平面序上（P3 口径）
    const float kStd[3] = {0.229f, 0.224f, 0.225f};
    const int srcChan[3] = {2, 1, 0}; // canvas c0=B, c1=G, c2=R（输入已是 BGR）
    x->assign(static_cast<size_t>(3) * kCanvas * kCanvas, 0.0f);
    for (int c = 0; c < 3; ++c) {
        float *plane = x->data() + static_cast<size_t>(c) * kCanvas * kCanvas;
        for (int dy = 0; dy < rh; ++dy) {
            const float sy = (dy + 0.5f) * static_cast<float>(img.h) / rh - 0.5f;
            for (int dx = 0; dx < rw; ++dx) {
                const float sx = (dx + 0.5f) * static_cast<float>(img.w) / rw - 0.5f;
                const float v = imgproc::SampleBilinearBGR(img, sx, sy, srcChan[c]);
                plane[static_cast<size_t>(dy) * kCanvas + dx] = (v / 255.0f - kMean[c]) / kStd[c];
            }
        }
    }
    return true;
}

bool Structurize(mslite::Model &encoder, mslite::Model &step, const std::vector<float> &x_nchw,
                 const std::vector<std::string> &dict_tokens, StructureResult *result,
                 std::string *err) {
    // ---- encoder ----
    const mslite::TensorInfo ein = encoder.InputInfos()[0];
    std::vector<float> enc_in;
    if (ein_nchw(ein)) enc_in = x_nchw;
    else NchwToNhwc(x_nchw, 3, kCanvas * kCanvas, &enc_in);
    std::vector<mslite::Model::OutputBuffer> enc_outs;
    if (!encoder.Run({{0, enc_in.data()}}, &enc_outs, err) || enc_outs.empty()) return false;
    std::vector<float> feats(enc_outs[0].bytes.size() / sizeof(float));
    std::memcpy(feats.data(), enc_outs[0].bytes.data(), enc_outs[0].bytes.size());
    enc_outs.clear();
    if (feats.size() != static_cast<size_t>(kFeatNum)) {
        if (err)
            *err = "encoder 输出元素数 " + std::to_string(feats.size()) + " != " + std::to_string(kFeatNum);
        return false;
    }

    // ---- step 输入索引解析（按名字，兜底按顺序） ----
    std::vector<mslite::TensorInfo> step_in = step.InputInfos();
    int i_feat = -1, i_hidden = -1, i_prev = -1;
    for (size_t i = 0; i < step_in.size(); ++i) {
        const std::string &n = step_in[i].name;
        if (n.find("feature") != std::string::npos) i_feat = static_cast<int>(i);
        else if (n.find("hidden") != std::string::npos) i_hidden = static_cast<int>(i);
        else if (n.find("token") != std::string::npos) i_prev = static_cast<int>(i);
    }
    if (step_in.size() == 3) {
        if (i_feat < 0) i_feat = 0;
        if (i_hidden < 0) i_hidden = 1;
        if (i_prev < 0) i_prev = 2;
    }
    if (i_feat < 0 || i_hidden < 0 || i_prev < 0) {
        if (err) *err = "step 输入名匹配失败";
        return false;
    }

    // ---- 自回归循环（P3 铁律：现场取句柄 + 深拷贝输出） ----
    std::vector<float> hidden(kHidden, 0.0f);
    std::vector<int32_t> prev(1, 0);
    std::vector<float> logits_rows, bbox_rows;
    int n_steps = 0;
    const auto t1 = std::chrono::steady_clock::now();
    for (int s = 0; s < kMaxLen; ++s) {
        std::vector<mslite::Model::OutputBuffer> outs;
        if (!step.Run({{static_cast<size_t>(i_feat), feats.data()},
                       {static_cast<size_t>(i_hidden), hidden.data()},
                       {static_cast<size_t>(i_prev), prev.data()}},
                      &outs, err)) {
            return false;
        }
        const float *new_hidden = nullptr, *lg = nullptr, *bb = nullptr;
        const int32_t *nt = nullptr;
        for (const auto &ob : outs) {
            const std::string &n = ob.info.name;
            const void *p = ob.bytes.data();
            if (n.find("hidden") != std::string::npos) new_hidden = static_cast<const float *>(p);
            else if (n.find("token") != std::string::npos) nt = static_cast<const int32_t *>(p);
            else if (n.find("logits") != std::string::npos) lg = static_cast<const float *>(p);
            else if (n.find("bbox") != std::string::npos) bb = static_cast<const float *>(p);
        }
        if (!new_hidden || !nt || !lg || !bb) {
            if (err) *err = "step 输出缺失（hidden/token/logits/bbox 名字匹配失败）";
            return false;
        }
        logits_rows.insert(logits_rows.end(), lg, lg + kCls);
        bbox_rows.insert(bbox_rows.end(), bb, bb + kBBox);
        ++n_steps;
        std::memcpy(hidden.data(), new_hidden, kHidden * sizeof(float));
        prev[0] = nt[0];
        if (prev[0] == kEOS) break;
    }
    result->n_steps = n_steps;
    result->raw_bbox = bbox_rows;
    result->loop_ms =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t1).count();

    // ---- softmax ----
    std::vector<float> p(logits_rows.size());
    for (int s = 0; s < n_steps; ++s) {
        const float *row = &logits_rows[static_cast<size_t>(s) * kCls];
        float mx = row[0];
        for (int c = 1; c < kCls; ++c) mx = std::max(mx, row[c]);
        float sum = 0;
        for (int c = 0; c < kCls; ++c) {
            const float e = std::exp(row[c] - mx);
            p[static_cast<size_t>(s) * kCls + c] = e;
            sum += e;
        }
        for (int c = 0; c < kCls; ++c) p[static_cast<size_t>(s) * kCls + c] /= sum;
    }

    // ---- 结构解码（argmax，eos 截断） ----
    std::vector<std::string> chars;
    chars.push_back("sos");
    for (const auto &t : dict_tokens) chars.push_back(t);
    chars.push_back("eos");
    std::vector<std::string> &tokens = result->struct_tokens;
    for (int s = 0; s < n_steps; ++s) {
        int best = 0;
        for (int c = 1; c < kCls; ++c)
            if (p[static_cast<size_t>(s) * kCls + c] > p[static_cast<size_t>(s) * kCls + best]) best = c;
        const std::string &tok = chars[best];
        if (s > 0 && tok == "eos") break;
        tokens.push_back(tok);
    }
    return true;
}

void AssignTexts(const std::vector<DetRecItem> &items, StructureResult *result) {
    // bbox 重标定：488 画布归一化坐标 × scale（= max(oh,ow)）→ 原图坐标
    const float scale = result->orig_max > 0 ? static_cast<float>(result->orig_max) : 1.0f;
    const int n_steps = static_cast<int>(result->struct_tokens.size());
    result->cells_bbox.assign(n_steps, std::vector<float>(kBBox));
    for (int s = 0; s < n_steps; ++s) {
        // step 循环保留的原始 bbox 存在 raw_bbox 中
        for (int j = 0; j < kBBox; ++j)
            result->cells_bbox[s][j] = result->raw_bbox[static_cast<size_t>(s) * kBBox + j] * scale;
    }
    // 行/列结构 → 单元格
    int n_rows = 0;
    for (const auto &t : result->struct_tokens)
        if (t == "<tr>") ++n_rows;
    result->n_rows = n_rows;
    std::vector<CellBox> cell_boxes;
    int r = -1;
    for (int i = 0; i < static_cast<int>(result->struct_tokens.size()); ++i) {
        const std::string &t = result->struct_tokens[i];
        if (t == "<tr>") {
            ++r;
        } else if (t == "<td>" || t == "<td" || t == "<td></td>") {
            CellBox cb;
            cb.row = r;
            cb.bbox = result->cells_bbox[i];
            cell_boxes.push_back(cb);
        }
    }
    // 文本中心 → 包含它的单元格中中心距离最近者；未命中兜底全表最近（P3 元组字典序口径）
    std::vector<std::vector<std::string>> assign(cell_boxes.size());
    for (const DetRecItem &d : items) {
        std::pair<float, float> best_dist{1e30f, 1e30f};
        int best = -1;
        bool in_any = false;
        for (size_t k = 0; k < cell_boxes.size(); ++k) {
            const auto &b = cell_boxes[k].bbox;
            const bool inside = EvenMin(b) - 5 <= d.cx && d.cx <= EvenMax(b) + 5 &&
                                OddMin(b) - 5 <= d.cy && d.cy <= OddMax(b) + 5;
            if (!inside) continue;
            std::pair<float, float> dist{std::fabs(EvenMean(b) - d.cx), std::fabs(OddMean(b) - d.cy)};
            if (!in_any || dist < best_dist) {
                in_any = true;
                best_dist = dist;
                best = static_cast<int>(k);
            }
        }
        if (!in_any) {
            for (size_t k = 0; k < cell_boxes.size(); ++k) {
                const auto &b = cell_boxes[k].bbox;
                std::pair<float, float> dist{std::fabs(EvenMean(b) - d.cx), std::fabs(OddMean(b) - d.cy)};
                if (best < 0 || dist < best_dist) {
                    best_dist = dist;
                    best = static_cast<int>(k);
                }
            }
        }
        if (best >= 0) assign[best].push_back(d.text);
    }
    // 组织成行列文本（按结构顺序，空单元格保留）
    result->rows.assign(n_rows, {});
    {
        std::vector<int> col_of_row(n_rows, 0);
        for (size_t k = 0; k < cell_boxes.size(); ++k) {
            const int row = cell_boxes[k].row;
            if (row < 0 || row >= n_rows) continue;
            std::string text;
            for (size_t i = 0; i < assign[k].size(); ++i) {
                if (i) text += " ";
                text += assign[k][i];
            }
            result->rows[row].push_back(text);
            ++col_of_row[row];
        }
    }
}

} // namespace table
