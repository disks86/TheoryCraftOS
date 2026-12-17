# PDF Viewer

The PDF Viewer (Start menu, *PDF Viewer*) shows PDF documents. The file explorer, the Knowledge Base and everything else that opens files through the desktop
open a `.pdf` in it. It reads the files itself, in the kernel, with code of this project only.

## Using it

Open a document with a double click in the file explorer, with *File > Open...* (Ctrl+O), or by dropping it on the window. The pages are under each other. The
contents at the left (F9) appear when the document has an outline.

| To | |
| --- | --- |
| move around | arrow keys, Page Up and Page Down, Home and End, the wheel; *Previous* and *Next* (Ctrl+Page Up, Ctrl+Page Down); the page box (Ctrl+G), which takes the page's label ("iv") or its number |
| come back after a jump | Alt+Left and Alt+Right |
| zoom | the list in the toolbar, Ctrl+Plus and Ctrl+Minus; Ctrl+1 actual size, Ctrl+2 the width, Ctrl+0 the whole page |
| search | Ctrl+F, the words, Enter; F3 and Shift+F3 for the next and the one before. Case does not matter, nor does a word or sentence broken over lines |
| copy text | select with the mouse (a double click takes a word, a triple click a line) or Shift with the arrow keys, or everything with Ctrl+A; then Ctrl+C |
| follow a link | click it, or go to it with Left and Right and press Enter. A link to the Internet or to another file asks first; programs are never started |
| print | Ctrl+P: all pages or some of them |

F6 moves between the toolbar, the contents and the page. A document that is protected by a password asks for it; the password is kept only until the document
has been opened with it. If the document's author did not allow copying or printing, those commands are disabled.

The viewer keeps no files of its own. Which documents were open is part of the desktop's session, like the windows of other programs.

## What it reads

| | |
| --- | --- |
| Files | PDF 1.0 to 2.0: tables and streams of cross-references, hybrid files, object streams, updates. A file whose tables are wrong or missing (a download that was cut short) is searched for its objects |
| Encryption | the standard handler, revisions 2 to 6: RC4, AES-128, AES-256, with the user's or the owner's password |
| Filters | Flate and LZW with predictors, ASCIIHex, ASCII85, RunLength, CCITT fax (groups 3 and 4), JBIG2, DCT (JPEG, also CMYK), JPX (JPEG 2000) |
| Fonts | Type 1, CFF, TrueType, OpenType, Type 3, composite fonts with the predefined or embedded CMaps. A font that is not in the file is replaced by a bundled one with the widths the file gives |
| Colours | device, CalGray, CalRGB, Lab, ICC, Indexed, Separation, DeviceN, patterns; all seven kinds of shading; all four types of function |
| Painting | paths, dashes, clipping (by text too), pictures with every kind of mask, blend modes, transparency groups, soft masks, optional content |
| Annotations | their appearances; links; a plain drawing of the simple kinds that have no appearance |
| Structure | outline, page labels, named destinations, titles |

## How it works

| Part (`src/Document/Pdf`) | What it does |
| --- | --- |
| `Reader/PdfObject`, `PdfFile`, `PdfCrypt`, `PdfFilters` | values and syntax; where objects are and how to get them; decryption; the filters that give bytes |
| `Reader/ImageDecoders.hpp`: `FaxDecoder`, `Jbig2Decoder`, `Jpeg2000Decoder` | the filters that give pictures (JPEG is the decoder of the video codecs) |
| `Reader/PdfFont`, `CharstringFont` (CFF, Type 1), `CMap`, `FontNames` | codes to glyphs, widths, outlines and text. `scripts/make_pdf_data.py` makes the tables |
| `Reader/PdfFunction`, `PdfColor`, `PdfShading`, `PdfImage` | what things are painted with |
| `Reader/PdfCanvas` | layers of pixels with clipping, masks and blending, on the rasterizer of the XPS reader |
| `Reader/PdfContent` | runs content streams; paints on a canvas, tells an `ITextSink` the text, or both |
| `Reader/PdfDocument`, `PageText` | the document as a program needs it: pages, pictures of them, text and where it is, links, outline |
| `PdfPages` | a document read in the background: a thread (`pdf-pages`) that exists only while there is work. The pages in view come first, then their text, a copy, a search, and the pages next to those in view. What it is drawing is given up when it is not wanted any more |

`gui::PdfView` (`src/Gui/Controls`) is the control with the pages; `desktop::PdfViewer` (`src/Desktop`) the window around it. Until a page has been drawn at a new
zoom its old picture is shown, stretched. At a large zoom only the part around what is in view is drawn.

Files are untrusted. Everything is read through checked views; nesting, steps, sizes and numbers have limits; a damaged stream gives what came before the damage.
Scripts, actions that start programs and embedded files are not run.

## Testing

- `tests/run_host_tests.sh PdfReaderTest`: the structure of files, filters, text, links, search, and every sample of `tests/data/pdf` drawn and compared with references;
  then the same files cut short, with wrong bits and bytes and with memory running out. `PdfReaderTest 200` (the built program, with a number) damages them more often.
- `tests/run_host_tests.sh PdfPagesThreadTest`: the worker and the control with real threads, under the address and the thread sanitizer.
- `tests/run_host_tests.sh UiGuideTest` with `tests/UiGuide/Pdf.inc`: the window.
- `tests/pdf_qemu.sh file.pdf...`: real files in the real kernel, with pictures of them in `build/pdf-qemu`.

The samples were made for the tests. `scripts/make_pdf_references.py` makes the references with poppler, or from the pictures a sample was made from.

## Limits

- Chinese, Japanese and Korean text whose font is not in the file appears as boxes: there are no bundled fonts for it. It can still be searched and copied.
- Forms are shown, not filled in. Annotations of the kinds FreeText, Stamp and Text without an appearance of their own are not drawn.
- Overprinting is not simulated, and neither is the "knockout" of overlapping glyphs; knockout groups are approximate at soft edges.
- Replacement text (ActualText) is used where the page has it, not where only the structure tree has it.
- JPEG 2000 files with the high-throughput coder (HTJ2K) and JBIG2 files with the extended template of the second amendment are not decoded.
- The zoom a link or an outline entry asks for is ignored: the reader's own zoom stays. There is no zoom with Ctrl and the wheel.
- Public-key encryption, signatures, attachments, sound, video and 3D are not supported. Files of more than 2 GB are refused, since a document is kept in memory.
