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

// Frame buffer compression (docs/Hardware/Intel/DisplaySkylakeAndLater.md 12.16.3):
//
//   fbc_check        the conditions of 12.16.3 for one plane (format, rotation, stride, alpha, plane and surface sizes, alignment, VT-d,
//                    PSR, Battlemage, fuses)
//   fbc_layout       the CFB stride (with the Wa_16011863758 minimum), the CFB size, the minimum compression limit and the override
//                    stride
//   IntelDisplaySklFbc   one instance: the CFB in stolen memory (2x at the minimum limit, then halving up to 4:1, below 256 MiB and
//                    not in the last 8 MiB on version 9 except Broxton), the enable order (CFB base, chicken workarounds, clock
//                    gating, the version 35 system cache, stride override, CPU fence, control, dirty rectangles, nuke), flips that
//                    keep FBC on, deactivation with the version 10+ vblank, FIFO underruns, read-back
//
// An instance belongs to its pipe's commit, but the FIFO underrun report (15.6) reaches it from the interrupt layer's thread half, so
// each instance has a lock over its state and registers. The version 35 system cache, which one instance at a time may use, is
// shared through FbcSysCache (locked; taken inside the instance lock).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPlane.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPlatform.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::intel_display_skl {

// The plane FBC would compress.
struct FbcPlane {
  uint8_t pipe = 0;
  uint8_t plane = 0;             // 0 = plane 1 (version 20+ binds any of planes 1-4)
  PixelFormat format = PixelFormat::Xrgb8888;
  Modifier modifier = Modifier::Linear;
  Rotation rotation = Rotation::R0;
  bool visible = true, interlaced = false, double_wide = false;
  BlendMode blend = BlendMode::None;   // per-pixel alpha blending when the format has alpha and the mode is not None
  bool fp16_normalizer = false;  // version 35 FP16: the plane's pixel normaliser is on
  uint32_t src_x = 0, src_y = 0, width = 0, height = 0;   // source rectangle in pixels
  uint32_t stride_bytes = 0;     // the plane's stride
  uint32_t max_plane_width = 0;  // version 20+: the plane's maximum width
  int32_t fence_id = -1;         // the GGTT fence of the surface, -1 none
  uint32_t fence_y_offset = 0;
};

// What else decides (12.16.3 conditions).
struct FbcConditions {
  bool vtd_active = false;          // Skylake/Broxton
  bool psr2_selective_update = false;
  bool psr1 = false;                // Wa_14016291713 on 12-13 and 14.00 A0-B
  bool gt_wa_16023588340 = false;   // the GT workaround is in force
  bool pm_disable_fuse = false;     // SKL_DFSM FBC disable (DG2, versions 9-12)
  bool ggtt_fences = false;         // the platform has GGTT fences
};

enum class FbcRefusal : uint8_t {
  None, NoInstance, NotVisible, Interlaced, DoubleWide, Format, Rotation, Stride, Alpha, PlaneSize, SurfaceSize, Alignment, VtD,
  Psr2, Psr1, Battlemage, GtWorkaround, Fused, Plane,
};
const char* fbc_refusal_name(FbcRefusal refusal);
[[nodiscard]] FbcRefusal fbc_check(const DisplayInfo& info, const FbcPlane& plane, const FbcConditions& conditions);

struct FbcLayout {
  uint32_t plane_cfb_stride = 0;   // stride in pixels x max(4, cpp)
  uint32_t cfb_stride = 0;         // max(align(stride, 512), the minimum)
  uint64_t cfb_size = 0;           // min(height, 2560) x CFB stride, at 1:1
  uint8_t min_limit = 1;           // 2 for 16-bit formats
  bool override_stride = false;    // CFB stride differs, version 9 linear, or Battlemage
  constexpr bool operator==(const FbcLayout& o) const {
    return plane_cfb_stride == o.plane_cfb_stride && cfb_stride == o.cfb_stride && cfb_size == o.cfb_size && min_limit == o.min_limit &&
           override_stride == o.override_stride;
  }
};
[[nodiscard]] FbcLayout fbc_layout(const DisplayInfo& info, const FbcPlane& plane);
// The override value for a limit: CFB stride x 4 / 64 / limit.
[[nodiscard]] constexpr uint32_t fbc_override_value(const FbcLayout& layout, uint8_t limit) { return layout.cfb_stride * 4u / 64u / limit; }
// The highest offset + size a CFB may reach (256 MiB, and stolen size - 8 MiB on version 9 except Broxton/Gemini Lake).
[[nodiscard]] uint64_t fbc_stolen_end(const DisplayInfo& info, uint64_t stolen_size);

