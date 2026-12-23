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

// Display interrupts (docs/Hardware/AMD/DisplayCore.md section 14, source ids in DisplayCore.Tables.md section 3): decoding an IH ring
// entry (client, src_id, ctx_id) into the display event and its block instance, the reverse lookup (which entry a given event arrives
// as), the vblank source each generation uses, and enabling and acknowledging every interrupt the section's tables list, on DCN and DCE.
// The source tables are generated (generate_interrupt_tables.py, AmdDisplayInterruptTables.cpp). Nothing here keeps state: the decoder
// is a pure function and the enable/acknowledge writes go to the event's own register, so the IH handler and the display worker may
// both use it as long as one instance of a block has one writer at a time.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayCommon.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_display {

// What a source is. Other covers every listed source the driver has no use for (performance counters, I2C engine done, GTC, power-up
// of front ends, ...): it decodes, with its name, but has no enable here.
enum class AmdDisplayIrqKind : uint8_t {
  Other,
  VUpdateNoLock,       // DCN: OTG n double-buffer latch point without the lock (vblank and flip completion on DCN)
  VUpdate,             // DCE: D<n> V_UPDATE; DCN: DC_D<n>_OTG_V_UPDATE
  VStartup,            // DCN: OTG VSTARTUP
  VerticalInterrupt0,  // OTG/CRTC vertical interrupt 0 (vblank on DCE 8 and later)
  VBlank,              // DCE 6: D<n> VBLANK (source 1 + CRTC); DCN: DC_D<n>_VBLANK
  Flip,                // DCN: HUBP flip; DCE: GRPH page flip
  FlipAway,            // DCN: HUBP flip away
  Underflow,           // DCN: OPTC data underflow
  Hpd,                 // hot plug (connect/disconnect)
  HpdRx,               // HPD short pulse (DP sink IRQ)
  AuxSwDone,           // AUX software transaction done
  AuxLsDone,           // AUX link-status read done
  I2cSwDone,           // DC I2C engine software done
  DmcubOutbox0,        // DMCUB outbox, high priority (context 6)
  DmcubOutbox1,        // DMCUB outbox, low priority (context 8): the notifications of 10.2
  Dmcu,                // DMCU internal / SCP
  Abm,                 // ABM ready / backlight update
  AudioFormatChanged,  // Azalia endpoint format change
  AudioEnabled,
  AudioDisabled,
};

inline constexpr uint8_t kAmdDisplayIrqAnyContext = 0xFF;     // a table row without a context id: any context
inline constexpr uint32_t kAmdDisplayIhClientLegacy = 0;      // DCE 6 to 11
inline constexpr uint32_t kAmdDisplayIhClientDce = 0x04;      // SOC15_IH_CLIENTID_DCE: DCE 12 and every DCN

// One row of Tables section 3.
struct AmdDisplayIrqSource {
  uint8_t src_id;
  uint8_t ctx_id;               // kAmdDisplayIrqAnyContext where the table gives none
  AmdDisplayIrqKind kind;
  uint8_t instance;             // 0-based OTG/CRTC, pipe, HPD, AUX, endpoint, ABM number
  const char* name;             // the table's source name
};
static_assert(sizeof(AmdDisplayIrqSource) <= 16, "source rows stay small: the decoder scans them");

// The generated tables, sorted by (src_id, ctx_id).
[[nodiscard]] ArrayView<const AmdDisplayIrqSource> amd_display_dcn_irq_sources();
[[nodiscard]] ArrayView<const AmdDisplayIrqSource> amd_display_dce_irq_sources();

// A decoded IH entry.
struct AmdDisplayIrq {
  AmdDisplayIrqKind kind = AmdDisplayIrqKind::Other;
  uint8_t instance = 0;
  const char* name = nullptr;
};

// The IH client the display's interrupts arrive on (legacy 0 on DCE 6 to 11, SOC15 DCE 0x04 on DCE 12 and DCN); ~0u for Unknown.
[[nodiscard]] uint32_t amd_display_ih_client(AmdDisplayVersion version);
// Decode one IH entry. Empty when the client is not the display's or the (src_id, ctx_id) pair is in no table. DCE: a vertical-interrupt
// source (19..24) whose ext id is not in the table still names its CRTC (section 14: the source id alone identifies the CRTC) and decodes
// as that CRTC's vertical interrupt 0; DCE 6 adds the VBLANK sources 1..6.
[[nodiscard]] Optional<AmdDisplayIrq> amd_display_decode_irq(AmdDisplayVersion version, uint32_t client, uint32_t src_id, uint32_t ctx_id);

// Where an event arrives: the IH client and the (src_id, ctx_id) of the row (ctx kAmdDisplayIrqAnyContext: any).
struct AmdDisplayIrqRoute {
  uint32_t client = 0;
  uint8_t src_id = 0;
  uint8_t ctx_id = kAmdDisplayIrqAnyContext;
};
[[nodiscard]] Optional<AmdDisplayIrqRoute> amd_display_irq_route(AmdDisplayVersion version, AmdDisplayIrqKind kind, uint32_t instance);

// The interrupt the reference driver takes vblank (and, on DCN, flip completion) from: DCN VUPDATE_NO_LOCK, DCE 8 to 12 the vertical
// interrupt 0, DCE 6 the VBLANK source.
[[nodiscard]] AmdDisplayIrqKind amd_display_vblank_kind(AmdDisplayVersion version);

// Enable and acknowledge (section 14's two tables). Kinds outside those tables return NotSupported; a kind the generation lacks (VStartup
// on DCE, V_UPDATE on DCN) as well. HPD enable arms the polarity opposite to the current sense (AmdDisplayHpd::set_interrupt), and its
// acknowledgement re-arms it (AmdDisplayHpd::handle_interrupt): `connected`, if given, gets the sense after an HPD acknowledgement.
class AmdDisplayInterrupts {
 public:
  AmdDisplayInterrupts(AmdDisplayRegisterMap& registers, driver::ITimeSource& time, AmdDisplayVersion version)
      : registers_(registers), time_(time), version_(version), dcn_(amd_display_is_dcn(version)) {}

  [[nodiscard]] AmdDisplayStatus set_enabled(AmdDisplayIrqKind kind, uint32_t instance, bool enable);
  [[nodiscard]] AmdDisplayStatus acknowledge(AmdDisplayIrqKind kind, uint32_t instance, bool* connected = nullptr);

 private:
  [[nodiscard]] AmdDisplayStatus set_enabled_dcn(AmdDisplayIrqKind kind, uint32_t instance, bool enable);
  [[nodiscard]] AmdDisplayStatus set_enabled_dce(AmdDisplayIrqKind kind, uint32_t instance, bool enable);
  [[nodiscard]] AmdDisplayStatus acknowledge_dcn(AmdDisplayIrqKind kind, uint32_t instance);
  [[nodiscard]] AmdDisplayStatus acknowledge_dce(AmdDisplayIrqKind kind, uint32_t instance);

  AmdDisplayRegisterMap& registers_;
  driver::ITimeSource& time_;
  AmdDisplayVersion version_;
  bool dcn_;
};

}  // namespace hardware::amd_display
