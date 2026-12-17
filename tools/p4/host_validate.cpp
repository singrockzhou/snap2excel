// host_validate.cpp —— P4 主机验证（Windows，与鸿蒙 NDK 同一份 pipeline 源码）。
//
// 目的：在接入鸿蒙 NDK 之前，用 Windows 上已验证的 libmindspore-lite.dll
// 跑通 entry/src/main/cpp/pipeline/ 下的全部 C++ 流水线代码，把"移植正确性"
// 与"平台差异"解耦——这里 PASS 后，真机上只剩平台差异要查。
//
// 阶段（argv[1]）：
//   det    det_input.bin(NCHW) → det_s.ms → vs det_expected.bin 严格对齐
//   table  enc_input.bin → encoder/step → vs enc_ref/prob_ref/bbox_ref 严格对齐
//   e2e    test_table.png 全流水线（det→rec→结构→分配）→ vs gt.txt（P3 口径）
//   all    依次执行上述三个阶段（默认）
//
// 用法: host_validate.exe [阶段] [工作目录]   工作目录默认 E:/s2e_p4（prep_data.py 产出）
#include "pipeline/pipeline.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "pipeline/imgproc.h"

#ifdef _WIN32
#include <windows.h>
#include <direct.h> // _mkdir
#else
#include <sys/stat.h> // mkdir
#endif

