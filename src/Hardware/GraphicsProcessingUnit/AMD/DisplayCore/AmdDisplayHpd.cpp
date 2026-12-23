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

#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayHpd.hpp"

namespace hardware::amd_display {

namespace {
using R = AmdDisplayReg;
using Fd = AmdDisplayField;
using S = AmdDisplayStatus;
}  // namespace

AmdDisplayHpdFilter amd_display_hpd_filter(AmdDisplayHpdConnector connector) {
  switch (connector) {
    case AmdDisplayHpdConnector::Dvi:
    case AmdDisplayHpdConnector::Hdmi:
    case AmdDisplayHpdConnector::HdmiFrl:
      return {true, 50, 10};   // 500 ms connect, 100 ms disconnect
    case AmdDisplayHpdConnector::DisplayPort:
    case AmdDisplayHpdConnector::DisplayPortMst:
      return {true, 8, 0};     // 80 ms, 0
    case AmdDisplayHpdConnector::Edp:
    case AmdDisplayHpdConnector::Lvds:
      break;
  }
  return {false, 0, 0};
}

AmdDisplayStatus AmdDisplayHpd::enable(uint32_t hpd, AmdDisplayHpdConnector connector) {
  if (!registers_.has(R::DcHpdControl, hpd)) [[unlikely]] return S::MissingRegister;
  const AmdDisplayHpdFilter filter = amd_display_hpd_filter(connector);
  if (filter.program) {
    const S status = amd_update(registers_, R::DcHpdToggleFiltCntl, hpd,
                                {{Fd::DcHpdToggleFiltCntl_DcHpdConnectIntDelay, filter.connect_delay},
                                 {Fd::DcHpdToggleFiltCntl_DcHpdDisconnectIntDelay, filter.disconnect_delay}});
    if (status != S::Ok) [[unlikely]] return status;
  }
  return amd_update_field(registers_, Fd::DcHpdControl_DcHpdEn, hpd, 1);
}

AmdDisplayStatus AmdDisplayHpd::disable(uint32_t hpd) {
  return amd_update_field(registers_, Fd::DcHpdControl_DcHpdEn, hpd, 0);
}

AmdDisplayStatus AmdDisplayHpd::connected(uint32_t hpd, bool* is_connected) {
  uint32_t value = 0;
  if (!registers_.read_field(Fd::DcHpdIntStatus_DcHpdSenseDelayed, hpd, &value)) [[unlikely]] return S::MissingRegister;
  *is_connected = value != 0;
  return S::Ok;
}

AmdDisplayStatus AmdDisplayHpd::raw_sense(uint32_t hpd, bool* sense) {
  uint32_t value = 0;
  if (!registers_.read_field(Fd::DcHpdIntStatus_DcHpdSense, hpd, &value)) [[unlikely]] return S::MissingRegister;
  *sense = value != 0;
  return S::Ok;
}

AmdDisplayStatus AmdDisplayHpd::set_interrupt(uint32_t hpd, bool enable) {
  if (!enable) return amd_update_field(registers_, Fd::DcHpdIntControl_DcHpdIntEn, hpd, 0);
  bool sense = false;
  const S status = connected(hpd, &sense);
  if (status != S::Ok) [[unlikely]] return status;
  return amd_update(registers_, R::DcHpdIntControl, hpd,
                    {{Fd::DcHpdIntControl_DcHpdIntAck, 0}, {Fd::DcHpdIntControl_DcHpdIntPolarity, sense ? 0u : 1u}, {Fd::DcHpdIntControl_DcHpdIntEn, 1}});
}

AmdDisplayStatus AmdDisplayHpd::handle_interrupt(uint32_t hpd, bool* is_connected) {
  S status = amd_update_field(registers_, Fd::DcHpdIntControl_DcHpdIntAck, hpd, 1);
  if (status != S::Ok) [[unlikely]] return status;
  if ((status = connected(hpd, is_connected)) != S::Ok) [[unlikely]] return status;
  // The ack bit is a write-1 pulse: write the polarity without it, so the update does not acknowledge a second event.
  return amd_update(registers_, R::DcHpdIntControl, hpd,
                    {{Fd::DcHpdIntControl_DcHpdIntAck, 0}, {Fd::DcHpdIntControl_DcHpdIntPolarity, *is_connected ? 0u : 1u}});
}

AmdDisplayStatus AmdDisplayHpd::set_rx_interrupt(uint32_t hpd, bool enable) {
  return amd_update_field(registers_, Fd::DcHpdIntControl_DcHpdRxIntEn, hpd, enable ? 1 : 0);
}

AmdDisplayStatus AmdDisplayHpd::acknowledge_rx_interrupt(uint32_t hpd) {
  return amd_update_field(registers_, Fd::DcHpdIntControl_DcHpdRxIntAck, hpd, 1);
}

}  // namespace hardware::amd_display
