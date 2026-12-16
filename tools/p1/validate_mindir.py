# -*- coding: utf-8 -*-
"""
MindIR 推理验证：通过 libmindspore-lite.dll 的 C API（与鸿蒙 NDK 同一套接口）加载
MindIR 模型执行推理，输出与 onnxruntime 参考结果逐元素对比。

验证内容：
  det_s.ms : 1,3,352,640  固定 shape，输入 test_table.png 预处理结果
  rec_s.ms : 1,3,48,320   固定 shape，画布补边后识别"姓名"单元格

用法：在 mindspore-lite-2.11.0-win-x64/tools/converter/converter 目录（DLL 所在地）运行：
  python validate_mindir.py
"""
import ctypes
import os
import sys

import numpy as np
import onnxruntime as ort

BASE = os.path.dirname(os.path.abspath(__file__))
DLL_DIR = os.path.join(
    BASE, "mindspore-lite-2.11.0-win-x64", "tools", "converter", "converter")
DLL = os.path.join(DLL_DIR, "libmindspore-lite.dll")


class MSTensorHandleArray(ctypes.Structure):
    _fields_ = [("handle_num", ctypes.c_size_t),
                ("handle_list", ctypes.POINTER(ctypes.c_void_p))]


class MSShapeInfo(ctypes.Structure):
    _fields_ = [("shape_num", ctypes.c_size_t),
                ("shape", ctypes.c_int64 * 32)]


def load_api():
    dll = ctypes.WinDLL(DLL)
    api = {}
    # 模型
    api["MSModelCreate"] = dll.MSModelCreate
    api["MSModelCreate"].restype = ctypes.c_void_p
    api["MSModelBuildFromFile"] = dll.MSModelBuildFromFile
    api["MSModelBuildFromFile"].argtypes = [ctypes.c_void_p, ctypes.c_char_p, ctypes.c_int, ctypes.c_void_p]
    api["MSModelDestroy"] = dll.MSModelDestroy
    # 上下文
    api["MSContextCreate"] = dll.MSContextCreate
    api["MSContextCreate"].restype = ctypes.c_void_p
    api["MSContextDestroy"] = dll.MSContextDestroy
    api["MSContextSetThreadNum"] = dll.MSContextSetThreadNum
    api["MSContextSetThreadNum"].argtypes = [ctypes.c_void_p, ctypes.c_int]
    api["MSContextAddDeviceInfo"] = dll.MSContextAddDeviceInfo
    api["MSContextAddDeviceInfo"].argtypes = [ctypes.c_void_p, ctypes.c_void_p]
    api["MSDeviceInfoCreate"] = dll.MSDeviceInfoCreate
    api["MSDeviceInfoCreate"].restype = ctypes.c_void_p
    api["MSDeviceInfoDestroy"] = dll.MSDeviceInfoDestroy
    # 张量
    api["MSModelGetInputs"] = dll.MSModelGetInputs
    api["MSModelGetInputs"].restype = MSTensorHandleArray
    api["MSModelGetInputs"].argtypes = [ctypes.c_void_p]
    api["MSModelGetOutputs"] = dll.MSModelGetOutputs
    api["MSModelGetOutputs"].restype = MSTensorHandleArray
    api["MSModelGetOutputs"].argtypes = [ctypes.c_void_p]
    api["MSTensorGetName"] = dll.MSTensorGetName
    api["MSTensorGetName"].restype = ctypes.c_char_p
    api["MSTensorGetName"].argtypes = [ctypes.c_void_p]
    api["MSTensorGetShape"] = dll.MSTensorGetShape
    api["MSTensorGetShape"].restype = ctypes.POINTER(ctypes.c_int64)
    api["MSTensorGetShape"].argtypes = [ctypes.c_void_p, ctypes.POINTER(ctypes.c_size_t)]
    api["MSTensorGetElementNum"] = dll.MSTensorGetElementNum
    api["MSTensorGetElementNum"].restype = ctypes.c_int64
    api["MSTensorGetElementNum"].argtypes = [ctypes.c_void_p]
    api["MSTensorSetData"] = dll.MSTensorSetData
    api["MSTensorSetData"].argtypes = [ctypes.c_void_p, ctypes.c_void_p]
    api["MSTensorGetData"] = dll.MSTensorGetData
    api["MSTensorGetData"].restype = ctypes.c_void_p
    api["MSTensorGetData"].argtypes = [ctypes.c_void_p]
    # 推理
    api["MSModelPredict"] = dll.MSModelPredict
    api["MSModelPredict"].argtypes = [ctypes.c_void_p, MSTensorHandleArray,
                                      ctypes.POINTER(MSTensorHandleArray),
                                      ctypes.c_void_p, ctypes.c_void_p]
    api["MSModelResize"] = dll.MSModelResize
    api["MSModelResize"].argtypes = [ctypes.c_void_p, MSTensorHandleArray,
                                     ctypes.POINTER(MSShapeInfo), ctypes.c_size_t,
                                     ctypes.c_void_p, ctypes.c_void_p]
    return api


