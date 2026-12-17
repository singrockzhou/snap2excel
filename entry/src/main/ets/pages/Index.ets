import { photoAccessHelper } from '@kit.MediaLibraryKit';
import { common } from '@kit.AbilityKit';
import { fileIo, DocumentViewPicker, DocumentSaveOptions } from '@kit.CoreFileKit';
import { hilog } from '@kit.PerformanceAnalysisKit';
import { OcrService } from '../services/OcrService';
import { TableResult } from '../viewmodel/TableResult';

const TAG: string = 'Snap2Excel';

@Entry
@Component
struct Index {
  @State imagePath: string = '';
  @State result: TableResult | null = null;
  @State running: boolean = false;
  @State message: string = '选择一张表格截图或照片开始';

  private picker = new photoAccessHelper.PhotoViewPicker();

  build() {
    // PC（2in1/平板）宽窗适配：内容列最大 760vp、水平居中；手机上仍占满全宽
    Column() {
      Column({ space: 12 }) {
        Text('Snap2Excel')
          .fontSize(24)
          .fontWeight(FontWeight.Bold)
          .alignSelf(ItemAlign.Start)
        Text('离线表格识别 · 转Excel / Word / PDF')
          .fontSize(13)
          .fontColor('#888888')
          .alignSelf(ItemAlign.Start)

        // 图片预览区
        Column() {
          if (this.imagePath !== '') {
            Image(this.imagePath.startsWith('file://') ? this.imagePath : `file://${this.imagePath}`)
              .objectFit(ImageFit.Contain)
              .width('100%')
              .height(200)
          } else {
            Text('尚未选择图片')
              .fontColor('#999999')
              .fontSize(14)
          }
        }
        .width('100%')
        .height(220)
        .backgroundColor('#F5F5F5')
        .borderRadius(12)
        .justifyContent(FlexAlign.Center)

        Row({ space: 12 }) {
          Button('选择图片')
            .layoutWeight(1)
            .onClick(() => this.pickImage())
          Button(this.running ? '识别中…' : '开始识别')
            .layoutWeight(1)
            .enabled(this.imagePath !== '' && !this.running)
            .onClick(() => this.runRecognize())
        }
        .width('100%')

        Button(this.running ? '自测中…' : '内置测试图识别（真机自测）')
          .width('100%')
          .backgroundColor('#4A90D9')
          .enabled(!this.running)
          .onClick(() => this.runBuiltinTest())

        Text(this.message)
          .fontSize(13)
          .fontColor('#666666')
          .alignSelf(ItemAlign.Start)

        // 结果表格预览 + 导出
        if (this.result !== null) {
          Scroll() {
            Column({ space: 4 }) {
              ForEach(this.result.rows, (row: string[], rowIndex: number) => {
                Row() {
                  ForEach(row, (cell: string, colIndex: number) => {
                    Text(cell === '' ? ' ' : cell)
                      .fontSize(12)
                      .padding(6)
                      .border({ width: 0.5, color: '#DDDDDD' })
                      .constraintSize({ maxWidth: 120 })
                      .backgroundColor(rowIndex === 0 ? '#EFF3FF' : Color.White)
                  }, (cell: string, cIdx: number) => `${rowIndex}-${cIdx}-${cell}`)
                }
                .alignItems(VerticalAlign.Center)
              }, (row: string[], rIdx: number) => `row-${rIdx}`)
            }
          }
          .scrollable(ScrollDirection.Horizontal)
          .width('100%')
          .layoutWeight(1)
          .borderRadius(12)
          .backgroundColor(Color.White)

          Row({ space: 8 }) {
            Button('导出 XLSX')
              .layoutWeight(1)
              .backgroundColor('#3CAF3C')
              .onClick(() => this.exportAs('xlsx', 'XLSX 表格'))
            Button('导出 Word')
              .layoutWeight(1)
              .backgroundColor('#4A90D9')
              .onClick(() => this.exportAs('docx', 'Word 文档'))
            Button('导出 PDF')
              .layoutWeight(1)
              .backgroundColor('#D9534F')
              .onClick(() => this.exportAs('pdf', 'PDF 文档'))
          }
          .width('100%')
        }
      }
      .constraintSize({ maxWidth: 760 })
      .width('100%')
      .height('100%')
      .padding(16)
    }
    .width('100%')
    .height('100%')
    .backgroundColor('#FAFAFA')
    .alignItems(HorizontalAlign.Center)
  }

