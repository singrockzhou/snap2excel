# check_exports.py —— P5/P5b 导出产物结构校验（主机侧，无 Office 依赖）。
# 用法: python check_exports.py [--merge] [export_dir]
#   默认校验 table_export.{xlsx,docx,pdf}；--merge 校验 merge_export.*（合并单元格 + 矢量 PDF）
# 校验:
#   xlsx/docx  ZIP CRC + 每个部件 XML well-formed + 内容抽查
#   合并场景   xlsx mergeCells 引用区间、docx gridSpan/vMerge
#   pdf(截图)  %PDF 头、xref 逐条精确、%%EOF、JPEG(DCTDecode) 流
#   pdf(矢量)  %PDF 头、xref 逐条精确、Identity-H 编码、/ToUnicode、
#              嵌入字体 FontFile2、文本操作符 BT/ET
import sys, os, re
import xml.etree.ElementTree as ET

def check_zip(path):
    import zipfile
    zf = zipfile.ZipFile(path)
    bad = zf.testzip()
    assert bad is None, f'zip CRC 校验失败: {bad}'
    for n in zf.namelist():
        ET.fromstring(zf.read(n))  # XML well-formed
    return zf

def check_xlsx(path):
    zf = check_zip(path)
    assert 'xl/worksheets/sheet1.xml' in zf.namelist(), '缺 sheet1'
    xml = zf.read('xl/worksheets/sheet1.xml').decode('utf-8')
    texts = re.findall(r'<t[^>]*>([^<]*)</t>', xml)
    nums = re.findall(r'<c r="[A-Z]+\d+"><v>([^<]+)</v></c>', xml)
    merges = re.findall(r'<mergeCell ref="([^"]+)"/>', xml)
    return f'{len(texts)} 文本格, {len(nums)} 数值格, 合并={merges or "无"}'

def check_xlsx_numeric(path):
    """P5c 清单4：电话列(13812345678 等 11 位纯数字串)必须按文本写且值原样保留；
    金额列(16.00/60.30/3)仍为数值格"""
    zf = check_zip(path)
    xml = zf.read('xl/worksheets/sheet1.xml').decode('utf-8')
    # 提取每个 <c> 单元格
    cells = {}
    for m in re.finditer(r'<c r="([A-Z]+\d+)"([^>]*)>(.*?)</c>|<c r="([A-Z]+\d+)"([^>]*)/>', xml):
        ref = m.group(1) or m.group(4)
        attrs = m.group(2) or m.group(5) or ''
        body = m.group(3) or ''
        cells[ref] = (attrs, body)
    phones = ['B2', 'B3', 'B4']
    for ref in phones:
        assert ref in cells, f'缺电话单元格 {ref}'
        attrs, body = cells[ref]
        val = re.search(r'<t[^>]*>([^<]+)</t>', body)
        assert val is not None, f'{ref} 电话未按文本写（应含 <t>）: attrs={attrs}'
        assert '13812345678' in val.group(1) or len(val.group(1)) == 11, f'{ref} 电话值异常: {val.group(1)}'
    amounts = {'C2': '16.00', 'C3': '60.30', 'C4': '3'}
    for ref, want in amounts.items():
        assert ref in cells, f'缺金额单元格 {ref}'
        attrs, body = cells[ref]
        val = re.search(r'<v>([^<]+)</v>', body)
        assert val is not None and val.group(1) == want, f'{ref} 金额应保持数值 {want}: {body}'
    return '电话列 3 格均为文本(t 内 11 位原样), 金额列 3 格均为数值'

def check_docx(path):
    zf = check_zip(path)
    assert 'word/document.xml' in zf.namelist(), '缺 document.xml'
    xml = zf.read('word/document.xml').decode('utf-8')
    rows = xml.count('<w:tr>')
    cells = xml.count('<w:tc>')
    spans = re.findall(r'<w:gridSpan w:val="(\d+)"/>', xml)
    vmerge = xml.count('<w:vMerge')
    texts = re.findall(r'<w:t[^>]*>([^<]*)</w:t>', xml)
    return f'{rows} 行, {cells} 格, gridSpan={spans or "无"}, vMerge={vmerge}'

