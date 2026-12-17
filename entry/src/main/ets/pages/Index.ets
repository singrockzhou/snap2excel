import { photoAccessHelper } from '@kit.MediaLibraryKit';
import { common } from '@kit.AbilityKit';
import { fileIo, picker } from '@kit.CoreFileKit';
import { hilog } from '@kit.PerformanceAnalysisKit';
import { OcrService } from '../services/OcrService';
import { TableResult } from '../viewmodel/TableResult';

const TAG: string = 'Snap2Excel';

@Entry
@Component
struct Index {
  @State imageUris: string[] = [];  // 多选（清单7：>1 张可导出合并 PDF）
  @State imagePath: string = '';    // 预览与单图导出用（第一张）
  @State result: TableResult | null = null;
  @State running: boolean = false;
  @State message: string = '选择一张或多张表格截图开始';
  @State isWide: boolean = false;   // PC 宽窗双栏布局（清单5）

  private picker = new photoAccessHelper.PhotoViewPicker();

  aboutToAppear(): void {
    // 清单9：清理上次运行遗留在 cacheDir 的导出临时文件
    this.cleanExportTmp();
  }

  /** 删除 cacheDir 下的导出临时文件（清单9）。name 缺省清理全部产物。 */
  private cleanExportTmp(name?: string): void {
    const ctx = getContext(this) as common.UIAbilityContext;
    const names: string[] = name !== undefined ? [name]
      : ['table_export.xlsx', 'table_export.docx', 'table_export.pdf', 'table_export_multi.pdf'];
    for (const n of names) {
      try {
        fileIo.unlinkSync(`${ctx.cacheDir}/${n}`);
      } catch (e) {
        // 不存在则忽略
      }
    }
  }

  build() {
    Column() {
      if (this.isWide) {
        // PC（2in1）宽窗双栏（清单5）：左操作流、右结果与导出
        Row({ space: 24 }) {
          Column({ space: 12 }) {
            this.LeftPanel()
          }
          .layoutWeight(1)
          .height('100%')
          .alignItems(HorizontalAlign.Start)

          Column({ space: 12 }) {
            this.RightPanel()
          }
          .layoutWeight(1)
          .height('100%')
          .alignItems(HorizontalAlign.Start)
        }
        .width('100%')
        .height('100%')
        .alignItems(VerticalAlign.Top)
      } else {
        Column({ space: 12 }) {
          this.LeftPanel()
          this.RightPanel()
        }
        .constraintSize({ maxWidth: 760 })
        .width('100%')
        .height('100%')
      }
    }
    .width('100%')
    .height('100%')
    .backgroundColor('#FAFAFA')
    .alignItems(HorizontalAlign.Center)
    .padding(16)
    .onAreaChange((_old: Area, now: Area) => {
      const w: number = typeof now.width === 'number' ? now.width : Number(now.width);
      this.isWide = w > 700;
    })
  }

