// pipeline.cpp —— 表格识别流水线总控实现（见 pipeline.h）。
#include "pipeline.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <cstdlib>

#include "imgproc.h"
#include "doc_layout.h"
#include "ocr_det.h"
#include "ocr_rec.h"

namespace pipeline {

using imgproc::Image;
using imgproc::JoinPath;

namespace {

// ---- rec 单段推理（带字位置，P6.1）：返回字符序列 + 各字时间步中心 ----
// 用于分段拼接按字符在行内的 x 位置去重（同一字只取一次，取离裁切边缘更远的读数）。
struct RecPosChar {
    std::string ch;
    float t; // 时间步中心（0..t_len-1）
};

/** rec 输入预处理（P8 实验）：按环境变量 S2E_REC_PREP 选择模式（默认 0=关闭）
 *  bit0: 背景归一（亮底黑字→白底黑字拉伸；暗底亮字→反相拉伸）
 *  bit1: 四周补白边（pad = max(2, h/6)）
 */
Image PrepRecCrop(const Image &crop, int mode_override = -1) {
    int mode = mode_override;
    if (mode < 0) {
        const char *e = std::getenv("S2E_REC_PREP");
        mode = e ? std::atoi(e) : 0;
    }
    if (mode == 0 || !crop.ok()) return crop;
    Image img = crop;
    if (mode & 1) {
        // 亮度直方图
        std::vector<int> hist(256, 0);
        for (size_t i = 0; i < img.data.size(); i += 3) {
            const int lum = (img.data[i] * 29 + img.data[i + 1] * 150 + img.data[i + 2] * 77) >> 8;
            ++hist[static_cast<size_t>(lum)];
        }
        const int total = img.w * img.h;
        auto Pct = [&](float p) {
            int acc = 0;
            const int target = static_cast<int>(p * total);
            for (int v = 0; v < 256; ++v) {
                acc += hist[static_cast<size_t>(v)];
                if (acc >= target) return v;
            }
            return 255;
        };
        const int p2 = Pct(0.02f), p10 = Pct(0.10f), p50 = Pct(0.50f), p85 = Pct(0.85f),
                  p98 = Pct(0.98f);
        if (p50 < 195 && p98 > 215) {
            // 暗底亮字 → 反相拉伸：背景(p50)→255，亮字→0
            const float den = std::max(1.0f, 255.0f - static_cast<float>(p50));
            for (size_t i = 0; i < img.data.size(); ++i) {
                float v = 255.0f * (255.0f - static_cast<float>(img.data[i])) / den;
                img.data[i] = static_cast<uint8_t>(std::max(0.0f, std::min(255.0f, v)));
            }
        } else {
            // 亮底黑字 → 拉伸：墨色(p10)→0，背景(p85)→255
            const float lo = static_cast<float>(p2);
            const float hi = std::max(lo + 1.0f, static_cast<float>(p85));
            for (size_t i = 0; i < img.data.size(); ++i) {
                float v = 255.0f * (static_cast<float>(img.data[i]) - lo) / (hi - lo);
                img.data[i] = static_cast<uint8_t>(std::max(0.0f, std::min(255.0f, v)));
            }
        }
    }
    if (mode & 4) {
        // 去表格网格线：整行/整列几乎全暗（≥80% 像素）视为网格线，涂白
        auto LumAt = [&](int x, int y) {
            const uint8_t *p = img.data.data() + (static_cast<size_t>(y) * img.w + x) * 3;
            return (p[0] * 29 + p[1] * 150 + p[2] * 77) >> 8;
        };
        for (int y = 0; y < img.h; ++y) {
            int dark = 0;
            for (int x = 0; x < img.w; ++x)
                if (LumAt(x, y) < 130) ++dark;
            if (dark * 5 >= img.w * 4) {
                for (int x = 0; x < img.w; ++x) {
                    uint8_t *p = img.data.data() + (static_cast<size_t>(y) * img.w + x) * 3;
                    p[0] = p[1] = p[2] = 255;
                }
            }
        }
        for (int x = 0; x < img.w; ++x) {
            int dark = 0;
            for (int y = 0; y < img.h; ++y)
                if (LumAt(x, y) < 130) ++dark;
            if (dark * 5 >= img.h * 4) {
                for (int y = 0; y < img.h; ++y) {
                    uint8_t *p = img.data.data() + (static_cast<size_t>(y) * img.w + x) * 3;
                    p[0] = p[1] = p[2] = 255;
                }
            }
        }
    }
    if (mode & 16) {
        // 去网格线后按墨迹外接框紧裁（+1px 边距）：让小字占满 48 高画布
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
                    x0 = std::min(x0, x); x1 = std::max(x1, x);
                    y0 = std::min(y0, y); y1 = std::max(y1, y);
                }
        if (x1 > x0 && y1 > y0) {
            const char *me = std::getenv("S2E_REC_MARGIN");
            const int mv = me ? std::atoi(me) : 1;
            const int mx = std::max(0, mv), my = std::max(0, mv);
            x0 = std::max(0, x0 - mx); x1 = std::min(img.w - 1, x1 + mx);
            y0 = std::max(0, y0 - my); y1 = std::min(img.h - 1, y1 + my);
            Image out;
            out.w = x1 - x0 + 1;
            out.h = y1 - y0 + 1;
            out.data.resize(static_cast<size_t>(out.w) * out.h * 3);
            for (int y = 0; y < out.h; ++y)
                std::memcpy(out.data.data() + static_cast<size_t>(y) * out.w * 3,
                            img.data.data() + (static_cast<size_t>(y + y0) * img.w + x0) * 3,
                            static_cast<size_t>(out.w) * 3);
            img = std::move(out);
        }
    }
    if (mode & 32) {
        img = imgproc::ResizeBilinear(img, img.w * 2, img.h * 2);
    }
    if (mode & 64) {
        img = imgproc::ResizeBilinear(img, img.w * 3, img.h * 3);
    }
    if (mode & 8) {
        // 3x3 锐化（unsharp：中心 5，四邻 -1）
        Image out = img;
        for (int y = 1; y + 1 < img.h; ++y) {
            for (int x = 1; x + 1 < img.w; ++x) {
                for (int c = 0; c < 3; ++c) {
                    const int idx = (y * img.w + x) * 3 + c;
                    const int center = img.data[static_cast<size_t>(idx)];
                    const int nb = img.data[static_cast<size_t>(idx - 3)] +
                                   img.data[static_cast<size_t>(idx + 3)] +
                                   img.data[static_cast<size_t>(idx - img.w * 3)] +
                                   img.data[static_cast<size_t>(idx + img.w * 3)];
                    const int v = 5 * center - nb;
                    out.data[static_cast<size_t>(idx)] =
                        static_cast<uint8_t>(std::max(0, std::min(255, v)));
                }
            }
        }
        img = std::move(out);
    }
    if (mode & 2) {
        const int pad = std::max(2, img.h / 6);
        Image out;
        out.w = img.w + 2 * pad;
        out.h = img.h + 2 * pad;
        out.data.assign(static_cast<size_t>(out.w) * out.h * 3, 255);
        for (int y = 0; y < img.h; ++y)
            std::memcpy(out.data.data() + (static_cast<size_t>(y + pad) * out.w + pad) * 3,
                        img.data.data() + static_cast<size_t>(y) * img.w * 3,
                        static_cast<size_t>(img.w) * 3);
        img = std::move(out);
    }
    return img;
}

bool RecOncePos(mslite::Model &rec, const Image &crop, const std::vector<std::string> &charset,
                std::vector<RecPosChar> *chars, int *rw, int *t_len, std::string *err,
                int prep_mode = -1, float *conf = nullptr) {
    const Image prepped = PrepRecCrop(crop, prep_mode);
    std::vector<float> in;
    int rw_local = 0;
    ocr::RecPostprocessor::Preprocess(prepped, &in, &rw_local);
    std::vector<mslite::Model::OutputBuffer> outs;
    if (!rec.Run({{0, in.data()}}, &outs, err) || outs.empty()) return false;
    const mslite::TensorInfo &oi = outs[0].info;
    if (oi.shape.size() != 3 || oi.shape[1] <= 0 || oi.shape[2] <= 0) {
        if (err) *err = "rec 输出 shape 异常: " + mslite::ShapeToString(oi);
        return false;
    }
    const int T = static_cast<int>(oi.shape[1]);
    const int C = static_cast<int>(oi.shape[2]);
    const float *logits = reinterpret_cast<const float *>(outs[0].bytes.data());
    chars->clear();
    // 先算每步 argmax，供 blank 步向前看下一个非 blank 字符（判定英文词界）
    std::vector<int> best(static_cast<size_t>(T), 0);
    for (int t = 0; t < T; ++t) {
        const float *row = logits + static_cast<size_t>(t) * C;
        int b = 0;
        for (int c = 1; c < C; ++c)
            if (row[c] > row[b]) b = c;
        best[static_cast<size_t>(t)] = b;
    }
    const int sp_idx = static_cast<int>(charset.size()) + 1;
    auto AsciiChar = [&](int b) {
        if (b <= 0 || b - 1 >= static_cast<int>(charset.size())) return false;
        const std::string &ch = charset[static_cast<size_t>(b - 1)];
        return ch.size() == 1 && static_cast<unsigned char>(ch[0]) < 0x80;
    };
    int prev = -1;      // 上一步 argmax（CTC 折叠）
    int prev_char = 0;  // 上一个非 blank 字符（可跨多个 blank 步）
    float prob_sum = 0.0f;
    int prob_cnt = 0;
    for (int t = 0; t < T; ++t) {
        const int b = best[static_cast<size_t>(t)];
        const float *row = logits + static_cast<size_t>(t) * C;
        if (b == 0) {
            // P7：词间空格类未取 argmax（blank 次高）时，按空格概率补空格
            if (sp_idx < C && C == static_cast<int>(charset.size()) + 2 &&
                row[sp_idx] >= 0.05f) {
                int nxt = 0;
                for (int u = t + 1; u < T; ++u)
                    if (best[static_cast<size_t>(u)] != 0) {
                        nxt = best[static_cast<size_t>(u)];
                        break;
                    }
                if (AsciiChar(prev_char) && AsciiChar(nxt) &&
                    (chars->empty() || chars->back().ch != " ")) {
                    RecPosChar rc;
                    rc.ch = " ";
                    rc.t = static_cast<float>(t) + 0.5f;
                    chars->push_back(std::move(rc));
                    prob_sum += row[sp_idx];
                    ++prob_cnt;
                }
            }
            prev = 0;
            continue;
        }
        if (b != prev) {
            const int idx = b - 1;
            if (idx < static_cast<int>(charset.size())) {
                RecPosChar rc;
                rc.ch = charset[static_cast<size_t>(idx)];
                rc.t = static_cast<float>(t) + 0.5f;
                chars->push_back(std::move(rc));
                prob_sum += row[b];
                ++prob_cnt;
            } else if (idx == static_cast<int>(charset.size())) {
                // 空格类（use_space_char）：保留位置，供英文词间距与分段拼接
                RecPosChar rc;
                rc.ch = " ";
                rc.t = static_cast<float>(t) + 0.5f;
                chars->push_back(std::move(rc));
                prob_sum += row[b];
                ++prob_cnt;
            }
        }
        prev = b;
        prev_char = b;
    }
    if (rw) *rw = rw_local;
    if (t_len) *t_len = T;
    if (conf) *conf = prob_cnt > 0 ? prob_sum / static_cast<float>(prob_cnt) : 0.0f;
    return true;
}

/** 垂直投影谷底：[lo, hi] 内暗像素计数最少的列（字符间隙处投影低）。
 *  用于把 rec 分段切分点落在字符间隙，避免切坏字符。
 *  P6.1：并列取离 target 最近者；最小暗列仍 > 行高/8（窗口内无干净间隙，
 *  避免切进字符内部笔画间隙）时回退 target 不强行切。 */
int FindValleyX(const Image &crop, int lo, int hi, int target) {
    lo = std::max(0, lo);
    hi = std::min(crop.w - 1, hi);
    if (lo > hi) return target;
    int best_x = target, best_cnt = INT_MAX;
    for (int x = lo; x <= hi; ++x) {
        int cnt = 0;
        for (int y = 0; y < crop.h; ++y) {
            const uint8_t *p = crop.data.data() + (static_cast<size_t>(y) * crop.w + x) * 3;
            const int gray = (p[0] + p[1] + p[2]) / 3;
            if (gray < 150) ++cnt;
        }
        if (cnt < best_cnt ||
            (cnt == best_cnt && std::abs(x - target) < std::abs(best_x - target))) {
            best_cnt = cnt;
            best_x = x;
        }
    }
    if (best_cnt > std::max(3, crop.h / 4)) return target;
    return best_x;
}
// P8：财报/表格词表纠错（定义见文件后部）
std::string CorrectLabelText(const std::string &text);
int LexiconDistance(const std::string &text);
// P8：数值文本规范化（定义见文件后部）
bool ParseNumericText(const std::string &in, std::string *canonical, std::string *plain);

// ---- P8.1：小字数值格候选预处理（放大 + 去 ClearType 彩边）----
// 10px 级别小字的数字（3/8、6/5）易受子像素彩边和 48 高画布采样相位影响：
// 同一格在不同预处理下误识位置互补，做三候选逐位投票可纠正。
Image ToGrayImg(const Image &src) {
    Image out = src;
    for (size_t i = 0; i + 2 < out.data.size(); i += 3) {
        const uint8_t b = out.data[i], g = out.data[i + 1], r = out.data[i + 2];
        const uint8_t lum = static_cast<uint8_t>((r * 29 + g * 150 + b * 77) >> 8);
        out.data[i] = out.data[i + 1] = out.data[i + 2] = lum;
    }
    return out;
}
Image ToMax3Img(const Image &src) {
    Image out = src;
    for (size_t i = 0; i + 2 < out.data.size(); i += 3) {
        const uint8_t b = out.data[i], g = out.data[i + 1], r = out.data[i + 2];
        const uint8_t v = std::max(b, std::max(g, r));
        out.data[i] = out.data[i + 1] = out.data[i + 2] = v;
    }
    return out;
}
Image Scale13(const Image &src) {
    return imgproc::ResizeBilinear(src, static_cast<int>(std::lround(src.w * 1.3)),
                                   static_cast<int>(std::lround(src.h * 1.3)));
}
Image Scale15(const Image &src) {
    return imgproc::ResizeBilinear(src, static_cast<int>(std::lround(src.w * 1.5)),
                                   static_cast<int>(std::lround(src.h * 1.5)));
}

/** 空白规范化（P7）：
 *  - 连续空格折叠为一个、去首尾空格；
 *  - 中文/全角字符之间的空格删除（rec 空格类在汉字间偶发激活，
 *    中文排版不应有字间空格）；ASCII 与中文之间保留（"1. 作为"）。 */
std::string NormalizeSpaces(const std::string &s) {
    struct Tok { std::string t; bool ascii; };
    std::vector<Tok> toks;
    size_t i = 0;
    while (i < s.size()) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        size_t len = 1;
        if ((c & 0xE0) == 0xC0) len = 2;
        else if ((c & 0xF0) == 0xE0) len = 3;
        else if ((c & 0xF8) == 0xF0) len = 4;
        if (i + len > s.size()) len = 1;
        Tok tk;
        tk.t = s.substr(i, len);
        tk.ascii = (len == 1);
        toks.push_back(std::move(tk));
        i += len;
    }
    std::vector<Tok> out;
    for (size_t k = 0; k < toks.size(); ++k) {
        if (toks[k].t != " ") {
            out.push_back(toks[k]);
            continue;
        }
        // 空格：跳过连续空格；判前后字符
        if (out.empty()) continue; // 行首
        size_t nxt = k + 1;
        while (nxt < toks.size() && toks[nxt].t == " ") ++nxt;
        if (nxt >= toks.size()) continue; // 行尾
        const bool prev_ascii = out.back().ascii;
        const bool next_ascii = toks[nxt].ascii;
        if (!prev_ascii && !next_ascii) continue; // 中文之间的空格删除
        out.push_back(toks[k]);
    }
    std::string r;
    r.reserve(s.size());
    for (const Tok &t : out) r += t.t;
    // 编号前缀补空格："1.作为" → "1. 作为"（原图列表编号后有空隙）
    {
        size_t d = 0;
        while (d < r.size() && r[d] >= '0' && r[d] <= '9') ++d;
        if (d >= 1 && d <= 3 && d < r.size() && r[d] == '.' && d + 1 < r.size() &&
            r[d + 1] != ' ') {
            const unsigned char nc = static_cast<unsigned char>(r[d + 1]);
            if (!(nc >= '0' && nc <= '9')) r.insert(d + 1, " ");
        }
    }
    return r;
}

