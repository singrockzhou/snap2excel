// table_export.cpp —— 导出实现（见 table_export.h）。
//
// P5b 变更：
//   1. XLSX/DOCX 支持合并单元格（colspan/rowspan）：
//      XLSX 写 <mergeCells>；DOCX 写 <w:gridSpan>/<w:vMerge>；
//   2. PDF 升级为 libharu 矢量还原：按识别 bbox 重绘表格边框 + 中文矢量文本
//      （运行时加载系统 TrueType 字体嵌入子集，UTF-8 编码 / Identity-H），
//      无可用字体或无 bbox 时降级为原截图 JPEG 嵌入页（保留旧行为）。
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb_image_write.h"

#include "table_export.h"
#include "imgproc.h"
#include "hpdf.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cmath>
#include <map>
#include <set>
#include <vector>

namespace pipeline {

// ============================ 最小 ZIP writer ============================
// STORE（不压缩）+ CRC32，产物 Excel/WPS/Word 均接受（xlsx/docx 规范允许 stored 条目）。

namespace {

uint32_t Crc32(const uint8_t *data, size_t len) {
    static uint32_t table[256];
    static bool init = false;
    if (!init) {
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            table[i] = c;
        }
        init = true;
    }
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; ++i) crc = table[(crc ^ data[i]) & 0xFF] ^ (crc >> 8);
    return crc ^ 0xFFFFFFFFu;
}

struct ZipEntry {
    std::string name;
    uint32_t crc = 0, size = 0, offset = 0;
};

class ZipWriter {
public:
    explicit ZipWriter(const std::string &path) : path_(path) {}

    bool Add(const std::string &name, const std::string &data) {
        ZipEntry e;
        e.name = name;
        e.size = static_cast<uint32_t>(data.size());
        e.crc = Crc32(reinterpret_cast<const uint8_t *>(data.data()), data.size());
        e.offset = static_cast<uint32_t>(buf_.size());
        // local file header
        Put32(0x04034b50);
        Put16(20);      // version needed
        Put16(0);       // flags
        Put16(0);       // method: STORE
        Put16(0);       // mod time
        Put16(0x21);    // mod date (1980-01-01 合法占位)
        Put32(e.crc);
        Put32(e.size);
        Put32(e.size);
        Put16(static_cast<uint16_t>(name.size()));
        Put16(0);       // extra len
        buf_.append(name);
        buf_.append(data);
        entries_.push_back(e);
        return true;
    }

    bool Finish(std::string *err) {
        const uint32_t cd_start = static_cast<uint32_t>(buf_.size());
        for (const ZipEntry &e : entries_) {
            Put32(0x02014b50);
            Put16(20); Put16(20);
            Put16(0); Put16(0); Put16(0); Put16(0x21);
            Put32(e.crc); Put32(e.size); Put32(e.size);
            Put16(static_cast<uint16_t>(e.name.size()));
            Put16(0); Put16(0); Put16(0); Put16(0);
            Put32(0);           // external attr
            Put32(e.offset);
            buf_.append(e.name);
        }
        const uint32_t cd_size = static_cast<uint32_t>(buf_.size()) - cd_start;
        Put32(0x06054b50);  // EOCD
        Put16(0); Put16(0);
        Put16(static_cast<uint16_t>(entries_.size()));
        Put16(static_cast<uint16_t>(entries_.size()));
        Put32(cd_size);
        Put32(cd_start);
        Put16(0);
        FILE *f = std::fopen(path_.c_str(), "wb");
        if (!f) {
            if (err) *err = "无法创建文件: " + path_;
            return false;
        }
        const bool ok = buf_.size() == std::fwrite(buf_.data(), 1, buf_.size(), f);
        std::fclose(f);
        if (!ok && err) *err = "写文件失败: " + path_;
        return ok;
    }

private:
    void Put16(uint16_t v) { buf_.append(std::string(1, static_cast<char>(v & 0xFF))).append(1, static_cast<char>(v >> 8)); }
    void Put32(uint32_t v) {
        for (int i = 0; i < 4; ++i) buf_.append(1, static_cast<char>((v >> (8 * i)) & 0xFF));
    }
    std::string path_;
    std::string buf_;
    std::vector<ZipEntry> entries_;
};

std::string XmlEscape(const std::string &s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        switch (c) {
            case '&': out += "&amp;"; break;
            case '<': out += "&lt;"; break;
            case '>': out += "&gt;"; break;
            case '"': out += "&quot;"; break;
            case '\'': out += "&apos;"; break;
            default: out += c;
        }
    }
    return out;
}

// A1 式列引用（1-based 列号）
std::string ColRef(int col) {
    std::string s;
    while (col > 0) {
        const int rem = (col - 1) % 26;
        s.insert(s.begin(), static_cast<char>('A' + rem));
        col = (col - 1) / 26;
    }
    return s;
}