  @Builder
  LeftPanel() {
    Text('Snap2Excel')
      .fontSize(24)
      .fontWeight(FontWeight.Bold)
    Text(this.imageUris.length > 1
      ? '离线表格识别 · 转Excel / Word / PDF（已选 2 张以上可合并导出 PDF）'
      : '离线表格识别 · 转Excel / Word / PDF')
      .fontSize(13)
      .fontColor('#888888')
    Text('v0.6.6 · P8.1 高框拆分+数值放大投票')
      .fontSize(11)
      .fontColor('#AAAAAA')

    // 图片预览区
    Column() {
      if (this.imagePath !== '') {
        Image(this.imagePath.startsWith('file://') ? this.imagePath : `file://${this.imagePath}`)
          .objectFit(ImageFit.Contain)
          .width('100%')
          .height(200)
        if (this.imageUris.length > 1) {
          Text(`共 ${this.imageUris.length} 张（预览第 1 张）`)
            .fontSize(12)
            .fontColor('#888888')
        }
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

    Button(this.running ? '自测中…' : '内置文档自测（P6 文档模式）')
      .width('100%')
      .backgroundColor('#5AA86B')
      .enabled(!this.running)
      .onClick(() => this.runBuiltinDocTest())

    Text(this.message)
      .fontSize(13)
      .fontColor('#666666')
  }

  @Builder
  RightPanel() {
    if (this.result !== null) {
      if (this.result.isDoc === true) {
        // 文档模式（P6）：段落预览——标题居中加粗、节标题加粗、列表缩进、正文平铺
        Scroll() {
          Column({ space: 8 }) {
            ForEach(this.result.paragraphs ?? [], (para: string, idx: number) => {
              Text(para)
                .fontSize(this.docFontSize(idx))
                .fontWeight(this.result?.paragraphTypes?.[idx] === 1 ||
                  this.result?.paragraphTypes?.[idx] === 3 ? FontWeight.Bold : FontWeight.Normal)
                .textAlign(this.docAlign(idx))
                .width('100%')
                .padding({ left: this.result?.paragraphTypes?.[idx] === 4 ? 16 : 8, right: 8 })
            }, (para: string, idx: number) => `para-${idx}-${para}`)
          }
          .width('100%')
        }
        .scrollable(ScrollDirection.Vertical)
        .width('100%')
        .layoutWeight(1)
        .borderRadius(12)
        .backgroundColor(Color.White)
        .padding(8)
      } else {
        // 表格模式：网格预览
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
      }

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

      if (this.imageUris.length > 1) {
        Button(`导出合并 PDF（${this.imageUris.length} 张）`)
          .width('100%')
          .backgroundColor('#8E5BD9')
          .enabled(!this.running)
          .onClick(() => this.exportMulti())
      }
    }
  }

  /** 文档模式段落字号（与 DOC 类型映射：1标题 2副标题 3节标题 4列表 0正文）。 */
  private docFontSize(idx: number): number {
    const t: number = this.result?.paragraphTypes?.[idx] ?? 0;
    if (t === 1) return 18;
    if (t === 2) return 14;
    if (t === 3) return 15;
    return 13;
  }

  private docAlign(idx: number): TextAlign {
    const t: number = this.result?.paragraphTypes?.[idx] ?? 0;
    return t === 1 || t === 2 ? TextAlign.Center : TextAlign.Start;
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
      this.message = res.isDoc === true
        ? `完成：文档模式 ${res.paragraphs?.length ?? 0} 段，耗时 ${res.costMs} ms（引擎：${res.engine}）`
        : `完成：${res.rowCount} 行 × ${res.colCount} 列，耗时 ${res.costMs} ms（引擎：${res.engine}）`;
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

  /** 文档模式真机自测（P6）：内置非表格样张（人力资源规划书）验证分流+段落层级。 */
  private async runBuiltinDocTest(): Promise<void> {
    this.running = true;
    this.message = '内置文档样张识别中…';
    try {
      const ctx = getContext(this) as common.UIAbilityContext;
      const path: string = await OcrService.builtinDocTestImagePath(ctx);
      this.imagePath = `file://${path}`;
      const res: TableResult = await OcrService.recognize(path, ctx);
      this.result = res;
      this.message = res.isDoc === true
        ? `完成：文档模式 ${res.paragraphs?.length ?? 0} 段，耗时 ${res.costMs} ms（引擎：${res.engine}）`
        : `完成：${res.rowCount} 行 × ${res.colCount} 列，耗时 ${res.costMs} ms（引擎：${res.engine}）`;
    } catch (err) {
      const msg: string = typeof err === 'string' ? err
        : err instanceof Error ? err.message
        : (err && typeof (err as ESObject).message === 'string') ? (err as ESObject).message as string
        : String(err);
      this.message = `文档自测失败：${msg}`;
    } finally {
      this.running = false;
    }
  }

  /** 多选图片（清单7）：maxSelectNumber=9；>1 张时可逐张识别并导出合并 PDF。 */
  private pickImage(): void {
    const opts = new photoAccessHelper.PhotoSelectOptions();
    opts.MIMEType = photoAccessHelper.PhotoViewMIMETypes.IMAGE_TYPE;
    opts.maxSelectNumber = 9;
    this.picker.select(opts).then((res: photoAccessHelper.PhotoSelectResult) => {
      if (res.photoUris.length > 0) {
        // photoUris 形如 file://media/Photo/...，native 解码前由 OcrService 拷贝到沙箱
        this.imageUris = res.photoUris;
        this.imagePath = res.photoUris[0];
        this.result = null;
        this.message = res.photoUris.length > 1
          ? `已选择 ${res.photoUris.length} 张图片，点击"开始识别"（逐张识别）`
          : '已选择图片，点击"开始识别"';
      }
    }).catch((err: Error) => {
      this.message = `选择图片失败：${err.message}`;
    });
  }

  /** 逐张识别全部所选图片（结果进 native 缓存，导出零重复识别）。 */
  private runRecognize(): void {
    const uris: string[] = this.imageUris.length > 0
      ? this.imageUris
      : (this.imagePath !== '' ? [this.imagePath] : []);
    if (uris.length === 0 || this.running) return;
    this.running = true;
    const ctx = getContext(this) as common.UIAbilityContext;
    let idx = 0;
    const step = (): void => {
      this.message = uris.length > 1 ? `识别中（${idx + 1}/${uris.length}）…` : '识别中…（首次需初始化模型，约 1~2 秒）';
      OcrService.recognize(uris[idx], ctx)
        .then((res: TableResult) => {
          if (idx === 0) this.result = res; // 预览展示第一张
          idx++;
          if (idx < uris.length) {
            step();
          } else {
            const first: TableResult = this.result as TableResult;
            this.message = uris.length > 1
              ? `完成：已识别 ${uris.length} 张（预览为第 1 张：${first.isDoc === true
                ? `文档模式 ${first.paragraphs?.length ?? 0} 段`
                : `${first.rowCount} 行 × ${first.colCount} 列`}）`
              : first.isDoc === true
                ? `完成：文档模式 ${first.paragraphs?.length ?? 0} 段，耗时 ${first.costMs} ms（引擎：${first.engine}）`
                : `完成：${first.rowCount} 行 × ${first.colCount} 列，耗时 ${first.costMs} ms（引擎：${first.engine}）`;
            this.running = false;
          }
        })
        .catch((err: Error) => {
          const msg: string = typeof err === 'string' ? err
            : err instanceof Error ? err.message
            : (err && typeof (err as ESObject).message === 'string') ? (err as ESObject).message as string
            : String(err);
          this.message = `识别失败（第 ${idx + 1} 张）：${msg}`;
          this.running = false;
        });
    };
    step();
  }

  /** native 生成文件后弹出系统"保存文档"面板另存（P5 流程）。 */
  private saveViaPicker(tmpPath: string, format: string, label: string): Promise<void> {
    const docPicker = new picker.DocumentViewPicker();
    const opts = new picker.DocumentSaveOptions();
    opts.newFileNames = [`snap2excel_${Date.now()}.${format}`];
    return docPicker.save(opts).then((uris: string[]) => {
      const tmpName: string = tmpPath.substring(tmpPath.lastIndexOf('/') + 1);
      if (!uris || uris.length === 0) {
        // 清单9：取消保存 → 删除临时文件，不留垃圾
        this.cleanExportTmp(tmpName);
        this.message = `${label} 已取消保存，临时文件已清理`;
        return;
      }
      const file = fileIo.openSync(uris[0], fileIo.OpenMode.READ_WRITE | fileIo.OpenMode.TRUNC);
      fileIo.copyFileSync(tmpPath, file.fd);
      fileIo.closeSync(file.fd);
      // 保存成功同样清理临时文件（清单9）
      this.cleanExportTmp(tmpName);
      this.message = `${label} 已保存成功 ✓`;
      hilog.info(0x0000, TAG, 'export saved: %{public}s', uris[0]);
    });
  }

  /** 导出单图（P5）：结果命中 native 缓存即时生成，未命中约 1~2 秒。 */
  private exportAs(format: string, label: string): void {
    if (this.imagePath === '' || this.running) return;
    this.running = true;
    this.message = `正在生成 ${label}…`;
    const ctx = getContext(this) as common.UIAbilityContext;
    OcrService.exportFile(this.imagePath, format, ctx)
      .then((tmpPath: string) => {
        hilog.info(0x0000, TAG, 'export generated: %{public}s', tmpPath);
        return this.saveViaPicker(tmpPath, format, label);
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

  /** 多图合并导出为一个 PDF（清单7）：每张图一页。 */
  private exportMulti(): void {
    if (this.imageUris.length < 2 || this.running) return;
    this.running = true;
    const label = `合并 PDF（${this.imageUris.length} 张）`;
    this.message = `正在生成 ${label}…`;
    const ctx = getContext(this) as common.UIAbilityContext;
    OcrService.exportMultiPdf(this.imageUris, ctx)
      .then((tmpPath: string) => {
        hilog.info(0x0000, TAG, 'multi export generated: %{public}s', tmpPath);
        return this.saveViaPicker(tmpPath, 'pdf', label);
      })
      .catch((err: Error) => {
        const msg: string = typeof err === 'string' ? err
          : err instanceof Error ? err.message
          : (err && typeof (err as ESObject).message === 'string') ? (err as ESObject).message as string
          : String(err);
        this.message = `${label} 导出失败：${msg}`;
        hilog.error(0x0000, TAG, 'multi export failed: %{public}s', msg);
      })
      .finally(() => {
        this.running = false;
      });
  }
}
