// table_structure.h —— SLANet_plus 表格结构解码（P4，自 tools/p3/validate_p2.cpp 移植）。
//
// 职责：encoder 前向 + C++ 驱动 step 自回归循环（≤500 步，eos=49 退出）→
// softmax → 结构 token 解码 → bbox 重标定（488 画布 → 原图）→
// det/rec 文本中心 → 单元格分配 → 行列文本输出。
#pragma once

#include <map>
#include <string>
#include <utility>
#include <vector>

#include "imgproc.h"
#include "mslite_runner.h"

namespace table {

constexpr int kCanvas = 488;        // SLANet_plus 输入画布
constexpr int kMaxLen = 500;        // 自回归循环上限
constexpr int kEOS = 49;            // eos token id
constexpr int kHidden = 256;        // GRU hidden 维度
constexpr int kFeatNum = 256 * 96;  // step features 输入元素数
constexpr int kCls = 50;            // 结构类别数
constexpr int kBBox = 8;            // 每步 bbox 坐标数

struct DetRecItem {
    float cx = 0, cy = 0; // 文本中心（原图坐标）
    std::string text;     // UTF-8
};

struct StructureResult {
    std::vector<std::string> struct_tokens;      // "<tr>" "<td>" ...
    std::vector<float> raw_bbox;                 // 每步 bbox（488 画布归一化），n_steps*8
    int orig_max = 0;                            // 原图 max(oh,ow)，AssignTexts 重标定用
    std::vector<std::vector<float>> cells_bbox;  // 每步 bbox（原图坐标，AssignTexts 填充）
    int n_rows = 0;
    std::vector<std::vector<std::string>> rows;  // 行列文本（最终结果）
    int n_steps = 0;
    double loop_ms = 0; // step 循环耗时
};

/** 488 画布预处理：BGR 图 → NCHW (1,3,488,488)，ImageNet 归一化（BGR 通道序，P3 口径）。
 *  返回 ratio = 488/max(oh,ow)。 */
bool Preprocess488(const imgproc::Image &img, std::vector<float> *x, double *ratio);

/** encoder + step 自回归结构解码。
 *  x_nchw: Preprocess488 输出（NCHW）；encoder 输入若为 NHWC 内部自动转置。
 *  dict_tokens: 结构字典（不含 sos/eos，48 项）。 */
bool Structurize(mslite::Model &encoder, mslite::Model &step, const std::vector<float> &x_nchw,
                 const std::vector<std::string> &dict_tokens, StructureResult *result,
                 std::string *err = nullptr);

/** det/rec 文本 → 单元格分配（最小中心距离，P2/P3 口径），填充 result->rows。 */
void AssignTexts(const std::vector<DetRecItem> &items, StructureResult *result);

} // namespace table
