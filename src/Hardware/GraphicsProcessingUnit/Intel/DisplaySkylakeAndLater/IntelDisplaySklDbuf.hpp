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

// The data buffer (DBUF) slices, the pipes' share of it, and MBUS (docs/Hardware/Intel/DisplaySkylakeAndLater.md 12.9.5, 7.1 steps
// 7-10):
//
//   - which slices each pipe uses for a set of active pipes (the four tables of 12.9.5), MBUS joining, and each pipe's block range
//     (shares in proportion to the horizontal active size, relative to the MBUS the slices belong to)
//   - slice power: DBUF_CTL_S request [31], wait 10 µs, state [30] must equal the request; tracker state service = 8 (version 12, DG2)
//   - ABOX credits (11-13 except Alder Lake-P), BW buddy page masks (12+ integrated and DG1)
//   - MBUS_CTL join / un-join, PIPE_MBUS_DBOX_CTL credits, the MDCLK/CDCLK ratio (version 20+)
//
// The allocation of blocks to planes inside a pipe's range needs the watermark levels and belongs to the watermark code (12.9.3).
// Not synchronised: the display's commit path owns it. The waits are short (10 µs) but may sleep.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPlatform.hpp"

namespace hardware::intel_display_skl {

// Slice bits: S1 = bit 0 ... S4 = bit 3.
inline constexpr uint8_t kDbufS1 = 1u << 0, kDbufS2 = 1u << 1, kDbufS3 = 1u << 2, kDbufS4 = 1u << 3;

// The slices `pipe` uses when `active_pipes` (bit per pipe) are on; 0 for a pipe that is not active or a set the tables do not list.
[[nodiscard]] uint8_t dbuf_pipe_slices(const DisplayInfo& info, uint8_t active_pipes, bool joined, uint8_t pipe);
// The union over the active pipes (S1 at least: it is always on once the display core runs).
[[nodiscard]] uint8_t dbuf_slices_needed(const DisplayInfo& info, uint8_t active_pipes, bool joined);
// MBUS joining (version 13+ except DG2): exactly one of pipe A or B is active.
[[nodiscard]] bool dbuf_mbus_join_wanted(const DisplayInfo& info, uint8_t active_pipes);
// Blocks per slice: the usable blocks of 1.1 split over the slices.
[[nodiscard]] uint32_t dbuf_slice_blocks(const DisplayInfo& info);

struct DdbRange {
  uint16_t start = 0, end = 0;   // [start, end) in the block numbering the plane registers use (per MBUS when not joined)
  constexpr uint16_t size() const { return uint16_t(end - start); }
};
// A pipe's block range. `widths[pipe]` is each active pipe's horizontal active size (the weight). False when the pipe is not active,
// its slice set is unknown, or a weight is 0.
[[nodiscard]] bool dbuf_pipe_range(const DisplayInfo& info, uint8_t active_pipes, bool joined, const uint16_t (&widths)[4], uint8_t pipe,
                                   DdbRange* out);

// PIPE_MBUS_DBOX_CTL for one active pipe (the table of 12.9.5). 0 below version 11.
[[nodiscard]] uint32_t dbuf_dbox_value(const DisplayInfo& info, uint8_t active_pipes, bool joined, uint8_t pipe);

// The ABOX instances (bit per ABOX) whose MBUS_ABOX_CTL gets the credits at initialisation; 0 where none does.
[[nodiscard]] uint8_t dbuf_abox_credit_mask(const DisplayInfo& info);
// The ABOX instances that have a BW buddy (BW_BUDDY_CTL(i) = 0x45130 + 0x10 i); 0 where the part has none in use.
[[nodiscard]] uint8_t dbuf_bw_buddy_mask(const DisplayInfo& info);

enum class DramType : uint8_t { Unknown, Ddr3, Ddr4, Ddr5, Lpddr3, Lpddr4, Lpddr5, Gddr, GddrEcc };
// The page mask of the BW buddy table for a memory configuration; 0 when the table has no entry (the buddy is then disabled).
[[nodiscard]] uint32_t dbuf_bw_buddy_page_mask(const DisplayInfo& info, DramType type, uint8_t channels);

enum class [[nodiscard]] DbufStatus : uint8_t { Ok, PowerTimeout, NotSupported, OutOfRange, DeviceNotAnswering };
const char* dbuf_status_name(DbufStatus status);

class IntelDisplaySklDbuf {
 public:
  static constexpr uint64_t kSlicePowerUs = 10;

  IntelDisplaySklDbuf(driver::IRegisterSpace& registers, driver::ITimeSource& time, const DisplayInfo& info)
      : r_(registers), time_(time), info_(info) {}

  // Slice power: every slice of `slices` requested on, every other slice of the part off; wait 10 µs, then each state must equal its
  // request. PowerTimeout names a slice that did not follow (the requests stay as written).
  [[nodiscard]] DbufStatus set_slices(uint8_t slices);
  // The slices whose power state is on now (read-out, DC exit check).
  [[nodiscard]] uint8_t enabled_slices();
  // 7.1 step 7 (version 12 and DG2): tracker state service = 8 in every slice.
  void init_trackers();
  // 7.1 step 9: the ABOX credits.
  void init_abox_credits();
  // 7.1 step 10 (version 12+ integrated and DG1): the BW buddy page mask for the memory configuration, or (below version 20) the
  // buddy disabled when the table has none. NotSupported where the part has no BW buddy in use.
  [[nodiscard]] DbufStatus program_bw_buddy(DramType type, uint8_t channels);

  // 12.9.5 joining: before the DDB update. `pipe` is the pipe the joined bus serves (0xFF: none: the pipe has a mode set).
  void mbus_join(uint8_t pipe);
  // 12.9.5 un-joining: after the DDB update and the DBOX/tracker writes; the caller then waits for the pipe's next vblank.
  void mbus_unjoin();
  // DBOX credits for every active pipe.
  void program_dbox(uint8_t active_pipes, bool joined);
  // Version 20+: the MDCLK/CDCLK ratio into MBUS_CTL and every slice's minimum tracker state service. NotSupported below 20.
  [[nodiscard]] DbufStatus program_mdclk_ratio(uint32_t mdclk_khz, uint32_t cdclk_khz, bool joined);

 private:
  driver::IRegisterSpace& r_;
  driver::ITimeSource& time_;
  DisplayInfo info_;
};

}  // namespace hardware::intel_display_skl
