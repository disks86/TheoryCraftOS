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

// The CTL block (docs/Hardware/Qualcomm/DisplayMdpDpu.md 5.4, 12.1): which pipes are staged on which mixer, which blocks form a
// display path, and the flush that makes double-buffered register writes take effect at the next frame boundary.
//
// One Ctl object per CTL in use. It is not shared between cores: the display path that owns the CTL serializes its calls.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayCatalog.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::qcom_display {

namespace ctl_reg {
constexpr uint32_t layer(uint32_t lm) { return lm == 5 ? 0x024 : 4 * lm; }
inline constexpr uint32_t kTop = 0x014, kFlush = 0x018, kStart = 0x01c, kSwReset = 0x030, kPrepare = 0x0d0;
constexpr uint32_t layer_ext(uint32_t lm) { return 0x040 + 4 * lm; }
constexpr uint32_t layer_ext2(uint32_t lm) { return 0x070 + 4 * lm; }
constexpr uint32_t layer_ext3(uint32_t lm) { return 0x0a0 + 4 * lm; }
constexpr uint32_t layer_ext4(uint32_t lm) { return 0x0b8 + 4 * lm; }
inline constexpr uint32_t kMerge3dActive = 0x0e4, kDscActive = 0x0e8, kWbActive = 0x0ec, kCwbActive = 0x0f0, kIntfActive = 0x0f4,
                          kCdmActive = 0x0f8, kFetchPipeActive = 0x0fc;
inline constexpr uint32_t kMerge3dFlush = 0x100, kDscFlush = 0x104, kWbFlush = 0x108, kCwbFlush = 0x10c, kIntfFlush = 0x110, kCdmFlush = 0x114,
                          kPeriphFlush = 0x128, kPipeActive = 0x12c, kLayerActive = 0x130, kIntfMaster = 0x134;
constexpr uint32_t dspp_flush(uint32_t n) { return 0x13c + 4 * n; }
inline constexpr uint32_t kDsppFlushPcc = 1u << 4, kDsppFlushGc = 1u << 5;
inline constexpr uint32_t kBorderColourOut = 1u << 24;   // LAYER bit 24
inline constexpr uint32_t kTopCommandMode = 1u << 17;
inline constexpr uint32_t kTopDefaultGroup = 0xfu << 28;   // DPU >= 7
inline constexpr uint32_t kSwResetTimeoutUs = 2000;
}  // namespace ctl_reg

enum class CtlError : uint8_t {
  None,
  NoSuchBlock,     // the catalog of this DPU has no such pipe, mixer, INTF, ...
  BadRect,         // rectangle 1 of a pipe without multirect, or a rectangle above 1
  BadStage,        // a stage index beyond the mixer's blend stages
  Unsupported,     // the operation does not exist on this DPU version
  Timeout,         // SW_RESET did not finish in 2 ms
};

// --- CTL_FLUSH bits (5.4.1). Each returns 0 when this DPU version has no flush bit for the block.
uint32_t flush_bit_sspp(uint8_t dpu_major, SsppId pipe);
uint32_t flush_bit_mixer(uint8_t lm);   // the mixer bit; CTL (bit 17) is added by the caller with any mixer
uint32_t flush_bit_dspp(uint8_t dpu_major, uint8_t dspp);
inline constexpr uint32_t kFlushCtl = 1u << 17, kFlushWb = 1u << 16, kFlushCdm = 1u << 26;
// DPU >= 5 group bits; the instance is chosen in the sub-block flush registers.
inline constexpr uint32_t kFlushDsc = 1u << 22, kFlushMerge3d = 1u << 23, kFlushCwb = 1u << 28, kFlushDsppGroup = 1u << 29, kFlushPeriph = 1u << 30,
                          kFlushIntf = 1u << 31;
// Before DPU 5: the timing bit of INTF0..3.
uint32_t flush_bit_intf_legacy(uint8_t intf);

// --- blend stages (5.4.2, DPU < 12)
struct StagedPipe {
  SsppId pipe;
  uint8_t rect;    // 0 or 1 (multirect)
  uint8_t stage;   // 0 = base
};
inline constexpr uint32_t kLayerWords = 5;   // LAYER, LAYER_EXT, LAYER_EXT2, LAYER_EXT3, LAYER_EXT4
struct LayerWords {
  uint32_t word[kLayerWords];
};
// The five words for one mixer; bit 24 of LAYER (border colour) is always set.
[[nodiscard]] CtlError encode_blend_stages(const Catalog& catalog, ArrayView<const StagedPipe> pipes, LayerWords* out);