// Stolen memory for CFBs (the family unit owns stolen memory).
class IFbcStolenMemory {
 public:
  virtual uint64_t stolen_size() const = 0;
  // A block of `bytes` aligned to `alignment` lying entirely below `end`; its offset in stolen memory. False when none is free.
  [[nodiscard]] virtual bool allocate(uint64_t bytes, uint64_t alignment, uint64_t end, uint64_t* offset) = 0;
  virtual void release(uint64_t offset) = 0;

 protected:
  IFbcStolenMemory() = default;
  ~IFbcStolenMemory() = default;
};

// The version 35 system cache: one owner at a time.
struct FbcSysCache {
  static constexpr uint8_t kNone = 0xFF;
  kernel::Mutex mutex;
  uint8_t owner = kNone;   // under `mutex`
};

enum class [[nodiscard]] FbcStatus : uint8_t { Ok, Refused, NoStolenMemory, UnderrunBlocked, DeviceNotAnswering };
const char* fbc_status_name(FbcStatus status);

class IntelDisplaySklFbc {
 public:
  static constexpr uint32_t kCtlEnable = 1u << 31, kCtlFenceEnable = 1u << 28, kCtlFalseColor = 1u << 10;
  static constexpr uint32_t kSysCacheRangeBytes = 2u << 20;   // version 35 (status file: from the reference)

  // `id` the instance (= pipe); `sys_cache` may be null where there is no system cache (all but version 35 integrated).
  IntelDisplaySklFbc(driver::IRegisterSpace& registers, const DisplayInfo& info, IFbcStolenMemory& stolen, uint8_t id, FbcSysCache* sys_cache)
      : r_(registers), info_(info), stolen_(stolen), id_(id), sys_cache_(sys_cache) {}
  ~IntelDisplaySklFbc() { release(); }
  IntelDisplaySklFbc(const IntelDisplaySklFbc&) = delete;
  IntelDisplaySklFbc& operator=(const IntelDisplaySklFbc&) = delete;

  // Checks, (re)allocates the CFB if this plane needs a different one, programs and activates. Refused: refusal() says why.
  [[nodiscard]] FbcStatus enable(const FbcPlane& plane, const FbcConditions& conditions);
  FbcRefusal refusal() const { return refusal_; }
  // A flip that keeps format, modifier, stride and the CFB layout: FBC stays on and is nuked. False when the caller must deactivate,
  // update and enable again.
  [[nodiscard]] bool flip(const FbcPlane& plane);
  // Clears the enable (and the dirty-rectangle control on 30+). True when FBC was active on version 10+: wait a vblank before the
  // plane update.
  [[nodiscard]] bool deactivate();
  // Front-buffer rendering: force recompression.
  void nuke();
  // Version 30+: the lines an update changed (start, end exclusive).
  void set_dirty_rect(uint32_t start_line, uint32_t end_line);
  // Deactivate, free the CFB and the system cache.
  void disable();
  // A FIFO underrun on the pipe: off (the caller has waited a vblank) until clear_underrun().
  void underrun();
  void clear_underrun();
  bool blocked_by_underrun() const;
  [[nodiscard]] bool active();
  [[nodiscard]] bool compressing();
  bool allocated() const { return has_cfb_; }
  uint64_t cfb_offset() const { return cfb_offset_; }
  uint8_t limit() const { return limit_; }

 private:
  [[nodiscard]] bool allocate(const FbcLayout& layout);
  void release();
  [[nodiscard]] bool deactivate_locked();
  void nuke_locked();
  void program_static(const FbcPlane& plane);
  void activate(const FbcPlane& plane, const FbcConditions& conditions);
  uint32_t control(const FbcPlane& plane, const FbcConditions& conditions) const;

  driver::IRegisterSpace& r_;
  DisplayInfo info_;
  IFbcStolenMemory& stolen_;
  uint8_t id_;
  FbcSysCache* sys_cache_;
  mutable kernel::Mutex mutex_;   // every member below: the commit and the underrun report (interrupt thread half) both reach them
  FbcRefusal refusal_ = FbcRefusal::None;
  bool has_cfb_ = false, active_ = false, underrun_ = false;
  uint64_t cfb_offset_ = 0, cfb_bytes_ = 0;
  uint8_t limit_ = 1;
  FbcLayout layout_;
  FbcPlane plane_;
};

}  // namespace hardware::intel_display_skl
