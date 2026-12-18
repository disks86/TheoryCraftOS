# The web browser's engine

The built-in browser (also the viewer in the Knowledge Base and in Education) reads a page into a tree (`src/Dom`), works out styles (`src/Browser/Css.cpp`,
`Renderer.cpp`), lays the page out (`src/Layout`), and paints it as a list of drawing operations (`src/Paint`). Scripts run in `src/Script`. What of the
conformance suites passes is in [ConformanceTests.md](ConformanceTests.md). This page describes the parts that are easy to get wrong from the outside.

## Fonts

| File | What it does |
|---|---|
| `Font/Woff2Decode.cpp`, `Media/Brotli.cpp` | WOFF2: the compressed stream, the transformed `glyf`/`loca` and `hmtx` tables |
| `Font/CffOutlines.cpp` | OpenType fonts with CFF outlines (`OTTO`), also in PDF and XPS documents |
| `Font/Variations.cpp` | variable fonts: `fvar`, `avar`, `gvar`, `HVAR`, `MVAR`, and the blends of `CFF2` |
| `Font/OpenTypeLayout.cpp` | `GSUB`, `GPOS` and `GDEF`: ligatures, kerning, marks, the features a style turns on |
| `Font/ComplexShaper.cpp` | text to glyphs: directions, scripts, Arabic joining, and the fallback for fonts without those tables |
| `Browser/PageFonts` | the `@font-face` rules of a page and the fonts of its scripts: what is loaded, when, and what hears of it |

A web font is fetched when text on the page, on a canvas or in a drawing needs a character of it. `local()` sources are looked for among the bundled fonts by full or
PostScript name. `FontFace` and `document.fonts` load fonts for real: states, promises and the `loading`, `loadingdone` and `loadingerror` events follow the files,
and a font that arrives is drawn in the page and on canvases.

Text is shaped as HarfBuzz does it; `tests/FontShapingReferenceTest.cpp` compares glyph by glyph with the HarfBuzz of the host. A face without layout tables takes a
short path with its `kern` table. `font-kerning`, `font-variant-*`, `font-feature-settings`, `font-optical-sizing` and `font-variation-settings` reach the shaper through
`paint::FontSpec`; what an `@font-face` rule says of features and axes comes first and the element's own last. A variable font takes the weight, width and slant of
the element within the ranges the rule gives. Each place in the space of its axes is a face of its own, made when text needs it (`FontSet::varied_face`).

`fonts` in a worker is a set of its own. Its faces are drawn with on the worker's `OffscreenCanvas`.

Not there: small capitals made of capitals where a font has none, the language systems `lang` picks, the reordering Indic, Khmer and Myanmar scripts need,
`@font-feature-values`, and `fontKerning`, `letterSpacing` and the like as properties of a canvas.

## Drawings (SVG)

`Browser/Svg.cpp` draws, `Browser/SvgFilter.cpp` has the filter primitives. Text has positions (`x`, `y`, `dx`, `dy`, `rotate`), spans inside spans with styles of
their own, anchors, the fonts of the page, and runs along a path (`<textPath>`). Groups with `opacity`, a `filter`, a `mask` or a `clip-path` are drawn on a layer of
their own first. Patterns are drawn once as a tile and repeated; markers and patterns that refer to themselves end at the second round.

`<image>` takes its pictures from the page (`PageObjects::SvgPictures`), as `feImage` with an address does, and gets `load` and `error` events.

An HTML element can name a `<filter>`, `<clipPath>` or `<mask>` too, or have a `clip-path: path()`. `make_group_effect` then makes a `paint::IGroupEffect` when the display list is built: a copy of the
filter, with the pictures it needs, and the clip and the mask as pixels. The painter runs on another thread and must not look at the document, so all it needs is in that
object. It works on the pixels of the box up to 512 pixels outside of what shows.

`kernelUnitLength` is followed, as the specification has it; Chrome leaves it out.

The CSS properties `transform`, `translate`, `rotate` and `scale` move elements of a drawing as the attribute does; `transform-origin` and `transform-box` say by which box. What an
animation puts on an element (`dom::Node::animated`) counts in drawings too.