  private async runBuiltinTest(): Promise<void> {
    this.running = true;
    this.message = '内置测试图识别中…（首次需复制模型+初始化，约几秒）';
    try {
      const ctx = getContext(this) as common.UIAbilityContext;
      const path: string = await OcrService.builtinTestImagePath(ctx);
      this.imagePath = `file://${path}`;
      const res: TableResult = await OcrService.recognize(path, ctx);
      this.result = res;
      this.message = `完成：${res.rowCount} 行 × ${res.colCount} 列，耗时 ${res.costMs} ms（引擎：${res.engine}）`;
    } catch (err) {
      // native reject 的是字符串（非 Error 对象），统一转成可读文本
      const msg: string = typeof err === 'string' ? err
        : err instanceof Error ? err.message
        : (err && typeof (err as ESObject).message === 'string') ? (err as ESObject).message as string
        : String(err);
      this.message = `自测失败：${msg}`;
    } finally {
      this.running = false;
    }
  }

  private pickImage(): void {
    this.picker.select(new photoAccessHelper.PhotoSelectOptions()).then((res: photoAccessHelper.PhotoSelectResult) => {
      if (res.photoUris.length > 0) {
        // photoUris 形如 file://media/Photo/...，可直接传给 native 解码
        this.imagePath = res.photoUris[0];
        this.result = null;
        this.message = '已选择图片，点击“开始识别”';
      }
    }).catch((err: Error) => {
      this.message = `选择图片失败：${err.message}`;
    });
  }

  private runRecognize(): void {
    this.running = true;
    this.message = '识别中…（首次需初始化模型，约 1~2 秒）';
    OcrService.recognize(this.imagePath, getContext(this) as common.UIAbilityContext)
      .then((res: TableResult) => {
        this.result = res;
        this.message = `完成：${res.rowCount} 行 × ${res.colCount} 列，耗时 ${res.costMs} ms（引擎：${res.engine}）`;
      })
      .catch((err: Error) => {
        this.message = `识别失败：${err.message}`;
      })
      .finally(() => {
        this.running = false;
      });
  }

  /** 导出（P5）：native 生成文件 → DocumentViewPicker 让用户选择保存位置。 */
  private exportAs(format: string, label: string): void {
    if (this.imagePath === '' || this.running) return;
    this.running = true;
    this.message = `正在生成 ${label}…（含重新识别，约 1~2 秒）`;
    const ctx = getContext(this) as common.UIAbilityContext;
    OcrService.exportFile(this.imagePath, format, ctx)
      .then((tmpPath: string) => {
        hilog.info(0x0000, TAG, 'export generated: %{public}s', tmpPath);
        // 弹出系统"保存文档"面板，由用户选择保存位置与文件名
        const docPicker = new DocumentViewPicker();
        const opts = new DocumentSaveOptions();
        opts.newFileNames = [`snap2excel_${Date.now()}.${format}`];
        return docPicker.save(opts).then((uris: string[]) => {
          if (!uris || uris.length === 0) {
            this.message = `${label} 已生成（未选择保存位置）：${tmpPath}`;
            return;
          }
          const file = fileIo.openSync(uris[0], fileIo.OpenMode.READ_WRITE | fileIo.OpenMode.TRUNC);
          fileIo.copyFileSync(tmpPath, file.fd);
          fileIo.closeSync(file.fd);
          this.message = `${label} 已保存成功 ✓`;
          hilog.info(0x0000, TAG, 'export saved: %{public}s', uris[0]);
        });
      })
      .catch((err: Error) => {
        const msg: string = typeof err === 'string' ? err
          : err instanceof Error ? err.message
          : (err && typeof (err as ESObject).message === 'string') ? (err as ESObject).message as string
          : String(err);
        this.message = `${label} 导出失败：${msg}`;
        hilog.error(0x0000, TAG, 'export failed: %{public}s', msg);
      })
      .finally(() => {
        this.running = false;
      });
  }
}
