"""Stream immutable dashboard samples into an Excel workbook with literal text cells."""
import json
import math
import sys
from xml.sax.saxutils import escape, quoteattr
from zipfile import ZIP_DEFLATED, ZipFile

_SHEET = "http://schemas.openxmlformats.org/spreadsheetml/2006/main"
_REL = "http://schemas.openxmlformats.org/officeDocument/2006/relationships"
_PACKAGE = "http://schemas.openxmlformats.org/package/2006"


def _relationships(kind, target):
    return (f'<Relationships xmlns="{_PACKAGE}/relationships">'
            f'<Relationship Id="rId1" Type="{_REL}/{kind}" Target="{target}"/>'
            '</Relationships>')


def _cell(ref, value):
    if isinstance(value, bool):
        return f'<c r="{ref}" t="b"><v>{int(value)}</v></c>'
    if isinstance(value, (float, int)) and math.isfinite(value):
        return f'<c r="{ref}"><v>{value}</v></c>'
    text = "" if value is None else str(value)
    if len(text) > 32767:
        raise ValueError(f"Excel text exceeds 32767 characters at {ref}")
    if any((ord(c) < 32 and c not in "\t\n\r") or c in "\ufffe\uffff" for c in text):
        raise ValueError(f"Unsupported Excel text at {ref}")
    literal = escape(text, {"\r": "&#13;"})
    return f'<c r="{ref}" t="inlineStr"><is><t xml:space="preserve">{literal}</t></is></c>'


def write_basic(target, title, rows):
    """Write a single tab in isolated Python without loading user-installed modules."""
    columns = []
    with ZipFile(target, "w", ZIP_DEFLATED) as book:
        book.writestr("[Content_Types].xml",
                      f'<Types xmlns="{_PACKAGE}/content-types">'
                      '<Default Extension="rels" ContentType="application/vnd.openxmlformats-package.relationships+xml"/>'
                      '<Override PartName="/xl/workbook.xml" ContentType="application/vnd.openxmlformats-officedocument.spreadsheetml.sheet.main+xml"/>'
                      '<Override PartName="/xl/worksheets/sheet1.xml" ContentType="application/vnd.openxmlformats-officedocument.spreadsheetml.worksheet+xml"/>'
                      '</Types>')
        book.writestr("_rels/.rels", _relationships("officeDocument", "xl/workbook.xml"))
        book.writestr("xl/_rels/workbook.xml.rels", _relationships("worksheet", "worksheets/sheet1.xml"))
        book.writestr("xl/workbook.xml",
                      f'<workbook xmlns="{_SHEET}" xmlns:r="{_REL}"><sheets>'
                      f'<sheet name={quoteattr(title)} sheetId="1" r:id="rId1"/></sheets></workbook>')
        with book.open("xl/worksheets/sheet1.xml", "w") as sheet:
            sheet.write(f'<worksheet xmlns="{_SHEET}"><sheetData>'.encode())
            for number, values in enumerate(rows, 1):
                if number > 1048576 or len(values) > 16384:
                    raise ValueError("Excel worksheet size limit exceeded")
                while len(columns) < len(values):
                    n, name = len(columns) + 1, ""
                    while n:
                        n, digit = divmod(n - 1, 26)
                        name = chr(65 + digit) + name
                    columns.append(name)
                cells = "".join(_cell(f"{letter}{number}", value)
                                for letter, value in zip(columns, values))
                sheet.write(f'<row r="{number}">{cells}</row>'.encode("utf-8"))
            sheet.write(b"</sheetData></worksheet>")


def main(source, target):
    with open(source, encoding="utf-8") as rows:
        try:
            from openpyxl import Workbook
            from openpyxl.cell import WriteOnlyCell
        except ImportError:
            return write_basic(target, "Samples", map(json.loads, rows))
        book = Workbook(write_only=True)
        sheet = book.create_sheet("Samples")
        for number, line in enumerate(rows, 1):
            values = json.loads(line)
            if number > 1048576 or len(values) > 16384:
                raise ValueError("Excel worksheet size limit exceeded")
            cells = []
            for column, value in enumerate(values, 1):
                if isinstance(value, str) and len(value) > 32767:
                    raise ValueError(f"Excel text exceeds 32767 characters at R{number}C{column}")
                item = WriteOnlyCell(sheet, value)
                if isinstance(value, str):
                    item.data_type = "s"
                cells.append(item)
            sheet.append(cells)
        book.save(target)


if __name__ == "__main__":
    main(*sys.argv[1:])