`mask-image` takes gradients and pictures, in drawings and on boxes of the page, with the rest of the properties of CSS masks (`mask-size`, `-position`, `-repeat`, `-origin`, `-clip`,
`-mode`, `-composite`). One picture in the border box is drawn by the painter; everything else becomes pixels when the display list is built (`SvgDrawer::mask_layers`).
`Paint/Gradients` places a gradient in a box and says its colour at a place, for masks and for the painter.

**Animations** (`<animate>`, `<set>`, `<animateTransform>`, `<animateMotion>`). `SvgMotion` reads them, keeps the clock of a drawing and works out the values; `SvgMoment` puts
those into the document while the drawing is drawn and takes them out again, without the document counting as changed. `Page::step_objects` draws a drawing again when one of its
animations is due (`PageObjects::animate`, `motion_wait`), with scripts or without. Begin and end times can be offsets, events (`click`, `id.end` ...) and `beginElement()`; the events
`beginEvent`, `endEvent` and `repeatEvent` are sent, and `animVal` is live. A `.svg` file in an `<img>` moves too.

**What is under the pointer** is the shape, not the `<svg>`: `svg_elements_at` goes through the drawing as if it drew the one pixel, by the rules of `pointer-events`. Events,
`elementFromPoint` and `:hover` go by it.

**Where things are.** `svg_place` goes through the drawing the same way to find one element: its box and its matrices. `getBBox()`, `getCTM()`, `getScreenCTM()` and
`getBoundingClientRect()` of shapes come from it, so they know `viewBox`, CSS transforms, animations, and the place and size of the drawing on the page. For an element that is not
drawn (`display: none`, in `<defs>`) they go by its attributes only.

**`<foreignObject>`** is a piece of the page in a drawing. `svg_parts` finds where in the drawing it is; the box builder makes a box for it, a child of the one of the `<svg>`
(`Box::drawn`), with its content in it like any other; layout gives it the size the drawing says and the matrix to its place, and `paint::box_transform` hands that to the painter, to
hit testing and to scripts. So forms, links and selections work in it.

It is painted by the drawing, in its place among the shapes. The paint builder marks the group of each such box in the display list (`Op::part`, `DisplayList::parts()`), and the
display painter skips those groups. Before the drawings are drawn, `PartPictures` (`DrawingParts.cpp`) paints each of them on its own into a picture of the box (with what
overflows it, unless it clips); the drawer (`SvgDrawer::foreign_object`, through `ISvgParts`) draws that picture where the `<foreignObject>` is, so the shapes after it cover it
and the clip paths, masks, filters, opacity and animations of the groups around it apply. Where a `<use>` shows one, the same picture is drawn again. In a `.svg` file used as a
picture, `SvgFileParts` lays the file's own HTML out once, as a page without scripts, and hands its pictures to the drawer the same way; `rasterize_svg`, which makes a
drawing into a bitmap elsewhere (an `<image>` of another drawing), does the same.

- **Animations.** `PageObjects::drawing_parts` gives the places at the drawing's current moment (`SvgMoment`). When an animation moves a part, `animate` notices that the
  places changed (`take_parts_moved`) and the page is laid out again, so hit testing and `getBoundingClientRect()` follow it.
- **Large parts.** Only what the drawing can show is painted: the drawing's rectangle, taken back through the part's matrix (`seen_in_drawing`). What is still larger than
  one picture (4096 pixels a side, 4 million pixels) is painted 1024 pixels at a time, and each tile is made smaller into a picture of the largest size, which is drawn
  over the whole part. Nothing is cut off; it is only less sharp. Only one tile and the picture are held at a time, so memory stays the same whatever the size. The time
  grows with the area, because the painter draws at full size.
- **Parts in parts.** A drawing in a `<foreignObject>` can have `<foreignObject>`s of its own, to any depth. The outer part's picture shows an inner one only after the
  drawing around the inner one has been drawn with its picture. So `Page::render` paints the parts and draws the drawings again, one level deeper each round, until no
  picture changes. There are at most as many rounds as the levels of nesting in the document (`PartPictures::nesting`), plus one. The document is finite, so a drawing
  that shows itself through `<use>` cannot keep the rounds going.
