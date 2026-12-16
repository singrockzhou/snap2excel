# -*- coding: utf-8 -*-
"""探测 MindSpore Lite converter 对 SLANet Loop 循环体所用算子的支持度。"""
import numpy as np
import onnx
from onnx import helper, TensorProto

# ---- 所有常量先行定义，保证拓扑序 ----
consts = []


def C(name, arr):
    arr = np.asarray(arr)
    t = helper.make_tensor(name, TensorProto.INT64 if arr.dtype == np.int64 else TensorProto.FLOAT,
                           list(arr.shape), arr.flatten().tolist())
    consts.append(helper.make_node("Constant", [], [name], value=t))


C("r_start", np.int64(0)); C("r_limit", np.int64(6)); C("r_delta", np.int64(1))
C("depth4", np.int64(4))
C("ov", np.array([0.0, 1.0], dtype=np.float32))  # OneHot values: [off_value, on_value]
C("u_axis", np.int64(0))
C("tiles3", np.array([1, 1, 2], dtype=np.int64))
C("shape648", np.array([1, 6, 8], dtype=np.int64))
C("bias8", np.ones((8,), dtype=np.float32))
C("idxpos", np.array([0, 0], dtype=np.int64))
C("scatter_idx", np.zeros((1, 6, 1), dtype=np.int64))  # 全 0，只测算子支持度
C("upd", np.ones((1, 6, 1), dtype=np.float32))
C("scatter_ax", np.int64(1))
C("rm_ax", np.array([2], dtype=np.int64))
C("half", np.float32(0.5))
C("g_axis", np.int64(0))
C("split_ax", np.array([4, 4], dtype=np.int64))

nodes = [
    helper.make_node("Range", ["r_start", "r_limit", "r_delta"], ["idx"]),                # [6] int64
    helper.make_node("OneHot", ["idx", "depth4", "ov"], ["oh"], axis=-1),    # [6,4]
    helper.make_node("Unsqueeze", ["oh", "u_axis"], ["oh1"]),                             # [1,6,4]
    helper.make_node("Tile", ["oh1", "tiles3"], ["tiled"]),                               # [1,6,8]
    helper.make_node("Expand", ["tiled", "shape648"], ["exp"]),
    helper.make_node("Add", ["exp", "bias_in"], ["expb"]),
    helper.make_node("ScatterElements", ["expb", "scatter_idx", "upd"], ["scat"], axis=1),
    helper.make_node("ReduceMax", ["scat"], ["rmax"], axes=[2], keepdims=0),
    helper.make_node("ReduceMin", ["scat"], ["rmin"], axes=[2], keepdims=0),
    helper.make_node("Less", ["rmax", "half"], ["less"]),
    helper.make_node("Not", ["less"], ["nless"]),
    helper.make_node("And", ["less", "nless"], ["andv"]),
    helper.make_node("ReduceMax", ["rmax"], ["rmax_s"], axes=[0, 1], keepdims=0),
    helper.make_node("Equal", ["rmax_s", "rmax_s"], ["eqv"]),
    helper.make_node("Gather", ["scat", "idxpos"], ["gath"], axis=0),           # [2,6,8]
    helper.make_node("Split", ["gath", "split_ax"], ["s0", "s1"], axis=2),
    helper.make_node("Identity", ["gath"], ["if_src"]),
]

# If：两个分支返回一致 shape [2,6,8]
nodes.append(helper.make_node("If", ["eqv"], ["ifres"],
             then_branch=helper.make_graph(
                 [helper.make_node("Identity", ["if_src"], ["if_out"])], "tb",
                 [],
                 [helper.make_tensor_value_info("if_out", TensorProto.FLOAT, [2, 6, 8])]),
             else_branch=helper.make_graph(
                 [helper.make_node("Identity", ["if_src"], ["if_out3"])], "eb",
                 [],
                 [helper.make_tensor_value_info("if_out3", TensorProto.FLOAT, [2, 6, 8])])))

graph_outs = [
    helper.make_tensor_value_info("scat", TensorProto.FLOAT, [1, 6, 8]),
    helper.make_tensor_value_info("andv", TensorProto.BOOL, [1, 6]),
    helper.make_tensor_value_info("s0", TensorProto.FLOAT, [2, 6, 4]),
    helper.make_tensor_value_info("s1", TensorProto.FLOAT, [2, 6, 4]),
    helper.make_tensor_value_info("ifres", TensorProto.FLOAT, [2, 6, 8]),
]
graph = helper.make_graph(consts + nodes, "probe",
                          [helper.make_tensor_value_info("bias_in", TensorProto.FLOAT, [8])],
                          graph_outs, [])
m = helper.make_model(graph, opset_imports=[helper.make_opsetid("", 13)])
m.ir_version = 9
onnx.checker.check_model(m)
onnx.save(m, "probe_ops.onnx")

sess = onnxruntime = None
import onnxruntime as ort
s = ort.InferenceSession("probe_ops.onnx", providers=["CPUExecutionProvider"])
r = s.run(None, {'bias_in': np.ones((8,), np.float32)})
print("ORT run OK, outputs:", [x.shape for x in r])
