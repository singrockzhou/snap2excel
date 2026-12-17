import { photoAccessHelper } from '@kit.MediaLibraryKit';
import { common } from '@kit.AbilityKit';
import { fileIo, picker } from '@kit.CoreFileKit';
import { hilog } from '@kit.PerformanceAnalysisKit';
import { camera, cameraPicker } from '@kit.CameraKit';
import { OcrService, EnhanceInfo } from '../services/OcrService';
import { TableResult } from '../viewmodel/TableResult';
import { MembershipService, MemberState, PurchaseOutcome, PRICE_EARLY, PRICE_STD, EARLY_BIRD_END_TEXT } from '../services/MembershipService';

const TAG: string = 'Snap2Excel';
// 主题色
const COLOR_MAIN: string = '#0A59F7';      // 主蓝
const COLOR_MAIN_DIM: string = '#66A3F9';  // 主蓝禁用
const COLOR_BG: string = '#F1F3F6';        // 页面背景
const COLOR_CARD: string = '#FFFFFF';      // 卡片
const COLOR_TEXT: string = '#1F2329';      // 主文字
const COLOR_SUB: string = '#7A8290';       // 次文字
const COLOR_LINE: string = '#E4E7EC';      // 分隔线/描边
const BP_WIDE: number = 700;               // 双栏断点：≥700vp 开双栏（折叠展开/平板竖屏/PC 宽窗）
const BP_CONTENT_MAX: number = 1000;       // 超宽屏（PC 最大化~1040vp/平板横屏）内容限宽居中
const BP_COMPACT: number = 340;            // 极窄断点：竖折外屏（~260-320vp）；直板手机竖屏 360vp 不触发

