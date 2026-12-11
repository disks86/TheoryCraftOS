# XPS documents

`src/Document/Xps` reads and draws XPS documents, in both dialects: Microsoft XPS (the 2005/06 namespaces) and OpenXPS (ECMA-388,
`http://schemas.openxps.org/oxps/v1.0`), and prints them. Everything runs in the kernel's environment: no exceptions, allocator-backed
containers, errors as `document::xps::Status`, bounds-checked readers over untrusted bytes.

## The pieces

| File | What it does |
|------|--------------|
| `XpsTypes.hpp` | `Status`, the limits an untrusted package may reach (part size, pages, documents, XML nodes), namespace and relationship names |
| `XpsXml.*` | `XmlTree`: a small DOM over `presentation::xml::Reader` with namespaces and Markup Compatibility (`mc:Ignorable`, `mc:AlternateContent` with `Choice Requires` / `Fallback`); elements of a namespace that is neither understood nor ignorable make the part damaged, as ECMA-388 requires |
| `XpsPackage.*` | The OPC package: `[Content_Types].xml` (Default and Override), relationships, part names (case, `%XX`, backslashes), interleaved pieces (`[n].piece` ... `[n].last.piece`, checked contiguous), the start part (`fixedrepresentation`, either dialect), FixedDocumentSequence, FixedDocument, PageContent (with its Width and Height hints), print-ticket relationships of the job, the documents and the pages. DiscardControl parts are known and not needed for rendering. Signatures and core properties are not read |
| `XpsPrintTicket.*` | Print Schema tickets: PageMediaSize (keyword, or the nearest size within 1 mm), PageOrientation (with the reverse ones), copies, the duplex features, PageOutputColor, PageResolution, the input-bin features, PageOutputQuality Draft; ParameterRef resolved; tickets merge job, document, page |
| `XpsRaster.*` | Geometry: matrices, the abbreviated path syntax (`F0`/`F1`, M L H V C Q S A Z with the relative forms and implicit repeats), arcs to cubics, flattening, the stroker (every cap, join, miter limit, dashes and dash offset in thicknesses, dots for zero-length dashes, IsStroked segments), and an anti-aliased scanline rasterizer (16 sub-rows, exact horizontal coverage) |
| `XpsColor.*` | `#RRGGBB`, `#AARRGGBB`, `sc#` scRGB (3 or 4 values), `ContextColor` through an ICC profile (matrix/TRC RGB, gray TRC, lut8, lut16 and lutAtoB, Lab or XYZ PCS to sRGB with the Bradford D50 adaptation; CMYK and other spaces without an A2B0 table fall back to a naive device conversion) |
| `XpsImage.*` | PNG, JPEG and TIFF through `media::decode_image`, with their resolution (pHYs, JFIF density, XResolution); font de-obfuscation (`.odttf`, the part name's GUID XORed over the first 32 bytes) |
| `XpsRenderer.*` | `XpsDocument` (the package, the cache of fonts, images and profiles) and `XpsPage` (one FixedPage, drawn into a premultiplied ARGB `RenderTarget` through a matrix) |
| `XpsPrint.*` | Printing: the job settings from the ticket, the placement of a page on the sheet, the job built a band at a time |

## Drawing

`XpsPage::load` reads the FixedPage (Width, Height, ContentBox, BleedBox) and the remote resource dictionaries it names. `render` draws
it through any matrix into a target of any size, so a caller draws a page in bands by translating it (the printing path does this;
the test checks banded and whole pictures agree).

- **Canvas**: RenderTransform (attribute or `MatrixTransform`), Clip (nested clips intersect), Opacity, OpacityMask, Resources.
  An opacity below 1 on a Canvas, or on a Path with both a fill and a stroke, and any OpacityMask, draw the element into a layer that
  is then composited, so the opacity applies to the group, not to each part.
- **Path**: Data as the abbreviated syntax, a `PathGeometry` (FillRule, Figures, Transform, PathFigure with StartPoint, IsClosed,
  IsFilled, and ArcSegment, PolyLineSegment, PolyBezierSegment, PolyQuadraticBezierSegment with IsStroked) or a resource. Fill, Stroke
  and every stroke attribute.
- **Brushes**: SolidColorBrush; LinearGradientBrush and RadialGradientBrush (MappingMode, SpreadMethod Pad/Reflect/Repeat,
  ColorInterpolationMode sRGB or scRGB, the radial focus); ImageBrush and VisualBrush (Viewbox, Viewport, their units, TileMode None,
  Tile, FlipX, FlipY, FlipXY, Transform, brush Opacity). Images are filtered bilinearly; a Viewbox in absolute units is in 1/96 inch of
  the image at its own resolution. `{ColorConvertedBitmap image profile}` converts the image's pixels through the profile. A
  VisualBrush's visual is drawn into a tile at the resolution the viewport has on the device (at most 4 million pixels, nested at most
  4 deep).
- **Resources**: `{StaticResource key}` in attributes, looked up from the element outwards through `<X.Resources>` dictionaries, inline
  or remote (`Source`), with either dialect's `x:Key`.
