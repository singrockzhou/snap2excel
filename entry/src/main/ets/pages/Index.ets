import { photoAccessHelper } from '@kit.MediaLibraryKit';
import { common } from '@kit.AbilityKit';
import { fileIo, picker } from '@kit.CoreFileKit';
import { hilog } from '@kit.PerformanceAnalysisKit';
import { OcrService } from '../services/OcrService';
import { TableResult } from '../viewmodel/TableResult';
import { MembershipService, MemberState, PurchaseOutcome, PRICE_EARLY, PRICE_STD } from '../services/MembershipService';

const TAG: string = 'Snap2Excel';

@Entry
@Component
struct Index {
  @State imageUris: string[] = [];  // 多选（>1 张可导出合并 PDF，免费）
  @State imagePath: string = '';    // 预览与单图导出用（第一张）
  @State result: TableResult | null = null;
  @State running: boolean = false;
  @State message: string = '选择一张或多张表格截图开始';
  @State isWide: boolean = false;   // PC 宽窗双栏布局

  // 会员（一次性买断，非订阅）：仅“导出 Excel”为会员功能
  @State isMember: boolean = false;
  @State earlyBird: boolean = MembershipService.isEarlyBird();
  @State showPaywall: boolean = false;
  @State purchasing: boolean = false;
  @State payNotice: string = '';
  @State payError: boolean = false;
  @State payReason: string = '';
  // 从“导出 Excel”触发的付费墙：购买成功后自动继续导出（非渲染状态）
  private pendingXlsx: boolean = false;

  private picker = new photoAccessHelper.PhotoViewPicker();

  aboutToAppear(): void {
    // 清理上次运行遗留在 cacheDir 的导出临时文件
    this.cleanExportTmp();
    // 读取本地会员状态
    const ctx = getContext(this) as common.UIAbilityContext;
    MembershipService.load(ctx).then((st: MemberState) => {
      this.isMember = st.isMember;
      this.earlyBird = st.earlyBird;
    });
  }

