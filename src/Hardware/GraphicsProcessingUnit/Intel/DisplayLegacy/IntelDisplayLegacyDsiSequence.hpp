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

// The VBT MIPI sequences of a DSI panel (docs/Hardware/Intel/DisplayLegacy.md sections 12.22.1 and 12.22.2; the block 53 format is in
// DisplaySkylakeAndLater.md section 8):
//
//   - DsiSequences::parse(): finds the panel's entry in block 53 (versions 1 to 3), walks every sequence once to check its structure
//     (element lengths on versions 1 and 2, the sizes on version 3) and keeps a view of each sequence's elements. fixup() is the
//     Valleyview/Cherryview fix-up that splits a deassert-reset part off the init-OTP sequence.
//   - DsiSocGpio: the GPIO element on Valleyview (north-core pads) and Cherryview (four communities), and the board GPIOs.
//   - DsiSequenceRunner: runs one sequence: packets through the DSI generic FIFO, delays, GPIOs, I2C writes on the SoC I2C controller,
//     PMIC read-modify-writes, with the board's panel-enable and backlight-enable GPIOs around the power and backlight sequences.
//
// The SoC I2C controller, the PMIC and the GPIO communities are outside the display engine: their ACPI resources are found by the
// family unit, which lends them through the interfaces below. Without one, the elements that need it fail with NotAvailable and the
// rest of the sequence still runs.
//
// The views returned by parse() point into the VBT buffer: it must outlive the DsiSequences. Concurrency: under the mode-set lock.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyDsiFifo.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyIo.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::intel_display_legacy {

// Sequence IDs (block 53).
enum class DsiSequenceId : uint8_t {
  DeassertReset = 1,
  InitOtp = 2,
  DisplayOn = 3,
  DisplayOff = 4,
  AssertReset = 5,
  BacklightOn = 6,
  BacklightOff = 7,
  TearOn = 8,
  TearOff = 9,
  PowerOn = 10,
  PowerOff = 11,
};
inline constexpr uint32_t kDsiSequenceCount = 12;   // index = ID, 0 unused

enum class DsiSequencesStatus : uint8_t {
  Ok,
  NoBlock,         // block 53 is absent or empty
  BadVersion,      // sequence block version 0 or 4 and later
  NoPanelEntry,    // no entry for the panel (the walk over the entries ended first)
  Malformed,       // an entry, a sequence or an element runs past its data, an unknown sequence ID, or (v1/v2) an unknown element
};
[[nodiscard]] const char* dsi_sequences_status_name(DsiSequencesStatus status);

struct DsiSequences {
  uint8_t version = 0;                             // 1 to 3
  ConstByteView sequence[kDsiSequenceCount];       // the elements of each sequence (after its ID and, on v3, its size); empty: absent
  bool fixed_up = false;                           // fixup() split the init-OTP sequence

  [[nodiscard]] bool has(DsiSequenceId id) const { return !sequence[static_cast<uint8_t>(id)].empty(); }
  [[nodiscard]] ConstByteView of(DsiSequenceId id) const { return sequence[static_cast<uint8_t>(id)]; }

  // `block` is block 53's data as Vbt::find_block returns it (version byte first; on version 3 the u32 size follows it).
  [[nodiscard]] static DsiSequencesStatus parse(ConstByteView block, uint8_t panel_id, DsiSequences* out);
  // The fix-up of section 12.22.1 (video-mode panels, versions 1 and 2, init OTP and assert reset present, deassert reset absent).
  // Returns true when it split the init-OTP sequence.
  bool fixup(bool video_mode);
};

// ---- Providers outside the display engine ------------------------------------------------------------------------------------------

// The SoC ("designware") I2C controller that the VBT I2C element names. The provider finds the controller from the graphics device's
// ACPI `_CRS` I2cSerialBus resource with the same target address, the VBT bus number being only a fallback.
class IDsiI2c {
 public:
  // One I2C write of `bytes` to the 7-bit `address`. Ok, LinkFailed (no acknowledge) or NotAvailable (no such controller).
  [[nodiscard]] virtual DisplayStatus write(uint8_t vbt_bus, uint16_t address, ConstByteView bytes) = 0;

 protected:
  constexpr IDsiI2c() = default;
  ~IDsiI2c() = default;
};

// The PMIC of a Valleyview/Cherryview board, as 8-bit registers numbered as the PMIC's own register map (16-bit numbers on Whiskey
// Cove). The provider owns its bus.
enum class PmicKind : uint8_t { CrystalCove, Axp288, WhiskeyCove, DollarCoveTi };
class IDsiPmic {
 public:
  [[nodiscard]] virtual PmicKind kind() const = 0;
  [[nodiscard]] virtual DisplayStatus read(uint16_t reg, uint8_t* value) = 0;
  [[nodiscard]] virtual DisplayStatus write(uint16_t reg, uint8_t value) = 0;
  // X-Powers AXP288: the PMIC bus is shared with the P-unit; the access holds the P-unit's I2C semaphore between these two calls.
  [[nodiscard]] virtual DisplayStatus acquire_punit_bus() = 0;
  virtual void release_punit_bus() = 0;

 protected:
  constexpr IDsiPmic() = default;
  ~IDsiPmic() = default;
};

