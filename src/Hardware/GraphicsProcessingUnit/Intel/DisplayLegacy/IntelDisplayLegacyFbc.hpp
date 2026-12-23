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

// Frame buffer compression (docs/Hardware/Intel/DisplayLegacy.md section 12.20): the primary plane of one pipe is compressed into a
// buffer in stolen memory (the CFB) and scanned out from it while the plane does not change.
//   - Which parts have it and on which planes; the plane conditions (format, X tiling with a fence, stride, rotation, interlace, double
//     wide, source area with the panning offsets, the Haswell/Broadwell 95% CDCLK rule).
//   - The CFB size for a compression limit (1x, 2x, 4x; G4x 1x only; 16-bit formats at least 2x) and where it may lie in stolen memory.
//   - Activate, deactivate and nuke for the three register families: Gen2 to i965GM (FBC_* at 0x3200, physical CFB and LLB addresses,
//     compression tags, FBC_CONTROL2 on i965GM), G4x (DPFC_*), Ironlake to Broadwell (ILK_DPFC_* at 0x43200 with the Sandy Bridge and
//     later CPU fence in the GT block, nuke through MSG_FBC_REND_STATE).
// Allocating the CFB and LLB in stolen memory, choosing the fence and tracking front-buffer writes belong to the family unit (memory
// management); it calls nuke() after a CPU or GPU write to the compressed plane. The FBC CDCLK minimum is part of the CDCLK choice and the
// FBC watermark of section 12.19 is in IntelDisplayLegacyWatermarks. Used under the mode-set lock, one thread at a time.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyIo.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyPlane.hpp"
#include "Utility/Optional.hpp"

