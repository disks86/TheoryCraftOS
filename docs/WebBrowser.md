# The web browser's engine

The built-in browser (also the viewer in the Knowledge Base and in Education) reads a page into a tree (`src/Dom`), works out styles (`src/Browser/Css.cpp`,
`Renderer.cpp`), lays the page out (`src/Layout`), and paints it as a list of drawing operations (`src/Paint`). Scripts run in `src/Script`. What of the
conformance suites passes is in [ConformanceTests.md](ConformanceTests.md). This page describes the parts that are easy to get wrong from the outside.

## Fonts

| File | What it does |
|---|---|
| `Font/Woff2Decode.cpp`, `Media/Brotli.cpp` | WOFF2: the compressed stream, the transformed `glyf`/`loca` and `hmtx` tables |
| `Font/CffOutlines.cpp` | OpenType fonts with CFF outlines (`OTTO`), also in PDF and XPS documents |
| `Browser/PageFonts` | the `@font-face` rules of a page and the fonts of its scripts: what is loaded, when, and what hears of it |

A web font is fetched when text on the page, on a canvas or in a drawing needs a character of it. `local()` sources are looked for among the bundled fonts by full or
PostScript name. `FontFace` and `document.fonts` load fonts for real: states, promises and the `loading`, `loadingdone` and `loadingerror` events follow the files,
and a font that arrives is drawn in the page and on canvases.

Not there: the axes of variable fonts (the default instance shows), kerning from `GPOS` and ligatures from `GSUB`, `size-adjust` and the `*-override` descriptors,
`document.fonts` in workers.

## Drawings (SVG)

`Browser/Svg.cpp` draws, `Browser/SvgFilter.cpp` has the filter primitives. Text has positions (`x`, `y`, `dx`, `dy`, `rotate`), spans inside spans with styles of
their own, anchors, and the fonts of the page. Groups with `opacity` or a `filter` are drawn on a layer of their own first.

Not there: `clip-path`, `mask`, `marker`, `pattern`, `<image>`, text on a path, `filter: url()` on HTML elements, and `feImage` with an address.

## Measuring while the page loads

A script that asks for a size or a place before the page has been read gets a layout of what is there so far. The time spent on such layouts before the
first picture is capped at two seconds; after that the answers are those of the last one.

## Form controls

`control_defaults()` in `Renderer.cpp` is the style sheet of controls: sizes, paddings, borders and colours other browsers have agreed on. The text in a control does
not inherit font, size or colour from the page. `BoxBuilder` then builds boxes for what is in them (`build_control`) and marks each with a `ControlLook`.

- A control is *native* until the page gives it a background, a border or rounded corners, or says `appearance: none`. A native one has the usual thin rounded frame;
  one that is not is painted like any other box, from its style, so a page that styles its controls gets just what it wrote.
- Check boxes, radio buttons and sliders stay native unless `appearance: none`; `accent-color` colours them.
- Text fields and text areas scroll so that the caret shows (`Paint/ControlText`).
- The list of an open `<select>` is drawn over the page by the painter (`paint_popup`), and the options of a list with `size` or `multiple` are boxes of their own.

Not there: calendars and clocks for date and time fields (they are typed), the handle that resizes a text area, and the picture of `<input type=image>` (its `alt` text
shows).

## Scrolling

The view (`gui::PageView`) scrolls a finished picture by itself, so scrolling does not wait for the page, with two exceptions:

- A page with `position: sticky` boxes that stick to the window is drawn again as it scrolls, at most as often as its timers may redraw it.
- A page that can prevent scrolling - a `wheel` listener that is not passive, or an `onwheel` handler - is asked first. One notch is a `deltaY` of 100 pixels. As in other browsers,
  listeners on the window, the document and the body are passive unless they say otherwise, and `mousewheel` listeners hear of it where no `wheel` listener does.

Not there: `position: fixed` boxes stay where they are on the unscrolled page, and the wheel only scrolls vertically.

## Canvas text

`direction` (`ltr`, `rtl`, `inherit`) sets the order of the text and what `start` and `end` mean; `inherit` takes it from the style of the canvas element.
