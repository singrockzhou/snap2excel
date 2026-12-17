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

def main():
    argv = [a for a in sys.argv[1:] if a != '--merge']
    merge = '--merge' in sys.argv
    d = argv[0] if argv else 'E:/s2e_p4/export_test'
    if merge:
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
