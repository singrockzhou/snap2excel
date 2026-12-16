# -*- coding: utf-8 -*-
"""
验证拆分模型（encoder + step 循环）与原 SLANet_plus 整模型逐元素等价。
原模型:  x → [b,seq,8] bbox + [b,seq,50] 结构 probs
拆分版:  encoder(x) → features; 循环 step(features, hidden, prev_token) 直至 next_token==49(eos)
"""
import numpy as np
import cv2
import onnxruntime as ort

MAX_LEN = 500
EOS = 49

sess_full = ort.InferenceSession("slanet_plus.onnx", providers=["CPUExecutionProvider"])
sess_enc = ort.InferenceSession("slanet_encoder.onnx", providers=["CPUExecutionProvider"])
sess_step = ort.InferenceSession("slanet_step.onnx", providers=["CPUExecutionProvider"])

# ---------- 预处理（对齐 rapid_table TablePreprocess）----------
raw = np.fromfile("../p1/test_table.png", dtype=np.uint8)
img = cv2.imdecode(raw, cv2.IMREAD_COLOR)
h, w = img.shape[:2]
ratio = 488 / max(h, w)
rh, rw = int(h * ratio), int(w * ratio)
resized = cv2.resize(img, (rw, rh)).astype(np.float32)
resized = (resized / 255.0 - np.array([0.485, 0.456, 0.406])) / np.array([0.229, 0.224, 0.225])
canvas = np.zeros((488, 488, 3), dtype=np.float32)
canvas[:rh, :rw, :] = resized
x = canvas.transpose(2, 0, 1)[None]  # NCHW [1,3,488,488]

# ---------- 原模型 ----------
bbox_ref, prob_ref = sess_full.run(None, {"x": x})
seq_ref = prob_ref.shape[1]
print(f"原模型: bbox {bbox_ref.shape}, probs {prob_ref.shape}")

# ---------- 拆分版 ----------
features = sess_enc.run(None, {"x": x})[0]
print(f"encoder: features {features.shape}")

hidden = np.zeros((1, 256), dtype=np.float32)
prev_token = np.zeros((1,), dtype=np.int32)  # sos=0
logits_rows, bbox_rows = [], []
for step in range(MAX_LEN):
    nh, nt, lg, bb = sess_step.run(None, {
        "features": features, "hidden": hidden, "prev_token": prev_token})
    logits_rows.append(lg[0])
    bbox_rows.append(bb[0])
    hidden, prev_token = nh, nt
    if int(nt[0]) == EOS:
        break
print(f"step 循环: {len(logits_rows)} 步 (next_token={int(nt[0])})")

logits = np.stack(logits_rows)[None]          # [1,seq,50]
bbox = np.stack(bbox_rows)[None]              # [1,seq,8]
seq = logits.shape[1]

# ---------- 对比 ----------
# 原模型循环终止判断滞后一步：eos 行之后还会多写一行垃圾数据（解码器遇 eos 即停，不影响结果）
# 因此按重叠区间 [0:seq] 逐元素对比
assert seq == seq_ref - 1, f"序列长度异常: 拆分 {seq} vs 原模型 {seq_ref}"
logits_ref_full = np.log(np.clip(prob_ref, 1e-9, 1))  # 原模型输出是 Softmax 概率
p_split = np.exp(logits - logits.max(-1, keepdims=True))
p_split /= p_split.sum(-1, keepdims=True)
dp = np.abs(p_split - prob_ref[:, :seq]).max()
db = np.abs(bbox - bbox_ref[:, :seq]).max()
print(f"probs  max|diff| = {dp:.8f}")
print(f"bbox   max|diff| = {db:.8f}")
print("PASS" if dp < 1e-4 and db < 1e-4 else "FAIL")

# ---------- 解码结构 HTML（TableLabelDecode 逻辑）----------
tokens = open("table_structure_dict_embedded.txt", encoding="utf-8").read().split("\n")
chars = ["sos"] + tokens + ["eos"]
idx = p_split[0].argmax(axis=1)
conf = p_split[0].max(axis=1)
struct = []
for i in range(seq):
    t = chars[idx[i]]
    if i > 0 and t == "eos":
        break
    struct.append(t)
print("结构 token:", " ".join(struct))
html = "<html><body><table>" + "".join(struct) + "</table></body></html>"
open("structure_ref.html", "w", encoding="utf-8").write(html)
print(f"平均置信度: {conf[:len(struct)].mean():.4f}")
print("html 已存 structure_ref.html")
