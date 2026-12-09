# Presenter

Presenter is the kernel-mode application for the slides of a talk. It is in the Start menu, opens `.pptx` files from the file
explorer, saves PowerPoint presentations, prints a slide to a page, and shows the slides full screen.

## Folders

| Path | What is there |
| --- | --- |
| `src/Presentation/Deck.hpp` | The model: a presentation (`Deck`) of slides, each with shapes, a background, a transition and speaker's notes; undo and redo |
| `src/Presentation/SlidePainter.hpp` | Draws a slide onto an `IRenderer2D` at a zoom (editor, thumbnails, slide show, printer) and lays out the text of its shapes |
| `src/Presentation/Xml.hpp` | A small XML reader and writer (namespaces, entities, depth and size limits) for the parts of a `.pptx` |
| `src/Presentation/Pptx.hpp` | Reading and writing PowerPoint presentations (ECMA-376 PresentationML in a zip package) |
| `src/Media/Zip.hpp` | `media::ZipWriter`, next to the `ZipReader` that was there |
| `src/Gui/Controls/SlideView.hpp` | The slide editor control: shapes selected, moved, sized, drawn and removed, text edited in place |
| `src/Gui/Controls/SlideList.hpp` | The list of slides as small pictures, with reordering |
| `src/Gui/Controls/SlideShowView.hpp` | The slide show: one slide at a time on black, with transitions |
| `src/Gui/Controls/ToolButton.hpp` | The tool bar's picture buttons (shared with Word Processor; six glyphs were added) |
| `src/Desktop/Presenter.hpp` | The application window: menus, tool bar, notes, status bar, files, printing, the show |
| `tests/PresentationTest.cpp` | Host test of the model and the painter |
| `tests/PptxTest.cpp` | Host test of the XML reader and the `.pptx` reader and writer (round trips, files cut short, flipped bits) |
| `tests/GuiViewsTest.cpp` (`test_presenter`) | Host test of the controls and the application |
| `tests/UiGuide/Editors.inc` (`ui_guide_presenter`) | The application against the user interface guidelines |

The model, the painter and the file format do not depend on the GUI, and the three controls depend only on the model, so another
program can show or edit slides with them.

## The presentation

A `presentation::Deck` has a slide size in twips (19200 x 10800, a 16:9 slide that is 1280 x 720 pixels at 100%; between one and
forty-eight inches a side) and at least one slide. A `Slide` has a background colour, a `Transition` (none, fade, push, wipe), notes
(plain text) and a stack of shapes, the bottom one first.

A `Shape` is a text box, a rectangle, an ellipse, a line or a picture. It has a box in twips, a fill and an outline colour
(`0xAARRGGBB`; alpha 0 means none), a line width, and for everything but lines and pictures a text: a `wordprocessor::Document`, so
the text of a shape has everything Word Processor's has (fonts, sizes, styles, colours, alignment, lists, indents, spacing), anchored
at the top, middle or bottom of the shape. A shape may be a placeholder (title, subtitle, body), which shows "Click to add title" while
it is empty. A picture keeps the bytes of its file next to the decoded image, and is shared between the copies of its shape.

New slides come in four layouts: title, title and content, title only, blank.

Every change is an undo step of the deck: a change to one slide (`SlideEdit`, which keeps the slide as it was and can be given up),
or a slide inserted, removed or moved. Typing that goes on in one shape, or in the notes, joins into one step; changes made inside a
`DeckGroup` (a background applied to every slide) are undone together. A change that cannot be made for want of memory leaves the
presentation as it was. The history holds 100 steps.

Limits: 2000 slides, 500 shapes on a slide, 64 KiB of notes per slide, 32 MiB per picture file, 256 MiB per presentation file.

Text is laid out by the word processor's `DocumentLayout` on a page as wide as the shape, and drawn by its `PagePainter`; the
`SlidePainter` keeps the layouts of the shapes it drew last.

## PowerPoint files

The writer produces a package that PowerPoint, Keynote, LibreOffice Impress and Google Slides open: the presentation part, a theme,
a slide master and the four layouts, one part per slide and per slide's notes, and the pictures (each once, as the file it came from,
or as PNG when the file is of a kind Office does not read). Every property is written on the slide itself, so that nothing depends on
what a reader inherits. The same presentation always gives the same bytes.

The reader follows the package's relationships from each slide to its layout, master and theme, and resolves from them what the slide
leaves unsaid: a placeholder's place and anchor, a paragraph level's font, size, colour, bullet and alignment, theme colours with
their transforms. Groups are flattened, a table becomes a text box with the text of its cells; charts, SmartArt, embedded objects,
sound and video are passed over. The file is untrusted: every size is limited (see `Pptx.hpp`), and a file that is damaged inside
opens with what could be read. What is not a presentation at all is refused, and the presentation that was open stays.

## The application

The window has the menus, a tool bar, the list of slides on the left, the slide in the middle, the notes for the speaker under it
and a status bar (messages, "Slide 2 of 9", the zoom).

- **File**: New, Open, Save, Save As, Print, Exit. Print sends every slide (or the range chosen in the dialog) as a page-sized
  picture through `IPrintService::print_pages`.