/** 一行文本识别（P6.1）：等效宽 ≤ 320 直识；超宽行按等效宽 300 分段、
 *  段间重叠 140（约 3 汉字），切分点吸附字符间隙（垂直投影谷底）。
 *  段间拼接按字符位置（P6.1 位置拼接）：每段 rec 输出带时间步，时间步线性
 *  映射回行内 x 坐标；段间重叠区取一个干净间隙作切点，x 在切点左侧的字取
 *  上一段读数、右侧取下一段读数——同一字只保留一次，不依赖两次识别的文本
 *  是否一致（文本重叠对齐在 rec 有差异时会重字/漏字）。 */
std::string RecLineText(mslite::Model &rec, const Image &crop,
                        const std::vector<std::string> &charset, std::string *err) {
    // ---- 1. 构造分段（原图像素口径）----
    // 统一走带字位置路径（单段也走）：末尾可按像素间隙补中英之间的空格。
    const double px_per_equiv = crop.h / static_cast<double>(ocr::RecPostprocessor::kRecH);
    const int seg_w = static_cast<int>(300.0 * px_per_equiv);
    const int step = std::max(1, static_cast<int>(160.0 * px_per_equiv)); // 300-140 等效（重叠 ~3 汉字）
    const int search = std::max(6, static_cast<int>(0.5f * crop.h));
    struct RecSeg {
        int x0 = 0, w = 0;
        int content_w = 0, t_len = 0;
        std::vector<RecPosChar> chars;
    };
    std::vector<RecSeg> segs;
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
            const int vx = FindValleyX(crop, x - search, x + search, x);
            w = std::min(crop.w - vx, seg_w + (x - vx > 0 ? x - vx : 0));
            x = vx;
            w = std::min(w, crop.w - x);
        }
        // 段尾同样吸附到字符间隙：否则 300 等效宽处硬切进字符中间，
        // 段尾半个字会被 rec 认成乱码字（栏/非/车/坤/纟…）
        const int end_nom = x + w;
        if (end_nom < crop.w) {
            const int ve = FindValleyX(crop, end_nom - search, end_nom + search, end_nom);
            if (ve > x + 2) w = ve - x;
        }
        RecSeg s;
        s.x0 = x;
        s.w = w;
        segs.push_back(std::move(s));
        if (x + w >= crop.w) break;
        x += step;
    }
    // ---- 2. 逐段识别（带字位置）----
    for (RecSeg &s : segs) {
        const Image seg = imgproc::CropRect(crop, s.x0, 0, s.w, crop.h);
        if (segs.size() == 1 && seg.h > 22) {
            // 大字单段行（普通表格/文档）：保持原图单次识别
            if (!RecOncePos(rec, seg, charset, &s.chars, &s.content_w, &s.t_len, err)) return "";
        } else if (segs.size() == 1) {
            // P8.1：小字单段（表格单元格）多候选识别——
            //   A 原图；若读数是数值型（金额/编号），再跑 3 个"放大/去色边"候选
            //   （B 灰度去 ClearType 彩边；C 三通道最大值+1.3x；D 原色+1.3x），
            //   对 9~14 位数字串逐位多数投票（单候选的 3/8、6/5 误识位置互补）。
            // 非数值文本仍走原 A/B（去线紧裁）双变体词表/置信度选优。
            auto JoinChars = [](const std::vector<RecPosChar> &v) {
                std::string r;
                for (const RecPosChar &c : v) r += c.ch;
                return NormalizeSpaces(r);
            };
            // 数值串解析：返回小数点位与数字串（要求 ≥4 位纯数字）
            auto PlainDigits = [](const std::string &txt, std::string *plain, int *ndig) -> bool {
                std::string can, pl;
                if (!ParseNumericText(txt, &can, &pl)) return false;
                int nd = 0;
                for (const char ch : pl)
                    if (ch >= '0' && ch <= '9') ++nd;
                if (nd < 4 || nd > 14) return false;
                *plain = pl;
                *ndig = nd;
                return true;
            };
            auto DigitAt = [](const std::string &pl, int idx) {
                for (const char ch : pl) {
                    if (ch >= '0' && ch <= '9') {
                        if (idx == 0) return ch;
                        --idx;
                    }
                }
                return '0';
            };
            std::vector<RecPosChar> c0, c1;
            int rw0 = 0, t0 = 0, rw1 = 0, t1 = 0;
            float cf0 = 0, cf1 = 0;
            if (!RecOncePos(rec, seg, charset, &c0, &rw0, &t0, err, 0, &cf0)) return "";
            const std::string s0 = JoinChars(c0);
            std::string p0;
            int nd0 = 0;
            if (PlainDigits(s0, &p0, &nd0)) {
                // 数值候选：C1=灰度，C2=三通道最大值+1.3x，C3=原色+1.5x
                // （组合由 4 个误识格实测搜索得出：三候选误识位置互补，逐位投票纠错）
                const Image cand[3] = {ToGrayImg(seg), Scale13(ToMax3Img(seg)), Scale15(seg)};
                std::string plains[3];
                bool all_ok = true;
                for (int k = 0; k < 3 && all_ok; ++k) {
                    std::vector<RecPosChar> ck;
                    int rwk = 0, tk = 0;
                    float cfk = 0;
                    if (!RecOncePos(rec, cand[k], charset, &ck, &rwk, &tk, err, 0, &cfk)) {
                        all_ok = false;
                        break;
                    }
                    int ndk = 0;
                    if (!PlainDigits(JoinChars(ck), &plains[k], &ndk) || ndk != nd0) all_ok = false;
                }
                if (all_ok) {
                    std::string dg;
                    dg.reserve(static_cast<size_t>(nd0));
                    for (int i = 0; i < nd0; ++i) {
                        const char a = DigitAt(plains[0], i), b = DigitAt(plains[1], i),
                                   c = DigitAt(plains[2], i);
                        dg += (a == b || a == c) ? a : (b == c ? b : a);
                    }
                    // 按原读数格式重建（负号/小数位/千分位）
                    const bool neg = !p0.empty() && p0[0] == '-';
                    const size_t dot = p0.find('.');
                    const int dec_len =
                        dot == std::string::npos ? 0 : static_cast<int>(p0.size() - dot - 1);
                    const std::string intd = dg.substr(0, dg.size() - static_cast<size_t>(dec_len));
                    const std::string dec =
                        dec_len > 0 ? dg.substr(dg.size() - static_cast<size_t>(dec_len)) : "";
                    std::string canon = neg ? "-" : "";
                    for (size_t k = 0; k < intd.size(); ++k) {
                        if (k > 0 && (intd.size() - k) % 3 == 0) canon += ",";
                        canon += intd[k];
                    }
                    if (!dec.empty()) canon += "." + dec;
                    // chars 时间步均匀分布（单段无拼接，仅用于字位置/空格兜底）；
                    // 时间步须落在内容宽内（xin = t*320/T ≤ content_w），否则尾字被
                    // "超出内容宽" 过滤丢掉（只留前几个字）
                    s.chars.clear();
                    const int L = static_cast<int>(canon.size());
                    const int T = t0 > 0 ? t0 : 1;
                    const float t_max =
                        static_cast<float>(rw0) * static_cast<float>(T) /
                        static_cast<float>(ocr::RecPostprocessor::kRecW);
                    for (int k = 0; k < L; ++k) {
                        RecPosChar rc;
                        rc.ch = std::string(1, canon[static_cast<size_t>(k)]);
                        rc.t = (static_cast<float>(k) + 0.5f) * t_max / static_cast<float>(L);
                        s.chars.push_back(std::move(rc));
                    }
                    s.content_w = rw0;
                    s.t_len = T;
                    continue;
                }
            }
            // P8.1：疑似日期（"2026年6月30日"类）——小字日期在各候选下读数差异大
            // （"年"→数字/午、月→F、日号误认），多候选统一经 CorrectLabelText 规范化
            // 后投票，取多数一致的规范日期。
            {
                auto DateLike = [](const std::string &t) {
                    if (t.find("日") == std::string::npos && t.find("曰") == std::string::npos &&
                        t.find("年") == std::string::npos)
                        return false;
                    int d = 0;
                    for (const unsigned char c : t)
                        if (c >= '0' && c <= '9') ++d;
                    return d >= 6;
                };
                if (DateLike(s0)) {
                    const Image dcan[3] = {ToGrayImg(seg), Scale15(ToGrayImg(seg)), Scale15(seg)};
                    std::string dates[3];
                    int nvalid = 0;
                    for (int k = 0; k < 3; ++k) {
                        std::vector<RecPosChar> ck;
                        int rwk = 0, tk = 0;
                        float cfk = 0;
                        if (!RecOncePos(rec, dcan[k], charset, &ck, &rwk, &tk, err, 0, &cfk))
                            continue;
                        const std::string norm = CorrectLabelText(JoinChars(ck));
                        if (norm.find("年") != std::string::npos &&
                            norm.find("月") != std::string::npos &&
                            (norm.find("日") != std::string::npos ||
                             norm.find("曰") != std::string::npos)) {
                            dates[k] = norm;
                            ++nvalid;
                        }
                    }
                    if (nvalid > 0) {
                        std::string pick;
                        if (!dates[0].empty() && dates[0] == dates[1]) pick = dates[0];
                        else if (!dates[0].empty() && dates[0] == dates[2]) pick = dates[0];
                        else if (!dates[1].empty() && dates[1] == dates[2]) pick = dates[1];
                        else {
                            for (int k = 0; k < 3; ++k)
                                if (!dates[k].empty()) {
                                    pick = dates[k];
                                    break;
                                }
                        }
                        s.chars.clear();
                        const int L = static_cast<int>(pick.size());
                        const int T = t0 > 0 ? t0 : 1;
                        const float t_max =
                            static_cast<float>(rw0) * static_cast<float>(T) /
                            static_cast<float>(ocr::RecPostprocessor::kRecW);
                        for (int k = 0; k < L; ++k) {
                            RecPosChar rc;
                            rc.ch = pick.substr(static_cast<size_t>(k), 1);
                            rc.t = (static_cast<float>(k) + 0.5f) * t_max / static_cast<float>(L);
                            s.chars.push_back(std::move(rc));
                        }
                        s.content_w = rw0;
                        s.t_len = T;
                        continue;
                    }
                }
            }
            // 非数值文本 / 候选投票不可用：原 A/B 双变体选优
            const char *vbe = std::getenv("S2E_REC_VARIANT_B");
            const int vbm = vbe ? std::atoi(vbe) : 16;
            const bool ok1 = RecOncePos(rec, seg, charset, &c1, &rw1, &t1, err, vbm, &cf1);
            bool take1 = false;
            if (ok1) {
                const std::string s1 = JoinChars(c1);
                const int d0 = LexiconDistance(s0), d1 = LexiconDistance(s1);
                if (d0 >= 1000 && d1 >= 1000) {
                    // 非词表文本：数字/英文优先紧裁变体 B（小字数字更稳）；
                    // 普通中文文本（文档句子/标题）保持原图变体 A，避免紧裁引入误差
                    bool has_cjk = false;
                    for (const unsigned char ch : s0)
                        if (ch >= 0xE4) has_cjk = true;
                    for (const unsigned char ch : s1)
                        if (ch >= 0xE4) has_cjk = true;
                    take1 = !has_cjk;
                } else if (d1 < d0) {
                    take1 = true;
                } else if (d1 == d0) {
                    take1 = cf1 > cf0;
                }
            }
            if (take1) {
                s.chars = std::move(c1);
                s.content_w = rw1;
                s.t_len = t1;
            } else {
                s.chars = std::move(c0);
                s.content_w = rw0;
                s.t_len = t0;
            }
        } else {
            if (!RecOncePos(rec, seg, charset, &s.chars, &s.content_w, &s.t_len, err)) return "";
        }
    }
    // ---- 3. 各段字符带行内 x 与「离裁切边缘距离」----
    // 时间步 t → 画布 x_in = t * kRecW / t_len；画布内容宽 content_w 对应段宽 w。
    struct PChar {
        std::string ch;
        float x = 0;      // 行内 x（原图像素）
        float margin = 0; // 离本段裁切左右缘的较小距离（越大越可靠）
    };
    std::vector<std::vector<PChar>> seg_chars(segs.size());
    for (size_t i = 0; i < segs.size(); ++i) {
        const RecSeg &s = segs[i];
        if (s.t_len <= 0 || s.content_w <= 0) continue;
        const float in_per_t = static_cast<float>(ocr::RecPostprocessor::kRecW) /
                               static_cast<float>(s.t_len);
        const float px_per_in = static_cast<float>(s.w) / static_cast<float>(s.content_w);
        // 段内裁切边（非行首/行尾）：紧贴裁切边的字是切坏字符的残片读数
        // （如“流”被切掉右边 → 认成“氵”），丢弃，由邻段重叠区提供完整读数。
        const bool left_cut = i > 0;
        const bool right_cut = i + 1 < segs.size();
        const float edge_drop = 0.15f * static_cast<float>(crop.h);
        for (const RecPosChar &c : s.chars) {
            const float xin = c.t * in_per_t;
            // 右侧填充区（画布 content_w 之后）无字；行尾末字可能压在边界上，留 1 步容差
            if (xin > static_cast<float>(s.content_w) + in_per_t) continue;
            const float xa = static_cast<float>(s.x0) + xin * px_per_in;
            const float ml = left_cut ? (xa - static_cast<float>(s.x0)) : 1e9f;
            const float mr = right_cut ? (static_cast<float>(s.x0 + s.w) - xa) : 1e9f;
            const float m = std::min(ml, mr);
            // 空格不按边缘残片丢弃：分段切点常落在词间空格谷底，两侧段都把
            // 空格判为贴边而丢弃会导致接缝处丢空格（"electricguitar"）。
            // 两侧都保留时由 AlignMerge 去重。
            if (m < edge_drop && c.ch != " ") continue;
            PChar pc;
            pc.ch = c.ch;
            pc.x = xa;
            pc.margin = m;
            seg_chars[i].push_back(std::move(pc));
        }
    }
    // ---- 4. 相邻段重叠区编辑距离对齐合并 ----
    // 重叠区 [B.x0, A 右缘] 内两段各读到同一串字（可能 1~2 字 rec 差异）：
    // 编辑距离对齐后逐位合并——相同字取离裁切边缘更远的读数；不同字取更可靠者。
    // 重叠区外的字直接保留。这样避免按 x 硬切带来的边界漏字/重字。
    auto AlignMerge = [](const std::vector<PChar> &a, const std::vector<PChar> &b) {
        const int na = static_cast<int>(a.size());
        const int nb = static_cast<int>(b.size());
        if (na == 0) return b;
        if (nb == 0) return a;
        std::vector<std::vector<int>> dp(static_cast<size_t>(na + 1),
                                         std::vector<int>(static_cast<size_t>(nb + 1), 0));
        for (int i = 0; i <= na; ++i) dp[static_cast<size_t>(i)][0] = i;
        for (int j = 0; j <= nb; ++j) dp[0][static_cast<size_t>(j)] = j;
        // 替换代价 2（等价删+插）：避免错位时被“错字替换”带偏
        for (int i = 1; i <= na; ++i) {
            for (int j = 1; j <= nb; ++j) {
                const int sub = dp[static_cast<size_t>(i - 1)][static_cast<size_t>(j - 1)] +
                                (a[static_cast<size_t>(i - 1)].ch ==
                                         b[static_cast<size_t>(j - 1)].ch
                                     ? 0
                                     : 2);
                int best = std::min(sub, dp[static_cast<size_t>(i - 1)][static_cast<size_t>(j)] + 1);
                best = std::min(best, dp[static_cast<size_t>(i)][static_cast<size_t>(j - 1)] + 1);
                dp[static_cast<size_t>(i)][static_cast<size_t>(j)] = best;
            }
        }
        std::vector<PChar> rev;
        int i = na, j = nb;
        while (i > 0 || j > 0) {
            if (i > 0 && j > 0) {
                const int sub = dp[static_cast<size_t>(i - 1)][static_cast<size_t>(j - 1)] +
                                (a[static_cast<size_t>(i - 1)].ch ==
                                         b[static_cast<size_t>(j - 1)].ch
                                     ? 0
                                     : 2);
                if (dp[static_cast<size_t>(i)][static_cast<size_t>(j)] == sub) {
                    // 对齐（相同字或替换）：取离裁切边缘更远的读数
                    const PChar &ca = a[static_cast<size_t>(i - 1)];
                    const PChar &cb = b[static_cast<size_t>(j - 1)];
                    rev.push_back(ca.margin >= cb.margin ? ca : cb);
                    --i;
                    --j;
                    continue;
                }
            }
            if (i > 0 && dp[static_cast<size_t>(i)][static_cast<size_t>(j)] ==
                             dp[static_cast<size_t>(i - 1)][static_cast<size_t>(j)] + 1) {
                rev.push_back(a[static_cast<size_t>(i - 1)]);
                --i;
                continue;
            }
            if (j > 0 && dp[static_cast<size_t>(i)][static_cast<size_t>(j)] ==
                             dp[static_cast<size_t>(i)][static_cast<size_t>(j - 1)] + 1) {
                rev.push_back(b[static_cast<size_t>(j - 1)]);
                --j;
                continue;
            }
            // 兜底（理论上不可达）
            if (i > 0) {
                rev.push_back(a[static_cast<size_t>(i - 1)]);
                --i;
            } else {
                rev.push_back(b[static_cast<size_t>(j - 1)]);
                --j;
            }
        }
        std::reverse(rev.begin(), rev.end());
        return rev;
    };
    const bool dbg = std::getenv("S2E_REC_DEBUG") != nullptr;
    if (dbg) {
        std::fprintf(stderr, "[rec] line w=%d h=%d segs=%zu\n", crop.w, crop.h, segs.size());
        for (size_t i = 0; i < segs.size(); ++i) {
            std::fprintf(stderr, "  seg%zu[%d..%d]:", i, segs[i].x0, segs[i].x0 + segs[i].w);
            for (const PChar &c : seg_chars[i])
                std::fprintf(stderr, " %s@%.0f", c.ch.c_str(), c.x);
            std::fprintf(stderr, "\n");
        }
    }
    std::vector<PChar> merged;
    const float slack = std::max(10.0f, 0.6f * static_cast<float>(crop.h));
    for (size_t i = 0; i < segs.size(); ++i) {
        const std::vector<PChar> &cur = seg_chars[i];
        if (i == 0) {
            merged = cur;
            continue;
        }
        // 两段对同一字的位置估计有 ±0.5 行高抖动，窗口需松弛量，否则重叠字取不全
        const float ov_lo = static_cast<float>(segs[i].x0) - slack;
        const float ov_hi = static_cast<float>(segs[i - 1].x0 + segs[i - 1].w) + slack;
        // merged 尾部属于上一段且在重叠区内的字（x >= ov_lo）
        size_t pa = merged.size();
        while (pa > 0 && merged[pa - 1].x >= ov_lo) --pa;
        // cur 中属于重叠区的字（x <= ov_hi）
        size_t pb = 0;
        while (pb < cur.size() && cur[pb].x <= ov_hi) ++pb;
        const std::vector<PChar> ov_a(merged.begin() + static_cast<ptrdiff_t>(pa), merged.end());
        const std::vector<PChar> ov_b(cur.begin(), cur.begin() + static_cast<ptrdiff_t>(pb));
        const std::vector<PChar> m = AlignMerge(ov_a, ov_b);
        merged.resize(pa);
        merged.insert(merged.end(), m.begin(), m.end());
        merged.insert(merged.end(), cur.begin() + static_cast<ptrdiff_t>(pb), cur.end());
    }
    // ---- 5. 中英之间空格兜底（P7）----
    // 模型对 ASCII 与汉字之间的空格类不敏感（如标题 "Unit 2 重点句子" 的 2|重），
    // 按两字之间的空白列宽判定：英文词间空白明显宽于汉字字距。
    auto IsAsciiAlnumCh = [](const std::string &ch) {
        if (ch.size() != 1) return false;
        const unsigned char c = static_cast<unsigned char>(ch[0]);
        return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
    };
    auto IsCjkCh = [](const std::string &ch) {
        // 仅汉字表意文字（U+4E00..U+9FFF 首字节 E4..E9）；
        // 全角标点（：，。（）等 E3/EF）自带右侧留白，不能按空白列判空格
        if (ch.size() < 3) return false;
        const unsigned char c0 = static_cast<unsigned char>(ch[0]);
        return c0 >= 0xE4 && c0 <= 0xE9;
    };
    auto BlankRunX = [&](float xa, float xb) {
        int lo = static_cast<int>(std::floor(xa)) + 1;
        int hi = static_cast<int>(std::ceil(xb)) - 1;
        lo = std::max(0, lo);
        hi = std::min(crop.w - 1, hi);
        int best = 0, run = 0;
        for (int x = lo; x <= hi; ++x) {
            bool ink = false;
            for (int y = 0; y < crop.h; ++y) {
                const uint8_t *p = crop.data.data() + (static_cast<size_t>(y) * crop.w + x) * 3;
                if ((p[0] + p[1] + p[2]) / 3 < 150) {
                    ink = true;
                    break;
                }
            }
            if (ink) run = 0;
            else if (++run > best) best = run;
        }
        return best;
    };
    const int cjk_gap_min = std::max(3, static_cast<int>(0.30f * static_cast<float>(crop.h)));
    std::string out;
    for (size_t i = 0; i < merged.size(); ++i) {
        out += merged[i].ch;
        if (i + 1 >= merged.size()) continue;
        const std::string &ca = merged[i].ch;
        const std::string &cb = merged[i + 1].ch;
        if (ca == " " || cb == " ") continue;
        const bool mixed = (IsAsciiAlnumCh(ca) && IsCjkCh(cb)) || (IsCjkCh(ca) && IsAsciiAlnumCh(cb));
        if (!mixed) continue;
        if (BlankRunX(merged[i].x, merged[i + 1].x) >= cjk_gap_min) out += ' ';
    }
    return NormalizeSpaces(out);
}


