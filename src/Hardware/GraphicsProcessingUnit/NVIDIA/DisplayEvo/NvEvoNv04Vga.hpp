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

// The NV04-style display's register access (docs/Hardware/Nvidia/DisplayEvo.md 3.1, 5.1 to 5.3, 6.1): the chip facts the NV04 code
// branches on (two heads, GeForce4-class display, PLL register form), and the indexed VGA ports of PRMCIO, PRMVIO and PRMDIO: CRTC
// registers, the CR57/CR58 sub-register file, attribute registers with their flip-flop, sequencer, graphics controller, misc output,
// palette, input status, the extended-register lock, head ownership through CR44 with the NV11 quirk, the synchronous sequencer reset,
// VGA protect and the CR53/CR54 retrace wait.
//
// Locking: every index/data pair is two accesses, and CR44 selects which head the shared ports address, so one owner serializes every
// call (the family unit's display lock). Nothing here allocates.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoStatus.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::nv_evo {

// How a chip's pixel PLL coefficients are laid out (12.1.4, NV30NV40.md "Writing a PLL"): one register (M bits 7:0, N 15:8, log2 P
// 18:16), the NV30/NV35 form with the second stage folded into the same register, or a second register (VPLL_B / VPLL2_B) with M2/N2.
enum class NvEvoNv04PllForm : uint8_t { Single, Folded, TwoRegister };

struct NvEvoNv04Config {
  uint32_t chipset = 0;
  uint16_t pci_device_id = 0;
  uint8_t heads = 1;
  bool gf4 = false;    // GeForce4-class display (two heads, not NV11): CR42/53/54/58/59/5B, RAMDAC 630/634 and 8C0
  bool nv11 = false;   // PCI device group 0x0110: the owner-change quirk (6.1) and the unused-head VPLL quirk (7.1 step 3)
  NvEvoNv04PllForm pll = NvEvoNv04PllForm::Single;

  constexpr bool two_heads() const { return heads == 2; }
  constexpr bool nv10() const { return chipset >= 0x10; }
  constexpr bool nv11_plus() const { return chipset >= 0x11; }
  constexpr bool nv20() const { return chipset >= 0x20; }
  constexpr bool nv30() const { return chipset >= 0x30; }
  constexpr bool nv40() const { return chipset >= 0x40; }   // the whole Curie family, IGPs (0x4c, 0x4e, 0x63, 0x67, 0x68) included
  // GeForce4-class chips before Kelvin (NV17, NV18, NV1F): CR42/CR53/CR54/CR58 only during vertical retrace (6.1, 16).
  constexpr bool retrace_wait() const { return gf4 && chipset < 0x20; }
  // DITHER_NV11 exists on NV11 and the NV17 class (6.2 step 1).
  constexpr bool dither_nv11() const { return chipset == 0x11 || retrace_wait(); }
  // PRMVIO (sequencer, graphics, misc) has one copy per head from NV40; before, CR44 picks the head (6.1).
  constexpr uint32_t vio_offset(uint32_t head) const { return nv40() ? (head & 1u) * 0x2000u : 0u; }
  // C51 / C512 (PCI groups 0x0240, 0x03d0): their own FIFO values (12.1.5). nForce (0x01a0) and nForce2 (0x01f0): memory facts from PCI.
  constexpr bool c51_fifo() const { return (pci_device_id & 0x0ff0u) == 0x0240u || (pci_device_id & 0x0ff0u) == 0x03d0u; }
  constexpr bool nforce() const { return (pci_device_id & 0x0ff0u) == 0x01a0u; }
  constexpr bool nforce2() const { return (pci_device_id & 0x0ff0u) == 0x01f0u; }
};

// The NV04 facts of `chip` (1.3, 6.1, 12.1.4). BadArgument when the chip's display is not NV04-style.
[[nodiscard]] NvEvoStatus nv_evo_nv04_config(const NvEvoChip& chip, uint16_t pci_device_id, NvEvoNv04Config& out);

// One palette entry (6-bit or 8-bit components, as GENERAL_CONTROL bit 20 selects).
struct NvEvoNv04Rgb {
  uint8_t r = 0, g = 0, b = 0;
};

class NvEvoNv04Vga {
 public:
  static constexpr uint64_t kRetraceTimeoutUs = 650000;   // each half of the CR53/CR54 retrace wait (6.1)
  static constexpr uint32_t kOwnerTries = 4;              // NV11: CR44 rewrites before the owner is declared stuck (16)
  static constexpr uint32_t kPaletteBytes = 768;

  NvEvoNv04Vga(driver::IRegisterSpace& bar0, driver::ITimeSource& time, const NvEvoNv04Config& config);

