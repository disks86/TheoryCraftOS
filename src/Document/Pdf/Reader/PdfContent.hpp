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

// Runs content streams (ISO 32000-1, clauses 8 to 11 and annex A): every operator, with form XObjects, patterns, Type 3 glyphs, transparency groups, soft masks
// and optional content. What they draw goes to a Canvas, and the text they show to an ITextSink; either may be missing, so that a page's text can be had
// without painting it.
#pragma once
#include "Document/Pdf/Reader/PdfCanvas.hpp"
#include "Document/Pdf/Reader/PdfColor.hpp"
#include "Document/Pdf/Reader/PdfFont.hpp"
#include "Document/Pdf/Reader/PdfImage.hpp"
#include "Document/Pdf/Reader/PdfShading.hpp"
#include "ObjectContainer/Dictionary.hpp"

namespace document::pdf {

class ITextSink {
 public:
  // One character: its text (may be empty or several characters), and where it is. `m` takes the em square of the glyph to the space the content was run in,
  // and `advance` is how far it reaches along the line, in ems.
  virtual void character(StringView text, const Matrix& m, double advance, double ascent, double descent, bool vertical) = 0;

 protected:
  ~ITextSink() = default;
};

// Says which optional content is to be seen.
class IVisibility {
 public:
  virtual bool visible(const Object& optional_content) = 0;

 protected:
  ~IVisibility() = default;
};

class ICancel {
 public:
  virtual bool cancelled() const = 0;

 protected:
  ~ICancel() = default;
};

// What the pages of a document have in common: fonts, glyphs already drawn, pictures already decoded.
class ContentCache {
 public:
  static constexpr uint64_t kMaxGlyphBytes = 16u << 20, kMaxImageBytes = 96u << 20;
  explicit ContentCache(File& file) : file_(file), substitutes_(file.allocator()), fonts_(file.allocator()), strikes_(file.allocator()), images_(file.allocator()) {}

  // One font at one size and angle: the glyphs drawn so far.
  struct Strike {
    explicit Strike(allocators::IAllocator& allocator) : glyphs(allocator) {}
    const Font* font = nullptr;
    float m[4] = {};
    ::Dictionary<uint64_t, SharedPointer<Mask>> glyphs;   // the mask's rectangle is relative to the glyph's origin
  };
  // Null if memory ran out.
  SharedPointer<Font> font(const Object& object);
  Strike* strike(const Font* font, const Matrix& m);
  void keep(Strike* strike, uint64_t key, const SharedPointer<Mask>& mask);
  SharedPointer<Bitmap> image(const Object& object, const Dictionary* resources, uint32_t width, uint32_t height, bool* no_memory);

 private:
  struct FontEntry {
    Object object;   // (keeps what the key points to)
    SharedPointer<Font> font;
  };
  struct ImageEntry {
    Object object;
    uint32_t width = 0, height = 0;
    SharedPointer<Bitmap> bitmap;   // null: it cannot be shown
    uint64_t used = 0;
  };
  File& file_;
  SubstituteFonts substitutes_;
  List<FontEntry> fonts_;
  List<UniquePointer<Strike>> strikes_;
  uint64_t glyph_bytes_ = 0;
  List<ImageEntry> images_;
  uint64_t image_bytes_ = 0, clock_ = 0;
};

class ContentRunner {
 public:
  ContentRunner(File& file, ContentCache& cache, Canvas* canvas, ITextSink* text, IVisibility* visibility, const ICancel* cancel);

  // The content of a page: one stream or an array of them. `m` takes its space to pixels.
  void run_page(const Object& contents, const Object& resources, const Matrix& m);
  // The appearance of an annotation, fitted into its rectangle (12.5.5).
  void run_appearance(const Object& form, const double (&rect)[4], const Matrix& m);
  // Content made up for a page, in its space.
  void run_content(ConstByteView content, const Object& resources, const Matrix& m, Blend blend, double alpha);
  // Memory ran out, or something was too big: part of the page is missing.
  bool incomplete() const { return incomplete_; }
  bool cancelled() const { return cancelled_; }

 private:
  static constexpr uint32_t kMaxDepth = 20;         // of content inside content
  static constexpr uint32_t kMaxStates = 512;
  struct Color {
    SharedPointer<ColorSpace> space;
    double components[ColorSpace::kMaxComponents] = {};
    uint32_t rgb = 0;
    Object pattern;
    bool nothing = false;
  };
  struct State {
    Matrix ctm;
    Clip clip;
    SharedPointer<Mask> soft_mask;
    double fill_alpha = 1, stroke_alpha = 1;
    Blend blend = Blend::Normal;
    Color fill, stroke;
    double line_width = 1, miter_limit = 10, dash_offset = 0;
    xps::LineCap cap = xps::LineCap::Flat;
    xps::LineJoin join = xps::LineJoin::Miter;
    double dashes[32] = {};
    uint32_t dash_count = 0;
    SharedPointer<Font> font;
    double font_size = 1, character_space = 0, word_space = 0, scale = 1, leading = 0, rise = 0;
    uint32_t text_mode = 0;
  };
  // What a stream runs in: its resources, and the matrix its patterns go by.
  struct Frame {
    Object resources;
    Matrix base;
    SharedPointer<ColorSpace> device[3];   // what DeviceGray, DeviceRGB and DeviceCMYK are there, once they were asked for
  };