// ==================== P8：表格文本后处理 + 版式样式采样 ====================

// ---- 数值文本规范化（千分位/小数点混淆、识别空格）----
// 输入如 "2. 203, 391. 30" / "2.333,535.93" → canonical "2,203,391.30"，
// plain "2203391.30"（写 <v> 用）。仅接受形如金额/数字的串。
bool ParseNumericText(const std::string &in, std::string *canonical, std::string *plain) {
    std::string src = in;
    for (size_t p = src.find("，"); p != std::string::npos; p = src.find("，", p))
        src.replace(p, 3, ",");
    for (size_t p = src.find("。"); p != std::string::npos; p = src.find("。", p))
        src.replace(p, 3, ".");
    std::string t;
    for (char c : src) {
        if (c == ' ') continue;
        if ((c >= '0' && c <= '9') || c == ',' || c == '.' || c == '-' || c == '+') t += c;
        else return false;
    }
    if (t.empty()) return false;
    size_t i = 0;
    bool neg = false;
    if (t[0] == '-' || t[0] == '+') {
        neg = t[0] == '-';
        i = 1;
    }
    std::string body = t.substr(i);
    if (body.empty()) return false;
    // 末段两位数字 → 小数部分；其余分隔符视为千分位
    const size_t last = body.find_last_of(".,");
    std::string intp, dec;
    if (last != std::string::npos && body.size() - last - 1 == 2) {
        intp = body.substr(0, last);
        dec = body.substr(last + 1);
    } else {
        intp = body;
    }
    std::string intd;
    for (char c : intp) {
        if (c >= '0' && c <= '9') intd += c;
        else if (c != ',' && c != '.') return false;
    }
    if (intd.empty() || intd.size() > 13) return false;
    for (char c : dec)
        if (c < '0' || c > '9') return false;
    // 至少含一个分隔符才当作格式化数字（纯小整数走原 IsNumberCell 逻辑）
    if (last == std::string::npos && intd.size() < 4) return false;
    // 去前导零（保留单个 0）
    size_t nz = 0;
    while (nz + 1 < intd.size() && intd[nz] == '0') ++nz;
    intd = intd.substr(nz);
    std::string can;
    if (neg) can += "-";
    for (size_t k = 0; k < intd.size(); ++k) {
        if (k > 0 && (intd.size() - k) % 3 == 0) can += ",";
        can += intd[k];
    }
    std::string pl = neg ? "-" : "";
    pl += intd;
    if (!dec.empty()) {
        can += "." + dec;
        pl += "." + dec;
    }
    if (canonical) *canonical = can;
    if (plain) *plain = pl;
    return true;
}

