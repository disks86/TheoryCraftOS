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

// The GDI device context the EMF and WMF players draw through: mapping modes, the world transform, pens (cosmetic and geometric, every
// style, cap and join, user styles, inside frame), brushes (solid, hatched, pattern and DIB pattern, mono), fonts (LOGFONT through the font
// engine), palettes, the binary raster operation, background mode and colour, text alignment and justification, arc direction, the
// polygon fill mode, regions (fill, frame, invert, paint), the clip and meta regions, paths (with flatten and widen), bitmaps (every ROP3,
// mask blits, stretch modes with the colour adjustment of HALFTONE, alpha and transparent blits), gradient fills and flood fills.
// Points come in logical units; the reference device's pixels map to the canvas through `device` (begin()). Pixel centres sit on integer
// device coordinates, and GM_COMPATIBLE figures exclude their right and bottom edges, as GDI draws them.
#pragma once
#include "Graphics/Metafile/Canvas.hpp"
#include "Graphics/Metafile/EmfPlusObjects.hpp"
#include "Graphics/Metafile/Metafile.hpp"
#include "Graphics/Metafile/Stroke.hpp"
#include "Graphics/Metafile/Text.hpp"

namespace graphics::metafile::gdi {

// Logical objects.
enum class Kind : uint8_t { None, Pen, Brush, Font, Palette, ColorSpace, Region };

struct Brush {
  explicit Brush(allocators::IAllocator& a) : pattern(a) {}
  uint32_t style = 0;   // BS_SOLID 0, BS_NULL 1, BS_HATCHED 2, BS_PATTERN 3, BS_DIBPATTERN 5, BS_DIBPATTERNPT 6
  uint32_t color = 0;   // COLORREF
  uint32_t hatch = 0;
  Bitmap pattern;
  bool mono = false;    // a monochrome pattern: drawn in the text and background colours
};

struct Pen {
  explicit Pen(allocators::IAllocator& a) : styles(a), brush(a) {}
  uint32_t style = 0;   // PS_* (style, end cap, join, type)
  double width = 0;     // logical units (0: one pixel)
  bool geometric = false;
  List<double> styles;  // PS_USERSTYLE dash and gap lengths
  Brush brush;
};

struct Font {
  explicit Font(allocators::IAllocator& a) : face(a) {}
  int32_t height = 0, width = 0, escapement = 0, orientation = 0, weight = 400;
  bool italic = false, underline = false, strikeout = false;
  uint8_t charset = 0, quality = 0;
  String face;
};

struct Object {
  explicit Object(allocators::IAllocator& a) : pen(a), brush(a), font(a), palette(a), region(a) {}
  Kind kind = Kind::None;
  Pen pen;
  Brush brush;
  Font font;
  List<uint32_t> palette;   // 0x00BBGGRR entries
  uint32_t color_space = 0; // LCS_CSTYPE of a colour space
  List<IRect> region;       // a WMF region, in logical units
};

// A region as rectangles (RGNDATA), in the units it came in.
struct RegionRects {
  explicit RegionRects(allocators::IAllocator& a) : rects(a) {}
  List<IRect> rects;
};
[[nodiscard]] bool parse_region_data(ConstByteView data, RegionRects* out);

// A device-independent bitmap (BITMAPINFO and bits) to premultiplied pixels, top row first. `palette` is the DC's selected palette
// (DIB_PAL_COLORS). `alpha`: keep the fourth byte of 32-bit pixels as (premultiplied) alpha; otherwise the picture is opaque.
// `rows` (0: all) reads only that many scan lines of the bits (SetDIBitsToDevice), the first being scan `first_scan` (bottom-up order).
[[nodiscard]] bool decode_dib(allocators::IAllocator& allocator, ConstByteView bmi, ConstByteView bits, bool pal_colors, ArrayView<const uint32_t> palette,
                              bool alpha, Bitmap* out, bool* top_down = nullptr, uint32_t rows = 0);

struct ColorAdjustment {
  uint16_t values = 0, illuminant = 0, red_gamma = 10000, green_gamma = 10000, blue_gamma = 10000, black = 0, white = 10000;
  int16_t contrast = 0, brightness = 0, colorfulness = 0, tint = 0;
};

class Dc {
 public:
  Dc(allocators::IAllocator& allocator, Canvas& canvas, TextEngine* text);
  Dc(const Dc&) = delete;
  Dc& operator=(const Dc&) = delete;
  ~Dc();

  // `device` maps the reference device's pixels to the canvas; `size_px` and `size_mm` are the reference device's size (for the metric
  // mapping modes); `base_clip` (null: none) bounds every drawing.
  [[nodiscard]] bool begin(const Matrix& device, double width_px, double height_px, double width_mm, double height_mm, const Mask* base_clip, uint32_t handles);

  // The object table.
  [[nodiscard]] bool create(uint32_t index, UniquePointer<Object> object);
  [[nodiscard]] bool select(uint32_t index);   // with the stock objects (0x80000000 | n)
  [[nodiscard]] bool remove(uint32_t index);
  Object* object(uint32_t index);
  // A free slot (WMF, whose objects take the lowest free index).
  int32_t free_slot() const;
  UniquePointer<Object> make_object() { return UniquePointer<Object>::make(allocator_, allocator_); }
  allocators::IAllocator& allocator() const { return allocator_; }

