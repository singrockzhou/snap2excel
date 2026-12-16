# -*- coding: utf-8 -*-
"""
SLANet_plus ONNX 拆分：整模型（含 ONNX Loop，MindSpore Lite 不支持）
  → slanet_encoder.onnx   图主干（x → 编码特征），可独立转 MindIR
  → slanet_step.onnx      解码单步（GRU cell + attention + 输出头），自回归循环由 C++ 驱动
语义依据（详见 README）：
  - Loop 体即解码步；eos 锁存器/终止条件/散写缓冲链均可删除，等价性由 validate_split.py 验证
"""
import onnx
from onnx import helper, TensorProto, numpy_helper

SRC = "slanet_plus.onnx"

m = onnx.load(SRC)
g = m.graph
lp = [n for n in g.node if n.op_type == "Loop"][0]
body = [a for a in lp.attribute if a.name == "body"][0].g

# ---------- 工具 ----------
def node_map(graph):
    return {o: n for n in graph.node for o in n.output}

def ancestors(graph, out_name, stop_at_inputs=()):
    """收集产生 out_name 的祖先闭包（含 Constant 节点）"""
    prod = node_map(graph)
    need, stack = set(), [out_name]
    while stack:
        cur = stack.pop()
        n = prod.get(cur)
        if n is None:
            continue
        if id(n) in need:
            continue
        need.add(id(n))
        for i in n.input:
            if i and i not in stop_at_inputs:
                stack.append(i)
    return [n for n in graph.node if id(n) in need]

# ---------- 1. Encoder：x → transpose_0.tmp_0.0（Loop 的第 8 个输入） ----------
FEAT = "transpose_0.tmp_0.0"
enc_nodes = ancestors(g, FEAT, stop_at_inputs=("x",))
# 保持拓扑序
enc_nodes = [n for n in g.node if n in enc_nodes]
enc_inits = [i for i in g.initializer if any(i.name in n.input for n in enc_nodes)]

# feature 张量的形状信息从原图 value_info 继承
vi = {v.name: v for v in list(g.value_info) + list(g.output) + list(g.input)}
enc_out = helper.make_tensor_value_info(FEAT, TensorProto.FLOAT, None)

enc_graph = helper.make_graph(enc_nodes, "slanet_encoder",
                              [vi["x"]], [enc_out], enc_inits)
enc_model = helper.make_model(enc_graph, opset_imports=[helper.make_opsetid("", 16)])
enc_model.ir_version = m.ir_version
onnx.save(enc_model, "slanet_encoder.onnx")
print(f"encoder: {len(enc_nodes)} nodes, {len(enc_inits)} initializers")

# ---------- 2. Step：解码单步 ----------
# 保留 body 节点 0-51 的计算核心（OneHot 嵌入 → 注意力 → GRU → 结构/bbox 头 → argmax）
# 删除：eos 锁存链(155-182)、终止条件(232-234)、散写缓冲链(53-153 中 Scatter 相关)、条件输入输出
CORE_OUTS = {
    "Add.25": "new_hidden",        # 新 GRU 隐状态 [b,256]
    "argmax_0.tmp_0": "next_token",  # 下一步 token id int32 [b]
    "Add.29": "logits",            # 结构 logits 行 [b,50]
    "sigmoid_2.tmp_0": "bbox",     # bbox 行 [b,8]
}
STEP_INPUTS = {  # body 输入名 → 新输入名
    "transpose_0.tmp_0": "features",
    "fill_constant_5.tmp_0": "hidden",
    "fill_constant_25.tmp_0": "prev_token",
}
# 计算核心节点：从 body 取"只依赖 STEP_INPUTS/常量/权重，且产出 CORE_OUTS 依赖链"的节点
core_outputs_needed = set(CORE_OUTS)
core_nodes = []
body_prod = node_map(body)
stack = list(core_outputs_needed)
seen = set()
while stack:
    cur = stack.pop()
    if cur in STEP_INPUTS:
        continue
    n = body_prod.get(cur)
    if n is None or id(n) in seen:
        continue
    seen.add(id(n))
    core_nodes.append(n)
    for i in n.input:
        if i in STEP_INPUTS:
            continue
        # Loop 输入的权重/常量（名字与 body 输入相同）直接当 initializer，不再展开
        stack.append(i)