bool IsNumberCell(const std::string &s, double *val) {
    if (s.empty() || s.size() > 15) return false;
    size_t i = 0;
    if (s[0] == '-' || s[0] == '+') i = 1;
    int digits = 0, dots = 0;
    for (; i < s.size(); ++i) {
        if (s[i] >= '0' && s[i] <= '9') { ++digits; continue; }
        if (s[i] == '.' && ++dots == 1) continue;
        return false;
    }
    if (digits == 0) return false;
    if (val) *val = std::atof(s.c_str());
    return true;
}

// 清单4：纯数字长串（无符号、无小数点、8 位以上）——手机号/单号/卡号类标识
bool IsDigitRun(const std::string &s) {
    if (s.size() < 8) return false;
    for (char c : s)
        if (c < '0' || c > '9') return false;
    return true;
}

// 按列语义判定"文本列"：≥60% 非空值为纯数字长串（≥8 位）→ 视为 ID 列
// （手机号/单号/卡号）整列按文本写，避免 Excel 科学计数法。中文表头
// （如"电话/单号"）不是数字串但不参与否决——占比口径天然兼容表头行。
// 金额列（带小数点或短整数）不受影响，保持数值语义。
std::set<int> ComputeTextColumns(const PipelineResult &r) {
    std::set<int> out;
    for (int c = 0; c < r.cols; ++c) {
        int n_value = 0, n_digits = 0;
        for (const auto &row : r.rows) {
            const std::string v =
                c < static_cast<int>(row.size()) ? row[static_cast<size_t>(c)] : std::string();
            if (v.empty()) continue;
            ++n_value;
            if (IsDigitRun(v)) ++n_digits;
        }
        if (n_value > 0 && n_digits * 100 >= n_value * 60) out.insert(c);
    }
    return out;
}

// ============================ 合并信息展开 ============================
// 从锚点单元格列表构建 (row,col) → span 映射；同时标记覆盖类型：
//   type 0 = 空位；1 = 同行被 colspan 覆盖（DOCX 中随锚点 gridSpan 隐去）；
//   2 = 被上方单元格 rowspan 纵向覆盖（DOCX 中需补 <w:vMerge/> 续格）。
struct AnchorSpan {
    int rowspan = 1, colspan = 1;
};
struct CoverInfo {
    int type = 0;
    int colspan = 1; // type 2 时记录原锚点 colspan（续格需带同样 gridSpan）
};

void BuildSpanMaps(const PipelineResult &r, std::map<std::pair<int, int>, AnchorSpan> *anchors,
                   std::map<std::pair<int, int>, CoverInfo> *covers) {
    for (const CellInfo &c : r.cells) {
        (*anchors)[{c.row, c.col}] = AnchorSpan{c.rowspan, c.colspan};
        for (int dr = 0; dr < c.rowspan; ++dr) {
            for (int dc = 0; dc < c.colspan; ++dc) {
                if (dr == 0 && dc == 0) continue;
                CoverInfo cv;
                cv.type = (dr == 0) ? 1 : 2;
                cv.colspan = c.colspan;
                (*covers)[{c.row + dr, c.col + dc}] = cv;
            }
        }
    }
}

// ============================ XLSX ============================

