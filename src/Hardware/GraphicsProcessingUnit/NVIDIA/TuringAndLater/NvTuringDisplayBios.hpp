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

// The display side of a Turing / Ampere VBIOS for the host-driven display (docs/Hardware/Nvidia/TuringAndLater.md 12; the display
// engine is DisplayEvo.md's, which asks for the VBIOS through INvEvoBios: DisplayEvo.md 12.3, 12.5, 12.7.4, 12.10, 12.13 and VideoBios.md
// "DCB", "GPIO table", "I2C (CCB) table", "Connector table", "Display (IED) output table", "DisplayPort table", "DAC load detection",
// "PLL limits table", "Programming the PLLs", "Legacy flat-panel tables").
//
// load() takes the image as nv_turing_shadow_vbios copied it out of the board (VideoBios.md 6: the PRAMIN copy or the PROM window, with
// the IFR header of Turing and later already skipped), keeps its own copy and opens it: the PCI expansion ROM chain, BIT, the version,
// the small tokens, the init table, BIT 'M', the DCB with its CCB, GPIO and connector tables, the display tables (BIT 'U' IED, BIT 'd'
// DP, BIT 'L' LVDS, BIT 'i' / 'A' DAC load) and the PLL context. The scripts run on the VideoBios unit's interpreter over this board
// (VGA, GPIO of the chip's generation, the bit-banged I2C host over the CCB, the DP table for the DP-flag conditions).
//
// What it answers:
//   - DCB outputs in table order with unused entries (type 0xf) left out, so that one index names an output for DisplayEvo, the IED and DP
//     lookups and the scripts. A DP output is eDP when its connector table entry has type 0x47.
//   - GPIO and CCB entries decoded to DisplayEvo's fields (CCB 4.1 PMGR entries with both ports; the GA102 GPIO block is DisplayEvo's).
//   - IED scripts (the mode-set match): Init, OffInt1 and OffInt2 are scripts 0, 1 and 2 of the output entry; OnInt2 and OnInt3 pick the
//     configuration by OR protocol and flags, then clock-compare list 0 / 1 below the clock. A null script, list or entry runs nothing.
//   - VPLL h (four heads): limits of type 0x80 + h (BIT 'C'; the fall-back limits only for a board without a table), programmed as
//     VideoBios.md "Programming the PLLs" gives for TU102 (0x00ef00 + 0x40 h, with 0x00ef0c = 0x900) and GA100 and later (0x00ef18,
//     0x00e9c0 + 4 h).
//   - LVDS: the panel record the flat-panel strap (0x001800 bits 3:0, GM10x and later) names in a BIT 'L' table of version 0x30 / 0x40.
//   - DP: the output entry by its key, scripts 0 - 4, the link-compare list (version 0x30 and later {u8 bw, u16 script}, before it
//     {u16 rate in 10 kHz, u16 script}; four entries at most) and, from GA100 (chipset 0x170), script 0 read as a second list in the 0x30
//     form ("Order of the DP scripts" step 2; on Turing it is a script and the list answers nothing); the drive level of a clamped request.
//
// Status mapping: a table entry that is not there is NotFound; a table or script the image gets wrong (truncated, unknown opcode, bad
// operand, a loop) BadArgument; an opcode needing a service the board lacks Unsupported; a GPU that reads all-ones after a failed script
// DeviceLost.
//
// Not synchronized: the display device calls it under its own mutex, from one thread at a time. It does not move once loaded (the script
// environment points into it): the owner keeps it in place (UniquePointer or a member).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoBios.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosDcb.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosDcbTables.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosDirectory.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosDisplayTables.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosGpio.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosPanel.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosPll.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosRom.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosScript.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosTokens.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosVga.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/Optional.hpp"

