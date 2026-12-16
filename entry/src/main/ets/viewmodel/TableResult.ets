/**
 * 识别结果数据结构。
 * 对齐桌面版 Snap2Excel-PP 的输出：行列结构 + 单元格文本（保留合并信息待扩展）。
 */
export interface TableResult {
  /** 二维单元格文本 */
  rows: string[][];
  rowCount: number;
  colCount: number;
  /** 引擎标识：mock / self 等 */
  engine: string;
  /** 端到端耗时（毫秒） */
  costMs: number;
}
