// doc_enhance.cpp —— 拍照输入增强实现（P11）。算法全部自研，无第三方依赖：
// 1. DetectDocQuad：白纸在拍照场景通常显著亮于桌面背景 → Otsu 全局阈值取亮区 →
//    最大 4 邻接连通域 → 极值点法取四角（min/max(x+y)、min/max(x-y) 天然对应
//    旋转四边形的四个顶点）→ 几何校验（面积占比、四边形非自交、边长下限）。
// 2. WarpPerspective：dst 四角 (0,0)(W,0)(W,H)(0,H) ↔ 检测四角，8 参数 DLT 建
//    8x8 线性方程组 + 列主元高斯消元求 h；输出逐像素 (u,v)→(x,y) 逆映射 +
//    SampleBilinearBGR（imgproc 现成）。
// 3. RemoveShadow：长边 1/8 降采样 → 每通道滑动窗口局部最大（窗口≈原图 200px，
//    大于常见阴影宽度，暗字迹天然被 max 排除）→ box blur 平滑光场 → 双线性
//    放大回原尺寸 → out = src * 245 / bg（增益钳制 [1,3]，防纯黑区噪声放大）。
//
// JPEG 写出：stbi_write_jpg 符号由 table_export.cpp 的 IMPLEMENTATION 提供，
// 本文件只 include 声明；host 测试程序需一并链接 table_export.cpp（见 build 脚本）。

#include "doc_enhance.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "imgproc.h"
#include "stb_image_write.h"

namespace docenhance {
namespace {

/** 灰度（BT.601，BGR 输入）。 */
inline uint8_t Luma(const imgproc::Image &img, int x, int y) {
    const uint8_t *p = &img.data[(static_cast<size_t>(y) * img.w + x) * 3];
    return static_cast<uint8_t>((p[0] * 29 + p[1] * 150 + p[2] * 77) >> 8); // B*0.114+G*0.587+R*0.301
}

/** Otsu 全局阈值（返回前景=亮区的阈值）。 */
int OtsuThreshold(const std::vector<uint8_t> &gray) {
    int hist[256] = {0};
    for (uint8_t v : gray) hist[v]++;
    const double total = static_cast<double>(gray.size());
    double sum_all = 0;
    for (int i = 0; i < 256; i++) sum_all += i * hist[i];
    double sum_b = 0;
    long w_b = 0;
    double best_var = -1.0;
    int best_thr = 128;
    for (int t = 0; t < 256; t++) {
        w_b += hist[t];
        if (w_b == 0) continue;
        const long w_f = static_cast<long>(gray.size()) - w_b;
        if (w_f == 0) break;
        sum_b += t * hist[t];
        const double mean_b = sum_b / w_b;
        const double mean_f = (sum_all - sum_b) / w_f;
        const double var = static_cast<double>(w_b) * w_f * (mean_b - mean_f) * (mean_b - mean_f);
        if (var > best_var) {
            best_var = var;
            best_thr = t;
        }
    }
    return best_thr;
}

/** 分离式 box blur（半径 r，水平+垂直各一趟），平滑背景光场防色带。 */
void BoxBlur(std::vector<float> &plane, int w, int h, int r) {
    std::vector<float> tmp(plane.size());
    const float norm = 1.0f / (2 * r + 1);
    for (int y = 0; y < h; y++) {
        double acc = 0;
        for (int x = -r; x <= r; x++) acc += plane[y * w + std::clamp(x, 0, w - 1)];
        for (int x = 0; x < w; x++) {
            tmp[y * w + x] = static_cast<float>(acc * norm);
            acc -= plane[y * w + std::clamp(x - r, 0, w - 1)];
            acc += plane[y * w + std::clamp(x + r + 1, 0, w - 1)];
        }
    }
    for (int x = 0; x < w; x++) {
        double acc = 0;
        for (int y = -r; y <= r; y++) acc += tmp[std::clamp(y, 0, h - 1) * w + x];
        for (int y = 0; y < h; y++) {
            plane[y * w + x] = static_cast<float>(acc * norm);
            acc -= tmp[std::clamp(y - r, 0, h - 1) * w + x];
            acc += tmp[std::clamp(y + r + 1, 0, h - 1) * w + x];
        }
    }
}

/** 单通道滑动窗口局部最大（朴素窗口；工作分辨率已降采样，开销可忽略）。 */
void SlidingMax(std::vector<float> &plane, int w, int h, int win) {
    const int rad = win / 2;
    std::vector<float> tmp(plane.size());
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            float m = 0;
            const int x0 = std::max(0, x - rad), x1 = std::min(w - 1, x + rad);
            for (int k = x0; k <= x1; k++) m = std::max(m, plane[y * w + k]);
            tmp[y * w + x] = m;
        }
    }
    for (int x = 0; x < w; x++) {
        for (int y = 0; y < h; y++) {
            float m = 0;
            const int y0 = std::max(0, y - rad), y1 = std::min(h - 1, y + rad);
            for (int k = y0; k <= y1; k++) m = std::max(m, tmp[k * w + x]);
            plane[y * w + x] = m;
        }
    }
}

