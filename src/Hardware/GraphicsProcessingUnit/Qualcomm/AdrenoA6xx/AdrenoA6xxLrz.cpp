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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxLrz.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxBlit.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxRegisters.hpp"

namespace hardware::adreno_a6xx {

using adreno_cs::WriterError;
namespace fmt6 = formats::fmt6;

namespace {

constexpr uint32_t div_round_up(uint32_t v, uint32_t d) { return v / d + (v % d != 0); }
constexpr uint64_t align_up(uint64_t v, uint64_t a) { return (v + a - 1) & ~(a - 1); }
constexpr bool fits(uint64_t v, uint32_t bits) { return v < (uint64_t{1} << bits); }

constexpr uint32_t kClearRowBytes = 2048;   // the 2D-engine row the partial clear uses: 1024 16-bit values
constexpr uint32_t kMaxBlitRows = 0x4000;   // 14-bit destination coordinates

// The 2D-engine fill of `rows` rows of `row_bytes` (16-bit values) at `address`, in pieces of at most kMaxBlitRows rows.
void fill_rows(StreamWriter& out, const StreamDevice& device, uint64_t address, uint32_t row_bytes, uint64_t rows, uint16_t depth_code) {
  BlitSurface dst;
  dst.format = fmt6::k16_UNORM;
  dst.pitch = row_bytes;
  ChannelValues codes;
  codes.value[0] = depth_code;
  while (rows != 0 && out.ok()) {
    const uint32_t piece = rows < kMaxBlitRows ? static_cast<uint32_t>(rows) : kMaxBlitRows;
    dst.base = address;
    emit_blit_fill(out, device, dst, BlitRect{0, 0, row_bytes / 2, piece}, codes);
    address += uint64_t{piece} * row_bytes;
    rows -= piece;
  }
}

// Before the 2D engine writes LRZ memory: LRZ is written through UCHE, so clean it and wait (Turnip's order, status file).
void before_lrz_writes(StreamWriter& out, const StreamDevice& device, const EventTarget& target) {
  emit_event(out, Event::CacheFlushTs, target);
  out.wait_for_idle();
  emit_blit_prologue(out, device, target);
}

// After it: the clear went through the CCU and LRZ reads through UCHE (11.6).
void after_lrz_writes(StreamWriter& out, const EventTarget& target) {
  Barrier b;
  b.ccu_color_clean = true;
  b.uche_invalidate = true;
  b.wait_for_idle = true;
  emit_barrier(out, b, target);
}

}  // namespace

Optional<LrzLayout> lrz_layout(const tables::DeviceProperties& properties, uint32_t width, uint32_t height, uint32_t samples, uint32_t layers) {
  if (width == 0 || height == 0 || layers == 0) [[unlikely]] return {};
  uint64_t w = width, h = height;
  switch (samples) {
    case 1: break;
    case 2: h *= 2; break;
    case 4: w *= 2; h *= 2; break;
    case 8: w *= 2; h *= 4; break;
    default: return {};
  }
  if (w > UINT32_MAX || h > UINT32_MAX) [[unlikely]] return {};
  LrzLayout l;
  l.pitch_blocks = static_cast<uint32_t>(align_up(div_round_up(static_cast<uint32_t>(w), kLrzBlockPixels), kLrzAlignBlocks));
  l.height_blocks = static_cast<uint32_t>(align_up(div_round_up(static_cast<uint32_t>(h), kLrzBlockPixels), kLrzAlignBlocks));
  l.layers = layers;
  const uint64_t rows = uint64_t{l.height_blocks} * layers;
  if (((rows - 1) >> 14) != 0) [[unlikely]] return {};   // cannot be cleared in one blit: LRZ stays off (11.6)
  const uint64_t layer_bytes = uint64_t{l.pitch_blocks} * l.height_blocks * 2;
  // The register fields: the row pitch (>> 6, 8 bits) and the layer pitch (>> 8, 19 bits).
  if (!fits((uint64_t{l.pitch_blocks} * 2) >> reg::gpu::kGrasLrzBufferPitch_PitchShr, reg::gpu::kGrasLrzBufferPitch_Pitch.bits) ||
      !fits(layer_bytes >> reg::gpu::kGrasLrzBufferPitch_ArrayPitchShr, reg::gpu::kGrasLrzBufferPitch_ArrayPitch.bits)) [[unlikely]] {
    return {};
  }
  l.layer_bytes = static_cast<uint32_t>(layer_bytes);
  l.data_bytes = layer_bytes * layers;
  l.has_fast_clear = properties.enable_lrz_fast_clear || properties.has_lrz_dir_tracking;
  l.fc_offset = l.data_bytes;   // a multiple of 2048
  l.total_bytes = l.data_bytes;
  if (l.has_fast_clear) {
    l.fc_layer_pitch = static_cast<uint32_t>(align_up(l.layer_bytes / kLrzFlagBlockBytes, 512) / 8);
    l.fc_full_bytes = uint64_t{l.fc_layer_pitch} * layers;
    l.total_bytes = align_up(l.metadata_offset() + kLrzMetadataBytes, 64);
  }
  return l;
}

uint32_t lrz_first_uncovered(const LrzLayout& layout, uint32_t layer) {
  if (!layout.has_fast_clear) return 0;
  const uint64_t start = uint64_t{layer} * layout.fc_layer_pitch;
  if (start >= kLrzFlagBytes) return 0;
  const uint64_t covered = (kLrzFlagBytes - start) * 8 * kLrzFlagBlockBytes;
  return covered < layout.layer_bytes ? static_cast<uint32_t>(covered) : layout.layer_bytes;
}

void emit_lrz_buffer(StreamWriter& out, const LrzLayout& layout, uint64_t base, const LrzView& view) {
  using namespace reg::gpu;
  if (!out.ok()) [[unlikely]] return;
  bool ok = base != 0 && (base % kLrzBufferAlign) == 0 && layout.pitch_blocks != 0 && base <= UINT64_MAX - layout.total_bytes;
  ok &= view.layer_count != 0 && view.base_layer < layout.layers && view.layer_count <= layout.layers - view.base_layer;
  ok &= fits(view.base_layer, kGrasLrzViewInfo_BaseLayer.bits) && fits(view.layer_count, kGrasLrzViewInfo_LayerCount.bits) &&
        fits(view.mip_level, kGrasLrzViewInfo_BaseMipLevel.bits);
  if (!ok) [[unlikely]] return out.reject(WriterError::BadArgument);
  out.write_register64(kGrasLrzBufferBase, base);
  out.write_register(kGrasLrzBufferPitch, kGrasLrzBufferPitch_Pitch.place((layout.pitch_blocks * 2) >> kGrasLrzBufferPitch_PitchShr) |
                                              kGrasLrzBufferPitch_ArrayPitch.place(layout.layer_bytes >> kGrasLrzBufferPitch_ArrayPitchShr));
  out.write_register64(kGrasLrzFastClearBufferBase, layout.has_fast_clear ? base + layout.fc_offset : 0);
  out.write_register(kGrasLrzViewInfo, kGrasLrzViewInfo_BaseLayer.place(view.base_layer) | kGrasLrzViewInfo_LayerCount.place(view.layer_count) |
                                           kGrasLrzViewInfo_BaseMipLevel.place(view.mip_level));
}

bool lrz_fast_clear_possible(const StreamDevice& device, const LrzLayout& layout, uint16_t depth_code) {
  return layout.has_fast_clear && device.properties->enable_lrz_fast_clear && (depth_code == 0 || depth_code == 0xffff);
}

void emit_lrz_clear(StreamWriter& out, const StreamDevice& device, const LrzLayout& layout, uint64_t base, uint16_t depth_code,
                    const EventTarget& target) {
  using namespace reg::gpu;
  if (!out.ok()) [[unlikely]] return;
  if (base == 0 || (base % kLrzBufferAlign) != 0 || layout.pitch_blocks == 0 || base > UINT64_MAX - layout.total_bytes) [[unlikely]] {
    return out.reject(WriterError::BadArgument);
  }
  const bool fast = lrz_fast_clear_possible(device, layout, depth_code);
  const bool tracking = layout.has_fast_clear && device.properties->has_lrz_dir_tracking;
  if (fast || tracking) {
    // LRZ_CLEAR with FC_ENABLE clears the flags; with DISABLE_ON_WRONG_DIR it resets the stored direction to "not set".
    out.write_register(kGrasLrzCntl, kGrasLrzCntl_Enable.place(1) | kGrasLrzCntl_FcEnable.place(fast) | kGrasLrzCntl_DisableOnWrongDir.place(tracking));
    emit_event(out, Event::LrzClear);
  }
  if (fast) {
    if (!layout.fc_fully_covered()) {
      emit_event(out, Event::LrzFlush);   // the fast clear is in flight in the LRZ cache; the 2D engine must not race it
      before_lrz_writes(out, device, target);
      for (uint32_t layer = 0; layer < layout.layers && out.ok(); ++layer) {
        const uint32_t first = lrz_first_uncovered(layout, layer);
        if (first >= layout.layer_bytes) continue;
        // `first` is a multiple of 64 KiB and layer_bytes of 2048, so the rest is whole 2048-byte rows.
        const uint64_t address = base + uint64_t{layer} * layout.layer_bytes + first;
        fill_rows(out, device, address, kClearRowBytes, (layout.layer_bytes - first) / kClearRowBytes, depth_code);
      }
      after_lrz_writes(out, target);
    }
  } else {
    before_lrz_writes(out, device, target);
    fill_rows(out, device, base, layout.pitch_blocks * 2, uint64_t{layout.height_blocks} * layout.layers, depth_code);
    if (layout.has_fast_clear) {
      // Every flag bit set: no block counts as fast-cleared, so a later fast-clear-enabled pass reads the memory just written.
      BlitSurface flags;
      flags.format = fmt6::k32_UINT;
      flags.base = base + layout.fc_offset;
      flags.pitch = kLrzFlagBytes;
      ChannelValues ones;
      ones.value[0] = 0xffffffffu;
      emit_blit_fill(out, device, flags, BlitRect{0, 0, kLrzFlagBytes / 4, 1}, ones);
    }
    after_lrz_writes(out, target);
  }
  emit_event(out, Event::LrzFlush);
}

LrzTracker lrz_pass_begin(const tables::DeviceProperties& properties, bool has_lrz_buffer, bool fast_cleared) {
  LrzTracker t;
  t.valid = has_lrz_buffer;
  t.fast_clear = has_lrz_buffer && fast_cleared;
  t.gpu_direction_tracking = has_lrz_buffer && properties.has_lrz_dir_tracking;
  return t;
}

LrzDrawState lrz_draw_state(LrzTracker& tracker, const LrzDrawInput& in, const tables::DeviceProperties& properties) {
  using namespace reg::gpu;
  LrzDrawState s;
  // Z mode (11.6, section 16).
  const bool discard_like = in.shader_discards || in.shader_writes_depth;
  ZMode mode = ZMode::EarlyZ;
  if (!in.depth_test) {
    mode = ZMode::LateZ;
  } else if (in.shader_writes_depth) {
    mode = ZMode::LateZ;
  } else if (discard_like) {
    mode = tracker.valid ? ZMode::EarlyZLateZ : (in.depth_or_occlusion_active ? ZMode::LateZ : ZMode::EarlyZ);
  }
  if (properties.QCTDD05884411 && in.z32f_s8_stencil_write && in.shader_discards) mode = ZMode::LateZ;

  if (!tracker.valid || !in.depth_test) {
    s.z_mode = mode;
    return s;
  }
  bool skip = in.shader_writes_depth;   // the shader moves depth: no LRZ test for this draw
  LrzDirection direction = LrzDirection::Unknown;
  uint32_t dir_field = 0;
  bool greater = false;
  switch (in.depth_func) {
    case CompareFunc::Always:
    case CompareFunc::NotEqual:
      if (in.depth_write) {
        tracker.valid = false;   // any direction may be written
        dir_field = 3;           // LRZ_DIR_INVALID
      } else {
        skip = true;
      }
      break;
    case CompareFunc::Equal:
    case CompareFunc::Never:
      skip = true;
      break;
    case CompareFunc::Greater:
    case CompareFunc::GreaterEqual:
      direction = LrzDirection::Greater;
      greater = true;
      dir_field = 2;   // LRZ_DIR_GE
      break;
    case CompareFunc::Less:
    case CompareFunc::LessEqual:
      direction = LrzDirection::Less;
      dir_field = 1;   // LRZ_DIR_LE
      break;
  }
  if (tracker.direction != LrzDirection::Unknown && direction != LrzDirection::Unknown && direction != tracker.direction) {
    if (in.depth_write) {
      tracker.valid = false;   // the stored values mean the other direction
    } else {
      skip = true;
    }
  }
  if (in.depth_write && direction != LrzDirection::Unknown) tracker.direction = direction;
  if (in.depth_write && in.blend_reads_dest) tracker.valid = false;   // depth written with blending (11.6)
  if (in.stencil_may_kill) tracker.write_disabled = true;
  if (!tracker.valid && !tracker.gpu_direction_tracking) {
    s.z_mode = mode;
    return s;
  }
  const bool write = in.depth_write && !in.alpha_to_coverage && !in.blend_reads_dest && !in.color_masked && !tracker.write_disabled &&
                     tracker.valid;
  uint32_t cntl = kGrasLrzCntl_Enable.place(1) | kGrasLrzCntl_LrzWrite.place(write) | kGrasLrzCntl_Greater.place(greater) |
                  kGrasLrzCntl_ZWriteEnable.place(in.depth_write) | kGrasLrzCntl_ZBoundsEnable.place(in.depth_bounds) |
                  kGrasLrzCntl_FcEnable.place(tracker.fast_clear) | kGrasLrzCntl_Dir.place(dir_field) |
                  kGrasLrzCntl_DirWrite.place(tracker.gpu_direction_tracking && in.depth_write) |
                  kGrasLrzCntl_DisableOnWrongDir.place(tracker.gpu_direction_tracking);
  if (!tracker.valid) {
    // Invalidated by this draw on a direction-tracking part: keep ENABLE and the INVALID direction so the GPU marks the buffer, no test.
    cntl &= ~(kGrasLrzCntl_LrzWrite.mask() | kGrasLrzCntl_Greater.mask());
    cntl = (cntl & ~kGrasLrzCntl_Dir.mask()) | kGrasLrzCntl_Dir.place(3);
  } else if (skip) {
    cntl = 0;   // this draw neither tests nor writes LRZ
  }
  s.gras_lrz_cntl = cntl;
  s.rb_lrz_cntl = kRbLrzCntl_Enable.place(cntl != 0);
  s.z_mode = mode;
  return s;
}

void emit_lrz_draw_state(StreamWriter& out, const LrzDrawState& state) {
  using namespace reg::gpu;
  if (!out.ok()) [[unlikely]] return;
  out.write_register(kGrasLrzCntl, state.gras_lrz_cntl);
  out.write_register(kRbLrzCntl, state.rb_lrz_cntl);
  out.write_register(kRbDepthPlaneCntl, kRbDepthPlaneCntl_ZMode.place(static_cast<uint32_t>(state.z_mode)));
  out.write_register(kGrasSuDepthPlaneCntl, kGrasSuDepthPlaneCntl_ZMode.place(static_cast<uint32_t>(state.z_mode)));
}

}  // namespace hardware::adreno_a6xx
