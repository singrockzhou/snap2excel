#!/usr/bin/env bash
# ONNX -> MindIR 转换脚本
# 运行环境：MindSpore Lite converter（Linux x86_64 包自带，或 Windows win-x64 包若含 converter）
# 用法: ./convert_mindir.sh /path/to/converter_lite
set -e
cd "$(dirname "$0")"

CONVERTER="${1:-converter_lite}"
mkdir -p mindir

echo "== det =="
"$CONVERTER" --fmk=ONNX \
  --modelFile=onnx/ch_PP-OCRv3_det_infer.onnx \
  --outputFile=mindir/det_v3 \
  --configFile=det_config.ini

echo "== rec =="
"$CONVERTER" --fmk=ONNX \
  --modelFile=onnx/ch_PP-OCRv3_rec_infer.onnx \
  --outputFile=mindir/rec_v3 \
  --configFile=rec_config.ini

echo "== done =="
ls -la mindir/
