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
  /**
   * 识别并导出为文档文件（P5）。
   * @param format 'xlsx' | 'docx' | 'pdf'
   * @param outDir 输出目录（建议 context.cacheDir，导出后由 ArkTS picker 另存）
   * @returns resolve 完整输出文件路径（outDir/table_export.<ext>）
   */
  exportTable(imagePath: string, modelDir: string, format: string, outDir: string): Promise<string>;
  /**
   * 多图合并导出为一个 PDF（P5c 清单7）：每张图一页，矢量还原页优先、
   * 截图页逐页降级。识别结果命中进程缓存时直接复用。
   * @param imagePaths 本地路径数组（相册 URI 需先拷贝到沙箱，见 OcrService）
   * @returns resolve 完整输出文件路径（outDir/table_export_multi.pdf）
   */
  exportMultiPdf(imagePaths: Array<string>, modelDir: string, outDir: string): Promise<string>;
  /**
   * 拍照增强（P11）：自动文档检测 + 透视矫正 + 去阴影。
   * @param imagePath 本地照片路径（相机拍摄结果需先拷贝到沙箱，见 OcrService）
   * @param outDir 输出目录（建议 context.cacheDir，输出 camera_enhanced.jpg）
   * @returns resolve JSON 字符串：{"ok":true,"path":"...","rectified":bool,"shadowRemoved":bool}
   */
  enhancePhoto(imagePath: string, outDir: string): Promise<string>;
  /** 获取当前推理引擎版本信息（用于“关于”页） */
  engineVersion(): string;
}

export const ocrNative: OcrNative;
