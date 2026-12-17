// ocr_napi.cpp —— NAPI 入口：把 ArkTS 调用桥接到 C++ 识别流水线（P4 接入 MindSpore Lite）。
//
// recognizeTable(imagePath, modelDir) → Promise<{
//   rows: string[][], rowCount, colCount, engine, costMs, error?
// }>
//
// 线程模型：识别在 libuv 异步线程执行；模型进程级单例、Init 一次常驻
// （Windows 验证表明 MSLite 运行时退出清理有 fail-fast 风险，常驻不销毁同样适用
// 于真机——应用进程存活期间重复 Recognize，不做 Model 重建）。
#include "napi/native_api.h"
#include <hilog/log.h>
#include <cstdio>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include "pipeline/pipeline.h"
#include "pipeline/doc_enhance.h"

// hilog/log.h 已把 LOG_DOMAIN/LOG_TAG 定义为宏，先取消再自定义
#undef LOG_DOMAIN
#undef LOG_TAG
static constexpr int LOG_DOMAIN = 0x0000;
static constexpr const char *LOG_TAG = "Snap2ExcelNative";

// ---- 进程级单例流水线（模型常驻，Init 一次） ----
static pipeline::TablePipeline g_pipeline;
static std::mutex g_pipeline_mutex;
static bool g_init_ok = false;
static std::string g_init_dir; // 已初始化的 modelDir（重复调用直接复用）

static void EnsureInit(const std::string &model_dir, std::string *err) {
    std::lock_guard<std::mutex> lock(g_pipeline_mutex);
    if (g_init_ok && g_init_dir == model_dir) return;
    g_init_ok = false;
    g_init_dir.clear();
    if (g_pipeline.Init(model_dir, 4)) {
        g_init_ok = true;
        g_init_dir = model_dir;
        OH_LOG_Print(LOG_APP, LOG_INFO, LOG_DOMAIN, LOG_TAG, "pipeline init ok: %{public}s", model_dir.c_str());
    } else {
        *err = g_pipeline.initError();
        OH_LOG_Print(LOG_APP, LOG_ERROR, LOG_DOMAIN, LOG_TAG, "pipeline init failed: %{public}s", err->c_str());
    }
}

// ---- 识别结果缓存（P5c 清单3）：进程级常驻（按 image_path+modelDir 键， ----
// 容量 8 环形清理）。导出命中缓存直接复用，省去约 1s 的重复识别；多图逐张
// 识别后导出合并 PDF 时全部命中。
static std::mutex g_cache_mutex;
static std::map<std::string, pipeline::PipelineResult> g_cache;

void CacheStore(const std::string &key, const pipeline::PipelineResult &r) {
    std::lock_guard<std::mutex> lock(g_cache_mutex);
    if (g_cache.size() >= 8) g_cache.clear(); // 简单容量控制：清空重来（8 张窗口足够 UI 场景）
    g_cache[key] = r;
}

bool CacheLoad(const std::string &key, pipeline::PipelineResult *r) {
    std::lock_guard<std::mutex> lock(g_cache_mutex);
    auto it = g_cache.find(key);
    if (it == g_cache.end() || it->second.rows.empty()) return false;
    *r = it->second;
    return true;
}

static std::string GetStr(napi_env env, napi_value v) {
    size_t len = 0;
    napi_get_value_string_utf8(env, v, nullptr, 0, &len);
    std::string s(len, '\0');
    if (len > 0) napi_get_value_string_utf8(env, v, &s[0], len + 1, &len);
    return s;
}

// ---- Promise 实现 ----
struct RecognizeContext {
    napi_deferred deferred;
    napi_async_work work = nullptr;
    std::string image_path;
    std::string model_dir;
    pipeline::PipelineResult result;
    std::string init_err;
};

static void StripFileScheme(std::string *p) {
    // file://data/... → /data/...（沙箱文件 URI）；file://media/... 由 ArkTS 侧预先拷贝，不走到这里
    const std::string kScheme = "file://";
    if (p->rfind(kScheme, 0) == 0) p->erase(0, kScheme.size());
}

static void ExecuteRecognize(napi_env env, void *data) {
    auto *ctx = static_cast<RecognizeContext *>(data);
    EnsureInit(ctx->model_dir, &ctx->init_err);
    if (!g_init_ok) return;
    StripFileScheme(&ctx->image_path);
    ctx->result = g_pipeline.Recognize(ctx->image_path);
    if (ctx->result.error.empty())
        CacheStore(ctx->image_path + '\x1f' + ctx->model_dir, ctx->result);
    OH_LOG_Print(LOG_APP, LOG_INFO, LOG_DOMAIN, LOG_TAG,
                 "recognize done: rows=%zu cost=%lldms det=%.1f rec=%.1f table=%.1f",
                 ctx->result.rows.size(), ctx->result.costMs, ctx->result.detMs, ctx->result.recMs,
                 ctx->result.tableMs);
}

