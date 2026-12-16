import { TableResult } from '../../ets/viewmodel/TableResult';

/**
 * native 识别接口（NAPI）。
 * P4 起接入 MindSpore Lite 真实流水线（det/cls/rec + SLANet 表格结构）。
 */
export interface OcrNative {
  /**
   * 对指定图片执行表格识别，返回行列结构。
   * @param imagePath 本地文件路径（相册 URI 需先拷贝到沙箱，见 OcrService）
   * @param modelDir  MindIR 模型目录（含 det_s/cls_s/rec_s/slanet_encoder_s/slanet_step_s.ms
   *                  与 ppocr_keys_v1.txt、dict.txt，由 ModelManager.ensureModels 准备）
   */
  recognizeTable(imagePath: string, modelDir: string): Promise<TableResult>;
  /** 获取当前推理引擎版本信息（用于“关于”页） */
  engineVersion(): string;
}

export const ocrNative: OcrNative;