# 依赖闭包中不能出现 Loop 携带的"非常量状态"（除 STEP_INPUTS 外）
WEIGHTS = {  # Loop 输入（body 输入同名）中的权重 → initializer
    "linear_0.w_0", "linear_1.w_0", "linear_1.b_0", "linear_2.w_0",
    "gru_cell_0.w_0", "gru_cell_0.b_0", "gru_cell_0.w_1", "gru_cell_0.b_1",
    "linear_3.w_0", "linear_3.b_0", "linear_4.w_0", "linear_4.b_0",
    "linear_5.w_0", "linear_5.b_0", "linear_6.w_0", "linear_6.b_0",
}
bad = [n.op_type for n in core_nodes if n.op_type in ("Loop", "If", "ScatterElements", "Range", "Tile", "Shape")]
assert not bad, f"核心依赖闭包含不支持节点: {bad}"

core_nodes = [n for n in body.node if id(n) in seen]  # 拓扑序

# 重命名 step 输入引用：body 输入名 → 新输入名；输出 tensor 名 → 新输出名
for n in core_nodes:
    for k, v in STEP_INPUTS.items():
        n.input[:] = [v if x == k else x for x in n.input]
    for k, v in CORE_OUTS.items():
        n.input[:] = [v if x == k else x for x in n.input]
        n.output[:] = [v if x == k else x for x in n.output]

# 收集核心引用的外部名（排除核心节点自己产出的中间结果）
produced = {o for n in core_nodes for o in n.output}
used_names = {i for n in core_nodes for i in n.input
              if i not in STEP_INPUTS and i not in produced}
step_consts = [n for n in body.node if n.op_type == "Constant" and n.output[0] in used_names]
step_inits = [i for i in body.initializer if i.name in used_names]
outer_consts = {n.output[0]: n for n in g.node if n.op_type == "Constant"}
outer_inits = {i.name: i for i in g.initializer}
for w in used_names & WEIGHTS:
    if w in outer_consts:
        step_consts.append(outer_consts[w])
    elif w in outer_inits:
        step_inits.append(outer_inits[w])
    else:
        raise RuntimeError(f"权重 {w} 不在外层图")

missing = used_names - {n.output[0] for n in step_consts} - {i.name for i in step_inits} - set(STEP_INPUTS) - set(STEP_INPUTS.values()) - set(CORE_OUTS) - set(CORE_OUTS.values())
assert not missing, f"缺少定义: {missing}"

outs = []
# 输出 dtype 已核实：hidden/logits/bbox = float32，next_token = int32（body 内 Cast to=6）
OUT_TYPES = {"new_hidden": TensorProto.FLOAT, "next_token": TensorProto.INT32,
             "logits": TensorProto.FLOAT, "bbox": TensorProto.FLOAT}
SHAPES = {"new_hidden": ["b", 256], "next_token": ["b"], "logits": ["b", 50], "bbox": ["b", 8]}
outs = [helper.make_tensor_value_info(new, OUT_TYPES[new], SHAPES[new]) for new in CORE_OUTS.values()]

step_graph = helper.make_graph(
    step_consts + core_nodes, "slanet_step",
    [helper.make_tensor_value_info("features", TensorProto.FLOAT, ["b", "T", 96]),
     helper.make_tensor_value_info("hidden", TensorProto.FLOAT, ["b", 256]),
     helper.make_tensor_value_info("prev_token", TensorProto.INT32, ["b"])],
    outs,
    step_inits + [],
)

step_model = helper.make_model(step_graph, opset_imports=[helper.make_opsetid("", 16)])
step_model.ir_version = m.ir_version
onnx.checker.check_model(step_model)
onnx.save(step_model, "slanet_step.onnx")
print(f"step: {len(core_nodes)} nodes, {len(step_consts)} consts, {len(step_inits)} inits")
print("step inputs:", [(i.name) for i in step_graph.input])
print("step outputs:", [(o.name, o.type.tensor_type.elem_type) for o in step_graph.output])
