# -*- coding: utf-8 -*-
"""
P2 最终验证：MindIR（C API，与鸿蒙 NDK 同调用序列）跑通 SLANet_plus 表格结构模型，
并串联 P1 的 det/rec 组成完整流水线：图片 → det 框 → rec 文本 → 结构模型 → HTML 表格。

对比三份结果：
  1. MindIR encoder 输出  vs  ORT encoder 输出（逐元素）
  2. MindIR step 循环解码  vs  原整模型 ORT 输出（逐元素）
  3. 端到端 HTML 表格      vs  test_table_gt.json（单元格文本）
"""
import ctypes
import json
import os
import sys
import time

import numpy as np
import cv2
import onnxruntime as ort

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "p1"))
sys.path.insert(0, HERE)
from validate_onnx import (det_preprocess, det_postprocess, rec_preprocess,  # noqa: E402
                           ctc_decode, load_session, order_points)
from validate_mindir import load_api, make_session, build_model, tensor_info, MSTensorHandleArray, DLL_DIR  # noqa: E402

MAX_LEN = 500
EOS = 49
P1 = os.path.join(HERE, "..", "p1")

# ---------- MindIR 多输入推理 ----------
def predict_multi(api, model, feed):
    inputs = api["MSModelGetInputs"](model)
    for i in range(inputs.handle_num):
        t = inputs.handle_list[i]
        name, shape, num = tensor_info(api, t)
        key = name if name in feed else {  # 转换器可能改名，按顺序兜底
            0: "features", 1: "hidden", 2: "prev_token"}[i]
        arr = np.ascontiguousarray(feed[key])
        if arr.dtype == np.float32 and len(shape) == 4 and tuple(shape) != tuple(arr.shape):
            if shape[0] == arr.shape[0] and shape[-1] == arr.shape[1]:
                arr = arr.transpose(0, 2, 3, 1)  # NCHW → NHWC
        arr = np.ascontiguousarray(arr)  # transpose 后必须重新连续化，否则喂错内存布局
        assert arr.size == num, f"{name}: 需要 {num}, 给了 {arr.size} (shape {shape})"
        api["MSTensorSetData"](t, arr.ctypes.data)
    outputs = MSTensorHandleArray()
    rc = api["MSModelPredict"](model, inputs, ctypes.byref(outputs), None, None)
    assert rc == 0, f"predict rc={rc}"
    arr = api["MSModelGetOutputs"](model)
    result = {}
    for i in range(arr.handle_num):
        t = arr.handle_list[i]
        oname, oshape, onum = tensor_info(api, t)
        ptr = api["MSTensorGetData"](t)
        if "token" in oname:
            dt, cp = np.int32, ctypes.c_int32
        else:
            dt, cp = np.float32, ctypes.c_float
        out = np.ctypeslib.as_array(ctypes.cast(ptr, ctypes.POINTER(cp)),
                                    shape=(int(onum),)).copy().reshape(oshape)
        result[oname] = out
    return result