/** 8x8 列主元高斯消元，A 行主序；成功解写入 x[8]。 */
bool Solve8(double A[8][8], const double b[8], double x[8]) {
    double m[8][9];
    for (int i = 0; i < 8; i++) {
        std::memcpy(m[i], A[i], sizeof(double) * 8);
        m[i][8] = b[i];
    }
    for (int col = 0; col < 8; col++) {
        int piv = col;
        for (int r = col + 1; r < 8; r++) {
            if (std::fabs(m[r][col]) > std::fabs(m[piv][col])) piv = r;
        }
        if (std::fabs(m[piv][col]) < 1e-10) return false;
        if (piv != col) {
            for (int k = col; k < 9; k++) std::swap(m[col][k], m[piv][k]);
        }
        for (int r = col + 1; r < 8; r++) {
            const double f = m[r][col] / m[col][col];
            for (int k = col; k < 9; k++) m[r][k] -= f * m[col][k];
        }
    }
    for (int i = 7; i >= 0; i--) {
        double s = m[i][8];
        for (int k = i + 1; k < 8; k++) s -= m[i][k] * x[k];
        x[i] = s / m[i][i];
    }
    return true;
}

inline double Dist(const Quad &a, const Quad &b) {
    const double dx = a.x - b.x, dy = a.y - b.y;
    return std::sqrt(dx * dx + dy * dy);
}

/** 鞋带公式面积（带符号）。 */
double QuadArea(const Quad q[4]) {
    double s = 0;
    for (int i = 0; i < 4; i++) {
        const Quad &a = q[i];
        const Quad &b = q[(i + 1) % 4];
        s += a.x * b.y - b.x * a.y;
    }
    return s / 2.0;
}

} // namespace

