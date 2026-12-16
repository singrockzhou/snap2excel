# -*- coding: utf-8 -*-
"""
P3 准备脚本：把 C++ 验证程序（validate_p2.cpp）所需的全部输入与参考数据
dump 到纯 ASCII 目录 E:/s2e_p3（MindSpore Lite C API 在 Windows 上对非 ASCII 路径不稳定，
且 libmindspore-lite.dll 及其 MinGW 依赖 DLL 也一并复制过去，供 C++ 侧 LoadLibrary）。

产出（均在 E:/s2e_p3）：
  slanet_encoder_s.ms / slanet_step_s.ms     P2 转换的 MindIR 模型
  test_table.png                             测试表格图
  dict.txt                                   表格结构字典（48 token，sos/eos 由代码附加）
  enc_input.bin                              encoder 输入 x (1,3,488,488) f32（ORT 预处理，用于 C++ 预处理对齐检查）
  enc_ref.bin                                ORT encoder 参考输出 (1,256,96) f32
  prob_ref.bin                               ORT 原整模型参考 prob (1,500,50) f32
  bbox_ref.bin                               ORT 原整模型参考 bbox (1,500,8) f32
  detrec.txt                                 P1 det/rec 结果：每行 10 个坐标 + 识别文本（tab/空格分隔，文本在行尾）
  gt.txt                                     GT：每行 "row col text"

运行：python dump_ref.py
"""
import json
import os
import shutil
import sys

import cv2
import numpy as np
import onnxruntime as ort

HERE = os.path.dirname(os.path.abspath(__file__))  # tools/p3
P2 = os.path.normpath(os.path.join(HERE, "..", "p2"))
P1 = os.path.normpath(os.path.join(HERE, "..", "p1"))
sys.path.insert(0, P1)
from validate_onnx import (det_preprocess, det_postprocess, rec_preprocess,  # noqa: E402
                           ctc_decode, order_points)

RUN = r"E:\s2e_p3"
os.makedirs(RUN, exist_ok=True)

# ---------- 复制模型/图片/字典/运行库 ----------
DLL_DIR = os.path.join(P1, "mindspore-lite-2.11.0-win-x64", "tools", "converter", "converter")
COPY = [
    (os.path.join(P2, "slanet_encoder_s.ms"), "slanet_encoder_s.ms"),
    (os.path.join(P2, "slanet_step_s.ms"), "slanet_step_s.ms"),
    (os.path.join(P1, "test_table.png"), "test_table.png"),
    (os.path.join(P2, "table_structure_dict_embedded.txt"), "dict.txt"),
]
for d in ["libmindspore-lite.dll", "libgcc_s_seh-1.dll", "libstdc++-6.dll",
          "libssp-0.dll", "libwinpthread-1.dll"]:
    COPY.append((os.path.join(DLL_DIR, d), d))
for src, name in COPY:
    src = os.path.normpath(os.path.abspath(src))  # CopyFile2 不接受含 ".." 段的路径
    print("  copy:", name, "<-", repr(src))
    try:
        shutil.copy2(src, os.path.join(RUN, name))
    except Exception as e:
        print(f"  [FAIL] {name}: {e}")
print(f"[copy] {len(COPY)} 个文件 -> {RUN}")

# ---------- encoder 输入（与 validate_mindir_p2.py 逐行一致：BGR、488 画布、NCHW） ----------
img = cv2.imdecode(np.fromfile(os.path.join(P1, "test_table.png"), dtype=np.uint8), cv2.IMREAD_COLOR)  # cv2.imread 不支持中文路径
oh, ow = img.shape[:2]
ratio = 488 / max(oh, ow)
rh, rw = int(oh * ratio), int(ow * ratio)
resized = cv2.resize(img, (rw, rh)).astype(np.float32)
resized = (resized / 255.0 - np.array([0.485, 0.456, 0.406])) / np.array([0.229, 0.224, 0.225])
canvas = np.zeros((488, 488, 3), dtype=np.float32)
canvas[:rh, :rw, :] = resized
x = canvas.transpose(2, 0, 1)[None]
x.astype(np.float32).tofile(os.path.join(RUN, "enc_input.bin"))
print(f"[x] (1,3,488,488) f32, {x.size * 4} bytes")

# ---------- ORT 参考输出 ----------
sess_enc = ort.InferenceSession(os.path.join(P2, "slanet_encoder_fixed.onnx"),
                                providers=["CPUExecutionProvider"])
feats_ref = sess_enc.run(None, {"x": x})[0]
feats_ref.astype(np.float32).tofile(os.path.join(RUN, "enc_ref.bin"))
print(f"[enc_ref] {feats_ref.shape}")

sess_full = ort.InferenceSession(os.path.join(P2, "slanet_plus.onnx"),
                                 providers=["CPUExecutionProvider"])
bbox_ref, prob_ref = sess_full.run(None, {"x": x})
prob_ref.astype(np.float32).tofile(os.path.join(RUN, "prob_ref.bin"))
bbox_ref.astype(np.float32).tofile(os.path.join(RUN, "bbox_ref.bin"))
print(f"[full_ref] prob {prob_ref.shape}, bbox {bbox_ref.shape}")

# ---------- det/rec（与 validate_mindir_p2.py 端到端段完全一致） ----------
sess_det = ort.InferenceSession(os.path.join(P1, "onnx", "ch_PP-OCRv3_det_infer.onnx"),
                                providers=["CPUExecutionProvider"])
sess_rec = ort.InferenceSession(os.path.join(P1, "onnx", "ch_PP-OCRv3_rec_infer.onnx"),
                                providers=["CPUExecutionProvider"])
dx, sx, sy = det_preprocess(img)
prob = sess_det.run(None, {"x": dx})[0]
boxes = det_postprocess(prob, sx, sy)

charset = [l.rstrip("\n") for l in open(os.path.join(P1, "ppocr_keys_v1.txt"), encoding="utf-8")]
lines = []
for box in boxes:
    pts = order_points(box.astype(np.float32))
    w = int(max(np.linalg.norm(pts[0] - pts[1]), np.linalg.norm(pts[2] - pts[3])))
    h = int(max(np.linalg.norm(pts[0] - pts[3]), np.linalg.norm(pts[1] - pts[2])))
    dst = np.float32([[0, 0], [w, 0], [w, h], [0, h]])
    M = cv2.getPerspectiveTransform(pts, dst)
    crop = cv2.warpPerspective(img, M, (w, h)).astype(np.uint8)
    if crop.shape[0] / max(crop.shape[1], 1) > 1.5:  # 竖排文本 → 旋转
        crop = cv2.rotate(crop, cv2.ROTATE_90_COUNTERCLOCKWISE)
    xin, _rw = rec_preprocess(crop)
    out = sess_rec.run(None, {"x": xin})[0]
    text = ctc_decode(out[0].argmax(axis=1).tolist(), charset)
    c = pts.mean(axis=0)
    coords = list(pts.flatten()) + [c[0], c[1]]
    lines.append(" ".join(f"{v:.3f}" for v in coords) + " " + text)
with open(os.path.join(RUN, "detrec.txt"), "w", encoding="utf-8") as f:
    f.write("\n".join(lines) + "\n")
print(f"[detrec] {len(lines)} 个文本框")

# ---------- GT ----------
gt = json.load(open(os.path.join(P1, "test_table_gt.json"), encoding="utf-8"))
with open(os.path.join(RUN, "gt.txt"), "w", encoding="utf-8") as f:
    for cell in gt:
        f.write(f"{cell['row']} {cell['col']} {cell['text']}\n")
print(f"[gt] {len(gt)} 格")

print("DONE ->", RUN)
