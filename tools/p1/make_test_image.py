# -*- coding: utf-8 -*-
"""生成带标准答案的中文表格测试图（det/rec 验证用）。"""
import json
from PIL import Image, ImageDraw, ImageFont

FONT_PATH = "C:/Windows/Fonts/simhei.ttf"

CELLS = [
    ["姓名", "产品", "数量", "金额"],
    ["张三", "笔记本", "2", "16.00"],
    ["李四", "签字笔", "10", "25.50"],
    ["王五", "订书机", "1", "18.80"],
    ["合计", "", "", "60.30"],
]

COL_W = [130, 170, 110, 140]
ROW_H = 56
MARGIN = 30
W = MARGIN * 2 + sum(COL_W)
H = MARGIN * 2 + ROW_H * len(CELLS)


def main():
    font = ImageFont.truetype(FONT_PATH, 26)
    img = Image.new("RGB", (W, H), "white")
    d = ImageDraw.Draw(img)

    # 单元格文本（居中）
    y = MARGIN
    for r, row in enumerate(CELLS):
        x = MARGIN
        for c, text in enumerate(row):
            if text:
                bbox = d.textbbox((0, 0), text, font=font)
                tw, th = bbox[2] - bbox[0], bbox[3] - bbox[1]
                cx = x + (COL_W[c] - tw) // 2
                cy = y + (ROW_H - th) // 2 - bbox[1]
                d.text((cx, cy), text, fill="black", font=font)
            x += COL_W[c]
        y += ROW_H

    # 网格线
    xs = [MARGIN]
    for w in COL_W:
        xs.append(xs[-1] + w)
    ys = [MARGIN + i * ROW_H for i in range(len(CELLS) + 1)]
    for x in xs:
        d.line([(x, ys[0]), (x, ys[-1])], fill="black", width=2)
    for yy in ys:
        d.line([(xs[0], yy), (xs[-1], yy)], fill="black", width=2)

    img.save("test_table.png")

    # 标准答案：按文本行拆给 det/rec 验证（每个非空单元格一个文本框）
    gt = []
    y = MARGIN
    for r, row in enumerate(CELLS):
        x = MARGIN
        for c, text in enumerate(row):
            if text:
                gt.append({"row": r, "col": c, "text": text})
            x += COL_W[c]
        y += ROW_H
    with open("test_table_gt.json", "w", encoding="utf-8") as f:
        json.dump(gt, f, ensure_ascii=False, indent=2)
    print(f"OK test_table.png {W}x{H}, cells={len(gt)}")


if __name__ == "__main__":
    main()
