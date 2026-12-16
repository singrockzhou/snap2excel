// mslite_runner.cpp —— MindSpore Lite C API 封装实现（见 mslite_runner.h）。
#include "mslite_runner.h"

#include <cstdio>
#include <cstring>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <cstdlib> // _wsplitpath/_wmakepath
#endif

namespace mslite {

namespace {

// ---- C API 函数指针类型（签名与 runtime/include/c_api/*.h 完全一致） ----
using FnMSContextCreate = MSContextHandle (*)();
using FnMSContextDestroy = void (*)(MSContextHandle *);
using FnMSContextSetThreadNum = void (*)(MSContextHandle, int32_t);
using FnMSDeviceInfoCreate = MSDeviceInfoHandle (*)(int);
using FnMSDeviceInfoDestroy = void (*)(MSDeviceInfoHandle *);
using FnMSContextAddDeviceInfo = void (*)(MSContextHandle, MSDeviceInfoHandle);
using FnMSModelCreate = MSModelHandle (*)();
using FnMSModelDestroy = void (*)(MSModelHandle *);
using FnMSModelBuildFromFile = int (*)(MSModelHandle, const char *, int, MSContextHandle);
using FnMSModelGetInputs = MSTensorHandleArray (*)(MSModelHandle);
using FnMSModelGetOutputs = MSTensorHandleArray (*)(MSModelHandle);
using FnMSTensorGetName = const char *(*)(MSTensorHandle);
using FnMSTensorGetShape = const int64_t *(*)(MSTensorHandle, size_t *);
using FnMSTensorGetElementNum = int64_t (*)(MSTensorHandle);
using FnMSTensorGetDataType = int (*)(MSTensorHandle);
using FnMSTensorSetData = void (*)(MSTensorHandle, void *);
using FnMSTensorGetData = const void *(*)(MSTensorHandle);
using FnMSModelPredict = int (*)(MSModelHandle, const MSTensorHandleArray, MSTensorHandleArray *, void *, void *);

struct Api {
    FnMSContextCreate ContextCreate = nullptr;
    FnMSContextDestroy ContextDestroy = nullptr;
    FnMSContextSetThreadNum ContextSetThreadNum = nullptr;
    FnMSDeviceInfoCreate DeviceInfoCreate = nullptr;
    FnMSDeviceInfoDestroy DeviceInfoDestroy = nullptr;
    FnMSContextAddDeviceInfo ContextAddDeviceInfo = nullptr;
    FnMSModelCreate ModelCreate = nullptr;
    FnMSModelDestroy ModelDestroy = nullptr;
    FnMSModelBuildFromFile ModelBuildFromFile = nullptr;
    FnMSModelGetInputs ModelGetInputs = nullptr;
    FnMSModelGetOutputs ModelGetOutputs = nullptr;
    FnMSTensorGetName TensorGetName = nullptr;
    FnMSTensorGetShape TensorGetShape = nullptr;
    FnMSTensorGetElementNum TensorGetElementNum = nullptr;
    FnMSTensorGetDataType TensorGetDataType = nullptr;
    FnMSTensorSetData TensorSetData = nullptr;
    FnMSTensorGetData TensorGetData = nullptr;
    FnMSModelPredict ModelPredict = nullptr;
};

Api g;

} // namespace

#ifdef _WIN32

// 崩溃安全日志（立即落盘），用于定位加载阶段的 fail-fast。
// 仅当设置了环境变量 S2E_MSLITE_LOG（日志文件路径）时才写，鸿蒙真机上默认关闭。
static void LogStep(const char *msg) {
    const char *path = std::getenv("S2E_MSLITE_LOG");
    if (!path) return;
    FILE *f = std::fopen(path, "a");
    if (f) {
        std::fputs(msg, f);
        std::fputs("\n", f);
        std::fclose(f);
    }
}

// ---- Windows：LoadLibraryExW 动态加载 ----
bool LoadRuntime(const char *dll_path) {
    if (!dll_path) return false;
    LogStep("step1: MultiByteToWideChar");
    // 窄字符（ACP/GBK）-> 宽字符，再以 LOAD_WITH_ALTERED_SEARCH_PATH 加载：
    // 使 libmindspore-lite.dll 的 MinGW 依赖（libstdc++-6.dll 等）从 DLL 所在目录解析。
    wchar_t wide[MAX_PATH * 2];
    if (MultiByteToWideChar(CP_ACP, 0, dll_path, -1, wide, MAX_PATH * 2) <= 0) return false;
    LogStep("step2: SetDllDirectoryW");
    // 把 DLL 所在目录加入进程级依赖搜索路径：libmindspore-lite.dll 的依赖
    // （libmindspore_glog.dll 等）自身的 MinGW 运行库需要从这里解析
    wchar_t dir[MAX_PATH * 2];
    wchar_t drive[_MAX_DRIVE], fname[_MAX_FNAME], ext[_MAX_EXT];
    _wsplitpath(wide, drive, dir, fname, ext);
    wchar_t dll_dir[MAX_PATH * 2] = L"";
    _wmakepath(dll_dir, drive, dir, nullptr, nullptr);
    SetDllDirectoryW(dll_dir);
    LogStep("step3: LoadLibraryExW");
    HMODULE m = LoadLibraryExW(wide, nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    LogStep("step4: LoadLibraryExW returned");
    if (!m) {
        std::fprintf(stderr, "[mslite] LoadLibraryExW(%s) failed gle=%lu\n", dll_path, GetLastError());
        return false;
    }
#define BIND(field, name)                                                    \
    do {                                                                     \
        g.field = reinterpret_cast<decltype(g.field)>(GetProcAddress(m, name)); \
        if (!g.field) {                                                      \
            std::fprintf(stderr, "[mslite] missing export %s\n", name);      \
            return false;                                                    \
        }                                                                    \
    } while (0)
    BIND(ContextCreate, "MSContextCreate");
    BIND(ContextDestroy, "MSContextDestroy");
    BIND(ContextSetThreadNum, "MSContextSetThreadNum");
    BIND(DeviceInfoCreate, "MSDeviceInfoCreate");
    BIND(DeviceInfoDestroy, "MSDeviceInfoDestroy");
    BIND(ContextAddDeviceInfo, "MSContextAddDeviceInfo");
    BIND(ModelCreate, "MSModelCreate");
    BIND(ModelDestroy, "MSModelDestroy");
    BIND(ModelBuildFromFile, "MSModelBuildFromFile");
    BIND(ModelGetInputs, "MSModelGetInputs");
    BIND(ModelGetOutputs, "MSModelGetOutputs");
    BIND(TensorGetName, "MSTensorGetName");
    BIND(TensorGetShape, "MSTensorGetShape");
    BIND(TensorGetElementNum, "MSTensorGetElementNum");
    BIND(TensorGetDataType, "MSTensorGetDataType");
    BIND(TensorSetData, "MSTensorSetData");
    BIND(TensorGetData, "MSTensorGetData");
    BIND(ModelPredict, "MSModelPredict");
#undef BIND
    LogStep("step5: all exports bound");
    return true;
}

#else // MSLITE_STATIC_BIND：OHOS NDK 直接绑定（CMake 链接 libmindspore_lite_ndk.so）

extern "C" {
MSContextHandle MSContextCreate();
void MSContextDestroy(MSContextHandle *context);
void MSContextSetThreadNum(MSContextHandle context, int32_t thread_num);
MSDeviceInfoHandle MSDeviceInfoCreate(MSDeviceType device_type);
void MSDeviceInfoDestroy(MSDeviceInfoHandle *device_info);
void MSContextAddDeviceInfo(MSContextHandle context, MSDeviceInfoHandle device_info);
MSModelHandle MSModelCreate();
void MSModelDestroy(MSModelHandle *model);
MSStatus MSModelBuildFromFile(MSModelHandle model, const char *model_path, MSModelType model_type,
                              const MSContextHandle model_context);
MSTensorHandleArray MSModelGetInputs(const MSModelHandle model);
MSTensorHandleArray MSModelGetOutputs(const MSModelHandle model);
const char *MSTensorGetName(const MSTensorHandle tensor);
const int64_t *MSTensorGetShape(const MSTensorHandle tensor, size_t *shape_num);
int64_t MSTensorGetElementNum(const MSTensorHandle tensor);
MSDataType MSTensorGetDataType(const MSTensorHandle tensor);
void MSTensorSetData(MSTensorHandle tensor, void *data);
const void *MSTensorGetData(const MSTensorHandle tensor);
MSStatus MSModelPredict(MSModelHandle model, const MSTensorHandleArray inputs, MSTensorHandleArray *outputs,
                        const MSKernelCallBackC before, const MSKernelCallBackC after);
}

bool LoadRuntime(const char *dll_path) {
    (void)dll_path;
    g.ContextCreate = &MSContextCreate;
    g.ContextDestroy = &MSContextDestroy;
    g.ContextSetThreadNum = &MSContextSetThreadNum;
    g.DeviceInfoCreate = &MSDeviceInfoCreate;
    g.DeviceInfoDestroy = &MSDeviceInfoDestroy;
    g.ContextAddDeviceInfo = &MSContextAddDeviceInfo;
    g.ModelCreate = &MSModelCreate;
    g.ModelDestroy = &MSModelDestroy;
    g.ModelBuildFromFile = &MSModelBuildFromFile;
    g.ModelGetInputs = &MSModelGetInputs;
    g.ModelGetOutputs = &MSModelGetOutputs;
    g.TensorGetName = &MSTensorGetName;
    g.TensorGetShape = &MSTensorGetShape;
    g.TensorGetElementNum = &MSTensorGetElementNum;
    g.TensorGetDataType = &MSTensorGetDataType;
    g.TensorSetData = &MSTensorSetData;
    g.TensorGetData = &MSTensorGetData;
    g.ModelPredict = &MSModelPredict;
    return true;
}

#endif // _WIN32

MSContextHandle CreateContext(int thread_num) {
    MSContextHandle ctx = g.ContextCreate();
    if (!ctx) return nullptr;
    g.ContextSetThreadNum(ctx, thread_num);
    MSDeviceInfoHandle dev = g.DeviceInfoCreate(kMSDeviceTypeCPU);
    if (!dev) {
        g.ContextDestroy(&ctx);
        return nullptr;
    }
    g.ContextAddDeviceInfo(ctx, dev);
    // 注意：不销毁 device info —— context 在 Build/Predict 期间仍会读取
    return ctx;
}

void DestroyContext(MSContextHandle ctx) {
    if (ctx) g.ContextDestroy(&ctx);
}

Model::~Model() {
    Destroy();
}

static TensorInfo ReadTensorInfo(MSTensorHandle t) {
    TensorInfo info;
    const char *n = g.TensorGetName(t);
    if (n) info.name = n;
    size_t dim = 0;
    const int64_t *sp = g.TensorGetShape(t, &dim);
    if (sp) {
        info.shape.assign(sp, sp + dim);
        info.numel = 1;
        for (int64_t d : info.shape) info.numel *= d;
    } else {
        info.numel = g.TensorGetElementNum(t);
    }
    info.dtype = g.TensorGetDataType(t);
    return info;
}

bool Model::BuildFromFile(const std::string &path, MSContextHandle ctx, std::string *err) {
    model_ = g.ModelCreate();
    if (!model_) {
        if (err) *err = "MSModelCreate failed";
        return false;
    }
#ifdef _WIN32
    // C API 在 Windows 按窄字符(ACP/GBK)解析路径：把 UTF-8 输入转成 ACP
    int wlen = MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1, nullptr, 0);
    std::wstring wpath(wlen, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1, &wpath[0], wlen);
    int alen = WideCharToMultiByte(CP_ACP, 0, wpath.c_str(), -1, nullptr, 0, nullptr, nullptr);
    std::string apath(alen, '\0');
    WideCharToMultiByte(CP_ACP, 0, wpath.c_str(), -1, &apath[0], alen, nullptr, nullptr);
    const char *cpath = apath.c_str();
#else
    const char *cpath = path.c_str();
#endif
    int rc = g.ModelBuildFromFile(model_, cpath, kMSModelTypeMindIR, ctx);
    if (rc != 0) {
        if (err) *err = "MSModelBuildFromFile rc=" + std::to_string(rc) + " (" + path + ")";
        g.ModelDestroy(&model_);
        model_ = nullptr;
        return false;
    }
    return true;
}

std::vector<TensorInfo> Model::InputInfos() const {
    std::vector<TensorInfo> v;
    MSTensorHandleArray arr = g.ModelGetInputs(model_); // 现场查询
    for (size_t i = 0; i < arr.handle_num; ++i) v.push_back(ReadTensorInfo(arr.handle_list[i]));
    return v;
}

std::vector<TensorInfo> Model::OutputInfos() const {
    std::vector<TensorInfo> v;
    MSTensorHandleArray arr = g.ModelGetOutputs(model_); // 现场查询
    for (size_t i = 0; i < arr.handle_num; ++i) v.push_back(ReadTensorInfo(arr.handle_list[i]));
    return v;
}

bool Model::Run(const std::vector<std::pair<size_t, const void *>> &feeds,
                std::vector<OutputBuffer> *outs, std::string *err) {
    // 1) 现场取输入句柄（python predict_multi: inputs = MSModelGetInputs(model)）
    MSTensorHandleArray in = g.ModelGetInputs(model_);
    // 2) 喂数据（同一句柄生命周期内）
    for (const auto &kv : feeds) {
        if (kv.first >= in.handle_num) {
            if (err) *err = "input index out of range";
            return false;
        }
        MSTensorHandle t = in.handle_list[kv.first];
        int64_t num = g.TensorGetElementNum(t);
        int dtype = g.TensorGetDataType(t);
        size_t esize = (dtype == kMSDataTypeInt32) ? 4 : 4; // 本流水线只涉及 f32/i32
        if (num <= 0) {
            if (err) *err = "input tensor has invalid size";
            return false;
        }
        g.TensorSetData(t, const_cast<void *>(kv.second));
    }
    // 3) 推理
    MSTensorHandleArray dummy_out{};
    int rc = g.ModelPredict(model_, in, &dummy_out, nullptr, nullptr);
    if (rc != 0) {
        if (err) *err = "MSModelPredict rc=" + std::to_string(rc);
        return false;
    }
    // 4) 现场取输出句柄并立即深拷贝（python: MSModelGetOutputs 后 as_array(...).copy()）
    MSTensorHandleArray out = g.ModelGetOutputs(model_);
    outs->clear();
    for (size_t i = 0; i < out.handle_num; ++i) {
        MSTensorHandle t = out.handle_list[i];
        OutputBuffer buf;
        buf.info = ReadTensorInfo(t);
        int64_t num = g.TensorGetElementNum(t);
        size_t esize = (buf.info.dtype == kMSDataTypeInt32) ? 4 : 4;
        const void *p = g.TensorGetData(t);
        if (!p || num <= 0) {
            if (err) *err = "output tensor has no data";
            return false;
        }
        buf.bytes.assign(static_cast<const uint8_t *>(p),
                         static_cast<const uint8_t *>(p) + static_cast<size_t>(num) * esize);
        outs->push_back(std::move(buf));
    }
    return true;
}

void Model::Destroy() {
    if (model_) g.ModelDestroy(&model_); // MSModelDestroy 置空指针
}

std::string ShapeToString(const TensorInfo &t) {
    std::string s = t.name + " [";
    for (size_t i = 0; i < t.shape.size(); ++i) {
        if (i) s += ",";
        s += std::to_string(t.shape[i]);
    }
    s += "] num=" + std::to_string(t.numel) + " dtype=" + std::to_string(t.dtype);
    return s;
}

} // namespace mslite