static void CompleteRecognize(napi_env env, napi_status status, void *data) {
    auto *ctx = static_cast<RecognizeContext *>(data);
    napi_value outer;
    napi_create_object(env, &outer);

    if (!g_init_ok && !ctx->init_err.empty()) {
        // 模型初始化失败：reject，ArkTS 侧展示原因
        napi_value msg;
        napi_create_string_utf8(env, ("模型初始化失败: " + ctx->init_err).c_str(), NAPI_AUTO_LENGTH, &msg);
        napi_reject_deferred(env, ctx->deferred, msg);
    } else if (!ctx->result.error.empty()) {
        napi_value msg;
        napi_create_string_utf8(env, ctx->result.error.c_str(), NAPI_AUTO_LENGTH, &msg);
        napi_reject_deferred(env, ctx->deferred, msg);
    } else {
        napi_value rowsArr;
        napi_create_array(env, &rowsArr);
        for (size_t r = 0; r < ctx->result.rows.size(); ++r) {
            napi_value rowArr;
            napi_create_array(env, &rowArr);
            for (size_t c = 0; c < ctx->result.rows[r].size(); ++c) {
                napi_value v;
                napi_create_string_utf8(env, ctx->result.rows[r][c].c_str(), NAPI_AUTO_LENGTH, &v);
                napi_set_element(env, rowArr, static_cast<uint32_t>(c), v);
            }
            napi_set_element(env, rowsArr, static_cast<uint32_t>(r), rowArr);
        }
        napi_set_named_property(env, outer, "rows", rowsArr);

        // 文档模式（P6）：isDoc + 段落列表与类型（0正文 1标题 2副标题 3节标题 4列表项）
        napi_value isDocV;
        napi_get_boolean(env, ctx->result.is_doc, &isDocV);
        napi_set_named_property(env, outer, "isDoc", isDocV);
        napi_value parasArr;
        napi_create_array(env, &parasArr);
        napi_value typesArr;
        napi_create_array(env, &typesArr);
        for (size_t i = 0; i < ctx->result.paragraphs.size(); ++i) {
            napi_value v, t;
            napi_create_string_utf8(env, ctx->result.paragraphs[i].text.c_str(), NAPI_AUTO_LENGTH, &v);
            napi_set_element(env, parasArr, static_cast<uint32_t>(i), v);
            napi_create_int32(env, ctx->result.paragraphs[i].type, &t);
            napi_set_element(env, typesArr, static_cast<uint32_t>(i), t);
        }
        napi_set_named_property(env, outer, "paragraphs", parasArr);
        napi_set_named_property(env, outer, "paragraphTypes", typesArr);

        napi_value rowCountV, colCountV, engineV, costV;
        napi_create_int32(env, static_cast<int32_t>(ctx->result.rows.size()), &rowCountV);
        napi_create_int32(env, ctx->result.cols, &colCountV);
        napi_create_string_utf8(env, ctx->result.engine.c_str(), NAPI_AUTO_LENGTH, &engineV);
        napi_create_int64(env, ctx->result.costMs, &costV);
        napi_set_named_property(env, outer, "rowCount", rowCountV);
        napi_set_named_property(env, outer, "colCount", colCountV);
        napi_set_named_property(env, outer, "engine", engineV);
        napi_set_named_property(env, outer, "costMs", costV);
        napi_resolve_deferred(env, ctx->deferred, outer);
    }
    napi_delete_async_work(env, ctx->work);
    delete ctx;
}

static napi_value RecognizeTable(napi_env env, napi_callback_info info) {
    size_t argc = 2;
    napi_value args[2] = {nullptr, nullptr};
    napi_get_cb_info(env, info, &argc, args, nullptr, nullptr);
    if (argc < 2) {
        napi_throw_error(env, nullptr, "recognizeTable(imagePath, modelDir) 需要两个参数");
        return nullptr;
    }

    auto *ctx = new RecognizeContext();
    ctx->image_path = GetStr(env, args[0]);
    ctx->model_dir = GetStr(env, args[1]);

    napi_value promise;
    napi_create_promise(env, &ctx->deferred, &promise);

    napi_value resource;
    napi_create_string_utf8(env, "recognizeTable", NAPI_AUTO_LENGTH, &resource);
    napi_create_async_work(env, nullptr, resource, ExecuteRecognize, CompleteRecognize, ctx, &ctx->work);
    napi_queue_async_work(env, ctx->work);
    return promise;
}

