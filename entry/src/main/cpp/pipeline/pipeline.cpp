// pipeline.cpp —— 表格识别流水线总控实现（见 pipeline.h）。
#include "pipeline.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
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

bool RecOncePos(mslite::Model &rec, const Image &crop, const std::vector<std::string> &charset,
                std::vector<RecPosChar> *chars, int *rw, int *t_len, std::string *err) {
    std::vector<float> in;
    int rw_local = 0;
    ocr::RecPostprocessor::Preprocess(crop, &in, &rw_local);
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
            } else if (idx == static_cast<int>(charset.size())) {
                // 空格类（use_space_char）：保留位置，供英文词间距与分段拼接
                RecPosChar rc;
                rc.ch = " ";
                rc.t = static_cast<float>(t) + 0.5f;
                chars->push_back(std::move(rc));
            }
        }
        prev = b;
        prev_char = b;
    }
    if (rw) *rw = rw_local;
    if (t_len) *t_len = T;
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
        if (!RecOncePos(rec, seg, charset, &s.chars, &s.content_w, &s.t_len, err)) return "";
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
    res.costMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t_all).count();
    return res;
}

} // namespace pipeline
