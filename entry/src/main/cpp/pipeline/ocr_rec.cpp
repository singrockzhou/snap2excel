// ocr_rec.cpp —— rec/cls 预处理与 CTC 解码实现（见 ocr_rec.h）。
#include "ocr_rec.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace ocr {

void RecPostprocessor::Preprocess(const imgproc::Image &crop, std::vector<float> *out, int *rw) {
    const float ratio = static_cast<float>(kRecH) / crop.h;
    int content_w = std::max(16, static_cast<int>(std::ceil(crop.w * ratio)));
    content_w = std::min(content_w, kRecW); // 超宽文本行压缩到画布宽
    if (rw) *rw = content_w;
    out->assign(static_cast<size_t>(kRecH) * kRecW * 3, 0.0f);
    imgproc::Image resized = imgproc::ResizeBilinear(crop, content_w, kRecH);
    // 按行对齐写入 320 宽画布（等效 python xin[:, :, :, 0:rw] = r）；行内 NHWC 交错
    for (int y = 0; y < kRecH; ++y) {
        for (int x = 0; x < content_w; ++x) {
            const uint8_t *s = resized.data.data() + (static_cast<size_t>(y) * content_w + x) * 3;
            float *d = out->data() + (static_cast<size_t>(y) * kRecW + x) * 3;
            d[0] = (s[0] - 127.5f) / 127.5f;
            d[1] = (s[1] - 127.5f) / 127.5f;
            d[2] = (s[2] - 127.5f) / 127.5f;
        }
    }
}

namespace {
// P7：rec 空格类（use_space_char）在部分词间只以次高概率出现（argmax 是 blank）。
// 实测英文词间 blank 步的空格概率 0.1~0.5，词内 blank 基本为 0；
// 中文块里空格概率只在 中文/数字/标点 边界偶发（不应插空格）。
// 规则：blank 步空格概率 ≥ kSpaceProbMin 且前后最近非 blank 字符均为 ASCII
// （英文词界）→ 输出空格。
constexpr float kSpaceProbMin = 0.05f;
} // namespace

std::string RecPostprocessor::CtcDecode(const float *logits, int t_len, int c_len,
                                        const std::vector<std::string> &charset) {
    // CTC 口径：blank=0，字符 i → charset[i-1]（1..6623）；
    // i-1 == charset.size()（6624）为空格类（PaddleOCR use_space_char）。
    // P7 修复：此前空格类被跳过，英文单词全部粘连（"Iplaytheguitar"）。
    const int sp_idx = static_cast<int>(charset.size()) + 1;
    std::vector<int> best(static_cast<size_t>(std::max(t_len, 0)), 0);
    for (int t = 0; t < t_len; ++t) {
        const float *row = logits + static_cast<size_t>(t) * c_len;
        int b = 0;
        for (int c = 1; c < c_len; ++c)
            if (row[c] > row[b]) b = c;
        best[static_cast<size_t>(t)] = b;
    }
    auto AsciiChar = [&](int b) {
        if (b <= 0 || b - 1 >= static_cast<int>(charset.size())) return false;
        const std::string &ch = charset[static_cast<size_t>(b - 1)];
        return ch.size() == 1 && static_cast<unsigned char>(ch[0]) < 0x80;
    };
    std::string out;
    int prev = -1;      // 上一步 argmax（CTC 折叠用）
    int prev_char = 0;  // 上一个非 blank 字符（空格判定用，可跨多个 blank 步）
    for (int t = 0; t < t_len; ++t) {
        const int b = best[static_cast<size_t>(t)];
        if (b == 0) {
            // 词间空格（空格概率次高）：前后非 blank 字符均为 ASCII 才补空格
            if (sp_idx < c_len && c_len == static_cast<int>(charset.size()) + 2) {
                const float *row = logits + static_cast<size_t>(t) * c_len;
                if (row[sp_idx] >= kSpaceProbMin) {
                    int nxt = 0;
                    for (int u = t + 1; u < t_len; ++u)
                        if (best[static_cast<size_t>(u)] != 0) {
                            nxt = best[static_cast<size_t>(u)];
                            break;
                        }
                    if (AsciiChar(prev_char) && AsciiChar(nxt) && !out.empty() &&
                        out.back() != ' ')
                        out += ' ';
                }
            }
            prev = 0;
            continue;
        }
        if (b != prev) {
            const int idx = b - 1;
            if (idx < static_cast<int>(charset.size()))
                out += charset[static_cast<size_t>(idx)];
            else if (idx == static_cast<int>(charset.size()))
                out += ' ';
        }
        prev = b;
        prev_char = b;
    }
    return out;
}

void ClsJudge::Preprocess(const imgproc::Image &crop, std::vector<float> *out) {
    out->assign(static_cast<size_t>(kClsH) * kClsW * 3, 0.0f);
    imgproc::Image resized = imgproc::ResizeBilinear(crop, kClsW, kClsH);
    // cls 画布宽 = 内容宽，线性即可，保持 NHWC 交错
    for (size_t i = 0; i < resized.data.size(); ++i) {
        (*out)[i] = (resized.data[i] - 127.5f) / 127.5f;
    }
}

bool ClsJudge::NeedRotate180(const float *logits2) {
    return logits2[1] > logits2[0]; // 类别 1 = 180°（PaddleOCR cls 口径）
}

} // namespace ocr
