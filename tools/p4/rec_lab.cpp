// rec_lab.cpp —— 单格 rec 预处理放大实验（P8.1 调试工具）
// 用法: rec_lab.exe <图片> <x0> <y0> <x1> <y1> [标签]
// 对给定矩形做多种放大/紧裁/锐化变体，分别跑 rec 并打印结果与平均置信度。
#include "pipeline/imgproc.h"
#include "pipeline/mslite_runner.h"
#include "pipeline/ocr_rec.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

using imgproc::Image;

namespace {

Image ToGray3(const Image &src) {
    Image out = src;
    for (size_t i = 0; i < out.data.size(); i += 3) {
        const uint8_t b = out.data[i], g = out.data[i + 1], r = out.data[i + 2];
        const uint8_t lum = static_cast<uint8_t>((r * 29 + g * 150 + b * 77) >> 8);
        out.data[i] = out.data[i + 1] = out.data[i + 2] = lum;
    }
    return out;
}

// 逐像素取三通道最小/最大（压 ClearType 彩边）
Image MinMax3(const Image &src, bool take_max) {
    Image out = src;
    for (size_t i = 0; i < out.data.size(); i += 3) {
        const uint8_t b = out.data[i], g = out.data[i + 1], r = out.data[i + 2];
        const uint8_t v = take_max ? std::max({b, g, r}) : std::min({b, g, r});
        out.data[i] = out.data[i + 1] = out.data[i + 2] = v;
    }
    return out;
}

Image Binarize(const Image &src, int thr) {
    Image out = src;
    for (size_t i = 0; i < out.data.size(); i += 3) {
        const uint8_t b = out.data[i], g = out.data[i + 1], r = out.data[i + 2];
        const int lum = (r * 29 + g * 150 + b * 77) >> 8;
        const uint8_t v = std::min(lum, 255) < thr ? 0 : 255;
        out.data[i] = out.data[i + 1] = out.data[i + 2] = v;
    }
    return out;
}

// 去网格线 + 紧裁墨迹（+margin）
Image TightCrop(const Image &src, int mv) {
    Image img = src;
    auto LumAt = [&](int x, int y) {
        const uint8_t *p = img.data.data() + (static_cast<size_t>(y) * img.w + x) * 3;
        return (p[0] * 29 + p[1] * 150 + p[2] * 77) >> 8;
    };
    for (int y = 0; y < img.h; ++y) {
        int dark = 0;
        for (int x = 0; x < img.w; ++x)
            if (LumAt(x, y) < 130) ++dark;
        if (dark * 5 >= img.w * 4)
            for (int x = 0; x < img.w; ++x) {
                uint8_t *p = img.data.data() + (static_cast<size_t>(y) * img.w + x) * 3;
                p[0] = p[1] = p[2] = 255;
            }
    }
    for (int x = 0; x < img.w; ++x) {
        int dark = 0;
        for (int y = 0; y < img.h; ++y)
            if (LumAt(x, y) < 130) ++dark;
        if (dark * 5 >= img.h * 4)
            for (int y = 0; y < img.h; ++y) {
                uint8_t *p = img.data.data() + (static_cast<size_t>(y) * img.w + x) * 3;
                p[0] = p[1] = p[2] = 255;
            }
    }
    int x0 = img.w, x1 = -1, y0 = img.h, y1 = -1;
    for (int y = 0; y < img.h; ++y)
        for (int x = 0; x < img.w; ++x)
            if (LumAt(x, y) < 150) {
                x0 = std::min(x0, x);
                x1 = std::max(x1, x);
                y0 = std::min(y0, y);
                y1 = std::max(y1, y);
            }
    if (x1 <= x0 || y1 <= y0) return img;
    x0 = std::max(0, x0 - mv);
    x1 = std::min(img.w - 1, x1 + mv);
    y0 = std::max(0, y0 - mv);
    y1 = std::min(img.h - 1, y1 + mv);
    Image out;
    out.w = x1 - x0 + 1;
    out.h = y1 - y0 + 1;
    out.data.resize(static_cast<size_t>(out.w) * out.h * 3);
    for (int y = 0; y < out.h; ++y)
        std::memcpy(out.data.data() + static_cast<size_t>(y) * out.w * 3,
                    img.data.data() + (static_cast<size_t>(y + y0) * img.w + x0) * 3,
                    static_cast<size_t>(out.w) * 3);
    return out;
}

Image Stretch(const Image &src) {
    std::vector<int> hist(256, 0);
    for (size_t i = 0; i < src.data.size(); i += 3) {
        const int lum = (src.data[i] * 29 + src.data[i + 1] * 150 + src.data[i + 2] * 77) >> 8;
        ++hist[static_cast<size_t>(lum)];
    }
    const int total = src.w * src.h;
    auto Pct = [&](float p) {
        int acc = 0;
        const int target = static_cast<int>(p * total);
        for (int v = 0; v < 256; ++v) {
            acc += hist[static_cast<size_t>(v)];
            if (acc >= target) return v;
        }
        return 255;
    };
    const int lo = Pct(0.02f), hi = std::max(lo + 1, Pct(0.85f));
    Image out = src;
    for (size_t i = 0; i < out.data.size(); ++i) {
        float v = 255.0f * (static_cast<float>(out.data[i]) - lo) / (hi - lo);
        out.data[i] = static_cast<uint8_t>(std::max(0.0f, std::min(255.0f, v)));
    }
    return out;
}

Image Sharpen(const Image &src) {
    Image out = src;
    for (int y = 1; y + 1 < src.h; ++y)
        for (int x = 1; x + 1 < src.w; ++x)
            for (int c = 0; c < 3; ++c) {
                const int idx = (y * src.w + x) * 3 + c;
                const int center = src.data[static_cast<size_t>(idx)];
                const int nb = src.data[static_cast<size_t>(idx - 3)] +
                               src.data[static_cast<size_t>(idx + 3)] +
                               src.data[static_cast<size_t>(idx - src.w * 3)] +
                               src.data[static_cast<size_t>(idx + src.w * 3)];
                out.data[static_cast<size_t>(idx)] =
                    static_cast<uint8_t>(std::max(0, std::min(255, 5 * center - nb)));
            }
    return out;
}

Image Pad(const Image &src, int pad) {
    Image out;
    out.w = src.w + 2 * pad;
    out.h = src.h + 2 * pad;
    out.data.assign(static_cast<size_t>(out.w) * out.h * 3, 255);
    for (int y = 0; y < src.h; ++y)
        std::memcpy(out.data.data() + (static_cast<size_t>(y + pad) * out.w + pad) * 3,
                    src.data.data() + static_cast<size_t>(y) * src.w * 3,
                    static_cast<size_t>(src.w) * 3);
    return out;
}

Image Resize(const Image &src, float k) {
    return imgproc::ResizeBilinear(src, static_cast<int>(std::lround(src.w * k)),
                                   static_cast<int>(std::lround(src.h * k)));
}

Image NearestResize(const Image &src, int dw, int dh) {
    Image out;
    out.w = dw;
    out.h = dh;
    out.data.resize(static_cast<size_t>(dw) * dh * 3);
    for (int y = 0; y < dh; ++y) {
        const int sy = std::min(src.h - 1, (y * src.h) / dh);
        for (int x = 0; x < dw; ++x) {
            const int sx = std::min(src.w - 1, (x * src.w) / dw);
            const uint8_t *s = src.data.data() + (static_cast<size_t>(sy) * src.w + sx) * 3;
            uint8_t *d = out.data.data() + (static_cast<size_t>(y) * dw + x) * 3;
            d[0] = s[0]; d[1] = s[1]; d[2] = s[2];
        }
    }
    return out;
}

// 通用可分离放大（仅用于 dw>=src.w 且 dh>=src.h）：kernel 以源像素为单位
template <typename Kernel>
Image UpscaleKernel(const Image &src, int dw, int dh, Kernel kernel, float support) {
    Image tmp;
    tmp.w = dw;
    tmp.h = src.h;
    tmp.data.resize(static_cast<size_t>(dw) * src.h * 3, 255);
    const float rx = static_cast<float>(src.w) / static_cast<float>(dw);
    std::vector<float> w(static_cast<size_t>(src.w));
    for (int x = 0; x < dw; ++x) {
        const float cx = (x + 0.5f) * rx - 0.5f;
        const int lo = std::max(0, static_cast<int>(std::floor(cx - support)));
        const int hi = std::min(src.w - 1, static_cast<int>(std::ceil(cx + support)));
        float wsum = 0;
        for (int sx = lo; sx <= hi; ++sx) {
            const float v = kernel(static_cast<float>(sx) - cx);
            w[static_cast<size_t>(sx)] = v;
            wsum += v;
        }
        if (wsum == 0) wsum = 1;
        for (int y = 0; y < src.h; ++y)
            for (int c = 0; c < 3; ++c) {
                float acc = 0;
                for (int sx = lo; sx <= hi; ++sx)
                    acc += w[static_cast<size_t>(sx)] * src.data[(static_cast<size_t>(y) * src.w + sx) * 3 + c];
                float v = acc / wsum;
                tmp.data[(static_cast<size_t>(y) * dw + x) * 3 + c] =
                    static_cast<uint8_t>(std::max(0.0f, std::min(255.0f, v + 0.5f)));
            }
    }
    Image out;
    out.w = dw;
    out.h = dh;
    out.data.resize(static_cast<size_t>(dw) * dh * 3, 255);
    const float ry = static_cast<float>(src.h) / static_cast<float>(dh);
    std::vector<float> wy(static_cast<size_t>(src.h));
    for (int y = 0; y < dh; ++y) {
        const float cy = (y + 0.5f) * ry - 0.5f;
        const int lo = std::max(0, static_cast<int>(std::floor(cy - support)));
        const int hi = std::min(src.h - 1, static_cast<int>(std::ceil(cy + support)));
        float wsum = 0;
        for (int sy = lo; sy <= hi; ++sy) {
            const float v = kernel(static_cast<float>(sy) - cy);
            wy[static_cast<size_t>(sy)] = v;
            wsum += v;
        }
        if (wsum == 0) wsum = 1;
        for (int x = 0; x < dw; ++x)
            for (int c = 0; c < 3; ++c) {
                float acc = 0;
                for (int sy = lo; sy <= hi; ++sy)
                    acc += wy[static_cast<size_t>(sy)] * tmp.data[(static_cast<size_t>(sy) * dw + x) * 3 + c];
                float v = acc / wsum;
                out.data[(static_cast<size_t>(y) * dw + x) * 3 + c] =
                    static_cast<uint8_t>(std::max(0.0f, std::min(255.0f, v + 0.5f)));
            }
    }
    return out;
}

float SincF(float x) {
    if (std::fabs(x) < 1e-6f) return 1.0f;
    const float px = 3.14159265f * x;
    return std::sin(px) / px;
}
float Lanczos3(float x) {
    x = std::fabs(x);
    if (x >= 3.0f) return 0.0f;
    return SincF(x) * SincF(x / 3.0f);
}
float CubicB(float x) {
    x = std::fabs(x);
    const float a = -0.5f;
    if (x <= 1.0f) return (a + 2) * x * x * x - (a + 3) * x * x + 1;
    if (x < 2.0f) return a * x * x * x - 5 * a * x * x + 8 * a * x - 4 * a;
    return 0.0f;
}
Image LanczosUp(const Image &src, float k) {
    return UpscaleKernel(src, static_cast<int>(std::lround(src.w * k)),
                         static_cast<int>(std::lround(src.h * k)), Lanczos3, 3.0f);
}
Image CubicUp(const Image &src, float k) {
    return UpscaleKernel(src, static_cast<int>(std::lround(src.w * k)),
                         static_cast<int>(std::lround(src.h * k)), CubicB, 2.0f);
}
// 直接重采样到 48 高（rw=round(w*48/h)），使 Preprocess ratio≈1 不再插值
Image Size48(const Image &src, int mode) {
    const int dh = 48;
    const int dw = static_cast<int>(std::lround(static_cast<double>(src.w) * dh / src.h));
    if (mode == 0) return NearestResize(src, dw, dh);
    if (mode == 1) return UpscaleKernel(src, dw, dh, CubicB, 2.0f);
    return UpscaleKernel(src, dw, dh, Lanczos3, 3.0f);
}

mslite::Model g_rec;
std::vector<std::string> g_charset;

void RunOne(const char *name, const Image &crop) {
    std::vector<float> in;
    int rw = 0;
    ocr::RecPostprocessor::Preprocess(crop, &in, &rw);
    std::vector<mslite::Model::OutputBuffer> outs;
    std::string err;
    if (!g_rec.Run({{0, in.data()}}, &outs, &err) || outs.empty()) {
        std::printf("%-22s RUN FAIL %s\n", name, err.c_str());
        return;
    }
    const mslite::TensorInfo &oi = outs[0].info;
    const int T = static_cast<int>(oi.shape[1]);
    const int C = static_cast<int>(oi.shape[2]);
    const float *logits = reinterpret_cast<const float *>(outs[0].bytes.data());
    std::string txt = ocr::RecPostprocessor::CtcDecode(logits, T, C, g_charset);
    // 平均置信度
    float sum = 0;
    int cnt = 0;
    int prev = -1;
    for (int t = 0; t < T; ++t) {
        const float *row = logits + static_cast<size_t>(t) * C;
        int b = 0;
        for (int c = 1; c < C; ++c)
            if (row[c] > row[b]) b = c;
        if (b != 0 && b != prev) {
            sum += row[b];
            ++cnt;
        }
        prev = b;
    }
    const float conf = cnt > 0 ? sum / cnt : 0;
    std::printf("%-22s crop=%dx%d rw=%d conf=%.3f | %s\n", name, crop.w, crop.h, rw, conf,
                txt.c_str());
}

} // namespace

