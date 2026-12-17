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
            if (IsNumberCell(cell, &num)) {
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

bool ExportDocx(const PipelineResult &r, const std::string &path, std::string *err) {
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

/** 矢量还原：按锚点单元格 bbox 重绘表格 + 文本。
 *  成功返回 true；无 bbox / 无可用字体 / libharu 失败返回 false（调用方降级）。 */
bool ExportPdfVector(const PipelineResult &r, const std::string &path, std::string *err) {
    // ---- 前置检查：所有锚点都需要有效 bbox ----
    if (r.cells.size() < 2) return false;
    float tx0 = 1e30f, ty0 = 1e30f, tx1 = -1e30f, ty1 = -1e30f;
    for (const CellInfo &c : r.cells) {
        if (c.bbox.size() != 8) return false;
        tx0 = std::min(tx0, Bx0(c.bbox));
        tx1 = std::max(tx1, Bx1(c.bbox));
        ty0 = std::min(ty0, By0(c.bbox));
        ty1 = std::max(ty1, By1(c.bbox));
    }

    // ---- 字体：逐候选独立建 doc 尝试（libharu 的 doc 一旦出错即失效，
    //      必须每候选新建；成功者保留该 doc 继续用）----
    std::string haru_err;
    std::string font_name;
    HPDF_Doc pdf = nullptr;
    for (const char *fp : kFontCandidates) {
        haru_err.clear();
        HPDF_Doc try_pdf = HPDF_New(&HaruError, &haru_err);
        if (!try_pdf) continue;
        HPDF_UseUTFEncodings(try_pdf);
        const char *fn = HPDF_LoadTTFontFromFile(try_pdf, fp, HPDF_TRUE);
        if (fn) {
            font_name = fn;
            pdf = try_pdf;
            break;
        }
        HPDF_Free(try_pdf);
    }
    if (!pdf || font_name.empty()) {
        if (pdf) HPDF_Free(pdf);
        if (err && err->empty())
            *err = "未找到可用中文字体" + (haru_err.empty() ? "" : "（" + haru_err + "）");
        return false;
    }
    HPDF_Font font = HPDF_GetFont(pdf, font_name.c_str(), "UTF-8");
    if (!font) {
        HPDF_Free(pdf);
        if (err && err->empty()) *err = "字体编码注册失败: " + font_name;
        return false;
    }

    HPDF_SetInfoAttr(pdf, HPDF_INFO_TITLE, "Snap2Excel");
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

    HPDF_STATUS wrc = HPDF_SaveToFile(pdf, path.c_str());
    HPDF_Free(pdf);
    if (wrc != HPDF_OK) {
        if (err) *err = "PDF 保存失败: " + haru_err;
        return false;
    }
    return true;
}

// ============================ PDF（截图 JPEG 兜底，P5 原实现） ============================

bool ExportPdfScreenshot(const PipelineResult &r, const std::string &image_path,
                         const std::string &path, std::string *err) {
    (void)r;
    // 原图解码（BGR 口径与流水线一致）→ RGB → JPEG（内存）
    const imgproc::Image img = imgproc::LoadImageBGR(image_path);
    if (!img.ok()) {
        if (err) *err = "图片解码失败: " + image_path;
        return false;
    }
    std::vector<uint8_t> rgb(img.data.size());
    for (size_t i = 0; i < img.data.size(); i += 3) {
        rgb[i] = img.data[i + 2];
        rgb[i + 1] = img.data[i + 1];
        rgb[i + 2] = img.data[i];
    }
    std::string jpeg;
    auto sink = [](void *ctx, void *data, int size) -> void {
        static_cast<std::string *>(ctx)->append(static_cast<const char *>(data), size);
    };
    if (!stbi_write_jpg_to_func(sink, &jpeg, img.w, img.h, 3, rgb.data(), 90) || jpeg.empty()) {
        if (err) *err = "JPEG 编码失败";
        return false;
    }

    // A4: 595 x 842 pt，页边距 36pt
    const double pw = 595, ph = 842, margin = 36;
    double w = img.w, h = img.h;
    double scale = std::min((pw - 2 * margin) / w, (ph - 2 * margin) / h);
    const double dw = w * scale, dh = h * scale;
    const double dx = (pw - dw) / 2, dy = ph - margin - dh;

    std::string pdf;
    pdf += "%PDF-1.4\n";
    std::vector<uint32_t> offsets;
    auto obj = [&](const std::string &body) {
        offsets.push_back(static_cast<uint32_t>(pdf.size()));
        pdf += std::to_string(offsets.size()) + " 0 obj\n" + body + "\nendobj\n";
    };
    std::string content =
        "q\n" + std::to_string(dw).substr(0, 8) + " 0 0 " + std::to_string(dh).substr(0, 8) +
        " " + std::to_string(dx).substr(0, 8) + " " + std::to_string(dy).substr(0, 8) +
        " cm\n/Im1 Do\nQ\n";
    obj("<< /Type /Catalog /Pages 2 0 R >>");
    obj("<< /Type /Pages /Kids [3 0 R] /Count 1 >>");
    obj("<< /Type /Page /Parent 2 0 R /MediaBox [0 0 " +
        std::to_string(pw).substr(0, 6) + " " + std::to_string(ph).substr(0, 6) +
        "] /Resources << /XObject << /Im1 5 0 R >> >> /Contents 4 0 R >>");
    obj("<< /Length " + std::to_string(content.size()) + " >>\nstream\n" + content + "endstream");
    obj("<< /Type /XObject /Subtype /Image /Width " + std::to_string(img.w) +
        " /Height " + std::to_string(img.h) +
        " /ColorSpace /DeviceRGB /BitsPerComponent 8 /Filter /DCTDecode /Length " +
        std::to_string(jpeg.size()) + " >>\nstream\n" + jpeg + "\nendstream");

    const uint32_t xref = static_cast<uint32_t>(pdf.size());
    pdf += "xref\n0 " + std::to_string(offsets.size() + 1) + "\n0000000000 65535 f \n";
    char line[32];
    for (uint32_t off : offsets) {
        std::snprintf(line, sizeof(line), "%010u 00000 n \n", off);
        pdf += line;
    }
    pdf += "trailer\n<< /Size " + std::to_string(offsets.size() + 1) +
           " /Root 1 0 R >>\nstartxref\n" + std::to_string(xref) + "\n%%EOF\n";

    FILE *f = std::fopen(path.c_str(), "wb");
    if (!f) {
        if (err) *err = "无法创建文件: " + path;
        return false;
    }
    const bool ok = pdf.size() == std::fwrite(pdf.data(), 1, pdf.size(), f);
    std::fclose(f);
    if (!ok && err) *err = "写文件失败: " + path;
    return ok;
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

bool ExportResultToPdf(const PipelineResult &result, const std::string &image_path,
                       const std::string &out_path, std::string *err) {
    if (result.error.empty() && result.rows.empty()) {
        if (err) *err = "没有可导出的识别结果";
        return false;
    }
    // 首选：矢量还原（中文矢量文本 + 按 bbox 重绘表格）
    std::string vec_err;
    if (ExportPdfVector(result, out_path, &vec_err)) return true;
    // 降级：原截图 JPEG 嵌入 A4（P5 行为）
    std::string shot_err;
    if (ExportPdfScreenshot(result, image_path, out_path, &shot_err)) {
        if (err && !vec_err.empty()) *err = "矢量 PDF 降级（" + vec_err + "），已用截图嵌入";
        return true;
    }
    if (err) *err = "矢量 PDF 失败（" + vec_err + "）；截图 PDF 失败（" + shot_err + "）";
    return false;
}

} // namespace pipeline