void NormalizeNumericCells(PipelineResult *res) {
    for (auto &row : res->rows) {
        for (auto &cell : row) {
            std::string can, pl;
            if (ParseNumericText(cell, &can, &pl)) cell = can;
        }
    }
    for (auto &c : res->cells) {
        std::string can, pl;
        if (ParseNumericText(c.text, &can, &pl)) c.text = can;
    }
}

// ---- 财报/通用表格词表纠错（P8）：OCR 近形字误识按编辑距离吸附到标准词条 ----
// 只对纯中文（可含括号/冒号）标签生效，且要求唯一最佳匹配，避免误改普通文本。
static const char *const kLexicon[] = {
    // 资产负债表
    "资产", "负债", "净资产", "所有者权益", "流动资产", "非流动资产", "流动负债", "非流动负债",
    "货币资金", "交易性金融资产", "衍生金融资产", "应收票据", "应收账款", "应收款项融资",
    "预付款项", "应收利息", "应收股利", "其他应收款", "存货", "合同资产", "持有待售资产",
    "一年内到期的非流动资产", "其他流动资产", "流动资产合计",
    "可供出售金融资产", "持有至到期投资", "债权投资", "其他债权投资", "长期应收款",
    "长期股权投资", "其他权益工具投资", "其他非流动金融资产", "投资性房地产", "固定资产",
    "在建工程", "工程物资", "固定资产清理", "生产性生物资产", "油气资产", "使用权资产",
    "无形资产", "开发支出", "商誉", "长期待摊费用", "递延所得税资产", "其他非流动资产",
    "非流动资产合计", "资产总计",
    "短期借款", "交易性金融负债", "衍生金融负债", "应付票据", "应付账款", "预收款项",
    "合同负债", "应付职工薪酬", "应交税费", "应付利息", "应付股利", "其他应付款",
    "一年内到期的非流动负债", "其他流动负债", "流动负债合计",
    "长期借款", "应付债券", "租赁负债", "长期应付款", "专项应付款", "预计负债",
    "递延所得税负债", "其他非流动负债", "非流动负债合计", "负债合计",
    "实收资本（或股本）", "实收资本", "股本", "其他权益工具", "资本公积", "减：库存股",
    "其他综合收益", "专项储备", "盈余公积", "未分配利润", "净资产合计",
    "负债和净资产总计", "负债和所有者权益总计", "负债和股东权益总计",
    // 利润表
    "营业收入", "营业成本", "税金及附加", "销售费用", "管理费用", "研发费用", "财务费用",
    "利息费用", "利息收入", "其他收益", "投资收益", "公允价值变动收益", "信用减值损失",
    "资产减值损失", "资产处置收益", "营业利润", "营业外收入", "营业外支出", "利润总额",
    "所得税费用", "净利润", "归属于母公司所有者的净利润", "少数股东损益", "基本每股收益",
    "稀释每股收益", "综合收益总额",
    // 通用表头/项目
    "期末余额", "年初余额", "本期金额", "上期金额", "期末数", "年初数", "本期发生额",
    "上期发生额", "项目", "行次", "附注", "备注", "序号", "名称", "合计", "小计", "总计",
    "编制单位", "单位：元", "单位：万元", "负债和净资产", "负债和所有者权益",
};