bool ExportXlsx(const PipelineResult &r, const std::string &path, std::string *err) {
    ZipWriter zip(path);
    const std::string ct =
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
        "<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\">"
        "<Default Extension=\"rels\" ContentType=\"application/vnd.openxmlformats-package.relationships+xml\"/>"
        "<Default Extension=\"xml\" ContentType=\"application/xml\"/>"
        "<Override PartName=\"/xl/workbook.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.spreadsheetml.sheet.main+xml\"/>"
        "<Override PartName=\"/xl/worksheets/sheet1.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.spreadsheetml.worksheet+xml\"/>"
        "</Types>";
    const std::string rels =
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
        "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
        "<Relationship Id=\"rId1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument\" Target=\"xl/workbook.xml\"/>"
        "</Relationships>";
    const std::string wb =
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
        "<workbook xmlns=\"http://schemas.openxmlformats.org/spreadsheetml/2006/main\""
        " xmlns:r=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships\">"
        "<sheets><sheet name=\"Table\" sheetId=\"1\" r:id=\"rId1\"/></sheets></workbook>";
    const std::string wbrels =
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
        "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
        "<Relationship Id=\"rId1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/worksheet\" Target=\"worksheets/sheet1.xml\"/>"
        "</Relationships>";

    const int n_cols = r.cols > 0 ? r.cols : 1;
    const size_t n_rows = r.rows.size() > 0 ? r.rows.size() : 1;
    // 清单4：整列纯数字长串按文本写（列语义判定，见 ComputeTextColumns）
    const std::set<int> text_cols = ComputeTextColumns(r);
    std::string sh = "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
                     "<worksheet xmlns=\"http://schemas.openxmlformats.org/spreadsheetml/2006/main\">"
                     "<dimension ref=\"A1:" + ColRef(n_cols) + std::to_string(n_rows) + "\"/><sheetData>";
    for (size_t ri = 0; ri < r.rows.size(); ++ri) {
        sh += "<row r=\"" + std::to_string(ri + 1) + "\">";
        for (size_t ci = 0; ci < r.rows[ri].size() && ci < static_cast<size_t>(n_cols); ++ci) {
            const std::string &cell = r.rows[ri][ci];
            // 稠密网格中被合并覆盖的位置为空串，天然跳过；合并语义由 mergeCells 表达
            const std::string ref = ColRef(static_cast<int>(ci) + 1) + std::to_string(ri + 1);
            double num = 0;
            if (text_cols.count(static_cast<int>(ci)) == 0 && IsNumberCell(cell, &num)) {
                sh += "<c r=\"" + ref + "\"><v>" + cell + "</v></c>";
            } else if (!cell.empty()) {
                sh += "<c r=\"" + ref + "\" t=\"inlineStr\"><is><t xml:space=\"preserve\">" +
                      XmlEscape(cell) + "</t></is></c>";
            }
        }
        sh += "</row>";
    }
    sh += "</sheetData>";

    // 合并单元格（P5b）：仅记录锚点引用区间，被覆盖格不写值（Excel/WPS 规范口径）
    std::map<std::pair<int, int>, AnchorSpan> anchors;
    std::map<std::pair<int, int>, CoverInfo> covers;
    BuildSpanMaps(r, &anchors, &covers);
    if (!anchors.empty()) {
        std::string merges;
        int count = 0;
        for (const auto &kv : anchors) {
            if (kv.second.rowspan <= 1 && kv.second.colspan <= 1) continue;
            // A1 引用体系是 1-based；cells 内部坐标是 0-based
            const int rs = kv.first.first + 1, cs = kv.first.second + 1;
            int re = rs + kv.second.rowspan - 1, ce = cs + kv.second.colspan - 1;
            if (rs > static_cast<int>(n_rows) || cs > n_cols) continue;
            if (ce > n_cols) ce = n_cols;
            if (re > static_cast<int>(n_rows)) re = static_cast<int>(n_rows);
            merges += "<mergeCell ref=\"" + ColRef(cs) + std::to_string(rs) + ":" +
                      ColRef(ce) + std::to_string(re) + "\"/>";
            ++count;
        }
        if (count > 0)
            sh += "<mergeCells count=\"" + std::to_string(count) + "\">" + merges + "</mergeCells>";
    }
    sh += "</worksheet>";

    zip.Add("[Content_Types].xml", ct);
    zip.Add("_rels/.rels", rels);
    zip.Add("xl/workbook.xml", wb);
    zip.Add("xl/_rels/workbook.xml.rels", wbrels);
    zip.Add("xl/worksheets/sheet1.xml", sh);
    return zip.Finish(err);
}

// ============================ DOCX ============================

// 文档模式（P6）段落样式：字号半点（w:sz），标题居中、节标题加粗、列表缩进
struct DocParaStyle {
    bool bold = false;
    bool center = false;
    int sz = 24;       // 半点（24 = 12pt 正文）
    int indent = 0;    // 左缩进 twips
    int space_before = 0; // 段前距 twips
};

DocParaStyle DocStyleFor(int type) {
    DocParaStyle s;
    switch (type) {
        case DOC_TITLE: s.bold = true; s.center = true; s.sz = 36; s.space_before = 120; break;
        case DOC_SUBTITLE: s.center = true; s.sz = 28; s.space_before = 60; break;
        case DOC_HEADING: s.bold = true; s.sz = 30; s.space_before = 160; break;
        case DOC_LIST: s.indent = 420; break;
        default: break;
    }
    return s;
}

