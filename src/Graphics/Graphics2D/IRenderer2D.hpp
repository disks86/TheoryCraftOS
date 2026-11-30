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

// 2D rendering: shapes, images and text onto one render target. Colors are
// 0xAARRGGBB with straight alpha; coordinates are pixels from the top left and
// everything is clipped to the target and the current clip rectangle.
// Implementations: SoftwareRenderer2D (CPU, works everywhere) and, when a GPU
// with a 3D engine is present, the accelerated one picked by SystemGraphics.
#pragma once
#include "Graphics/GraphicsTypes.hpp"

namespace graphics {

class IGraphicsDevice;
class IImage;

enum class BlendMode : uint8_t {
  Replace,  // write the source color as is
  Alpha,    // source over destination using the source alpha
};

// Radii of the four corners of a rounded rectangle, as ellipse half axes in pixels (tl = top left, tr = top
// right, br = bottom right, bl = bottom left). Negative values count as 0; if the radii of two corners on
// one side add up to more than that side, all radii are scaled down together (the CSS rule).
struct CornerRadii {
  float tl_x = 0, tl_y = 0, tr_x = 0, tr_y = 0, br_x = 0, br_y = 0, bl_x = 0, bl_y = 0;
  static constexpr CornerRadii uniform(float r) { return {r, r, r, r, r, r, r, r}; }
};

// Border widths in pixels, one per side.
struct EdgeWidths {
  uint32_t top = 0, right = 0, bottom = 0, left = 0;
  static constexpr EdgeWidths uniform(uint32_t w) { return {w, w, w, w}; }
};

// A rectangle with fractional position and size (the source of a scaled image).
struct RectF {
  float x = 0, y = 0, width = 0, height = 0;
};

// One color stop of a gradient: `offset` 0..1 along the gradient line (clamped, and never less than the
// offset before it), `color` 0xAARRGGBB straight alpha. Colors are interpolated with premultiplied alpha.
struct GradientStop {
  float offset = 0;
  uint32_t color = 0;
};

// An affine map of the plane: (x, y) -> (a x + c y + e, b x + d y + f).
struct Matrix2D {
  float a = 1, b = 0, c = 0, d = 1, e = 0, f = 0;
};

// A colour filter function on straight (not premultiplied) colours, channels 0..1: rgb' = m * rgb + add (m row by row), alpha' = alpha * alpha_scale; results are clamped.
struct ColorTransform {
  float m[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
  float add[3] = {0, 0, 0};
  float alpha_scale = 1;
};

enum class ImageFilter : uint8_t {
  Nearest,   // the texel containing the pixel center
  Bilinear,  // 2x2 texels weighted by distance, alpha-aware, never reading outside the source rectangle
};

// A read-only 8-bit coverage bitmap (0 = nothing, 255 = fully covered), e.g. a rendered glyph. `pitch` is the
// distance between rows in bytes.
struct MaskView {
  ConstByteView coverage;
  uint32_t width = 0, height = 0, pitch = 0;
  bool valid() const { return width && height && pitch >= width && coverage.size() >= uint64_t{pitch} * height; }
};

constexpr uint32_t kMaxGradientStops = 32;  // further stops are ignored
constexpr uint32_t kMaxClipDepth = 32;
constexpr uint32_t kMaxLayerDepth = 8;

class IRenderer2D;

// One device a renderer draws on (IRenderer2D::device_view): `units` draws on it alone, in the renderer's own coordinates (its clip and blend in force);
// `device` is that device's renderer, where unit (x, y) is pixel (units_to_device(x - origin_x, percent), units_to_device(y - origin_y, percent)).
struct DeviceView {
  IRenderer2D* units = nullptr;
  IRenderer2D* device = nullptr;
  uint32_t percent = 100;
  int32_t origin_x = 0, origin_y = 0;
};

class IRenderer2D {
 public:
  virtual const char* name() const = 0;
  // True if the drawing is done by a GPU rather than the CPU.
  virtual bool accelerated() const = 0;
  virtual Extent2D extent() const = 0;
  // True if this renderer is best given gradients as plain stops (hints written out as a few extra stops, a repeat unrolled, a conic one as wedges): it draws those on the GPU
  // but has no exact per-pixel gradient of its own. The CPU renderer says no, and callers that can color pixels themselves exactly then do.
  virtual bool gradients_as_stops() const { return false; }