std::vector<std::string> Utf8Chars(const std::string &s) {
    std::vector<std::string> out;
    size_t i = 0;
    while (i < s.size()) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        size_t len = 1;
        if ((c & 0xE0) == 0xC0) len = 2;
        else if ((c & 0xF0) == 0xE0) len = 3;
        else if ((c & 0xF8) == 0xF0) len = 4;
        if (i + len > s.size()) len = 1;
        out.push_back(s.substr(i, len));
        i += len;
    }
    return out;
}

int EditDistance(const std::vector<std::string> &a, const std::vector<std::string> &b) {
    const int n = static_cast<int>(a.size()), m = static_cast<int>(b.size());
    std::vector<int> prev(static_cast<size_t>(m + 1)), cur(static_cast<size_t>(m + 1));
    for (int j = 0; j <= m; ++j) prev[static_cast<size_t>(j)] = j;
    for (int i = 1; i <= n; ++i) {
        cur[0] = i;
        for (int j = 1; j <= m; ++j) {
            const int sub = prev[static_cast<size_t>(j - 1)] +
                            (a[static_cast<size_t>(i - 1)] == b[static_cast<size_t>(j - 1)] ? 0 : 1);
            cur[static_cast<size_t>(j)] =
                std::min(std::min(sub, prev[static_cast<size_t>(j)] + 1),
                         cur[static_cast<size_t>(j - 1)] + 1);
        }
        std::swap(prev, cur);
    }
    return prev[static_cast<size_t>(m)];
}

bool IsSubsequence(const std::vector<std::string> &sub, const std::vector<std::string> &full) {
    size_t i = 0;
    for (const auto &ch : full)
        if (i < sub.size() && sub[i] == ch) ++i;
    return i == sub.size();
}

// 日期规范化（P8.1）：小字日期常被读成 "202646月30日"（"年"被读成数字、
// 月份前多出数字）→ 按「20xx 年 M 月 D 日」结构重建。
bool NormalizeCnDate(const std::string &in, std::string *out) {
    const std::string &s = in;
    size_t ypos = std::string::npos;
    for (size_t i = 0; i + 4 <= s.size(); ++i) {
        if (s[i] == '2' && s[i + 1] == '0' && s[i + 2] >= '0' && s[i + 2] <= '9' &&
            s[i + 3] >= '0' && s[i + 3] <= '9') {
            ypos = i;
            break;
        }
    }
    if (ypos == std::string::npos) return false;
    const std::string year = s.substr(ypos, 4);
    const size_t mpos = s.rfind("月");
    if (mpos == std::string::npos || mpos <= ypos + 4) return false;
    const size_t ri = s.rfind("日");
    const size_t ri2 = s.rfind("曰");
    size_t dend = std::string::npos;
    if (ri != std::string::npos) dend = ri;
    if (ri2 != std::string::npos && (dend == std::string::npos || ri2 > dend)) dend = ri2;
    if (dend == std::string::npos || dend <= mpos + 3) return false;
    // 月前数字串
    std::string mdig;
    for (size_t i = ypos + 4; i < mpos; ++i)
        if (s[i] >= '0' && s[i] <= '9') mdig += s[i];
    if (mdig.empty()) return false;
    int month = -1;
    if (mdig.size() >= 2) {
        const int two = std::atoi(mdig.substr(mdig.size() - 2).c_str());
        if (two >= 1 && two <= 12) month = two;
    }
    if (month < 0) {
        const int one = mdig.back() - '0';
        if (one >= 1 && one <= 9) month = one;
    }
    if (month < 0) return false;
    // 日后/月后的日数字
    std::string ddig;
    for (size_t i = mpos + 3; i < dend; ++i)
        if (s[i] >= '0' && s[i] <= '9') ddig += s[i];
    if (ddig.empty() || ddig.size() > 2) return false;
    const int day = std::atoi(ddig.c_str());
    if (day < 1 || day > 31) return false;
    *out = year + "年" + std::to_string(month) + "月" + std::to_string(day) + "日";
    return true;
}

std::string CorrectLabelText(const std::string &text) {
    std::string pre = text;
    {
        std::string nd;
        if (NormalizeCnDate(pre, &nd)) pre = nd;
    }
    // 日期末字纠正：2026年6月30月 → 2026年6月30日（两处"月"）
    if (pre.size() >= 3 && pre.compare(pre.size() - 3, 3, "月") == 0 && pre.find("年") != std::string::npos) {
        const size_t last = pre.rfind("月");
        if (last >= 3 && pre.rfind("月", last - 3) != std::string::npos)
            pre = pre.substr(0, last) + "日";
    }
    // "编制单位：" 前缀近形纠正（缓制单位/组例单位 等）
    {
        size_t cp = pre.find("：");
        size_t cplen = 3;
        if (cp == std::string::npos) {
            cp = pre.find(":");
            cplen = 1;
        }
        if (cp != std::string::npos && cp >= 6 && cp <= 12) {
            const std::vector<std::string> a = Utf8Chars(pre.substr(0, cp));
            if (a.size() == 4 && EditDistance(a, Utf8Chars("编制单位")) <= 2)
                pre = "编制单位：" + pre.substr(cp + cplen);
        }
    }
    const std::string &src = pre;
    // 含 ASCII 字母/数字的串不参与（数字列/混合文本）
    for (const unsigned char c : src)
        if (c < 0x80 && c != ' ' && c != ':' && c != '(' && c != ')' && c != '.' && c != '/') return pre;
    std::string t;
    for (char c : src) {
        if (c == ' ') continue;
        if (c == '(') { t += "（"; continue; }
        if (c == ')') { t += "）"; continue; }
        if (c == ':') { t += "："; continue; }
        t += c;
    }
    const bool has_colon = t.size() >= 3 && t.compare(t.size() - 3, 3, "：") == 0;
    std::string core = t;
    if (has_colon) core = core.substr(0, core.size() - 3);
    if (core.empty()) return pre;
    const std::vector<std::string> a = Utf8Chars(core);
    const int L = static_cast<int>(a.size());
    if (L < 2) return pre;
    // 仅含汉字/括号的词条匹配
    int best_d = 1e9, second_d = 1e9;
    const char *best = nullptr;
    const char *sub_best = nullptr;
    int sub_len = 1e9;
    for (const char *entry : kLexicon) {
        const std::vector<std::string> b = Utf8Chars(entry);
        const int d = EditDistance(a, b);
        if (d < best_d) {
            second_d = best_d;
            best_d = d;
            best = entry;
        } else if (d < second_d) {
            second_d = d;
        }
        if (d > 0 && static_cast<int>(b.size()) <= 8 && static_cast<int>(b.size()) - L >= 1 &&
            static_cast<int>(b.size()) - L <= 2 && IsSubsequence(a, b)) {
            if (static_cast<int>(b.size()) < sub_len) {
                sub_len = static_cast<int>(b.size());
                sub_best = entry;
            } else if (static_cast<int>(b.size()) == sub_len && sub_best && strcmp(sub_best, entry) != 0) {
                sub_best = nullptr; // 同长度多候选 → 放弃
            }
        }
    }
    const int limit = L <= 2 ? 1 : (L <= 4 ? 2 : (L <= 9 ? 3 : 4));
    const char *pick = nullptr;
    if (best && best_d == 0) return t; // 已精确命中：返回全角化归一后的原文
    if (best && best_d <= limit && second_d > best_d) pick = best;
    else if (sub_best) pick = sub_best;
    if (!pick) return pre;
    std::string out = pick;
    if (has_colon) out += "：";
    return out;
}

