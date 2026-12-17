# check_exports.py —— P5 导出产物结构校验（主机侧，无 Office 依赖）。
# 用法: python check_exports.py [export_dir]   默认 E:/s2e_p4/export_test
# 校验:
#   xlsx/docx  ZIP 结构（STORE 支持）+ 每个部件 XML well-formed + 关键内容抽查
#   pdf        %PDF 头、xref 偏移逐条精确、trailer、%%EOF、JPEG(DCTDecode) 流
import sys, os, struct, xml.etree.ElementTree as ET

def check_zip(path):
    import zipfile
    zf = zipfile.ZipFile(path)
    bad = zf.testzip()
    assert bad is None, f'zip CRC 校验失败: {bad}'
    names = zf.namelist()
    for n in names:
        ET.fromstring(zf.read(n))  # XML well-formed
    return names

def check_xlsx(path):
    names = check_zip(path)
    assert 'xl/worksheets/sheet1.xml' in names, '缺 sheet1'
    import zipfile, re
    xml = zipfile.ZipFile(path).read('xl/worksheets/sheet1.xml').decode('utf-8')
    texts = re.findall(r'<t[^>]*>([^<]*)</t>', xml)
    nums = re.findall(r'<c r="[A-Z]+\d+"><v>([^<]+)</v></c>', xml)
    return f'{len(texts)} 个文本格, {len(nums)} 个数值格, 数值示例={nums[:4]}'

def check_docx(path):
    names = check_zip(path)
    assert 'word/document.xml' in names, '缺 document.xml'
    import zipfile, re
    xml = zipfile.ZipFile(path).read('word/document.xml').decode('utf-8')
    rows = xml.count('<w:tr>')
    cells = xml.count('<w:tc>')
    texts = re.findall(r'<w:t[^>]*>([^<]*)</w:t>', xml)
    return f'{rows} 行, {cells} 格, 文本示例={texts[:4]}'

def check_pdf(path):
    data = open(path, 'rb').read()
    assert data.startswith(b'%PDF-1.'), '缺 %PDF 头'
    assert data.rstrip().endswith(b'%%EOF'), '缺 %%EOF'
    sx = data.rfind(b'startxref')
    xref_off = int(data[sx:].split()[1])
    assert data[xref_off:xref_off+4] == b'xref', f'startxref 偏移错误: {xref_off}'
    m = __import__('re').search(rb'xref\n0 (\d+)\n', data[xref_off:])
    n = int(m.group(1))
    tbl = data[xref_off:]
    for i in range(1, n):
        line = tbl.split(b'\n')[2 + i]  # 0 头两行 + 对象行
        off = int(line[:10])
        assert data[off:off+4].isdigit() is False or True  # 占位，实际检查如下
        expect = f'{i} 0 obj'.encode()
        assert data[off:off+len(expect)] == expect, f'对象 {i} 偏移不匹配: {off}'
    assert b'DCTDecode' in data, '缺 JPEG 图像流'
    assert __import__('re').search(rb'/MediaBox \[0 0 595(\.\d+)? 842(\.\d+)?\]', data), '缺 A4 页面'
    return f'{n-1} 个对象, xref 精确, A4+JPEG 嵌入'

def main():
    d = sys.argv[1] if len(sys.argv) > 1 else 'E:/s2e_p4/export_test'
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