  virtual void set_clip(const Rect2D& clip) = 0;
  virtual void reset_clip() = 0;
  virtual void set_blend(BlendMode mode) = 0;

  virtual void clear(uint32_t color) = 0;
  virtual void put_pixel(int32_t x, int32_t y, uint32_t color) = 0;
  virtual void draw_line(int32_t x0, int32_t y0, int32_t x1, int32_t y1, uint32_t color) = 0;
  virtual void fill_rect(const Rect2D& rect, uint32_t color) = 0;
  virtual void draw_rect(const Rect2D& rect, uint32_t color) = 0;  // 1 pixel outline
  virtual void fill_circle(int32_t cx, int32_t cy, uint32_t radius, uint32_t color) = 0;
  virtual void fill_triangle(Vec2 a, Vec2 b, Vec2 c, uint32_t color) = 0;
  // Copies `source_rect` of `source` (0xAARRGGBB through source.decode) with its top left at (x, y).
  virtual void draw_image(const Surface& source, const Rect2D& source_rect, int32_t x, int32_t y) = 0;
  // Fixed 8x16 font, UTF-8 text (the characters Font8x16::glyph_of has; others show as '?'), no wrapping; '\n' is not interpreted. Background pixels are left alone.
  virtual void draw_text(int32_t x, int32_t y, const char* text, uint32_t color) = 0;

  // ---- Pixel-engine primitives -------------------------------------------------------------------------
  // Anti-aliased edges (rounded rectangles, masks, gradients) are coverage-weighted alpha: with
  // BlendMode::Replace there is no anti-aliasing, a pixel is written when its coverage is at least half.
  // Everything below honours the clip rectangle, the clip stack and the current layer.

  // Fills a rectangle whose corners are quarter ellipses. Straight edges are pixel exact; curved edges are
  // anti-aliased (pixel-center distance to the curve).
  virtual void fill_rounded_rect(const Rect2D& rect, const CornerRadii& radii, uint32_t color) = 0;
  // Draws the border of a rounded rectangle: the area between `outer` and the rectangle inset by `widths`
  // (whose corner radii are the outer ones minus the adjacent widths, at least 0). Sides may differ.
  virtual void stroke_rounded_rect(const Rect2D& outer, const CornerRadii& radii, const EdgeWidths& widths,
                                   uint32_t color) = 0;
  // The glyph blit: `source_rect` of `mask` tinted with `color` (its alpha scales the coverage), top left at
  // (x, y). Fully covered pixels of an opaque color are written directly.
  virtual void draw_mask(const MaskView& mask, const Rect2D& source_rect, int32_t x, int32_t y, uint32_t color) = 0;
  // draw_mask for a glyph: `id` names the bitmap (the same id is always the same pixels), so a renderer may keep it between calls and need not be given it again to
  // draw it; the pixels are `mask` as they are. The default draws the mask.
  virtual void draw_glyph(uint64_t id, const MaskView& mask, int32_t x, int32_t y, uint32_t color) {
    (void)id;
    draw_mask(mask, Rect2D{0, 0, mask.width, mask.height}, x, y, color);
  }
  // Draws `source_rect` of `source` stretched over `dest`. Pixel centers of `dest` map linearly into
  // `source_rect`; samples never leave the rectangle (clamped at its edges).
  virtual void draw_image_scaled(const Surface& source, const RectF& source_rect, const Rect2D& dest, ImageFilter filter) = 0;
  // Draws `source_rect` of `source` under `m`: a point (x, y) of the rectangle, measured from its top left corner in source pixels, lands at
  // m(x, y) on the target. Pixel centers of the target map back through the inverse into the rectangle (samples never leave it; a pixel whose
  // center falls outside the transformed rectangle is not drawn, so the edges are not anti-aliased). Rotation, skew and scaling in one pass,
  // done by the GPU's texture units where there is one. Returns false, with nothing drawn, when this renderer cannot do it (the default;
  // the device renderer under a layer's opacity, or without textures) or `m` is not invertible: the caller then resamples itself.
  virtual bool draw_image_transformed(const Surface& source, const Rect2D& source_rect, const Matrix2D& m, ImageFilter filter) {
    (void)source, (void)source_rect, (void)m, (void)filter;
    return false;
  }

