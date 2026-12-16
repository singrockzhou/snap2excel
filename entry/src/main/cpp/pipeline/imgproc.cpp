// imgproc.cpp —— 最小图像处理库实现（见 imgproc.h）。
#include "imgproc.h"

#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#define STBI_ONLY_BMP
#include "stb_image.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace imgproc {

namespace {

// 半像素中心 bilinear 单点采样（与 SampleBilinear 同口径）
float SampleAt(const uint8_t *img, int w, int h, int c, float sx, float sy) {
    const int stride = w * 3;
    const int x0 = static_cast<int>(std::floor(sx)), y0 = static_cast<int>(std::floor(sy));
    const float fx = sx - x0, fy = sy - y0;
    const int xa = std::max(0, std::min(x0, w - 1));
    const int xb = std::max(0, std::min(x0 + 1, w - 1));
    const int ya = std::max(0, std::min(y0, h - 1));
    const int yb = std::max(0, std::min(y0 + 1, h - 1));
    const uint8_t *p00 = img + ya * stride + xa * 3 + c;
    const uint8_t *p01 = img + ya * stride + xb * 3 + c;
    const uint8_t *p10 = img + yb * stride + xa * 3 + c;
    const uint8_t *p11 = img + yb * stride + xb * 3 + c;
    const float top = *p00 * (1 - fx) + *p01 * fx;
    const float bot = *p10 * (1 - fx) + *p11 * fx;
    return top * (1 - fy) + bot * fy;
}

Image Decode(const uint8_t *bytes, size_t len) {
    Image out;
    int w = 0, h = 0, n = 0;
    uint8_t *rgb = stbi_load_from_memory(bytes, static_cast<int>(len), &w, &h, &n, 3);
    if (!rgb) return out;
    out.w = w;
    out.h = h;
    out.data.resize(static_cast<size_t>(w) * h * 3);
    // RGB -> BGR
    const size_t npix = static_cast<size_t>(w) * h;
    for (size_t i = 0; i < npix; ++i) {
        out.data[i * 3 + 0] = rgb[i * 3 + 2];
        out.data[i * 3 + 1] = rgb[i * 3 + 1];
        out.data[i * 3 + 2] = rgb[i * 3 + 0];
    }
    stbi_image_free(rgb);
    return out;
}

} // namespace

Image LoadImageBGR(const std::string &path) {
    std::vector<char> bytes;
    if (!ReadFileBytes(path, &bytes) || bytes.empty()) return Image();
    return Decode(reinterpret_cast<const uint8_t *>(bytes.data()), bytes.size());
}

Image DecodeImageBGR(const uint8_t *bytes, size_t len) {
    return Decode(bytes, len);
}

float SampleBilinearBGR(const Image &src, float sx, float sy, int c) {
    if (!src.ok()) return 0.0f;
    return SampleAt(src.data.data(), src.w, src.h, c, sx, sy);
}

Image ResizeBilinear(const Image &src, int dw, int dh) {    Image out;
    if (!src.ok() || dw <= 0 || dh <= 0) return out;
    out.w = dw;
    out.h = dh;
    out.data.resize(static_cast<size_t>(dw) * dh * 3);
    const float xr = static_cast<float>(src.w) / dw, yr = static_cast<float>(src.h) / dh;
    for (int dy = 0; dy < dh; ++dy) {
        const float sy = (dy + 0.5f) * yr - 0.5f;
        for (int dx = 0; dx < dw; ++dx) {
            const float sx = (dx + 0.5f) * xr - 0.5f;
            uint8_t *dst = out.data.data() + (static_cast<size_t>(dy) * dw + dx) * 3;
            for (int c = 0; c < 3; ++c) {
                const float v = SampleAt(src.data.data(), src.w, src.h, c, sx, sy);
                dst[c] = static_cast<uint8_t>(std::max(0.f, std::min(255.f, v + 0.5f)));
            }
        }
    }
    return out;
}

Image CropRect(const Image &src, int x, int y, int w, int h) {
    Image out;
    if (!src.ok()) return out;
    // 钳制到图像边界（与 python 中 box 坐标 clip 等效）
    int x0 = std::max(0, std::min(x, src.w));
    int y0 = std::max(0, std::min(y, src.h));
    int x1 = std::max(0, std::min(x + w, src.w));
    int y1 = std::max(0, std::min(y + h, src.h));
    out.w = std::max(1, x1 - x0);
    out.h = std::max(1, y1 - y0);
    out.data.resize(static_cast<size_t>(out.w) * out.h * 3);
    for (int dy = 0; dy < out.h; ++dy) {
        const uint8_t *srow = src.data.data() + (static_cast<size_t>(y0 + dy) * src.w + x0) * 3;
        uint8_t *drow = out.data.data() + static_cast<size_t>(dy) * out.w * 3;
        std::memcpy(drow, srow, static_cast<size_t>(out.w) * 3);
    }
    return out;
}

Image Rotate90CCW(const Image &src) {
    Image out;
    if (!src.ok()) return out;
    out.w = src.h;
    out.h = src.w;
    out.data.resize(src.data.size());
    for (int y = 0; y < src.h; ++y) {
        for (int x = 0; x < src.w; ++x) {
            // 逆时针 90°：dst(row = src.w-1-x, col = y) = src(x, y)
            // （dst 是 src.w 行 × src.h 列；行索引由列坐标 x 决定）
            const uint8_t *s = src.data.data() + (static_cast<size_t>(y) * src.w + x) * 3;
            uint8_t *d = out.data.data() + (static_cast<size_t>(src.w - 1 - x) * out.w + y) * 3;
            d[0] = s[0];
            d[1] = s[1];
            d[2] = s[2];
        }
    }
    return out;
}

bool ReadFileBytes(const std::string &path, std::vector<char> *out) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    out->assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    return true;
}

bool ReadTextLines(const std::string &path, std::vector<std::string> *lines) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    std::string s;
    while (std::getline(f, s)) {
        while (!s.empty() && (s.back() == '\r' || s.back() == '\n')) s.pop_back();
        lines->push_back(s);
    }
    return true;
}

std::string JoinPath(const std::string &dir, const std::string &name) {
    if (dir.empty()) return name;
    return dir + (dir.back() == '/' || dir.back() == '\\' ? "" : "/") + name;
}

} // namespace imgproc
