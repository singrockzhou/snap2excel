# -*- coding: utf-8 -*-
"""
P1 验证脚本：PP-OCRv4 mobile ONNX（onnxruntime CPU）端到端 det→rec。
输入 test_table.png，输出识别文本并与 test_table_gt.json 对比。

用法：
  python validate_onnx.py [--image test_table.png]
"""
import argparse
import json
import time

import cv2
import numpy as np
import onnxruntime as ort

DET_LIMIT_SIDE = 960
REC_IMG_H = 48
DET_THRESH = 0.3
UNCLIP_RATIO = 1.6  # 简化版 unclip：按框短边比例外扩


def load_session(path: str) -> ort.InferenceSession:
    return ort.InferenceSession(path, providers=["CPUExecutionProvider"])


def det_preprocess(img: np.ndarray):
    """返回 (输入张量, scale_x, scale_y)：PP-OCR det 要求 H/W 为 32 的倍数，不足则右侧/下侧补边。"""
    oh, ow = img.shape[:2]
    work = img
    ratio = DET_LIMIT_SIDE / max(oh, ow)
    if ratio < 1:
        work = cv2.resize(img, (int(ow * ratio), int(oh * ratio)))
    h, w = work.shape[:2]
    pad_h = (-h) % 32
    pad_w = (-w) % 32
    if pad_h or pad_w:
        work = cv2.copyMakeBorder(work, 0, pad_h, 0, pad_w, cv2.BORDER_CONSTANT, value=(0, 0, 0))
    x = work.astype(np.float32) / 255.0
    x -= np.array([0.485, 0.456, 0.406], dtype=np.float32)
    x /= np.array([0.229, 0.224, 0.225], dtype=np.float32)
    x = x.transpose(2, 0, 1)[None]  # (1,3,H,W)
    # det 输出与(补边后)输入 1:1 对齐；补边在右侧/下侧不改变已有内容坐标，
    # 因此回映只需除以 resize 比例，补边不参与。
    return x, work.shape[1] / ow if ratio < 1 else 1.0, work.shape[0] / oh if ratio < 1 else 1.0