  // Fills `area` with copies of `tile` (all of the surface), the pattern repeating in both directions: each copy is `cell_w` x `cell_h` pixels (the tile stretched by
  // nearest sampling, so equal sizes are the tile's own pixels), and the top left of one copy is at (origin_x, origin_y). Alpha blended like draw_image. Returns false, with
  // nothing drawn, when this renderer cannot (the default; the device renderer under a layer's per-shape opacity, or without textures): the caller draws the copies itself.
  virtual bool draw_image_tiled(const Surface& tile, int32_t origin_x, int32_t origin_y, uint32_t cell_w, uint32_t cell_h, const Rect2D& area) {
    (void)tile, (void)origin_x, (void)origin_y, (void)cell_w, (void)cell_h, (void)area;
    return false;
  }
  // Offscreen groups. begin_group() starts a transparent picture covering `bounds` (target coordinates, clipped to the target): everything drawn until
  // the matching end_group() is drawn into it, with the same coordinates and the clip stack of the group alone (pushes left open are dropped), and
  // nothing reaches the target. end_group() then lays the picture over the target: a point (x, y) of it, in the coordinates it was drawn in, lands at
  // m(x, y), filtered by `filter`, the whole thing at `opacity` (0..255), inside the clip in force at begin_group(). Groups nest.
  // begin_group() returns false, with nothing started, when this renderer cannot (the default: no offscreen targets, too deep, out of memory,
  // or a layer's per-shape opacity is open); end_group() is called if and only if it returned true, and returns false if the picture could not be put on the target.
  virtual bool begin_group(const Rect2D& bounds) {
    (void)bounds;
    return false;
  }
  virtual bool end_group(const Matrix2D& m, uint8_t opacity, ImageFilter filter) {
    (void)m, (void)opacity, (void)filter;
    return false;
  }
  // Filters on a group's picture, done by the GPU. supports_group_filters() says whether this renderer has them; if so, begin_filter_group() is begin_group() for a
  // picture that is filtered: its bounds are not cut by the clip in force (a blur reads around what shows) and its own clip is its bounds alone; the clip applies when end_group()
  // lays the result over the target. Between the drawing and end_group(), group_blur() blurs the picture (a Gaussian of standard deviation `sigma` pixels, made of box blurs;
  // outside the picture is transparent) and group_color() applies a colour function; each returns false if it could not (the picture is then unfiltered at that step).
  virtual bool supports_group_filters() const { return false; }
  virtual bool begin_filter_group(const Rect2D& bounds) {
    (void)bounds;
    return false;
  }
  virtual bool group_blur(float sigma) {
    (void)sigma;
    return false;
  }
  virtual bool group_color(const ColorTransform& t) {
    (void)t;
    return false;
  }
  // A drop shadow: the picture's alpha moved by (dx, dy) whole pixels, blurred (as group_blur does, sigma pixels) and tinted with `color` (0xAARRGGBB, its alpha scales the
  // shadow), put under the picture.
  virtual bool group_drop_shadow(int32_t dx, int32_t dy, float sigma, uint32_t color) {
    (void)dx, (void)dy, (void)sigma, (void)color;
    return false;
  }
  // Erases the coverage of a rounded rectangle (anti-aliased like fill_rounded_rect) from a filter group's picture: what was there is multiplied by one minus the coverage.
  virtual bool group_cut_out(const Rect2D& rect, const CornerRadii& radii) {
    (void)rect, (void)radii;
    return false;
  }

