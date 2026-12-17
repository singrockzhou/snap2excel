// table_export.cpp —— 导出实现（见 table_export.h）。
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb_image_write.h"

#include "table_export.h"
#include "imgproc.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cmath>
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

    std::string sh = "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
                     "<worksheet xmlns=\"http://schemas.openxmlformats.org/spreadsheetml/2006/main\">"
                     "<dimension ref=\"A1:" + ColRef(r.cols > 0 ? r.cols : 1) +
                     std::to_string(r.rows.size() > 0 ? r.rows.size() : 1) + "\"/><sheetData>";
    for (size_t ri = 0; ri < r.rows.size(); ++ri) {
        sh += "<row r=\"" + std::to_string(ri + 1) + "\">";
        for (size_t ci = 0; ci < r.rows[ri].size() && ci < static_cast<size_t>(r.cols); ++ci) {
            const std::string &cell = r.rows[ri][ci];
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
    sh += "</sheetData></worksheet>";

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
    for (const auto &row : r.rows) {
        doc += "<w:tr>";
        for (const std::string &cell : row) {
            doc += "<w:tc><w:tcPr><w:tcW w:w=\"0\" w:type=\"auto\"/></w:tcPr>"
                   "<w:p><w:r><w:t xml:space=\"preserve\">" + XmlEscape(cell) +
                   "</w:t></w:r></w:p></w:tc>";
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

// ============================ PDF ============================

bool ExportPdf(const PipelineResult &r, const std::string &image_path,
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
    return ExportPdf(result, image_path, out_path, err);
}

} // namespace pipeline