- **Pictures in a `.svg` picture.** A drawing used as an image loads nothing from elsewhere, as SVG asks. Its HTML shows what the file holds (`FileObjects`): `<img>` and CSS
  `url()` pictures at `data:` addresses (up to 16 million pixels for the file), and `<svg>` drawings, with `<foreignObject>`s of their own to any depth
  (`SvgFileParts::lay_out` paints again with the pictures of the round before, as `Page::render` does, with the same cap: levels of nesting plus one, and it stops
  when no picture changes). Other addresses show the alternative text. Pictures inside pictures stop at 8 levels (`kMaxSvgNesting`), so a file that holds itself over and over
  cannot use up the stack.

A `.svg` file used as a picture is drawn at its natural size and then scaled; a picture that moves shows its first frame in an `<image>`.

## The memory of a script engine

Each window with scripts - the page and every frame - has an engine of its own, which runs the host's scripts (`WebPrelude.cpp` ...) when it starts. That takes about 11 MB. More than
half of what those scripts allocate is garbage when they are done, so `Vm::settle()` then collects it and gives back the memory kept for new cells and for more properties. Compiled
code has its lists cut to size (`FunctionCode::shrink_to_fit`) and one entry in its line table for each change of line.

## A picture outlives its page

`PagePicture` is what the view shows and what hit testing looks into. While another page is loading the old picture is still on show, though its `Page` may be gone. So a picture shares
the document (`SharedPointer`), and reaches the page itself only through a `ShapeLink`, which the page empties when it is destroyed.

## Measuring while the page loads

A script that asks for a size or a place before the page has been read gets a layout of what is there so far. A page that changes something and measures in turn makes a layout
each time, before and after it is drawn. There is a credit of two seconds for that, which grows again by a quarter of the time that passes
(`Page::refresh_geometry`). Without credit the answers are those of the last layout; an element that had no box in that one is laid out all the same.

## Form controls

`control_defaults()` in `Renderer.cpp` is the style sheet of controls: sizes, paddings, borders and colours other browsers have agreed on. The text in a control does
not inherit font, size or colour from the page. `BoxBuilder` then builds boxes for what is in them (`build_control`) and marks each with a `ControlLook`.

- A control is *native* until the page gives it a background, a border or rounded corners, or says `appearance: none`. A native one has the usual thin rounded frame;
  one that is not is painted like any other box, from its style, so a page that styles its controls gets just what it wrote.
- Check boxes, radio buttons and sliders stay native unless `appearance: none`; `accent-color` colours them.
- Text fields and text areas scroll so that the caret shows (`Paint/ControlText`).
- The list of an open `<select>` is drawn over the page by the painter (`paint_popup`), and the options of a list with `size` or `multiple` are boxes of their own.

The window (or the frame) a field is in shows its pickers: lists (`paint_popup`), calendars and clocks (`Browser/DatePicker`), and the colour panel of `<input type=color>`
(`Browser/ColorPanel`: the colours of its `list` or a set of them, bars for red, green and blue, and the code). Each opens with a click, Space, F4 or Alt with an arrow, and
works from the keyboard alone; Escape closes it, and colours go back to what they were.

The caret goes where the pointer is pressed. `Paint/ControlText` answers both questions, where a character is (`caret_place`) and what is at a place (`caret_at`), with the same measuring
the text is painted with, so `caretPositionFromPoint()` tells the offset in a field too. Dragging selects, two presses select a word and three all of it or a line; Up, Down, Home
and End in a text area go by the lines as they are seen. A date or time field is edited part by part (`dom::date_parts`): digits fill the part the caret is in and go on to the next when
it is full, Up and Down count, Left, Right and Tab move between the parts.

Not there: dates in other notations than year, month, day, whatever the language of the page.

## Event handlers

`onclick` and the other event handler properties and attributes work as HTML says (`DomBindingsEvents.cpp`, "event handlers"):