  // Fills `rect` with a gradient along the line from `from` to `to` (pixel coordinates; stops at 0 and 1 are
  // at those points, the ends extend as flat color). Stops must be sorted by offset; at most
  // kMaxGradientStops are used; no stops draws nothing; one stop is a flat fill.
  virtual void fill_linear_gradient(const Rect2D& rect, Vec2 from, Vec2 to, ArrayView<const GradientStop> stops) = 0;
  // Fills `rect` with an elliptical gradient: offset 1 is the ellipse around `center` with half axes
  // `radii` (both must be positive, else the last stop's color fills).
  virtual void fill_radial_gradient(const Rect2D& rect, Vec2 center, Vec2 radii, ArrayView<const GradientStop> stops) = 0;

  // Fills `rect` with a conic (angular) gradient around `center`: the color at the angle that is `offset` turns clockwise from a start `start_turns` turns clockwise from straight up is
  // found between the samples either side of it (linearly). Samples are sorted by offset, run from 0 to 1, and two with the same offset make a hard edge; any number up to 4096 is
  // used. Returns false, with nothing drawn, when this renderer cannot (the default): the caller colors the pixels itself.
  virtual bool fill_conic_gradient(const Rect2D& rect, Vec2 center, float start_turns, ArrayView<const GradientStop> samples) {
    (void)rect, (void)center, (void)start_turns, (void)samples;
    return false;
  }

  // Clip stack. The effective clip is set_clip()'s rectangle intersected with every pushed entry (set_clip
  // and reset_clip do not touch the pushed ones). Every push is matched by one pop_clip(), whatever it
  // returns. The return value is true when the clip is exact; false when it had to be approximated or could
  // not be honoured as asked (the push still happened): out of memory or stack depth, or - on the device
  // renderer - a rounded or mask clip, which only becomes its bounding rectangle there.
  virtual bool push_clip_rect(const Rect2D& rect) = 0;
  virtual bool push_clip_rounded_rect(const Rect2D& rect, const CornerRadii& radii) = 0;
  // Clip to the coverage of `mask` placed with its top left at (x, y); outside the mask nothing is drawn.
  virtual bool push_clip_mask(const MaskView& mask, int32_t x, int32_t y) = 0;
  virtual void pop_clip() = 0;

  // Group opacity: everything drawn until pop_layer() is composited onto what is below as one unit with
  // `opacity` (0..255), clipped to `bounds` and to the clip in force at the push. Layers nest; the clip
  // stack is private to a layer (pushes left open are dropped by pop_layer). True when exact; false when the
  // content could not be isolated (software: out of memory or depth, drawn straight onto the parent without
  // opacity; device: no offscreen targets, so each shape is drawn with the opacity itself, which differs
  // only where shapes overlap).
  virtual bool push_layer(const Rect2D& bounds, uint8_t opacity) = 0;
  virtual void pop_layer() = 0;

  // Scroll blit: copies the pixels of `source` so that its top left lands at (dest_x, dest_y) in the current
  // target, overlap safe. Limited by the clip rectangle (not by masks), ignores blend mode and opacity. The
  // device renderer has to read the frame back to do it (and returns false if that fails): use it sparingly there.
  // Returns true if the pixels were copied (also when the clip leaves nothing to copy).
  virtual bool copy_rect(const Rect2D& source, int32_t dest_x, int32_t dest_y) = 0;

