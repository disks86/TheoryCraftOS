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

// The EMF+ record player (MS-EMFPLUS 2.3): every record type of the specification, played into a Canvas.
//  - The object table (64 slots) with objects continued across records.
//  - Drawing: Clear, FillRects, DrawRects, FillPolygon, DrawLines, FillEllipse, DrawEllipse, FillPie, DrawPie, DrawArc, FillRegion,
//    FillPath, DrawPath, FillClosedCurve, DrawClosedCurve, DrawCurve, DrawBeziers, DrawImage, DrawImagePoints, DrawString,
//    DrawDriverString, StrokeFillPath (the path stroked with the last pen and filled with the last brush used).
//  - State: SetRenderingOrigin, SetAntiAliasMode, SetTextRenderingHint, SetTextContrast, SetInterpolationMode, SetPixelOffsetMode,
//    SetCompositingMode, SetCompositingQuality, Save, Restore, BeginContainer, BeginContainerNoParams, EndContainer.
//  - Transforms: the world transform records and SetPageTransform (every UnitType).
//  - Clipping: ResetClip, SetClipRect, SetClipPath, SetClipRegion (every CombineMode), OffsetClip.
//  - Header, EndOfFile, Comment (private data, nothing to draw), GetDC (the EMF records that follow are drawn: see gdi_pending()),
//    SerializableObject (the image effect of the next DrawImagePoints), and the terminal server records SetTSGraphics and SetTSClip.
//  - MultiFormatStart/Section/End are reserved (MUST NOT be used): they are refused as corrupt.
// Coordinates: world -> (world transform) -> container transforms -> page (unit and scale) -> device (the EMF+ device: the reference
// device's pixels) -> `device` given to begin() -> the canvas. With PixelOffsetMode none (the default) pixel centres sit on integer
// device coordinates, as in GDI+.
#pragma once
#include "Graphics/Metafile/Canvas.hpp"
#include "Graphics/Metafile/Effects.hpp"
#include "Graphics/Metafile/EmfPlusObjects.hpp"
#include "Graphics/Metafile/Metafile.hpp"
#include "Graphics/Metafile/Stroke.hpp"
#include "Graphics/Metafile/Text.hpp"

namespace graphics::metafile {

namespace emfplus {
// RecordType (2.1.1.1).
enum Record : uint16_t {
  kHeader = 0x4001, kEndOfFile = 0x4002, kComment = 0x4003, kGetDC = 0x4004, kMultiFormatStart = 0x4005, kMultiFormatSection = 0x4006,
  kMultiFormatEnd = 0x4007, kObject = 0x4008, kClear = 0x4009, kFillRects = 0x400A, kDrawRects = 0x400B, kFillPolygon = 0x400C, kDrawLines = 0x400D,
  kFillEllipse = 0x400E, kDrawEllipse = 0x400F, kFillPie = 0x4010, kDrawPie = 0x4011, kDrawArc = 0x4012, kFillRegion = 0x4013, kFillPath = 0x4014,
  kDrawPath = 0x4015, kFillClosedCurve = 0x4016, kDrawClosedCurve = 0x4017, kDrawCurve = 0x4018, kDrawBeziers = 0x4019, kDrawImage = 0x401A,
  kDrawImagePoints = 0x401B, kDrawString = 0x401C, kSetRenderingOrigin = 0x401D, kSetAntiAliasMode = 0x401E, kSetTextRenderingHint = 0x401F,
  kSetTextContrast = 0x4020, kSetInterpolationMode = 0x4021, kSetPixelOffsetMode = 0x4022, kSetCompositingMode = 0x4023,
  kSetCompositingQuality = 0x4024, kSave = 0x4025, kRestore = 0x4026, kBeginContainer = 0x4027, kBeginContainerNoParams = 0x4028,
  kEndContainer = 0x4029, kSetWorldTransform = 0x402A, kResetWorldTransform = 0x402B, kMultiplyWorldTransform = 0x402C,
  kTranslateWorldTransform = 0x402D, kScaleWorldTransform = 0x402E, kRotateWorldTransform = 0x402F, kSetPageTransform = 0x4030, kResetClip = 0x4031,
  kSetClipRect = 0x4032, kSetClipPath = 0x4033, kSetClipRegion = 0x4034, kOffsetClip = 0x4035, kDrawDriverString = 0x4036, kStrokeFillPath = 0x4037,
  kSerializableObject = 0x4038, kSetTSGraphics = 0x4039, kSetTSClip = 0x403A
};
constexpr uint32_t kObjectSlots = 64;
}  // namespace emfplus

class EmfPlusPlayer {
 public:
  EmfPlusPlayer(allocators::IAllocator& allocator, Canvas& canvas, TextEngine* text, uint32_t depth = 0);
  EmfPlusPlayer(const EmfPlusPlayer&) = delete;
  EmfPlusPlayer& operator=(const EmfPlusPlayer&) = delete;
  ~EmfPlusPlayer();

  // Starts playing: `device` maps EMF+ device coordinates to the canvas; `dpi_x`, `dpi_y` are the reference device's (they size the page
  // units until a Header record gives them). The objects, the state and the clip start afresh. `base_clip` (null: none) is a clip every
  // clip set by the records is within (the frame, a metafile image's area).
  void begin(const Matrix& device, double dpi_x, double dpi_y, const Mask* base_clip = nullptr);
  // Plays one record (`data` is its record-specific data). Errors leave the player able to go on with the next record.
  [[nodiscard]] PlayStatus record(uint16_t type, uint16_t flags, ConstByteView data);
  // Plays a run of records with the 12-byte header (as in an EMR_COMMENT_EMFPLUS).
  [[nodiscard]] PlayStatus records(ConstByteView data);

