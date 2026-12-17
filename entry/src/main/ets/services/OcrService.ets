import { fileIo } from '@kit.CoreFileKit';
import { common } from '@kit.AbilityKit';
import { TableResult } from '../viewmodel/TableResult';
import { ocrNative } from 'libentry.so';
import { ModelManager } from './ModelManager';

/** 拍照增强结果（native enhancePhoto 返回的 JSON 子集） */
export interface EnhanceInfo {
  ok: boolean;
  path: string;
  rectified: boolean;
  shadowRemoved: boolean;
}

/**
 * OCR 服务：ArkTS 与 native 识别流水线之间的桥（P4：MindSpore Lite 真实流水线）。
 */
export class OcrService {
  static async recognize(imageUri: string, context: common.UIAbilityContext): Promise<TableResult> {
    // 模型目录：首次调用时从 rawfile 复制到沙箱 filesDir/models
    const modelDir: string = await ModelManager.ensureModels(context);

    // 相册 URI（file://media/...）native 层无法直接打开：先拷贝到缓存目录
    let localPath: string = imageUri;
    if (imageUri.startsWith('file://media/') || imageUri.startsWith('photo://')) {
      const src = fileIo.openSync(imageUri, fileIo.OpenMode.READ_ONLY);
      const dst = `${context.cacheDir}/table_input.img`;
      fileIo.copyFileSync(src.fd, dst);
      fileIo.closeSync(src.fd);
      localPath = dst;
    } else if (imageUri.startsWith('file://')) {
      // 沙箱文件 URI：剥离 scheme 得到本地路径
      localPath = imageUri.substring('file://'.length);
    }
    return ocrNative.recognizeTable(localPath, modelDir);
  }

  /**
   * 拍照增强（P11）：自动文档检测 + 透视矫正 + 去阴影。
   * 相机 URI（file://media/...）先拷贝到沙箱 cacheDir/camera_raw.img，
   * native 输出 camera_enhanced.jpg，返回 file:// URI 供预览/识别/导出复用。
   * 检测不可信时 native 自动降级（仅去阴影，不矫正），此处不区分、统一返回增强图。
   */
  static async enhancePhoto(imageUri: string, context: common.UIAbilityContext): Promise<EnhanceInfo> {
    let localPath: string = imageUri;
    if (imageUri.startsWith('file://media/') || imageUri.startsWith('photo://')) {
      const src = fileIo.openSync(imageUri, fileIo.OpenMode.READ_ONLY);
      const dst = `${context.cacheDir}/camera_raw.img`;
      fileIo.copyFileSync(src.fd, dst);
      fileIo.closeSync(src.fd);
      localPath = dst;
    } else if (imageUri.startsWith('file://')) {
      localPath = imageUri.substring('file://'.length);
    }
    const json: string = await ocrNative.enhancePhoto(localPath, context.cacheDir);
    const info: EnhanceInfo = JSON.parse(json) as EnhanceInfo;
    info.path = `file://${info.path}`;
    return info;
  }

  /**
   * 识别并导出为文档文件（P5）：xlsx / docx / pdf。
   * 返回 native 在 cacheDir 下生成的临时文件路径，调用方负责通过 DocumentViewPicker 另存。
   */
  static async exportFile(imageUri: string, format: string,
                          context: common.UIAbilityContext): Promise<string> {
    const modelDir: string = await ModelManager.ensureModels(context);
    let localPath: string = imageUri;
    if (imageUri.startsWith('file://media/') || imageUri.startsWith('photo://')) {
      const src = fileIo.openSync(imageUri, fileIo.OpenMode.READ_ONLY);
      const dst = `${context.cacheDir}/table_input.img`;
      fileIo.copyFileSync(src.fd, dst);
      fileIo.closeSync(src.fd);
      localPath = dst;
    } else if (imageUri.startsWith('file://')) {
      localPath = imageUri.substring('file://'.length);
    }
    return ocrNative.exportTable(localPath, modelDir, format, context.cacheDir);
  }

  /**
   * 多图合并导出为一个 PDF（P5c 清单7）：每张图一页。
   * 相册 URI 逐张拷贝到沙箱（table_input_<序号>.img，避免同名覆盖）。
   */
  static async exportMultiPdf(imageUris: string[], context: common.UIAbilityContext): Promise<string> {
    const modelDir: string = await ModelManager.ensureModels(context);
    const locals: string[] = [];
    for (let i = 0; i < imageUris.length; i++) {
      const uri: string = imageUris[i];
      if (uri.startsWith('file://media/') || uri.startsWith('photo://')) {
        const src = fileIo.openSync(uri, fileIo.OpenMode.READ_ONLY);
        const dst = `${context.cacheDir}/table_input_${i}.img`;
        fileIo.copyFileSync(src.fd, dst);
        fileIo.closeSync(src.fd);
        locals.push(dst);
      } else if (uri.startsWith('file://')) {
        locals.push(uri.substring('file://'.length));
      } else {
        locals.push(uri);
      }
    }
    return ocrNative.exportMultiPdf(locals, modelDir, context.cacheDir);
  }
}