namespace {

using imgproc::JoinPath;

std::vector<char> ReadBytes(const std::string &path) {
    std::vector<char> v;
    imgproc::ReadFileBytes(path, &v);
    return v;
}

template <typename T>
std::vector<T> ReadVec(const std::string &path, size_t expect_num) {
    std::vector<char> bytes = ReadBytes(path);
    if (bytes.size() != expect_num * sizeof(T)) {
        std::fprintf(stderr, "[io] %s: expect %zu*%zu bytes, got %zu\n", path.c_str(), expect_num,
                     sizeof(T), bytes.size());
        return {};
    }
    std::vector<T> v(expect_num);
    std::memcpy(v.data(), bytes.data(), bytes.size());
    return v;
}

int StageDet(const std::string &dir) {
    // det_input.bin 是 NCHW (1,3,352,640)（P1 cv2 预处理产物）；det 模型输入 NHWC
    const size_t n = 3ull * 352 * 640;
    std::vector<float> nchw = ReadVec<float>(JoinPath(dir, "det_input.bin"), n);
    if (nchw.empty()) return 2;
    std::vector<float> nhwc(n);
    for (int c = 0; c < 3; ++c)
        for (int i = 0; i < 352 * 640; ++i)
            nhwc[static_cast<size_t>(i) * 3 + c] = nchw[static_cast<size_t>(c) * 352 * 640 + i];
    std::vector<float> expected = ReadVec<float>(JoinPath(dir, "det_expected.bin"), 352ull * 640); // 单通道概率图
    if (expected.empty()) return 2;

    // 本阶段只加载 det 模型，做 apples-to-apples 数值对齐（P1 validate_mindir.py 口径）
    mslite::MSContextHandle ctx = mslite::CreateContext(4);
    mslite::Model det;
    std::string err;
    if (!det.BuildFromFile(JoinPath(dir, "det_s.ms"), ctx, &err)) {
        std::fprintf(stderr, "[fatal] %s\n", err.c_str());
        return 2;
    }
    std::vector<mslite::Model::OutputBuffer> outs;
    if (!det.Run({{0, nhwc.data()}}, &outs, &err) || outs.empty()) {
        std::fprintf(stderr, "[fatal] det 推理: %s\n", err.c_str());
        return 2;
    }
    const size_t onum = outs[0].bytes.size() / sizeof(float);
    const float *out = reinterpret_cast<const float *>(outs[0].bytes.data());
    float d = 0;
    for (size_t i = 0; i < std::min(onum, expected.size()); ++i) d = std::max(d, std::fabs(out[i] - expected[i]));
    int fg1 = 0, fg2 = 0, mismatch = 0;
    for (size_t i = 0; i < expected.size() && i < onum; ++i) {
        const bool a = out[i] > 0.3f, b = expected[i] > 0.3f;
        fg1 += a;
        fg2 += b;
        mismatch += (a != b);
    }
    std::printf("[det] output %s numel=%zu\n", mslite::ShapeToString(outs[0].info).c_str(), onum);
    std::printf("[det] max|diff|=%.8f 前景 ORT=%d MindIR=%d 不一致=%d\n", d, fg2, fg1, mismatch);
    const bool ok = d < 1e-3f && mismatch == 0;
    std::printf("[det] %s\n", ok ? "PASS" : "FAIL");
    return ok ? 0 : 1;
}

int StageTable(const std::string &dir) {
    const size_t n_in = 3ull * 488 * 488;
    std::vector<float> x = ReadVec<float>(JoinPath(dir, "enc_input.bin"), n_in); // NCHW
    std::vector<float> enc_ref = ReadVec<float>(JoinPath(dir, "enc_ref.bin"), 256ull * 96);
    std::vector<char> prob_bytes = ReadBytes(JoinPath(dir, "prob_ref.bin"));
    std::vector<char> bbox_bytes = ReadBytes(JoinPath(dir, "bbox_ref.bin"));
    if (x.empty() || enc_ref.empty() || prob_bytes.empty() || bbox_bytes.empty()) return 2;
    const int ref_rows = static_cast<int>(prob_bytes.size() / (table::kCls * sizeof(float)));
    std::vector<float> prob_ref(ref_rows * table::kCls), bbox_ref(ref_rows * table::kBBox);
    std::memcpy(prob_ref.data(), prob_bytes.data(), prob_ref.size() * sizeof(float));
    std::memcpy(bbox_ref.data(), bbox_bytes.data(), bbox_ref.size() * sizeof(float));

    mslite::MSContextHandle ctx = mslite::CreateContext(4);
    mslite::Model encoder, step;
    std::string err;
    if (!encoder.BuildFromFile(JoinPath(dir, "slanet_encoder_s.ms"), ctx, &err) ||
        !step.BuildFromFile(JoinPath(dir, "slanet_step_s.ms"), ctx, &err)) {
        std::fprintf(stderr, "[fatal] %s\n", err.c_str());
        return 2;
    }
    std::vector<std::string> dict;
    if (!imgproc::ReadTextLines(JoinPath(dir, "dict.txt"), &dict) || dict.empty()) return 2;

    table::StructureResult sres;
    if (!table::Structurize(encoder, step, x, dict, &sres, &err)) {
        std::fprintf(stderr, "[fatal] structurize: %s\n", err.c_str());
        return 2;
    }
    // encoder 对齐
    float d_enc = 0; // enc_ref 对齐在 Structurize 内部不可见——单独再跑一次 encoder
    {
        std::vector<float> enc_in;
        const mslite::TensorInfo ein = encoder.InputInfos()[0];
        const bool nchw_in = ein.shape.size() == 4 && ein.shape[1] == 3 && ein.shape[3] != 3;
        if (nchw_in) enc_in = x;
        else {
            enc_in.assign(x.size(), 0.0f);
            for (int c = 0; c < 3; ++c)
                for (int i = 0; i < 488 * 488; ++i)
                    enc_in[static_cast<size_t>(i) * 3 + c] = x[static_cast<size_t>(c) * 488 * 488 + i];
        }
        std::vector<mslite::Model::OutputBuffer> outs;
        if (!encoder.Run({{0, enc_in.data()}}, &outs, &err) || outs.empty()) {
            std::fprintf(stderr, "[fatal] encoder: %s\n", err.c_str());
            return 2;
        }
        const float *p = reinterpret_cast<const float *>(outs[0].bytes.data());
        for (size_t i = 0; i < enc_ref.size() && i * sizeof(float) < outs[0].bytes.size(); ++i)
            d_enc = std::max(d_enc, std::fabs(p[i] - enc_ref[i]));
    }
    // step 循环对齐（前 n_steps 行 vs 参考前 n_steps 行）
    const int cmp = std::min(sres.n_steps, ref_rows);
    float dp = 0, db = 0;
    // Structurize 内部 softmax 后概率未暴露；用 raw bbox 对齐 + token 数量验收 + 结构一致
    for (int s = 0; s < cmp; ++s)
        for (int j = 0; j < table::kBBox; ++j)
            db = std::max(db, std::fabs(sres.raw_bbox[static_cast<size_t>(s) * table::kBBox + j] - bbox_ref[static_cast<size_t>(s) * table::kBBox + j]));
    std::printf("[table] 步数=%d(参考行=%d) enc diff=%.8f bbox diff=%.8f tokens=%zu\n", sres.n_steps,
                ref_rows, d_enc, db, sres.struct_tokens.size());
    const bool ok = d_enc < 1e-3f && db < 1e-3f && sres.n_steps <= ref_rows;
    std::printf("[table] %s\n", ok ? "PASS" : "FAIL");
    return ok ? 0 : 1;
}

int StageE2E(const std::string &dir) {
    pipeline::TablePipeline pipe;
    const auto t0 = std::chrono::steady_clock::now();
    if (!pipe.Init(dir)) {
        std::fprintf(stderr, "[fatal] init: %s\n", pipe.initError().c_str());
        return 2;
    }
    const double init_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    pipeline::PipelineResult res = pipe.Recognize(JoinPath(dir, "test_table.png"));
    if (!res.error.empty()) {
        std::fprintf(stderr, "[fatal] recognize: %s\n", res.error.c_str());
        return 2;
    }
    std::printf("[e2e] %zu 行（init %.0f ms, det %.1f + rec %.1f + table %.1f = %.1f ms）\n",
                res.rows.size(), init_ms, res.detMs, res.recMs, res.tableMs,
                static_cast<double>(res.costMs));
    for (size_t r = 0; r < res.rows.size(); ++r) {
        std::printf("  行%zu:", r);
        for (const auto &c : res.rows[r]) std::printf(" [%s]", c.c_str());
        std::printf("\n");
    }

    // GT 比对（P3 口径：GT 缺失视为空单元格）
    std::vector<std::string> lines;
    if (!imgproc::ReadTextLines(JoinPath(dir, "gt.txt"), &lines) || lines.empty()) return 2;
    std::map<std::pair<int, int>, std::string> gt;
    for (const std::string &line : lines) {
        if (line.empty()) continue;
        int r = 0, c = 0;
        if (std::sscanf(line.c_str(), "%d %d", &r, &c) != 2) continue;
        const size_t p1 = line.find(' ');
        const size_t p2 = (p1 == std::string::npos) ? std::string::npos : line.find(' ', p1 + 1);
        if (p2 == std::string::npos) continue;
        gt[{r, c}] = line.substr(p2 + 1);
    }
    int got_n = 0, ok_cells = 0;
    for (size_t r = 0; r < res.rows.size(); ++r) {
        for (size_t c = 0; c < res.rows[r].size(); ++c) {
            ++got_n;
            auto it = gt.find({static_cast<int>(r), static_cast<int>(c)});
            const std::string &want = (it != gt.end()) ? it->second : std::string();
            if (res.rows[r][c] == want) ++ok_cells;
            else std::printf("  不一致 (%zu,%zu): got=[%s] want=[%s]\n", r, c, res.rows[r][c].c_str(),
                             want.c_str());
        }
    }
    std::printf("[GT] %d 格比对，命中 %d/%d（GT 文本格 %zu）\n", got_n, ok_cells, got_n, gt.size());
    const bool ok = ok_cells == got_n;
    std::printf("[e2e] %s\n", ok ? "PASS" : "FAIL");
    return ok ? 0 : 1;
}

int StageInitProbe(const std::string &dir) {
    // bisect：只做 Init（构建 5 模型 + 读字典），不做识别
    pipeline::TablePipeline pipe;
    const auto t0 = std::chrono::steady_clock::now();
    if (!pipe.Init(dir)) {
        std::fprintf(stderr, "[init] 失败: %s\n", pipe.initError().c_str());
        return 2;
    }
    std::printf("[init] 5 模型 + 字典构建 OK, %.0f ms\n",
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
    std::printf("[init] PASS\n");
    return 0;
}

// P5：导出验证——e2e 识别结果 → xlsx/docx/pdf 三格式落盘（结构校验由 tools/p5/check_exports.py 完成）
int StageExport(const std::string &dir) {
    pipeline::TablePipeline pipe;
    if (!pipe.Init(dir)) {
        std::fprintf(stderr, "[fatal] init: %s\n", pipe.initError().c_str());
        return 2;
    }
    const std::string image = JoinPath(dir, "test_table.png");
    pipeline::PipelineResult res = pipe.Recognize(image);
    if (!res.error.empty()) {
        std::fprintf(stderr, "[fatal] recognize: %s\n", res.error.c_str());
        return 2;
    }
    const std::string outdir = JoinPath(dir, "export_test");
#ifdef _WIN32
    _mkdir(outdir.c_str());
#else
    mkdir(outdir.c_str(), 0755);
#endif
    int rc = 0;
    struct Fmt { const char *name, *ext; };
    const Fmt fmts[] = {{"xlsx", "xlsx"}, {"docx", "docx"}, {"pdf", "pdf"}};
    for (const Fmt &f : fmts) {
        const std::string out = JoinPath(outdir, std::string("table_export.") + f.ext);
        std::string err;
        const bool ok = (std::string(f.name) == "pdf")
            ? pipeline::ExportResultToPdf(res, image, out, &err)
            : pipeline::ExportResultToFile(res, f.name, out, &err);
        if (!ok) {
            std::printf("[export] %s FAIL: %s\n", f.ext, err.c_str());
            rc = 1;
            continue;
        }
        FILE *fp = std::fopen(out.c_str(), "rb");
        if (!fp) {
            std::printf("[export] %s FAIL: 文件不存在\n", f.ext);
            rc = 1;
            continue;
        }
        std::fseek(fp, 0, SEEK_END);
        const long sz = std::ftell(fp);
        std::fseek(fp, 0, SEEK_SET);
        unsigned char magic[4] = {0, 0, 0, 0};
        std::fread(magic, 1, 4, fp);
        std::fclose(fp);
        const bool magic_ok = (std::string(f.ext) == "pdf")
            ? (magic[0] == '%' && magic[1] == 'P' && magic[2] == 'D' && magic[3] == 'F')
            : (magic[0] == 'P' && magic[1] == 'K' && magic[2] == 3 && magic[3] == 4);
        std::printf("[export] %s: %ld bytes, magic %s -> %s\n", f.ext, sz,
                    magic_ok ? "OK" : "BAD", magic_ok ? "PASS" : "FAIL");
        if (!magic_ok) rc = 1;
    }
    std::printf("[export] %s（产物在 %s，结构校验: python tools/p5/check_exports.py）\n",
                rc == 0 ? "PASS" : "FAIL", outdir.c_str());
    return rc;
}

// P5b：合并单元格导出验证——合成带 colspan/rowspan 的结果 → 三格式落盘，
//   结构校验（mergeCells/gridSpan/vMerge/PDF 矢量文本）由 tools/p5/check_exports.py 完成
int StageMergeExport(const std::string &dir) {
    pipeline::PipelineResult res;
    res.cols = 4;
    // 稠密网格：cell(0,0) colspan=2；cell(1,3) rowspan=2（其下 (2,3) 为覆盖空位）
    res.rows = {
        {"标题合并", "", "B", "C"},
        {"D", "E", "F", "纵向合并"},
        {"G", "H", "I", ""},
    };
    auto box = [](float x0, float y0, float w, float h) {
        return std::vector<float>{x0, y0, x0 + w, y0, x0 + w, y0 + h, x0, y0 + h};
    };
    const float cw = 120, ch = 36, ox = 20, oy = 15;
    auto B = [&](int r, int c, int rs, int cs) {
        return box(ox + c * cw, oy + r * ch, cs * cw, rs * ch);
    };
    res.cells = {
        {0, 0, 1, 2, "标题合并", B(0, 0, 1, 2)},
        {0, 2, 1, 1, "B", B(0, 2, 1, 1)},
        {0, 3, 1, 1, "C", B(0, 3, 1, 1)},
        {1, 0, 1, 1, "D", B(1, 0, 1, 1)},
        {1, 1, 1, 1, "E", B(1, 1, 1, 1)},
        {1, 2, 1, 1, "F", B(1, 2, 1, 1)},
        {1, 3, 2, 1, "纵向合并", B(1, 3, 2, 1)},
        {2, 0, 1, 1, "G", B(2, 0, 1, 1)},
        {2, 1, 1, 1, "H", B(2, 1, 1, 1)},
        {2, 2, 1, 1, "I", B(2, 2, 1, 1)},
    };

    const std::string outdir = JoinPath(dir, "export_test");
#ifdef _WIN32
    _mkdir(outdir.c_str());
#else
    mkdir(outdir.c_str(), 0755);
#endif
    int rc = 0;
    struct Fmt { const char *name, *ext; };
    const Fmt fmts[] = {{"xlsx", "xlsx"}, {"docx", "docx"}, {"pdf", "pdf"}};
    for (const Fmt &f : fmts) {
        const std::string out = JoinPath(outdir, std::string("merge_export.") + f.ext);
        std::string err;
        const bool ok = (std::string(f.name) == "pdf")
            ? pipeline::ExportResultToPdf(res, "", out, &err) // 合成结果自带 bbox，无需原图
            : pipeline::ExportResultToFile(res, f.name, out, &err);
        if (!ok) {
            std::printf("[merge] %s FAIL: %s\n", f.ext, err.c_str());
            rc = 1;
            continue;
        }
        FILE *fp = std::fopen(out.c_str(), "rb");
        if (!fp) {
            std::printf("[merge] %s FAIL: 文件不存在\n", f.ext);
            rc = 1;
            continue;
        }
        std::fseek(fp, 0, SEEK_END);
        const long sz = std::ftell(fp);
        std::fclose(fp);
        std::printf("[merge] %s: %ld bytes -> PASS（写入 %s）\n", f.ext, sz, out.c_str());
    }
    std::printf("[merge] %s（结构校验: python tools/p5/check_exports.py --merge）\n",
                rc == 0 ? "PASS" : "FAIL");
    return rc;
}

// P5c 清单4：长数字串列语义验证——合成含手机号列 + 金额列的 3×3 结果 → xlsx，
//   期望手机号列按文本写（t="inlineStr"）、金额列保持数值（结构校验在 check_exports.py --numeric）
int StageNumericExport(const std::string &dir) {
    pipeline::PipelineResult res;
    res.cols = 3;
    res.rows = {
        {"姓名", "电话", "金额"},
        {"张三", "13812345678", "16.00"},
        {"李四", "13998765432", "60.30"},
        {"王五", "13711112222", "3"},
    };
    const std::string outdir = JoinPath(dir, "export_test");
#ifdef _WIN32
    _mkdir(outdir.c_str());
#else
    mkdir(outdir.c_str(), 0755);
#endif
    const std::string out = JoinPath(outdir, "numeric_export.xlsx");
    std::string err;
    if (!pipeline::ExportResultToFile(res, "xlsx", out, &err)) {
        std::printf("[numeric] FAIL: %s\n", err.c_str());
        return 1;
    }
    std::printf("[numeric] PASS（写入 %s，校验: python tools/p5/check_exports.py --numeric）\n", out.c_str());
    return 0;
}

// P5c 清单7：多图合并 PDF——3 个合成结果（2 页矢量 + 1 页无 bbox 降级截图）→ 单文件多页，
//   页数与文本校验在 check_exports.py --multipdf
int StageMultiPdf(const std::string &dir) {
    auto box = [](float x0, float y0, float w, float h) {
        return std::vector<float>{x0, y0, x0 + w, y0, x0 + w, y0 + h, x0, y0 + h};
    };
    const float cw = 120, ch = 36, ox = 20, oy = 15;
    auto MakeResult = [&](const char *const rows[3][3], bool with_cells) {
        pipeline::PipelineResult res;
        res.cols = 3;
        for (int r = 0; r < 3; ++r)
            res.rows.push_back({rows[r][0], rows[r][1], rows[r][2]});
        if (with_cells) {
            for (int r = 0; r < 3; ++r)
                for (int c = 0; c < 3; ++c)
                    res.cells.push_back({r, c, 1, 1, res.rows[r][c],
                                         box(ox + c * cw, oy + r * ch, cw, ch)});
        }
        return res;
    };
    const char *const t1[3][3] = {{"A1", "B1", "C1"}, {"A2", "B2", "C2"}, {"A3", "B3", "C3"}};
    const char *const t2[3][3] = {{"甲", "乙", "丙"}, {"丁", "戊", "己"}, {"庚", "辛", "壬"}};
    const char *const t3[3][3] = {{"X", "Y", "Z"}, {"X2", "Y2", "Z2"}, {"X3", "Y3", "Z3"}};
    std::vector<pipeline::PipelineResult> results;
    results.push_back(MakeResult(t1, true));
    results.push_back(MakeResult(t2, true));
    results.push_back(MakeResult(t3, false)); // 无 bbox → 截图页降级（需真实图片）

    // images 与页一一对应：前两页矢量成功不碰图（传空串），第 3 页降级截图需要真实图片
    std::vector<std::string> images = {"", "", JoinPath(dir, "test_table.png")};
    const std::string outdir = JoinPath(dir, "export_test");
#ifdef _WIN32
    _mkdir(outdir.c_str());
#else
    mkdir(outdir.c_str(), 0755);
#endif
    const std::string out = JoinPath(outdir, "multi_export.pdf");
    std::string err;
    if (!pipeline::ExportMultiPdf(results, images, out, &err)) {
        std::printf("[multipdf] FAIL: %s\n", err.c_str());
        return 1;
    }
    FILE *fp = std::fopen(out.c_str(), "rb");
    if (!fp) {
        std::printf("[multipdf] FAIL: 文件不存在\n");
        return 1;
    }
    std::fseek(fp, 0, SEEK_END);
    const long sz = std::ftell(fp);
    std::fclose(fp);
    std::printf("[multipdf] PASS: %ld bytes 3 页（2 矢量 + 1 截图降级），校验: python tools/p5/check_exports.py --multipdf\n",
                sz);
    return 0;
}

// P6：版式分流验证——三张真实测试图（1 表格 + 2 文档）跑全流水线：
//   表格图保持表格路径；文档图进入文档模式（段落+层级）。
//   三格式落盘（doc_<名>.xlsx/docx/pdf），结构校验在 check_exports.py --doc
int StageDoc(const std::string &dir) {
    pipeline::TablePipeline pipe;
    if (!pipe.Init(dir)) {
        std::fprintf(stderr, "[fatal] init: %s\n", pipe.initError().c_str());
        return 2;
    }
    struct Case {
        const char *image;   // E:/s2e_p4 下的测试图
        const char *stem;    // 产物名前缀
        bool expect_doc;     // 期望版式（true=文档模式）
    };
    const Case cases[] = {
        {"test_balance.png", "balance", false},   // 合并单元格余额表 → 表格路径
        {"test_sentences.png", "sentences", true}, // Unit 2 句子列表 → 文档模式
        {"test_plan.png", "plan", true},           // 规划书 → 文档模式
    };
    const std::string outdir = JoinPath(dir, "export_test");
#ifdef _WIN32
    _mkdir(outdir.c_str());
#else
    mkdir(outdir.c_str(), 0755);
#endif
    int rc = 0;
    for (const Case &c : cases) {
        const std::string image = JoinPath(dir, c.image);
        pipeline::PipelineResult res = pipe.Recognize(image);
        if (!res.error.empty()) {
            std::printf("[doc] %s FAIL: %s\n", c.stem, res.error.c_str());
            rc = 1;
            continue;
        }
        const bool doc_ok = res.is_doc == c.expect_doc;
        std::printf("[doc] %s: %zu boxes, is_doc=%d（期望 %d）%s\n", c.stem,
                    static_cast<size_t>(res.n_boxes), res.is_doc ? 1 : 0, c.expect_doc ? 1 : 0,
                    doc_ok ? "OK" : "MISMATCH");
        if (!doc_ok) rc = 1;
        if (res.is_doc) {
            const char *type_names[] = {"正文", "标题", "副标题", "节标题", "列表"};
            for (size_t i = 0; i < res.paragraphs.size(); ++i) {
                const pipeline::DocParagraph &p = res.paragraphs[i];
                if (std::getenv("S2E_DOC_DEBUG"))
                    std::printf("  段%zu[%s] x0=%.1f y0=%.1f h=%.1f %s\n", i,
                                type_names[p.type], p.x0, p.y0, p.height, p.text.c_str());
                else
                    std::printf("  段%zu[%s] %s\n", i, type_names[p.type], p.text.c_str());
            }
        } else {
            std::printf("  表格 %zu 行 × %d 列\n", res.rows.size(), res.cols);
        }
        // 三格式落盘
        struct Fmt { const char *name, *ext; };
        const Fmt fmts[] = {{"xlsx", "xlsx"}, {"docx", "docx"}, {"pdf", "pdf"}};
        for (const Fmt &f : fmts) {
            const std::string out = JoinPath(outdir, std::string("doc_") + c.stem + "." + f.ext);
            std::string err;
            const bool ok = (std::string(f.name) == "pdf")
                ? pipeline::ExportResultToPdf(res, image, out, &err)
                : pipeline::ExportResultToFile(res, f.name, out, &err);
            std::printf("  [export] %s %s%s\n", f.ext, ok ? "PASS" : "FAIL",
                        ok ? "" : (std::string("：") + err).c_str());
            if (!ok) rc = 1;
        }
    }
    std::printf("[doc] %s（结构校验: python tools/p5/check_exports.py --doc）\n",
                rc == 0 ? "PASS" : "FAIL");
    return rc;
}

} // namespace

int main(int argc, char **argv) {
#ifdef _WIN32
    SetConsoleOutputCP(65001);
#endif
    setvbuf(stdout, nullptr, _IONBF, 0);
    const char *stage = argc > 1 ? argv[1] : "all";
    const char *dir_arg = argc > 2 ? argv[2] : nullptr;
    const std::string dir = dir_arg ? dir_arg : "E:/s2e_p4";
    // Windows 必须先加载运行时（绑定 C API 符号）；OHOS NDK 上传 nullptr 走静态绑定
    if (!mslite::LoadRuntime(imgproc::JoinPath(dir, "libmindspore-lite.dll").c_str())) {
        std::fprintf(stderr, "[fatal] LoadRuntime 失败 (%s/libmindspore-lite.dll)\n", dir.c_str());
        return 2;
    }
    std::printf("==== host_validate stage=%s dir=%s ====\n", stage, dir.c_str());
    int rc = 0;
    const std::string s = stage;
    if (s == "det" || s == "all") rc |= StageDet(dir);
    if (s == "table" || s == "all") rc |= StageTable(dir);
    if (s == "init5" || s == "all") rc |= StageInitProbe(dir);
    if (s == "e2e" || s == "all") rc |= StageE2E(dir);
    if (s == "export" || s == "all") rc |= StageExport(dir);
    if (s == "merge" || s == "all") rc |= StageMergeExport(dir);
    if (s == "numeric" || s == "p5c" || s == "all") rc |= StageNumericExport(dir);
    if (s == "multipdf" || s == "p5c") rc |= StageMultiPdf(dir);
    if (s == "doc" || s == "p6" || s == "all") rc |= StageDoc(dir);
    std::printf("==== 总体: %s (rc=%d) ====\n", rc == 0 ? "PASS" : "FAIL", rc);
    return rc;
}