  bool seen_header() const { return seen_header_; }
  bool dual() const { return dual_; }
  bool ended() const { return ended_; }
  // After GetDC: the EMF records up to the next EMF+ record are to be drawn.
  bool gdi_pending() const { return get_dc_; }
  void clear_gdi_pending() { get_dc_ = false; }
  // The world-to-device transform and clip of the state in effect (what an EmfPlusGetDC hands the GDI records).
  Matrix world_to_device() const;
  const Mask* clip() const { return has_clip_ ? &clip_ : base_clip_; }

  // For RDP: the object slots can be filled from outside (a cached object put in a record's place is just an EmfPlusObject).
  // For RDP: the canvas was given another target (another surface, maybe of another size). The clip and the saved states, masks the size
  // of the old target, are dropped; the objects stay (the server defines them once for the session).
  void retarget() {
    has_clip_ = false;
    saved_.clear();
  }
  [[nodiscard]] PlayStatus define_object(uint8_t type, uint8_t id, ConstByteView data) { return object(uint16_t(uint16_t{type} << 8 | id), data); }

 private:
  struct Slot;
  struct SavedState;

  PlayStatus object(uint16_t flags, ConstByteView data);
  PlayStatus parse_object(uint8_t type, uint8_t id, ConstByteView data);
  void reset_state();
  bool antialias() const;
  DrawMode draw_mode() const;
  double page_factor() const;   // device pixels per world unit before the world transform
  double unit_factor(uint32_t unit) const;

  // Geometry built in world coordinates, then filled or stroked.
  const emfplus::Brush* brush_for(bool color, uint32_t value);
  const emfplus::Pen* pen_for(uint32_t id);
  [[nodiscard]] bool make_paint(const emfplus::Brush& brush, const Matrix& world_to_device, Paint* paint);
  PlayStatus fill(const emfplus::Path& path, FillRule rule, const emfplus::Brush& brush);
  PlayStatus fill_device(const Polygons& device, FillRule rule, const emfplus::Brush& brush, const Mask* extra, bool aa);
  PlayStatus stroke(const emfplus::Path& path, const emfplus::Pen& pen);
  PlayStatus draw_image(const emfplus::Image& image, uint32_t attributes, uint32_t src_unit, const RectF& src, const PointF dst[3], bool effect);
  PlayStatus draw_string(uint16_t flags, ConstByteView data);
  PlayStatus draw_driver_string(uint16_t flags, ConstByteView data);
  PlayStatus draw_glyph_outlines(const Polygons& device, const emfplus::Brush& brush, const Mask* extra);
  [[nodiscard]] bool region_mask(const emfplus::Region& region, uint32_t node, Mask* out, uint32_t depth);
  PlayStatus set_clip(const Mask& shape, uint32_t mode);
  PlayStatus save(uint32_t id, bool container);
  PlayStatus restore(uint32_t id, bool container);
  void transform(const Matrix& m, bool append);

  allocators::IAllocator& allocator_;
  Canvas& canvas_;
  TextEngine* text_;
  uint32_t depth_;
  // The object in a slot, or null for an empty slot or an index past the table (object ids in record flags take 8 bits; the table has 64).
  const Slot* slot(uint32_t id) const { return id < emfplus::kObjectSlots ? slots_[id].get() : nullptr; }
  UniquePointer<Slot> slots_[emfplus::kObjectSlots];
  // An object coming in pieces.
  ByteBuffer pending_;
  uint32_t pending_total_ = 0;
  int32_t pending_id_ = -1;
  uint8_t pending_type_ = 0;

  Matrix device_;
  double dpi_x_ = 96, dpi_y_ = 96;
  bool video_ = true;   // the reference device is a display (UnitDisplay is a pixel)
  bool seen_header_ = false, dual_ = false, ended_ = false, get_dc_ = false;

  // The graphics state.
  Matrix world_, container_;
  uint32_t page_unit_ = emfplus::kUnitDisplay;
  double page_scale_ = 1;
  bool has_clip_ = false;
  Mask clip_;
  const Mask* base_clip_ = nullptr;
  bool aa_ = false;
  uint8_t smoothing_ = 0, text_hint_ = 0, interpolation_ = 0, pixel_offset_ = 0, compositing_mode_ = 0, compositing_quality_ = 1;
  uint32_t text_contrast_ = 4;
  int32_t origin_x_ = 0, origin_y_ = 0;
  List<UniquePointer<SavedState>> saved_;

  // The pending image effect (SerializableObject).
  EffectKind effect_ = EffectKind::None;
  ByteBuffer effect_params_;
  // StrokeFillPath's pen and brush: the last used.
  int32_t last_pen_ = -1;
  bool last_brush_set_ = false, last_brush_color_ = false;
  uint32_t last_brush_value_ = 0;

  // Scratch.
  emfplus::Brush solid_;
  Paint paint_;
  Stroker stroker_;
  Polygons polys_, outline_;
  emfplus::Path path_;
  Mask scratch_mask_;
  List<PointF> points_;
  List<RectF> rects_;
  uint8_t contrast_map_[256];
};

}  // namespace graphics::metafile