- The browser keeps each handler (`__handler_get`/`__handler_set`, the accessors made by `handlerProperty` and `handlerAccessors`). Reading the property of an element
  whose attribute is set gives the function compiled from it, at the first read or the first event, with the element, its form and the document in its scope (`evt` is the
  argument in SVG elements). Setting the property or the attribute replaces it; a value that is not an object is `null`. A compile error is reported once and gives `null`.
- The handler runs at the place among the listeners where it was first set, and keeps it when replaced; removing it gives the place up. A handler from markup was
  set when the parser met it, before any script's listener: the first listener added after it marks its place first (`keep_markup_handler_first`). Returning `false`
  cancels the event.
  `window.onerror` is called with the message, the file, the line, the column and the error, and `true` cancels it: the error is then not reported in the console (nor
  is one that a listener of `error` cancels with `preventDefault()`); `onbeforeunload` cancels with any value.
- The handlers of the window that `<body>` and `<frameset>` reflect (`onload`, `onerror`, `onresize`, ...) are the window's. Elements of documents without a window
  (`DOMParser`, `createHTMLDocument`) get no handlers from their attributes.

## Pages without a script

A page without a `<script>` gets a script engine all the same when an element has an `on...` attribute or a `javascript:` address (`Page::has_inline_scripts`). One without either
has none, which saves its memory.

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

A page whose `<body>` runs from right to left starts at its right end and grows to the left: scroll positions are 0 and below there, as the standard has it. So does a box with
`direction: rtl` (`ScrollArea::min_x`). The display list says how far it goes (`DisplayList::left`), and what is past the end such a page starts from cannot be scrolled to, as on
other pages what is left of their left edge cannot.

### Ranges and points

`Page::record_geometry` also keeps where each piece of a text is on its line. `Range.getClientRects()` and `caretPositionFromPoint()` measure inside of a piece when they are asked:
`layout::collapse_text` makes the text of the box again from that of the node, and says where each character went. `elementFromPoint()` goes by a display list: that of the last
picture, or, when the page changed since or was not drawn yet, one made for it. Over a text field the answer is the field and the offset in its value.

## Addresses

`Page::base_address()` is what addresses are relative to: the page's own, or what its first `<base href>` says. Everything that resolves one goes through it (`__base_url()` in the
built-in scripts). In a `srcdoc` frame it is that of the page around. With a `<base>` of another page, `href="#x"` is a place in that page, as the standard has it.

The HTTP client undoes `gzip`, `deflate` and `br`, also several of them in a row.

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
that is not displayed is not loaded at all. `Page::look_for_lazy` looks after each picture and each scroll, and `sync_frames` loads what it found, so the `load` of the
window does not wait for them. A frame loads at once when `loading` changes to `eager`, when a link, a form or `location` points it somewhere, without scripts, and in the text engine.

`<img loading="lazy">` waits in the same way and by the same distance, with or without `srcset` and `<picture>` (`PageObjects::sync_image`, `ImageSlot::waiting`):

- Until it is loaded it is an empty box, without its alternative text, `complete` is false and `currentSrc` is already the address. `width` and `height` attributes give the box
  its shape (also with `height: auto` in a style sheet), as does `aspect-ratio`, so the page does not move when the picture comes.
- A picture that this page has loaded already is shown at once. When `src` changes, the old picture stays until the new one is near and loaded.
- Pictures that are not displayed or not in the document wait, and `img.decode()` waits with them. `load` and `error` are fired as for other pictures.
- The look ahead for resources (`scan_resources`) leaves them out. They do not count towards the 128 pictures a page may load at once, but share its limit of 24 million pixels.

The decoded pictures of a page may take 24 million pixels together (`PageObjects::kMaxTotalImagePixels`). On a long page of photos that is only a limit for those near the window:

- While the pictures take more than half of it, `Page::look_for_lazy` tells the objects which `<img>` elements are far from the window, by the same distance as lazy loading
  (`PageObjects::set_image_far`).
- When a picture needs room, those that are far and that nothing else draws (a CSS background, a poster, a picture in a drawing) give their pixels back (`make_room`). A
  picture that finds no room even then still loads: `load` is fired, and its size is kept, so the page does not move; only its pixels wait.