namespace hardware::nv_turing {

inline constexpr uint32_t kNvTuringFlatPanelStrap = 0x001800;   // GM10x and later: bits 3:0 the flat-panel strap (VideoBios.md 3)
inline constexpr uint32_t kNvTuringPextdevBoot0 = 0x101000;     // the crystal straps (VideoBios.md "PLL limits": a reference of 0)
inline constexpr uint32_t kNvTuringDpLinkRates = 4;              // the walk bound of a link-compare list (four DP link rates)
inline constexpr uint32_t kNvTuringDisplayHeads = 4;             // VPLL0 - VPLL3, the heads of TU10x and GA10x

// A final holder for a VideoBios class that has virtual functions but no virtual destructor (the script interpreter and its I2C host): kept
// in an Optional, it is destroyed as a member of this type, never through a pointer to a base.
template <typename T>
struct NvTuringHeld final {
  template <typename... Args>
  explicit NvTuringHeld(Args&&... args) : value(static_cast<Args&&>(args)...) {}
  T value;
};

enum class NvTuringVbiosStatus : uint8_t {
  Ok,
  DeviceLost,    // BOOT_0 reads all-ones
  NoImage,       // an empty image
  BadImage,      // the expansion ROM chain does not open
  NoBit,         // no BIT header (every Turing and later VBIOS is a BIT image)
  OutOfMemory,   // the copy of the image
};
[[nodiscard]] const char* nv_turing_vbios_status_name(NvTuringVbiosStatus status);

class NvTuringDisplayBios final : public nv_evo::INvEvoBios {
 public:
  NvTuringDisplayBios(allocators::IAllocator& allocator, const NvTuringChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time);
  NvTuringDisplayBios(const NvTuringDisplayBios&) = delete;
  NvTuringDisplayBios& operator=(const NvTuringDisplayBios&) = delete;

  // Copies and opens `image`. A second load replaces the first. Nothing of the GPU is touched but BOOT_0 and the strap reads.
  [[nodiscard]] NvTuringVbiosStatus load(ConstByteView image, const nv_vbios::NvVbiosPciIds& ids);
  void clear();
  bool loaded() const { return loaded_; }

  // --- INvEvoBios
  uint32_t gpio_count() const override;
  [[nodiscard]] bool gpio_entry(uint32_t index, nv_evo::NvEvoGpioEntry& out) const override;
  [[nodiscard]] bool ccb_entry(uint32_t index, nv_evo::NvEvoCcbEntry& out) const override;
  uint8_t ccb_primary() const override;
  uint8_t ccb_secondary() const override;
  uint32_t dcb_output_count() const override { return count_; }
  [[nodiscard]] bool dcb_output(uint32_t index, nv_evo::NvEvoDcbOutput& out) const override;
  [[nodiscard]] nv_evo::NvEvoStatus run_ied_script(const nv_evo::NvEvoIedRequest& request) override;
  [[nodiscard]] nv_evo::NvEvoStatus set_vpll(uint32_t head, uint32_t khz) override;
  [[nodiscard]] bool vpll_limits(uint32_t head, nv_evo::NvEvoPllLimits& out) const override;
  [[nodiscard]] bool lvds_panel(nv_evo::NvEvoPanelInfo& out) const override;
  uint32_t dac_load_value() const override { return has_dac_ ? dac_.dac_value : 0; }
  uint32_t tv_dac_load_value() const override { return has_dac_ ? dac_.tv_dac_value : 0; }
  [[nodiscard]] nv_evo::NvEvoStatus dp_info(const nv_evo::NvEvoDpOutputKey& key, nv_evo::NvEvoDpInfo& out) const override;
  [[nodiscard]] nv_evo::NvEvoStatus run_dp_script(const nv_evo::NvEvoDpOutputKey& key, nv_evo::NvEvoDpScript script) override;
  [[nodiscard]] bool dp_list_entry(const nv_evo::NvEvoDpOutputKey& key, nv_evo::NvEvoDpList list, uint32_t index,
                                   nv_evo::NvEvoDpListEntry& out) const override;
  [[nodiscard]] nv_evo::NvEvoStatus run_script_at(const nv_evo::NvEvoDpOutputKey& key, uint16_t script) override;
  [[nodiscard]] bool dp_drive_level(const nv_evo::NvEvoDpOutputKey& key, uint8_t post_cursor2, uint8_t swing, uint8_t pre_emphasis,
                                    nv_evo::NvEvoDpDriveLevel& out) const override;