bool DetectDocQuad(const imgproc::Image &src, Quad quad[4]) {
    if (!src.ok()) return false;
    // 工作图：长边 480（检测精度与速度折中，坐标按比例映射回原图）
    const double scale = std::min(1.0, 480.0 / std::max(src.w, src.h));
    const int w = std::max(1, static_cast<int>(src.w * scale + 0.5));
    const int h = std::max(1, static_cast<int>(src.h * scale + 0.5));
    const imgproc::Image work = scale < 1.0 ? imgproc::ResizeBilinear(src, w, h) : src;

    // 灰度 + Otsu 亮区分割
    std::vector<uint8_t> gray(static_cast<size_t>(w) * h);
    for (int i = 0; i < w * h; i++) gray[i] = Luma(work, i % w, i / w);
    const int thr = OtsuThreshold(gray);
    const size_t n = gray.size();
    std::vector<uint8_t> bright(n);
    size_t bright_cnt = 0;
    for (size_t i = 0; i < n; i++) {
        bright[i] = gray[i] > thr ? 1 : 0;
        bright_cnt += bright[i];
    }
    // 全图基本全亮/全暗时（曝光异常）不做检测
    if (bright_cnt < n / 20 || bright_cnt > n * 19 / 20) return false;

    // 最大 4 邻接连通域 + 极值点四角（s=x+y 与 d=x-y 的 4 个极值）
    std::vector<int32_t> label(n, -1);
    std::vector<int32_t> stack;
    int best_label = -1;
    size_t best_area = 0;
    int s_min_x = 0, s_min_y = 0, s_max_x = 0, s_max_y = 0; // x+y 极值点
    int d_min_x = 0, d_min_y = 0, d_max_x = 0, d_max_y = 0; // x-y 极值点
    int next_label = 0;
    for (size_t i = 0; i < n; i++) {
        if (bright[i] == 0 || label[i] != -1) continue;
        const int lb = next_label++;
        stack.clear();
        stack.push_back(static_cast<int32_t>(i));
        label[i] = lb;
        size_t area = 0;
        int t_s_min = INT32_MAX, t_s_max = INT32_MIN, t_d_min = INT32_MAX, t_d_max = INT32_MIN;
        int p_s_min = -1, p_s_max = -1, p_d_min = -1, p_d_max = -1;
        while (!stack.empty()) {
            const int idx = stack.back();
            stack.pop_back();
            const int x = idx % w, y = idx / w;
            area++;
            const int s = x + y, d = x - y;
            if (s < t_s_min) { t_s_min = s; p_s_min = idx; }
            if (s > t_s_max) { t_s_max = s; p_s_max = idx; }
            if (d < t_d_min) { t_d_min = d; p_d_min = idx; }
            if (d > t_d_max) { t_d_max = d; p_d_max = idx; }
            const int nb[4] = {x - 1 + y * w, x + 1 + y * w, x + (y - 1) * w, x + (y + 1) * w};
            if (x > 0 && bright[nb[0]] == 1 && label[nb[0]] == -1) { label[nb[0]] = lb; stack.push_back(nb[0]); }
            if (x < w - 1 && bright[nb[1]] == 1 && label[nb[1]] == -1) { label[nb[1]] = lb; stack.push_back(nb[1]); }
            if (y > 0 && bright[nb[2]] == 1 && label[nb[2]] == -1) { label[nb[2]] = lb; stack.push_back(nb[2]); }
            if (y < h - 1 && bright[nb[3]] == 1 && label[nb[3]] == -1) { label[nb[3]] = lb; stack.push_back(nb[3]); }
        }
        if (area > best_area) {
            best_area = area;
            best_label = lb;
            s_min_x = p_s_min % w; s_min_y = p_s_min / w; // x+y 最小 → TL
            d_max_x = p_d_max % w; d_max_y = p_d_max / w; // x-y 最大 → TR
            s_max_x = p_s_max % w; s_max_y = p_s_max / w; // x+y 最大 → BR
            d_min_x = p_d_min % w; d_min_y = p_d_min / w; // x-y 最小 → BL
        }
    }
    if (best_label < 0 || best_area < n / 5) return false; // 文档至少占 20% 工作图

    Quad q[4] = {
        {static_cast<float>(s_min_x), static_cast<float>(s_min_y)},
        {static_cast<float>(d_max_x), static_cast<float>(d_max_y)},
        {static_cast<float>(s_max_x), static_cast<float>(s_max_y)},
        {static_cast<float>(d_min_x), static_cast<float>(d_min_y)},
    };

    // 几何校验：非自交（鞋带同号）、面积占比、边长下限
    const double area = std::fabs(QuadArea(q));
    if (QuadArea(q) <= 0) return false; // 极值点序 TL,TR,BR,BL 应为正向四边形
    if (area < 0.18 * w * h) return false;
    const double min_edge = std::min(std::min(Dist(q[0], q[1]), Dist(q[1], q[2])),
                                     std::min(Dist(q[2], q[3]), Dist(q[3], q[0])));
    if (min_edge < 0.25 * std::sqrt(area)) return false;

    // 映射回原图分辨率
    const double rx = static_cast<double>(src.w) / w;
    const double ry = static_cast<double>(src.h) / h;
    for (int i = 0; i < 4; i++) {
        quad[i].x = static_cast<float>(q[i].x * rx);
        quad[i].y = static_cast<float>(q[i].y * ry);
    }
    return true;
}

