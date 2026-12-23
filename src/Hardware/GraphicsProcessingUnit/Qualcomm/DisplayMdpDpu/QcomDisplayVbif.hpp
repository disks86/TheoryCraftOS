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

// The VBIF, the AXI bridge of the display's fetch and writeback clients (docs/Hardware/Qualcomm/DisplayMdpDpu.md 5.14, 7.2 step 5):
// memory types, the outstanding-transaction limits with their halt handshake, the dynamic OT table of writeback-to-display clients,
// the QoS priority remap and the error registers. It is a register region of its own (`vbif`).
//
// The limit, remap and memory-type registers hold several clients each and are read-modify-written (section 6): the caller
// serializes calls on one Vbif. set_ot_limit may sleep (the halt poll), so not under a spin lock.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayCatalog.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayIo.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayTop.hpp"

namespace hardware::qcom_display {

namespace vbif_reg {
inline constexpr uint32_t kVersion = 0x000, kWriteGatherEn = 0x0ac, kInRdLimConf0 = 0x0b0, kInWrLimConf0 = 0x0c0, kAmemtypeConf0 = 0x160,
                          kAmemtypeConf1 = 0x164, kXinPndErr = 0x190, kXinSrcErr = 0x194, kXinClrErr = 0x19c, kXinHaltCtrl0 = 0x200,
                          kXinHaltCtrl1 = 0x204, kQosRpRemap000 = 0x550;
inline constexpr uint32_t kMaxClients = 16;
inline constexpr uint32_t kHaltPollUs = 500;
}  // namespace vbif_reg

// One client's OT limit request (5.14).
struct OtLimitRequest {
  uint8_t xin;
  bool write;              // a writeback client (else a fetch client)
  bool writeback_display;  // "WFD": writeback to a display (dynamic OT applies)
  uint32_t width, height, fps;
};

enum class OtResult : uint8_t {
  Unchanged,      // the limit was 0 (leave alone) or the field already held it
  Updated,        // written and the halt was acknowledged
  HaltTimeout,    // written, but the halt was not acknowledged in time (the halt request was cleared anyway)
  BadClient,      // xin beyond the registers
};

struct VbifErrors {
  uint32_t pending, source;
};

class Vbif {
 public:
  Vbif(driver::IRegisterSpace& vbif, const VbifConfig& config, driver::ITimeSource& time) : vbif_(vbif), config_(config), time_(time) {}

  // 7.2 step 5: memtype[j] of the catalog into client j's 3-bit field (CONF0 for clients 0..7, CONF1 for 8..15).
  void init_memory_types();

  // The limit the request gets: the default read or write limit, or for a writeback-to-display client on a VBIF with dynamic OT the
  // first table entry whose pixel rate is not exceeded (the default when none is).
  uint32_t ot_limit_for(const OtLimitRequest& request) const;
  // The sequence of 5.14. `top` and `clock` force the client clock on around the halt when given (released afterwards if this call
  // turned it on); a client without a force control is simply not forced.
  [[nodiscard]] OtResult set_ot_limit(const OtLimitRequest& request, Top* top, const ClockClientRef& clock);

  // QoS remap (5.14) for a client from the RT or NRT priority table; Unsupported without the QoS-remap feature.
  [[nodiscard]] BlockError set_qos_remap(uint8_t xin, bool real_time, Top* top, const ClockClientRef& clock);

  // Reads XIN_PND_ERR and XIN_SRC_ERR, then clears every client's error (XIN_CLR_ERR all ones).
  VbifErrors clear_errors();

 private:
  driver::IRegisterSpace& vbif_;
  const VbifConfig& config_;
  driver::ITimeSource& time_;
};

}  // namespace hardware::qcom_display