static napi_value EngineVersion(napi_env env, napi_callback_info info) {
    napi_value v;
    napi_create_string_utf8(env, "snap2excel-harmony 0.6.0 (pipeline: mslite det/rec/table + export xlsx/docx/pdf/multi-pdf + result cache, P5c)",
                            NAPI_AUTO_LENGTH, &v);
    return v;
}

// ---- 导出（P5）：exportTable(imagePath, modelDir, format, outDir) → Promise<string> ----
// 流程：EnsureInit → 取识别结果（缓存命中直接复用，未命中才重跑识别）→
//       按格式写 outDir/table_export.<ext>，resolve 返回完整文件路径。
struct ExportContext {
    napi_deferred deferred;
    napi_async_work work = nullptr;
    std::string image_path;
    std::string model_dir;
    std::string format; // xlsx / docx / pdf
    std::string out_dir;
    std::string out_file;   // 成功时的完整输出路径
    size_t out_bytes = 0;
    std::string error;      // 非空 = 失败原因
};

static void ExecuteExport(napi_env env, void *data) {
    auto *ctx = static_cast<ExportContext *>(data);
    EnsureInit(ctx->model_dir, &ctx->error);
    if (!g_init_ok) return;
    StripFileScheme(&ctx->image_path);
    // 清单3：优先取缓存（recognizeTable 成功后已存），未命中才重识别
    const std::string cache_key = ctx->image_path + '\x1f' + ctx->model_dir;
    pipeline::PipelineResult result;
    if (!CacheLoad(cache_key, &result)) {
        result = g_pipeline.Recognize(ctx->image_path);
        if (!result.error.empty()) {
            ctx->error = result.error;
            return;
        }
        CacheStore(cache_key, result);
    }
    std::string ext = ctx->format == "pdf" ? "pdf" : (ctx->format == "docx" ? "docx" : "xlsx");
    ctx->out_file = ctx->out_dir + "/table_export." + ext;
    std::string err;
    bool ok = false;
    if (ctx->format == "pdf") {
        ok = pipeline::ExportResultToPdf(result, ctx->image_path, ctx->out_file, &err);
    } else {
        ok = pipeline::ExportResultToFile(result, ctx->format, ctx->out_file, &err);
    }
    if (!ok) {
        ctx->error = err.empty() ? "导出失败" : err;
        return;
    }
    FILE *f = std::fopen(ctx->out_file.c_str(), "rb");
    if (f) {
        std::fseek(f, 0, SEEK_END);
        ctx->out_bytes = static_cast<size_t>(std::ftell(f));
        std::fclose(f);
    }
    OH_LOG_Print(LOG_APP, LOG_INFO, LOG_DOMAIN, LOG_TAG, "export ok: %{public}s (%zu bytes)",
                 ctx->out_file.c_str(), ctx->out_bytes);
}

static void CompleteExport(napi_env env, napi_status status, void *data) {
    auto *ctx = static_cast<ExportContext *>(data);
    if (!ctx->error.empty() || ctx->out_file.empty()) {
        napi_value msg;
        napi_create_string_utf8(env, ctx->error.c_str(), NAPI_AUTO_LENGTH, &msg);
        napi_reject_deferred(env, ctx->deferred, msg);
    } else {
        napi_value path;
        napi_create_string_utf8(env, ctx->out_file.c_str(), NAPI_AUTO_LENGTH, &path);
        napi_resolve_deferred(env, ctx->deferred, path);
    }
    napi_delete_async_work(env, ctx->work);
    delete ctx;
}

static napi_value ExportTable(napi_env env, napi_callback_info info) {
    size_t argc = 4;
    napi_value args[4] = {nullptr, nullptr, nullptr, nullptr};
    napi_get_cb_info(env, info, &argc, args, nullptr, nullptr);
    if (argc < 4) {
        napi_throw_error(env, nullptr, "exportTable(imagePath, modelDir, format, outDir) 需要四个参数");
        return nullptr;
    }
    auto *ctx = new ExportContext();
    ctx->image_path = GetStr(env, args[0]);
    ctx->model_dir = GetStr(env, args[1]);
    ctx->format = GetStr(env, args[2]);
    ctx->out_dir = GetStr(env, args[3]);

    napi_value promise;
    napi_create_promise(env, &ctx->deferred, &promise);
    napi_value resource;
    napi_create_string_utf8(env, "exportTable", NAPI_AUTO_LENGTH, &resource);
    napi_create_async_work(env, nullptr, resource, ExecuteExport, CompleteExport, ctx, &ctx->work);
    napi_queue_async_work(env, ctx->work);
    return promise;
}

