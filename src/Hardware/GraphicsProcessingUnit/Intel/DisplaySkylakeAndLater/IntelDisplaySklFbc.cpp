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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklFbc.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklRegisters.hpp"

namespace hardware::intel_display_skl {

namespace {
constexpr uint32_t kAllOnes = 0xFFFFFFFFu;
constexpr uint64_t kMiB = 1024u * 1024u;
constexpr uint32_t kSnbDpfcCtlSa = 0x100100, kSnbDpfcCpuFenceOffset = 0x100104;
constexpr uint32_t kSnbFenceEnable = 1u << 29;
constexpr uint32_t kCfbMaxLines = 2560;
constexpr uint8_t kMaxLimit = 4;

constexpr uint32_t align_up(uint32_t value, uint32_t alignment) { return (value + alignment - 1u) & ~(alignment - 1u); }
bool skylake_class_9(Platform p) {
  return p == Platform::Skylake || p == Platform::KabyLake || p == Platform::CoffeeLake || p == Platform::CometLake;
}
uint32_t limit_bits(uint8_t limit) { return limit == 4 ? reg::kDpfcCtlLimit4x : limit == 2 ? reg::kDpfcCtlLimit2x : reg::kDpfcCtlLimit1x; }
}  // namespace

const char* fbc_refusal_name(FbcRefusal refusal) {
  switch (refusal) {
    case FbcRefusal::None: return "none";
    case FbcRefusal::NoInstance: return "no FBC on this pipe";
    case FbcRefusal::NotVisible: return "plane not visible";
    case FbcRefusal::Interlaced: return "interlaced mode";
    case FbcRefusal::DoubleWide: return "double-wide pipe";
    case FbcRefusal::Format: return "pixel format not compressible";
    case FbcRefusal::Rotation: return "rotation not supported for this format";
    case FbcRefusal::Stride: return "stride not supported";
    case FbcRefusal::Alpha: return "per-pixel alpha blending";
    case FbcRefusal::PlaneSize: return "plane too large";
    case FbcRefusal::SurfaceSize: return "surface too large";
    case FbcRefusal::Alignment: return "plane offset or height not a multiple of 4";
    case FbcRefusal::VtD: return "VT-d active";
    case FbcRefusal::Psr2: return "PSR2 selective update";
    case FbcRefusal::Psr1: return "PSR1 (Wa_14016291713)";
    case FbcRefusal::Battlemage: return "no FBC on Battlemage (Wa_15018326506)";
    case FbcRefusal::GtWorkaround: return "GT workaround 16023588340";
    case FbcRefusal::Fused: return "FBC fused off";
    case FbcRefusal::Plane: return "plane cannot be bound";
  }
  return "?";
}

const char* fbc_status_name(FbcStatus status) {
  switch (status) {
    case FbcStatus::Ok: return "ok";
    case FbcStatus::Refused: return "refused";
    case FbcStatus::NoStolenMemory: return "no stolen memory for the CFB";
    case FbcStatus::UnderrunBlocked: return "off after a FIFO underrun";
    case FbcStatus::DeviceNotAnswering: return "device not answering";
  }
  return "?";
}

FbcRefusal fbc_check(const DisplayInfo& info, const FbcPlane& p, const FbcConditions& c) {
  const uint8_t v = info.version;
  if (p.pipe >= 4 || !((info.fbc_mask >> p.pipe) & 1u)) return FbcRefusal::NoInstance;
  if (info.platform == Platform::Battlemage) return FbcRefusal::Battlemage;
  if (c.gt_wa_16023588340) return FbcRefusal::GtWorkaround;
  if (c.pm_disable_fuse && (v <= 12 || info.platform == Platform::Dg2)) return FbcRefusal::Fused;
  if (v >= 20 ? p.plane > 3 : p.plane != 0) return FbcRefusal::Plane;
  if (!p.visible) return FbcRefusal::NotVisible;
  if (p.interlaced) return FbcRefusal::Interlaced;
  if (p.double_wide) return FbcRefusal::DoubleWide;
  if ((info.platform == Platform::Skylake || info.platform == Platform::Broxton) && c.vtd_active) return FbcRefusal::VtD;
  if (v >= 12 && c.psr2_selective_update) return FbcRefusal::Psr2;
  const bool wa_psr1 = v == 12 || v == 13 || (v == 14 && info.release == 0 && !info.stepping.future &&
                                               (info.stepping.letter == 'A' || info.stepping.letter == 'B'));
  if (wa_psr1 && c.psr1) return FbcRefusal::Psr1;
  // Formats.
  switch (p.format) {
    case PixelFormat::Xrgb8888: case PixelFormat::Xbgr8888: break;
    case PixelFormat::Rgb565:
      if (p.rotation == Rotation::R90 || p.rotation == Rotation::R270) return FbcRefusal::Rotation;
      break;
    case PixelFormat::Argb8888: case PixelFormat::Abgr8888:
      if (v < 20) return FbcRefusal::Format;
      break;
    case PixelFormat::Argb16161616F: case PixelFormat::Abgr16161616F:
      if (v < 35 || !p.fp16_normalizer) return FbcRefusal::Format;
      break;
    default: return FbcRefusal::Format;
  }
  const FormatInfo f = format_info(p.format);
  if (f.cpp == 0 || p.stride_bytes == 0 || p.stride_bytes % f.cpp != 0) return FbcRefusal::Stride;
  if (v == 9 && p.modifier == Modifier::Linear && p.stride_bytes % 512u != 0) return FbcRefusal::Stride;
  if (v < 20 && f.alpha && p.blend != BlendMode::None) return FbcRefusal::Alpha;
  // Sizes.
  if (p.width == 0 || p.height == 0) return FbcRefusal::PlaneSize;
  const uint32_t max_w = v >= 20 ? p.max_plane_width : v >= 10 ? 5120u : 4096u;
  if (p.width > max_w || p.height > 4096u) return FbcRefusal::PlaneSize;
  if (v < 20) {
    const uint32_t surf_w = v >= 11 ? 8192u : v == 10 ? 5120u : 4096u;
    if (p.src_x > surf_w - p.width || p.src_y > 4096u - p.height) return FbcRefusal::SurfaceSize;   // x + width, y + height, without wrap
  }
  if (v <= 12 && ((p.src_y & 3u) != 0 || ((p.src_y + p.height) & 3u) != 0)) return FbcRefusal::Alignment;
  return FbcRefusal::None;
}

FbcLayout fbc_layout(const DisplayInfo& info, const FbcPlane& p) {
  FbcLayout l;
  const uint32_t format_cpp = format_info(p.format).cpp;
  if (format_cpp == 0) [[unlikely]] return l;
  const uint32_t cpp = format_cpp > 4 ? format_cpp : 4u;
  l.plane_cfb_stride = p.stride_bytes / format_cpp * cpp;
  // The minimum: a 4-line segment at the worst limit (4:1), 512-byte aligned, Wa_16011863758's 64 bytes on 11+, back to one line at 1:1.
  constexpr uint32_t kWorstLimit = 4, kSegmentLines = 4;
  const uint32_t segment = p.width * cpp * kSegmentLines / kWorstLimit + (info.version >= 11 ? 64u : 0u);
  const uint32_t minimum = align_up(segment, 512u) * kWorstLimit / kSegmentLines;
  const uint32_t aligned = align_up(l.plane_cfb_stride, 512u);
  l.cfb_stride = aligned > minimum ? aligned : minimum;
  const uint32_t lines = p.height < kCfbMaxLines ? p.height : kCfbMaxLines;
  l.cfb_size = uint64_t(lines) * l.cfb_stride;
  l.min_limit = format_cpp == 2 ? 2 : 1;
  l.override_stride = l.cfb_stride != l.plane_cfb_stride || (info.version == 9 && p.modifier == Modifier::Linear) ||
                      info.platform == Platform::Battlemage;
  return l;
}

uint64_t fbc_stolen_end(const DisplayInfo& info, uint64_t stolen_size) {
  uint64_t end = 256u * kMiB;
  const bool gen9_bc = info.version == 9 && info.platform != Platform::Broxton && info.platform != Platform::GeminiLake;
  if (gen9_bc) {
    const uint64_t below = stolen_size > 8u * kMiB ? stolen_size - 8u * kMiB : 0u;
    end = below < end ? below : end;
  }
  return end;
}

// ------------------------------------------------------------------ IntelDisplaySklFbc
bool IntelDisplaySklFbc::allocate(const FbcLayout& layout) {
  if (has_cfb_ && limit_ >= layout.min_limit && layout.cfb_size <= cfb_bytes_ * limit_) return true;   // the CFB we have is enough
  release();
  const uint64_t end = fbc_stolen_end(info_, stolen_.stolen_size());
  uint64_t size = layout.cfb_size / layout.min_limit;
  uint64_t offset = 0;
  // Twice the size first (fewer reallocations), then halving with each limit up to 4:1.
  if (stolen_.allocate(size * 2u, 4096u, end, &offset)) {
    has_cfb_ = true, cfb_offset_ = offset, cfb_bytes_ = size * 2u, limit_ = layout.min_limit;
    return true;
  }
  for (uint8_t limit = layout.min_limit; limit <= kMaxLimit; limit = uint8_t(limit * 2u)) {
    if (stolen_.allocate(size, 4096u, end, &offset)) {
      has_cfb_ = true, cfb_offset_ = offset, cfb_bytes_ = size, limit_ = limit;
      return true;
    }
    size /= 2u;
  }
  return false;
}

void IntelDisplaySklFbc::release() {
  if (sys_cache_ != nullptr) {
    kernel::ScopedMutex lock(sys_cache_->mutex);
    if (sys_cache_->owner == id_) {
      r_.write32(reg::kXe3pLpdFbcSysCacheUsageCfg, 0);
      sys_cache_->owner = FbcSysCache::kNone;
    }
  }
  if (has_cfb_) stolen_.release(cfb_offset_);
  has_cfb_ = false;
  cfb_bytes_ = 0;
}

void IntelDisplaySklFbc::program_static(const FbcPlane& plane) {
  // 1. CFB base. 2. Chicken workarounds. 3. Compressor clock gating off. 4. Version 35 system cache.
  r_.write32(reg::IlkDpfcCbBase(id_), uint32_t(cfb_offset_));
  uint32_t chicken = 0;
  if (info_.platform == Platform::Skylake || info_.platform == Platform::Broxton) chicken |= reg::kDpfcDisableDummy0.mask();
  if (skylake_class_9(info_.platform)) chicken |= reg::kDpfcNukeOnAnyModification.mask();
  if (info_.version == 11 || info_.version == 12) chicken |= reg::kDpfcChickenCompDummyPixel.mask();   // Wa_1409120013
  if (info_.version >= 11 && (info_.version < 14 || (info_.version == 14 && info_.release == 0))) {
    chicken |= reg::kDpfcChickenForceSlbInvalidation.mask();   // Wa_22014263786
  }
  if (chicken != 0) r_.set_bits32(reg::IlkDpfcChicken(id_), chicken);
  if (info_.platform == Platform::Dg2) r_.set_bits32(reg::kGen9ClkgateDis4, reg::kDg2DpfcGatingDis.mask());
  if (info_.version >= 14) r_.set_bits32(reg::MtlPipeClkgateDis2(plane.pipe), reg::kMtlDpfcGatingDis.mask());
  if (sys_cache_ != nullptr && info_.version >= 35 && !info_.discrete) {
    kernel::ScopedMutex lock(sys_cache_->mutex);
    if (sys_cache_->owner == FbcSysCache::kNone) {
      // Wa_14025769978 (all of version 35): the read-enable bit (0) stays clear.
      const uint32_t cfg = reg::kFbcSysCacheTagUseResSpace | reg::FbcSysCacheableRange(kSysCacheRangeBytes / (64u * 1024u)) |
                           reg::FbcSysCacheStartBase(uint32_t(cfb_offset_ / 4096u));
      r_.write32(reg::kXe3pLpdFbcSysCacheUsageCfg, cfg);
      sys_cache_->owner = id_;
    }
  }
}

uint32_t IntelDisplaySklFbc::control(const FbcPlane& plane, const FbcConditions& c) const {
  uint32_t value = limit_bits(limit_);
  if (info_.version >= 20) value |= reg::DpfcCtlPlaneBinding(plane.plane);
  if (c.ggtt_fences && plane.fence_id >= 0) value |= kCtlFenceEnable;
  return value;
}

void IntelDisplaySklFbc::activate(const FbcPlane& plane, const FbcConditions& c) {
  // 5.1 Stride override.
  const uint32_t stride = layout_.override_stride ? fbc_override_value(layout_, limit_) : 0u;
  if (info_.version == 9) {
    const uint32_t mask = reg::kChickenFbcStrideOverride.mask() | reg::kChickenFbcStrideMask.mask();
    r_.update32(reg::kChickenMisc4, mask, layout_.override_stride ? reg::kChickenFbcStrideOverride.mask() | reg::ChickenFbcStride(stride) : 0u);
  } else {
    r_.write32(reg::GlkFbcStride(id_), layout_.override_stride ? reg::kFbcStrideOverride.mask() | reg::FbcStride(stride) : 0u);
  }
  // 5.2 CPU fence.
  if (c.ggtt_fences) {
    r_.write32(kSnbDpfcCtlSa, plane.fence_id >= 0 ? kSnbFenceEnable | (uint32_t(plane.fence_id) & 0x1Fu) : 0u);
    r_.write32(kSnbDpfcCpuFenceOffset, plane.fence_y_offset);
  }
  const uint32_t ctl = control(plane, c);
  if (info_.version >= 20) r_.write32(reg::IlkDpfcControl(id_), ctl);   // 5.3 without enable first
  if (info_.version >= 30) {                                             // 5.4 the full plane, then dirty rectangles on
    r_.write32(reg::Xe3FbcDirtyRect(id_), reg::FbcDirtyRectEndLine(plane.height - 1u) | reg::FbcDirtyRectStartLine(0));
    r_.write32(reg::Xe3FbcDirtyCtl(id_), reg::kFbcDirtyRectEn.mask());
  }
  r_.write32(reg::IlkDpfcControl(id_), kCtlEnable | ctl);                // 5.5
  active_ = true;
  nuke_locked();                                                        // 5.6
}

FbcStatus IntelDisplaySklFbc::enable(const FbcPlane& plane, const FbcConditions& c) {
  kernel::ScopedMutex hold(mutex_);
  refusal_ = id_ == plane.pipe ? fbc_check(info_, plane, c) : FbcRefusal::NoInstance;
  if (refusal_ != FbcRefusal::None) return FbcStatus::Refused;   // an ordinary outcome: the plane just is not compressed
  if (underrun_) return FbcStatus::UnderrunBlocked;
  if (r_.read32(reg::IlkDpfcControl(id_)) == kAllOnes) [[unlikely]] return FbcStatus::DeviceNotAnswering;
  if (active_) (void)deactivate_locked();
  const FbcLayout layout = fbc_layout(info_, plane);
  if (!allocate(layout)) [[unlikely]] return FbcStatus::NoStolenMemory;
  layout_ = layout;
  plane_ = plane;
  program_static(plane);
  activate(plane, c);
  return FbcStatus::Ok;
}

bool IntelDisplaySklFbc::flip(const FbcPlane& plane) {
  kernel::ScopedMutex hold(mutex_);
  if (!active_) return false;
  if (plane.format != plane_.format || plane.modifier != plane_.modifier || plane.stride_bytes != plane_.stride_bytes ||
      plane.plane != plane_.plane || plane.pipe != plane_.pipe || !(fbc_layout(info_, plane) == layout_)) {
    return false;
  }
  plane_ = plane;
  nuke_locked();
  return true;
}

bool IntelDisplaySklFbc::deactivate() {
  kernel::ScopedMutex hold(mutex_);
  return deactivate_locked();
}

bool IntelDisplaySklFbc::deactivate_locked() {
  const bool was = active_;
  r_.clear_bits32(reg::IlkDpfcControl(id_), kCtlEnable);
  if (info_.version >= 30) r_.write32(reg::Xe3FbcDirtyCtl(id_), 0);
  active_ = false;
  return was && info_.version >= 10;
}

void IntelDisplaySklFbc::nuke() {
  kernel::ScopedMutex hold(mutex_);
  nuke_locked();
}

void IntelDisplaySklFbc::nuke_locked() {
  r_.write32(reg::MsgFbcRendState(id_), reg::kFbcRendNuke.mask());
  (void)r_.read32(reg::MsgFbcRendState(id_));   // post the write
}

void IntelDisplaySklFbc::set_dirty_rect(uint32_t start_line, uint32_t end_line) {
  kernel::ScopedMutex hold(mutex_);
  if (info_.version < 30 || !active_ || end_line <= start_line) return;
  r_.write32(reg::Xe3FbcDirtyRect(id_), reg::FbcDirtyRectEndLine(end_line - 1u) | reg::FbcDirtyRectStartLine(start_line));
}

void IntelDisplaySklFbc::disable() {
  kernel::ScopedMutex hold(mutex_);
  if (active_) (void)deactivate_locked();
  release();
}

void IntelDisplaySklFbc::underrun() {
  // Called from the interrupt layer's thread half, concurrently with the pipe's commit: the instance lock orders the two.
  kernel::ScopedMutex hold(mutex_);
  underrun_ = true;
  if (active_) (void)deactivate_locked();
}

void IntelDisplaySklFbc::clear_underrun() {
  kernel::ScopedMutex hold(mutex_);
  underrun_ = false;
}

bool IntelDisplaySklFbc::blocked_by_underrun() const {
  kernel::ScopedMutex hold(mutex_);
  return underrun_;
}

bool IntelDisplaySklFbc::active() {
  const uint32_t ctl = r_.read32(reg::IlkDpfcControl(id_));
  return ctl != kAllOnes && (ctl & kCtlEnable) != 0;
}

bool IntelDisplaySklFbc::compressing() {
  const uint32_t status = r_.read32(reg::IlkDpfcStatus2(id_));
  return status != kAllOnes && reg::kDpfcCompSegMaskIvb.take(status) != 0;
}

}  // namespace hardware::intel_display_skl