- Each picture keeps the file it was decoded from (`CachedImage::encoded`), up to 32 MB for the page (`kMaxEncodedBytes`). When a picture whose pixels were given back
  comes near (or a script draws it on a canvas), the next `sync()` decodes it again from that copy, with nothing fetched, which also brings back one whose `blob:` address
  was revoked meanwhile (`restore_pictures`). `data:` addresses hold their bytes themselves and keep no copy. Drawings that move are kept.
- When a new copy does not fit, the copies of pictures on show give theirs up first (they need it only once they are far), then those of pictures far away, the oldest first.
  A picture without its copy is fetched again when it comes near, from the browser's cache for most addresses; one that cannot be any more (a revoked `blob:`, a failed
  fetch) stays blank, at its size.
- A page is not held in place when pictures without a given size load above what the window shows (there is no scroll anchoring).

A window has at most 1000 frames, those in frames included (as in Chromium), nested at most 16 deep: loading and drawing a frame runs inside of that of the page around
it, on the same stack. Those beyond that stay empty. So does an `<iframe>` whose address is that of its own page or of one around it, as HTML asks.

## Canvas files

`toDataURL()` and `toBlob()` write PNG (by default and for types it does not write), JPEG (with its quality), WebP and BMP. `toBlob()` writes the file when it is
called, and gives its callback a `Blob` of it from a task of its own, after the script that asked has ended; a canvas with a width or height of 0 gives `null` (and
`toDataURL()` gives `data:,`).

## Pixels of other origins (the origin-clean flag)

A canvas is origin-clean until something that is not CORS-same-origin is drawn on it, and then it stays tainted for good (resizing, `reset()` and clearing do not
undo it). Its pixels then do not leave it: `getImageData()`, `toDataURL()`, `toBlob()`, `OffscreenCanvas.convertToBlob()` (it rejects), `captureStream()`, WebGL's
`readPixels()`, and WebGL `texImage2D`/`texSubImage2D` and WebGPU `copyExternalImageToTexture` of a tainted source all throw a `SecurityError`.

- What taints: `drawImage` of an `<img>`, `<video>`, SVG `<image>`, canvas, `ImageBitmap` or `OffscreenCanvas` that is not clean (a call with an empty source
  rectangle draws nothing and does not taint), and a pattern made from one, once it is set as `fillStyle` or `strokeStyle`. An `ImageBitmap`
  (`createImageBitmap`, `transferToImageBitmap`) is an offscreen canvas of its own and carries the flag of what it was made from.
- What is clean: a resource of the page's origin that never left it on a redirect, a CORS answer that passed the check (`crossorigin`), and `data:` and `blob:`
  addresses of the page. A page loaded from a file has an opaque origin, so pictures of files taint its canvases (as in other browsers).
- An SVG picture is drawn without fetching anything it refers to, and with no scripts, so its flag is that of the SVG file. `<foreignObject>` in it does not change that.
- The flag is kept per element (`PageObjects::CanvasSlot::origin_clean`); pictures and videos remember whether their answer was CORS-same-origin
  (`CachedImage::cors_same_origin`, `VideoSlot::cors_same_origin`, and every segment of a DASH stream).
- Workers have the same offscreen canvases. Their `createImageBitmap` of a `Blob` decodes it as a page does. An opaque `fetch()` answer reads as empty, so it gives no
  pixels.
- The body of an opaque answer never reaches script. The fetcher keeps it, and the bindings hold it in `OpaqueBodies` (`DomBindingsInternal.hpp`): script holds only
  a number, and a `Response` passes it on whole. A service worker that answers a picture with an opaque `fetch()` answer, or with one it put into the Cache API
  and read back, gives the picture its bytes: the picture loads, and a canvas it is drawn on is tainted. The Cache API stores the body natively and gives out a
  new number when it is read. The bindings keep the newest 256 bodies (64 MiB); a response whose body was forgotten passes on an empty one.

### `crossorigin`

