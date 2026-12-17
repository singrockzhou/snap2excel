// doc_layout.cpp —— 文档模式版面分析实现（见 doc_layout.h）。
#include "doc_layout.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <map>

namespace pipeline {

namespace {

// ---------- 小工具 ----------

bool IsAsciiAlnum(char c) {
    return std::isdigit(static_cast<unsigned char>(c)) || std::isalpha(static_cast<unsigned char>(c));
}

/** 两段文本拼接（同一逻辑行/段落内）：两侧均为 ASCII 字母数字时插空格
 *  （英文词界），中文直接连（det 块间隙不代表字符间隙）。 */
std::string JoinRunText(const std::string &a, const std::string &b) {
    if (a.empty()) return b;
    if (b.empty()) return a;
    const bool need_space = IsAsciiAlnum(a.back()) && IsAsciiAlnum(b.front());
    std::string out = a;
    if (need_space) out += ' ';
    out += b;
    return out;
}

bool StartsWith(const std::string &s, const std::string &p) {
    return s.size() >= p.size() && s.compare(0, p.size(), p) == 0;
}

// 中文序号开头（"一、""（一）"）——节标题特征（区别于数字列表项）
bool IsChapterStart(const std::string &text) {
    static const char *const kCn[] = {"一、", "二、", "三、", "四、", "五、", "六、",
                                      "七、", "八、", "九、", "十、",
                                      "（一）", "（二）", "（三）", "（四）", "（五）",
                                      "（六）", "（七）", "（八）", "（九）", "（十）",
                                      "(一)", "(二)", "(三)", "(四)", "(五)"};
    for (const char *p : kCn)
        if (StartsWith(text, p)) return true;
    return false;
}

// 结构性开头（编号/项目符号）：命中则该行强制开启新段落
bool IsStructuralStart(const std::string &text) {
    if (text.size() < 2) return false;
    // 项目符号
    static const char *const kSym[] = {"•", "·", "●", "○", "▪", "◦", "- ", "– ", "* "};
    for (const char *p : kSym)
        if (StartsWith(text, p)) return true;
    // 阿拉伯数字编号：1. / 1．/ 1、 / 12.（编号后须非字母数字，避免 "2026.08" 误判）
    size_t i = 0;
    while (i < text.size() && text[i] >= '0' && text[i] <= '9') ++i;
    if (i >= 1 && i <= 3 && i < text.size()) {
        // 分隔符：半角点 / 全角点（EF BC 8E）/ 顿号（E3 80 81）
        const bool sep =
            text[i] == '.' ||
            (i + 3 <= text.size() && (text.compare(i, 3, "．") == 0 || text.compare(i, 3, "、") == 0));
        const size_t after = text[i] == '.' ? i + 1 : i + 3;
        if (sep && (after >= text.size() || !IsAsciiAlnum(text[after]))) return true;
    }
    // （1）/(1)
    static const char *const kParenNum[] = {"（1）", "（2）", "（3）", "（4）", "（5）",
                                            "(1)",  "(2)",  "(3)",  "(4)",  "(5)"};
    for (const char *p : kParenNum)
        if (StartsWith(text, p)) return true;
    return IsChapterStart(text);
}

float Median(std::vector<float> v) {
    if (v.empty()) return 0;
    std::sort(v.begin(), v.end());
    const size_t n = v.size();
    return n % 2 ? v[n / 2] : (v[n / 2 - 1] + v[n / 2]) / 2;
}

// 段尾终结标点（。？！；.!?;）——非终结说明句子被截断，折行需并入
bool EndsWithTerminator(const std::string &t) {
    if (t.empty()) return true;
    static const char *const kEnd[] = {"。", "！", "？", "；", ".", "!", "?", ";"};
    for (const char *p : kEnd) {
        const size_t n = std::char_traits<char>::length(p);
        if (t.size() >= n && t.compare(t.size() - n, n, p) == 0) return true;
    }
    return false;
}

// 句末终结标点（不含分号：分号后仍可能是同一 bullet 的续行）
bool EndsWithSentenceEnd(const std::string &t) {
    if (t.empty()) return true;
    static const char *const kEnd[] = {"。", "！", "？", ".", "!", "?"};
    for (const char *p : kEnd) {
        const size_t n = std::char_traits<char>::length(p);
        if (t.size() >= n && t.compare(t.size() - n, n, p) == 0) return true;
    }
    return false;
}

// 逻辑行（同 y 文本块聚合）
struct DocLine {
    std::string text;
    float x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    float h = 0; // 行高（组内最大）
};

/** 行聚类：同 cy 文本块归入同一逻辑行，组内按 x0 排序拼接（保序）。 */
void ClusterLines(const std::vector<table::DetRecItem> &items, std::vector<DocLine> *out) {
    out->clear();
    std::vector<const table::DetRecItem *> valid;
    for (const auto &it : items)
        if (!it.text.empty() && it.x1 > it.x0 && it.y1 > it.y0) valid.push_back(&it);
    if (valid.empty()) return;

    std::sort(valid.begin(), valid.end(),
              [](const table::DetRecItem *a, const table::DetRecItem *b) { return a->cy < b->cy; });
    std::vector<const table::DetRecItem *> group;
    auto FlushGroup = [&]() {
        if (group.empty()) return;
        std::sort(group.begin(), group.end(),
                  [](const table::DetRecItem *a, const table::DetRecItem *b) {
                      return a->x0 < b->x0;
                  });
        DocLine l;
        bool first = true;
        for (const auto *it : group) {
            l.text = JoinRunText(l.text, it->text);
            if (first) {
                // 首块直接赋值（min/max 会与 0 初值比较）
                l.x0 = it->x0;
                l.y0 = it->y0;
                l.x1 = it->x1;
                l.y1 = it->y1;
                l.h = it->y1 - it->y0;
                first = false;
            } else {
                l.x0 = std::min(l.x0, it->x0);
                l.y0 = std::min(l.y0, it->y0);
                l.x1 = std::max(l.x1, it->x1);
                l.y1 = std::max(l.y1, it->y1);
                l.h = std::max(l.h, it->y1 - it->y0);
            }
        }
        out->push_back(std::move(l));
        group.clear();
    };
    for (const auto *it : valid) {
        if (!group.empty()) {
            float cy_sum = 0, h_max = 0;
            for (const auto *g : group) {
                cy_sum += g->cy;
                h_max = std::max(h_max, g->y1 - g->y0);
            }
            const float gcy = cy_sum / static_cast<float>(group.size());
            if (std::fabs(it->cy - gcy) < 0.6f * std::max(it->y1 - it->y0, h_max)) {
                group.push_back(it);
                continue;
            }
            FlushGroup();
        }
        group.push_back(it);
    }
    FlushGroup();

    std::sort(out->begin(), out->end(),
              [](const DocLine &a, const DocLine &b) { return a.y0 < b.y0; });
}

} // namespace

// ---------- 判定 ----------

bool IsDocLayout(const table::StructureResult &s, const std::vector<table::DetRecItem> &items,
                 int img_w) {
    if (s.n_cols <= 1) return true; // 单列"表格"必为文档
    if (items.size() < 6 || img_w <= 0) return false;
    // 左对齐聚焦度：x0 直方图（bin 宽 4% 图宽）最大 bin 占比；
    // 文档的绝大多数文本块左对齐（正文+折行缩进集中在 1~2 个列位），
    // 真表格各列 x0 分散在多个列位。
    const float bin = std::max(8.0f, img_w * 0.04f);
    std::map<int, int> hist;
    for (const auto &it : items) ++hist[static_cast<int>(it.x0 / bin)];
    int top = 0;
    for (const auto &kv : hist) top = std::max(top, kv.second);
    const double focus = static_cast<double>(top) / static_cast<double>(items.size());
    return s.cells.size() < items.size() / 2 && focus >= 0.55;
}

// ---------- 行聚类 + 段落合并 + 分类 ----------

void BuildParagraphs(const std::vector<table::DetRecItem> &items, int img_w,
                     std::vector<DocParagraph> *out) {
    out->clear();
    if (items.empty()) return;

    // ---- 1. 行聚类（同 y 聚合、组内按 x 排序拼接） ----
    std::vector<DocLine> lines;
    ClusterLines(items, &lines);
    if (lines.empty()) return;

    // ---- 2. 正文行高中位数（分类与合并阈值依据） ----
    std::vector<float> hs;
    hs.reserve(lines.size());
    for (const DocLine &l : lines) hs.push_back(l.h);
    const float body_h = std::max(Median(hs), 1.0f);

    // ---- 3. 折行合并成段落 ----
    //   合并条件：下一行不以编号/符号开头（结构性开头强制新段）
    //             且行距不超 2.3 倍正文行高（句子列表行距大但有序号断段，
    //             规划书 bullet 折行行距 ~2 倍行高，需合并）
    //             且不向左回退（折行/悬挂缩进）。
    std::vector<DocLine> paras;
    DocLine cur = lines[0];
    for (size_t i = 1; i < lines.size(); ++i) {
        const DocLine &nx = lines[i];
        const float gap = nx.y0 - cur.y0; // top-to-top 行距
        // 前段尾是终结标点（。？！;）→ 只按行距收；非终结（折行被截）→ 放宽；
        // 大标题行（TITLE 级字号）永不放宽（标题+副标题不吸并）
        const bool cur_open = !EndsWithTerminator(cur.text) && cur.h < 1.3f * body_h;
        // 字号相近才合并（标题与副标题层级不同不吸并）
        const float hd = std::fabs(nx.h - cur.h);
        const bool same_scale = hd <= 0.35f * std::max(nx.h, cur.h);
        // 前段已终结且下一行明显右缩进（如中文句下方的英文译文行）→ 保留
        // 独立段落（换行与缩进与原图一致，不与上句粘连）
        const bool indented_block = EndsWithSentenceEnd(cur.text) &&
                                    nx.x0 > cur.x0 + 0.8f * body_h;
        const bool merge = !IsStructuralStart(nx.text) && same_scale && !indented_block &&
                           (gap < 2.3f * body_h || cur_open) &&
                           nx.x0 >= cur.x0 - 0.3f * body_h;
        if (merge) {
            cur.text = JoinRunText(cur.text, nx.text);
            cur.x1 = std::max(cur.x1, nx.x1);
            cur.y1 = std::max(cur.y1, nx.y1);
            cur.h = std::max(cur.h, nx.h);
        } else {
            paras.push_back(cur);
            cur = nx;
        }
    }
    paras.push_back(cur);

    // ---- 4. 层级分类（字号/居中/编号特征） ----
    int para_idx = 0;
    for (const DocLine &p : paras) {
        if (p.text.empty()) continue;
        DocParagraph dp;
        dp.text = p.text;
        dp.x0 = p.x0;
        dp.y0 = p.y0;
        dp.x1 = p.x1;
        dp.y1 = p.y1;
        dp.height = p.h;
        const float cx = (p.x0 + p.x1) / 2;
        const bool centered = img_w > 0 && std::fabs(cx - img_w / 2.0f) < img_w * 0.12f;
        // 短文本统计（字符数）
        int n_chars = 0;
        for (size_t b = 0; b < p.text.size();) {
            const unsigned char c0 = static_cast<unsigned char>(p.text[b]);
            b += c0 < 0x80 ? 1 : c0 >= 0xF0 ? 4 : c0 >= 0xE0 ? 3 : c0 >= 0xC0 ? 2 : 1;
            ++n_chars;
        }
        if (p.h >= 1.3f * body_h) {
            dp.type = DOC_TITLE; // 大标题（字号显著大于正文，通常居中）
        } else if (para_idx == 0 && centered && n_chars <= 40 && !IsStructuralStart(p.text)) {
            dp.type = DOC_TITLE; // 顶部首段居中短文本 = 标题（字号不显著时兜底）
        } else if (p.h >= 1.08f * body_h && centered && n_chars <= 30 &&
                   !IsStructuralStart(p.text)) {
            dp.type = DOC_SUBTITLE; // 次大字号且水平居中的短文本（长行满宽不算居中）
        } else if (IsChapterStart(p.text)) {
            dp.type = DOC_HEADING; // 节标题（"一、"）
        } else if (IsStructuralStart(p.text)) {
            dp.type = DOC_LIST; // 列表项（数字编号/项目符号）
        } else {
            dp.type = DOC_BODY;
        }
        out->push_back(std::move(dp));
        ++para_idx;
    }
}

// ---------- 几何网格重建兜底（P6.2：表头锚定列 + 截图 UI 过滤 + 标题合并）----------

bool RebuildGridByGeometry(const std::vector<table::DetRecItem> &items, int img_w,
                           std::vector<std::vector<std::string>> *rows,
                           std::vector<CellInfo> *cells, int *n_cols) {
    rows->clear();
    cells->clear();
    *n_cols = 0;
    if (items.empty() || img_w <= 0) return false;

    // ---- 1. 行聚类 ----
    std::vector<DocLine> lines;
    ClusterLines(items, &lines);
    if (lines.size() < 3) return false;

    float img_h = 0;
    for (const auto &it : items) img_h = std::max(img_h, it.y1);
    if (img_h <= 0) return false;

    // ---- 2. 文本块归行 ----
    // 过滤截图左侧行号残渣：极窄（<2% 图宽）的纯数字块（Excel 行号栏）
    auto IsPureInt = [](const std::string &t) {
        if (t.empty()) return false;
        size_t i = 0;
        while (i < t.size() && t[i] >= '0' && t[i] <= '9') ++i;
        if (i == 0) return false;
        // 允许尾部 ".0"（rec 把整数读成 11.0）
        while (i < t.size()) {
            if (t[i] != '.' && t[i] != '0') return false;
            ++i;
        }
        return true;
    };
    auto IsGutterDigit = [img_w, &IsPureInt](const table::DetRecItem &it) {
        if (it.x1 - it.x0 >= 0.02f * static_cast<float>(img_w)) return false;
        return IsPureInt(it.text);
    };
    // 右上角单个 ASCII 字母残渣（截图列标边缘）
    auto IsEdgeLetter = [img_w](const table::DetRecItem &it) {
        if (it.text.size() != 1) return false;
        const unsigned char c = static_cast<unsigned char>(it.text[0]);
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'))) return false;
        return it.x0 > 0.85f * static_cast<float>(img_w);
    };
    std::vector<const table::DetRecItem *> valid;
    for (const auto &it : items)
        if (!it.text.empty() && it.x1 > it.x0 && it.y1 > it.y0 && !IsGutterDigit(it) &&
            !IsEdgeLetter(it))
            valid.push_back(&it);
    if (valid.empty()) return false;
    std::vector<std::vector<const table::DetRecItem *>> row_items(lines.size());
    for (const auto *it : valid) {
        int best_r = -1;
        float best_ov = 0;
        for (size_t ri = 0; ri < lines.size(); ++ri) {
            const float ov = std::min(it->y1, lines[ri].y1) - std::max(it->y0, lines[ri].y0);
            if (ov > best_ov) {
                best_ov = ov;
                best_r = static_cast<int>(ri);
            }
        }
        if (best_r >= 0 && best_ov > 0) row_items[static_cast<size_t>(best_r)].push_back(it);
    }

    // ---- 3. 过滤截图 UI 杂项行：顶部 ≤12% 且含 ≥2 个 ≤3 字符 ASCII 短块
    //        （Excel 公式栏 "A1 < @ fx 资产负债表"、列标 "A B C D"）----
    auto IsShortAscii = [](const std::string &t) {
        if (t.empty() || t.size() > 3) return false;
        for (const unsigned char c : t)
            if (c >= 0x80) return false;
        return true;
    };
    std::vector<bool> row_drop(lines.size(), false);
    for (size_t ri = 0; ri < lines.size(); ++ri) {
        if (row_items[ri].empty() || lines[ri].y0 >= 0.12f * img_h) continue;
        int short_n = 0;
        for (const auto *it : row_items[ri])
            if (IsShortAscii(it->text)) ++short_n;
        if (short_n >= 2) row_drop[ri] = true;
    }

    // 同一格被拆成多块（如"负"+"负量和净资产"）→ 取更长文本
    auto MergeOverlap = [](std::vector<const table::DetRecItem *> v) {
        std::sort(v.begin(), v.end(),
                  [](const table::DetRecItem *a, const table::DetRecItem *b) {
                      return a->x0 < b->x0;
                  });
        std::vector<const table::DetRecItem *> out;
        for (const auto *it : v) {
            if (!out.empty()) {
                const table::DetRecItem *p = out.back();
                const float ov = std::min(p->x1, it->x1) - std::max(p->x0, it->x0);
                const float mn = std::min(p->x1 - p->x0, it->x1 - it->x0);
                if (ov > 0.5f * mn) {
                    if (it->text.size() > p->text.size()) out.back() = it;
                    continue;
                }
            }
            out.push_back(it);
        }
        return out;
    };

    // ---- 4. 表头行锚定列：顶部 60% 内、非 UI 行、单元格数最多者 ----
    // 列边界 = 相邻表头单元格 x 外缘中点；数据按中心 x 落列——
    // 数字列右对齐（x0 随数字宽度浮动）也能正确归列（旧 x0 聚类做不到）。
    // 门控：表头单元格须为短标签（均值 ≤10 字），否则视为文档版式返回 false。
    int hdr = -1;
    int hdr_n = 0;
    for (size_t ri = 0; ri < lines.size(); ++ri) {
        if (row_drop[ri] || row_items[ri].empty()) continue;
        if (lines[ri].y0 > 0.6f * img_h) continue;
        const int n = static_cast<int>(MergeOverlap(row_items[ri]).size());
        if (n > hdr_n) {
            hdr_n = n;
            hdr = static_cast<int>(ri);
        }
    }
    if (hdr < 0 || hdr_n < 2) return false;
    std::vector<const table::DetRecItem *> hcols =
        MergeOverlap(row_items[static_cast<size_t>(hdr)]);
    if (hcols.size() < 2 || hcols.size() > 30) return false;
    float hdr_avg_len = 0;
    for (const auto *it : hcols) hdr_avg_len += static_cast<float>(it->text.size());
    hdr_avg_len /= static_cast<float>(hcols.size());
    if (hdr_avg_len > 30.0f) return false; // 表头是长句 → 文档版式
    const int n_cols_v = static_cast<int>(hcols.size());
    int n_cols_eff = n_cols_v;
    std::vector<float> bounds;
    bounds.push_back(-1e9f);
    for (size_t i = 1; i < hcols.size(); ++i)
        bounds.push_back((hcols[i - 1]->x1 + hcols[i]->x0) / 2.0f);
    bounds.push_back(1e9f);

    // ---- 5. 逐行归列（中心 x 落列区间；同格多块取更长文本）----
    std::vector<std::vector<const table::DetRecItem *>> grid(lines.size());
    int placed = 0;
    for (size_t ri = 0; ri < lines.size(); ++ri) {
        if (row_drop[ri]) continue;
        grid[ri].assign(hcols.size(), nullptr);
        for (const auto *it : row_items[ri]) {
            const float cx = (it->x0 + it->x1) / 2.0f;
            size_t c = 0;
            for (size_t k = 0; k < hcols.size(); ++k) {
                if (cx >= bounds[k] && cx < bounds[k + 1]) {
                    c = k;
                    break;
                }
            }
            auto &slot = grid[ri][c];
            if (slot == nullptr || it->text.size() > slot->text.size()) slot = it;
            ++placed;
        }
    }
    // 平均每行块数 ≥ 1.5（句子/段落列表每行 1 块，不触发本兜底）
    if (placed * 2 < static_cast<int>(lines.size()) * 3) return false;
    // 至少 2 列填充率 ≥ 30%（真表格的列有稳定内容；文档版式列填充稀疏）
    int col_ok = 0;
    const int n_rows_all = static_cast<int>(lines.size());
    for (int ci = 0; ci < n_cols_v; ++ci) {
        int fill = 0;
        for (size_t ri = 0; ri < lines.size(); ++ri)
            if (!row_drop[ri] && grid[ri][static_cast<size_t>(ci)] != nullptr) ++fill;
        if (fill * 10 >= n_rows_all * 3) ++col_ok;
    }
    if (col_ok < 2) return false;

    // ---- 5b. 丢弃截图左侧行号栏列：第 0 列非空单元全为纯数字且严格递增（首值 ≤3）----
    {
        std::vector<int> seq;
        bool all_digits = true;
        int nz = 0;
        for (size_t ri = 0; ri < lines.size(); ++ri) {
            if (row_drop[ri]) continue;
            const table::DetRecItem *it = grid[ri][0];
            if (!it) continue;
            ++nz;
            if (!IsPureInt(it->text)) {
                all_digits = false;
                break;
            }
            seq.push_back(std::atoi(it->text.c_str()));
        }
        bool asc = all_digits && nz >= 5 && seq.front() <= 3;
        for (size_t k = 1; asc && k < seq.size(); ++k)
            if (seq[k] <= seq[k - 1]) asc = false;
        if (asc) {
            for (size_t ri = 0; ri < lines.size(); ++ri) {
                if (row_drop[ri]) continue;
                grid[ri].erase(grid[ri].begin());
            }
            hcols.erase(hcols.begin());
            bounds.erase(bounds.begin() + 1);
            --n_cols_eff;
        }
    }

    // ---- 6. 数字列空格清理：纯数字/符号串去掉识别引入的空格 ----
    auto CleanNumeric = [](const std::string &s) {
        bool all_num = !s.empty();
        bool has_digit = false;
        for (const unsigned char c : s) {
            if (c >= '0' && c <= '9') has_digit = true;
            else if (c != '.' && c != ',' && c != ' ' && c != '-' && c != '+' && c != '%' &&
                     c != '(' && c != ')' && c != '/' && c != ':')
                all_num = false;
        }
        if (!all_num || !has_digit) return s;
        std::string t;
        for (const char c : s)
            if (c != ' ') t += c;
        return t;
    };

    // ---- 7. 输出：跳过 UI 行与空行；单块宽行（跨全表标题）合并为 colspan=n_cols ----
    int out_r = 0;
    for (size_t ri = 0; ri < lines.size(); ++ri) {
        if (row_drop[ri]) continue;
        int non_empty = 0;
        const table::DetRecItem *only = nullptr;
        for (const auto *it : grid[ri])
            if (it) {
                ++non_empty;
                only = it;
            }
        if (non_empty == 0) continue;
        // 单块宽行或居中单块行（跨全表标题，如"资产负债表"）→ 合并整行
        bool centered_title = false;
        if (non_empty == 1 && only != nullptr) {
            const float cx = (only->x0 + only->x1) / 2.0f;
            centered_title = std::fabs(cx - img_w / 2.0f) < 0.10f * static_cast<float>(img_w);
        }
        const bool wide_title =
            non_empty == 1 && only != nullptr &&
            ((only->x1 - only->x0) > 0.5f * static_cast<float>(img_w) || centered_title);
        std::vector<std::string> row(static_cast<size_t>(n_cols_eff));
        if (wide_title) {
            const std::string txt = CleanNumeric(only->text);
            row[0] = txt;
            CellInfo c;
            c.row = out_r;
            c.col = 0;
            c.colspan = n_cols_eff;
            c.text = txt;
            c.bbox = {only->x0, only->y0, only->x1, only->y0, only->x1, only->y1, only->x0, only->y1};
            cells->push_back(std::move(c));
        } else {
            for (int ci = 0; ci < n_cols_eff; ++ci) {
                const table::DetRecItem *it = grid[ri][static_cast<size_t>(ci)];
                if (!it) continue;
                const std::string txt = CleanNumeric(it->text);
                row[static_cast<size_t>(ci)] = txt;
                CellInfo c;
                c.row = out_r;
                c.col = ci;
                c.text = txt;
                c.bbox = {it->x0, it->y0, it->x1, it->y0, it->x1, it->y1, it->x0, it->y1};
                cells->push_back(std::move(c));
            }
        }
        rows->push_back(std::move(row));
        ++out_r;
    }
    if (rows->size() < 2) return false;
    *n_cols = n_cols_eff;
    return true;
}

} // namespace pipeline