/** 文档模式 DOCX：段落流输出（无表格边框），按类型还原层级样式。 */
bool ExportDocxDocument(const PipelineResult &r, const std::string &path, std::string *err) {
    ZipWriter zip(path);
    const std::string ct =
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
        "<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\">"
        "<Default Extension=\"rels\" ContentType=\"application/vnd.openxmlformats-package.relationships+xml\"/>"
        "<Default Extension=\"xml\" ContentType=\"application/xml\"/>"
        "<Override PartName=\"/word/document.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.wordprocessingml.document.main+xml\"/>"
        "</Types>";
    const std::string rels =
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
        "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
        "<Relationship Id=\"rId1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument\" Target=\"word/document.xml\"/>"
        "</Relationships>";

    std::string doc = "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
                      "<w:document xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\">"
                      "<w:body>";
    // 左基准（非居中段落的最小 x0）：缩进段落按相对 x0 还原（1px≈15 twips）
    float base_x0 = 1e30f;
    for (const DocParagraph &p : r.paragraphs) {
        if (p.type == DOC_TITLE || p.type == DOC_SUBTITLE) continue;
        base_x0 = std::min(base_x0, p.x0);
    }
    if (base_x0 > 1e29f) base_x0 = 0;
    for (const DocParagraph &p : r.paragraphs) {
        const DocParaStyle st = DocStyleFor(p.type);
        int indent = st.indent;
        if (!st.center) {
            // 统一按 x0 相对左基准缩进（英文译文行等缩进段落与原文对齐）
            const int extra = static_cast<int>((p.x0 - base_x0) * 15.0f);
            indent = std::max(extra, 0);
        }
        std::string rpr;
        if (st.bold) rpr += "<w:b/>";
        rpr += "<w:sz w:val=\"" + std::to_string(st.sz) + "\"/>";
        std::string ppr = "<w:pPr>";
        if (st.center) ppr += "<w:jc w:val=\"center\"/>";
        if (indent > 0) ppr += "<w:ind w:left=\"" + std::to_string(indent) + "\"/>";
        if (st.space_before > 0)
            ppr += "<w:spacing w:before=\"" + std::to_string(st.space_before) + "\"/>";
        ppr += "<w:rPr>" + rpr + "</w:rPr></w:pPr>";
        doc += "<w:p>" + ppr + "<w:r><w:rPr>" + rpr +
               "</w:rPr><w:t xml:space=\"preserve\">" + XmlEscape(p.text) + "</w:t></w:r></w:p>";
    }
    doc += "<w:sectPr><w:pgSz w:w=\"11906\" w:h=\"16838\"/>"
           "<w:pgMar w:top=\"1440\" w:right=\"1440\" w:bottom=\"1440\" w:left=\"1440\"/></w:sectPr>"
           "</w:body></w:document>";

    zip.Add("[Content_Types].xml", ct);
    zip.Add("_rels/.rels", rels);
    zip.Add("word/document.xml", doc);
    return zip.Finish(err);
}

bool ExportDocx(const PipelineResult &r, const std::string &path, std::string *err) {
    // 文档模式（P6）：段落流，无表格边框，保持标题/列表层级样式
    if (r.is_doc && !r.paragraphs.empty()) return ExportDocxDocument(r, path, err);

    ZipWriter zip(path);
    const std::string ct =
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
        "<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\">"
        "<Default Extension=\"rels\" ContentType=\"application/vnd.openxmlformats-package.relationships+xml\"/>"
        "<Default Extension=\"xml\" ContentType=\"application/xml\"/>"
        "<Override PartName=\"/word/document.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.wordprocessingml.document.main+xml\"/>"
        "</Types>";
    const std::string rels =
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
        "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
        "<Relationship Id=\"rId1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument\" Target=\"word/document.xml\"/>"
        "</Relationships>";

    const int n_cols = r.cols > 0 ? r.cols : 1;
    std::map<std::pair<int, int>, AnchorSpan> anchors;
    std::map<std::pair<int, int>, CoverInfo> covers;
    BuildSpanMaps(r, &anchors, &covers);

    std::string doc = "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
                      "<w:document xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\">"
                      "<w:body><w:tbl><w:tblPr><w:tblStyle w:val=\"TableGrid\"/>"
                      "<w:tblBorders>"
                      "<w:top w:val=\"single\" w:sz=\"4\" w:color=\"000000\"/>"
                      "<w:left w:val=\"single\" w:sz=\"4\" w:color=\"000000\"/>"
                      "<w:bottom w:val=\"single\" w:sz=\"4\" w:color=\"000000\"/>"
                      "<w:right w:val=\"single\" w:sz=\"4\" w:color=\"000000\"/>"
                      "<w:insideH w:val=\"single\" w:sz=\"4\" w:color=\"000000\"/>"
                      "<w:insideV w:val=\"single\" w:sz=\"4\" w:color=\"000000\"/>"
                      "</w:tblBorders></w:tblPr>";
    // 每行按列位推进：colspan 覆盖位随锚点 gridSpan 隐去，rowspan 覆盖位补 vMerge 续格
    for (size_t ri = 0; ri < r.rows.size(); ++ri) {
        const int row = static_cast<int>(ri);
        doc += "<w:tr>";
        for (int c = 0; c < n_cols;) {
            const CoverInfo *cv = nullptr;
            auto itc = covers.find({row, c});
            if (itc != covers.end()) cv = &itc->second;
            if (cv && cv->type == 1) { c += 1; continue; } // 同行被 gridSpan 覆盖
            if (cv && cv->type == 2) {
                std::string cv_pr = "<w:tcPr><w:tcW w:w=\"0\" w:type=\"auto\"/>";
                if (cv->colspan > 1)
                    cv_pr += "<w:gridSpan w:val=\"" + std::to_string(cv->colspan) + "\"/>";
                cv_pr += "<w:vMerge/></w:tcPr>";
                doc += "<w:tc>" + cv_pr + "<w:p/></w:tc>";
                c += cv->colspan;
                continue;
            }
            // 锚点或普通单元格
            std::string pr = "<w:tcPr><w:tcW w:w=\"0\" w:type=\"auto\"/>";
            int step = 1;
            auto ita = anchors.find({row, c});
            if (ita != anchors.end()) {
                if (ita->second.colspan > 1)
                    pr += "<w:gridSpan w:val=\"" + std::to_string(ita->second.colspan) + "\"/>";
                if (ita->second.rowspan > 1)
                    pr += "<w:vMerge w:val=\"restart\"/>";
                step = ita->second.colspan;
            }
            pr += "</w:tcPr>";
            std::string text;
            if (c < static_cast<int>(r.rows[ri].size())) text = r.rows[ri][c];
            doc += "<w:tc>" + pr + "<w:p><w:r><w:t xml:space=\"preserve\">" + XmlEscape(text) +
                   "</w:t></w:r></w:p></w:tc>";
            c += step;
        }
        doc += "</w:tr>";
    }
    doc += "</w:tbl>"
           "<w:p/>"
           "<w:sectPr><w:pgSz w:w=\"11906\" w:h=\"16838\"/>"
           "<w:pgMar w:top=\"1440\" w:right=\"1440\" w:bottom=\"1440\" w:left=\"1440\"/></w:sectPr>"
           "</w:body></w:document>";

    zip.Add("[Content_Types].xml", ct);
    zip.Add("_rels/.rels", rels);
    zip.Add("word/document.xml", doc);
    return zip.Finish(err);
}