// The PMIC register a VBT PMIC element names (section 12.22.1): Crystal Cove only at I2C address 0x6E, AXP288 at 0x34, Dollar Cove TI
// at 0x5E, each with an 8-bit register; Whiskey Cove takes the address as the high byte of a 16-bit register number. Empty when the
// element does not fit the PMIC.
[[nodiscard]] Optional<uint16_t> pmic_register_of(PmicKind kind, uint16_t i2c_address, uint32_t reg);
// new = (old & ~mask) | (value & mask) on an 8-bit register (a mask above bit 7 is refused), with the AXP288 semaphore.
[[nodiscard]] DisplayStatus pmic_update(IDsiPmic& pmic, uint16_t reg, uint8_t value, uint8_t mask);

// Crystal Cove registers used by the display (section 12.22.2 and 12.22.3).
namespace crystal_cove {
inline constexpr uint16_t kI2cAddress = 0x6E;
inline constexpr uint16_t kPwm0ClockDivider = 0x4B;
inline constexpr uint16_t kPwm0DutyCycle = 0x4E;
inline constexpr uint16_t kBacklightEnable = 0x51;
inline constexpr uint16_t kGpioPanelControl = 0x52;   // bit 0: the panel enable (virtual GPIO 94)
}  // namespace crystal_cove

// ---- GPIO element ----------------------------------------------------------------------------------------------------------------

// The GPIO communities, mapped by the family unit from their ACPI `_CRS` (Valleyview INT33FC _UID 2; Cherryview INT33FF _UID 2, 3, 1, 4
// in the order of gpio::kCherryviewCommunities: North, East, Southwest, Southeast). A community not given is NotAvailable.
struct DsiGpioCommunities {
  driver::IRegisterSpace* valleyview_north = nullptr;
  driver::IRegisterSpace* cherryview[4] = {nullptr, nullptr, nullptr, nullptr};
};

class DsiSocGpio {
 public:
  DsiSocGpio(Platform platform, const DsiGpioCommunities& communities) : platform_(platform), communities_(communities) {}

  // Valleyview north-core pin 0 to 27 as an output at `level`: CONF0 function 0 (rewritten when not), then VAL with both buffers
  // enabled and bit 0 = level. InvalidArgument for a pin the community does not have.
  [[nodiscard]] DisplayStatus set_valleyview(uint8_t pin, bool level);
  // Cherryview community (index into kCherryviewCommunities) pin as an output: a locked pad only when its GPIO enable is set
  // (WrongState otherwise), else the triggering cleared and the GPIO enable set (a Hi-Z pad becomes an input first); then the TX state
  // and GPO mode.
  [[nodiscard]] DisplayStatus set_cherryview(uint8_t community, uint8_t pin, bool level);
  // The VBT GPIO element of section 12.22.2 (the element's bytes without the opcode and the v3 size).
  [[nodiscard]] DisplayStatus run_element(uint8_t version, ConstByteView element);

 private:
  Platform platform_;
  DsiGpioCommunities communities_;
};

// ---- The sequence runner --------------------------------------------------------------------------------------------------------

// The board GPIOs around the sequences (section 12.22.2, by the VBT `pwm_blc`).
enum class DsiBoardControl : uint8_t { Pmic, Soc };

struct DsiSequenceSetup {
  uint8_t ports = 1;                 // kDsiPortA / kDsiPortC bits (IntelDisplayLegacyDsiPll.hpp)
  DsiBoardControl board = DsiBoardControl::Soc;
  IDsiI2c* i2c = nullptr;
  IDsiPmic* pmic = nullptr;
  DsiGpioCommunities gpio;
};

class DsiSequenceRunner {
 public:
  DsiSequenceRunner(const DisplayIo& io, const DsiSequences& sequences, const DsiSequenceSetup& setup);

  // Runs sequence `id` (absent: Ok, nothing done), with the panel GPIO set before power-on and cleared after power-off, the backlight
  // GPIO set before backlight-on and cleared after backlight-off. Every element runs even after one fails; the first failure is
  // returned (the reference logs and goes on). A malformed element stops the sequence (InvalidArgument).
  [[nodiscard]] DisplayStatus run(DsiSequenceId id);
  // At load: the board GPIOs taken over in the state matching whether the firmware left the panel on.
  [[nodiscard]] DisplayStatus take_over(bool panel_on);

  // What the last run did (for tests and the boot log).
  uint32_t packets_sent() const { return packets_; }
  uint32_t elements_skipped() const { return skipped_; }

 private:
  [[nodiscard]] DisplayStatus run_elements(ConstByteView elements);
  [[nodiscard]] DisplayStatus send_packet(ConstByteView element);
  [[nodiscard]] DisplayStatus i2c_element(ConstByteView element);
  [[nodiscard]] DisplayStatus pmic_element(ConstByteView element);
  [[nodiscard]] DisplayStatus panel_gpio(bool level);
  [[nodiscard]] DisplayStatus backlight_gpio(bool level);
  [[nodiscard]] uint8_t port_of(uint8_t sequence_port) const;

  DisplayIo io_;
  DsiSequences sequences_;
  DsiSequenceSetup setup_;
  DsiPacketFifo fifo_;
  DsiSocGpio gpio_;
  uint32_t packets_ = 0;
  uint32_t skipped_ = 0;
};

}  // namespace hardware::intel_display_legacy