`crossorigin` on `<img>`, `<video>`, `<audio>`, `<script>` and `<link>` (style sheets) makes the fetch a CORS request (`Browser/ElementFetch.hpp`,
`element_fetch_options`). Without it the element's fetch is no-cors and sends credentials. `anonymous` (and the empty or an unknown value) is CORS with credentials only
to the page's own origin. `use-credentials` is CORS with credentials, and needs `Access-Control-Allow-Credentials: true` and the exact origin. A request sends `Origin`. A
resource whose CORS check fails is not used and its element fires `error`: a script does not run, a style sheet does not apply. A picture whose `crossorigin` changes is
fetched again. The picture cache is keyed by the address and the CORS mode (the `Vary: Origin` case), and the browser's prefetcher, which fetches no-cors, never
answers a CORS request.

Redirects follow the Fetch standard (`fetch_resource`):

- Once a request has been to another origin, a no-cors answer is opaque (tainting), even when it comes back to the page's origin.
- A CORS request checks every redirect answer once it is cross-origin. After a redirect between two other origins, it sends `Origin: null`, which the
  final answer must allow.
- A CORS redirect to an address with a user name or password is a network error.

A service worker's answer counts as what it is: one it makes is the page's own, a CORS answer is clean, and an opaque answer taints. An opaque answer to a CORS
request is a network error (the element fires `error`).

### Muted script errors

A classic script that is not CORS-same-origin has its errors muted, as HTML says: of another origin and fetched without `crossorigin`, or fetched from the page's
origin but redirected through another. `window.onerror` is then called with `"Script error."`, an empty source, line 0, column 0 and a null error, and the
`error` event carries the same. This covers an uncaught exception or a syntax error in the script itself; an exception thrown in a function it defined, whoever
calls it (a timer, a listener, another script); an exception in code it compiles (`eval`, `new Function`); and `reportError()` called from it, or given an
exception it threw. A `crossorigin` script that passed the CORS check, and a script of the page's own origin, keep the message, the script's address, the line
and column of the throw (columns count UTF-16 units), and the error object. A syntax error gets a `SyntaxError` object. The browser's own console still shows
everything.

- The engine places every function in a script (`FunctionCode::script_id`, `Vm::add_script`, which records the address and the muted flag). An exception
  records the innermost script frame and the line and column from `LineTable` (`Vm::ThrowSite`). The bindings hand that to `__window_error`, and `__error_site`
  hands it to `reportError` and to the module loader's reports.
- The parser's scripts get their flag from `IPageEnvironment::fetch_script`. `WebBrowser` overrides it, because its downloads remember their redirects. The
  default goes by the address, since an environment without its own network does not redirect. A service worker's answer counts as it is: an opaque one mutes.
  Scripts that a script inserts run through `__run_classic_script`, with the flag from `__classic_script_source`.
- An exception in a timer or a listener that the engine calls is reported as that task ends (`IHost::report_uncaught`), each one, not only the first of a batch.
- The line of an error in an inline script counts from the document's first line, and on the script's first line its column counts from the start of the
  document's line, as browsers report them. `HtmlBuilder` notes where each script's text starts (`note_script_start`) and passes it to
  `IScriptRunner::run_inline`, which hands it to the parser as a `SourceOrigin`. Lines that `document.write` wrote are not part of the document: a script
  written by it counts from 1 again (`written_spans_`). A property read on `null` or `undefined` is placed at the property's name, as V8 places it.