- **Glyphs**: FontUri (with `#n` for a face of a collection), embedded and obfuscated TrueType fonts, FontRenderingEmSize, OriginX/Y,
  UnicodeString (with the `{}` escape), Indices (cluster maps `(c:g)`, glyph ids, advances and offsets in hundredths of the em),
  BidiLevel (odd levels run right to left), IsSideways, StyleSimulations (italic: a 20 degree shear; bold: the outline widened by 2% of
  the em). Characters past the indices are drawn one glyph each.

### Open gaps

- **JPEG XR** (HD Photo, `image/vnd.ms-photo`) images: there is no JPEG XR decoder on this system. A page that uses one returns
  `Status::UnsupportedImage` (detected by the content type or the file's magic) instead of drawing without the image.
- **CFF (PostScript-outline) OpenType fonts** (`OTTO`): `font::TrueTypeFont` reads TrueType outlines only. A page that uses one returns
  `Status::UnsupportedFont`.
- ICC profiles of spaces other than gray and RGB without an A2B0 table (a CMYK profile that has only the matrix tags, which the ICC
  format does not allow for CMYK) use a naive device conversion.
- Digital signatures and core properties are not read (they do not change what is printed).

## Printing

`build_xps_job` opens the document, works out the job's settings, and draws each page at the printer's resolution into bands of at
most 8 MB, which `hardware::PrintJob` streams out a row at a time (`begin_raster`, `add_raster_row`, `end_raster`):

- **Language**: PostScript when the printer has it (grey or RGB images through ASCII85 and RunLength, on a page set up with
  `setpagedevice`: PageSize, NumCopies, Duplex/Tumble, ManualFeed), else PCL (1-bit rows halftoned by threshold, an 8x8 Bayer matrix or
  Floyd-Steinberg carried from band to band, or PCL 5c direct-by-pixel RGB rows for a colour printer).
- **Ticket**: the paper (or the first page's size, or A4/Letter if the printer lacks it), orientation (Reverse ones turn the page half
  round), copies, duplex (PJL `DUPLEX`/`BINDING` and PCL `ESC&l#S`, one-sided on a printer without a duplexer), colour (grey or mono
  tickets print mono on a colour printer), resolution (300, 600 or 1200, at most the printer's), tray (manual, tray 1, tray 2) and draft
  (toner saving). The caller's choices (`XpsPrintRequest`) win over the ticket.
- **Placement**: a page prints at its real size from the top left of the sheet; a page larger than the sheet is shrunk to fit and
  centred; a page whose orientation differs from the sheet's is turned a quarter.

`IPrintService::print_xps` (and `SystemPrintService`) prints an XPS document on one of the system's printers: the print dialog's page
range, resolution, copies, toner saving and halftone, the rest from the ticket.

### Remote Desktop

Remote Desktop Easy Print prints a server program's XPS documents on this computer's printers ([RemoteDesktop.md](RemoteDesktop.md)).
`XpsPrintDriver.*` is the printer driver the server's Easy Print driver talks to over MS-RDPEXPS: `PrintDriver` turns a printer's
`hardware::PrinterInfo` into the settings it offers (`DriverSettings`: paper, orientation, copies, duplex, colour, resolution, source,
draft), writes and reads DEVMODEW (with `DrvConvertDevMode`'s modes), answers every DeviceCapabilities index, and writes and reads Print
Schema PrintTickets and PrintCapabilities (its own options, such as Tray 2 and the resolutions, in
`http://schemas.theorycraftos.org/printing/2026/driver`, which `XpsPrintTicket` also reads). `XpsEasyPrint.*` puts it behind
`network::remote::IEasyPrintDriver` and prints a job with `build_xps_job` and the job's own ticket.

## Tests

`tests/XpsTest.cpp` (run with `tests/run_host_tests.sh XpsTest`) builds packages with `media::ZipWriter` in both dialects, whole and in
pieces, and checks pixels against values worked out by hand: fills (exact interiors, half-covered pixels, even-odd and non-zero), every
segment type, strokes (caps, joins, miter limit, dashes, offsets, dots, IsStroked), every brush and tile mode, gradients and their
spread and interpolation, canvases (group opacity, clips, transforms, opacity masks), resources inline and remote, Markup Compatibility,
glyphs (plain and obfuscated fonts, indices, offsets, cluster maps, right to left, simulations, sideways) with the bundled sans face,
ContextColor through a gray profile, print tickets, banded drawing, and damaged input (the package and each XML part cut short or with
bits flipped, tickets, profiles). The printing half decodes the PCL and PostScript jobs it builds (PackBits rows, ASCII85 and
RunLength images) and checks the dots, the PJL and the page device. The driver tests check the DEVMODE's members at their offsets,
its round trip, conversion and every truncation and flipped bit of it, DeviceCapabilities, tickets in UTF-8 and both UTF-16 orders, and
the capabilities document. `tests/PrinterTest.cpp` checks the streamed raster pages, two-sided
and colour jobs, the row halftoner and `SystemPrintService::print_xps`.