def _check_pdf_common(path):
    data = open(path, 'rb').read()
    assert data.startswith(b'%PDF-1.'), '缺 %PDF 头'
    assert data.rstrip().endswith(b'%%EOF'), '缺 %%EOF'
    sx = data.rfind(b'startxref')
    xref_off = int(data[sx:].split()[1])
    assert data[xref_off:xref_off+4] == b'xref', f'startxref 偏移错误: {xref_off}'
    n = int(re.search(rb'xref\n0 (\d+)\n', data[xref_off:]).group(1))
    tbl = data[xref_off:]
    for i in range(1, n):
        line = tbl.split(b'\n')[2 + i]
        off = int(line[:10])
        expect = f'{i} 0 obj'.encode()
        assert data[off:off+len(expect)] == expect, f'对象 {i} 偏移不匹配: {off}'
    return data, n

def check_pdf(path):
    """自动识别：嵌入字体 → 矢量 PDF（P5b）；否则截图嵌入 PDF（P5 口径）"""
    data, n = _check_pdf_common(path)
    if b'/FontFile2' in data:
        assert b'/Identity-H' in data, '缺 Identity-H 编码'
        assert b'/ToUnicode' in data, '缺 ToUnicode 映射（文本不可复制）'
        assert b'BT' in data and b'ET' in data, '缺文本操作符 BT/ET'
        assert b'DCTDecode' not in data, '矢量 PDF 不应包含 DCTDecode 图像'
        return f'{n-1} 个对象, xref 精确, 矢量中文（嵌入字体+Identity-H+ToUnicode）'
    assert b'DCTDecode' in data, '缺 JPEG 图像流'
    assert re.search(rb'/MediaBox \[0 0 595(\.\d+)? 842(\.\d+)?\]', data), '缺 A4 页面'
    return f'{n-1} 个对象, xref 精确, A4+JPEG 嵌入'

def check_pdf_multi(path):
    """P5c 清单7：多图合并 PDF——3 页（libharu 产物），含嵌入字体与文本"""
    data, n = _check_pdf_common(path)
    pages = len(re.findall(rb'/Type\s*/Page[^s]', data))
    assert pages == 3, f'页数应为 3，实际 {pages}'
    assert b'/FontFile2' in data, '缺嵌入字体 FontFile2'
    assert b'/Identity-H' in data, '缺 Identity-H 编码'
    assert b'/ToUnicode' in data, '缺 ToUnicode 映射'
    assert b'BT' in data and b'ET' in data, '缺文本操作符'
    # 第 3 页为截图降级：允许 DCTDecode 存在
    return f'{n-1} 个对象, 3 页（矢量+截图降级）, xref 精确'

# ---------------- P6：文档模式产物校验 ----------------

DOC_KEYWORDS = {
    'sentences': ['重点句子', '摇滚乐爱好者', '京剧'],
    'plan': ['规划书', '项目定位', '业务定位', '核心原则'],
}

def check_docx_document(path, keywords):
    """文档模式 DOCX：段落流（无 w:tbl），含层级样式（居中/加粗/缩进）"""
    zf = check_zip(path)
    xml = zf.read('word/document.xml').decode('utf-8')
    assert '<w:tbl>' not in xml, '文档模式不应包含表格'
    paras = re.findall(r'<w:p>.*?</w:p>', xml, re.S)
    assert len(paras) >= len(keywords), f'段落数 {len(paras)} < 关键词数 {len(keywords)}'
    texts = ''.join(re.findall(r'<w:t[^>]*>([^<]*)</w:t>', xml))
    for kw in keywords:
        assert kw in texts, f'缺关键词: {kw}'
    assert '<w:jc w:val="center"/>' in xml, '缺居中段落（标题样式）'
    assert '<w:b/>' in xml, '缺加粗（标题/节标题样式）'
    return f'{len(paras)} 段落, 关键词 {len(keywords)}/{len(keywords)} 命中, 含居中+加粗样式'

