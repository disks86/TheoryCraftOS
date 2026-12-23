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

// Display clocks, the DCCG and power gating (docs/Hardware/AMD/DisplayCore.md sections 15.1 to 15.3): the DENTIST divider IDs and the
// direct DISPCLK/DPPCLK programming of DCN 2.x with the FIFO correction around DID 127, the per-pipe DPP DTO, the DCCG timer dividers
// (with the DCN 2.1 S0i3 marker of section 16), the APU and dGPU SMU display mailboxes, and the per-domain power gates.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayRegisterMap.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_display {

enum class ClockStatus : uint8_t { Ok, NotSupported, MissingRegister, BadArgument, Timeout, Busy, Failed, UnknownCommand, Rejected };

// DENTIST: a divider ID selects a divider in quarter steps; clock = 4 * VCO / quarters. 0 for a DID outside 0x08..0x7F.
[[nodiscard]] uint32_t amd_display_dentist_quarters(uint32_t did);
[[nodiscard]] uint32_t amd_display_dentist_clock_khz(uint32_t vco_khz, uint32_t did);
// The DID that gives at least `target_khz`: the largest DID whose divider is at most 4 * VCO / target; 0x7F for a target of 0,
// 0x08 when the target is above VCO / 2.
[[nodiscard]] uint32_t amd_display_dentist_did(uint32_t vco_khz, uint32_t target_khz);

// An OTG driving a DIG stream encoder: what the DID-127 FIFO correction touches.
struct AmdDisplayActiveStream {
  uint8_t otg;
  uint8_t dig;
};

// The power-gating domain of a block (15.3), or -1 if the version has none for it.
enum class PgBlock : uint8_t { Hubp, Dpp, Dsc, IoClocks, Planes, Hpo };
[[nodiscard]] int32_t amd_display_pg_domain(AmdDisplayVersion version, PgBlock block, uint32_t instance);

class AmdDisplayClocks {
 public:
  AmdDisplayClocks(AmdDisplayRegisterMap& registers, driver::ITimeSource& time, AmdDisplayVersion version)
      : registers_(registers), time_(time), version_(version) {}

  // DCN 2.x: write DISPCLK's DID and wait for the change (50 us x 2000), with the FIFO correction when leaving or entering DID 127.
  [[nodiscard]] ClockStatus set_dispclk_did(uint32_t did, ArrayView<const AmdDisplayActiveStream> streams);
  // DCN 2.x: DPPCLK's DID (5 us x 100). Always after DISPCLK.
  [[nodiscard]] ClockStatus set_dppclk_did(uint32_t did);
  // 15.2 DPP DTO of one pipe: phase = ceil(255 * requested / reference), modulo 0xFF, enable; requested 0 only clears the enable.
  [[nodiscard]] ClockStatus set_dpp_dto(uint32_t pipe, uint32_t requested_khz, uint32_t reference_khz);
  // 15.2 timer dividers (DCN 2.0, 2.0.1: 100 MHz reference; DCN 2.1: 48 MHz, skipped when the S0i3 marker 0x00120464 is in
  // MICROSECOND_TIME_BASE_DIV). `skipped`, if given, tells whether the marker caused the skip.
  [[nodiscard]] ClockStatus init_timer_dividers(bool* skipped = nullptr);
  // 15.3: gate (true: off) or ungate one domain and wait for the state machine.
  [[nodiscard]] ClockStatus power_gate(uint32_t domain, bool off, uint32_t timeout_us);
  // The same with the block's domain and the version's timeout.
  [[nodiscard]] ClockStatus power_gate_block(PgBlock block, uint32_t instance, bool off);
  // The DID DISPCLK runs at now (DENTIST_DISPCLK_CNTL.DENTIST_DISPCLK_WDIVIDER; DCN 2.x and 3.2, where the SMU writes it).
  [[nodiscard]] ClockStatus read_dispclk_did(uint32_t* did);
  // 15.1 FIFO correction of every stream: add (entering DID 127) 12 - N pixels or drop (leaving it) N - 4, N = the DIG FIFO's average
  // level / 4, with DCCG_FIFO_ERRDET_OVR_EN set around each stream's pulses.
  [[nodiscard]] ClockStatus fifo_correction(ArrayView<const AmdDisplayActiveStream> streams, bool add);
  // Whether the version's tables have every register the correction of these streams touches (DCN 3.2's companion lists no
  // DIG_FIFO_STATUS, so a DCN 3.2 stream cannot be corrected).
  [[nodiscard]] bool fifo_correction_possible(ArrayView<const AmdDisplayActiveStream> streams) const;

 private:
  [[nodiscard]] ClockStatus write_dispclk_did(uint32_t did);

  AmdDisplayRegisterMap& registers_;
  driver::ITimeSource& time_;
  AmdDisplayVersion version_;
};

// 15.1 SMU display mailbox: APU (MP1 C2PMSG_67/83/91 at MP SEG0 0x16000), dGPU (absolute dwords 0x1628A/0x16273/0x16274) or the DCN 6.0
// DALSMC mailbox (DisplayCore.Dcn60.md 5.1: message 0x162A2, response 0x162A3, four arguments 0x162A4..0x162A7; the first wait's outcome
// is not checked, the message is sent anyway).
enum class SmuMailboxKind : uint8_t { Apu, DiscreteGpu, Dalsmc };
class AmdDisplaySmuMailbox {
 public:
  AmdDisplaySmuMailbox(driver::IRegisterSpace& mmio, driver::ITimeSource& time, SmuMailboxKind kind) : mmio_(mmio), time_(time), kind_(kind) {}
  // Send one message; `value`, if given, gets the returned value (read back from the (first) argument register).
  [[nodiscard]] ClockStatus send(uint32_t message, uint32_t argument, uint32_t* value = nullptr);
  // DALSMC: all four arguments (unused ones 0). On the other mailboxes only the first may be non-zero (BadArgument otherwise).
  [[nodiscard]] ClockStatus send4(uint32_t message, const uint32_t (&arguments)[4], uint32_t* value = nullptr);
  SmuMailboxKind kind() const { return kind_; }
  uint64_t message_offset() const;
  uint64_t argument_offset(uint32_t index = 0) const;
  uint64_t response_offset() const;

 private:
  driver::IRegisterSpace& mmio_;
  driver::ITimeSource& time_;
  SmuMailboxKind kind_;
};

// SetHardMinByFreq and friends (dGPU): clock id << 16 | MHz.
[[nodiscard]] constexpr uint32_t amd_display_smu_clock_argument(uint32_t clock_id, uint32_t mhz) { return clock_id << 16 | (mhz & 0xFFFF); }

}  // namespace hardware::amd_display