// ============================ PDF（libharu 矢量还原） ============================

// bbox 极值助手（8 值：x0,y0,x1,y1,x2,y2,x3,y3 原图坐标）
float Bx0(const std::vector<float> &b) { return std::min(std::min(b[0], b[2]), std::min(b[4], b[6])); }
float Bx1(const std::vector<float> &b) { return std::max(std::max(b[0], b[2]), std::max(b[4], b[6])); }
float By0(const std::vector<float> &b) { return std::min(std::min(b[1], b[3]), std::min(b[5], b[7])); }
float By1(const std::vector<float> &b) { return std::max(std::max(b[1], b[3]), std::max(b[5], b[7])); }

// 错误回调（libharu 要求）——记录最后一条（字体候选逐个尝试，首条通常是无害的 ENOENT）
void HaruError(HPDF_STATUS error_no, HPDF_STATUS detail_no, void *user_data) {
    std::string *msg = static_cast<std::string *>(user_data);
    if (msg) {
        char buf[128];
        std::snprintf(buf, sizeof(buf), "libharu 错误 code=0x%08lx detail=%lu",
                      static_cast<unsigned long>(error_no), static_cast<unsigned long>(detail_no));
        *msg = buf;
    }
}

// 候选中文字体（TTF，按序探测；HarmonyOS 设备 → Windows 主机）
const char *const kFontCandidates[] = {
    "/system/fonts/HarmonyOS_Sans_SC.ttf",
    "/system/fonts/HarmonyOS_Sans_SC_Medium.ttf",
    "/system/fonts/HarmonyOS_Sans_SC_Bold.ttf",
    "/system/fonts/HarmonyOS_Sans.ttf",
    "/system/fonts/DroidSansFallback.ttf",
    "C:/Windows/Fonts/simhei.ttf",
    "C:/Windows/Fonts/msyh.ttf",
};

size_t Utf8CharLen(const std::string &s, size_t pos) {
    const unsigned char c = static_cast<unsigned char>(s[pos]);
    if (c < 0x80) return 1;
    if ((c & 0xE0) == 0xC0) return 2;
    if ((c & 0xF0) == 0xE0) return 3;
    if ((c & 0xF8) == 0xF0) return 4;
    return 1;
}

// UTF-8 安全截断（按字符边界），保证渲染不越出单元格
std::string TruncateUtf8(const std::string &s, size_t max_chars) {
    std::string out;
    size_t pos = 0, n = 0;
    while (pos < s.size() && n < max_chars) {
        const size_t l = Utf8CharLen(s, pos);
        out.append(s, pos, l);
        pos += l;
        ++n;
    }
    return out;
}

/** 文档模式矢量页（P6）：按段落 bbox 版式重绘（无表格边框）。
 *  标题/副标题居中，节标题/列表/正文左对齐（缩进随识别 x0 保持），
 *  字号按段落行高比例映射；长段自动换行（不截断）。 */