def make_session(api):
    ctx = api["MSContextCreate"]()
    api["MSContextSetThreadNum"](ctx, 4)
    dev = api["MSDeviceInfoCreate"](0)  # kMSDeviceTypeCPU
    api["MSContextAddDeviceInfo"](ctx, dev)
    return ctx, dev


def build_model(api, ctx, path):
    model = api["MSModelCreate"]()
    rc = api["MSModelBuildFromFile"](model, path.encode("mbcs"), 0, ctx)  # kMSModelTypeMindIR
    if rc != 0:
        raise RuntimeError(f"MSModelBuildFromFile rc={rc} ({path})")
    return model


def tensor_info(api, t):
    n = ctypes.c_size_t()
    sp = api["MSTensorGetShape"](t, ctypes.byref(n))
    shape = [sp[i] for i in range(n.value)]
    num = api["MSTensorGetElementNum"](t)
    name = api["MSTensorGetName"](t).decode("utf-8", "replace")
    return name, shape, num


def predict(api, model, input_np):
    inputs = api["MSModelGetInputs"](model)
    assert inputs.handle_num >= 1
    t = inputs.handle_list[0]
    name, shape, num = tensor_info(api, t)
    data = np.ascontiguousarray(input_np, dtype=np.float32)
    # converter 产出的 MindIR 输入为 NHWC：若数据是 4 维 NCHW 则转置
    if len(shape) == 4 and len(data.shape) == 4 and tuple(shape) != tuple(data.shape):
        if shape[0] == data.shape[0] and shape[-1] == data.shape[1]:
            data = data.transpose(0, 2, 3, 1)
        data = np.ascontiguousarray(data.reshape(-1), dtype=np.float32)
    assert data.size == num, f"输入尺寸不符: {name} 需要 {num}, 给了 {data.size} (shape {shape})"
    api["MSTensorSetData"](t, data.ctypes.data)
    outputs = MSTensorHandleArray()
    rc = api["MSModelPredict"](model, inputs, ctypes.byref(outputs), None, None)
    if rc != 0:
        raise RuntimeError(f"MSModelPredict rc={rc}")
    arr = api["MSModelGetOutputs"](model)
    t0 = arr.handle_list[0]
    oname, oshape, onum = tensor_info(api, t0)
    ptr = api["MSTensorGetData"](t0)
    out = np.ctypeslib.as_array(ctypes.cast(ptr, ctypes.POINTER(ctypes.c_float)),
                                shape=(int(onum),)).copy().reshape(oshape)
    return oname, out


def _stage_files():
    """MindSpore Lite 的 C API 在 Windows 上不支持含中文的路径，
    把需要的文件复制到纯 ASCII 临时目录再引用。"""
    import shutil
    candidates = [
        r"C:\Users\zhou_\WorkBuddy\spaces\2026_12_16_18-04-20\s2e_p1",
        r"E:\s2e_p1",
    ]
    workdir = None
    for c in candidates:
        try:
            os.makedirs(c, exist_ok=True)
            probe = os.path.join(c, ".probe")
            with open(probe, "w") as f:
                f.write("ok")
            os.remove(probe)
            workdir = c
            break
        except OSError:
            continue
    if workdir is None:
        raise RuntimeError("无可用的 ASCII 工作目录")
    for name in ["det_input.bin", "det_expected.bin", "test_table.png",
                 "ppocr_keys_v1.txt", "mindir/det_s.ms", "mindir/rec_s.ms",
                 "onnx/ch_PP-OCRv3_rec_infer.onnx"]:
        src = os.path.join(BASE, name)
        dst = os.path.join(workdir, os.path.basename(name))
        shutil.copy2(src, dst)
    return workdir


