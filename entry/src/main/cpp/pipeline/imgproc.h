// imgproc.h —— 最小图像处理库（P4）：替代桌面版/验证脚本里的 OpenCV。
//
// 全流水线统一使用 BGR 交错布局（与 cv2.imread 一致）——P1/P2/P3 已验证的
// 预处理口径全部基于 BGR，包括 ImageNet mean/std 直接作用在 BGR 通道上。
// stb_image 解码出 RGB，LoadImageBGR 内部完成 RGB→BGR。
//
// 精度说明：ResizeBilinear 用浮点半像素中心插值；cv2.INTER_LINEAR 是定点实现，
// 二者全图最大差 ~0.72 灰阶（归一化域 ~0.0123），属实现精度差异（P3 实测结论），
// 对端到端 GT 命中无影响。
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace imgproc {

struct Image {
    int w = 0, h = 0;
    std::vector<uint8_t> data; // BGR 交错，h*w*3
    bool ok() const { return w > 0 && h > 0 && data.size() == static_cast<size_t>(w) * h * 3; }
};

/** 解码图片文件为 BGR（3 通道；灰度/带 alpha 自动转 3 通道）。失败返回 !ok()。 */
Image LoadImageBGR(const std::string &path);

/** 解码内存中的图片（JPEG/PNG 等）为 BGR。 */
Image DecodeImageBGR(const uint8_t *bytes, size_t len);

/** bilinear 缩放（浮点半像素中心，cv2.INTER_LINEAR 等价口径）。 */
Image ResizeBilinear(const Image &src, int dw, int dh);

/** 单点 bilinear 采样（亚像素坐标，越界钳制）；c: 0=B,1=G,2=R。 */
float SampleBilinearBGR(const Image &src, float sx, float sy, int c);

/** 矩形裁剪（越界自动钳制到图像边界）。 */
Image CropRect(const Image &src, int x, int y, int w, int h);

/** 逆时针旋转 90°（竖排文本框转横排用）。 */
Image Rotate90CCW(const Image &src);

// ---------- 通用 IO 小工具（流水线各模块共用） ----------

bool ReadFileBytes(const std::string &path, std::vector<char> *out);
bool ReadTextLines(const std::string &path, std::vector<std::string> *lines);
std::string JoinPath(const std::string &dir, const std::string &name);

} // namespace imgproc
