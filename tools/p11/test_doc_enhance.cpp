// test_doc_enhance.cpp —— doc_enhance 主机验证（P11）。
// 思路：把 target_balance.png 用已知单应贴到深灰画布上并叠加阴影，合成"斜拍照片"；
//       然后验证 DetectDocQuad 恢复的四角接近真值、WarpPerspective 后内容与原图
//       缩放版接近、RemoveShadow 后亮度均匀性显著提升。
// 构建：见 build_test_doc_enhance.sh
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "pipeline/doc_enhance.h"
#include "pipeline/imgproc.h"
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "pipeline/stb_image_write.h"

using namespace imgproc;

namespace {

struct Pt { double x, y; };

/** 8x8 高斯消元（测试专用副本）。 */
bool Solve8T(double A[8][8], const double b[8], double x[8]) {
    double m[8][9];
    for (int i = 0; i < 8; i++) { std::memcpy(m[i], A[i], sizeof(double) * 8); m[i][8] = b[i]; }
    for (int col = 0; col < 8; col++) {
        int piv = col;
        for (int r = col + 1; r < 8; r++) if (std::fabs(m[r][col]) > std::fabs(m[piv][col])) piv = r;
        if (std::fabs(m[piv][col]) < 1e-10) return false;
        if (piv != col) for (int k = col; k < 9; k++) std::swap(m[col][k], m[piv][k]);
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

/** dst 四角 (u,v) → src 四角 单应 h0..h7（h8=1）。 */
bool Homography(const Pt dst[4], const Pt src[4], double h[8]) {
    double A[8][8] = {{0}};
    double b[8] = {0};
    for (int i = 0; i < 4; i++) {
        const double u = dst[i].x, v = dst[i].y, x = src[i].x, y = src[i].y;
        double *r0 = A[2 * i], *r1 = A[2 * i + 1];
        r0[0] = u; r0[1] = v; r0[2] = 1; r0[6] = -x * u; r0[7] = -x * v; b[2 * i] = x;
        r1[3] = u; r1[4] = v; r1[5] = 1; r1[6] = -y * u; r1[7] = -y * v; b[2 * i + 1] = y;
    }
    return Solve8T(A, b, h);
}

} // namespace

int main(int argc, char **argv) {
    const std::string src_path = argc > 1 ? argv[1] : "target_balance.png";
    const std::string out_dir = argc > 2 ? argv[2] : "out";
    Image src = LoadImageBGR(src_path);
    if (!src.ok()) {
        std::printf("FAIL: cannot load %s\n", src_path.c_str());
        return 1;
    }
    std::printf("src: %dx%d\n", src.w, src.h);

    // ---- 1. 合成"斜拍照片"：深灰画布 + 已知透视四角 + 亮度渐变阴影 ----
    const int CW = 1400, CH = 1600;
    Image gen;
    gen.w = CW;
    gen.h = CH;
    gen.data.assign(static_cast<size_t>(CW) * CH * 3, 0);
    const Pt truth[4] = {
        {150, 170}, {1330, 140}, {1360, 1500}, {100, 1440} // TL TR BR BL
    };
    const Pt srcq[4] = {
        {0.5, 0.5}, {src.w - 0.5, 0.5}, {src.w - 0.5, src.h - 0.5}, {0.5, src.h - 0.5}
    };
    double h[8];
    if (!Homography(truth, srcq, h)) {
        std::printf("FAIL: homography degenerate\n");
        return 1;
    }
    for (int y = 0; y < CH; y++) {
        for (int x = 0; x < CW; x++) {
            const double denom = h[6] * x + h[7] * y + 1.0;
            const double sx = (h[0] * x + h[1] * y + h[2]) / denom;
            const double sy = (h[3] * x + h[4] * y + h[5]) / denom;
            uint8_t *dst = &gen.data[(static_cast<size_t>(y) * CW + x) * 3];
            // 桌面背景：深灰
            dst[0] = 55; dst[1] = 58; dst[2] = 62;
            if (sx >= 0 && sy >= 0 && sx < src.w && sy < src.h) {
                for (int c = 0; c < 3; c++) {
                    const float v = SampleBilinearBGR(src, static_cast<float>(sx), static_cast<float>(sy), c);
                    dst[c] = static_cast<uint8_t>(std::clamp(v, 0.0f, 255.0f) + 0.5f);
                }
            }
            // 阴影：全局渐变（左暗）+ 局部暗斑（右下）
            double shade = 0.62 + 0.38 * (static_cast<double>(x) / CW);
            const double dx = x - 1150.0, dy = y - 1350.0;
            const double blob = std::exp(-(dx * dx + dy * dy) / (2.0 * 380.0 * 380.0));
            shade *= (1.0 - 0.35 * blob);
            for (int c = 0; c < 3; c++) dst[c] = static_cast<uint8_t>(dst[c] * shade + 0.5);
        }
    }
    const std::string gen_path = out_dir + "/gen_photo.jpg";
    std::vector<uint8_t> rgb(gen.data.size());
    for (size_t i = 0; i < gen.data.size(); i += 3) {
        rgb[i] = gen.data[i + 2]; rgb[i + 1] = gen.data[i + 1]; rgb[i + 2] = gen.data[i];
    }
    stbi_write_jpg(gen_path.c_str(), CW, CH, 3, rgb.data(), 92);
    std::printf("gen photo -> %s\n", gen_path.c_str());

    // ---- 2. DetectDocQuad：四角与真值平均距离 ----
    docenhance::Quad q[4];
    if (!docenhance::DetectDocQuad(gen, q)) {
        std::printf("FAIL: DetectDocQuad returned false\n");
        return 1;
    }
    double err = 0;
    for (int i = 0; i < 4; i++) {
        const double d = std::hypot(q[i].x - truth[i].x, q[i].y - truth[i].y);
        err += d;
        std::printf("corner %d: det(%.0f,%.0f) truth(%.0f,%.0f) err=%.1f\n",
                    i, q[i].x, q[i].y, truth[i].x, truth[i].y, d);
    }
    err /= 4;
    std::printf("quad mean err = %.1f px (threshold 30)\n", err);
    if (err > 30) {
        std::printf("FAIL: quad error too large\n");
        return 1;
    }

    // ---- 3. WarpPerspective：与"真值四角矫正图"平均绝对差（体现四角精度）----
    Image rect = docenhance::WarpPerspective(gen, q);
    std::printf("rectified: %dx%d\n", rect.w, rect.h);
    if (!rect.ok() || rect.w < 300 || rect.h < 300) {
        std::printf("FAIL: rectified image bad\n");
        return 1;
    }
    docenhance::Quad tq[4];
    for (int i = 0; i < 4; i++) {
        tq[i].x = static_cast<float>(truth[i].x);
        tq[i].y = static_cast<float>(truth[i].y);
    }
    Image ref = WarpPerspective(gen, tq);
    // 两张矫正图尺寸可能差 1~3px，统一缩到同一尺寸再比
    Image ref2 = ResizeBilinear(ref, rect.w, rect.h);
    double mad = 0;
    for (size_t i = 0; i < rect.data.size(); i++) mad += std::fabs(rect.data[i] - ref2.data[i]);
    mad /= rect.data.size();
    std::printf("content MAD vs truth-quad warp = %.2f (threshold 15)\n", mad);
    if (mad > 15) {
        std::printf("FAIL: content mismatch\n");
        return 1;
    }
    for (size_t i = 0; i < rect.data.size(); i += 3) {
        rgb[i] = rect.data[i + 2]; rgb[i + 1] = rect.data[i + 1]; rgb[i + 2] = rect.data[i];
    }
    stbi_write_jpg((out_dir + "/rectified.jpg").c_str(), rect.w, rect.h, 3, rgb.data(), 92);

    // ---- 4. RemoveShadow：4x4 块亮度标准差应显著下降 ----
    Image sh = docenhance::RemoveShadow(rect);
    auto blockStd = [](const Image &img) {
        const int gw = 4, gh = 4;
        double sum = 0, sum2 = 0;
        int cnt = 0;
        std::vector<double> means;
        for (int by = 0; by < gh; by++) {
            for (int bx = 0; bx < gw; bx++) {
                double s = 0;
                int c = 0;
                for (int y = by * img.h / gh; y < (by + 1) * img.h / gh; y += 4) {
                    for (int x = bx * img.w / gw; x < (bx + 1) * img.w / gw; x += 4) {
                        const uint8_t *p = &img.data[(static_cast<size_t>(y) * img.w + x) * 3];
                        s += (p[0] * 29 + p[1] * 150 + p[2] * 77) >> 8;
                        c++;
                    }
                }
                means.push_back(s / c);
                sum += s / c;
                sum2 += (s / c) * (s / c);
                cnt++;
            }
        }
        const double mean = sum / cnt;
        return std::sqrt(std::max(0.0, sum2 / cnt - mean * mean));
    };
    const double std_before = blockStd(rect);
    const double std_after = blockStd(sh);
    std::printf("block-luma std: before=%.2f after=%.2f (expect after < before)\n", std_before, std_after);
    for (size_t i = 0; i < sh.data.size(); i += 3) {
        rgb[i] = sh.data[i + 2]; rgb[i + 1] = sh.data[i + 1]; rgb[i + 2] = sh.data[i];
    }
    stbi_write_jpg((out_dir + "/shadow_removed.jpg").c_str(), sh.w, sh.h, 3, rgb.data(), 92);
    if (std_after >= std_before) {
        std::printf("FAIL: shadow removal did not improve uniformity\n");
        return 1;
    }

    // ---- 5. EnhancePhoto 端到端（含写盘）----
    const std::string gen_flat = out_dir + "/gen_photo.jpg";
    docenhance::EnhanceResult er = docenhance::EnhancePhoto(gen_flat, out_dir);
    if (!er.ok) {
        std::printf("FAIL: EnhancePhoto error: %s\n", er.error.c_str());
        return 1;
    }
    std::printf("EnhancePhoto ok: rectified=%d out=%s\n", er.rectified ? 1 : 0, er.out_path.c_str());
    std::printf("ALL PASS\n");
    return 0;
}
