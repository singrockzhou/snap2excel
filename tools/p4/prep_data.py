# -*- coding: utf-8 -*-
"""P4 主机验证数据准备：组装 E:/s2e_p4（纯 ASCII 路径，MSLite Windows C API 限制）。

内容：
  1. 模型：det_s/cls_s/rec_s（P1）+ slanet_encoder_s/slanet_step_s（P2）
  2. 字典：ppocr_keys_v1.txt（rec）+ table_structure_dict_embedded.txt -> dict.txt（结构）
  3. 测试图与 GT：test_table.png、gt.txt（P3 口径）、detrec.txt（python 参考，诊断用）
  4. 严格对齐参考：det_input/det_expected.bin（P1 det）、enc_input/enc_ref/prob_ref/bbox_ref.bin（P3）
  5. 新增：det_ref_in.bin —— det letterbox(352x640) 预处理的 python 参考（NHWC），
     用于 C++ DetPostprocessor::Preprocess 的交叉校验（cv2 定点 vs 浮点插值差 ~0.0123）
  6. DLL：从 E:/s2e_p3 复制 13 个运行库
"""
import os
import shutil

import cv2
import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.normpath(os.path.join(HERE, "..", ".."))
P1 = os.path.join(REPO, "tools", "p1")
P2 = os.path.join(REPO, "tools", "p2")
P3 = "E:/s2e_p3"
OUT = "E:/s2e_p4"

DET_H, DET_W = 352, 640


def main():
    os.makedirs(OUT, exist_ok=True)
    copies = [
        (os.path.join(P1, "mindir", "det_s.ms"), "det_s.ms"),
        (os.path.join(P1, "mindir", "cls_s.ms"), "cls_s.ms"),
        (os.path.join(P1, "mindir", "rec_s.ms"), "rec_s.ms"),
        (os.path.join(P2, "slanet_encoder_s.ms"), "slanet_encoder_s.ms"),
        (os.path.join(P2, "slanet_step_s.ms"), "slanet_step_s.ms"),
        (os.path.join(P1, "test_table.png"), "test_table.png"),
        (os.path.join(P1, "ppocr_keys_v1.txt"), "ppocr_keys_v1.txt"),
        (os.path.join(P2, "table_structure_dict_embedded.txt"), "dict.txt"),
        (os.path.join(P3, "gt.txt"), "gt.txt"),
        (os.path.join(P3, "detrec.txt"), "detrec.txt"),
        (os.path.join(P1, "det_input.bin"), "det_input.bin"),
        (os.path.join(P1, "det_expected.bin"), "det_expected.bin"),
        (os.path.join(P3, "enc_input.bin"), "enc_input.bin"),
        (os.path.join(P3, "enc_ref.bin"), "enc_ref.bin"),
        (os.path.join(P3, "prob_ref.bin"), "prob_ref.bin"),
        (os.path.join(P3, "bbox_ref.bin"), "bbox_ref.bin"),
    ]
    for src, name in copies:
        dst = os.path.join(OUT, name)
        shutil.copy2(os.path.normpath(os.path.abspath(src)), dst)
        print(f"copy {name}")

    # DLL（P3 验证环境同款）
    for f in os.listdir(P3):
        if f.endswith(".dll"):
            shutil.copy2(os.path.join(P3, f), os.path.join(OUT, f))
    print("copy dlls")

    # ---- det letterbox 参考（NHWC float32）----
    img = cv2.imdecode(np.fromfile(os.path.join(P1, "test_table.png"), dtype=np.uint8), cv2.IMREAD_COLOR)
    oh, ow = img.shape[:2]
    ratio = min(DET_H / oh, DET_W / ow)
    rh = min(DET_H, int(oh * ratio + 0.5))
    rw = min(DET_W, int(ow * ratio + 0.5))
    resized = cv2.resize(img, (rw, rh)).astype(np.float32)
    canvas = np.zeros((DET_H, DET_W, 3), dtype=np.float32)
    canvas[:rh, :rw, :] = resized
    canvas = canvas / 255.0
    canvas -= np.array([0.485, 0.456, 0.406], dtype=np.float32)
    canvas /= np.array([0.229, 0.224, 0.225], dtype=np.float32)
    canvas.astype(np.float32).tofile(os.path.join(OUT, "det_ref_in.bin"))  # 已是 NHWC
    print(f"det_ref_in.bin: 原图 {ow}x{oh}, ratio={ratio:.4f}, 内容 {rw}x{rh}, NHWC float32")

    print("DONE ->", OUT)


if __name__ == "__main__":
    main()