// 词表最近编辑距离（非中文标签/无词表项返回大值）
int LexiconDistance(const std::string &text) {
    for (const unsigned char c : text)
        if (c < 0x80 && c != ' ' && c != ':' && c != '(' && c != ')' && c != '.' && c != '/')
            return 1000;
    std::string t;
    for (char c : text) {
        if (c == ' ') continue;
        if (c == '(') { t += "（"; continue; }
        if (c == ')') { t += "）"; continue; }
        if (c == ':') { t += "："; continue; }
        t += c;
    }
    if (t.size() >= 3 && t.compare(t.size() - 3, 3, "：") == 0) t = t.substr(0, t.size() - 3);
    if (t.empty()) return 1000;
    const std::vector<std::string> a = Utf8Chars(t);
    if (a.size() < 2) return 1000;
    int best = 1000;
    for (const char *entry : kLexicon) {
        const int d = EditDistance(a, Utf8Chars(entry));
        if (d < best) best = d;
    }
    return best;
}

bool IsCjkOnlyText(const std::string &t) {
    bool cjk = false;
    for (const unsigned char c : t) {
        if (c < 0x80) {
            if (c != ' ' && c != ':' && c != '(' && c != ')' && c != '.' && c != '/') return false;
        } else if (c >= 0xE4) {
            cjk = true;
        }
    }
    return cjk;
}

void CorrectTableLabels(PipelineResult *res) {
    // 词表纠错按列门控：仅对"财报/标准表格标签列"启用——该列 ≥25% 的中文单元格
    // 原始读数已与词表距离 ≤1（说明整列是标准条目，如资产负债表左右两列），
    // 避免普通商品/人名表格里的近形词被误吸附（如"笔记本"→"股本"）。
    const int nc = res->cols;
    std::vector<bool> col_fin(static_cast<size_t>(std::max(nc, 1)), false);
    for (int c = 0; c < nc; ++c) {
        int cjk = 0, hit = 0;
        for (const auto &row : res->rows) {
            if (static_cast<size_t>(c) >= row.size()) continue;
            const std::string &t = row[static_cast<size_t>(c)];
            if (t.empty() || !IsCjkOnlyText(t)) continue;
            ++cjk;
            if (LexiconDistance(t) <= 1) ++hit;
        }
        if (cjk > 0 && hit * 4 >= cjk) col_fin[static_cast<size_t>(c)] = true;
    }
    for (size_t r = 0; r < res->rows.size(); ++r)
        for (size_t c = 0; c < res->rows[r].size(); ++c) {
            std::string &cell = res->rows[r][c];
            if (!cell.empty() && c < col_fin.size() && col_fin[c]) cell = CorrectLabelText(cell);
        }
    for (auto &c : res->cells) {
        if (c.text.empty()) continue;
        const bool en = c.col >= 0 && c.col < static_cast<int>(col_fin.size()) &&
                        col_fin[static_cast<size_t>(c.col)];
        if (en) c.text = CorrectLabelText(c.text);
    }
}

// ---- 版式样式采样（P8）：网格线检测 + 单元格背景/字色/对齐/字号/加粗 ----
struct GridGeom {
    std::vector<float> xs, ys; // 列边界 / 行边界（像素）
    int grid_r0 = 0;           // 第一条水平线对应的 rows 行号
};

bool DetectGrid(const Image &img, const PipelineResult &res, GridGeom *g) {
    if (res.cells.empty() || res.rows.empty()) return false;
    float tx0 = 1e9f, ty0 = 1e9f, tx1 = -1e9f, ty1 = -1e9f;
    for (const auto &c : res.cells) {
        if (c.bbox.size() < 8) continue;
        tx0 = std::min(tx0, c.bbox[0]);
        ty0 = std::min(ty0, c.bbox[1]);
        tx1 = std::max(tx1, c.bbox[4]);
        ty1 = std::max(ty1, c.bbox[5]);
    }
    if (tx1 <= tx0 || ty1 <= ty0) return false;
    auto Lum = [&](int x, int y) {
        const uint8_t *p = img.data.data() + (static_cast<size_t>(y) * img.w + x) * 3;
        return (p[0] * 29 + p[1] * 150 + p[2] * 77) >> 8;
    };
    const int n_cols = res.cols;
    const int n_rows = static_cast<int>(res.rows.size());
    // 垂直网格线：在表格纵向范围内暗像素占比 ≥55%
    const int vy0 = std::max(0, static_cast<int>(ty0) - 8);
    const int vy1 = std::min(img.h - 1, static_cast<int>(ty1) + 8);
    const int vx0 = std::max(0, static_cast<int>(tx0) - 12);
    const int vx1 = std::min(img.w - 1, static_cast<int>(tx1) + 12);
    std::vector<int> vcols;
    for (int x = vx0; x <= vx1; ++x) {
        int dark = 0;
        for (int y = vy0; y <= vy1; ++y)
            if (Lum(x, y) < 115) ++dark;
        if (dark * 100 >= (vy1 - vy0 + 1) * 55) vcols.push_back(x);
    }
    std::vector<float> xs;
    for (size_t i = 0; i < vcols.size();) {
        size_t j = i;
        int sum = 0;
        while (j < vcols.size() && vcols[j] - vcols[i] <= 2) {
            sum += vcols[j];
            ++j;
        }
        xs.push_back(static_cast<float>(sum) / static_cast<float>(j - i));
        i = j;
    }
    // 水平网格线
    const int hx0 = std::max(0, static_cast<int>(tx0) + 2);
    const int hx1 = std::min(img.w - 1, static_cast<int>(tx1) - 2);
    const int hy0 = std::max(0, static_cast<int>(ty0) - 10);
    const int hy1 = std::min(img.h - 1, static_cast<int>(ty1) + 10);
    std::vector<int> hrows;
    for (int y = hy0; y <= hy1; ++y) {
        int dark = 0;
        for (int x = hx0; x <= hx1; ++x)
            if (Lum(x, y) < 115) ++dark;
        if (dark * 100 >= (hx1 - hx0 + 1) * 55) hrows.push_back(y);
    }
    std::vector<float> ys;
    for (size_t i = 0; i < hrows.size();) {
        size_t j = i;
        int sum = 0;
        while (j < hrows.size() && hrows[j] - hrows[i] <= 2) {
            sum += hrows[j];
            ++j;
        }
        ys.push_back(static_cast<float>(sum) / static_cast<float>(j - i));
        i = j;
    }
    // 校验：列边界缺外框时用文字外缘补齐
    if (static_cast<int>(xs.size()) == n_cols) {
        // 缺左侧外框（文字 x0 在第一条线左侧）
        float minx = 1e9f;
        for (const auto &c : res.cells)
            if (c.bbox.size() >= 8) minx = std::min(minx, c.bbox[0]);
        xs.insert(xs.begin(), std::max(0.0f, minx - 1.0f));
    } else if (static_cast<int>(xs.size()) == n_cols - 1) {
        float maxx = 0;
        for (const auto &c : res.cells)
            if (c.bbox.size() >= 8) maxx = std::max(maxx, c.bbox[4]);
        xs.push_back(std::min(static_cast<float>(img.w), maxx + 1.0f));
    }
    if (static_cast<int>(xs.size()) != n_cols + 1) return false;
    // 水平线应覆盖 header..最后一行：行数 = ys.size()-1；多余的首行（标题/表头信息）无网格
    if (static_cast<int>(ys.size()) < 2 || static_cast<int>(ys.size()) - 1 > n_rows) return false;
    g->xs = xs;
    g->ys = ys;
    g->grid_r0 = n_rows - (static_cast<int>(ys.size()) - 1);
    return g->grid_r0 >= 0;
}

