// ocr_rec.h —— PP-OCR rec（SVTR/CRNN mobile）预处理 + CTC 解码，及 cls 方向分类（P4）。
//
// 对应 tools/p1/validate_onnx.py 的 rec_preprocess/ctc_decode 与
// validate_mindir.py run_rec 的画布口径：
//   - rec_s.ms 静态输入 1,3,48,320：等比缩放到高 48，宽 ≤320，右侧补零；
//     宽超限时压缩到 320（320/480/640 多档模型是后续优化，当前只有 320 档）。
//   - 归一化 (x-127.5)/127.5，NHWC 输出。
//   - CTC：索引 0 = blank，1..6623 = ppocr_keys_v1.txt，6624 = 空格（P1 结论 5）。
#pragma once

#include <string>
#include <vector>

#include "imgproc.h"

namespace ocr {

class RecPostprocessor {
public:
    static constexpr int kRecH = 48;
    static constexpr int kRecW = 320;

    /** rec 预处理：输出 NHWC float（1,48,320,3）与实际内容宽度 rw。
     *  crop 为 BGR 文本行裁剪（竖排需先 Rotate90CCW 转横排）。 */
    static void Preprocess(const imgproc::Image &crop, std::vector<float> *out, int *rw);

    /** CTC 解码：logits 形状 [T, C]（time-major）。 */
    static std::string CtcDecode(const float *logits, int t_len, int c_len,
                                 const std::vector<std::string> &charset);
};

class ClsJudge {
public:
    static constexpr int kClsH = 48;
    static constexpr int kClsW = 182;

    /** cls 预处理（与 rec 同归一化口径）：输出 NHWC float（1,48,182,3）。 */
    static void Preprocess(const imgproc::Image &crop, std::vector<float> *out);

    /** 判断是否需要旋转 180°：logits[2]，类别 1 = 180°。 */
    static bool NeedRotate180(const float *logits2);
};

} // namespace ocr
