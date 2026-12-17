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
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include "pipeline/pipeline.h"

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
    napi_create_string_utf8(env, "snap2excel-harmony 0.5.0 (pipeline: mslite det/rec/table + export xlsx/docx/pdf, P5)",
                            NAPI_AUTO_LENGTH, &v);
    return v;
}

// ---- 导出（P5）：exportTable(imagePath, modelDir, format, outDir) → Promise<string> ----
// 流程：EnsureInit → Recognize → 按格式写 outDir/table_export.<ext>，resolve 返回完整文件路径。
// 无状态设计（导出独立重跑识别）：设备端重识别约 1s，避免缓存一致性问题。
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
    pipeline::PipelineResult result = g_pipeline.Recognize(ctx->image_path);
    if (!result.error.empty()) {
        ctx->error = result.error;
        return;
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

EXTERN_C_START
static napi_value Init(napi_env env, napi_value exports) {
    // 与 Index.d.ts 对齐：导出名为 ocrNative 的对象，方法挂在其上
    napi_value ocr = nullptr;
    napi_create_object(env, &ocr);
    napi_property_descriptor desc[] = {
        {"recognizeTable", nullptr, RecognizeTable, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"exportTable", nullptr, ExportTable, nullptr, nullptr, nullptr, napi_default, nullptr},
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
