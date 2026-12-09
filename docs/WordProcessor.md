# Word Processor

Word Processor is the kernel-mode application for formatted documents: letters, reports, lists. It is in the Start menu, opens `.rtf`
files from the file explorer, and saves Rich Text (or plain text for a name that ends in `.txt`). It checks spelling and grammar with
the system's proofing service ([Proofing.md](Proofing.md)).

## Folders

| Path | What is there |
| --- | --- |
| `src/WordProcessor/Document.hpp` | The model: paragraphs of UTF-8 text with style runs, paragraph styles, undo and redo, find and replace, word movement |
| `src/WordProcessor/Rtf.hpp` | Reading and writing Rich Text and plain text |
| `src/WordProcessor/DocumentLayout.hpp` | Lines and pages: wrapping, alignment, indents, lists, spacing, page breaks, hit testing |
| `src/WordProcessor/FontMeasurer.hpp` | Measures text with the system's fonts (`font::FontSet`) |
| `src/WordProcessor/PagePainter.hpp` | Draws a page onto an `IRenderer2D` (screen and printer) |
| `src/Gui/Controls/DocumentView.hpp` | The control: pages on a desk, caret, selection, keys, mouse, clipboard, squiggles, context menu |
| `src/Gui/Controls/ToolButton.hpp` | A small picture button for the format bar |
| `src/Desktop/WordProcessor.hpp` | The application window: menus, format bar, find bar, status bar, files, printing |
| `tests/WordProcessorTest.cpp` | Host test of the model, the Rich Text reader and writer, and the layout |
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

## Rich Text

The reader takes RTF 1.x as written by Word, WordPad, LibreOffice and TextEdit: the font table (families are mapped to the three
bundled ones: sans serif, serif, monospace), the colour table, character formatting (`\b \i \ul \strike \fs \cf \f \plain`),
paragraph formatting (`\pard \ql \qc \qr \qj \li \fi \sl \sa \pagebb`), lists (`\pn` and the list table), `\par \line \page \tab`,
`\'hh` in code page 1252, `\uN` with `\ucN`, `\bin`, and the special characters (dashes, quotes, bullets, non-breaking space).
Groups it does not know (pictures, tables' control words, fields' instructions, headers and footers, style sheets) are skipped; the
text of table cells and field results is kept as paragraphs. A truncated or damaged file opens with what could be read: the reader
never fails on content, only on memory.

The writer produces RTF that these programs read back, with the text in Unicode escapes.

## The application

- **File**: New, Open, Save, Save As, Print, Exit. Print sends every page (or the range chosen in the dialog) as pictures set at 192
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
- Tables, pictures, headers and footers, footnotes and style sheets are not in the model; their RTF groups are dropped on open, so
  saving such a file loses them.
- The clipboard carries formatting only inside one window; between windows and to other applications it is plain text.
- Typing is what the keyboard driver delivers (ASCII); other characters arrive by paste or from a file, and are shown with the
  bundled fonts' coverage.
- Text runs left to right; there is no bidirectional layout and no hyphenation.
- Spelling and grammar are US English only, as the proofing service is.