- **Edit**: Undo, Redo, Cut, Copy, Paste, Delete, Duplicate (Ctrl+D), Select All. They work on what has the keyboard: the shape or
  the text in the slide, the slide in the list (Delete and Duplicate), the notes. Undo and Redo are the presentation's, notes
  included.
- **View**: Zoom In, Zoom Out, Fit Slide to Window (Ctrl+0), Notes (shown or put away), Next and Previous Slide.
- **Insert**: New Slide (Ctrl+M) and the other three layouts, Duplicate Slide, Text Box, Rectangle, Ellipse, Line, Picture. A new
  shape stands in the middle of the slide, selected, so that it can be placed with the arrow keys as well as with the mouse.
- **Slide**: Delete Slide, Move Slide Up and Down, Background Color, Apply Background to All Slides, the transitions, Apply
  Transition to All Slides.
- **Format**: Bold, Italic, Underline, Strikethrough, Text Color, the three fonts, Larger and Smaller Text. With a shape selected
  they apply to all of its text, while its text is edited to the selection.
- **Paragraph**: the four alignments, bulleted and numbered lists, indents, text at the top, middle or bottom of the shape.
- **Shape**: Fill Color, No Fill, Line Color, No Line, Thicker and Thinner Line, Bring to Front, Send to Back.
- **Slide Show**: Start from Beginning (F5), Start from Current Slide (Shift+F5).

Items that do not apply are disabled. Deleting a slide or a shape does not ask first: Undo brings it back, and the status bar says so.

### Keys

| Where | Keys |
| --- | --- |
| Window | F6 and Shift+F6 go around the list, the slide, the notes and the tool bar. F5 and Shift+F5 start the show. |
| Slide, a shape selected | Tab and Shift+Tab pick the next and previous shape. Arrows move it (Ctrl: small steps; Shift: size it). Enter or F2 edits its text; typing starts at the end of it. Delete removes it. Esc lets go. Page Up and Page Down change the slide. |
| Slide, text edited | The keys of Word Processor. Esc ends the editing. |
| List of slides | Up, Down, Home, End, Page Up, Page Down. Enter goes to the slide. Delete deletes it. Ctrl+Up and Ctrl+Down move it. |
| Slide show | Right, Down, Page Down, Space, Enter or N go on; Left, Up, Page Up, Backspace or P go back; Home and End; a number and Enter go to that slide; B or the full stop blanks the screen; Esc ends the show. |

With the mouse: a click selects a shape, a drag moves it, its handles size it, a click on the selected shape edits its text; slides
are dragged in the list to reorder them; in the show a click goes on and a right click goes back. A file dropped on the window is
opened if it is a presentation and put on the slide if it is a picture.

## Open gaps

- One shape is selected at a time: there is no multiple selection, grouping, alignment or distribution of shapes.
- Shapes are not rotated, and fills are solid colours: rotation, gradients, pattern and picture fills, shadows and other effects
  in a file are not shown, and are not in the file when it is saved again.
- Tables, charts, SmartArt, embedded objects, sound and video are not in the model. A table's text is kept as a text box; the
  others are dropped on open, so saving such a file loses them.
- The shapes are text box, rectangle, ellipse and line; any other preset or free-form shape of a file is shown as a rectangle (with
  its text), and lines have no arrow heads or connectors.
- Themes, masters and layouts are read to resolve what a slide inherits, but they are not edited, and a saved file has Presenter's
  own plain theme and layouts.
- Animations of single shapes are not played or kept. Of the transitions, fade, push and wipe are; any other in a file is shown as
  a fade.
- Text does not shrink to fit its shape (PowerPoint's autofit), and a shape narrower than one inch lays its text out one inch wide.
- Spelling and grammar are not checked in slides or notes.
- The slide show uses the window's screen: there is no presenter view on a second screen, no timings and no pen.
- The clipboard carries shapes and formatted text only inside one window; to other windows and applications it is plain text.
- Slides are printed one to a page; there are no handout or notes pages.

In the `.pptx` reader and writer:

- The writer's files have not been opened in PowerPoint, LibreOffice, Keynote or Google Slides: none of them is on the build
  machine. They pass `unzip -t` and `xmllint`, and Presenter reads them back exactly. `PPTX_TEST_KEEP=/path/file.pptx
  tests/run_host_tests.sh PptxTest` keeps the test's file for such a check. Reading has likewise been tested on files made by the
  test in PowerPoint's style, not on a collection of real ones.
- Not read: rotation, picture cropping, EMF and WMF pictures (the shape is left out), hyperlink styling, UTF-16 parts. Line spacing
  given in points, space after given in percent and space before a paragraph have no place in the model. A margin inherited from
  the layout or master does not move the text; the level's indent is used.
- A table's cells lose their own text styles, and the paragraphs of a cell are joined.
- A placeholder the written layout has no slot for (a second one of a kind, a subtitle next to a body, any on a blank slide) is
  saved as a plain text box.
- A picture that cannot be decoded for want of memory is left out and the file still opens; every other shortage of memory fails
  the open.
