# -*- coding: utf-8 -*-
"""诊断：C++ 浮点 bilinear 与 cv2.resize(INTER_LINEAR) 的差异来源。"""
import numpy as np
import cv2

img = cv2.imdecode(np.fromfile(r"E:\s2e_p3\test_table.png", dtype=np.uint8), cv2.IMREAD_COLOR)
oh, ow = img.shape[:2]
rh, rw = 272, 488
h, w = oh, ow

ref = cv2.resize(img, (rw, rh)).astype(np.float32)

ys = (np.arange(rh) + 0.5) * h / rh - 0.5
xs = (np.arange(rw) + 0.5) * w / rw - 0.5
y0 = np.floor(ys).astype(int)
fy = ys - y0
x0 = np.floor(xs).astype(int)
fx = xs - x0
y0c = np.clip(y0, 0, h - 1)
y1c = np.clip(y0 + 1, 0, h - 1)
x0c = np.clip(x0, 0, w - 1)
x1c = np.clip(x0 + 1, 0, w - 1)

out = np.zeros((rh, rw, 3), np.float32)
for c in range(3):
    P = img[:, :, c].astype(np.float32)
    top = P[np.ix_(y0c, x0c)] * (1 - fx) + P[np.ix_(y0c, x1c)] * fx
    bot = P[np.ix_(y1c, x0c)] * (1 - fx) + P[np.ix_(y1c, x1c)] * fx
    out[:, :, c] = top * (1 - fy)[:, None] + bot * fy[:, None]

d = np.abs(out - ref).max()
print("float bilinear vs cv2 max|diff| gray:", d, "normalized:", d / 255 / 0.229)
idx = np.unravel_index(np.abs(out - ref).argmax(), out.shape)
print("at", idx, "cv2=", ref[idx], "mine=", out[idx])

# OpenCV INTER_LINEAR 定点系数精度：fx/fy 量化为 1/INTER_RESIZE_COEF?（用量化重建）
for bits in (8, 10, 11, 16):
    S = 1 << bits
    out2 = np.zeros((rh, rw, 3), np.float32)
    fxi = np.round(fx * S).astype(int)
    fyi = np.round(fy * S).astype(int)
    for c in range(3):
        P = img[:, :, c].astype(np.float64)
        top = (P[np.ix_(y0c, x0c)] * (S - fxi) + P[np.ix_(y0c, x1c)] * fxi) / S
        bot = (P[np.ix_(y1c, x0c)] * (S - fyi) + P[np.ix_(y1c, x1c)] * fyi) / S
        out2[:, :, c] = top * (1 - fyi / S)[:, None] + bot * (fyi / S)[:, None]
    d2 = np.abs(out2 - ref).max()
    print(f"fx 量化 {bits}bit vs cv2 max|diff|:", d2)