- `importScripts()` in a dedicated worker fetches a script of another origin without CORS, as HTML fetches a classic worker's imports: it runs, and its errors
  reach the worker's `onerror` and `error` event muted, unless it came back CORS-same-origin. Scripts of the worker's own origin keep everything, now with the line
  and column of the throw. As HTML asks, the import is still refused (`NetworkError`) when its real status is not 2xx or it is not served as JavaScript: the
  Fetcher keeps those of an opaque answer for the host (`NetResponse::unsafe_status`, `unsafe_content_type`), and `__worker_import_source` checks them.
  They travel with the opaque body wherever it goes, never where a script can read them: the bindings keep them next to the body they hold for an opaque
  `Response` (`OpaqueBodies::keep`, under the number the `Response` carries), the Cache API stores them with the entry (`CacheStore::Entry::unsafe_status`,
  saved in `web_cache_opaque`, by the position of the entry), and a service worker's
  `respondWith` hands them to `ServiceWorkerHub::intercept` (`FetchAnswer::unsafe_status`). So an import that a service worker answers with an opaque
  response, straight from its `fetch()` or out of `caches`, is checked as one from the network. An opaque entry that a build before this kept has neither:
  `BrowserStore` loads it marked unverified (`CacheStore::Entry::unverified`, carried by `OpaqueBodies`, `FetchAnswer` and
  `NetResponse::unsafe_unverified`). The first import it answers asks the network once more, without CORS and past the service worker
  (`FetchOptions::skip_service_worker`), keeps what it says in every unverified entry of that address of the origin (`CacheStore::verify`, saved with the
  store from then on) and checks it, while the script that runs is still the cached one. When the network cannot be had, the import is a `NetworkError` and
  the entry stays unverified. A service worker's own imports
  (`ServiceWorkerHub::worker_import`) must be 2xx and JavaScript too, of any origin, and carry the same flag (`Import::muted`), kept with the cached imports
  and in the saved registration (a `!` before the address).
  In both, the text goes from the host to `__run_classic_script` and is never held by anything the worker's script could have replaced.

### Internal names

The preludes and the bindings keep their helpers (`__classic_script_source`, `__run_classic_script`, `__window_error`, the `__gpu_*` and `__sws_*` natives and
some 200 more) on an object of their own, `Vm::internals()`, not on the global object. A page or worker script cannot reach them: `typeof __x` is
`"undefined"`, `'__x' in window` is false, `Object.getOwnPropertyNames(globalThis)` does not list them, and `eval`, `new Function` and `Reflect` do not see them.
Only code that the host runs as library code (`Engine::run_library`, the standard library) is compiled to reach them: there a global name starting with `__`
(and not ending with it) is looked up on the internals object (`Vm::kInternalName`). The parser's own helper names start with `%`, which no source can spell.
The host reads them with `Vm::get_host_value`, and `define_native`/`define_named` with a literal `__` name put them there. So a script of another site that a
script inserts is fetched without CORS and runs, but its text never reaches the page.

