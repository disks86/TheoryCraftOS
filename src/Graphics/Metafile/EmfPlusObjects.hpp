/*
 * TheoryCraftOS - a minimal UEFI x86_64 operating system.
 * Copyright (C) 2026 Christopher Schaefer
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU Affero General Public License as published
 * by the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU Affero General Public License for more details.
 *
 * You should have received a copy of the GNU Affero General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

// The graphics objects of EMF+ (MS-EMFPLUS 2.2.1), decoded from their serialized form (EmfPlusObject records, the GDI+ caches of RDP):
// brushes (solid, hatch, texture, path gradient, linear gradient, with every optional field), pens (every EmfPlusPenOptionalData field),
// paths (float, 16-bit and relative EmfPlusPointR points; plain and run-length encoded point types), regions (every node type), images
// (bitmaps in every pixel format, compressed bitmaps through the decoders of Media/ImageCodecs.hpp: PNG, JPEG, GIF, BMP, TIFF, ...; and
// metafiles, kept to be played when drawn), fonts, string formats, image attributes and custom line caps.
// Every parser reads untrusted input through a ByteReader and fails (returns false) on anything cut short or out of range.
#pragma once
#include "Graphics/Metafile/Paint.hpp"
#include "Graphics/Metafile/Stroke.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/ByteStream.hpp"
#include "Utility/String.hpp"
#include "Utility/UniquePointer.hpp"

namespace graphics::metafile::emfplus {

// ObjectType (2.1.1.21).
enum ObjectType : uint8_t {
  kObjectInvalid = 0, kObjectBrush = 1, kObjectPen = 2, kObjectPath = 3, kObjectRegion = 4, kObjectImage = 5, kObjectFont = 6, kObjectStringFormat = 7,
  kObjectImageAttributes = 8, kObjectCustomLineCap = 9
};
// BrushType (2.1.1.3).
enum BrushType : uint32_t { kBrushSolid = 0, kBrushHatch = 1, kBrushTexture = 2, kBrushPathGradient = 3, kBrushLinearGradient = 4 };
// BrushData flags (2.1.2.1).
constexpr uint32_t kBrushDataPath = 0x01, kBrushDataTransform = 0x02, kBrushDataPresetColors = 0x04, kBrushDataBlendFactorsH = 0x08,
                   kBrushDataBlendFactorsV = 0x10, kBrushDataFocusScales = 0x40, kBrushDataIsGammaCorrected = 0x80, kBrushDataDoNotTransform = 0x100;
// PenData flags (2.1.2.7).
constexpr uint32_t kPenTransform = 0x01, kPenStartCap = 0x02, kPenEndCap = 0x04, kPenJoin = 0x08, kPenMiterLimit = 0x10, kPenLineStyle = 0x20,
                   kPenDashedLineCap = 0x40, kPenDashedLineOffset = 0x80, kPenDashedLine = 0x100, kPenNonCenter = 0x200, kPenCompoundLine = 0x400,
                   kPenCustomStartCap = 0x800, kPenCustomEndCap = 0x1000;
// UnitType (2.1.1.32).
enum Unit : uint32_t { kUnitWorld = 0, kUnitDisplay = 1, kUnitPixel = 2, kUnitPoint = 3, kUnitInch = 4, kUnitDocument = 5, kUnitMillimeter = 6 };
// PathPointType (2.1.1.22) and its flags (2.1.2.6).
constexpr uint8_t kPointStart = 0, kPointLine = 1, kPointBezier = 3, kPointTypeMask = 0x07, kPointDashMode = 0x10, kPointMarker = 0x20, kPointClose = 0x80;
// RegionNodeDataType (2.1.1.26).
constexpr uint32_t kNodeAnd = 1, kNodeOr = 2, kNodeXor = 3, kNodeExclude = 4, kNodeComplement = 5, kNodeRect = 0x10000000, kNodePath = 0x10000001,
                   kNodeEmpty = 0x10000002, kNodeInfinite = 0x10000003;
// MetafileDataType (2.1.1.20).
enum MetafileType : uint32_t { kMetafileWmf = 1, kMetafileWmfPlaceable = 2, kMetafileEmf = 3, kMetafileEmfPlusOnly = 4, kMetafileEmfPlusDual = 5 };

constexpr uint32_t kGraphicsVersionSignature = 0xDBC01;
constexpr uint64_t kMaxPoints = 1u << 20;   // points in a path (a guard against absurd counts)

// A 32-bit IEEE float as the record has it.
inline double read_float(ByteReader& r) {
  const float f = __builtin_bit_cast(float, r.le32());
  return f == f ? static_cast<double>(f) : 0.0;
}
// EmfPlusARGB is stored blue, green, red, alpha: as a little-endian 32-bit value it is 0xAARRGGBB.
inline uint32_t read_argb(ByteReader& r) { return r.le32(); }
// EmfPlusGraphicsVersion: the metafile signature in the top 20 bits.
inline bool read_version(ByteReader& r) { return (r.le32() >> 12) == kGraphicsVersionSignature && r.ok(); }
[[nodiscard]] bool read_matrix(ByteReader& r, Matrix* m);

// A path in world units: points and their PathPointType bytes.
struct Path {
  explicit Path(allocators::IAllocator& allocator) : points(allocator), types(allocator) {}
  List<PointF> points;
  List<uint8_t> types;
  [[nodiscard]] bool copy_from(const Path& other) {
    points.clear(), types.clear();
    return points.append(other.points.view()) && types.append(other.types.view());
  }
};
[[nodiscard]] bool parse_path(ByteReader& r, Path* out);
// The point formats of the drawing records: `compressed` 16-bit integers, `relative` EmfPlusPointR (each relative to the previous point),
// else floats.
[[nodiscard]] bool read_points(ByteReader& r, uint32_t count, bool compressed, bool relative, List<PointF>* out);
[[nodiscard]] bool read_rects(ByteReader& r, uint32_t count, bool compressed, List<RectF>* out);
// Flattens a path through `m` to device polygons (Bezier runs of three points after each anchor).
[[nodiscard]] bool flatten_path(const Path& path, const Matrix& m, double tolerance, Polygons* out);

struct Region {
  struct Node {
    uint32_t type = kNodeEmpty;
    RectF rect;
    uint32_t path = 0;            // into paths (kNodePath)
    uint32_t left = 0, right = 0; // into nodes (the combining types)
  };
  explicit Region(allocators::IAllocator& allocator) : nodes(allocator), paths(allocator) {}
  List<Node> nodes;   // nodes[0] is the root
  List<UniquePointer<Path>> paths;
};
[[nodiscard]] bool parse_region(ByteReader& r, allocators::IAllocator& allocator, Region* out);

// A picture: a bitmap decoded to premultiplied pixels, or a metafile kept as it came.
struct Image {
  explicit Image(allocators::IAllocator& allocator) : bitmap(allocator), metafile(allocator) {}
  bool is_metafile = false;
  Bitmap bitmap;
  uint32_t metafile_type = 0;
  ByteBuffer metafile;
  // The picture's size in its own units (pixels; for a metafile, those of its frame as the player sees it).
  uint32_t width = 0, height = 0;
};
[[nodiscard]] bool parse_image(ByteReader& r, allocators::IAllocator& allocator, Image* out);
// The pixels of an EmfPlusBitmap of PixelFormat `format` (rows of `stride` bytes; a negative stride means bottom-up) with `palette`.
[[nodiscard]] bool decode_pixels(ConstByteView data, uint32_t width, uint32_t height, int32_t stride, uint32_t format, ArrayView<const uint32_t> palette,
                                 Bitmap* out);

struct CustomCap {
  explicit CustomCap(allocators::IAllocator& allocator) : shape(allocator) {}
  CapShape shape;   // the geometry in cap units (an adjustable arrow as its polygon)
  bool arrow = false;
};
[[nodiscard]] bool parse_custom_cap(ByteReader& r, allocators::IAllocator& allocator, CustomCap* out);

struct Brush {
  explicit Brush(allocators::IAllocator& allocator) : blend(allocator), blend_v(allocator), surround(allocator), boundary(allocator), boundary_path(allocator) {}
  uint32_t type = kBrushSolid;
  uint32_t flags = 0, wrap = 0;
  uint32_t color = 0xFF000000u;   // solid; hatch foreground; linear start; path centre
  uint32_t color2 = 0;            // hatch background; linear end
  uint32_t hatch = 0;
  Matrix transform;
  RectF rect;                     // linear
  List<BlendStop> blend;          // blend factors (horizontal) or preset colours
  List<BlendStop> blend_v;        // vertical blend factors
  bool presets = false;
  PointF centre;                  // path gradient
  List<uint32_t> surround;
  List<PointF> boundary;          // path gradient boundary points, or
  Path boundary_path;             // its boundary path (kBrushDataPath)
  double focus_x = 0, focus_y = 0;
  UniquePointer<Image> texture;
};
[[nodiscard]] bool parse_brush(ByteReader& r, allocators::IAllocator& allocator, Brush* out);

struct Pen {
  explicit Pen(allocators::IAllocator& allocator) : dashes(allocator), compound(allocator), brush(allocator) {}
  uint32_t flags = 0, unit = kUnitWorld;
  double width = 1;
  Matrix transform;
  uint8_t start_cap = kCapFlat, end_cap = kCapFlat, dash_cap = kCapFlat, join = kJoinMiter;
  double miter_limit = 10;
  uint32_t line_style = 0;   // LineStyle: solid, dash, dot, dash dot, dash dot dot, custom
  double dash_offset = 0;
  List<double> dashes;       // the custom pattern, in widths
  uint32_t alignment = 0;    // PenAlignment: center, inset, (left, outset, right)
  List<double> compound;
  UniquePointer<CustomCap> custom_start, custom_end;
  Brush brush;
};
[[nodiscard]] bool parse_pen(ByteReader& r, allocators::IAllocator& allocator, Pen* out);

struct Font {
  explicit Font(allocators::IAllocator& allocator) : family(allocator) {}
  double em_size = 12;
  uint32_t unit = kUnitPoint;
  uint32_t style = 0;   // FontStyle flags: bold 1, italic 2, underline 4, strikeout 8
  String family;        // UTF-8
};
[[nodiscard]] bool parse_font(ByteReader& r, Font* out);

struct StringFormat {
  explicit StringFormat(allocators::IAllocator& allocator) : tabs(allocator), ranges(allocator) {}
  uint32_t flags = 0, language = 0, alignment = 0, line_alignment = 0, digit_substitution = 0, digit_language = 0;
  double first_tab = 0;
  uint32_t hotkey = 0;   // HotkeyPrefix: none, show, hide
  double leading = 0, trailing = 0, tracking = 1;
  uint32_t trimming = 0;
  List<double> tabs;
  List<uint32_t> ranges;   // first, length pairs
};
[[nodiscard]] bool parse_string_format(ByteReader& r, StringFormat* out);

struct ImageAttributes {
  uint32_t wrap = 4;   // WrapModeClamp
  uint32_t clamp = 0;
  uint32_t object_clamp = 0;
};
[[nodiscard]] bool parse_image_attributes(ByteReader& r, ImageAttributes* out);

}  // namespace graphics::metafile::emfplus
