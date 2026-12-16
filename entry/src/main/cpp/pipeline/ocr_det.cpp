// ocr_det.cpp —— det 预处理/后处理实现（见 ocr_det.h）。
#include "ocr_det.h"

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstring>

namespace ocr {

namespace {

constexpr float kMean[3] = {0.485f, 0.456f, 0.406f}; // 与 P1/P2 一致：作用在 BGR 通道上
constexpr float kStd[3] = {0.229f, 0.224f, 0.225f};
constexpr float kUnclipRatio = 1.6f; // P1 简化 unclip：短边比例外扩
constexpr int kMinArea = 30;         // 连通域最小像素数（P1 contourArea>=30 的等价口径）

// 8 连通域标记（显式栈 BFS，避免大图递归爆栈）
int LabelComponents(const uint8_t *mask, int w, int h, int *labels) {
    std::fill(labels, labels + static_cast<size_t>(w) * h, -1);
    static const int dx[8] = {-1, 0, 1, -1, 1, -1, 0, 1};
    static const int dy[8] = {-1, -1, -1, 0, 0, 1, 1, 1};
    std::vector<int> stack;
    int ncomp = 0;
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const size_t idx = static_cast<size_t>(y) * w + x;
            if (!mask[idx] || labels[idx] >= 0) continue;
            const int id = ncomp++;
            labels[idx] = id;
            stack.clear();
            stack.push_back(static_cast<int>(idx));
            while (!stack.empty()) {
                const int cur = stack.back();
                stack.pop_back();
                const int cy = cur / w, cx = cur % w;
                for (int k = 0; k < 8; ++k) {
                    const int nx = cx + dx[k], ny = cy + dy[k];
                    if (nx < 0 || nx >= w || ny < 0 || ny >= h) continue;
                    const size_t ni = static_cast<size_t>(ny) * w + nx;
                    if (mask[ni] && labels[ni] < 0) {
                        labels[ni] = id;
                        stack.push_back(static_cast<int>(ni));
                    }
                }
            }
        }
    }
    return ncomp;
}

// python b.min() // 12 的地板除（坐标恒为正，直接除即可）
inline int FloorDiv12(int v) { return v >= 0 ? v / 12 : (v - 11) / 12; }

} // namespace

void DetPostprocessor::Preprocess(const imgproc::Image &img, std::vector<float> *out) {
    // letterbox：等比缩放进 kDetH x kDetW 画布（允许放大，充分利用固定画布），
    // 右/下补零。坐标回映射 = 画布坐标 / scale（scale = 画布尺寸/原图尺寸）。
    const float ratio = std::min(static_cast<float>(kDetH) / img.h, static_cast<float>(kDetW) / img.w);
    const int rh = std::min(kDetH, static_cast<int>(img.h * ratio + 0.5f));
    const int rw = std::min(kDetW, static_cast<int>(img.w * ratio + 0.5f));
    out->assign(static_cast<size_t>(kDetH) * kDetW * 3, 0.0f);
    for (int c = 0; c < 3; ++c) {
        for (int dy = 0; dy < rh; ++dy) {
            const float sy = (dy + 0.5f) * img.h / rh - 0.5f;
            float *row = out->data() + (static_cast<size_t>(dy) * kDetW) * 3 + c;
            for (int dx = 0; dx < rw; ++dx) {
                const float sx = (dx + 0.5f) * img.w / rw - 0.5f;
                const float v = imgproc::SampleBilinearBGR(img, sx, sy, c);
                row[static_cast<size_t>(dx) * 3] = (v / 255.0f - kMean[c]) / kStd[c];
            }
        }
    }
}

DetOutput DetPostprocessor::Postprocess(const float *prob, int prob_h, int prob_w, float scale_x,
                                        float scale_y, float thresh) {
    const int w = prob_w, h = prob_h;
    const size_t n = static_cast<size_t>(w) * h;
    // 阈值 -> 3x3 膨胀（cv2.dilate MORPH_RECT 3x3 等价：邻域最大值含自身）
    std::vector<uint8_t> mask(n, 0);
    for (size_t i = 0; i < n; ++i) mask[i] = prob[i] > thresh ? 1 : 0;
    std::vector<uint8_t> dil(n, 0);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            uint8_t m = 0;
            for (int dy = -1; dy <= 1 && !m; ++dy) {
                const int yy = y + dy;
                if (yy < 0 || yy >= h) continue;
                for (int dx = -1; dx <= 1; ++dx) {
                    const int xx = x + dx;
                    if (xx < 0 || xx >= w) continue;
                    if (mask[static_cast<size_t>(yy) * w + xx]) {
                        m = 1;
                        break;
                    }
                }
            }
            dil[static_cast<size_t>(y) * w + x] = m;
        }
    }
    // 连通域 -> 轴对齐 bbox -> unclip 外扩 -> 回原图坐标
    std::vector<int> labels(n);
    const int ncomp = LabelComponents(dil.data(), w, h, labels.data());
    std::vector<int> cnt(ncomp, 0);
    std::vector<int> xmin(ncomp, INT_MAX), xmax(ncomp, INT_MIN);
    std::vector<int> ymin(ncomp, INT_MAX), ymax(ncomp, INT_MIN);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const int id = labels[static_cast<size_t>(y) * w + x];
            if (id < 0) continue;
            ++cnt[id];
            xmin[id] = std::min(xmin[id], x);
            xmax[id] = std::max(xmax[id], x);
            ymin[id] = std::min(ymin[id], y);
            ymax[id] = std::max(ymax[id], y);
        }
    }
    DetOutput out;
    out.scale_x = scale_x;
    out.scale_y = scale_y;
    for (int id = 0; id < ncomp; ++id) {
        if (cnt[id] < kMinArea) continue;
        const int bw = xmax[id] - xmin[id] + 1, bh = ymax[id] - ymin[id] + 1;
        if (std::min(bw, bh) < 3) continue; // P1: min(rw, rh) < 3 过滤
        // 简化 unclip：短边比例外扩（P1 口径 pad = min(w,h)*(ratio-1)/2）
        const float pad = std::min(bw, bh) * (kUnclipRatio - 1.0f) / 2.0f;
        float fx0 = (xmin[id] - pad) / scale_x, fy0 = (ymin[id] - pad) / scale_y;
        float fx1 = (xmax[id] + 1 + pad) / scale_x, fy1 = (ymax[id] + 1 + pad) / scale_y;
        DetBox box;
        box.x = std::max(0, static_cast<int>(std::floor(fx0)));
        box.y = std::max(0, static_cast<int>(std::floor(fy0)));
        box.w = static_cast<int>(std::ceil(fx1)) - box.x;
        box.h = static_cast<int>(std::ceil(fy1)) - box.y;
        if (box.w < 3 || box.h < 3) continue;
        out.boxes.push_back(box);
    }
    // 阅读顺序：先上后左（P1: sort by (ymin//12, xmin)）
    std::sort(out.boxes.begin(), out.boxes.end(), [](const DetBox &a, const DetBox &b) {
        const int ra = FloorDiv12(a.y), rb = FloorDiv12(b.y);
        if (ra != rb) return ra < rb;
        return a.x < b.x;
    });
    return out;
}

} // namespace ocr