  // State.
  void set_map_mode(uint32_t mode);
  void set_window_org(double x, double y) { s_.window_org = {x, y}; }
  void set_window_ext(double x, double y);
  void set_viewport_org(double x, double y) { s_.viewport_org = {x, y}; }
  void set_viewport_ext(double x, double y);
  void offset_window_org(double x, double y) { s_.window_org = s_.window_org + PointF{x, y}; }
  void offset_viewport_org(double x, double y) { s_.viewport_org = s_.viewport_org + PointF{x, y}; }
  void scale_window_ext(double xn, double xd, double yn, double yd);
  void scale_viewport_ext(double xn, double xd, double yn, double yd);
  void set_world(const Matrix& m) { s_.world = m; }
  void modify_world(const Matrix& m, uint32_t mode);
  void set_graphics_mode(uint32_t mode) { s_.graphics_mode = mode; }
  uint32_t graphics_mode() const { return s_.graphics_mode; }
  void set_text_color(uint32_t c) { s_.text_color = c; }
  void set_bk_color(uint32_t c) { s_.bk_color = c; }
  void set_bk_mode(uint32_t m) { s_.bk_mode = m; }
  void set_text_align(uint32_t a) { s_.text_align = a; }
  void set_fill_mode(uint32_t m) { s_.fill_mode = m; }
  void set_rop2(uint32_t r) { s_.rop2 = r; }
  void set_stretch_mode(uint32_t m) { s_.stretch_mode = m; }
  void set_arc_direction(uint32_t d) { s_.arc_direction = d; }
  void set_miter_limit(double m) { s_.miter_limit = m; }
  void set_brush_origin(int32_t x, int32_t y) { s_.brush_origin_x = x, s_.brush_origin_y = y; }
  void set_layout(uint32_t l) { s_.layout = l; }
  void set_text_justification(int32_t extra, int32_t count) { s_.break_extra = extra, s_.break_count = count; }
  void set_text_character_extra(int32_t extra) { s_.char_extra = extra; }
  void set_color_adjustment(const ColorAdjustment& ca) { s_.adjustment = ca; }
  void set_icm_mode(uint32_t mode) { s_.icm_mode = mode; }
  void set_relabs(uint32_t mode) { s_.relabs = mode; }
  [[nodiscard]] bool save();
  [[nodiscard]] bool restore(int32_t which);   // negative: relative to the top; positive: that level
  void move_to(PointF p);
  PointF position() const { return s_.position; }

  // Drawing (logical coordinates).
  [[nodiscard]] PlayStatus polyline(ArrayView<const PointF> p, bool to);
  [[nodiscard]] PlayStatus polygon(ArrayView<const PointF> p);
  [[nodiscard]] PlayStatus poly_polygon(ArrayView<const PointF> p, ArrayView<const uint32_t> counts);
  [[nodiscard]] PlayStatus poly_polyline(ArrayView<const PointF> p, ArrayView<const uint32_t> counts);
  [[nodiscard]] PlayStatus poly_bezier(ArrayView<const PointF> p, bool to);
  [[nodiscard]] PlayStatus poly_draw(ArrayView<const PointF> p, ArrayView<const uint8_t> types);
  [[nodiscard]] PlayStatus line_to(PointF p);
  // The box figures: Rectangle, Ellipse, RoundRect (corner ellipse `a`), Arc, Chord, Pie and ArcTo (from the radial through `a` to the
  // radial through `z`), the box as left, top, right, bottom.
  enum Shape : uint32_t { kRectangle, kEllipse, kRoundRect, kArc, kChord, kPie, kArcTo };
  [[nodiscard]] PlayStatus shape(Shape kind, double l, double t, double r, double b, PointF a = {}, PointF z = {});
  [[nodiscard]] PlayStatus angle_arc(PointF centre, double radius, double start, double sweep);
  [[nodiscard]] PlayStatus set_pixel(PointF p, uint32_t color);
  [[nodiscard]] PlayStatus flood_fill(PointF p, uint32_t color, uint32_t mode);
  [[nodiscard]] PlayStatus gradient_fill(ArrayView<const PointF> points, ArrayView<const uint32_t> colors, ArrayView<const uint32_t> indexes, uint32_t mode);

  // Regions: `rects` in logical units (device units with `device_units`).
  [[nodiscard]] PlayStatus fill_region(const RegionRects& rects, const Brush* brush);   // null: the selected brush
  [[nodiscard]] PlayStatus frame_region(const RegionRects& rects, const Brush* brush, double w, double h);
  [[nodiscard]] PlayStatus invert_region(const RegionRects& rects);
  [[nodiscard]] PlayStatus select_clip_region(const RegionRects* rects, uint32_t mode, bool device_units);
  [[nodiscard]] PlayStatus clip_rect(double l, double t, double r, double b, bool exclude);
  [[nodiscard]] PlayStatus offset_clip(double dx, double dy);
  [[nodiscard]] PlayStatus set_meta_region();