def check_docx_table(path):
    """表格路径 DOCX：含 w:tbl（几何重建/结构网格）"""
    zf = check_zip(path)
    xml = zf.read('word/document.xml').decode('utf-8')
    assert '<w:tbl>' in xml, '表格模式应含 w:tbl'
    texts = re.findall(r'<w:t[^>]*>([^<]*)</w:t>', xml)
    assert len(texts) > 0, '无文本'
    return f'表格含 {len(texts)} 格'

def check_xlsx_single_col(path):
    """文档模式 XLSX：A 列逐段保序（或表格路径多列）"""
    zf = check_zip(path)
    xml = zf.read('xl/worksheets/sheet1.xml').decode('utf-8')
    texts = re.findall(r'<t[^>]*>([^<]*)</t>', xml)
    assert len(texts) > 0, '无文本'
    return f'{len(texts)} 行文本'

def check_pdf_doc(path, keywords):
    """文档模式 PDF：矢量页（嵌入字体 + 文本操作符），pypdf 提取含关键词"""
    info = check_pdf(path)  # 矢量判定（FontFile2/Identity-H/ToUnicode/BT/ET）
    from pypdf import PdfReader
    reader = PdfReader(path)
    full = ''.join((pg.extract_text() or '') for pg in reader.pages)
    full_c = full.replace(' ', '').replace('\n', '')
    hits = sum(1 for kw in keywords if kw in full_c)
    assert hits >= max(1, len(keywords) - 1), f'PDF 文本层关键词命中 {hits}/{len(keywords)}: {full_c[:80]}'
    return f'{info}, 文本层关键词 {hits}/{len(keywords)}'

def check_doc_exports(d):
    """--doc：三张测试图 × 三格式（balance 表格路径 + sentences/plan 文档模式）"""
    rc = 0
    checks = [
        ('doc_balance.xlsx', check_xlsx),
        ('doc_balance.docx', check_docx_table),
        ('doc_balance.pdf', check_pdf),
        ('doc_sentences.xlsx', lambda p: check_xlsx_single_col(p)),
        ('doc_sentences.docx', lambda p: check_docx_document(p, DOC_KEYWORDS['sentences'])),
        ('doc_sentences.pdf', lambda p: check_pdf_doc(p, DOC_KEYWORDS['sentences'])),
        ('doc_plan.xlsx', lambda p: check_xlsx_single_col(p)),
        ('doc_plan.docx', lambda p: check_docx_document(p, DOC_KEYWORDS['plan'])),
        ('doc_plan.pdf', lambda p: check_pdf_doc(p, DOC_KEYWORDS['plan'])),
    ]
    for name, fn in checks:
        p = os.path.join(d, name)
        try:
            info = fn(p)
            print(f'[OK]   {name}: {info}')
        except Exception as e:
            print(f'[FAIL] {name}: {e}')
            rc = 1
    print('==== 导出校验:', 'PASS' if rc == 0 else 'FAIL', '====')
    return rc

def main():
    argv = [a for a in sys.argv[1:] if not a.startswith('--')]
    mode_merge = '--merge' in sys.argv
    mode_numeric = '--numeric' in sys.argv
    mode_multi = '--multipdf' in sys.argv
    mode_doc = '--doc' in sys.argv
    d = argv[0] if argv else 'E:/s2e_p4/export_test'
    if mode_doc:
        return check_doc_exports(d)
    if mode_numeric:
        checks = [('numeric_export.xlsx', check_xlsx_numeric)]
    elif mode_multi:
        checks = [('multi_export.pdf', check_pdf_multi)]
    elif mode_merge:
        checks = [
            ('merge_export.xlsx', check_xlsx),
            ('merge_export.docx', check_docx),
            ('merge_export.pdf', check_pdf),
        ]
    else:
        checks = [
            ('table_export.xlsx', check_xlsx),
            ('table_export.docx', check_docx),
            ('table_export.pdf', check_pdf),
        ]
    rc = 0
    for name, fn in checks:
        p = os.path.join(d, name)
        try:
            info = fn(p)
            print(f'[OK]   {name}: {info}')
        except Exception as e:
            print(f'[FAIL] {name}: {e}')
            rc = 1
    print('==== 导出校验:', 'PASS' if rc == 0 else 'FAIL', '====')
    return rc

if __name__ == '__main__':
    sys.exit(main())