Properties starting with `__` that the preludes keep on individual objects (a context's `__dev`, a bitmap's `__bitmap` and `__ctx`, a node's `__ce`, a
response's `__r`, a WeakMap's `__p`, more than 300 names in all) are keyed by **hidden keys**, modelled on V8's private symbols. A hidden key is a string cell
with the `JsString::hidden` flag, not interned, one per name (`Vm::hidden_key`, kept in `Vm::hidden_keys()`); `Vm::key(name)` gives it for an internal name and
the interned string for any other. The compiler of library code turns a `__` property name into its hidden key, as it does for globals; a page compiles the
same text to an ordinary string, which is another key, so `obj.__dev` in a page reads and writes a property of its own and never the browser's. Hidden keys
are left out of every listing (`Object.getOwnPropertyNames`, `Reflect.ownKeys`, `for-in`, `Object.keys`, `JSON.stringify`, the
inspector's `describe`); a `Proxy`'s traps are never called with one (the operation acts on the proxy object itself, so the library cannot be lied to through
a page's handler), host get and set hooks skip them, and `freeze`, `seal` and `preventExtensions` do not stop the library from keeping its state on an
object a page has frozen. A hidden key lives only in the library's own frames, its constants and the hidden slots of objects. `Vm::plain` turns it into the
ordinary string of its text wherever it would leave them: a store under an ordinary key or into an array element (`define`, `put_ex`, `put_member_ex`,
`array_push`, the natives that write elements, and the JIT's inline element store, which leaves library code's strings to the helper), and every way into
page code (arguments and `this` of a page function, a library function's return, a native's answer, an exception a page catches, a value a page's `await`
or generator resumes with, a library generator's yield). So no value a page's script holds is ever a hidden key: `ScriptTest` hands one over by 82 routes
(returns, arrays, objects, spread, `arguments`, throws, callbacks, `call`/`bind`, getters, setters, proxy traps, wrappers, promises, `await`, generators,
Map and Set, the JSON reviver, `Object.entries`, string methods, `sort`/`reduce`/`forEach`, top-level bindings), and `PageTest` walks every property value,
getter result, error message, `String()`, JSON, `structuredClone` and `postMessage` result of the platform objects, each looked at by a host probe
(`Page::add_hidden_probe`). Because a page never holds one, the data a page hands the browser stays page data: a page's own `__r` given through
`structuredClone`, `postMessage`, IndexedDB, the Cache API, `Object.assign` or an init dictionary is never read as the browser's slot, and nothing of the
browser's comes out of `Object.assign` (`test_hidden_boundaries`). The slots also serve as brand checks that cannot be forged: `Response`, `Request` and
`Blob` refuse an object made from their prototype ("Illegal invocation"; a rejected promise for the operations that return one). Names made at run time
use `__hidden_key(name)`, and `__fresh_key(text)` makes one no table holds (each WeakMap's own key). `Page::hidden_key_names` lists them for tests;
`PageTest`'s `test_hidden_properties` walks some 100 instances and every interface object and prototype of a window and a worker, through listings, `in`,
reads, descriptors and a spying `Proxy`, and checks that a page that writes, deletes or freezes those names does not change what the objects do.

### Handing bitmaps over

- `transferToImageBitmap()` of a WebGL `OffscreenCanvas` gives the bitmap the drawing buffer and leaves a fresh one
  (`GlContext::reset_drawing_buffer`): transparent black (opaque black without alpha), depth 1, stencil 0, whatever `preserveDrawingBuffer` says. The rest of the
  context's state (viewport, clear values, objects) stays. A 2d or `bitmaprenderer` canvas is left transparent black.
- A WebGPU `OffscreenCanvas` hands over its current texture (`__gpu_hand_over`): presented into the bitmap if it has not been yet, then destroyed, so the next
  `getCurrentTexture()` gives a new, transparent black one. Without a current texture the bitmap is transparent black.
- A WebGL canvas on the page with `preserveDrawingBuffer: false` has its drawing buffer cleared after each composite (`DomBindings::frame_composited`, called by
  `Page::render`): reads after that (`readPixels`, `drawImage`, `toDataURL`) see transparent black, while the page keeps showing the last frame until something
  is drawn again, and then the whole buffer is shown. A canvas that is never composited (an `OffscreenCanvas`, one off the page) keeps its buffer.
- `getContext('bitmaprenderer')` gives an `ImageBitmapRenderingContext`. Its `transferFromImageBitmap(bitmap)` shows the bitmap on the canvas, stretched to the
  canvas's size, and detaches the bitmap (its size becomes 0; it cannot be given again: `InvalidStateError`). With `null`, the canvas is transparent black. The canvas
  takes the bitmap's origin-clean flag, which is the one way a tainted canvas becomes clean again (HTML). Anything that is not an `ImageBitmap` is a `TypeError`.


## The self-test in the kernel

`tests/browser_qemu.sh` builds a kernel with `TCOS_BROWSER_SELFTEST` and runs it under QEMU (`scripts/qemu-run.py`). The kernel writes the test pages of
`src/Desktop/BrowserSelfTest.cpp` to `/AppStore/WebBrowser/SelfTest` and opens each in a browser window, as a user would: event handlers, form controls, fixed and sticky
boxes, `<foreignObject>`, pictures far from the window and the origin-clean flag of canvases (a picture of a file taints). A page checks itself with its scripts and prints `selftest: ok ...` or `selftest: fail ...`; what it needs a
person for it asks for on its console (`selftest: do click 120 45`, `do type hi`, `do key enter`, `do wheel 200 200 -10`), and the kernel does it with the mouse and
keyboard of the page view. A page also fails when it reports a script error, or does not end within two minutes. Nothing is fetched from the network.

## Canvas text

`direction` (`ltr`, `rtl`, `inherit`) sets the order of the text and what `start` and `end` mean; `inherit` takes it from the style of the canvas element.
