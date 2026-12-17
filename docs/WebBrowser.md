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

Boxes with `position: fixed` need neither. They are laid out in the coordinates of the window, and the display list keeps them in groups of their own
(`PushTransform` with `kWindowTransform`) that the painter, hit testing and the selection of text put where the window is. What is in window coordinates says so:
`BoxRect::window`, `ScrollArea::fixed`, `PageElement::fixed`. A fixed box inside an element with a `transform` belongs to that element and scrolls with the page.

`getBoundingClientRect()`, `getClientRects()`, `IntersectionObserver`, `offsetX` / `offsetY` and `scrollIntoView()` go by where a box is drawn: `Page::record_geometry` keeps
with each box what the transforms of the element and of those around it do to it (`paint::box_transform`, which the painter uses too). `offsetWidth`, `clientWidth`,
`ResizeObserver` and the computed `width` measure the layout, before that, as the standards have it. 3D transforms are flattened, for drawing and measuring alike.

A page that is wider than the window scrolls both ways (`paint::ScrollOffset`, from `PageView` down to the painter and up to `scrollX`). `paint::apply_scrolling` makes the root
box as wide as what is on the page, with transformed boxes where they are drawn. `PageView::settle_bars` is the one place that decides whether there is a bar along the
bottom; since that bar takes height from the page, it may change its mind only a few times per size of the view. The wheel pushed sideways (`MouseArgs::wheel_x`), Shift with
the wheel, Left and Right move what is under the pointer or the page, and a page hears the wheel with its `deltaX`.

Not there: what a right-to-left page has beyond its left edge cannot be scrolled to, since positions start at 0 there.

## Frames

Each `<iframe>` has a `Page` of its own, as large as the box it is shown in. `Page::render_picture` draws those pages first (a script in one may change the page around
it), and once more when the layout gives a frame another size. The painter then puts a frame's display list into that of the page (`DisplayList::append`), moved to the
box, cut to it and scrolled. A frame without a background shows the page behind it.

- The upper 12 bits of an element's serial say which frame it is in (0: none), in display lists, scroll areas and everything the view tells the page (`Dom/FrameSerial.hpp`).
  `PagePicture::node()`, `inside()` and `hit()` understand such serials. The numbers stay a frame's own for as long as the frame is shown.
- A picture keeps the documents of its frames, so the view can look up what was under the pointer after a frame has gone to another page.
- Pictures, videos and canvases are drawn through `Page::object_painter()`, which finds the frame by that number, and web fonts are only found by the page that declared them
  (`WebFontList::scopes`).
- Clicks and pointer events reach the frame in its own coordinates, also when it is scrolled, fixed or transformed. A button pressed in a frame is let go in it. Tab goes through
  the controls of a frame where the frame is in the page, and the wheel goes on to the page when the frame is at its end.

`Page::render`, the text engine, still draws the pages in frames as text.

- A page keeps the boxes of its last picture (`Page::KeptLayout`). When only the pages in its frames changed or scrolled, or the caret blinked, the next picture is
  painted from them without working out styles or the layout again. `Page::kept_layout_holds` says what else makes them stale; what is added to the layout that does not move
  the document's version has to be checked there.

`loading="lazy"` on an `<iframe>` with a `src` or `srcdoc` leaves the frame empty (`about:blank`), or with the page it had, until its box is within 1250 pixels of what the
window shows (`Page::near_window`). That distance also holds in boxes that scroll, and for the window around a frame; a box that cuts off without scrolling has none, and a frame
that is not displayed is not loaded at all. `Page::look_for_lazy_frames` looks after each picture and each scroll, and `sync_frames` loads what it found, so the `load` of the
window does not wait for them. A frame loads at once when `loading` changes to `eager`, when a link, a form or `location` points it somewhere, without scripts, and in the text engine.
Lazy `<img>` is not told apart: pictures load with the page.

A window has at most 1000 frames, those in frames included (as in Chromium), nested at most 16 deep: loading and drawing a frame runs inside of that of the page around
it, on the same stack. Those beyond that stay empty. So does an `<iframe>` whose address is that of its own page or of one around it, as HTML asks.

## Canvas text

`direction` (`ltr`, `rtl`, `inherit`) sets the order of the text and what `start` and `end` mean; `inherit` takes it from the style of the canvas element.
