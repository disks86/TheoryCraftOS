# Spreadsheet

Spreadsheet is the kernel-mode application for tables of numbers, text and formulas. It is in the Start menu, opens Excel, OpenDocument,
CSV and other spreadsheets from the file explorer, and opens and saves the common spreadsheet formats (see [Files](#files)).

## Folders

| Path | What is there |
| --- | --- |
| `src/Spreadsheet/Workbook.hpp` | The model: the sheets of a document, their names, the number formats |
| `src/Spreadsheet/Sheet.hpp` | One sheet: cells, formulas and their results, column widths, CSV |
| `src/Spreadsheet/Formula.hpp`, `Reference.hpp` | Formulas as text: their pieces, references, R1C1 and OpenDocument notation |
| `src/Spreadsheet/Evaluator.hpp` | Works out a formula: values, arrays, references, operators, calls |
| `src/Spreadsheet/FunctionTable.cpp` | The table of the functions, with the kinds of their arguments |
| `src/Spreadsheet/FunctionsLogic.cpp`, `...Lookup`, `...Math`, `...Statistics`, `...Text`, `...Date`, `...Finance` | The functions themselves (`Functions.hpp` declares them) |
| `src/Spreadsheet/CharacterText.hpp` | Characters of UTF-8 text, comparing without case, wildcards |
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
| `tests/GuiViewsTest.cpp` (`test_spreadsheet_app`, `test_spreadsheet_arrays`, `test_spreadsheet_workbooks`) | Host test of the application |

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

Array formulas keep the range of cells they fill in all the Excel and OpenDocument formats and in SYLK. Web pages saved by Excel are read
with theirs.

Formulas with functions that Spreadsheet does not work out itself (see [Formulas](#formulas)) keep the result the file has until a cell
they read changes; then they show an error here. The formula is written back either way, an .xlsx file leaves such a result out, and
Excel works all formulas out again when it opens a workbook saved here.

Not supported: files protected with a password (a message says so), Excel 4 and earlier, 1-2-3 release 3 and later (.wk3, .wk4, .123),
Quattro Pro, Apple Numbers and Gnumeric's own format.

Every reader treats its file as untrusted: sizes, counts and nesting are limited, a file cut short or damaged inside is refused or opens
with what could be read, and the host tests run each with truncated and bit-flipped input under ASan and UBSan.

## Formulas

Formulas follow Excel: its operators, argument rules, error values and limits. The functions are:

- **Logic:** AND, FALSE, IF, IFERROR, IFNA, IFS, NOT, OR, SWITCH, TRUE, XOR
- **Information:** ERROR.TYPE, ISBLANK, ISERR, ISERROR, ISEVEN, ISLOGICAL, ISNA, ISNONTEXT, ISNUMBER, ISODD, ISREF, ISTEXT, N, NA, TYPE
- **Conditional:** AVERAGEIF, AVERAGEIFS, COUNTIF, COUNTIFS, MAXIFS, MINIFS, SUMIF, SUMIFS
- **Lookup:** ADDRESS, AREAS, CHOOSE, COLUMN, COLUMNS, HLOOKUP, HYPERLINK, INDEX, INDIRECT, LOOKUP, MATCH, OFFSET, ROW, ROWS, TRANSPOSE,
  VLOOKUP, XLOOKUP, XMATCH
- **Text:** CHAR, CLEAN, CODE, CONCAT, CONCATENATE, DOLLAR, EXACT, FIND, FIXED, LEFT, LEN, LOWER, MID, NUMBERVALUE, PROPER, REPLACE, REPT,
  RIGHT, SEARCH, SUBSTITUTE, T, TEXT, TEXTJOIN, TRIM, UNICHAR, UNICODE, UPPER, VALUE
- **Dates:** DATE, DATEDIF, DATEVALUE, DAY, DAYS, DAYS360, EDATE, EOMONTH, HOUR, ISOWEEKNUM, MINUTE, MONTH, NETWORKDAYS, NETWORKDAYS.INTL,
  NOW, SECOND, TIME, TIMEVALUE, TODAY, WEEKDAY, WEEKNUM, WORKDAY, WORKDAY.INTL, YEAR, YEARFRAC
- **Rounding:** CEILING, CEILING.MATH, CEILING.PRECISE, EVEN, FLOOR, FLOOR.MATH, FLOOR.PRECISE, INT, ISO.CEILING, MROUND, ODD, ROUND,
  ROUNDDOWN, ROUNDUP, TRUNC
- **Math:** ABS, ACOS, ACOSH, ASIN, ASINH, ATAN, ATAN2, ATANH, COMBIN, COMBINA, COS, COSH, DEGREES, EXP, FACT, FACTDOUBLE, GCD, LCM, LN, LOG,
  LOG10, MDETERM, MINVERSE, MMULT, MOD, PERMUT, PERMUTATIONA, PI, POWER, PRODUCT, QUOTIENT, RADIANS, RAND, RANDBETWEEN, SIGN, SIN, SINH,
  SQRT, SQRTPI, SUBTOTAL, SUM, SUMPRODUCT, SUMSQ, SUMX2MY2, SUMX2PY2, SUMXMY2, TAN, TANH
- **Statistics:** AVEDEV, AVERAGE, AVERAGEA, CORREL, COUNT, COUNTA, COUNTBLANK, COVAR, COVARIANCE.P, COVARIANCE.S, DEVSQ, FORECAST,
  FORECAST.LINEAR, FREQUENCY, GEOMEAN, HARMEAN, INTERCEPT, KURT, LARGE, MAX, MAXA, MEDIAN, MIN, MINA, MODE, MODE.SNGL, PEARSON, PERCENTILE,
  PERCENTILE.EXC, PERCENTILE.INC, PERCENTRANK, PERCENTRANK.EXC, PERCENTRANK.INC, QUARTILE, QUARTILE.EXC, QUARTILE.INC, RANK, RANK.AVG,
  RANK.EQ, RSQ, SKEW, SKEW.P, SLOPE, SMALL, STANDARDIZE, STDEV, STDEV.P, STDEV.S, STDEVA, STDEVP, STDEVPA, STEYX, TRIMMEAN, VAR, VAR.P,
  VAR.S, VARA, VARP, VARPA
- **Finance:** CUMIPMT, CUMPRINC, DB, DDB, EFFECT, FV, FVSCHEDULE, IPMT, IRR, ISPMT, MIRR, NOMINAL, NPER, NPV, PDURATION, PMT, PPMT, PV,
  RATE, RRI, SLN, SYD, XIRR, XNPV

Any other function, and any name that is not defined, gives `#NAME?`. Nothing in the formula hides that, not even IFERROR, because the
result would be wrong. The same holds for `#CYCLE!`, which cells that depend on each other show.

- An array constant is written `{1,2;3,4}` (commas between columns, semicolons between rows), a union `(A1:A3,C1)`, an intersection
  `A1:C3 B2:B9`.
- A formula typed as `{=SUM(A1:A3*B1:B3)}`, braces included, is an array formula: it goes through every cell of its ranges. In a plain
  formula a range where one value is wanted stands for its cell in the formula's own row or column, as in Excel before dynamic arrays;
  the arguments of SUMPRODUCT and the like always count whole.
- An array formula can fill a range of cells, each of which shows its own element of the result. A result with a single row or column
  repeats over the range; cells outside any other result show `#N/A`. In one cell it shows the first value. `ROW()` and `COLUMN()`
  without an argument give the rows and columns of the range.
- The cells of such a range have one formula between them, so it changes as a whole or not at all (see [The application](#the-application)).
  `Sheet::set_array` enters one, `array_at` finds the one a cell belongs to, `cuts_array` says whether a range holds only part of one, and
  `remove_array` empties one. Its first cell holds the formula (`Cell` in `Sheet.hpp`), the others point to it.
- Dates count days from 1899-12-30, so day 61 is 1900-03-01 as in Excel. Excel takes 1900 for a leap year, so the days before that are
  one off from it.
- A formula that gives a date or a time (its outermost function is DATE, TODAY, EDATE, NOW, TIME or the like) gives a cell without a
  number format one when it is typed in.
- TODAY, NOW, RAND and the like are worked out again after every change to the workbook, not as time passes.
- Text a formula makes has at most 32,767 characters; a formula that needs arrays of more than 4 million values, or an enormous amount of
  work, gives `#NUM!`.

To add a function, declare it in `Functions.hpp`, write it in the file of its group and add a line to the table in `FunctionTable.cpp`;
the table's letters say how its arguments are worked out (see `FunctionEntry` in `Evaluator.hpp`). Add cases to `tests/SheetTest.cpp`:
its table of results was checked against Gnumeric (`ssconvert --recalc`) and, where that differs, Excel's documentation.

## The application

- A workbook with several sheets shows a list of them at the right of the formula bar. Sheet > Previous Sheet and Next Sheet
  (`Ctrl+Page Up`, `Ctrl+Page Down`) go through them.
- A date is edited as `2024-05-01`, `2024-05-01 12:30:00` or `12:30:00`, however the cell shows it.
- `Ctrl+Shift+Enter` (Edit > Enter Array Formula) puts the formula being typed, or the one in the active cell, into all the selected cells
  as one array formula. The formula bar shows it in braces in each of them.
- Part of an array formula cannot be changed. Typing into one of its cells is refused with a message that names its cells, and the edit
  stays open: `Ctrl+Shift+Enter` gives the whole array the new formula, Escape drops it. Clicking another cell drops it too, and a message
  says so. Deleting, cutting and pasting over some of its cells are refused as well. Edit > Select Array, also in the cells' menu, selects
  all of them.
- Copied cells with a part of an array formula become an array formula of their own where they are pasted. Other programs get the values.
- Undo takes back changes to cells and to column widths, on whichever sheet they were.
- Cells pasted in the window they were copied in bring their number formats along; elsewhere they are text.
