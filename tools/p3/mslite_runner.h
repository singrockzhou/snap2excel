// mslite_runner.h —— MindSpore Lite C API 轻量封装（P3）。
//
// 本文件是鸿蒙 NDK 侧推理接入的逐行蓝本（与 validate_mindir.py / validate_mindir_p2.py
// 的 ctypes 调用序列一一对应）：
//   make_session -> CreateContext(thread_num)
//   build_model  -> Model::BuildFromFile
//   SetData      -> Model::Run 内部 MSTensorSetData
//   Predict      -> Model::Run 内部 MSModelPredict
//   GetOutputs   -> Model::Run 返回前 MSTensorGetData 深拷贝
//
// 双平台策略：
//   Windows（验证环境）：LoadLibraryExW 动态加载 libmindspore-lite.dll，
//                        SetDllDirectory 使其 MinGW 依赖从 DLL 所在目录解析；
//   OHOS（鸿蒙 NDK）  ：编译宏 MSLITE_STATIC_BIND 下直接 extern 绑定
//                        libmindspore_lite_ndk.so 导出的同名符号（CMake 链接 -lmindspore_lite_ndk）。
//
// ⚠ Windows 运行时两条铁律（P1/P2/P3 实测）：
//   1) 句柄生命周期：MSTensorSetData/GetData 只能在同一次 GetInputs/GetOutputs 调用
//      的生命周期内使用 —— Model::Run 每次推理都"现场取句柄、用完即读"，绝不缓存
//      （首次 Predict 后 MSLite 可能重建张量对象，缓存句柄会变成悬空指针）。
//   2) MSModelDestroy 在 Windows 运行时上会触发崩溃（P1 坑 7），验证程序与 python 版
//      一致：全程不销毁模型，进程退出前不调用任何 MSLite 接口。
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace mslite {

// ---- 镜像 runtime/include/c_api/*.h 的最小类型定义 ----
using MSContextHandle = void *;
using MSDeviceInfoHandle = void *;
using MSModelHandle = void *;
using MSTensorHandle = void *;

typedef struct MSTensorHandleArray {
    size_t handle_num;
    MSTensorHandle *handle_list;
} MSTensorHandleArray;

constexpr int kMSModelTypeMindIR = 0;  // enum MSModelType
constexpr int kMSDeviceTypeCPU = 0;    // enum MSDeviceType

// kMSDataTypeNumberTypeInt32 = 34, kMSDataTypeNumberTypeFloat32 = 43（见 data_type_c.h）
constexpr int kMSDataTypeInt32 = 34;
constexpr int kMSDataTypeFloat32 = 43;

struct TensorInfo {
    std::string name;
    std::vector<int64_t> shape;
    int64_t numel = 0;
    int dtype = 0;
};

/** 加载运行时并绑定 C API 符号。
 *  Windows: dll_path 传 libmindspore-lite.dll 完整路径（窄字符，按 ACP 解释，支持 GBK 中文目录）；
 *  OHOS:    传 nullptr，直接绑定 NDK 符号。 */
bool LoadRuntime(const char *dll_path);

/** 创建 CPU 推理上下文（对应 python make_session）。 */
MSContextHandle CreateContext(int thread_num);
void DestroyContext(MSContextHandle ctx);

class Model {
public:
    Model() = default;
    ~Model();
    Model(const Model &) = delete;
    Model &operator=(const Model &) = delete;

    /** 从 .ms 文件构建（path 用 UTF-8，Windows 内部转 ACP）。失败时 err 返回原因。 */
    bool BuildFromFile(const std::string &path, MSContextHandle ctx, std::string *err = nullptr);
    bool ok() const { return model_ != nullptr; }

    /** 当前输入/输出张量信息（现场查询，用于打印/校验）。 */
    std::vector<TensorInfo> InputInfos() const;
    std::vector<TensorInfo> OutputInfos() const;

    /** 一次推理的输出（信息 + 数据深拷贝，读取发生在 GetOutputs 句柄生命周期内）。 */
    struct OutputBuffer {
        TensorInfo info;
        std::vector<uint8_t> bytes; // 原始字节，按 dtype 解释
    };

    /** 单次推理：现场 GetInputs → SetData → Predict → 现场 GetOutputs → 深拷贝输出。
     *  feeds: (输入索引, 数据指针)；nbytes 由内部按张量元素数校验。
     *  ⚠ 数据缓冲区只需在调用期间有效；返回的 OutputBuffer 已深拷贝。 */
    bool Run(const std::vector<std::pair<size_t, const void *>> &feeds,
             std::vector<OutputBuffer> *outs, std::string *err = nullptr);

    /** 显式释放（Windows 运行时上不安全，见上；鸿蒙 NDK 上可用）。 */
    void Destroy();

private:
    MSModelHandle model_ = nullptr;
};

// 小工具：把 TensorInfo 打印成可读字符串（调试用）。
std::string ShapeToString(const TensorInfo &t);

} // namespace mslite
