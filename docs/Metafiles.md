# Metafiles

`src/Graphics/Metafile` plays Windows metafiles: EMF+ (MS-EMFPLUS), EMF (MS-EMF) and WMF (MS-WMF). It draws onto a 32-bit ARGB surface
in its own rasterizer, with text through the font engine (`src/Font`) and images through the image decoders (`src/Media`). The RDP
client uses it for the GDI+ orders (see [RemoteDesktop.md](RemoteDesktop.md)). Any program can use it to show an `.emf`, `.emf+` or
`.wmf` file or an EMF+ record stream.

## Entry points

- `metafile_size(data, &frame)`: the frame of an EMF file (rclFrame, in reference-device pixels) or a placeable WMF file (its bounding
  box at 96 pixels to the inch).
- `play_metafile(allocator, data, canvas, text, to_device, area)`: plays an EMF file, an EMF+ file (EMF with EMF+ comments, dual or
  EMF+ only) or a WMF file. `to_device` maps frame-relative reference pixels onto the canvas; `area` optionally limits drawing.
  Nested metafiles (EMF+ metafile images, GDIC MULTIFORMATS) go four levels deep at most.
- `EmfPlusPlayer`: an EMF+ record player on its own (`records()` for a stream with 12-byte headers, `record()` for one record), with
  `define_object()` and `retarget()` for RDP.

Errors are values (`PlayStatus`: Ok, Corrupt, OutOfMemory, Unsupported). A record that does not parse is skipped and makes the result
Corrupt, but playing goes on with the next record, as GDI+ does. All input is read through bounds-checked readers.

## Pieces

| File | What it does |
|---|---|
| `Geometry.hpp` | Affine matrices, points and rectangles, colour helpers. |
| `Raster.*` | Polygon lists, Bezier flattening, the scanline rasterizer (aliased and 4x4 antialiased coverage, alternate and winding rules), and coverage masks with the set operations and box erosion. |
| `Stroke.*` | Wide lines: joins (miter, bevel, round, miter-clipped), caps (flat, square, round, triangle, anchors, custom), dashes with offsets and caps, compound lines. |
| `Paint.*` | Paint sources: solid, the 53 hatch styles, textures (every wrap mode, nearest, bilinear, bicubic and box filters), linear and path gradients with blend factors and preset colours, gamma-correct blending. |
| `Canvas.*` | The surface with clip, compositing (source-over or copy), ROP2 and ROP3 blits, damage tracking. |
| `EmfPlusObjects.*` | Parsers for every EMF+ object: brush, pen, path, region, image (bitmaps of every pixel format, compressed images, metafiles), font, string format, image attributes, custom line caps. |
| `EmfPlusPlayer.*` | Every EMF+ record type, the object table (with objects continued across records), state, containers, transforms, page units, clipping, and the terminal server records. |
| `Effects.*` | The 11 image effects of EmfPlusSerializableObject (blur, sharpen, tint, red-eye, colour matrix, colour lookup table, brightness and contrast, hue, saturation and lightness, levels, colour balance, colour curve). |
| `Text.*` | Font selection, shaping, outlines, and the layout DrawString needs: wrapping, tabs, alignment, hotkey prefixes, trimming with an ellipsis, line limits. |
| `Gdi.*` | A GDI device context: the object table with the stock objects, mapping modes, world transforms, paths, regions, clipping (meta region too), the shapes, bitmaps (DIBs of every format, including RLE, JPEG and PNG), StretchBlt modes, AlphaBlend, TransparentBlt, GradientFill, text out, palettes. |
| `Emf.cpp` | The EMF player: every record type 1 to 122, EMF+ comments (dual and EMF+ only files, GetDC), MULTIFORMATS comments. |
| `Wmf.cpp` | The WMF player: the placeable header and every META_ record. |

## Rendering rules

- EMF+ coordinates go world, then world transform, then container transforms, then page unit and scale, then the device. With
  PixelOffsetMode none (the default) pixel centres sit on integer device coordinates, as in GDI+; Half and HighQuality move them by
  half a pixel.
- GDI rectangles in GM_COMPATIBLE leave out the right and bottom edge; pens are centred on the outline (PS_INSIDEFRAME inside it).
- Antialiasing follows SetAntiAliasMode (EMF+) and is off for GDI records, as in GDI.

## Open gaps

- EMR_GLSRECORD and EMR_GLSBOUNDEDRECORD (OpenGL metafile records) return Unsupported. They need an OpenGL renderer that can draw into
  a metafile canvas.
- ICM: EMR_SETICMPROFILEA/W and EMR_COLORMATCHTOPROFILEW with embedded profiles, and colour spaces other than sRGB, return
  Unsupported. There is no colour management engine to convert with. sRGB and the calibrated-RGB default pass through.
- The image effects' formulas follow the GDI+ documentation where MS-EMFPLUS gives none (blur radius as a Gaussian, sharpen as an
  unsharp mask, red-eye inside the areas given). They were not compared pixel for pixel with Windows, which was not available.
- PenAlignment: only center and inset are drawn as specified. Left, outset and right are drawn as center (GDI+ treats them this way for
  most shapes).
- The vertical blend of a linear gradient (BrushDataBlendFactorsV) is parsed but not applied. GDI+ itself does not apply it to
  linear gradients.
- Glyph indices (EmfPlusDrawDriverString without the CmapLookup flag, ETO_GLYPH_INDEX) refer to the bundled font chosen for the face name.
  They are the writer's glyphs only when the same font is installed.

## Tests

`tests/MetafileTest.cpp` (`tests/run_host_tests.sh MetafileTest`, with ASan and UBSan) writes EMF+ records, EMF files and WMF files from
the specifications and compares the pixels with values worked out from the definitions:

- rectangles by pixel centre;
- antialiased coverage from the covered area;
- world transforms in both orders, rotation and page units by arithmetic;
- clips with every combine mode and with save and restore;
- paths, pens and regions by set operations;
- continued objects;
- linear gradients against their formula, and hatches by row;
- bitmaps, a BMP through the decoders, and a colour-matrix effect;
- ellipses by distance from the centre, and pies by quadrant;
- containers;
- SetTSGraphics and SetTSClip, with and without the RDP prefix and compressed;
- DrawString text inside its layout box;
- EMF: Rectangle with and without a pen, mapping modes, StretchDIBits, dual files with GetDC, clip rectangles and paths;
- a placeable WMF.

Then every EMF+ record is cut short at every length, and the streams and files are played with random bit flips. The sanitizers check
that nothing is read or written out of bounds and that nothing leaks.
