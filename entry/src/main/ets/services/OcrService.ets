import { fileIo } from '@kit.CoreFileKit';
import { common } from '@kit.AbilityKit';
import { TableResult } from '../viewmodel/TableResult';
import { ocrNative } from 'libentry.so';
import { ModelManager } from './ModelManager';

/**
 * OCR 服务：ArkTS 与 native 识别流水线之间的桥（P4：MindSpore Lite 真实流水线）。
 */
export class OcrService {
  /** 内置测试图：从 rawfile 复制到沙箱缓存，返回本地路径（真机自测用）。 */
  static async builtinTestImagePath(context: common.UIAbilityContext): Promise<string> {
    const dst: string = `${context.cacheDir}/test_table.png`;
    const data: Uint8Array = await context.resourceManager.getRawFileContent('test/test_table.png');
    const f = fileIo.openSync(dst, fileIo.OpenMode.READ_WRITE | fileIo.OpenMode.CREATE | fileIo.OpenMode.TRUNC);
    fileIo.writeSync(f.fd, data.buffer as ArrayBuffer);
    fileIo.closeSync(f.fd);
    return dst;
  }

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
}
