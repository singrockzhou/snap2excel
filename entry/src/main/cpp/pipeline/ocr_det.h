// ocr_det.h —— PP-OCR det（DBNet mobile）预处理/后处理（P4）。
//
// 对应 tools/p1/validate_onnx.py 的 det_preprocess/det_postprocess，差异点：
//   1. 模型为静态输入 det_s.ms 1,3,352,640（P1 --inputShape 固定），任意尺寸输入
//      先等比缩放进 352x640 画布，右/下补零（letterbox），坐标回映射除以整画布比例；
//   2. MindIR 输入是 NHWC（P1 结论 1）；
//   3. cv2.findContours/minAreaRect 用 8 连通域 BFS + 轴对齐 bbox 替代
//      （表格截图文本基本水平/轴对齐；旋转框后续需要时再补 minAreaRect）。
#pragma once

#include <cstdint>
#include <vector>

#include "imgproc.h"

namespace ocr {

struct DetBox {
    // 原图坐标（已除以 resize 比例）
    int x = 0, y = 0, w = 0, h = 0;
    float cx() const { return x + w * 0.5f; }
    float cy() const { return y + h * 0.5f; }
};

struct DetOutput {
    std::vector<DetBox> boxes; // 阅读顺序（先上后左）
    float scale_x = 1.0f;      // 画布宽/原图宽（诊断用）
    float scale_y = 1.0f;
};

class DetPostprocessor {
public:
    // det 模型静态输入尺寸
    static constexpr int kDetH = 352;
    static constexpr int kDetW = 640;

    /** letterbox 预处理：输出 NHWC float（1,H,W,3），BGR + ImageNet 归一化。
     *  img: BGR 图；out 长度 = kDetH*kDetW*3。 */
    static void Preprocess(const imgproc::Image &img, std::vector<float> *out);

    /** DBNet 后处理：prob 为模型输出（kDetH*kDetW 个 float，对应输入画布）。
     *  thresh 阈值（P1 用 0.3）；scale = 画布尺寸/原图尺寸。 */
    static DetOutput Postprocess(const float *prob, int prob_h, int prob_w, float scale_x,
                                 float scale_y, float thresh = 0.3f);
};

} // namespace ocr
