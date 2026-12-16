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

std::string RecPostprocessor::CtcDecode(const float *logits, int t_len, int c_len,
                                        const std::vector<std::string> &charset) {
    // P1 端到端口径（validate_onnx.py ctc_decode）：blank=0，字符 i → charset[i-1]；
    // i-1 >= charset.size()（即 6624=空格等）直接跳过，不插入占位符。
    std::string out;
    int prev = -1;
    for (int t = 0; t < t_len; ++t) {
        const float *row = logits + static_cast<size_t>(t) * c_len;
        int best = 0;
        for (int c = 1; c < c_len; ++c)
            if (row[c] > row[best]) best = c;
        if (best != prev && best != 0) {
            if (best - 1 < static_cast<int>(charset.size())) out += charset[best - 1];
            // else: 索引 6624=空格等，跳过
        }
        prev = best;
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