  // Paths.
  void begin_path();
  void end_path() { s_.in_path = false; }
  void abort_path();
  void close_figure();
  [[nodiscard]] PlayStatus fill_path(bool fill, bool stroke);
  [[nodiscard]] PlayStatus flatten_path();
  [[nodiscard]] PlayStatus widen_path();
  [[nodiscard]] PlayStatus select_clip_path(uint32_t mode);

  // Bitmaps. `dst` is the parallelogram (upper left, upper right, lower left) in logical units; `src` the source rectangle in the
  // picture's pixels. rop4: the foreground ROP3 in bits 16..23 and, for a mask, the background in 24..31.
  [[nodiscard]] PlayStatus blit(const PointF dst[3], const Bitmap* source, const RectF& src, uint32_t rop, const Bitmap* mask = nullptr, PointF mask_at = {});
  [[nodiscard]] PlayStatus alpha_blend(const PointF dst[3], const Bitmap& source, const RectF& src, uint32_t blend);
  [[nodiscard]] PlayStatus transparent_blit(const PointF dst[3], const Bitmap& source, const RectF& src, uint32_t key);
  // SetDIBitsToDevice: the destination is a point; the extent is in device pixels.
  [[nodiscard]] PlayStatus set_dibits(PointF at, const Bitmap& source, const RectF& src);

  // Text: UTF-8, with the advances (logical units, null: the font's), at a reference point; ETO options and rectangle.
  [[nodiscard]] PlayStatus text_out(PointF at, StringView utf8, ArrayView<const double> dx, ArrayView<const double> dy, uint32_t options, const double* rect,
                                    bool glyph_indices, ArrayView<const uint16_t> glyphs, bool update_cp_allowed = true);

  ArrayView<const uint32_t> palette() const;
  Object* selected_palette() const { return s_.palette; }
  uint32_t resolve(uint32_t colorref) const;   // to straight 0xFFRRGGBB

  Matrix logical_to_device() const;   // to the reference device
  Matrix device_to_canvas() const;

 private:
  struct State {
    explicit State(allocators::IAllocator& a) : clip(a), meta(a) {}
    uint32_t map_mode = 1;
    PointF window_org, window_ext{1, 1}, viewport_org, viewport_ext{1, 1};
    Matrix world;
    uint32_t graphics_mode = 1;
    Object* pen = nullptr;
    Object* brush = nullptr;
    Object* font = nullptr;
    Object* palette = nullptr;
    uint32_t text_color = 0, bk_color = 0xFFFFFF, bk_mode = 2, text_align = 0, fill_mode = 1, rop2 = 13, stretch_mode = 1, arc_direction = 1;
    double miter_limit = 10;
    int32_t brush_origin_x = 0, brush_origin_y = 0;
    PointF position;
    uint32_t layout = 0, icm_mode = 1, relabs = 1;
    int32_t break_extra = 0, break_count = 0, char_extra = 0;
    ColorAdjustment adjustment;
    bool has_clip = false, has_meta = false;
    Mask clip, meta;
    bool in_path = false;
  };
  [[nodiscard]] bool copy_state(State* to, const State& from);
  [[nodiscard]] PlayStatus draw(const emfplus::Path& logical, bool fill, bool stroke, bool closed_shape_inside_frame = false, double frame_inset = 0);
  [[nodiscard]] bool append_to_path(const emfplus::Path& logical);
  [[nodiscard]] bool make_paint(const Brush& brush, Paint* paint);
  [[nodiscard]] PlayStatus fill_device(const Polygons& canvas_polys, FillRule rule, const Brush& brush, const Mask* extra = nullptr);
  [[nodiscard]] PlayStatus stroke_lines(const emfplus::Path& path, const Matrix& to_canvas, const Pen& pen);
  [[nodiscard]] bool region_mask(const RegionRects& rects, bool device_units, Mask* out);
  [[nodiscard]] PlayStatus combine_clip(const Mask& shape, uint32_t mode);
  const Mask* effective_clip();
  bool box_device(double* l, double* t, double* r, double* b) const;
  bool ensure_frame_mask(Mask* m, uint8_t value);

  allocators::IAllocator& allocator_;
  Canvas& canvas_;
  TextEngine* text_;
  Matrix device_;
  double width_px_ = 1, height_px_ = 1, width_mm_ = 1, height_mm_ = 1;
  const Mask* base_clip_ = nullptr;
  List<UniquePointer<Object>> table_;
  List<UniquePointer<Object>> zombies_;   // deleted while still selected
  UniquePointer<Object> stock_[20];
  State s_;
  List<UniquePointer<State>> saved_;
  emfplus::Path path_;   // the path bracket, in reference device coordinates
  bool path_valid_ = false;
  Mask effective_;
  bool effective_dirty_ = true;
  Paint paint_;
  Stroker stroker_;
  Polygons polys_, outline_;
  emfplus::Path scratch_;
  Mask mask_;
};

}  // namespace graphics::metafile::gdi