HPDF_Page AddDocVectorPage(HPDF_Doc pdf, HPDF_Font font, const PipelineResult &r, std::string *err) {
    if (r.paragraphs.empty() || !font) return nullptr;
    float tx0 = 1e30f, ty0 = 1e30f, tx1 = -1e30f, ty1 = -1e30f;
    for (const DocParagraph &p : r.paragraphs) {
        tx0 = std::min(tx0, p.x0);
        tx1 = std::max(tx1, p.x1);
        ty0 = std::min(ty0, p.y0);
        ty1 = std::max(ty1, p.y1);
    }
    if (tx1 - tx0 < 1 || ty1 - ty0 < 1) return nullptr;

    HPDF_Page page = HPDF_AddPage(pdf);
    HPDF_Page_SetSize(page, HPDF_PAGE_SIZE_A4, HPDF_PAGE_PORTRAIT);
    const double pw = HPDF_Page_GetWidth(page), ph = HPDF_Page_GetHeight(page);
    const double margin = 48;
    const double avail_w = pw - 2 * margin, avail_h = ph - 2 * margin;
    const double scale = std::min(avail_w / (tx1 - tx0), avail_h / (ty1 - ty0));
    const double tw = (tx1 - tx0) * scale, thh = (ty1 - ty0) * scale;
    const double ox = (pw - tw) / 2, oy = margin + (avail_h - thh) / 2;
    auto PX = [&](double x) { return ox + (x - tx0) * scale; };
    auto PY = [&](double y) { return oy + (ty1 - y) * scale; }; // 图像 y 向下 → PDF y 向上

    for (const DocParagraph &p : r.paragraphs) {
        // 字号 = 段行高映射（略缩，clamp 6~26pt）
        double size = std::min(26.0, std::max(6.0, p.height * scale * 0.72));
        HPDF_Page_SetFontAndSize(page, font, size);
        const bool center = p.type == DOC_TITLE || p.type == DOC_SUBTITLE;
        const double line_left = PX(p.x0);
        const double maxw = center ? avail_w : std::max(pw - margin - line_left, 40.0);
        // 逐 UTF-8 字符换行（不截断内容）
        const double line_h = size * 1.45;
        double cur_y = PY(p.y0) - size; // 首行基线（bbox 顶部往下一个字号）
        std::string line;
        size_t pos = 0;
        auto FlushLine = [&]() {
            if (line.empty()) return;
            const double wtxt = HPDF_Page_TextWidth(page, line.c_str());
            const double tx = center ? (pw - wtxt) / 2 : line_left;
            HPDF_Page_BeginText(page);
            HPDF_Page_TextOut(page, tx, cur_y, line.c_str());
            HPDF_Page_EndText(page);
            cur_y -= line_h;
            line.clear();
        };
        while (pos < p.text.size()) {
            const size_t l = Utf8CharLen(p.text, pos);
            std::string next_line = line + p.text.substr(pos, l);
            if (!line.empty() && HPDF_Page_TextWidth(page, next_line.c_str()) > maxw) {
                FlushLine();
                continue; // 当前字符开新行
            }
            line = next_line;
            pos += l;
        }
        FlushLine();
    }
    return page;
}

/** 矢量页：按锚点单元格 bbox 重绘表格 + 文本，追加为 pdf 的一页。
 *  返回页面；无 bbox（cells < 2 或尺寸非法）或无字体返回 nullptr（调用方降级为截图页）。 */