// --- path configuration (12.1)
struct CtlPathConfig {
  uint8_t intf = kNoBlock;          // the INTF this path drives
  uint8_t wb = kNoBlock;            // or the writeback block
  uint8_t merge_3d = kNoBlock;
  uint8_t mode_3d = 0;              // DPU < 5: 3D mux mode (0 = off)
  uint8_t stream = 0;               // DPU < 5: stream select
  bool command_mode = false;
  bool intf_master = false;         // the master INTF of a bonded pair (DPU >= 5)
  uint32_t dsc_mask = 0;            // DSC_ACTIVE bits (DPU >= 5)
  uint32_t cwb_mask = 0;            // CWB_ACTIVE bits
  bool cdm = false;                 // CDM_ACTIVE
};
// CTL_TOP for a path (both register layouts).
[[nodiscard]] CtlError encode_ctl_top(const Catalog& catalog, const CtlPathConfig& path, uint32_t* out);

class Ctl {
 public:
  Ctl(driver::IRegisterSpace& mdp, const Catalog& catalog, const CtlConfig& ctl) : mdp_(mdp), catalog_(catalog), base_(ctl.base), id_(ctl.id) {}

  uint8_t id() const { return id_; }

  // Blend stages of mixer `lm` (DPU < 12): all words rewritten.
  [[nodiscard]] CtlError set_blend_stages(uint8_t lm, ArrayView<const StagedPipe> pipes);
  // Every mixer of the catalog: no pipe staged (LAYER keeps the border colour bit).
  [[nodiscard]] CtlError clear_all_blend_stages();
  // DPU >= 7: the pipes that fetch (FETCH_PIPE_ACTIVE, and on DPU >= 12 PIPE_ACTIVE too).
  [[nodiscard]] CtlError set_fetch_pipes(ArrayView<const SsppId> pipes);
  // DPU >= 12: the mixers in use (LAYER_ACTIVE).
  [[nodiscard]] CtlError set_active_mixers(ArrayView<const uint8_t> mixers);

  // CTL_TOP and, on DPU >= 5, the active registers (read-modify-write: a CTL may drive several blocks).
  [[nodiscard]] CtlError setup_path(const CtlPathConfig& path);
  // Removes a path's blocks from the active registers (DPU >= 5) or clears CTL_TOP (older).
  [[nodiscard]] CtlError reset_path(const CtlPathConfig& path);

  // --- flush. Pending bits gather here; trigger_flush() writes them.
  [[nodiscard]] CtlError flush_sspp(SsppId pipe);
  [[nodiscard]] CtlError flush_mixer(uint8_t lm);   // adds the CTL bit as well
  [[nodiscard]] CtlError flush_dspp(uint8_t dspp, uint32_t sub_blocks);   // sub_blocks: ctl_reg::kDsppFlushPcc / kDsppFlushGc (DPU >= 7)
  [[nodiscard]] CtlError flush_intf(uint8_t intf);
  [[nodiscard]] CtlError flush_wb(uint8_t wb);
  [[nodiscard]] CtlError flush_merge_3d(uint8_t merge_3d);
  [[nodiscard]] CtlError flush_dsc(uint8_t dsc);
  [[nodiscard]] CtlError flush_cwb(uint8_t cwb);
  [[nodiscard]] CtlError flush_cdm();
  [[nodiscard]] CtlError flush_periph(uint8_t intf);
  uint32_t pending_flush() const { return pending_.flush; }
  void clear_pending() { pending_ = Pending{}; }
  // The sub-block flush registers (DPU >= 5) first, a store barrier, then CTL_FLUSH; the pending bits are cleared.
  void trigger_flush();
  uint32_t read_flush() { return mdp_.read32(base_ + ctl_reg::kFlush); }
  // The flush took effect: the hardware clears CTL_FLUSH at the frame boundary (10.1).
  bool flush_done() { return read_flush() == 0; }
  void trigger_start() { mdp_.write32(base_ + ctl_reg::kStart, 1); }
  void trigger_prepare() { mdp_.write32(base_ + ctl_reg::kPrepare, 1); }
  // SW_RESET: write 1, wait until bit 0 clears (2 ms).
  [[nodiscard]] CtlError reset(driver::ITimeSource& time);

 private:
  struct Pending {
    uint32_t flush = 0;
    uint32_t merge_3d = 0, dsc = 0, wb = 0, cwb = 0, intf = 0, cdm = 0, periph = 0;
    uint32_t dspp[8] = {};
  };
  uint32_t reg(uint32_t offset) const { return base_ + offset; }

  driver::IRegisterSpace& mdp_;
  const Catalog& catalog_;
  uint32_t base_;
  uint8_t id_;
  Pending pending_;
};

}  // namespace hardware::qcom_display