  /** 删除 cacheDir 下的导出临时文件。name 缺省清理全部产物。 */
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
    Stack() {
      Column() {
        if (this.isWide) {
          // PC（2in1）宽窗双栏：左操作流、右结果与导出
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

      if (this.showPaywall) {
        this.PaywallOverlay()
      }
    }
    .width('100%')
    .height('100%')
  }

  @Builder
  LeftPanel() {
    Row() {
      Column({ space: 2 }) {
        Text('截图识表')
          .fontSize(24)
          .fontWeight(FontWeight.Bold)
        Text(this.imageUris.length > 1
          ? '离线表格识别 · 识别与 Word / PDF 导出免费（多图可合并 PDF）'
          : '离线表格识别 · 识别与 Word / PDF 导出免费')
          .fontSize(13)
          .fontColor('#888888')
        Text(this.isMember
          ? '已买断 · Excel（.xlsx）导出已解锁'
          : 'Excel（.xlsx）导出为永久会员功能（一次买断）')
          .fontSize(12)
          .fontColor(this.isMember ? '#2E7D32' : '#B8860B')
        Text('v0.7.1 · 截图识表 · 免费识别 + 会员买断导出 Excel')
          .fontSize(11)
          .fontColor('#AAAAAA')
      }
      .alignItems(HorizontalAlign.Start)
      .layoutWeight(1)

      if (this.isMember) {
        Text('永久会员')
          .fontSize(12)
          .fontColor('#8A6D1D')
          .backgroundColor('#FFF4CC')
          .padding({ left: 10, right: 10, top: 6, bottom: 6 })
          .borderRadius(14)
      } else {
        Button(`开通会员 ¥${MembershipService.currentPrice()}`)
          .fontSize(13)
          .height(34)
          .backgroundColor('#1F1F1F')
          .onClick(() => this.openPaywall(false))
      }
    }
    .width('100%')
    .alignItems(VerticalAlign.Top)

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

    Text(this.message)
      .fontSize(13)
      .fontColor('#666666')
  }

  @Builder
  RightPanel() {
    if (this.result !== null) {
      if (this.result.isDoc === true) {
        // 文档模式：段落预览——标题居中加粗、节标题加粗、列表缩进、正文平铺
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

      // 导出 Excel：会员功能（未开通点击弹付费墙）
      Button(this.isMember ? '导出 Excel（.xlsx）' : '导出 Excel（.xlsx）· 会员')
        .width('100%')
        .backgroundColor(this.isMember ? '#3CAF3C' : '#8FAF8F')
        .onClick(() => this.onTapXlsx())

      // 导出 Word / PDF：免费
      Row({ space: 8 }) {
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

      if (!this.isMember) {
        Text('提示：识别、Word 与 PDF 导出免费；导出 Excel 需开通永久会员（一次买断，非订阅）')
          .fontSize(11)
          .fontColor('#999999')
          .width('100%')
      }
    }
  }

  /** 付费墙（一次性买断会员：早鸟价 ¥18 / 正常价 ¥28） */
  @Builder
  PaywallOverlay() {
    Column() {
      Blank()
        .width('100%')
        .layoutWeight(1)
        .onClick(() => {
          if (!this.purchasing) {
            this.closePaywall();
          }
        })

      Column({ space: 14 }) {
        Row() {
          Text('开通永久会员')
            .fontSize(20)
            .fontWeight(FontWeight.Bold)
          Blank()
          Text('关闭')
            .fontSize(14)
            .fontColor('#888888')
            .padding(4)
            .onClick(() => {
              if (!this.purchasing) {
                this.closePaywall();
              }
            })
        }
        .width('100%')
        .alignItems(VerticalAlign.Center)

        Text('一次买断 · 永久有效 · 非订阅，不会自动续费')
          .fontSize(13)
          .fontColor('#666666')
          .width('100%')

        if (this.payReason !== '') {
          Text(this.payReason)
            .fontSize(12)
            .fontColor('#B8860B')
            .width('100%')
            .padding({ left: 10, right: 10, top: 8, bottom: 8 })
            .backgroundColor('#FFF8E1')
            .borderRadius(8)
        }

        // 价格区：同时展示早鸟价 ¥18 与正常价 ¥28，主价按当前档位
        Column({ space: 8 }) {
          Row({ space: 8 }) {
            Text(this.earlyBird ? '早鸟价' : '正常价')
              .fontSize(12)
              .fontColor('#FFFFFF')
              .backgroundColor(this.earlyBird ? '#D9534F' : '#1F1F1F')
              .padding({ left: 8, right: 8, top: 3, bottom: 3 })
              .borderRadius(4)
            Text(`¥${MembershipService.currentPrice()}`)
              .fontSize(36)
              .fontWeight(FontWeight.Bold)
              .fontColor('#D9534F')
            Text('一次性买断')
              .fontSize(13)
              .fontColor('#888888')
          }
          .alignItems(VerticalAlign.Bottom)

          if (this.earlyBird) {
            Row({ space: 8 }) {
              Text(`正常价 ¥${PRICE_STD}`)
                .fontSize(13)
                .fontColor('#999999')
                .decoration({ type: TextDecorationType.LineThrough, color: '#999999' })
              Text('当前处于早鸟优惠期，按早鸟价购买')
                .fontSize(12)
                .fontColor('#B8860B')
            }
          } else {
            Row({ space: 8 }) {
              Text(`早鸟价 ¥${PRICE_EARLY}`)
                .fontSize(13)
                .fontColor('#999999')
                .decoration({ type: TextDecorationType.LineThrough, color: '#999999' })
              Text('早鸟优惠已结束，按正常价售卖')
                .fontSize(12)
                .fontColor('#888888')
            }
          }
        }
        .width('100%')
        .alignItems(HorizontalAlign.Start)
        .padding(14)
        .backgroundColor('#FAFAFA')
        .borderRadius(12)

        // 权益说明
        Column({ space: 6 }) {
          Text('· 解锁 Excel（.xlsx）导出，保留合并单元格与样式')
            .fontSize(13)
            .fontColor('#333333')
          Text('· 图片 / 截图识别、Word 与 PDF（含合并 PDF）导出继续免费')
            .fontSize(13)
            .fontColor('#333333')
          Text('· 一次付费，永久有效，无需续费，不存在自动扣费')
            .fontSize(13)
            .fontColor('#333333')
        }
        .width('100%')
        .alignItems(HorizontalAlign.Start)
        .padding(12)
        .backgroundColor('#F5F7FA')
        .borderRadius(10)

        if (this.payNotice !== '') {
          Text(this.payNotice)
            .fontSize(13)
            .fontColor(this.payError ? '#D9534F' : '#2E7D32')
            .width('100%')
        }

        Button(this.purchasing ? '正在拉起支付…' : `立即开通 ¥${MembershipService.currentPrice()}`)
          .width('100%')
          .height(46)
          .fontSize(16)
          .backgroundColor('#1F1F1F')
          .enabled(!this.purchasing)
          .onClick(() => this.onBuy())

        Button(this.purchasing ? '请稍候…' : '恢复购买')
          .width('100%')
          .height(40)
          .fontSize(14)
          .fontColor('#4A90D9')
          .backgroundColor(Color.Transparent)
          .enabled(!this.purchasing)
          .onClick(() => this.onRestore())

        Text('通过华为应用市场（IAP）完成支付，实际价格以支付页为准；更换设备或重新安装后可点“恢复购买”找回权益。')
          .fontSize(11)
          .fontColor('#999999')
          .width('100%')
      }
      .width('100%')
      .constraintSize({ maxWidth: 560 })
      .backgroundColor(Color.White)
      .borderRadius(16)
      .padding({ left: 20, right: 20, top: 18, bottom: 22 })
      .margin({ bottom: 12 })
    }
    .width('100%')
    .height('100%')
    .backgroundColor('rgba(0, 0, 0, 0.45)')
    .justifyContent(FlexAlign.End)
    .alignItems(HorizontalAlign.Center)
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

  /** 打开付费墙（fromXlsx=true 表示由“导出 Excel”触发，购买成功后自动续接导出） */
  private openPaywall(fromXlsx: boolean): void {
    this.pendingXlsx = fromXlsx;
    this.payNotice = '';
    this.payError = false;
    this.purchasing = false;
    this.payReason = fromXlsx ? '导出 Excel（.xlsx）为会员功能，开通后立即解锁并继续导出' : '';
    this.showPaywall = true;
  }

  private closePaywall(): void {
    this.showPaywall = false;
    this.purchasing = false;
    this.payNotice = '';
    this.pendingXlsx = false;
  }

  /** 点击“导出 Excel”：会员直接导出，非会员弹付费墙 */
  private onTapXlsx(): void {
    if (this.imagePath === '' || this.running) return;
    if (this.isMember) {
      this.exportAs('xlsx', 'Excel 表格');
      return;
    }
    this.message = '导出 Excel 为会员功能，开通永久会员后即可导出';
    this.openPaywall(true);
  }

  /** 购买永久会员 */
  private onBuy(): void {
    if (this.purchasing) return;
    this.purchasing = true;
    this.payNotice = '正在拉起华为应用市场支付…';
    this.payError = false;
    const ctx = getContext(this) as common.UIAbilityContext;
    MembershipService.purchase(ctx, MembershipService.currentProductId())
      .then((out: PurchaseOutcome) => {
        this.purchasing = false;
        if (out.ok) {
          this.applyMember(out.message);
        } else {
          this.payNotice = out.message;
          this.payError = true;
        }
      })
      .catch((err: Error) => {
        this.purchasing = false;
        this.payNotice = `支付失败：${err.message}`;
        this.payError = true;
      });
  }

  /** 恢复购买 */
  private onRestore(): void {
    if (this.purchasing) return;
    this.purchasing = true;
    this.payNotice = '正在查询已购买的会员记录…';
    this.payError = false;
    const ctx = getContext(this) as common.UIAbilityContext;
    MembershipService.restore(ctx)
      .then((out: PurchaseOutcome) => {
        this.purchasing = false;
        if (out.ok) {
          this.applyMember(out.message);
        } else {
          this.payNotice = out.message;
          this.payError = true;
        }
      })
      .catch((err: Error) => {
        this.purchasing = false;
        this.payNotice = `恢复购买失败：${err.message}`;
        this.payError = true;
      });
  }

  /** 会员权益生效：更新状态、关闭付费墙；若由导出 Excel 触发则自动继续导出 */
  private applyMember(msg: string): void {
    this.isMember = true;
    this.showPaywall = false;
    this.payNotice = '';
    this.purchasing = false;
    const continueXlsx: boolean = this.pendingXlsx;
    this.pendingXlsx = false;
    this.message = `${msg} ✓`;
    if (continueXlsx && this.imagePath !== '') {
      this.exportAs('xlsx', 'Excel 表格');
    }
  }

  /** 多选图片：maxSelectNumber=9；>1 张时可逐张识别并导出合并 PDF。 */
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

  /** native 生成文件后弹出系统"保存文档"面板另存。 */
  private saveViaPicker(tmpPath: string, format: string, label: string): Promise<void> {
    const docPicker = new picker.DocumentViewPicker();
    const opts = new picker.DocumentSaveOptions();
    opts.newFileNames = [`snap2excel_${Date.now()}.${format}`];
    return docPicker.save(opts).then((uris: string[]) => {
      const tmpName: string = tmpPath.substring(tmpPath.lastIndexOf('/') + 1);
      if (!uris || uris.length === 0) {
        // 取消保存 → 删除临时文件，不留垃圾
        this.cleanExportTmp(tmpName);
        this.message = `${label} 已取消保存，临时文件已清理`;
        return;
      }
      const file = fileIo.openSync(uris[0], fileIo.OpenMode.READ_WRITE | fileIo.OpenMode.TRUNC);
      fileIo.copyFileSync(tmpPath, file.fd);
      fileIo.closeSync(file.fd);
      // 保存成功同样清理临时文件
      this.cleanExportTmp(tmpName);
      this.message = `${label} 已保存成功 ✓`;
      hilog.info(0x0000, TAG, 'export saved: %{public}s', uris[0]);
    });
  }

  /** 导出单图：结果命中 native 缓存即时生成，未命中约 1~2 秒。 */
  private exportAs(format: string, label: string): void {
    if (this.imagePath === '' || this.running) return;
    // 付费校验：导出 Excel 仅限会员（未开通时弹付费墙）
    if (format === 'xlsx' && !this.isMember) {
      this.message = '导出 Excel 为会员功能，开通永久会员后即可导出';
      this.openPaywall(true);
      return;
    }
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

  /** 多图合并导出为一个 PDF：每张图一页（免费）。 */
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