def run_det(api, ctx):
    """det: MindIR vs ORT 逐元素对比"""
    x = np.fromfile(os.path.join(BASE, "det_input.bin"), dtype=np.float32).reshape(1, 3, 352, 640)
    expected = np.fromfile(os.path.join(BASE, "det_expected.bin"), dtype=np.float32)
    model = build_model(api, ctx, os.path.join(BASE, "mindir", "det_s.ms"))
    oname, out = predict(api, model, x)
    diff = np.abs(out.ravel() - expected)
    print(f"[det] output {oname} {out.shape}")
    print(f"[det] max|diff|={diff.max():.6f} mean|diff|={diff.mean():.6f}")
    pm1 = (out.reshape(352, 640) > 0.3)
    pm2 = (expected.reshape(352, 640) > 0.3)
    ok = diff.max() < 1e-3 and np.array_equal(pm1, pm2)
    print(f"[det] 前景像素 ORT={pm2.sum()} MindIR={pm1.sum()} 一致={np.array_equal(pm1, pm2)}")
    print(f"[det] {'PASS' if ok else 'FAIL'}")


def run_rec(api, ctx):
    """rec: 画布 320 宽, 识别"姓名"单元格"""
    import cv2
    raw = np.fromfile(os.path.join(BASE, "test_table.png"), dtype=np.uint8)
    img = cv2.imdecode(raw, cv2.IMREAD_COLOR)
    crop = img[30:86, 30:160]  # "姓名"
    ih, iw = 48, 320
    ratio = crop.shape[1] / float(crop.shape[0])
    rw = int(math_ceil(ih * ratio))
    r = cv2.resize(crop, (rw, ih)).astype(np.float32)
    r = (r.transpose(2, 0, 1) / 255 - 0.5) / 0.5
    xin = np.zeros((1, 3, ih, iw), dtype=np.float32)
    xin[:, :, :, 0:rw] = r

    sess = ort.InferenceSession(os.path.join(BASE, "onnx", "ch_PP-OCRv3_rec_infer.onnx"),
                                providers=["CPUExecutionProvider"])
    ort_out = sess.run(None, {"x": xin})[0]

    model2 = build_model(api, ctx, os.path.join(BASE, "mindir", "rec_s.ms"))
    oname2, out2 = predict(api, model2, xin)
    diff2 = np.abs(out2.ravel() - ort_out.ravel())
    print(f"[rec] output {oname2} {out2.shape}")
    print(f"[rec] max|diff|={diff2.max():.6f}")

    # CTC 解码 MindIR 输出
    with open(os.path.join(BASE, "ppocr_keys_v1.txt"), encoding="utf-8") as f:
        charset = [l.rstrip("\n") for l in f]
    idx = out2[0].argmax(axis=1)
    text, prev = "", -1
    for i in idx.tolist():
        if i != prev and i != 0:
            text += charset[i - 1] if i - 1 < len(charset) else "?"
        prev = i
    print(f"[rec] MindIR 识别结果: {text!r}")
    print(f"[rec] {'PASS' if text == '姓名' else 'FAIL'}")


def main():
    api = load_api()
    os.add_dll_directory(DLL_DIR)
    ctx, dev = make_session(api)
    # det 与 rec 分进程执行：同进程加载第二个模型会触发运行时崩溃
    mode = sys.argv[1] if len(sys.argv) > 1 else "det"
    if mode == "det":
        run_det(api, ctx)
    elif mode == "rec":
        run_rec(api, ctx)


def math_ceil(x):
    import math
    return math.ceil(x)


if __name__ == "__main__":
    main()
