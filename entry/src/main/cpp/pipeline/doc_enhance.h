// doc_enhance.h —— 拍照输入增强（P11）：自动文档检测 + 透视矫正 + 去阴影。
//
// 设计要点（对应"拍照做免费输入·进阶版"）：
// - 文档检测：亮区分割（Otsu）+ 最大连通域 + 极值点取四角，纯自研实现（无 OpenCV）；
// - 透视矫正：4 点对应 DLT 解单应 + 逐像素逆映射双线性采样；
// - 去阴影：降采样局部最大估计背景光场，逐像素白纸归一化；
// - 检测不可信时自动降级（不矫正、仅去阴影），拍照链路永不失败在增强这一步。
#pragma once

#include <string>

#include "imgproc.h"

namespace docenhance {

/** 文档四角（原图分辨率坐标），顺序：左上 TL、右上 TR、右下 BR、左下 BL。 */
struct Quad {
    float x = 0;
    float y = 0;
};

/** 拍照增强结果。ok=false 时 error 有原因；rectified=false 表示检测降级（仅去阴影）。 */
struct EnhanceResult {
    bool ok = false;
    bool rectified = false;
    bool shadow_removed = false;
    std::string out_path;
    std::string error;
};

/**
 * 拍照增强入口：读图 → 自动文档检测 + 透视矫正（可信时）→ 去阴影 → 写 JPEG。
 * @param in_path  原始照片路径（相机拍摄，任意分辨率）
 * @param out_dir  输出目录（建议 cacheDir），输出文件名固定 camera_enhanced.jpg
 * @return ok=true 时 out_path 为增强后的 JPEG 路径
 */
EnhanceResult EnhancePhoto(const std::string &in_path, const std::string &out_dir);

/**
 * 自动文档四角检测：Otsu 亮区分割 → 最大连通域 → 极值点四角 → 几何校验。
 * 检测结果写入 quad（原图分辨率坐标，TL/TR/BR/BL 顺序）；不可信返回 false。
 */
bool DetectDocQuad(const imgproc::Image &src, Quad quad[4]);

/** 透视矫正：4 点单应（DLT + 高斯消元）+ 逐像素逆映射双线性采样。 */
imgproc::Image WarpPerspective(const imgproc::Image &src, const Quad quad[4]);

/** 去阴影：降采样局部最大背景光场 + 白纸归一化（保色彩，增益上限防暗区噪声放大）。 */
imgproc::Image RemoveShadow(const imgproc::Image &src);

} // namespace docenhance