// ---- 多图合并 PDF（P5c 清单7）：exportMultiPdf(imagePaths[], modelDir, outDir) ----
// 每张图一页：矢量还原页优先，无 bbox/无字体逐页降级截图页。识别同样走缓存。
struct MultiExportContext {
    napi_deferred deferred;
    napi_async_work work = nullptr;
    std::vector<std::string> image_paths;
    std::string model_dir;
    std::string out_dir;
    std::string out_file;
    size_t out_bytes = 0;
    std::string error;
};

static void ExecuteMultiExport(napi_env env, void *data) {
    auto *ctx = static_cast<MultiExportContext *>(data);
    if (ctx->image_paths.empty()) {
        ctx->error = "没有可导出的图片";
        return;
    }
    EnsureInit(ctx->model_dir, &ctx->error);
    if (!g_init_ok) return;
    std::vector<pipeline::PipelineResult> results;
    for (size_t i = 0; i < ctx->image_paths.size(); ++i) {
        StripFileScheme(&ctx->image_paths[i]);
        const std::string cache_key = ctx->image_paths[i] + '\x1f' + ctx->model_dir;
        pipeline::PipelineResult result;
        if (!CacheLoad(cache_key, &result)) {
            result = g_pipeline.Recognize(ctx->image_paths[i]);
            if (!result.error.empty()) {
                ctx->error = "第 " + std::to_string(i + 1) + " 张识别失败: " + result.error;
                return;
            }
            CacheStore(cache_key, result);
        }
        results.push_back(std::move(result));
    }
    ctx->out_file = ctx->out_dir + "/table_export_multi.pdf";
    std::string err;
    if (!pipeline::ExportMultiPdf(results, ctx->image_paths, ctx->out_file, &err)) {
        ctx->error = err.empty() ? "合并 PDF 导出失败" : err;
        return;
    }
    FILE *f = std::fopen(ctx->out_file.c_str(), "rb");
    if (f) {
        std::fseek(f, 0, SEEK_END);
        ctx->out_bytes = static_cast<size_t>(std::ftell(f));
        std::fclose(f);
    }
    OH_LOG_Print(LOG_APP, LOG_INFO, LOG_DOMAIN, LOG_TAG,
                 "multi export ok: %{public}s (%zu bytes, %zu pages)",
                 ctx->out_file.c_str(), ctx->out_bytes, results.size());
}

static void CompleteMultiExport(napi_env env, napi_status status, void *data) {
    auto *ctx = static_cast<MultiExportContext *>(data);
    if (!ctx->error.empty() || ctx->out_file.empty()) {
        napi_value msg;
        napi_create_string_utf8(env, ctx->error.c_str(), NAPI_AUTO_LENGTH, &msg);
        napi_reject_deferred(env, ctx->deferred, msg);
    } else {
        napi_value path;
        napi_create_string_utf8(env, ctx->out_file.c_str(), NAPI_AUTO_LENGTH, &path);
        napi_resolve_deferred(env, ctx->deferred, path);
    }
    napi_delete_async_work(env, ctx->work);
    delete ctx;
}

static napi_value ExportMultiPdfNapi(napi_env env, napi_callback_info info) {
    size_t argc = 3;
    napi_value args[3] = {nullptr, nullptr, nullptr};
    napi_get_cb_info(env, info, &argc, args, nullptr, nullptr);
    if (argc < 3) {
        napi_throw_error(env, nullptr, "exportMultiPdf(imagePaths, modelDir, outDir) 需要三个参数");
        return nullptr;
    }
    auto *ctx = new MultiExportContext();
    ctx->model_dir = GetStr(env, args[1]);
    ctx->out_dir = GetStr(env, args[2]);
    // args[0]: string 数组
    uint32_t n = 0;
    napi_get_array_length(env, args[0], &n);
    for (uint32_t i = 0; i < n; ++i) {
        napi_value item;
        if (napi_get_element(env, args[0], i, &item) == napi_ok)
            ctx->image_paths.push_back(GetStr(env, item));
    }

    napi_value promise;
    napi_create_promise(env, &ctx->deferred, &promise);
    napi_value resource;
    napi_create_string_utf8(env, "exportMultiPdf", NAPI_AUTO_LENGTH, &resource);
    napi_create_async_work(env, nullptr, resource, ExecuteMultiExport, CompleteMultiExport, ctx, &ctx->work);
    napi_queue_async_work(env, ctx->work);
    return promise;
}