  // The hot-plug index (0 to 6: DisplayEvo.md 12.13.2) of connector table entry `connector`: its lowest hot-plug bit (VideoBios.md
  // "Connector table" bits 0 - 6 = hot-plug A - G). Empty without a connector table, for a missing or skipped entry or one without a pin.
  Optional<uint32_t> hotplug_index(uint8_t connector) const;

  // For the owner and the tests.
  bool has_dcb() const { return has_dcb_; }
  bool has_ied_table() const { return has_ied_; }
  bool has_dp_table() const { return has_dp_; }
  bool has_lvds_table() const { return has_lvds_; }
  uint32_t scripts_run() const { return scripts_run_; }
  const nv_vbios::NvVbiosScriptResult& last_script() const { return last_; }
  const nv_vbios::NvVbiosVersion& version() const { return version_; }
  // The VideoBios DCB entry behind DisplayEvo output `index` (null past the end).
  const nv_vbios::NvVbiosDcbOutput* vbios_output(uint32_t index) const;

 private:
  void parse(const nv_vbios::NvVbiosPciIds& ids);
  [[nodiscard]] nv_evo::NvEvoStatus run(uint16_t script, const nv_vbios::NvVbiosDcbOutput& output, int head, int or_index, uint8_t link);
  [[nodiscard]] nv_evo::NvEvoStatus find_dp(const nv_evo::NvEvoDpOutputKey& key, nv_vbios::NvVbiosDpOutput& out) const;
  // BIT 'C' (the PLL limits table), 0 without it.
  uint32_t pll_limits_pointer() const { return tokens_.pll_limits_table.present ? tokens_.pll_limits_table.value : 0; }
  [[nodiscard]] bool find_vpll_limits(uint32_t head, nv_vbios::NvVbiosPllLimits& out) const;

  NvTuringChip chip_;
  driver::IRegisterSpace& bar0_;
  driver::ITimeSource& time_;
  ByteBuffer image_;
  bool loaded_ = false;
  nv_vbios::NvVbiosRom rom_;
  nv_vbios::NvVbiosBit bit_;
  nv_vbios::NvVbiosVersion version_;
  nv_vbios::NvVbiosTokenInfo tokens_;
  nv_vbios::NvVbiosInitTable init_;
  nv_vbios::NvVbiosMemoryToken memory_;
  nv_vbios::NvVbiosDcb dcb_;
  nv_vbios::NvVbiosCcbTable ccb_;
  nv_vbios::NvVbiosGpioTable gpio_;
  nv_vbios::NvVbiosConnectorTable connectors_;
  nv_vbios::NvVbiosIedTable ied_;
  nv_vbios::NvVbiosDpTable dp_;
  nv_vbios::NvVbiosLvdsTable lvds_;
  nv_vbios::NvVbiosDacLoad dac_;
  nv_vbios::NvVbiosPllContext pll_;
  bool has_init_ = false, has_memory_ = false, has_dcb_ = false, has_ccb_ = false, has_gpio_ = false, has_connectors_ = false;
  bool has_ied_ = false, has_dp_ = false, has_lvds_ = false, has_dac_ = false;
  uint8_t map_[nv_vbios::NvVbiosDcb::kMaxOutputs] = {};   // DisplayEvo output index -> VideoBios DCB list index
  uint32_t count_ = 0;
  // The interpreter's board (made at load, after the tables: the environment points at them).
  nv_vbios::NvVbiosCcbTable empty_ccb_;
  Optional<nv_vbios::NvVbiosVga> vga_;
  Optional<nv_vbios::NvVbiosGpio> gpio_lines_;
  Optional<NvTuringHeld<nv_vbios::NvVbiosBitBangScriptHost>> host_;
  nv_vbios::NvVbiosScriptEnvironment environment_;
  Optional<NvTuringHeld<nv_vbios::NvVbiosScriptInterpreter>> interpreter_;
  nv_vbios::NvVbiosScriptResult last_;
  uint32_t scripts_run_ = 0;
};

}  // namespace hardware::nv_turing
