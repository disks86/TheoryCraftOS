# Spreadsheet

Spreadsheet is the kernel-mode application for tables of numbers, text and formulas. It is in the Start menu, opens Excel, OpenDocument,
CSV and other spreadsheets from the file explorer, and opens and saves the common spreadsheet formats (see [Files](#files)).

## Folders

| Path | What is there |
| --- | --- |
| `src/Spreadsheet/Workbook.hpp` | The model: the sheets of a document, their names, the number formats |
| `src/Spreadsheet/Sheet.hpp` | One sheet: cells, formulas and their results, column widths, CSV |
| `src/Spreadsheet/Formula.hpp`, `Reference.hpp` | Formulas as text: their pieces, references, R1C1 and OpenDocument notation |
| `src/Spreadsheet/NumberFormat.hpp` | Number formats (`#,##0.00`, `yyyy-mm-dd`), dates |
| `src/Spreadsheet/Formats.hpp` | Every file format in one place: names, detection by content, reading and writing any of them |
| `src/Spreadsheet/Xlsx.hpp`, `Xlsb.hpp`, `OfficePackage.hpp` | Excel workbooks and templates, the binary workbook, and the package they share |
| `src/Spreadsheet/Xls.hpp`, `BiffFormula.hpp` | Excel 97-2003 workbooks, and formulas in Excel's binary form |
| `src/Spreadsheet/ExcelXml.hpp` | Excel 2003 XML spreadsheets |
| `src/Spreadsheet/Ods.hpp` | OpenDocument spreadsheets, packed and flat, and OpenOffice.org 1 ones |
| `src/Spreadsheet/Delimited.hpp`, `Sylk.hpp`, `Dif.hpp`, `HtmlTable.hpp`, `Dbf.hpp`, `Lotus.hpp` | The other formats |
| `src/Spreadsheet/FormatCommon.hpp` | What the formats share: status, limits, code pages, output helpers |
| `src/Gui/Controls/SpreadsheetGrid.hpp` | The grid control |
| `src/Desktop/Spreadsheet.hpp` | The application window |
| `tests/SheetTest.cpp` | Host test of the model |
| `tests/SpreadsheetFormatsTest.cpp` | Host test of every format: there and back, files written by Gnumeric (`tests/data/spreadsheet`), damaged files, memory failures |
| `tests/GuiViewsTest.cpp` (`test_spreadsheet_app`, `test_spreadsheet_workbooks`) | Host test of the application |

## Files

| Format | Extensions | Opens | Saves | What is kept |
| --- | --- | --- | --- | --- |
| Excel Workbook | .xlsx, .xlsm, .xltx, .xltm | yes | yes | everything the model holds |
| Excel Binary Workbook | .xlsb | yes | yes | everything the model holds |
| Excel 97-2003 Workbook | .xls, .xlt, .xlr | yes (Excel 5 and later) | yes (Excel 97 format) | everything, in 256 columns and 65,536 rows |
| Excel 2003 XML Spreadsheet | .xml | yes | yes | everything the model holds |
| OpenDocument Spreadsheet | .ods, .ots, .fods | yes | yes | everything the model holds |
| OpenOffice.org 1 Spreadsheet | .sxc | yes | no | everything the model holds |
| Comma or Tab Separated Values | .csv, .tsv, .tab, .txt | yes | yes | one sheet: values and formulas |
| SYLK | .slk, .sylk | yes | yes | one sheet: values, formulas, number formats, widths |
| Data Interchange Format | .dif | yes | yes | one sheet: values |
| Web Page | .html, .htm, .xhtml | yes (each table is a sheet) | yes | every sheet: values, number formats, widths |
| dBASE Table | .dbf | yes | yes | one sheet: values, in fields of one kind each |
| Lotus 1-2-3 Worksheet | .wk1, .wks | yes | yes | one sheet: values, the formulas 1-2-3 has, its number formats, widths |

The model holds the sheets and their names, the cells' values, formulas and number formats, and the widths of the columns. It does not
hold fonts, colours, borders, merged cells, charts, pictures, comments, conditional formats, filters or macros, so a file that has them
is saved without them. A file with charts, pictures, comments or macros says so when it is opened. Defined names and the columns of
tables are replaced in formulas by the cells they stand for.

A file is what its content says it is, whatever it is called: a web page or plain text called `.xls`, as many programs export them,
opens as what it is. The name decides only where the content has no mark of its own (text with separators) and between a workbook and
its template. Text may be UTF-8, UTF-16 or Windows-1252, and its separator (comma, semicolon, tab or bar) is found by looking; saving
the file again keeps it.

A workbook is saved in the format its file has, unless Save As gives a name with another format's extension; a new workbook is an
Excel Workbook. When a format cannot hold all of the workbook (other sheets, cells outside its limits, characters or errors it has no
place for) a warning says what is missing, and the workbook still counts as unsaved.

Formulas with functions that Spreadsheet does not work out itself keep the result the file has until a cell they read changes; then
they show an error here. The formula is written back either way, an .xlsx file leaves such a result out, and Excel works all
formulas out again when it opens a workbook saved here. The functions Spreadsheet works out are SUM, AVERAGE, MIN, MAX, COUNT, IF, ABS, ROUND, INT, SQRT, MOD, POWER, AND, OR, NOT and LEN.

Not supported: files protected with a password (a message says so), Excel 4 and earlier, 1-2-3 release 3 and later (.wk3, .wk4, .123),
Quattro Pro, Apple Numbers and Gnumeric's own format.

Every reader treats its file as untrusted: sizes, counts and nesting are limited, a file cut short or damaged inside is refused or opens
with what could be read, and the host tests run each with truncated and bit-flipped input under ASan and UBSan.

## The application

- A workbook with several sheets shows a list of them at the right of the formula bar. Sheet > Previous Sheet and Next Sheet
  (`Ctrl+Page Up`, `Ctrl+Page Down`) go through them.
- A date is edited as `2024-05-01`, `2024-05-01 12:30:00` or `12:30:00`, however the cell shows it.
- Undo takes back changes to cells and to column widths, on whichever sheet they were.
- Cells pasted in the window they were copied in bring their number formats along; elsewhere they are text.