HPDF_Page AddVectorPage(HPDF_Doc pdf, HPDF_Font font, const PipelineResult &r, std::string *err) {
    // 文档模式（P6）：段落版式页，无表格边框
    if (r.is_doc) return AddDocVectorPage(pdf, font, r, err);
    // ---- 前置检查：所有锚点都需要有效 bbox ----
    if (r.cells.size() < 2 || !font) return nullptr;
    float tx0 = 1e30f, ty0 = 1e30f, tx1 = -1e30f, ty1 = -1e30f;
    for (const CellInfo &c : r.cells) {
        if (c.bbox.size() != 8) return nullptr;
        tx0 = std::min(tx0, Bx0(c.bbox));
        tx1 = std::max(tx1, Bx1(c.bbox));
        ty0 = std::min(ty0, By0(c.bbox));
        ty1 = std::max(ty1, By1(c.bbox));
    }

    HPDF_Page page = HPDF_AddPage(pdf);
    HPDF_Page_SetSize(page, HPDF_PAGE_SIZE_A4, HPDF_PAGE_PORTRAIT);
    const double pw = HPDF_Page_GetWidth(page);  // ≈595.28
    const double ph = HPDF_Page_GetHeight(page); // ≈841.89
    const double margin = 36;

    // ---- 原图坐标 → 页面坐标（等比缩放 + 水平居中，y 轴翻转） ----
    const double avail_w = pw - 2 * margin, avail_h = ph - 2 * margin;
    double scale = std::min(avail_w / std::max(tx1 - tx0, 1.0f), avail_h / std::max(ty1 - ty0, 1.0f));
    const double tw = (tx1 - tx0) * scale, thh = (ty1 - ty0) * scale;
    const double ox = (pw - tw) / 2, oy = margin + (avail_h - thh) / 2;
    auto PX = [&](double x) { return ox + (x - tx0) * scale; };
    auto PY = [&](double y) { return oy + (ty1 - y) * scale; }; // 图像 y 向下 → PDF y 向上

    std::map<std::pair<int, int>, AnchorSpan> anchors;
    std::map<std::pair<int, int>, CoverInfo> covers;
    BuildSpanMaps(r, &anchors, &covers);
    const int n_cols = r.cols > 0 ? r.cols : 1;

    // ---- 边框：锚点单元格矩形（合并格画大框；覆盖位置不画） ----
    HPDF_Page_SetLineWidth(page, 0.7);
    HPDF_Page_SetRGBStroke(page, 0.55, 0.55, 0.55);
    for (const CellInfo &c : r.cells) {
        const double x0 = PX(Bx0(c.bbox)), x1 = PX(Bx1(c.bbox));
        const double y_top = PY(By0(c.bbox)), y_bot = PY(By1(c.bbox));
        if (c.row == 0) { // 首行表头浅灰底
            HPDF_Page_SetRGBFill(page, 0.93, 0.93, 0.93);
            HPDF_Page_Rectangle(page, x0, y_bot, x1 - x0, y_top - y_bot);
            HPDF_Page_FillStroke(page);
        } else {
            HPDF_Page_Rectangle(page, x0, y_bot, x1 - x0, y_top - y_bot);
            HPDF_Page_Stroke(page);
        }
    }

    // ---- 文本：数字右对齐、文本左对齐；过宽先缩字号再按 UTF-8 字符边界截断 ----
    const double pad = 3.0;
    for (const CellInfo &c : r.cells) {
        if (c.text.empty()) continue;
        const double x0 = PX(Bx0(c.bbox)), x1 = PX(Bx1(c.bbox));
        const double y_top = PY(By0(c.bbox)), y_bot = PY(By1(c.bbox));
        double size = 9.0;
        const double maxw = std::max(x1 - x0 - 2 * pad, 4.0);
        auto fits = [&](const std::string &t) { return HPDF_Page_TextWidth(page, t.c_str()) <= maxw; };
        HPDF_Page_SetFontAndSize(page, font, size);
        while (!fits(c.text) && size > 5.5) {
            size -= 0.5;
            HPDF_Page_SetFontAndSize(page, font, size);
        }
        std::string text = c.text;
        if (!fits(text)) {
            // 缩到底仍超宽 → 去尾部字符（UTF-8 边界）加省略号，直到放得下
            std::string body = text;
            while (!body.empty()) {
                size_t cut = body.size();
                for (size_t b = 0; b < body.size();) {
                    const size_t l = Utf8CharLen(body, b);
                    if (b + l >= body.size()) { cut = b; break; }
                    b += l;
                }
                if (cut == body.size()) { body.clear(); break; } // 仅剩单字符
                body.resize(cut);
                text = body + "...";
                if (fits(text)) break;
            }
            if (!fits(text)) text = TruncateUtf8(c.text, 1); // 极端兜底
        }
        HPDF_Page_SetRGBFill(page, 0.1, 0.1, 0.1);
        const double wtxt = HPDF_Page_TextWidth(page, text.c_str());
        double num = 0;
        const double tx = IsNumberCell(c.text, &num) ? x1 - pad - wtxt // 右对齐
                                                     : x0 + pad;      // 左对齐
        const double ty = (y_top + y_bot) / 2 - size * 0.35;
        HPDF_Page_BeginText(page);
        HPDF_Page_TextOut(page, tx, ty, text.c_str());
        HPDF_Page_EndText(page);
    }

    return page;
}

/** 字体探测：每候选独立 doc 尝试（libharu doc 出错即失效），胜出字体重载进
 *  main_pdf 并返回字体句柄；全败返回 nullptr（调用方逐页降级为截图页）。 */
HPDF_Font ProbeCjkFont(HPDF_Doc main_pdf, std::string *err) {
    std::string winner, last_err;
    for (const char *fp : kFontCandidates) {
        last_err.clear();
        HPDF_Doc probe = HPDF_New(&HaruError, &last_err);
        if (!probe) continue;
        HPDF_UseUTFEncodings(probe);
        if (HPDF_LoadTTFontFromFile(probe, fp, HPDF_TRUE)) {
            winner = fp;
            HPDF_Free(probe);
            break;
        }
        HPDF_Free(probe);
    }
    if (winner.empty()) {
        if (err && err->empty())
            *err = "未找到可用中文字体" + (last_err.empty() ? "" : "（" + last_err + "）");
        return nullptr;
    }
    const char *fn = HPDF_LoadTTFontFromFile(main_pdf, winner.c_str(), HPDF_TRUE);
    if (!fn) return nullptr;
    return HPDF_GetFont(main_pdf, fn, "UTF-8");
}

/** 截图页（降级，P5 行为）：原图 JPEG 嵌入 A4 页，追加为 pdf 的一页。
 *  返回页面；图片缺失/解码失败/编码失败返回 nullptr。 */
