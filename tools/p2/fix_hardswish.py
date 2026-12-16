# -*- coding: utf-8 -*-
"""把 ONNX 中的 HardSwish 替换为等价算术组合（MSLite 2.11 缺 HSwish 原语）：
HardSwish(x) = x * Clip(x+3, 0, 6) / 6
"""
import numpy as np
import onnx
from onnx import helper, TensorProto, numpy_helper

SRC = "slanet_encoder.onnx"
DST = "slanet_encoder_fixed.onnx"

m = onnx.load(SRC)
g = m.graph

new_nodes = []
replaced = 0
for n in g.node:
    if n.op_type == "HardSwish":
        replaced += 1
        x = n.input[0]
        y = n.output[0]
        suffix = str(replaced)
        c3 = helper.make_node("Constant", [], [f"hs_c3_{suffix}"],
                              value=helper.make_tensor("t", TensorProto.FLOAT, [], [3.0]))
        c0 = helper.make_node("Constant", [], [f"hs_c0_{suffix}"],
                              value=helper.make_tensor("t", TensorProto.FLOAT, [], [0.0]))
        c6 = helper.make_node("Constant", [], [f"hs_c6_{suffix}"],
                              value=helper.make_tensor("t", TensorProto.FLOAT, [], [6.0]))
        add = helper.make_node("Add", [x, f"hs_c3_{suffix}"], [f"hs_add_{suffix}"])
        clip = helper.make_node("Clip", [f"hs_add_{suffix}", f"hs_c0_{suffix}", f"hs_c6_{suffix}"], [f"hs_clip_{suffix}"])
        mul = helper.make_node("Mul", [x, f"hs_clip_{suffix}"], [f"hs_mul_{suffix}"])
        div = helper.make_node("Div", [f"hs_mul_{suffix}", f"hs_c6_{suffix}"], [y])
        new_nodes += [c3, c0, c6, add, clip, mul, div]
    else:
        new_nodes.append(n)

del g.node[:]
g.node.extend(new_nodes)
onnx.save(m, DST)
print(f"替换 {replaced} 个 HardSwish，总节点 {len(g.node)}，已存 {DST}")
