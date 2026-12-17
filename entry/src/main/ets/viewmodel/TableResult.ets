/**
 * 识别结果数据结构。
 * 对齐桌面版 Snap2Excel-PP 的输出：行列结构 + 单元格文本（保留合并信息待扩展）。
 */
export interface TableResult {
  /** 二维单元格文本（文档模式下为每段一行的单列网格，保序） */
  rows: string[][];
  rowCount: number;
  colCount: number;
  /** 引擎标识：mock / self 等 */
  engine: string;
  /** 端到端耗时（毫秒） */
  costMs: number;
  /** 文档模式（P6）：非表格版式（句子列表/带层级文档）走段落路径 */
  isDoc?: boolean;
  /** 文档模式段落文本（与 paragraphTypes 一一对应） */
  paragraphs?: string[];
  /** 段落类型：0 正文 / 1 标题 / 2 副标题 / 3 节标题 / 4 列表项 */
  paragraphTypes?: number[];
}
