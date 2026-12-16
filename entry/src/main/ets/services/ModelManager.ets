import { fileIo } from '@kit.CoreFileKit';
import { common } from '@kit.AbilityKit';

/**
 * 模型管理：把内置 MindIR 模型从 rawfile 复制到应用沙箱，供 native 流水线加载。
 *
 * P4 阶段：模型随应用内置（rawfile，约 21 MB），完全离线。
 * P5 演进：改为远端 models.json 按需下载 + SHA-256 校验（压缩包/差分更新）。
 */
export class ModelManager {
  /** 流水线所需文件清单（与 native pipeline::Init 的加载列表一致） */
  private static readonly FILES: string[] = [
    'det_s.ms',            // DBNet 文本检测（352x640 静态输入）
    'cls_s.ms',            // 方向分类（48x182）
    'rec_s.ms',            // SVTR 文本识别（48x320 静态输入）
    'slanet_encoder_s.ms', // 表格结构 encoder
    'slanet_step_s.ms',    // 表格结构解码单步（自回归由 C++ 驱动）
    'ppocr_keys_v1.txt',   // rec 字典（6623 字）
    'dict.txt'             // 表格结构字典（48 token）
  ];

  private static ensured: string | null = null;

  /** 确保模型就位，返回模型目录绝对路径 */
  static async ensureModels(context: common.UIAbilityContext): Promise<string> {
    if (ModelManager.ensured !== null) {
      return ModelManager.ensured;
    }
    const dir = `${context.filesDir}/models`;
    if (!fileIo.accessSync(dir)) {
      fileIo.mkdirSync(dir);
    }
    const rm = context.resourceManager;
    for (const name of ModelManager.FILES) {
      const path = `${dir}/${name}`;
      if (fileIo.accessSync(path)) {
        continue; // 已就位（大小校验在 P5 下载链路补齐）
      }
      const buf = await rm.getRawFileContent(`models/${name}`);
      const f = fileIo.openSync(path, fileIo.OpenMode.READ_WRITE | fileIo.OpenMode.CREATE);
      fileIo.writeSync(f.fd, buf.buffer as ArrayBuffer, { offset: buf.byteOffset, length: buf.byteLength });
      fileIo.closeSync(f.fd);
    }
    ModelManager.ensured = dir;
    return dir;
  }
}