  const NvEvoNv04Config& config() const { return config_; }
  driver::IRegisterSpace& bar0() { return bar0_; }
  driver::ITimeSource& time() { return time_; }
  // BadArgument for a head the chip does not have.
  [[nodiscard]] NvEvoStatus check_head(uint32_t head) const;

  // CRTC registers of `head` through 0x6013d4/0x6013d5 (+ head * 0x2000). `head` must be valid (check_head); bit 0 is used.
  uint8_t crtc(uint32_t head, uint8_t index);
  void set_crtc(uint32_t head, uint8_t index, uint8_t value);
  void update_crtc(uint32_t head, uint8_t index, uint8_t mask, uint8_t value);
  // The CR57/CR58 file (sub-index 0 to 15).
  uint8_t cr58(uint32_t head, uint8_t sub);
  void set_cr58(uint32_t head, uint8_t sub, uint8_t value);
  // Attribute registers: reads input status 1 to reset the flip-flop, writes the index with bit 5 (palette and display on) as
  // `display_on` says, then the data.
  uint8_t attr(uint32_t head, uint8_t index, bool display_on);
  void set_attr(uint32_t head, uint8_t index, uint8_t value, bool display_on);
  // Ends attribute programming: the flip-flop reset and an index write with bit 5 set, so the display shows again.
  void attr_display_on(uint32_t head);
  // Sequencer, graphics controller and misc output (PRMVIO; before NV40 they address the head CR44 selected).
  uint8_t seq(uint32_t head, uint8_t index);
  void set_seq(uint32_t head, uint8_t index, uint8_t value);
  uint8_t gr(uint32_t head, uint8_t index);
  void set_gr(uint32_t head, uint8_t index, uint8_t value);
  uint8_t misc(uint32_t head);
  void set_misc(uint32_t head, uint8_t value);
  uint8_t input_status0(uint32_t head);
  uint8_t input_status1(uint32_t head);
  // The palette (three bytes per entry, R, G, B, from entry 0): 768 bytes exactly, BadArgument otherwise.
  [[nodiscard]] NvEvoStatus read_palette(uint32_t head, ArrayView<uint8_t> out);
  [[nodiscard]] NvEvoStatus write_palette(uint32_t head, ArrayView<const uint8_t> rgb);
  uint8_t pixel_mask(uint32_t head);
  void set_pixel_mask(uint32_t head, uint8_t value);
  // One palette entry.
  NvEvoNv04Rgb palette_entry(uint32_t head, uint8_t index);
  void set_palette_entry(uint32_t head, uint8_t index, NvEvoNv04Rgb rgb);

  // CR1F: 0x57 unlocks the extended registers of the head, 0x99 locks them (6.1). lock_state() reads CR1F as it stands.
  void set_locked(uint32_t head, bool locked);
  uint8_t lock_state(uint32_t head);

  // Makes the shared legacy ports address `head` (CR44 of head 0: 0 head A, 3 head B), on two-head chips only (a one-head chip has
  // nothing to select and answers Ok). NV11: CR1F of both heads is read first, CR44 written, CR2E written twice with the same value,
  // and the owner read back; rewritten up to kOwnerTries times, then Timeout (16).
  [[nodiscard]] NvEvoStatus select_head(uint32_t head);
  // The current owner value (CR44 of head 0; on NV11 kOwnerTied when 0x1084 bit 28 says the heads are tied).
  uint8_t owner();

  // The synchronous sequencer reset around SR01 changes (6.1): begin writes SR00 = 1, end SR00 = 3.
  void sequencer_reset(uint32_t head, bool begin);
  // Sets or clears SR01 bit 5 (screen off) inside a sequencer reset (6.1, 12.1.6).
  void set_screen_off(uint32_t head, bool off);
  // VGA protect for a full state load (6.1): on = screen off and the sequencer held in reset; off = the reset released, then the screen
  // back on as `screen_on_after` says (a load that leaves the display blanked passes false).
  void protect(uint32_t head, bool on, bool screen_on_after = true);

  // Waits for the start and then the end of vertical retrace (input status 1 bit 3 set, then clear), kRetraceTimeoutUs each. Timeout when
  // either half does not come; DeviceLost when the port reads all-ones.
  [[nodiscard]] NvEvoStatus wait_vertical_retrace(uint32_t head);

 private:
  static constexpr uint32_t cio(uint32_t head) { return (head & 1u) * 0x2000u; }

  driver::IRegisterSpace& bar0_;
  driver::ITimeSource& time_;
  NvEvoNv04Config config_;
};

}  // namespace hardware::nv_evo