  // Draws `source` of an image that lives on a graphics device, where it is, without the pixels passing through the CPU: false (and nothing drawn) unless this renderer draws on
  // that very device, the image can be sampled, or a layer's opacity is open. The image must be complete (no queued work) and stay valid until the call returns. The pixels are
  // composed like draw_image's (the current clip and blend mode).
  virtual bool draw_device_image(IGraphicsDevice& owner, IImage& image, const Rect2D& source, int32_t x, int32_t y) {
    (void)owner, (void)image, (void)source, (void)x, (void)y;
    return false;
  }
  // The same, `source` stretched over `dest` (a scaled desktop drawing a picture made at 1x): the same conditions, false and nothing drawn otherwise.
  // `rows_up`: the image's first row is the picture's bottom one (an OpenGL picture); `source` is in the picture's coordinates, top row first, either way.
  virtual bool draw_device_image_scaled(IGraphicsDevice& owner, IImage& image, const Rect2D& source, const Rect2D& dest, ImageFilter filter, bool rows_up = false) {
    (void)owner, (void)image, (void)source, (void)dest, (void)filter, (void)rows_up;
    return false;
  }

  // Retained layers: pictures the renderer keeps from frame to frame, under a key the caller picks (unique to its content: a page view), so that content
  // which changes in a small part (a video playing in a page) is not drawn whole every frame. begin_retained() starts drawing into the layer `key`
  // covering `bounds` (target coordinates; drawing uses the same coordinates, with the clip stack of the layer alone), clipped to `update`: only that
  // part is drawn again, the rest keeps what it had. When the layer is new to the renderer, or its size changed, or it had to be dropped (the renderer
  // keeps a few, the least recently used goes first), its pixels are undefined: `*fresh` is then true and the clip is all of `bounds`, so the caller must
  // draw everything. Nothing reaches the target until draw_retained() lays the layer's pixels, as they are (no blending: draw opaque content), at
  // `bounds` inside the current clip. Layers do not nest (and are not begun inside a group or layer). begin_retained() returns false, with nothing
  // started, when this renderer cannot (the default; the caller draws straight onto the target); end_retained() is called if and only if it returned
  // true. draw_retained() returns false if the layer is not there with that size (draw it first).
  virtual bool begin_retained(uint64_t key, const Rect2D& bounds, const Rect2D& update, bool* fresh) {
    (void)key, (void)bounds, (void)update;
    *fresh = false;
    return false;
  }
  virtual void end_retained() {}
  virtual bool draw_retained(uint64_t key, const Rect2D& bounds) {
    (void)key, (void)bounds;
    return false;
  }

  // HiDPI: how many device pixels one unit of this renderer's coordinates is, in percent (a ScaledRenderer2D's scale; 100 for the others; the mapping
  // is Graphics/DeviceScale.hpp's), and the renderer that draws in those device pixels, with this one's clip and blend in force (itself at 100).
  // Pictures that were made at the device's resolution (a program that draws at the desktop's scale) are drawn there 1:1 instead of being enlarged.
  virtual uint32_t scale_percent() const { return 100; }
  virtual IRenderer2D& device() { return *this; }
  // Monitors at different scales: the desktop is drawn on several devices at once (MultiScaleRenderer2D), each its own density. A picture made at a
  // device's resolution goes on each view's `device` (1:1 where its scale is the view's, else through the view's `units` renderer). One view (this
  // renderer and its device) for the others.
  virtual uint32_t device_views() { return 1; }
  virtual bool device_view(uint32_t index, DeviceView* out) {
    if (index != 0) return false;
    *out = DeviceView{this, &device(), scale_percent(), 0, 0};
    return true;
  }

  // Makes everything drawn so far visible.
  virtual void present() = 0;
  // Copies what has been drawn into the frame so far (before present()) into `out`: extent().width * height pixels, 0xAARRGGBB, row after row.
  // False when this renderer cannot read its frame back (and `out` is left as it was). For screen sharing: slow on a device, use sparingly.
  virtual bool read_frame(ArrayView<uint32_t> out) { (void)out; return false; }

 protected:
  constexpr IRenderer2D() = default;
  ~IRenderer2D() = default;
};

}  // namespace graphics