def main():
    api = load_api()
    os.add_dll_directory(DLL_DIR)
    ctx, dev = make_session(api)

    enc_ms = build_model(api, ctx, os.path.join(HERE, "slanet_encoder_s.ms"))
    step_ms = build_model(api, ctx, os.path.join(HERE, "slanet_step_s.ms"))

    # ---------- 输入预处理（488 画布） ----------
    raw = np.fromfile(os.path.join(P1, "test_table.png"), dtype=np.uint8)
    img = cv2.imdecode(raw, cv2.IMREAD_COLOR)
    oh, ow = img.shape[:2]
    ratio = 488 / max(oh, ow)
    rh, rw = int(oh * ratio), int(ow * ratio)
    resized = cv2.resize(img, (rw, rh)).astype(np.float32)
    resized = (resized / 255.0 - np.array([0.485, 0.456, 0.406])) / np.array([0.229, 0.224, 0.225])
    canvas = np.zeros((488, 488, 3), dtype=np.float32)
    canvas[:rh, :rw, :] = resized
    x = canvas.transpose(2, 0, 1)[None]

    # ---------- MindIR encoder ----------
    t0 = time.time()
    enc_out = predict_multi(api, enc_ms, {"x": x})
    enc_feats = list(enc_out.values())[0]
    t_enc = (time.time() - t0) * 1000
    print(f"[MindIR] encoder 输出 {enc_feats.shape}, {t_enc:.1f}ms")

    # ORT 参考
    sess_enc = ort.InferenceSession(os.path.join(HERE, "slanet_encoder_fixed.onnx"),
                                    providers=["CPUExecutionProvider"])
    feats_ref = sess_enc.run(None, {"x": x})[0]
    d_enc = np.abs(enc_feats.reshape(feats_ref.shape) - feats_ref).max()
    print(f"[对齐] encoder MindIR vs ORT max|diff| = {d_enc:.8f}")

    # ---------- MindIR step 循环 ----------
    hidden = np.zeros((1, 256), np.float32)
    prev = np.zeros((1,), np.int32)
    logits_rows, bbox_rows = [], []
    t0 = time.time()
    for step in range(MAX_LEN):
        out = predict_multi(api, step_ms, {"features": enc_feats.reshape(1, 256, 96),
                                           "hidden": hidden, "prev_token": prev})
        # 输出名可能与 onnx 不同，按约定顺序取
        vals = list(out.values())
        # 顺序: new_hidden, next_token, logits, bbox（与 build 时一致）
        byname = {("hidden" if "hidden" in k else "token" if "token" in k else
                   "logits" if "logits" in k else "bbox"): v for k, v in out.items()}
        nh, nt = byname["hidden"], byname["token"]
        lg, bb = byname["logits"], byname["bbox"]
        if lg.ndim > 1:  # 统一压成每步一行
            lg, bb = lg.reshape(-1), bb.reshape(-1)
        logits_rows.append(lg)
        bbox_rows.append(bb)
        hidden = nh.astype(np.float32).reshape(1, 256)
        prev = nt.astype(np.int32).reshape(1,)
        if int(prev[0]) == EOS:
            break
    t_loop = (time.time() - t0) * 1000
    n_steps = len(logits_rows)
    print(f"[MindIR] step 循环 {n_steps} 步 (eos), {t_loop:.1f}ms")

    logits = np.stack(logits_rows)[None]
    bbox488 = np.stack(bbox_rows)[None]
    p = np.exp(logits - logits.max(-1, keepdims=True))
    p /= p.sum(-1, keepdims=True)

    # 原整模型参考
    sess_full = ort.InferenceSession(os.path.join(HERE, "slanet_plus.onnx"),
                                     providers=["CPUExecutionProvider"])
    bbox_ref, prob_ref = sess_full.run(None, {"x": x})
    dp = np.abs(p - prob_ref[:, :n_steps]).max()
    db = np.abs(bbox488 - bbox_ref[:, :n_steps]).max()
    print(f"[对齐] step 循环 vs 原模型 max|diff| probs={dp:.8f} bbox={db:.8f}")
    ok_align = d_enc < 1e-3 and dp < 1e-3 and db < 1e-3

    # ---------- 结构解码 ----------
    tokens = open(os.path.join(HERE, "table_structure_dict_embedded.txt"), encoding="utf-8").read().split("\n")
    chars = ["sos"] + tokens + ["eos"]
    idx = p[0].argmax(axis=1)
    struct = []
    for i in range(n_steps):
        t = chars[idx[i]]
        if i > 0 and t == "eos":
            break
        struct.append(t)
    print(f"[结构] token 数 {len(struct)}: {' '.join(struct[:12])} ...")

    # ---------- 端到端：P1 det/rec + 本结构模型 ----------
    sess_det = load_session(os.path.join(P1, "onnx", "ch_PP-OCRv3_det_infer.onnx"))
    sess_rec = load_session(os.path.join(P1, "onnx", "ch_PP-OCRv3_rec_infer.onnx"))
    dx, sx, sy = det_preprocess(img)
    prob = sess_det.run(None, {"x": dx})[0]
    boxes = det_postprocess(prob, sx, sy)

    charset = [l.rstrip("\n") for l in open(os.path.join(P1, "ppocr_keys_v1.txt"), encoding="utf-8")]
    texts, centers = [], []
    for box in boxes:
        pts = order_points(box.astype(np.float32))
        w = int(max(np.linalg.norm(pts[0] - pts[1]), np.linalg.norm(pts[2] - pts[3])))
        h = int(max(np.linalg.norm(pts[0] - pts[3]), np.linalg.norm(pts[1] - pts[2])))
        dst = np.float32([[0, 0], [w, 0], [w, h], [0, h]])
        M = cv2.getPerspectiveTransform(pts, dst)
        crop = cv2.warpPerspective(img, M, (w, h)).astype(np.uint8)
        if crop.shape[0] / max(crop.shape[1], 1) > 1.5:  # 竖排文本 → 旋转（对齐 P1）
            crop = cv2.rotate(crop, cv2.ROTATE_90_COUNTERCLOCKWISE)
        xin, _rw = rec_preprocess(crop)
        out = sess_rec.run(None, {"x": xin})[0]
        indices = out[0].argmax(axis=1)
        texts.append(ctc_decode(indices.tolist(), charset))
        centers.append(pts.mean(axis=0))

    # 结构 bbox：模型输出为 488 画布归一化坐标 → 画布像素 → 原图坐标
    # （等价于 rapid_table 的 _bbox_decode + rescale 两步合并，推导见 README）
    scale = 488 / ratio  # = max(oh, ow)
    cells_bbox = bbox488[0].copy()
    cells_bbox[:, 0::2] *= scale
    cells_bbox[:, 1::2] *= scale

    # 行/列结构 → 单元格（bbox 行按"步索引"与 td token 一一对应）
    n_rows = struct.count("<tr>")
    cell_boxes = []
    r = -1
    for i, t in enumerate(struct):
        if t == "<tr>":
            r += 1
        elif t in ("<td>", "<td", "<td></td>"):
            cell_boxes.append((r, cells_bbox[i]))
    grid = {}
    for r, bb in cell_boxes:
        hit = [texts[i] for i, c in enumerate(centers)
               if bb[0::2].min() - 5 <= c[0] <= bb[0::2].max() + 5
               and bb[1::2].min() - 5 <= c[1] <= bb[1::2].max() + 5]
        grid[(r, tuple(bb))] = " ".join(hit)

    # 文本分配：每个文本中心 → 包含它的"最小面积"单元格；未命中兜底到中心距离最近的单元格
    cell_list = [(r, bb, (bb[0::2].max() - bb[0::2].min()) * (bb[1::2].max() - bb[1::2].min()))
                 for r, bb in cell_boxes]
    assign = {}  # (row, cell_seq) → [texts]
    for i, c in enumerate(centers):
        def dist(k):
            bb = cell_list[k][1]
            return (abs(bb[0::2].mean() - c[0]), abs(bb[1::2].mean() - c[1]))
        cand = [k for k, (rr, bb, area) in enumerate(cell_list)
                if bb[0::2].min() - 5 <= c[0] <= bb[0::2].max() + 5
                and bb[1::2].min() - 5 <= c[1] <= bb[1::2].max() + 5]
        if cand:
            k = min(cand, key=dist)  # 包含它的单元格中，中心点最近者
        else:  # 兜底：全表中心点最近
            k = min(range(len(cell_list)), key=dist)
        r = cell_list[k][0]
        assign.setdefault((r, k), []).append(texts[i])

    # 组织成 HTML（按结构顺序输出，空单元格保留 <td></td>）
    html_rows = []
    got = []
    for r in range(n_rows):
        row_cells = [(k, " ".join(assign.get((r, k), [])))
                     for k, (rr, _bb, _a) in enumerate(cell_list) if rr == r]
        tds = "".join(f"<td>{t}</td>" for _, t in row_cells)
        html_rows.append(f"<tr>{tds}</tr>")
        for c, (_, t) in enumerate(row_cells):
            got.append((r, c, t))
    html = "<table>" + "".join(html_rows) + "</table>"
    open(os.path.join(HERE, "final_table.html"), "w", encoding="utf-8").write(html)
    print("[端到端] HTML:", html[:180])

    # ---------- 与 GT 对比（结构产生的空单元格与 GT 缺失视为一致） ----------
    gt = json.load(open(os.path.join(P1, "test_table_gt.json"), encoding="utf-8"))
    gt_grid = {}
    for cell in gt:
        gt_grid[(cell["row"], cell["col"])] = cell["text"]
    ok_cells = 0
    for r, c, t in got:
        want = gt_grid.get((r, c), "")
        if t == want:
            ok_cells += 1
    print(f"[GT] {len(got)} 格全部比对（含结构空格），命中 {ok_cells}/{len(got)}，GT 文本格 {len(gt_grid)}")
    print("PASS" if ok_cells == len(got) and ok_align else "FAIL")


if __name__ == "__main__":
    main()