int main(int argc, char **argv) {
    if (argc < 6) {
        std::printf("usage: rec_lab <img> <x0> <y0> <x1> <y1> [tag]\n");
        return 1;
    }
    const std::string dir = "E:/s2e_p4";
    if (!mslite::LoadRuntime(imgproc::JoinPath(dir, "libmindspore-lite.dll").c_str())) {
        std::printf("LoadRuntime fail\n");
        return 2;
    }
    if (!imgproc::ReadTextLines(imgproc::JoinPath(dir, "ppocr_keys_v1.txt"), &g_charset) ||
        g_charset.empty()) {
        std::printf("charset fail\n");
        return 2;
    }
    mslite::MSContextHandle ctx = mslite::CreateContext(4);
    std::string err;
    if (!g_rec.BuildFromFile(imgproc::JoinPath(dir, "rec_s.ms"), ctx, &err)) {
        std::printf("build fail: %s\n", err.c_str());
        return 2;
    }
    const Image img = imgproc::LoadImageBGR(argv[1]);
    if (!img.ok()) {
        std::printf("load img fail\n");
        return 2;
    }
    const int x0 = std::atoi(argv[2]), y0 = std::atoi(argv[3]);
    const int x1 = std::atoi(argv[4]), y1 = std::atoi(argv[5]);
    const char *tag = argc > 6 ? argv[6] : "";
    std::printf("=== %s [%d,%d,%d,%d] %dx%d ===\n", tag, x0, y0, x1, y1, x1 - x0, y1 - y0);
    const Image crop = imgproc::CropRect(img, x0, y0, x1 - x0, y1 - y0);
    if (argc > 7 && std::string(argv[7]) == "chars") {
        // 字符切分实验：去线紧裁后按垂直投影切字符，单字/双字分别识别
        const Image tc = TightCrop(crop, 0);
        auto LumPx = [&](int x, int y) {
            const uint8_t *p = tc.data.data() + (static_cast<size_t>(y) * tc.w + x) * 3;
            return (p[0] * 29 + p[1] * 150 + p[2] * 77) >> 8;
        };
        std::vector<int> col_dark(static_cast<size_t>(tc.w), 0);
        for (int x = 0; x < tc.w; ++x) {
            int d = 0;
            for (int y = 0; y < tc.h; ++y)
                if (LumPx(x, y) < 150) ++d;
            col_dark[static_cast<size_t>(x)] = d;
        }
        std::printf("tight %dx%d coldark:", tc.w, tc.h);
        for (int x = 0; x < tc.w; ++x) std::printf("%d", col_dark[static_cast<size_t>(x)] > 0 ? 1 : 0);
        std::printf("\n");
        std::vector<std::pair<int, int>> cs;
        int st = -1;
        for (int x = 0; x < tc.w; ++x) {
            const bool dark = col_dark[static_cast<size_t>(x)] > 0;
            if (dark && st < 0) st = x;
            if (!dark && st >= 0) {
                cs.push_back({st, x});
                st = -1;
            }
        }
        if (st >= 0) cs.push_back({st, tc.w});
        std::printf("char segs (%zu):", cs.size());
        for (auto &sg : cs) std::printf(" [%d..%d]", sg.first, sg.second);
        std::printf("\n");
        char nm[32];
        for (size_t i = 0; i < cs.size(); ++i)
            for (size_t j = i; j < cs.size() && j < i + 2; ++j) {
                const int sx0 = std::max(0, cs[i].first - 1);
                const int sx1 = std::min(tc.w, cs[j].second + 1);
                const Image sub = imgproc::CropRect(tc, sx0, 0, sx1 - sx0, tc.h);
                std::snprintf(nm, sizeof(nm), "c%zu-%zu", i, j);
                RunOne(nm, sub);
                std::string nm2 = std::string(nm) + "_l3g";
                const Image g = ToGray3(sub);
                RunOne(nm2.c_str(), Size48(g, 2));
                std::string nm3 = std::string(nm) + "_l3";
                RunOne(nm3.c_str(), Size48(sub, 2));
            }
        std::fflush(stdout);
        std::_Exit(0);
    }

    if (argc > 7 && std::string(argv[7]) == "extra") {
        char nm[40];
        const Image gray = ToGray3(crop);
        auto GrayF = [](const Image &src, float wr, float wg, float wb) {
            Image out = src;
            for (size_t i = 0; i < out.data.size(); i += 3) {
                const float b = out.data[i], g = out.data[i + 1], r = out.data[i + 2];
                const float v = wr * r + wg * g + wb * b;
                const uint8_t u = static_cast<uint8_t>(std::max(0.0f, std::min(255.0f, v + 0.5f)));
                out.data[i] = out.data[i + 1] = out.data[i + 2] = u;
            }
            return out;
        };
        const Image g2 = GrayF(crop, 0.33f, 0.34f, 0.33f);   // 平均
        const Image g3 = GrayF(crop, 0.5f, 0.0f, 0.5f);      // (R+B)/2 抵消彩边
        const Image g4 = GrayF(crop, 0.25f, 0.5f, 0.25f);
        for (int i = 1; i <= 6; ++i) {
            const float k = 1.0f + 0.1f * static_cast<float>(i);
            std::snprintf(nm, sizeof(nm), "gray_%.1f", k);
            RunOne(nm, Resize(gray, k));
            std::snprintf(nm, sizeof(nm), "avg_%.1f", k);
            RunOne(nm, Resize(g2, k));
            std::snprintf(nm, sizeof(nm), "rb_%.1f", k);
            RunOne(nm, Resize(g3, k));
            std::snprintf(nm, sizeof(nm), "g4_%.1f", k);
            RunOne(nm, Resize(g4, k));
        }
        // 对比度 / gamma / 反相
        auto Contrast = [](const Image &src, float f) {
            Image out = src;
            for (size_t i = 0; i < out.data.size(); ++i) {
                float v = f * (static_cast<float>(out.data[i]) - 128.0f) + 128.0f;
                out.data[i] = static_cast<uint8_t>(std::max(0.0f, std::min(255.0f, v)));
            }
            return out;
        };
        auto Gamma = [](const Image &src, float ga) {
            Image out = src;
            for (size_t i = 0; i < out.data.size(); ++i) {
                float v = 255.0f * std::pow(static_cast<float>(out.data[i]) / 255.0f, ga);
                out.data[i] = static_cast<uint8_t>(std::max(0.0f, std::min(255.0f, v)));
            }
            return out;
        };
        for (float f : {1.3f, 1.6f, 2.0f, 2.5f}) {
            std::snprintf(nm, sizeof(nm), "contrast_%.1f", f);
            RunOne(nm, Contrast(crop, f));
            std::snprintf(nm, sizeof(nm), "contrast_%.1f_l3", f);
            RunOne(nm, Size48(Contrast(crop, f), 2));
        }
        for (float ga : {0.5f, 0.7f, 1.4f, 1.8f}) {
            std::snprintf(nm, sizeof(nm), "gamma_%.1f", ga);
            RunOne(nm, Gamma(crop, ga));
            std::snprintf(nm, sizeof(nm), "gamma_%.1f_l3", ga);
            RunOne(nm, Size48(Gamma(crop, ga), 2));
        }
        // 反相
        {
            Image inv = gray;
            for (auto &v : inv.data) v = static_cast<uint8_t>(255 - v);
            RunOne("inverse_gray", inv);
        }
        std::fflush(stdout);
        std::_Exit(0);
    }

    if (argc > 7 && std::string(argv[7]) == "combo") {
        char nm[40];
        const Image gray = ToGray3(crop);
        auto Contrast = [](const Image &src, float f) {
            Image out = src;
            for (size_t i = 0; i < out.data.size(); ++i) {
                float v = f * (static_cast<float>(out.data[i]) - 128.0f) + 128.0f;
                out.data[i] = static_cast<uint8_t>(std::max(0.0f, std::min(255.0f, v)));
            }
            return out;
        };
        for (float f : {1.3f, 1.6f, 2.0f}) {
            std::snprintf(nm, sizeof(nm), "gray_c%.1f", f);
            RunOne(nm, Contrast(gray, f));
            std::snprintf(nm, sizeof(nm), "l3_c%.1f", f);
            RunOne(nm, Contrast(LanczosUp(crop, 3.0f), f));
            std::snprintf(nm, sizeof(nm), "l3g_c%.1f", f);
            RunOne(nm, Contrast(LanczosUp(gray, 3.0f), f));
            std::snprintf(nm, sizeof(nm), "s48l_c%.1f", f);
            RunOne(nm, Contrast(Size48(crop, 2), f));
            std::snprintf(nm, sizeof(nm), "s48lg_c%.1f", f);
            RunOne(nm, Contrast(Size48(gray, 2), f));
            std::snprintf(nm, sizeof(nm), "max3_c%.1f", f);
            RunOne(nm, Contrast(Resize(MinMax3(crop, true), 2.0f), f));
            std::snprintf(nm, sizeof(nm), "min3_c%.1f", f);
            RunOne(nm, Contrast(Resize(MinMax3(crop, false), 2.0f), f));
            std::snprintf(nm, sizeof(nm), "cubic2_c%.1f", f);
            RunOne(nm, Contrast(CubicUp(crop, 2.0f), f));
            std::snprintf(nm, sizeof(nm), "bilin13_c%.1f", f);
            RunOne(nm, Contrast(Resize(crop, 1.3f), f));
            std::snprintf(nm, sizeof(nm), "bilin14_c%.1f", f);
            RunOne(nm, Contrast(Resize(crop, 1.4f), f));
            std::snprintf(nm, sizeof(nm), "s48l_g%.1f", f);
            RunOne(nm, Resize(gray, 1.0f + 0.1f * (f * 10 - 13)));
        }
        std::fflush(stdout);
        std::_Exit(0);
    }

    if (argc > 7 && std::string(argv[7]) == "grid") {
        char nm[48];
        const Image gray = ToGray3(crop);
        const Image mn = MinMax3(crop, false);
        const Image mx = MinMax3(crop, true);
        auto Contrast = [](const Image &src, float f) {
            Image out = src;
            for (size_t i = 0; i < out.data.size(); ++i) {
                float v = f * (static_cast<float>(out.data[i]) - 128.0f) + 128.0f;
                out.data[i] = static_cast<uint8_t>(std::max(0.0f, std::min(255.0f, v)));
            }
            return out;
        };
        const char *mnames[4] = {"col", "gry", "min3", "max3"};
        const Image *ms[4] = {&crop, &gray, &mn, &mx};
        const char *snames[5] = {"1.0", "1.3", "1.5", "2.0", "l3"};
        const float cfs[3] = {1.0f, 1.6f, 2.0f};
        for (int mi = 0; mi < 4; ++mi)
            for (int si = 0; si < 5; ++si)
                for (int ci = 0; ci < 3; ++ci) {
                    Image im;
                    if (si == 0) im = *ms[mi];
                    else if (si == 4) im = LanczosUp(*ms[mi], 3.0f);
                    else im = Resize(*ms[mi], si == 1 ? 1.3f : si == 2 ? 1.5f : 2.0f);
                    if (ci > 0) im = Contrast(im, cfs[ci]);
                    std::snprintf(nm, sizeof(nm), "%s|%s|%.1f", mnames[mi], snames[si], cfs[ci]);
                    RunOne(nm, im);
                }
        std::fflush(stdout);
        std::_Exit(0);
    }

    if (argc > 7 && std::string(argv[7]) == "kscan") {
        char nm[48];
        const Image mx = MinMax3(crop, true);
        const Image mn = MinMax3(crop, false);
        const Image gray = ToGray3(crop);
        for (int i = 0; i <= 20; ++i) {
            const float k = 1.0f + 0.05f * static_cast<float>(i);
            std::snprintf(nm, sizeof(nm), "mx_%.2f", k);
            RunOne(nm, Resize(mx, k));
            std::snprintf(nm, sizeof(nm), "mn_%.2f", k);
            RunOne(nm, Resize(mn, k));
            std::snprintf(nm, sizeof(nm), "gy_%.2f", k);
            RunOne(nm, Resize(gray, k));
        }
        std::fflush(stdout);
        std::_Exit(0);
    }

    if (argc > 7 && std::string(argv[7]) == "tune") {
        char nm[48];
        const Image mx = Resize(MinMax3(crop, true), 1.3f);
        auto Adj = [](const Image &src, float f, float b) {
            Image out = src;
            for (size_t i = 0; i < out.data.size(); ++i) {
                float v = f * (static_cast<float>(out.data[i]) - 128.0f) + 128.0f + b;
                out.data[i] = static_cast<uint8_t>(std::max(0.0f, std::min(255.0f, v)));
            }
            return out;
        };
        for (float f : {1.0f, 1.05f, 1.1f, 1.15f, 1.2f, 1.25f, 1.3f, 1.4f, 1.5f})
            for (float b : {0.0f, -12.0f, 12.0f}) {
                std::snprintf(nm, sizeof(nm), "f%.2f_b%.0f", f, b);
                RunOne(nm, Adj(mx, f, b));
            }
        std::fflush(stdout);
        std::_Exit(0);
    }
    if (argc > 7 && std::string(argv[7]) == "scan") {
        // 缩放因子扫描 + 单通道扫描
        char nm[32];
        for (int i = 0; i <= 16; ++i) {
            const float k = 1.0f + 0.1f * static_cast<float>(i);
            std::snprintf(nm, sizeof(nm), "bilin_%.1f", k);
            RunOne(nm, Resize(crop, k));
        }
        for (int c = 0; c < 3; ++c) {
            Image ch = crop;
            for (size_t i = 0; i < ch.data.size(); i += 3) {
                const uint8_t v = ch.data[i + static_cast<size_t>(c)];
                ch.data[i] = ch.data[i + 1] = ch.data[i + 2] = v;
            }
            std::snprintf(nm, sizeof(nm), "chan_%c", "BGR"[c]);
            RunOne(nm, ch);
            std::snprintf(nm, sizeof(nm), "chan_%c_l3", "BGR"[c]);
            RunOne(nm, Size48(ch, 2));
        }
        std::fflush(stdout);
        std::_Exit(0);
    }
    RunOne("base", crop);
    RunOne("up1.5", Resize(crop, 1.5f));
    RunOne("up2", Resize(crop, 2.0f));
    RunOne("up3", Resize(crop, 3.0f));
    RunOne("up4", Resize(crop, 4.0f));
    const Image tight = TightCrop(crop, 1);
    RunOne("tight", tight);
    RunOne("tight_up1.5", Resize(tight, 1.5f));
    RunOne("tight_up2", Resize(tight, 2.0f));
    RunOne("tight_up3", Resize(tight, 3.0f));
    RunOne("stretch", Stretch(crop));
    RunOne("stretch_up2", Resize(Stretch(crop), 2.0f));
    RunOne("stretch_up3", Resize(Stretch(crop), 3.0f));
    RunOne("sharpen_up2", Sharpen(Resize(crop, 2.0f)));
    RunOne("sharpen_up3", Sharpen(Resize(crop, 3.0f)));
    RunOne("tight_stretch_up2", Resize(Stretch(tight), 2.0f));
    RunOne("tight_stretch_up3", Resize(Stretch(tight), 3.0f));
    RunOne("tight_sharpen_up2", Sharpen(Resize(tight, 2.0f)));
    RunOne("tight_sharpen_up3", Sharpen(Resize(tight, 3.0f)));
    RunOne("pad4_tight_up2", Pad(Resize(tight, 2.0f), 4));
    RunOne("pad8_tight_up3", Pad(Resize(tight, 3.0f), 8));
    const Image gray = ToGray3(crop);
    RunOne("gray", gray);
    RunOne("gray_up1.5", Resize(gray, 1.5f));
    RunOne("gray_up2", Resize(gray, 2.0f));
    RunOne("gray_up3", Resize(gray, 3.0f));
    RunOne("gray_stretch_up2", Resize(Stretch(gray), 2.0f));
    RunOne("gray_stretch_up3", Resize(Stretch(gray), 3.0f));
    RunOne("gray_sharpen_up2", Sharpen(Resize(gray, 2.0f)));
    RunOne("gray_sharpen_up3", Sharpen(Resize(gray, 3.0f)));
    RunOne("gray_tight_up2", Resize(TightCrop(gray, 1), 2.0f));
    RunOne("gray_tight_up3", Resize(TightCrop(gray, 1), 3.0f));
    RunOne("gray_tight_stretch_up2", Resize(Stretch(TightCrop(gray, 1)), 2.0f));
    RunOne("gray_tight_stretch_up3", Resize(Stretch(TightCrop(gray, 1)), 3.0f));
    RunOne("gray_bin140_up2", Resize(Binarize(gray, 140), 2.0f));
    RunOne("gray_bin180_up2", Resize(Binarize(gray, 180), 2.0f));
    RunOne("min3_up2", Resize(MinMax3(crop, false), 2.0f));
    RunOne("min3_up3", Resize(MinMax3(crop, false), 3.0f));
    RunOne("min3_stretch_up2", Resize(Stretch(MinMax3(crop, false)), 2.0f));
    RunOne("max3_up2", Resize(MinMax3(crop, true), 2.0f));
    RunOne("max3_stretch_up2", Resize(Stretch(MinMax3(crop, true)), 2.0f));
    // 高质量放大 / 直接 48 高重采样（减少 bilinear 两次缩放模糊）
    RunOne("near_up2", NearestResize(crop, crop.w * 2, crop.h * 2));
    RunOne("near_up3", NearestResize(crop, crop.w * 3, crop.h * 3));
    RunOne("near_up4", NearestResize(crop, crop.w * 4, crop.h * 4));
    RunOne("cubic_up2", CubicUp(crop, 2.0f));
    RunOne("cubic_up3", CubicUp(crop, 3.0f));
    RunOne("lanczos_up2", LanczosUp(crop, 2.0f));
    RunOne("lanczos_up3", LanczosUp(crop, 3.0f));
    RunOne("lanczos_up4", LanczosUp(crop, 4.0f));
    RunOne("size48_near", Size48(crop, 0));
    RunOne("size48_cubic", Size48(crop, 1));
    RunOne("size48_lanczos", Size48(crop, 2));
    RunOne("size48_cubic_gray", Size48(gray, 1));
    RunOne("size48_lanczos_gray", Size48(gray, 2));
    RunOne("size48_near_gray", Size48(gray, 0));
    RunOne("lanczos_up2_gray", LanczosUp(gray, 2.0f));
    RunOne("lanczos_up3_gray", LanczosUp(gray, 3.0f));
    RunOne("cubic_up2_gray", CubicUp(gray, 2.0f));
    // 先 Lanczos 放大 4 倍再交给 Preprocess（内部 bilinear 缩到 48 高）
    RunOne("lanczos_up4_gray", LanczosUp(gray, 4.0f));
    std::fflush(stdout);
    std::_Exit(0);
}