namespace hardware::intel_display_legacy {

// The register family and plane rules of a part.
enum class FbcFamily : uint8_t { None, Gen2, Gen3, I965gm, G4x, Ironlake, SandyBridge, IvyBridge, HaswellBroadwell };
[[nodiscard]] FbcFamily fbc_family(const Chip& chip);

inline constexpr uint32_t kFbcLlbBytes = 4096;           // Gen2 to i965GM line-length buffer
inline constexpr uint32_t kFbcAlignment = 4096;          // CFB and LLB
inline constexpr uint32_t kFbcTagCount = 1536 / 32 + 1;  // FBC_TAG registers cleared before an activation (Gen2 to i965GM)
inline constexpr uint64_t kFbcDeactivateTimeoutUs = 10000;
inline constexpr uint32_t kFbcMaxCdclkPercent = 95;      // Haswell/Broadwell

// Why FBC cannot compress a plane (bits; 0 = it can).
enum FbcBlocker : uint32_t {
  kFbcNotSupported = 1u << 0,
  kFbcWrongPlane = 1u << 1,      // Gen2/3 and Haswell/Broadwell plane A only, Gen4 to Sandy Bridge A or B, Ivy Bridge A to C
  kFbcFormat = 1u << 2,          // not XRGB8888/XBGR8888, or a 16-bit format where the part cannot (Gen2, G4x)
  kFbcTiling = 1u << 3,          // not X-tiled, or no fence register
  kFbcStride = 1u << 4,          // Gen2/3: not 4096 or 8192 bytes; i965GM: outside 2048 to 16384
  kFbcRotation = 1u << 5,        // rotated before G4x
  kFbcInterlace = 1u << 6,
  kFbcDoubleWide = 1u << 7,
  kFbcSourceSize = 1u << 8,      // the source area with its panning offsets is too large
  kFbcPixelRate = 1u << 9,       // Haswell/Broadwell: above 95% of the CDCLK
  kFbcInterval = 1u << 10,       // Gen2 to i965GM: no refresh rate, or one the 14-bit interval field cannot hold
  kFbcFence = 1u << 11,          // a fence number the control register cannot hold
};

struct FbcPlaneState {
  uint8_t plane = 0;             // the primary plane (A, B, C)
  PixelFormat format = PixelFormat::Xrgb8888;
  Tiling tiling = Tiling::X;
  int8_t fence = -1;             // the fence register covering the framebuffer, -1 for none
  uint32_t x = 0, y = 0;         // panning offset of the source in the framebuffer
  uint32_t width = 0, height = 0;
  uint32_t stride_bytes = 0;
  bool rotated = false;          // 180 degrees
  bool interlaced = false;
  bool double_wide = false;
  uint32_t pixel_rate_khz = 0;   // Haswell/Broadwell 95% rule
  uint32_t cdclk_khz = 0;
  uint32_t refresh_hz = 0;       // Gen2 to i965GM: the periodic compression interval in frames
  uint32_t fence_y_offset = 0;   // the plane's first line inside its fence region
};

[[nodiscard]] uint32_t fbc_blockers(const Chip& chip, const FbcPlaneState& state);

// The CFB stride at 1:1 (stride in pixels times max(cpp, 4)), the lines it holds (min(height, the limit height)), and the size for a
// compression limit. Empty for a limit the part does not offer (G4x: 1x only; 16-bit formats: at least 2x) or a limit other than 1, 2, 4.
struct FbcCfbSize {
  uint32_t stride_bytes = 0;     // at 1:1
  uint32_t lines = 0;
  uint64_t bytes = 0;            // lines * stride / limit
};
[[nodiscard]] Optional<FbcCfbSize> fbc_cfb_size(const Chip& chip, const FbcPlaneState& state, uint8_t limit);
// The smallest limit (1, 2, then 4) whose CFB fits `available` bytes; empty when none does.
[[nodiscard]] Optional<uint8_t> fbc_choose_limit(const Chip& chip, const FbcPlaneState& state, uint64_t available);

// Where the buffers are: the physical base and size of stolen memory, and the offsets of the CFB and (Gen2 to i965GM) the LLB in it.
struct FbcBuffers {
  uint64_t stolen_base = 0;
  uint64_t stolen_size = 0;
  uint64_t cfb_offset = 0;
  uint64_t cfb_bytes = 0;
  uint64_t llb_offset = 0;
  uint8_t limit = 1;
};
// Section 12.20 placement rules: 4 KiB alignment; inside stolen memory; G4x and later within the first 256 MiB of it, Broadwell not in
// its last 8 MiB; before G4x below 4 GiB physical (CFB and LLB), the LLB not overlapping the CFB.
[[nodiscard]] bool fbc_buffers_valid(const Chip& chip, const FbcBuffers& buffers);

class IntelDisplayLegacyFbc {
 public:
  explicit IntelDisplayLegacyFbc(const DisplayIo& io) : io_(io), family_(fbc_family(io.chip())) {}
  IntelDisplayLegacyFbc(const IntelDisplayLegacyFbc&) = delete;
  IntelDisplayLegacyFbc& operator=(const IntelDisplayLegacyFbc&) = delete;

  FbcFamily family() const { return family_; }

  // Programs the buffers and starts compressing `state`'s plane. WrongPlatform without FBC; WrongState when the plane has a blocker or
  // FBC is already active (deactivate first); InvalidArgument when the buffers break a placement rule, are smaller than the CFB the
  // limit needs, or the limit is not offered.
  [[nodiscard]] DisplayStatus activate(const FbcPlaneState& state, const FbcBuffers& buffers);
  // Stops compressing (before the plane changes in a way FBC cannot follow, or goes off). Gen2 to i965GM wait up to 10 ms for the
  // compressor to go idle: Timeout if it does not (FBC is off all the same). Nothing happens when FBC is off.
  [[nodiscard]] DisplayStatus deactivate();
  // After a CPU or GPU write to the compressed front buffer: Gen2/3 rewrite DSPADDR, i965GM/G4x/Ironlake DSPSURF, Sandy Bridge and
  // later MSG_FBC_REND_STATE = FBC_REND_NUKE. WrongState when FBC is not active.
  [[nodiscard]] DisplayStatus nuke();
  // The enable bit of the control register.
  [[nodiscard]] bool active() const;
  // Whether the compressor reports compressed data (FBC_STATUS compressed / DPFC segment count).
  [[nodiscard]] bool compressing() const;

 private:
  [[nodiscard]] const reg::Reg& control() const;

  const DisplayIo& io_;
  FbcFamily family_;
  uint8_t plane_ = 0;
};

}  // namespace hardware::intel_display_legacy