// ---- 拍照增强（P11）：enhancePhoto(imagePath, outDir) → Promise<string> ----
// 自动文档检测 + 透视矫正 + 去阴影，resolve 返回 JSON 字符串：
// {"ok":true,"path":"<输出JPEG路径>","rectified":bool,"shadowRemoved":bool}
struct EnhanceContext {
    napi_deferred deferred;
    napi_async_work work = nullptr;
    std::string image_path;
    std::string out_dir;
    docenhance::EnhanceResult result;
};

static void ExecuteEnhance(napi_env env, void *data) {
    auto *ctx = static_cast<EnhanceContext *>(data);
    StripFileScheme(&ctx->image_path);
    ctx->result = docenhance::EnhancePhoto(ctx->image_path, ctx->out_dir);
    OH_LOG_Print(LOG_APP, LOG_INFO, LOG_DOMAIN, LOG_TAG,
                 "enhance photo: ok=%d rectified=%d out=%{public}s",
                 ctx->result.ok ? 1 : 0, ctx->result.rectified ? 1 : 0,
                 ctx->result.out_path.c_str());
}

static void CompleteEnhance(napi_env env, napi_status status, void *data) {
    auto *ctx = static_cast<EnhanceContext *>(data);
    if (!ctx->result.ok || ctx->result.out_path.empty()) {
        napi_value msg;
        napi_create_string_utf8(env, ctx->result.error.c_str(), NAPI_AUTO_LENGTH, &msg);
        napi_reject_deferred(env, ctx->deferred, msg);
    } else {
        const std::string json = std::string("{\"ok\":true,\"path\":\"") + ctx->result.out_path +
                                 "\",\"rectified\":" + (ctx->result.rectified ? "true" : "false") +
                                 ",\"shadowRemoved\":" + (ctx->result.shadow_removed ? "true" : "false") + "}";
        napi_value v;
        napi_create_string_utf8(env, json.c_str(), NAPI_AUTO_LENGTH, &v);
        napi_resolve_deferred(env, ctx->deferred, v);
    }
    napi_delete_async_work(env, ctx->work);
    delete ctx;
}

static napi_value EnhancePhotoNapi(napi_env env, napi_callback_info info) {
    size_t argc = 2;
    napi_value args[2] = {nullptr, nullptr};
    napi_get_cb_info(env, info, &argc, args, nullptr, nullptr);
    if (argc < 2) {
        napi_throw_error(env, nullptr, "enhancePhoto(imagePath, outDir) 需要两个参数");
        return nullptr;
    }
    auto *ctx = new EnhanceContext();
    ctx->image_path = GetStr(env, args[0]);
    ctx->out_dir = GetStr(env, args[1]);
    napi_value promise;
    napi_create_promise(env, &ctx->deferred, &promise);
    napi_value resource;
    napi_create_string_utf8(env, "enhancePhoto", NAPI_AUTO_LENGTH, &resource);
    napi_create_async_work(env, nullptr, resource, ExecuteEnhance, CompleteEnhance, ctx, &ctx->work);
    napi_queue_async_work(env, ctx->work);
    return promise;
}

EXTERN_C_START
static napi_value Init(napi_env env, napi_value exports) {
    // 与 Index.d.ts 对齐：导出名为 ocrNative 的对象，方法挂在其上
    napi_value ocr = nullptr;
    napi_create_object(env, &ocr);
    napi_property_descriptor desc[] = {
        {"recognizeTable", nullptr, RecognizeTable, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"exportTable", nullptr, ExportTable, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"exportMultiPdf", nullptr, ExportMultiPdfNapi, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"enhancePhoto", nullptr, EnhancePhotoNapi, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"engineVersion", nullptr, EngineVersion, nullptr, nullptr, nullptr, napi_default, nullptr},
    };
    napi_define_properties(env, ocr, sizeof(desc) / sizeof(desc[0]), desc);
    napi_set_named_property(env, exports, "ocrNative", ocr);
    return exports;
}
EXTERN_C_END

static napi_module demoModule = {
    .nm_version = 1,
    .nm_flags = 0,
    .nm_filename = nullptr,
    .nm_register_func = Init,
    .nm_modname = "entry",
    .nm_priv = ((void *)0),
    .reserved = {0},
};

extern "C" __attribute__((constructor)) void RegisterEntryModule(void) { napi_module_register(&demoModule); }
