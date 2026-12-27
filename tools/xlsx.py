"""Escreve planilhas .xlsx com formulas. So biblioteca padrao.

Cada aba e {"name", "rows": [[celula, ...], ...], "widths": [..], "freeze": "B5"}. Uma celula e None, texto, numero, ou
(valor, estilo), ou (valor, estilo, "formula"): o valor ja calculado aparece mesmo em quem nao recalcula, e o Excel
recalcula tudo ao abrir.
"""
import math
import zipfile
from xml.sax.saxutils import escape

# nome: (negrito, tamanho, cor da letra, fundo, formato numerico)
STYLES = {
    "": (0, 10, "000000", None, "General"),
    "title": (1, 14, "000000", None, "General"),
    "note": (0, 10, "666666", None, "General"),
    "head": (1, 10, "FFFFFF", "1F3864", "General"),
    "head_r": (1, 10, "FFFFFF", "1F3864", "General"),
    "head_t": (1, 10, "FFFFFF", "1F3864", "0.0000"),
    "label": (1, 10, "000000", None, "General"),
    "int": (0, 10, "0000FF", None, "#,##0"),
    "in_money": (0, 10, "0000FF", None, "#,##0.00;-#,##0.00;-"),
    "in_rate": (0, 10, "0000FF", None, "0.0000%"),
    "in_num": (0, 10, "0000FF", None, "0.0000"),
    "in_df": (0, 10, "0000FF", None, "0.00000000"),
    "money": (0, 10, "000000", None, "#,##0.00;-#,##0.00;-"),
    "num": (0, 10, "000000", None, "0.0000"),
    "rate": (0, 10, "000000", None, "0.0000%"),
    "prob": (0, 10, "000000", None, "0.000000%"),
    "link": (0, 10, "008000", None, "0.0000"),
    "link_prob": (0, 10, "008000", None, "0.000000%"),
    "link_rate": (0, 10, "008000", None, "0.0000%"),
    "link_money": (0, 10, "008000", None, "#,##0.00;-#,##0.00;-"),
    "result": (1, 10, "000000", "E2EFDA", "#,##0.00;-#,##0.00;-"),
    "ok": (1, 10, "000000", "E2EFDA", "General"),
}
INDEX = {k: i for i, k in enumerate(STYLES)}


def col(n):
    """1 -> A, 27 -> AA"""
    s = ""
    while n:
        n, r = divmod(n - 1, 26)
        s = chr(65 + r) + s
    return s


def _styles():
    fonts = "".join(f'<font>{"<b/>" if b else ""}<sz val="{z}"/><color rgb="FF{c}"/><name val="Arial"/></font>' for b, z, c, _, _ in STYLES.values())
    fills, fmts, xfs = ['<fill><patternFill patternType="none"/></fill>', '<fill><patternFill patternType="gray125"/></fill>'], [], []
    for i, (name, (_, _, _, bg, f)) in enumerate(STYLES.items()):
        k = 0
        if bg:
            k = len(fills)
            fills.append(f'<fill><patternFill patternType="solid"><fgColor rgb="FF{bg}"/></patternFill></fill>')
        n = 0
        if f != "General":
            n = 164 + i
            fmts.append(f'<numFmt numFmtId="{n}" formatCode="{escape(f)}"/>')
        xfs.append(f'<xf numFmtId="{n}" fontId="{i}" fillId="{k}" borderId="0" xfId="0" applyNumberFormat="1" applyFont="1" applyFill="1"'
                   + (' applyAlignment="1"><alignment horizontal="right"/></xf>' if name == "head_r" else "/>"))
    return (f'<styleSheet xmlns="http://schemas.openxmlformats.org/spreadsheetml/2006/main"><numFmts count="{len(fmts)}">{"".join(fmts)}</numFmts>'
            f'<fonts count="{len(STYLES)}">{fonts}</fonts><fills count="{len(fills)}">{"".join(fills)}</fills>'
            '<borders count="1"><border><left/><right/><top/><bottom/><diagonal/></border></borders>'
            '<cellStyleXfs count="1"><xf numFmtId="0" fontId="0" fillId="0" borderId="0"/></cellStyleXfs>'
            f'<cellXfs count="{len(xfs)}">{"".join(xfs)}</cellXfs></styleSheet>')


