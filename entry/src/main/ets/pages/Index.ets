import { photoAccessHelper } from '@kit.MediaLibraryKit';
import { common } from '@kit.AbilityKit';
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
    Column({ space: 12 }) {
      Text('Snap2Excel')
        .fontSize(24)
        .fontWeight(FontWeight.Bold)
        .alignSelf(ItemAlign.Start)
      Text('离线表格识别 · 转Excel')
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

      // 结果表格预览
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

        Button('导出 XLSX（待接入）')
          .width('100%')
          .backgroundColor('#E8A33D')
          .onClick(() => {
            // TODO: 接入 native xlsx 导出（libxlsxwriter）+ 系统分享
            this.message = 'xlsx 导出将在 native 层接入后开放';
          })
      }
    }
    .padding(16)
    .width('100%')
    .height('100%')
    .backgroundColor('#FAFAFA')
    .alignItems(HorizontalAlign.Start)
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
}