void CaptureTableVisual(const Image &img, PipelineResult *res) {
    GridGeom g;
    if (!DetectGrid(img, *res, &g)) return;
    const int n_cols = res->cols;
    const int n_rows = static_cast<int>(res->rows.size());
    SheetVisual v;
    v.valid = true;
    v.n_cols = n_cols;
    v.n_rows = n_rows;
    v.col_w.resize(static_cast<size_t>(n_cols));
    for (int c = 0; c < n_cols; ++c) v.col_w[static_cast<size_t>(c)] = g.xs[c + 1] - g.xs[c];
    v.row_h.resize(static_cast<size_t>(n_rows));
    // 行高：网格行取线距；非网格行（标题/表头信息）按文字 bbox 高度估算
    std::vector<float> text_h(static_cast<size_t>(n_rows), 0.0f);
    std::map<std::pair<int, int>, const CellInfo *> anchor;
    for (const auto &c : res->cells) {
        anchor[{c.row, c.col}] = &c;
        if (c.bbox.size() >= 8 && c.row >= 0 && c.row < n_rows)
            text_h[static_cast<size_t>(c.row)] =
                std::max(text_h[static_cast<size_t>(c.row)], c.bbox[5] - c.bbox[1]);
    }
    for (int r = 0; r < n_rows; ++r) {
        if (r >= g.grid_r0) {
            v.row_h[static_cast<size_t>(r)] =
                g.ys[static_cast<size_t>(r - g.grid_r0) + 1] - g.ys[static_cast<size_t>(r - g.grid_r0)];
        } else {
            v.row_h[static_cast<size_t>(r)] = std::max(12.0f, text_h[static_cast<size_t>(r)] + 4.0f);
        }
    }
    auto Lum = [&](int x, int y) {
        const uint8_t *p = img.data.data() + (static_cast<size_t>(y) * img.w + x) * 3;
        return (p[0] * 29 + p[1] * 150 + p[2] * 77) >> 8;
    };
    auto Hex = [](int r, int gg, int b) {
        static const char *kHex = "0123456789ABCDEF";
        char buf[8];
        buf[0] = kHex[(r >> 4) & 15]; buf[1] = kHex[r & 15];
        buf[2] = kHex[(gg >> 4) & 15]; buf[3] = kHex[gg & 15];
        buf[4] = kHex[(b >> 4) & 15]; buf[5] = kHex[b & 15];
        buf[6] = 0;
        return std::string(buf);
    };
    // 数据行字高中位数（字号映射基准）
    std::vector<float> row_ink_h;
    v.cells.resize(static_cast<size_t>(n_rows) * static_cast<size_t>(n_cols));
    for (int r = 0; r < n_rows; ++r) {
        float y0 = r >= g.grid_r0 ? g.ys[static_cast<size_t>(r - g.grid_r0)]
                                  : (g.ys.front() - 2.0f * v.row_h[static_cast<size_t>(r)]);
        float y1 = r >= g.grid_r0 ? g.ys[static_cast<size_t>(r - g.grid_r0) + 1] : y0 + v.row_h[static_cast<size_t>(r)];
        if (r < g.grid_r0) {
            // 无网格行：用该行文字 bbox 的 y 范围
            float by0 = 1e9f, by1 = -1e9f;
            for (const auto &c : res->cells)
                if (c.row == r && c.bbox.size() >= 8) {
                    by0 = std::min(by0, c.bbox[1]);
                    by1 = std::max(by1, c.bbox[5]);
                }
            if (by1 > by0) {
                y0 = std::max(0.0f, by0 - 2.0f);
                y1 = std::min(static_cast<float>(img.h), by1 + 2.0f);
                v.row_h[static_cast<size_t>(r)] = y1 - y0;
            }
        }
        for (int c = 0; c < n_cols; ++c) {
            CellVisual &cv = v.cells[static_cast<size_t>(r) * n_cols + static_cast<size_t>(c)];
            const int x0 = static_cast<int>(g.xs[static_cast<size_t>(c)]);
            const int x1 = static_cast<int>(g.xs[static_cast<size_t>(c) + 1]);
            const int iy0 = std::max(0, static_cast<int>(y0));
            const int iy1 = std::min(img.h, static_cast<int>(y1));
            // 背景色：单元格内（避开 2px 边框）众数颜色（量化 5bit）
            if (x1 - x0 > 6 && iy1 - iy0 > 6) {
                std::map<int, int> hist;
                for (int y = iy0 + 2; y < iy1 - 2; ++y)
                    for (int x = x0 + 2; x < x1 - 2; ++x) {
                        const uint8_t *p = img.data.data() + (static_cast<size_t>(y) * img.w + x) * 3;
                        const int key = ((p[2] >> 3) << 10) | ((p[1] >> 3) << 5) | (p[0] >> 3);
                        ++hist[key];
                    }
                int bestk = 0, bestn = -1;
                for (const auto &kv : hist)
                    if (kv.second > bestn) {
                        bestn = kv.second;
                        bestk = kv.first;
                    }
                // 取众数附近像素平均，还原精确色
                long sr = 0, sg = 0, sb = 0;
                int cnt = 0;
                for (int y = iy0 + 2; y < iy1 - 2; ++y)
                    for (int x = x0 + 2; x < x1 - 2; ++x) {
                        const uint8_t *p = img.data.data() + (static_cast<size_t>(y) * img.w + x) * 3;
                        const int key = ((p[2] >> 3) << 10) | ((p[1] >> 3) << 5) | (p[0] >> 3);
                        if (key == bestk) {
                            sr += p[2]; sg += p[1]; sb += p[0];
                            ++cnt;
                        }
                    }
                if (cnt > 0) cv.bg = Hex(static_cast<int>(sr / cnt), static_cast<int>(sg / cnt), static_cast<int>(sb / cnt));
            }
            const CellInfo *ci = nullptr;
            auto it = anchor.find({r, c});
            if (it != anchor.end()) ci = it->second;
            // 跨列合并（标题）：取整行背景 + 居中加粗
            if (ci && ci->colspan > 1) {
                cv.align = 1;
                cv.bold = true;
                if (r == 0) v.header_row = -1;
            }
            if (ci && ci->bbox.size() >= 8) {
                const float bx0 = ci->bbox[0], by0 = ci->bbox[1], bx1 = ci->bbox[4], by1 = ci->bbox[5];
                // 文字颜色：与背景对比最强的像素色
                int bg_lum = 255;
                if (!cv.bg.empty()) {
                    const int rv = std::stoi(cv.bg.substr(0, 2), nullptr, 16);
                    const int gv = std::stoi(cv.bg.substr(2, 2), nullptr, 16);
                    const int bv = std::stoi(cv.bg.substr(4, 2), nullptr, 16);
                    bg_lum = (rv * 29 + gv * 150 + bv * 77) >> 8;
                }
                int bestc = -1, bestdiff = -1;
                int rr = 0, gg = 0, bb = 0;
                const int sx0 = std::max(0, static_cast<int>(bx0)), sx1 = std::min(img.w - 1, static_cast<int>(bx1));
                const int sy0 = std::max(0, static_cast<int>(by0)), sy1 = std::min(img.h - 1, static_cast<int>(by1));
                for (int y = sy0; y <= sy1; ++y)
                    for (int x = sx0; x <= sx1; ++x) {
                        const uint8_t *p = img.data.data() + (static_cast<size_t>(y) * img.w + x) * 3;
                        const int lum = Lum(x, y);
                        const int diff = std::abs(lum - bg_lum);
                        if (diff > bestdiff) {
                            bestdiff = diff;
                            bestc = lum;
                            rr = p[2]; gg = p[1]; bb = p[0];
                        }
                    }
                if (bestdiff > 60) {
                    cv.fg = Hex(rr, gg, bb);
                    // 饱和处理：深色→000000，浅色→FFFFFF
                    if (bg_lum >= 185) cv.fg = "000000";
                    else cv.fg = "FFFFFF";
                }
                // 文字墨迹行高（用于字号/缩进单位）
                int ink_top = -1, ink_bot = -1;
                for (int y = sy0; y <= sy1; ++y) {
                    bool has = false;
                    for (int x = sx0; x <= sx1 && !has; ++x) {
                        const uint8_t *p = img.data.data() + (static_cast<size_t>(y) * img.w + x) * 3;
                        const int lum = (p[0] * 29 + p[1] * 150 + p[2] * 77) >> 8;
                        if (std::abs(lum - bg_lum) > 60) has = true;
                    }
                    if (has) {
                        if (ink_top < 0) ink_top = y;
                        ink_bot = y;
                    }
                }
                const float ink_h = ink_top >= 0 ? static_cast<float>(ink_bot - ink_top + 1) : 8.0f;
                row_ink_h.push_back(ink_h);
                // 对齐/缩进：文字 bbox 相对单元格矩形
                const float cw = static_cast<float>(x1 - x0);
                const float left_m = bx0 - static_cast<float>(x0);
                const float right_m = static_cast<float>(x1) - bx1;
                const float tw = bx1 - bx0;
                if (std::fabs(left_m - right_m) < 0.14f * cw && left_m > 0.12f * cw && tw < 0.75f * cw) {
                    cv.align = 1;
                } else if (right_m < left_m && right_m < 0.18f * cw && tw < 0.75f * cw) {
                    cv.align = 2;
                } else {
                    cv.align = 0;
                    cv.indent = std::max(0, std::min(6, static_cast<int>(std::lround(left_m / 16.0f))));
                }
                cv.font_pt = 0; // 稍后统一映射
                // 数值单元格默认右对齐（财务表数字右对齐，避免 bbox 居中误判）
                {
                    std::string can, pl;
                    if (ParseNumericText(res->rows[static_cast<size_t>(r)][static_cast<size_t>(c)],
                                         &can, &pl)) {
                        cv.align = 2;
                        cv.indent = 0;
                    }
                }
                // 加粗规则：冒号结尾（分类标题）/合计·总计·小计
                const std::string &txt = res->rows[static_cast<size_t>(r)][static_cast<size_t>(c)];
                const bool ends_colon =
                    txt.size() >= 3 && txt.compare(txt.size() - 3, 3, "：") == 0;
                const bool sum_word = txt.find("合计") != std::string::npos ||
                                      txt.find("总计") != std::string::npos ||
                                      txt.find("小计") != std::string::npos;
                if (ends_colon || sum_word) cv.bold = true;
            }
        }
    }
    // 表头行：检测深色背景行（≥60% 单元格背景亮度 < 128）
    for (int r = 0; r < n_rows; ++r) {
        int dark = 0, tot = 0;
        for (int c = 0; c < n_cols; ++c) {
            const CellVisual &cv = v.cells[static_cast<size_t>(r) * n_cols + static_cast<size_t>(c)];
            if (cv.bg.empty()) continue;
            ++tot;
            const int rv = std::stoi(cv.bg.substr(0, 2), nullptr, 16);
            const int gv = std::stoi(cv.bg.substr(2, 2), nullptr, 16);
            const int bv = std::stoi(cv.bg.substr(4, 2), nullptr, 16);
            if (((rv * 29 + gv * 150 + bv * 77) >> 8) < 180) ++dark;
        }
        if (tot >= std::max(2, n_cols / 2) && dark * 10 >= tot * 6) {
            v.header_row = r;
            break;
        }
    }
    // 字号映射：数据墨迹高中位数 → 10pt；标题（最高行）→ 16pt；表头 11pt；其余按比例
    float med_ink = 8.0f;
    if (!row_ink_h.empty()) {
        std::sort(row_ink_h.begin(), row_ink_h.end());
        med_ink = std::max(1.0f, row_ink_h[row_ink_h.size() / 2]);
    }
    for (int r = 0; r < n_rows; ++r) {
        for (int c = 0; c < n_cols; ++c) {
            CellVisual &cv = v.cells[static_cast<size_t>(r) * n_cols + static_cast<size_t>(c)];
            const bool merged_row = (r == 0);
            if (r == 0) {
                cv.bold = true;
                cv.align = 1;
                cv.font_pt = 16;
            } else if (r == v.header_row) {
                cv.bold = true;
                cv.align = 1;
                cv.font_pt = 11;
            } else if (r < g.grid_r0) {
                cv.font_pt = 9;
            } else {
                cv.font_pt = 10;
            }
            (void)merged_row;
        }
    }
    res->visual = std::move(v);
}