@Entry
@Component
struct Index {
  @State imageUris: string[] = [];  // 多选（文档截图 >1 张可合并导出 PDF，免费）
  @State imagePath: string = '';    // 预览与单图导出用（可点缩略图切换）
  @State result: TableResult | null = null;
  @State running: boolean = false;
  @State message: string = '选择一张或多张表格截图开始';
  @State isWide: boolean = false;   // PC（2in1）宽窗双栏布局
  @State isCompact: boolean = false; // 极窄窗口（竖折外屏）compact 布局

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
      // 启动静默恢复：本地无权益时，后台查询华为账号下的会员订单并自动点亮（多端互通）
      if (!st.isMember) {
        MembershipService.silentRestore(ctx).then((ok: boolean) => {
          if (ok && !this.isMember) {
            this.isMember = true;
            this.message = '已自动恢复会员权益 ✓';
          }
        });
      }
    });
  }

  /** 删除 cacheDir 下的导出临时文件。name 缺省清理全部产物。 */
  private cleanExportTmp(name?: string): void {
    const ctx = getContext(this) as common.UIAbilityContext;
    const names: string[] = name !== undefined ? [name]
      : ['table_export.xlsx', 'table_export.docx', 'table_export.pdf', 'table_export_multi.pdf',
        'camera_raw.img', 'camera_enhanced.jpg'];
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
        this.Header()
        if (this.isWide) {
          // 宽窗双栏：左输入流、右结果与导出，各栏独立滚动
          Row({ space: 20 }) {
            Scroll() {
              Column() {
                this.InputCard()
              }
              .width('100%')
              .padding({ bottom: 20 })
            }
            .scrollable(ScrollDirection.Vertical)
            .scrollBar(BarState.Off)
            .layoutWeight(1)
            .height('100%')

            Scroll() {
              Column() {
                this.ResultCard()
              }
              .width('100%')
              .padding({ bottom: 20 })
            }
            .scrollable(ScrollDirection.Vertical)
            .scrollBar(BarState.Off)
            .layoutWeight(1)
            .height('100%')
          }
          .width('100%')
          .layoutWeight(1)
          .alignItems(VerticalAlign.Top)
          .padding({ top: 8 })
          .constraintSize({ maxWidth: BP_CONTENT_MAX })
        } else {
          Scroll() {
            Column({ space: 14 }) {
              this.InputCard()
              this.ResultCard()
            }
            .width('100%')
          }
          .scrollable(ScrollDirection.Vertical)
          .scrollBar(BarState.Off)
          .constraintSize({ maxWidth: 760 })
          .layoutWeight(1)
          .width('100%')
        }
        Text('v1.7.5 · 截图识表 · 免费识别 + 会员买断导出 Excel')
          .fontSize(11)
          .fontColor('#A9AFB8')
          .width('100%')
          .textAlign(TextAlign.Center)
          .padding({ top: 8 })
          .constraintSize({ maxWidth: BP_CONTENT_MAX })
      }
      .width('100%')
      .height('100%')
      .backgroundColor(COLOR_BG)
      .padding({ left: this.isCompact ? 10 : 16, right: this.isCompact ? 10 : 16, top: 12, bottom: 10 })
      .onAreaChange((_old: Area, now: Area) => {
        const w: number = typeof now.width === 'number' ? now.width : Number(now.width);
        this.isWide = w > BP_WIDE;
        this.isCompact = w < BP_COMPACT;
      })

      if (this.showPaywall) {
        this.PaywallOverlay()
      }
    }
    .width('100%')
    .height('100%')
  }

  /** 页头：标题 + 副标题一行 + 会员入口 */
  @Builder
  Header() {
    Row({ space: 12 }) {
      Column({ space: 3 }) {
        Text('截图识表')
          .fontSize(this.isWide ? 28 : (this.isCompact ? 20 : 26))
          .fontWeight(FontWeight.Bold)
          .fontColor(COLOR_TEXT)
        Text('离线识别表格截图')
          .fontSize(13)
          .fontColor(COLOR_SUB)
        Text('一键转 Excel / Word / PDF')
          .fontSize(13)
          .fontColor(COLOR_SUB)
      }
      .alignItems(HorizontalAlign.Start)
      .layoutWeight(1)

      if (this.isMember) {
        Row({ space: 4 }) {
          Text('✓')
            .fontSize(12)
            .fontColor('#8A6D1D')
          Text('永久会员')
            .fontSize(13)
            .fontWeight(FontWeight.Medium)
            .fontColor('#8A6D1D')
        }
        .backgroundColor('#FFF4CC')
        .padding({ left: 12, right: 12, top: 7, bottom: 7 })
        .borderRadius(18)
      } else {
        Button(this.isCompact ? `开通 ¥${MembershipService.currentPrice()}` : `开通会员 ¥${MembershipService.currentPrice()}`)
          .fontSize(this.isCompact ? 12 : 13)
          .fontWeight(FontWeight.Medium)
          .height(this.isCompact ? 30 : 34)
          .backgroundColor('#1F1F1F')
          .onClick(() => this.openPaywall(false))
      }
    }
    .width('100%')
    .alignItems(VerticalAlign.Center)
    .padding({ top: 4, bottom: this.isWide ? 10 : 4 })
    .constraintSize({ maxWidth: BP_CONTENT_MAX })
  }

  /** 小标签 */
  @Builder
  Chip(txt: string, highlight: boolean) {
    Text(txt)
      .fontSize(11)
      .fontColor(highlight ? '#8A6D1D' : '#5B8A5E')
      .backgroundColor(highlight ? '#FFF4CC' : '#EAF4EB')
      .padding({ left: 9, right: 9, top: 4, bottom: 4 })
      .borderRadius(10)
  }

  /** 输入卡：空态引导 / 图片预览 + 多图缩略条 + 状态行 + 操作按钮 */
  @Builder
  InputCard() {
    Column({ space: 14 }) {
      if (this.imagePath === '') {
        // 空态：点击整卡选图
        Column({ space: 10 }) {
          Text('＋')
            .fontSize(this.isWide ? 48 : (this.isCompact ? 34 : 42))
            .fontWeight(FontWeight.Lighter)
            .fontColor(COLOR_MAIN)
          Text('点击选择表格截图')
            .fontSize(this.isWide ? 18 : (this.isCompact ? 15 : 17))
            .fontWeight(FontWeight.Medium)
            .fontColor(COLOR_TEXT)
          Text('支持拍照 / 截图 / 多选（最多 9 张）')
            .fontSize(this.isWide ? 13 : 12)
            .fontColor(COLOR_SUB)
          Text('拍照自动矫正去阴影 · 文档截图多图可合并导出 PDF')
            .fontSize(this.isWide ? 13 : 12)
            .fontColor(COLOR_SUB)
        }
        .width('100%')
        .padding({ top: this.isWide ? 64 : (this.isCompact ? 24 : 40), bottom: this.isWide ? 64 : (this.isCompact ? 24 : 40) })
        .justifyContent(FlexAlign.Center)
        .border({ width: 1.5, color: '#C6CDD8', style: BorderStyle.Dashed })
        .borderRadius(16)
        .backgroundColor('#FBFCFE')
        .onClick(() => this.pickImage())
      } else {
        Image(this.imagePath.startsWith('file://') ? this.imagePath : `file://${this.imagePath}`)
          .objectFit(ImageFit.Contain)
          .width('100%')
          .constraintSize({ maxHeight: this.isCompact ? 220 : (this.isWide ? 420 : 360) })
          .borderRadius(12)
          .backgroundColor('#F7F8FA')
        if (this.imageUris.length > 1) {
          Scroll() {
            Row({ space: 8 }) {
              ForEach(this.imageUris, (uri: string, idx: number) => {
                Image(uri.startsWith('file://') ? uri : `file://${uri}`)
                  .objectFit(ImageFit.Cover)
                  .width(54)
                  .height(54)
                  .borderRadius(8)
                  .border(this.imagePath === uri
                    ? { width: 2, color: COLOR_MAIN }
                    : { width: 1, color: COLOR_LINE })
                  .onClick(() => {
                    this.imagePath = uri;
                    this.message = `预览第 ${idx + 1} 张（单图导出以当前预览为准）`;
                  })
              }, (uri: string, idx: number) => `thumb-${idx}`)
            }
            .padding({ top: 2, bottom: 2 })
          }
          .scrollable(ScrollDirection.Horizontal)
          .scrollBar(BarState.Off)
          .width('100%')
          Text(`共 ${this.imageUris.length} 张，识别后可逐张导出；文档截图可合并 PDF`)
            .fontSize(11)
            .fontColor(COLOR_SUB)
            .width('100%')
        }
      }

      if (this.isCompact) {
        // 极窄（竖折外屏）：chips 纵排，防横向溢出
        Column({ space: 6 }) {
          this.Chip('识别免费', false)
          this.Chip('Word / PDF 导出免费', false)
          this.Chip('Excel 导出 · 会员', true)
        }
        .width('100%')
        .alignItems(HorizontalAlign.Start)
      } else {
        Row({ space: 8 }) {
          this.Chip('识别免费', false)
          this.Chip('Word / PDF 导出免费', false)
          this.Chip('Excel 导出 · 会员', true)
        }
        .width('100%')
      }

      Row({ space: 8 }) {
        if (this.running) {
          LoadingProgress()
            .width(18)
            .height(18)
            .color(COLOR_MAIN)
        }
        Text(this.message)
          .fontSize(12)
          .fontColor(COLOR_SUB)
          .layoutWeight(1)
      }
      .width('100%')

      if (this.isCompact) {
        // 极窄（竖折外屏）：主按钮独占整行
        Row({ space: 8 }) {
          Button('拍照')
            .layoutWeight(1)
            .height(42)
            .fontSize(14)
            .fontColor(COLOR_TEXT)
            .backgroundColor(Color.White)
            .border({ width: 1, color: '#D5D9E0' })
            .onClick(() => this.pickCamera())
          Button('选图')
            .layoutWeight(1)
            .height(42)
            .fontSize(14)
            .fontColor(COLOR_TEXT)
            .backgroundColor(Color.White)
            .border({ width: 1, color: '#D5D9E0' })
            .onClick(() => this.pickImage())
        }
        .width('100%')

        Button(this.running ? '识别中…' : '开始识别')
          .width('100%')
          .height(42)
          .fontSize(14)
          .fontWeight(FontWeight.Medium)
          .fontColor(Color.White)
          .backgroundColor(this.imagePath !== '' && !this.running ? COLOR_MAIN : COLOR_MAIN_DIM)
          .enabled(this.imagePath !== '' && !this.running)
          .onClick(() => this.runRecognize())
      } else {
        Row({ space: 8 }) {
          Button('拍照')
            .layoutWeight(1)
            .height(44)
            .fontSize(15)
            .fontColor(COLOR_TEXT)
            .backgroundColor(Color.White)
            .border({ width: 1, color: '#D5D9E0' })
            .onClick(() => this.pickCamera())
          Button('选图')
            .layoutWeight(1)
            .height(44)
            .fontSize(15)
            .fontColor(COLOR_TEXT)
            .backgroundColor(Color.White)
            .border({ width: 1, color: '#D5D9E0' })
            .onClick(() => this.pickImage())
          Button(this.running ? '识别中…' : '开始识别')
            .layoutWeight(1)
            .height(44)
            .fontSize(15)
            .fontWeight(FontWeight.Medium)
            .fontColor(Color.White)
            .backgroundColor(this.imagePath !== '' && !this.running ? COLOR_MAIN : COLOR_MAIN_DIM)
            .enabled(this.imagePath !== '' && !this.running)
            .onClick(() => this.runRecognize())
        }
        .width('100%')
      }
    }
    .width('100%')
    .padding(this.isWide ? 20 : 16)
    .backgroundColor(COLOR_CARD)
    .borderRadius(16)
  }

  /** 结果卡：无结果占位 / 结果预览 + 导出区 */
  @Builder
  ResultCard() {
    if (this.result === null) {
      Column({ space: 8 }) {
        Text('识别结果')
          .fontSize(this.isWide ? 16 : 15)
          .fontWeight(FontWeight.Medium)
          .fontColor(COLOR_TEXT)
        Text('选择图片并识别后，表格 / 文档结果与导出入口将显示在这里')
          .fontSize(this.isWide ? 13 : 12)
          .fontColor('#A0A6B0')
          .width('100%')
      }
      .width('100%')
      .padding(this.isWide ? 20 : 16)
      .constraintSize({ minHeight: this.isWide ? 280 : 0 })
      .alignItems(HorizontalAlign.Start)
      .backgroundColor('#FAFBFC')
      .borderRadius(16)
      .border({ width: 1, color: COLOR_LINE, style: BorderStyle.Dashed })
    } else {
      Column({ space: 12 }) {
        Row({ space: 8 }) {
          Text('识别结果')
            .fontSize(15)
            .fontWeight(FontWeight.Medium)
            .fontColor(COLOR_TEXT)
          Text(this.result.isDoc === true
            ? `文档模式 · ${this.result.paragraphs?.length ?? 0} 段`
            : `${this.result.rowCount} 行 × ${this.result.colCount} 列`)
            .fontSize(12)
            .fontColor(COLOR_MAIN)
            .backgroundColor('#EBF2FF')
            .padding({ left: 8, right: 8, top: 3, bottom: 3 })
            .borderRadius(9)
          Blank()
        }
        .width('100%')
        .alignItems(VerticalAlign.Center)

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
                  .padding({ left: this.result?.paragraphTypes?.[idx] === 4 ? 16 : 4, right: 4 })
              }, (para: string, idx: number) => `para-${idx}-${para}`)
            }
            .width('100%')
          }
          .scrollable(ScrollDirection.Vertical)
          .constraintSize({ maxHeight: 320 })
          .width('100%')
          .borderRadius(10)
          .backgroundColor('#FAFBFC')
          .padding(10)
        } else {
          // 表格模式：网格预览
          Scroll() {
            Column({ space: 1 }) {
              ForEach(this.result.rows, (row: string[], rowIndex: number) => {
                Row() {
                  ForEach(row, (cell: string, colIndex: number) => {
                    Text(cell === '' ? ' ' : cell)
                      .fontSize(12)
                      .fontColor(COLOR_TEXT)
                      .padding(6)
                      .border({ width: 0.5, color: '#E2E5EA' })
                      .constraintSize({ maxWidth: 140 })
                      .backgroundColor(rowIndex === 0 ? '#F0F5FF' : Color.White)
                  }, (cell: string, cIdx: number) => `${rowIndex}-${cIdx}-${cell}`)
                }
                .alignItems(VerticalAlign.Center)
              }, (row: string[], rIdx: number) => `row-${rIdx}`)
            }
          }
          .scrollable(ScrollDirection.Horizontal)
          .constraintSize({ maxHeight: 320 })
          .width('100%')
          .borderRadius(10)
          .backgroundColor(Color.White)
          .border({ width: 0.5, color: '#E2E5EA' })
        }

        Divider().color(COLOR_LINE).strokeWidth(0.5)

        // 导出 Excel：会员功能（未开通点击弹付费墙）
        Button(this.isMember ? '导出 Excel（.xlsx）' : '导出 Excel（.xlsx）· 会员')
          .width('100%')
          .height(44)
          .fontSize(15)
          .fontWeight(FontWeight.Medium)
          .fontColor(Color.White)
          .backgroundColor(COLOR_MAIN)
          .onClick(() => this.onTapXlsx())

        // 导出 Word / PDF：免费
        Row({ space: 10 }) {
          Button('导出 Word')
            .layoutWeight(1)
            .height(40)
            .fontSize(14)
            .fontColor(COLOR_TEXT)
            .backgroundColor(Color.White)
            .border({ width: 1, color: '#D5D9E0' })
            .onClick(() => this.exportAs('docx', 'Word 文档'))
          Button('导出 PDF')
            .layoutWeight(1)
            .height(40)
            .fontSize(14)
            .fontColor(COLOR_TEXT)
            .backgroundColor(Color.White)
            .border({ width: 1, color: '#D5D9E0' })
            .onClick(() => this.exportAs('pdf', 'PDF 文档'))
        }
        .width('100%')

        if (this.imageUris.length > 1) {
          Button(`导出合并 PDF（${this.imageUris.length} 张，每张一页）· 免费`)
            .width('100%')
            .height(40)
            .fontSize(14)
            .fontColor(COLOR_TEXT)
            .backgroundColor(Color.White)
            .border({ width: 1, color: '#D5D9E0' })
            .enabled(!this.running)
            .onClick(() => this.exportMulti())
        }

        if (!this.isMember) {
          Text('识别、Word 与 PDF 导出免费；导出 Excel 需开通永久会员（一次买断，非订阅）')
            .fontSize(11)
            .fontColor('#A0A6B0')
            .width('100%')
        }
      }
      .width('100%')
      .padding(16)
      .backgroundColor(COLOR_CARD)
      .borderRadius(16)
      .alignItems(HorizontalAlign.Start)
    }
  }

  /** 付费墙（一次性买断会员：早鸟价 ¥18 / 正常价 ¥28），与新首页卡片风格统一 */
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
        Row({ space: 8 }) {
          Text('开通永久会员')
            .fontSize(this.isCompact ? 18 : 20)
            .fontWeight(FontWeight.Bold)
            .fontColor(COLOR_TEXT)
          this.Chip('一次买断 · 非订阅', true)
          Blank()
          Text('✕')
            .fontSize(18)
            .fontColor('#8A909C')
            .padding({ left: 8, right: 8, top: 4, bottom: 4 })
            .onClick(() => {
              if (!this.purchasing) {
                this.closePaywall();
              }
            })
        }
        .width('100%')
        .alignItems(VerticalAlign.Center)

        if (this.payReason !== '') {
          Text(this.payReason)
            .fontSize(12)
            .fontColor('#8A6D1D')
            .width('100%')
            .padding({ left: 10, right: 10, top: 8, bottom: 8 })
            .backgroundColor('#FFF8E1')
            .borderRadius(8)
        }

        // 价格区：主色渐变卡，主价按当前档位（早鸟 ¥18 / 正常 ¥28）
        Column({ space: 8 }) {
          Row({ space: 10 }) {
            Text(this.earlyBird ? '限时早鸟价' : '正常价')
              .fontSize(12)
              .fontWeight(FontWeight.Medium)
              .fontColor(this.earlyBird ? '#D9483F' : '#3D6FD9')
              .backgroundColor(Color.White)
              .padding({ left: 9, right: 9, top: 4, bottom: 4 })
              .borderRadius(12)
            Blank()
            Text('永久有效 · 不自动续费')
              .fontSize(11)
              .fontColor('#FFFFFF')
              .opacity(0.75)
          }
          .width('100%')
          .alignItems(VerticalAlign.Center)

          Row({ space: 10 }) {
            Text(`¥${MembershipService.currentPrice()}`)
              .fontSize(this.isCompact ? 34 : 42)
              .fontWeight(FontWeight.Bold)
              .fontColor(Color.White)
            Text('一次性买断')
              .fontSize(13)
              .fontColor('#FFFFFF')
              .opacity(0.85)
            Blank()
            if (this.earlyBird) {
              Text(`正常价 ¥${PRICE_STD}`)
                .fontSize(13)
                .fontColor('#FFFFFF')
                .opacity(0.7)
                .decoration({ type: TextDecorationType.LineThrough, color: '#FFFFFF' })
            } else {
              Text(`早鸟价 ¥${PRICE_EARLY}`)
                .fontSize(13)
                .fontColor('#FFFFFF')
                .opacity(0.7)
                .decoration({ type: TextDecorationType.LineThrough, color: '#FFFFFF' })
            }
          }
          .width('100%')
          .alignItems(VerticalAlign.Bottom)

          Text(this.earlyBird
            ? `早鸟优惠截止 ${EARLY_BIRD_END_TEXT}，按早鸟价购买，恢复购买同价`
            : `早鸟优惠已于 ${EARLY_BIRD_END_TEXT} 结束，按正常价售卖`)
            .fontSize(11)
            .fontColor('#FFFFFF')
            .opacity(0.75)
            .width('100%')
        }
        .width('100%')
        .padding(16)
        .borderRadius(14)
        .linearGradient({
          angle: 135,
          colors: [[COLOR_MAIN, 0], ['#3D7BFA', 1]]
        })

        // 权益说明
        Column({ space: 9 }) {
          this.Benefit('解锁 Excel（.xlsx）导出，保留合并单元格与样式')
          this.Benefit('拍照输入自动矫正与去阴影，识别免费')
          this.Benefit('图片 / 截图识别、Word 与 PDF（含合并 PDF）导出继续免费')
          this.Benefit('后续新增的功能，会员一律免费使用')
          this.Benefit('一次付费永久有效，无需续费，不存在自动扣费')
        }
        .width('100%')
        .alignItems(HorizontalAlign.Start)
        .padding(14)
        .backgroundColor('#F7F9FB')
        .borderRadius(12)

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
          .fontWeight(FontWeight.Medium)
          .fontColor(Color.White)
          .backgroundColor(COLOR_MAIN)
          .enabled(!this.purchasing)
          .onClick(() => this.onBuy())

        Button(this.purchasing ? '请稍候…' : '恢复购买')
          .width('100%')
          .height(42)
          .fontSize(14)
          .fontColor(COLOR_TEXT)
          .backgroundColor(Color.White)
          .border({ width: 1, color: '#D5D9E0' })
          .enabled(!this.purchasing)
          .onClick(() => this.onRestore())

        Text('通过华为应用市场（IAP）完成支付，实际价格以支付页为准。会员权益跟随华为账号：多设备登录同一账号自动同步，更换设备或重新安装后也可点“恢复购买”找回权益。')
          .fontSize(11)
          .fontColor('#A0A6B0')
          .width('100%')
      }
      .width('100%')
      .constraintSize({ maxWidth: 560 })
      .backgroundColor(Color.White)
      .borderRadius(20)
      .padding({ left: this.isCompact ? 14 : 20, right: this.isCompact ? 14 : 20, top: this.isCompact ? 14 : 18, bottom: this.isCompact ? 16 : 22 })
      .margin({ bottom: 12 })
    }
    .width('100%')
    .height('100%')
    .backgroundColor('rgba(15, 23, 42, 0.45)')
    .justifyContent(FlexAlign.End)
    .alignItems(HorizontalAlign.Center)
  }

  /** 付费墙权益条目 */
  @Builder
  Benefit(txt: string) {
    Row({ space: 8 }) {
      Text('✓')
        .fontSize(13)
        .fontWeight(FontWeight.Bold)
        .fontColor('#3C8C50')
      Text(txt)
        .fontSize(13)
        .fontColor(COLOR_TEXT)
        .layoutWeight(1)
    }
    .width('100%')
    .alignItems(VerticalAlign.Top)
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
    // 打开付费墙时静默恢复：其他设备购买过的会员自动点亮并跳过付费墙（多端互通）
    const ctx = getContext(this) as common.UIAbilityContext;
    MembershipService.silentRestore(ctx).then((ok: boolean) => {
      if (ok && !this.isMember) {
        this.applyMember('已自动恢复会员权益');
      }
    });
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

  /** 拍照输入（P11）：系统相机拍照 → 自动文档检测 + 透视矫正 + 去阴影 → 进入识别流程。 */
  private pickCamera(): void {
    if (this.running) return;
    const ctx = getContext(this) as common.UIAbilityContext;
    cameraPicker.pick(ctx, [cameraPicker.PickerMediaType.PHOTO], {
      cameraPosition: camera.CameraPosition.CAMERA_POSITION_BACK
    }).then((res: cameraPicker.PickerResult) => {
      if (res.resultCode === 0 && res.resultUri !== '') {
        this.handleCameraShot(res.resultUri);
      }
    }).catch((err: Error) => {
      this.message = `拍照取消：${err.message}`;
    });
  }

  /** 拍照结果增强：native 检测矫正去阴影后按普通图片进入预览/识别/导出流程。 */
  private handleCameraShot(uri: string): void {
    this.running = true;
    this.result = null;
    this.message = '正在增强照片（文档检测 + 透视矫正 + 去阴影）…';
    const ctx = getContext(this) as common.UIAbilityContext;
    OcrService.enhancePhoto(uri, ctx)
      .then((info: EnhanceInfo) => {
        this.running = false;
        this.imageUris = [info.path];
        this.imagePath = info.path;
        this.message = info.rectified
          ? '拍照完成：已自动矫正并去阴影，点击"开始识别"'
          : '拍照完成：已去阴影（未检测到文档边界，按原图处理），点击"开始识别"';
      })
      .catch((err: Error) => {
        this.running = false;
        this.message = `照片增强失败：${err.message}`;
      });
  }

  /** 多选图片：maxSelectNumber=9；>1 张逐张识别，文档截图可合并导出 PDF（每张一页）。 */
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
