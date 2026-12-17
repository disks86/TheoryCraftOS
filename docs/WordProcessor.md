# Word Processor

Word Processor is the kernel-mode application for formatted documents: letters, reports, lists. It is in the Start menu, opens Word,
Word 97-2003, OpenDocument, Works and Rich Text documents from the file explorer, and opens and saves every common word processor format (see
[Files](#files)). It exports documents as PDF ([PDF](#pdf)). It checks spelling and grammar with the system's proofing service ([Proofing.md](Proofing.md)).

## Folders

| Path | What is there |
| --- | --- |
| `src/WordProcessor/Document.hpp` | The model: paragraphs of UTF-8 text with style runs, paragraph styles, undo and redo, find and replace, word movement |
| `src/WordProcessor/Formats.hpp` | Every format in one place: names, detection by content, reading and writing any of them |
| `src/WordProcessor/Docx.hpp` | Word documents and templates (.docx, .docm, .dotx, .dotm) |
| `src/WordProcessor/Doc.hpp` | Word 97-2003 documents and templates (.doc, .dot); `src/Media/CompoundFileWriter.hpp` writes their container |
| `src/WordProcessor/Odt.hpp` | OpenDocument text (.odt, .ott, .fodt) |
| `src/WordProcessor/Works.hpp` | Microsoft Works documents (.wps): Works 2 to 4.5 and Works 5 to 9 |
| `src/WordProcessor/Rtf.hpp` | Rich Text and plain text |
| `src/WordProcessor/Html.hpp` | Web pages (.html, .htm), read with the browser's HTML parser |
| `src/WordProcessor/Markdown.hpp` | Markdown (.md): CommonMark with strikethrough |
| `src/WordProcessor/FormatCommon.hpp` | What the formats share: font names to families, heading sizes, list indents, UTF-8 |
| `src/WordProcessor/DocumentLayout.hpp` | Lines and pages: wrapping, alignment, indents, lists, spacing, page breaks, hit testing |
| `src/WordProcessor/FontMeasurer.hpp` | Measures text with the system's fonts (`font::FontSet`) |
| `src/WordProcessor/PagePainter.hpp` | Draws a page: one walk over its lines into an `IPageSink`, an `IRenderer2D` (screen and printer) or a PDF page |
| `src/WordProcessor/PdfExport.hpp` | The document as a PDF file |
| `src/Document/Pdf/PdfWriter.hpp` | PDF 1.7 files for any application: objects, streams, the cross-reference table, pages, the information dictionary |
| `src/Document/Pdf/TrueTypeSubset.hpp` | TrueType subsets for embedding, and the facts a font descriptor gives |
| `src/Gui/Controls/DocumentView.hpp` | The control: pages on a desk, caret, selection, keys, mouse, clipboard, squiggles, context menu |
| `src/Gui/Controls/ToolButton.hpp` | A small picture button for the format bar |
| `src/Desktop/WordProcessor.hpp` | The application window: menus, format bar, find bar, status bar, files, printing |
| `tests/WordProcessorTest.cpp` | Host test of the model, the Rich Text reader and writer, and the layout |
| `tests/WordFormatsTest.cpp` | Host test of every format together: detection, a full document through each format and back, memory failures |
| `tests/DocxTest.cpp`, `tests/DocTest.cpp`, `tests/OdtTest.cpp`, `tests/WorksTest.cpp`, `tests/HtmlMarkdownTest.cpp` | Host tests of each reader and writer, with files written by AbiWord in `tests/data/wordprocessor` |
| `tests/PdfTest.cpp` | Host test of the PDF writer and the TrueType subsetter, with damaged fonts |
| `tests/PdfExportTest.cpp` | Host test of PDF export, checked with poppler and Ghostscript where they are installed |
| `tests/GuiViewsTest.cpp` (`test_word_processor`) | Host test of the control and the application |

The model, the file format and the layout do not depend on the GUI, so another application (a mail client, a help viewer) can use
them, or the `DocumentView` control as a whole.

## The document

A `wordprocessor::Document` is a list of paragraphs. A paragraph has its text, a list of runs (`TextStyle`: family, size in half
points, bold, italic, underline, strikethrough, colour) and a `ParagraphStyle` (alignment, left and first-line indent in twips, line
spacing in percent, space after, bullet or numbered list, page break before). A line break inside a paragraph is U+2028.

Every change goes through `replace`, `replace_with`, `replace_all`, `set_text_style` or `set_paragraph_style`, each of which records
an undo step; consecutive typing joins into one step. A change that cannot be made (out of memory, too large) leaves the document as
it was and returns a `Status`.

Limits: 64 MiB per file, `Document::kMaxParagraphBytes` per paragraph.

## Files

| Format | Extensions | Opens | Saves | What is kept |
| --- | --- | --- | --- | --- |
| Word Document | .docx, .docm, .dotx, .dotm | yes | yes | everything the model holds |
| Word 97-2003 Document | .doc, .dot | yes (Word 97 and later) | yes | everything the model holds |
| OpenDocument Text | .odt, .ott, .fodt | yes | yes | everything the model holds |
| Works Document | .wps | yes (Works 2 to 9) | yes (Works 5 to 9 format) | everything the model holds |
| Rich Text Format | .rtf | yes | yes | everything the model holds |
| Web Page | .html, .htm, .xhtml | yes | yes | everything the model holds |
| Markdown | .md, .markdown | yes | yes | text, bold, italic, underline, strikethrough, monospace, headings, lists, page breaks |
| Plain Text | .txt, and any other name | yes | yes | the text |

A file is what its content says it is, whatever it is called: Rich Text that some program saved as `.doc` opens as Rich Text. The name
decides only where the content has no mark of its own (Markdown and plain text) and between a document and its template. A zip archive
or compound file named as a Word, OpenDocument or Works file that holds no document is refused as damaged rather than shown as text.

A document is saved in the format it was opened in, unless Save As gives a name with another format's extension; a new document is a
Word document. The Save As dialog's "Save as type" list has each format; saving as Markdown or plain text says in the status bar what
the file leaves out.

Headings in Word, OpenDocument, web pages and Markdown files (Heading 1 to 6, `text:h`, `<h1>`..`<h6>`, `#`) are bold text of 16, 14,
13, 12, 11 and 11 points; the model has no paragraph styles of its own. Markdown and web pages write a paragraph whose text is all bold
at 16, 14 or 13 points as a heading again. Word templates and macro-enabled files open as documents; the model holds no macros, so a
`.docm` or `.dotm` is saved without any.

Every reader treats its file as untrusted: sizes, counts and nesting are limited, a file cut short or damaged inside opens with what
could be read, and each has host tests with truncated and bit-flipped input under ASan and UBSan.

## Rich Text

The reader takes RTF 1.x as written by Word, WordPad, LibreOffice and TextEdit: the font table (families are mapped to the three
bundled ones: sans serif, serif, monospace), the colour table, character formatting (`\b \i \ul \strike \fs \cf \f \plain`),
paragraph formatting (`\pard \ql \qc \qr \qj \li \fi \sl \sa \pagebb`), lists (`\pn` and the list table), `\par \line \page \tab`,
`\'hh` in code page 1252, `\uN` with `\ucN`, `\bin`, and the special characters (dashes, quotes, bullets, non-breaking space).
Groups it does not know (pictures, tables' control words, fields' instructions, headers and footers, style sheets) are skipped; the
text of table cells and field results is kept as paragraphs. A truncated or damaged file opens with what could be read: the reader
never fails on content, only on memory.

The writer produces RTF that these programs read back, with the text in Unicode escapes.

## PDF

File > Export as PDF (Ctrl+Shift+E) writes the document's pages as a PDF 1.7 file. The Save dialog it opens starts beside the document's
file (or in the documents folder for a new document) with the document's name and `.pdf`, and asks before replacing a file. The export
leaves the document's own file, name, format and saved state alone. The desktop does not open PDF files in Word Processor.

- Each page of the file is a page of the layout at 100%, the view's first zoom: the same lines and page breaks as on the screen, every
  glyph where the view draws it. (A layout at a higher zoom is not the same layout: each line's height is rounded up to a whole pixel of
  its zoom, which at 375% moved the lines up to eight pixels of 96 dpi from the view's by the foot of a page.) Horizontal positions keep
  the layout's 1/64 pixel; vertical ones are whole pixels of 96 dpi (0.75 point), as on the screen.
- The page walk is `PagePainter`'s, the one the screen and the printer use; the PDF is one more `IPageSink`.
- Text is text: each face the document uses is embedded as a subset (Type 0 font, CIDFontType2, Identity-H, the font's own glyph
  numbers), with a ToUnicode map from the characters the glyphs were shaped from, so the text can be searched and copied. Each line is
  one TJ array per font and colour, with adjustments where the layout's pen and the reader's would part (justified blanks, tabs).
  Underlines and strikethroughs are filled rectangles; bullets and numbers are text.
- The box of a character no font has, the console font's glyphs and a font whose licence (OS/2 `fsType`) forbids embedding are drawn by
  Type 3 fonts whose glyphs are their shapes (the box as a frame, the console font's pixels as squares, a TrueType glyph as its outline),
  with their characters in a ToUnicode map too.
- The file has no clock in it: the same document gives the same bytes, and its `/ID` is a hash of its content.

The host test checks the files with poppler (`pdfinfo`, `pdffonts`, `pdftotext`, `pdftoppm`) and Ghostscript: no errors or warnings, the
page count and size, the subset fonts with their Unicode maps, the text back in order, and every line of every page within two pixels
of where `PagePainter` draws it at 96 dpi.

## The application

- **File**: New, Open, Save, Save As (in any of the formats above), Export as PDF, Print, Exit. Print sends every page (or the range chosen in the dialog) as pictures set at 192
  dots to the inch, through `IPrintService::print_pages`.
- **Edit**: Undo, Redo, Cut, Copy, Paste, Delete, Select All, Find (Ctrl+F), Find Next and Previous (F3, Shift+F3), Replace (Ctrl+H).
  The find bar sits above the status bar; Esc puts it away. Replace All is one undo step.
- **View**: Zoom In, Zoom Out, Actual Size (50% to 300%).
- **Insert**: Page Break (Ctrl+Enter). Shift+Enter is a line break.
- **Format**: Bold, Italic, Underline, Strikethrough, Text Color, the three fonts (sans serif, serif, monospace), Larger and Smaller
  Text (Ctrl+] and Ctrl+[).
- **Paragraph**: the four alignments (Ctrl+L, E, R, J), bulleted and numbered lists, indents, line spacing (Ctrl+1, 5, 2), space after
  the paragraph. Tab and Shift+Tab at the start of a list item change its level.
- **Tools**: Check Spelling, Check Grammar, Word Count.

The format bar has the font, the size and a button for each of the common commands; every one of them is in a menu too. The status
bar names the button under the pointer. The keyboard starts in the document (`Control::initial_focus`); F6 moves it between the
document and the format bar, since Tab is a character in the document.

Spelling mistakes get a wavy underline in the theme's error colour and grammar a dashed one in its information colour, once the
word is finished. The
context menu (right click, or the Menu key at the caret) offers the corrections, Add to Dictionary and Ignore All. Paragraphs are
checked when they are drawn and the result is kept until the paragraph changes.

Formatting survives cut, copy and paste inside one Word Processor window; the system clipboard carries the plain text.

## Open gaps

- One paper size (US Letter, one-inch margins), portrait. There is no page setup dialog.
- Tables, pictures, headers and footers, footnotes, comments, tracked changes and style sheets are not in the model. Every reader keeps
  the text of tables (a paragraph per cell) and drops the rest, so saving such a file loses them; so are macros of .docm and .dotm files.
- Apple Pages (.pages), WordPerfect (.wpd) and Windows Write (.wri) are not read or written, and PDF is only written (Export as PDF);
  nor are Works spreadsheets (.wks) and databases (.wdb) read, which are not word processor documents.
- Word 6 and Word 95 binary files (an FIB before Word 97's) are refused as damaged: [MS-DOC] does not describe their FIB, style sheet or
  one-byte sprms, and there is no such file or program here to check a reader against. Encrypted (password-protected) documents of
  every format are refused.
- A list's start number (`<ol start>`, Word's and ODF's start values) is not in the model: every list starts at 1, and two numbered
  lists that follow each other at one indent become one.
- Writers were checked against AbiWord (it reads back every format but .fodt, .ott and Markdown, which it does not open); Word and
  LibreOffice are not on the build machine, so their reading of the files rests on following the specifications. Word 97-2003 colours
  reach AbiWord as the nearest of Word's 16 colours (the exact colour is in the file too, as Word and LibreOffice read it).
- The clipboard carries formatting only inside one window; between windows and to other applications it is plain text.
- Typing is what the keyboard driver delivers (ASCII); other characters arrive by paste or from a file, and are shown with the
  bundled fonts' coverage.
- Hebrew and Arabic text is ordered from right to left line by line (implicit levels only: no embeddings, isolates or bracket pairs) and
  Arabic letters join, but a paragraph has no direction setting of its own. There is no hyphenation.
- Spelling and grammar are US English only, as the proofing service is.
- PDF export writes plain PDF 1.7: no structure tree (tagged PDF for screen readers), no bookmarks, no PDF/A metadata. The console font's
  Type 3 glyphs are drawn only when the bundled fonts are missing, which the host tests cannot arrange; that path is checked by review.