void PostProcessTable(PipelineResult *res, const Image &img) {
    NormalizeNumericCells(res);
    CorrectTableLabels(res);
    if (!res->is_doc) CaptureTableVisual(img, res);
}

// ---- P8.1：det 高框拆行 ----
// det 偶发把上下相邻两行小字并成一个"高框"（如资产负债表右上角
// "会企01表/单位：元" 33px 高框 = 普通行高 2 倍，rec 整框只能读成一个字符）。
// 对高度 ≥1.7×行高中位数的框，按框内水平投影的空白带拆成多行子框
// （子框上下边贴墨迹），再逐行识别，恢复正常行结构。
void SplitTallBoxes(const Image &img, std::vector<ocr::DetBox> *boxes) {
    if (!boxes || boxes->empty()) return;
    std::vector<int> hs;
    hs.reserve(boxes->size());
    for (const auto &b : *boxes) hs.push_back(b.h);
    std::sort(hs.begin(), hs.end());
    const int med = hs[hs.size() / 2];
    if (med <= 0) return;
    const int tall_min = std::max(24, static_cast<int>(med * 1.7f));
    std::vector<ocr::DetBox> out;
    out.reserve(boxes->size() + 4);
    for (const auto &b : *boxes) {
        // 过窄的框（如截图左侧行号栏 1/2 叠框，宽 <4% 图宽）不拆
        if (b.h < tall_min || b.h > 4 * med || b.w <= 0 || b.w * 25 < img.w) {
            out.push_back(b);
            continue;
        }
        const int x0 = std::max(0, b.x), x1 = std::min(img.w, b.x + b.w);
        const int y0 = std::max(0, b.y), y1 = std::min(img.h, b.y + b.h);
        if (x1 <= x0 || y1 <= y0) {
            out.push_back(b);
            continue;
        }
        std::vector<int> rowdark(static_cast<size_t>(y1 - y0), 0);
        for (int y = y0; y < y1; ++y) {
            int d = 0;
            for (int x = x0; x < x1; ++x) {
                const uint8_t *p = img.data.data() + (static_cast<size_t>(y) * img.w + x) * 3;
                const int lum = (p[0] * 29 + p[1] * 150 + p[2] * 77) >> 8;
                if (lum < 150) ++d;
            }
            rowdark[static_cast<size_t>(y - y0)] = d;
        }
        std::vector<std::pair<int, int>> segs; // [a,b) 相对 y0
        int st = -1;
        for (int i = 0; i <= y1 - y0; ++i) {
            const bool ink = i < y1 - y0 && rowdark[static_cast<size_t>(i)] > 0;
            if (ink && st < 0) st = i;
            if (!ink && st >= 0) {
                segs.push_back({st, i});
                st = -1;
            }
        }
        std::vector<std::pair<int, int>> keep;
        const int min_seg = std::max(4, b.h / 5);
        for (const auto &sg : segs)
            if (sg.second - sg.first >= min_seg) keep.push_back(sg);
        if (keep.size() < 2) {
            out.push_back(b);
            continue;
        }
        for (const auto &sg : keep) {
            ocr::DetBox nb = b;
            nb.y = std::max(0, y0 + sg.first - 1);
            nb.h = std::min(img.h, y0 + sg.second + 1) - nb.y;
            out.push_back(nb);
        }
    }
    *boxes = std::move(out);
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
    // P6.2 大图/小字自适应分块：整图缩进 352x640 后文字被压到 ~5px（如 812x746
    // 的 Excel 截图），DBNet 漏检/连框严重。缩放比 < 0.65 时按 2x2 重叠分块
    // 逐块检测再合并（每块文字在 det 输入里放大约 1.8 倍）。
    const float det_scale_full =
        std::min(static_cast<float>(ocr::DetPostprocessor::kDetH) / img.h,
                 static_cast<float>(ocr::DetPostprocessor::kDetW) / img.w);
    const bool use_tiles = det_scale_full < 0.65f && img.w >= 400 && img.h >= 400;
    std::vector<ocr::DetBox> det_boxes;
    const auto t_det = std::chrono::steady_clock::now();
    std::string err;
    if (!use_tiles) {
        std::vector<float> det_in;
        ocr::DetPostprocessor::Preprocess(img, &det_in);
        std::fprintf(stderr, "[trace] det preprocess ok\n");
        std::vector<mslite::Model::OutputBuffer> det_outs;
        if (!det_.Run({{0, det_in.data()}}, &det_outs, &err) || det_outs.empty()) {
            res.error = "det 推理失败: " + err;
            return res;
        }
        std::fprintf(stderr, "[trace] det run ok\n");
        // det 输出 (1,H,W,1)/(1,1,H,W) 都压成 H*W
        const size_t prob_num = det_outs[0].bytes.size() / sizeof(float);
        if (prob_num < static_cast<size_t>(ocr::DetPostprocessor::kDetH) *
                           ocr::DetPostprocessor::kDetW) {
            res.error = "det 输出尺寸异常: " + mslite::ShapeToString(det_outs[0].info);
            return res;
        }
        const ocr::DetOutput det_res = ocr::DetPostprocessor::Postprocess(
            reinterpret_cast<const float *>(det_outs[0].bytes.data()),
            ocr::DetPostprocessor::kDetH, ocr::DetPostprocessor::kDetW, det_scale_full,
            det_scale_full);
        det_boxes = det_res.boxes;
    } else {
        const int nx = std::max(1, (img.w + 699) / 700);
        const int ny = std::max(1, (img.h + 389) / 390);
        const int tw = std::min(img.w, (img.w + nx - 1) / nx + 40);
        const int th = std::min(img.h, (img.h + ny - 1) / ny + 40);
        struct TileBox {
            ocr::DetBox b;
            bool cut = false; // 框贴分块边缘（可能被切断）
        };
        std::vector<TileBox> tbs;
        for (int iy = 0; iy < ny; ++iy) {
            const int ty = ny == 1 ? 0 : iy * (img.h - th) / (ny - 1);
            for (int ix = 0; ix < nx; ++ix) {
                const int tx = nx == 1 ? 0 : ix * (img.w - tw) / (nx - 1);
                const Image tile = imgproc::CropRect(img, tx, ty, tw, th);
                std::vector<float> det_in;
                ocr::DetPostprocessor::Preprocess(tile, &det_in);
                std::vector<mslite::Model::OutputBuffer> det_outs;
                if (!det_.Run({{0, det_in.data()}}, &det_outs, &err) || det_outs.empty()) {
                    res.error = "det 推理失败: " + err;
                    return res;
                }
                const size_t prob_num = det_outs[0].bytes.size() / sizeof(float);
                if (prob_num < static_cast<size_t>(ocr::DetPostprocessor::kDetH) *
                                   ocr::DetPostprocessor::kDetW) {
                    res.error = "det 输出尺寸异常: " + mslite::ShapeToString(det_outs[0].info);
                    return res;
                }
                const float s = std::min(static_cast<float>(ocr::DetPostprocessor::kDetH) / th,
                                         static_cast<float>(ocr::DetPostprocessor::kDetW) / tw);
                const ocr::DetOutput dr = ocr::DetPostprocessor::Postprocess(
                    reinterpret_cast<const float *>(det_outs[0].bytes.data()),
                    ocr::DetPostprocessor::kDetH, ocr::DetPostprocessor::kDetW, s, s);
                for (const ocr::DetBox &b : dr.boxes) {
                    TileBox tb;
                    tb.b = b;
                    tb.b.x += tx;
                    tb.b.y += ty;
                    tb.cut = b.x <= 1 || b.y <= 1 || b.x + b.w >= tw - 1 || b.y + b.h >= th - 1;
                    tbs.push_back(tb);
                }
            }
        }
        // 阅读序排序 + 重叠去重（IoU>0.45 视为同一框；优先保留未被分块边缘切到的）
        std::sort(tbs.begin(), tbs.end(), [](const TileBox &a, const TileBox &b) {
            if (std::fabs(a.b.cy() - b.b.cy()) > 4.0f) return a.b.cy() < b.b.cy();
            return a.b.x < b.b.x;
        });
        std::vector<TileBox> kept;
        for (const TileBox &tb : tbs) {
            bool dup = false;
            for (TileBox &k : kept) {
                const int ix0 = std::max(k.b.x, tb.b.x);
                const int iy0 = std::max(k.b.y, tb.b.y);
                const int ix1 = std::min(k.b.x + k.b.w, tb.b.x + tb.b.w);
                const int iy1 = std::min(k.b.y + k.b.h, tb.b.y + tb.b.h);
                if (ix1 <= ix0 || iy1 <= iy0) continue;
                const float inter = static_cast<float>((ix1 - ix0) * (iy1 - iy0));
                const float uni = static_cast<float>(k.b.w * k.b.h + tb.b.w * tb.b.h) - inter;
                if (uni > 0 && inter / uni > 0.45f) {
                    if (k.cut && !tb.cut) k = tb; // 未被切断的版本更完整
                    dup = true;
                    break;
                }
            }
            if (!dup) kept.push_back(tb);
        }
        det_boxes.reserve(kept.size());
        for (const TileBox &k : kept) det_boxes.push_back(k.b);
    }
    std::fprintf(stderr, "[trace] det post ok, %zu boxes%s\n", det_boxes.size(),
                 use_tiles ? " (tiled)" : "");
    // P8.1：上下相邻两行小字被 det 并成的高框 → 按水平投影拆回多行
    SplitTallBoxes(img, &det_boxes);
    res.detMs =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t_det).count();
    res.n_boxes = static_cast<int>(det_boxes.size());

    // ---- 3. rec（裁剪 + 竖排旋转 + CTC；超宽行走分段识别，P6）----
    std::vector<table::DetRecItem> detrec;
    detrec.reserve(det_boxes.size());
    const auto t_rec = std::chrono::steady_clock::now();
    for (const ocr::DetBox &b : det_boxes) {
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
    if (std::getenv("S2E_BOX_DEBUG")) {
        for (const auto &it : detrec)
            std::fprintf(stderr, "[box] %.0f %.0f %.0f %.0f %s\n", it.x0, it.y0, it.x1, it.y1,
                         it.text.c_str());
    }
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
        PostProcessTable(&res, img);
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
    PostProcessTable(&res, img);
    res.costMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t_all).count();
    return res;
}

} // namespace pipeline