  void run(ConstByteView content, const Object& resources);
  void execute(StringView op, Parser& parser);
  void inline_image(Parser& parser);
  const Object& argument(uint64_t i) const { return i < arguments_.count() ? arguments_[i] : null_; }
  double number(uint64_t i) const { return argument(i).as_number(); }
  Object resource(StringView kind, StringView name);

  void save();
  void restore();
  void set_state(const Dictionary* d);
  void set_soft_mask(const Object& mask);
  void set_space(Color* color, const Object& space);
  void set_color(Color* color);
  void set_device_color(Color* color, uint32_t components);

  PaintState painting(double alpha) const { return {state_.clip, state_.soft_mask, alpha, state_.blend}; }
  void end_path(bool fill, bool stroke, bool nonzero);
  void fill_path(const xps::PathData& path, const Matrix& m, bool nonzero);
  void stroke_path(const xps::PathData& path, const Matrix& path_to_user);
  [[nodiscard]] bool stroke_outline(const xps::PathData& path, const Matrix& path_to_user, xps::Polygons* out);
  void paint(const xps::Polygons& shape, bool nonzero, const Color& color, double alpha);
  void paint(const SharedPointer<Mask>& mask, int32_t x, int32_t y, const Color& color, double alpha);
  // The shading of a color that is one, ready for `clip`, which it may make smaller. Null: it cannot be painted.
  SharedPointer<Shading> pattern_shading(const Color& color, Clip* clip);
  bool is_shading(const Color& color) { return file_.get(color.pattern.as_dictionary(), "PatternType").as_int() == 2; }
  void paint_tiles(const Color& color, double alpha, const Clip& clip);
  void paint_shading(const Object& shading);
  SharedPointer<Shading> shading_of(const Object& object);
  [[nodiscard]] bool clip_shading(const Shading& shading, const Matrix& m, Clip* clip);
  void draw_xobject(const Object& object);
  void draw_form(const Object& form);
  void draw_image(const Object& object, const ConstByteView* raw);
  bool needs_group(const Dictionary* group, const Object& resources);
  bool blends(const Object& resources, uint32_t depth);

  void show(ConstByteView text);
  void show_glyph(const Font::Char& c, const Matrix& glyph_to_user);
  void show_type3(const Font::Char& c, const Matrix& text_to_user);
  SharedPointer<Mask> glyph_mask(const Font::Char& c, const Matrix& glyph_to_device, int32_t* x, int32_t* y);
  void begin_text_clip();
  void end_text();

  // Content inside this content: a form, a pattern's cell, a glyph. It gets a runner of its own, which begins with `initial`.
  UniquePointer<ContentRunner> child(const State& initial, const Object& resources, const Matrix& base);
  void run_child(ContentRunner& child, const Object& stream);
  void clip_box(State* state, const Object& box);
  Matrix matrix_of(const Object& array);

  File& file_;
  ContentCache& cache_;
  allocators::IAllocator& allocator_;
  Canvas* canvas_;
  ITextSink* text_;
  IVisibility* visibility_;
  const ICancel* cancel_;
  const Object null_;
  bool incomplete_ = false, cancelled_ = false;
  uint32_t depth_ = 0;

  State state_;
  List<State> states_;
  Frame frame_;
  List<Object> arguments_;
  xps::PathData path_;
  bool clip_pending_ = false, clip_nonzero_ = true;
  Matrix text_matrix_, line_matrix_;
  SharedPointer<Mask> text_clip_;
  bool colors_locked_ = false;      // the content has no colours of its own: an uncoloured pattern, a glyph that begins with d1
  bool glyph_box_known_ = false;    // d1
  double glyph_box_[4] = {};
  // Marked content.
  struct Mark {
    bool hides = false, has_text = false;
  };
  List<Mark> marks_;
  uint32_t hidden_ = 0;
  String actual_text_;
  bool in_actual_text_ = false, actual_text_given_ = false;
  xps::PathData outline_;
  xps::Polygons shape_;
  Object shading_object_;           // the shading used last, ready made
  SharedPointer<Shading> shading_;
};

}  // namespace document::pdf