imgproc::Image WarpPerspective(const imgproc::Image &src, const Quad quad[4]) {
    const Quad *q = quad;
    // 输出尺寸：对边平均长度（上限 2400，防大图内存/耗时失控）
    double out_w_f = (Dist(q[0], q[1]) + Dist(q[3], q[2])) / 2;
    double out_h_f = (Dist(q[0], q[3]) + Dist(q[1], q[2])) / 2;
    constexpr double kMaxSide = 2400;
    const double shrink = std::max(out_w_f, out_h_f) > kMaxSide
                              ? kMaxSide / std::max(out_w_f, out_h_f)
                              : 1.0;
    out_w_f = std::max(64.0, out_w_f * shrink);
    out_h_f = std::max(64.0, out_h_f * shrink);
    const int W = static_cast<int>(out_w_f + 0.5);
    const int H = static_cast<int>(out_h_f + 0.5);

    // DLT：dst 四角 → src 四角，求 (u,v)→(x,y) 的单应 h0..h7（h8=1）
    const double dst_u[4] = {0.0, static_cast<double>(W - 1), static_cast<double>(W - 1), 0.0};
    const double dst_v[4] = {0.0, 0.0, static_cast<double>(H - 1), static_cast<double>(H - 1)};
    double A[8][8] = {{0}};
    double b[8] = {0};
    for (int i = 0; i < 4; i++) {
        const double u = dst_u[i], v = dst_v[i];
        const double x = q[i].x, y = q[i].y;
        double *r0 = A[2 * i];
        double *r1 = A[2 * i + 1];
        r0[0] = u; r0[1] = v; r0[2] = 1; r0[6] = -x * u; r0[7] = -x * v;
        b[2 * i] = x;
        r1[3] = u; r1[4] = v; r1[5] = 1; r1[6] = -y * u; r1[7] = -y * v;
        b[2 * i + 1] = y;
    }
    double h[8] = {0};
    if (!Solve8(A, b, h)) return src; // 退化四边形：返回原图

    imgproc::Image out;
    out.w = W;
    out.h = H;
    out.data.resize(static_cast<size_t>(W) * H * 3);
    for (int y = 0; y < H; y++) {
        for (int x = 0; x < W; x++) {
            const double denom = h[6] * x + h[7] * y + 1.0;
            const double sx = (h[0] * x + h[1] * y + h[2]) / denom;
            const double sy = (h[3] * x + h[4] * y + h[5]) / denom;
            uint8_t *dst = &out.data[(static_cast<size_t>(y) * W + x) * 3];
            for (int c = 0; c < 3; c++) {
                const float v = imgproc::SampleBilinearBGR(src, static_cast<float>(sx), static_cast<float>(sy), c);
                dst[c] = static_cast<uint8_t>(std::clamp(v, 0.0f, 255.0f) + 0.5f);
            }
        }
    }
    return out;
}