def det_postprocess(prob: np.ndarray, scale_x: float, scale_y: float) -> list:
    mask = (prob[0, 0] > DET_THRESH).astype(np.uint8) * 255
    mask = cv2.dilate(mask, cv2.getStructuringElement(cv2.MORPH_RECT, (3, 3)))
    contours, _ = cv2.findContours(mask, cv2.RETR_LIST, cv2.CHAIN_APPROX_SIMPLE)
    boxes = []
    for cnt in contours:
        if cv2.contourArea(cnt) < 30:
            continue
        rect = cv2.minAreaRect(cnt)
        (cx, cy), (rw, rh), ang = rect
        if min(rw, rh) < 3:
            continue
        # 简化 unclip：沿矩形外扩
        pad = min(rw, rh) * (UNCLIP_RATIO - 1) / 2
        pts = cv2.boxPoints(((cx, cy), (rw + 2 * pad, rh + 2 * pad), ang))
        pts[:, 0] = np.clip(pts[:, 0] / scale_x, 0, None)
        pts[:, 1] = np.clip(pts[:, 1] / scale_y, 0, None)
        boxes.append(pts.astype(np.int32))
    # 按先上后左排序（粗略表格阅读顺序）
    boxes.sort(key=lambda b: (b[:, 1].min() // 12, b[:, 0].min()))
    return boxes


def rec_preprocess(img: np.ndarray) -> np.ndarray:
    h, w = img.shape[:2]
    ratio = REC_IMG_H / h
    rw = min(max(16, int(w * ratio)), 960)
    img = cv2.resize(img, (rw, REC_IMG_H))
    img = img.astype(np.float32)
    img = (img - 127.5) / 127.5
    img = img.transpose(2, 0, 1)[None]  # (1,3,48,W)
    return img, rw


def ctc_decode(indices: list, charset: list) -> str:
    out, prev = [], -1
    for i in indices:
        if i != prev and i != 0:  # 0 = blank
            if i - 1 < len(charset):
                out.append(charset[i - 1])
        prev = i
    return "".join(out)


def order_points(pts: np.ndarray) -> np.ndarray:
    """把任意顺序的 4 点框重排为 [左上, 右上, 右下, 左下]（透视变换必需）。"""
    s = pts.sum(axis=1)
    d = pts[:, 1] - pts[:, 0]
    tl, br = pts[np.argmin(s)], pts[np.argmax(s)]
    tr, bl = pts[np.argmin(d)], pts[np.argmax(d)]
    return np.array([tl, tr, br, bl], dtype=np.float32)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--image", default="test_table.png")
    ap.add_argument("--det", default="onnx/det_v4.onnx")
    ap.add_argument("--rec", default="onnx/rec_v4.onnx")
    ap.add_argument("--dict", default="ppocr_keys_v1.txt")
    ap.add_argument("--gt", default="test_table_gt.json")
    args = ap.parse_args()

    with open(args.dict, encoding="utf-8") as f:
        charset = [line.rstrip("\n") for line in f]

    img = cv2.imread(args.image)
    assert img is not None, f"读图失败: {args.image}"
    oh, ow = img.shape[:2]

    t0 = time.time()
    sess_det = load_session(args.det)
    sess_rec = load_session(args.rec)
    load_ms = (time.time() - t0) * 1000
    print(f"模型加载 {load_ms:.0f} ms | det 输入 {sess_det.get_inputs()[0].name} | rec 输入 {sess_rec.get_inputs()[0].name}")

    t0 = time.time()
    x, scale_x, scale_y = det_preprocess(img)
    prob = sess_det.run(None, {sess_det.get_inputs()[0].name: x})[0]
    boxes = det_postprocess(prob, scale_x, scale_y)
    det_ms = (time.time() - t0) * 1000
    print(f"det: {len(boxes)} 个文本框, {det_ms:.0f} ms")

    t0 = time.time()
    texts = []
    for box in boxes:
        pts = order_points(box.astype(np.float32))
        w = int(max(np.linalg.norm(pts[0] - pts[1]), np.linalg.norm(pts[3] - pts[2])))
        h = int(max(np.linalg.norm(pts[0] - pts[3]), np.linalg.norm(pts[1] - pts[2])))
        dst = np.float32([[0, 0], [w, 0], [w, h], [0, h]])
        M = cv2.getPerspectiveTransform(pts, dst)
        crop = cv2.warpPerspective(img, M, (w, h)).astype(np.uint8)
        if crop.shape[0] / max(crop.shape[1], 1) > 1.5:  # 竖排 → 旋转
            crop = cv2.rotate(crop, cv2.ROTATE_90_COUNTERCLOCKWISE)
        xin, _ = rec_preprocess(crop)
        out = sess_rec.run(None, {sess_rec.get_inputs()[0].name: xin})[0]  # (1,T,C)
        idx = out[0].argmax(axis=1)
        texts.append(ctc_decode(idx.tolist(), charset))
    rec_ms = (time.time() - t0) * 1000
    total_ms = det_ms + rec_ms
    print(f"rec: {rec_ms:.0f} ms | 端到端 {total_ms:.0f} ms")

    print("\n--- 识别结果（阅读顺序） ---")
    for t in texts:
        print(repr(t))

    if args.gt:
        with open(args.gt, encoding="utf-8") as f:
            gt = json.load(f)
        gt_texts = [g["text"] for g in gt]
        hit = sum(1 for g in gt_texts if any(g in t for t in texts))
        print(f"\n--- 命中 {hit}/{len(gt_texts)} ---")
        missed = [g for g in gt_texts if not any(g in t for t in texts)]
        if missed:
            print("未命中:", missed)


if __name__ == "__main__":
    main()