def _cell(ref, c):
    v, style, formula = (*c, "", None)[:3] if isinstance(c, tuple) and len(c) == 2 else c if isinstance(c, tuple) else (c, "", None)
    if isinstance(v, float) and not math.isfinite(v):
        raise ValueError(f"{ref}: numero nao finito")
    s = f' s="{INDEX[style]}"' if style else ""
    f = f"<f>{escape(formula)}</f>" if formula else ""
    if isinstance(v, str):
        if f:
            return f'<c r="{ref}"{s} t="str">{f}<v>{escape(v)}</v></c>'
        return f'<c r="{ref}"{s} t="inlineStr"><is><t xml:space="preserve">{escape(v)}</t></is></c>'
    return f'<c r="{ref}"{s}>{f}<v>{v!r}</v></c>'


def _sheet(sh, active):
    yield '<worksheet xmlns="http://schemas.openxmlformats.org/spreadsheetml/2006/main">'
    yield f'<sheetViews><sheetView workbookViewId="0" showGridLines="0"{" tabSelected=" + chr(34) + "1" + chr(34) if active else ""}>'
    if fr := sh.get("freeze"):
        x = next(i for i in range(1, 99) if col(i) == fr.rstrip("0123456789")) - 1
        y = int(fr.lstrip("ABCDEFGHIJKLMNOPQRSTUVWXYZ")) - 1
        yield f'<pane{f" xSplit={chr(34)}{x}{chr(34)}" if x else ""} ySplit="{y}" topLeftCell="{fr}" activePane="{"bottomRight" if x else "bottomLeft"}" state="frozen"/>'
    yield '</sheetView></sheetViews><sheetFormatPr defaultRowHeight="14"/><cols>'
    w = sh["widths"]
    yield "".join(f'<col min="{i}" max="{i if i < len(w) else 16384}" width="{x}" customWidth="1"/>' for i, x in enumerate(w, 1)) + "</cols><sheetData>"
    names = [col(i) for i in range(1, 1 + max(map(len, sh["rows"])))]
    for r, row in enumerate(sh["rows"], 1):
        yield f'<row r="{r}">' + "".join(_cell(f"{names[k]}{r}", c) for k, c in enumerate(row) if c is not None) + "</row>"
    yield "</sheetData></worksheet>"


def write(path, sheets, active=0):
    head = '<?xml version="1.0" encoding="UTF-8" standalone="yes"?>\n'
    rel = "http://schemas.openxmlformats.org/officeDocument/2006/relationships"
    pkg = "http://schemas.openxmlformats.org/package/2006/relationships"
    ct = "application/vnd.openxmlformats-officedocument.spreadsheetml"
    n = range(1, len(sheets) + 1)
    with zipfile.ZipFile(path, "w", zipfile.ZIP_DEFLATED) as z:
        z.writestr("[Content_Types].xml", head + '<Types xmlns="http://schemas.openxmlformats.org/package/2006/content-types">'
                   '<Default Extension="rels" ContentType="application/vnd.openxmlformats-package.relationships+xml"/>'
                   f'<Default Extension="xml" ContentType="application/xml"/><Override PartName="/xl/workbook.xml" ContentType="{ct}.sheet.main+xml"/>'
                   f'<Override PartName="/xl/styles.xml" ContentType="{ct}.styles+xml"/>'
                   + "".join(f'<Override PartName="/xl/worksheets/sheet{i}.xml" ContentType="{ct}.worksheet+xml"/>' for i in n) + "</Types>")
        z.writestr("_rels/.rels", head + f'<Relationships xmlns="{pkg}"><Relationship Id="rId1" Type="{rel}/officeDocument" Target="xl/workbook.xml"/></Relationships>')
        z.writestr("xl/workbook.xml", head + f'<workbook xmlns="http://schemas.openxmlformats.org/spreadsheetml/2006/main" xmlns:r="{rel}">'
                   f'<bookViews><workbookView activeTab="{active}"/></bookViews><sheets>'
                   + "".join(f'<sheet name="{escape(s["name"])}" sheetId="{i}" r:id="rId{i}"/>' for i, s in zip(n, sheets))
                   + '</sheets><calcPr calcId="191029" fullCalcOnLoad="1"/></workbook>')
        z.writestr("xl/_rels/workbook.xml.rels", head + f'<Relationships xmlns="{pkg}">'
                   + "".join(f'<Relationship Id="rId{i}" Type="{rel}/worksheet" Target="worksheets/sheet{i}.xml"/>' for i in n)
                   + f'<Relationship Id="rId{len(sheets) + 1}" Type="{rel}/styles" Target="styles.xml"/></Relationships>')
        z.writestr("xl/styles.xml", head + _styles())
        for i, s in zip(n, sheets):
            with z.open(f"xl/worksheets/sheet{i}.xml", "w", force_zip64=True) as f:
                f.write(head.encode())
                for part in _sheet(s, i - 1 == active):
                    f.write(part.encode())