imgproc::Image RemoveShadow(const imgproc::Image &src) {
    if (!src.ok()) return src;
    // 背景光场在长边 1/8 分辨率上估计
    const int sw = std::max(16, src.w / 8);
    const int sh = std::max(16, src.h / 8);
    const imgproc::Image small = (sw == src.w && sh == src.h) ? src : imgproc::ResizeBilinear(src, sw, sh);
    std::vector<std::vector<float>> bg(3, std::vector<float>(static_cast<size_t>(sw) * sh));
    for (int c = 0; c < 3; c++) {
        for (int i = 0; i < sw * sh; i++) {
            bg[c][i] = static_cast<float>(small.data[i * 3 + c]);
        }
    }
    const int win = 25; // ≈原图 200px 局部最大
    for (int c = 0; c < 3; c++) {
        SlidingMax(bg[c], sw, sh, win);
        BoxBlur(bg[c], sw, sh, 6);
    }
    // 放大回原尺寸（逐通道双线性）
    std::vector<std::vector<float>> bg_up(3, std::vector<float>());
    imgproc::Image out = src;
    const size_t n = static_cast<size_t>(src.w) * src.h;
    for (int c = 0; c < 3; c++) bg_up[c].resize(n);
    for (int y = 0; y < src.h; y++) {
        const float fy = std::clamp((y + 0.5f) * sh / src.h - 0.5f, 0.0f, static_cast<float>(sh - 1));
        const int y0 = std::clamp(static_cast<int>(fy), 0, sh - 1);
        const int y1 = std::min(sh - 1, y0 + 1);
        const float wy = fy - y0;
        for (int x = 0; x < src.w; x++) {
            const float fx = std::clamp((x + 0.5f) * sw / src.w - 0.5f, 0.0f, static_cast<float>(sw - 1));
            const int x0 = std::clamp(static_cast<int>(fx), 0, sw - 1);
            const int x1 = std::min(sw - 1, x0 + 1);
            const float wx = fx - x0;
            for (int c = 0; c < 3; c++) {
                const float v00 = bg[c][y0 * sw + x0], v01 = bg[c][y0 * sw + x1];
                const float v10 = bg[c][y1 * sw + x0], v11 = bg[c][y1 * sw + x1];
                bg_up[c][static_cast<size_t>(y) * src.w + x] =
                    v00 * (1 - wx) * (1 - wy) + v01 * wx * (1 - wy) +
                    v10 * (1 - wx) * wy + v11 * wx * wy;
            }
        }
    }
    // 白纸归一化：out = src * 245 / bg，增益钳制 [1,3]
    constexpr float kTarget = 245.0f;
    constexpr float kGainMin = 1.0f, kGainMax = 3.0f;
    constexpr float kBgFloor = 30.0f;
    for (size_t i = 0; i < n; i++) {
        for (int c = 0; c < 3; c++) {
            const float b = std::max(bg_up[c][i], kBgFloor);
            const float gain = std::clamp(kTarget / b, kGainMin, kGainMax);
            const float v = src.data[i * 3 + c] * gain;
            out.data[i * 3 + c] = static_cast<uint8_t>(std::clamp(v, 0.0f, 255.0f) + 0.5f);
        }
    }
    return out;
}

EnhanceResult EnhancePhoto(const std::string &in_path, const std::string &out_dir) {
    EnhanceResult r;
    imgproc::Image src = imgproc::LoadImageBGR(in_path);
    if (!src.ok()) {
        r.error = "无法读取照片文件";
        return r;
    }
    // 超大照片先降到长边 4200（12MP 内不触发，防后续内存峰值）
    if (std::max(src.w, src.h) > 4200) {
        const double k = 4200.0 / std::max(src.w, src.h);
        src = imgproc::ResizeBilinear(src, static_cast<int>(src.w * k + 0.5),
                                      static_cast<int>(src.h * k + 0.5));
    }

    imgproc::Image cur = src;
    Quad q[4];
    if (DetectDocQuad(src, q)) {
        // 四角几乎贴满整图时矫正无意义（截图类输入），跳过矫正
        const double side = std::max(src.w, src.h);
        const double tol = side * 0.025;
        const bool near_tl = std::fabs(q[0].x) < tol && std::fabs(q[0].y) < tol;
        const bool near_tr = std::fabs(q[1].x - src.w) < tol && std::fabs(q[1].y) < tol;
        const bool near_br = std::fabs(q[2].x - src.w) < tol && std::fabs(q[2].y - src.h) < tol;
        const bool near_bl = std::fabs(q[3].x) < tol && std::fabs(q[3].y - src.h) < tol;
        if (!(near_tl && near_tr && near_br && near_bl)) {
            cur = WarpPerspective(src, q);
            r.rectified = true;
        }
    }

    imgproc::Image out = RemoveShadow(cur);
    r.shadow_removed = true;
    if (!out.ok()) {
        r.error = "图像处理失败";
        return r;
    }

    // BGR → RGB 写 JPEG
    const std::string out_path = imgproc::JoinPath(out_dir, "camera_enhanced.jpg");
    std::vector<uint8_t> rgb(out.data.size());
    for (size_t i = 0; i < out.data.size(); i += 3) {
        rgb[i] = out.data[i + 2];
        rgb[i + 1] = out.data[i + 1];
        rgb[i + 2] = out.data[i];
    }
    if (stbi_write_jpg(out_path.c_str(), out.w, out.h, 3, rgb.data(), 92) == 0) {
        r.error = "写出增强照片失败";
        return r;
    }
    r.ok = true;
    r.out_path = out_path;
    return r;
}

} // namespace docenhance