HPDF_Page AddScreenshotPage(HPDF_Doc pdf, const std::string &image_path, std::string *err) {
    if (image_path.empty()) {
        if (err && err->empty()) *err = "无原图可嵌入";
        return nullptr;
    }
    // 原图解码（BGR 口径与流水线一致）→ RGB → JPEG（内存）
    const imgproc::Image img = imgproc::LoadImageBGR(image_path);
    if (!img.ok()) {
        if (err && err->empty()) *err = "图片解码失败: " + image_path;
        return nullptr;
    }
    std::vector<uint8_t> rgb(img.data.size());
    for (size_t i = 0; i < img.data.size(); i += 3) {
        rgb[i] = img.data[i + 2];
        rgb[i + 1] = img.data[i + 1];
        rgb[i + 2] = img.data[i];
    }
    std::vector<uint8_t> jpeg;
    auto sink = [](void *ctx, void *data, int size) -> void {
        auto *v = static_cast<std::vector<uint8_t> *>(ctx);
        v->insert(v->end(), static_cast<const uint8_t *>(data),
                  static_cast<const uint8_t *>(data) + size);
    };
    if (!stbi_write_jpg_to_func(sink, &jpeg, img.w, img.h, 3, rgb.data(), 90) || jpeg.empty()) {
        if (err && err->empty()) *err = "JPEG 编码失败";
        return nullptr;
    }
    HPDF_Image image = HPDF_LoadJpegImageFromMem(pdf, jpeg.data(),
                                                 static_cast<HPDF_UINT>(jpeg.size()));
    if (!image) {
        if (err && err->empty()) *err = "JPEG 载入 libharu 失败";
        return nullptr;
    }
    HPDF_Page page = HPDF_AddPage(pdf);
    HPDF_Page_SetSize(page, HPDF_PAGE_SIZE_A4, HPDF_PAGE_PORTRAIT);
    const double pw = HPDF_Page_GetWidth(page), ph = HPDF_Page_GetHeight(page);
    const double margin = 36;
    const double scale = std::min((pw - 2 * margin) / img.w, (ph - 2 * margin) / img.h);
    const double dw = img.w * scale, dh = img.h * scale;
    HPDF_Page_DrawImage(page, image, (pw - dw) / 2, ph - margin - dh, dw, dh);
    return page;
}

} // namespace

bool ExportResultToFile(const PipelineResult &result, const std::string &format,
                        const std::string &out_path, std::string *err) {
    if (result.error.empty() && result.rows.empty()) {
        if (err) *err = "没有可导出的识别结果";
        return false;
    }
    if (format == "xlsx") return ExportXlsx(result, out_path, err);
    if (format == "docx") return ExportDocx(result, out_path, err);
    if (err) *err = "不支持的格式: " + format + "（xlsx / docx；pdf 走 ExportResultToPdf）";
    return false;
}

bool ExportMultiPdf(const std::vector<PipelineResult> &results,
                    const std::vector<std::string> &image_paths,
                    const std::string &out_path, std::string *err) {
    if (results.empty()) {
        if (err) *err = "没有可导出的识别结果";
        return false;
    }
    std::string haru_err;
    HPDF_Doc pdf = HPDF_New(&HaruError, &haru_err);
    if (!pdf) {
        if (err) *err = "libharu 初始化失败" + (haru_err.empty() ? "" : "（" + haru_err + "）");
        return false;
    }
    HPDF_UseUTFEncodings(pdf);
    HPDF_SetInfoAttr(pdf, HPDF_INFO_TITLE, "Snap2Excel");
    // 字体只探测一次，多页共用（清单7）
    HPDF_Font font = ProbeCjkFont(pdf, err);

    for (size_t i = 0; i < results.size(); ++i) {
        std::string perr;
        // 逐页：首选矢量还原，无 bbox/无字体 → 截图页降级
        HPDF_Page page = AddVectorPage(pdf, font, results[i], &perr);
        if (!page) {
            const std::string img = i < image_paths.size() ? image_paths[i] : std::string();
            page = AddScreenshotPage(pdf, img, &perr);
        }
        if (!page) {
            if (err && err->empty())
                *err = "第 " + std::to_string(i + 1) + " 页生成失败" +
                       (perr.empty() ? "" : "：" + perr);
            HPDF_Free(pdf);
            return false;
        }
    }
    const HPDF_STATUS wrc = HPDF_SaveToFile(pdf, out_path.c_str());
    HPDF_Free(pdf);
    if (wrc != HPDF_OK) {
        if (err) *err = "PDF 保存失败" + (haru_err.empty() ? "" : "（" + haru_err + "）");
        return false;
    }
    return true;
}

bool ExportResultToPdf(const PipelineResult &result, const std::string &image_path,
                       const std::string &out_path, std::string *err) {
    return ExportMultiPdf(std::vector<PipelineResult>{result},
                          std::vector<std::string>{image_path}, out_path, err);
}

} // namespace pipeline
