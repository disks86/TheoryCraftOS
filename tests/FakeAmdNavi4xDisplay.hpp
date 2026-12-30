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

// The DCN 4.0.1 board of the Navi 4x display tests (AmdNavi4xDisplayEngineTest): a register model with the answers DisplayCore's bring-up
// waits for (OTG lock and blank state mirrored, MPCC idle, HUBP without outstanding requests, power-gating status following its
// configuration, the DCHUB global timer), DisplayCore's DMCUB model and display mailbox model, a recording VBIOS, a DMCUB file and three
// links (DP on PHY A with HPD 1, HDMI on PHY B with HPD 2, eDP on PHY C without HPD).
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <map>
#include <utility>
#include <vector>
#include "FakeAmdDisplayDmub.hpp"
#include "FakeAmdDisplaySmu.hpp"
#include "FakeAmdDisplayVbios.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayClockRequests.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xDisplayEngine.hpp"
#include "RegisterModel.hpp"

namespace navi4xdisplaytest {

using namespace hardware;
using namespace hardware::amd_navi4x;
using namespace drivertest;
using amd_display_test::FakeAmdDisplayVbios;
using R = amd_display::AmdDisplayReg;
using Fd = amd_display::AmdDisplayField;
using S = amd_display::AmdDisplayStatus;

inline constexpr uint64_t kDmubGpu = 0x0000'0080'0010'0000ull;
inline constexpr uint64_t kWatermarkGpu = 0x0000'0080'0020'0400ull;
inline constexpr uint32_t kPspVersion = 0x00230054;

inline amd_core::IpEntry dce_entry(uint8_t major, uint8_t minor, uint8_t revision) {
  amd_core::IpEntry e;
  e.version.major = major;
  e.version.minor = minor;
  e.version.revision = revision;
  return e;
}

inline DisplayIdentity display_of() {
  DisplayIdentity d;
  const amd_core::IpEntry dce = dce_entry(4, 1, 0);
  const S status = display_identity(&dce, 0x7550, 0x40, &d);
  if (status != S::Ok) printf("  display_identity returned %u\n", unsigned(status));
  return d;
}

struct Rig {
  RegisterModel mmio{"dcn401", 0x1000000};
  FakeDriverTime time;
  DisplayIdentity identity;
  amd_display::AmdDisplayRegisterMap map;
  FakeAmdDisplayVbios vbios;
  FakeAmdDisplayDmub dmub;
  FakeAmdDisplaySmu smu;
  amd_display::AmdDisplayClockRequests ids;   // the message ids of the version
  std::map<uint64_t, std::vector<std::pair<Fd, Fd>>> mirrors;
  std::vector<uint8_t> dmcub_file;
  std::vector<uint8_t> vbios_image;
  std::vector<uint8_t> dmub_memory;
  std::vector<uint8_t> watermarks = std::vector<uint8_t>(kWatermarkTableBytes, 0xEE);
  amd_display::AmdDisplayDmubLayout layout;
  DisplayLinks links;
  uint32_t refuse_message = 0;   // a message id the SMU answers 0xFF

  Rig()
      : identity(display_of()),
        map(mmio, amd_display::amd_display_register_table(identity.identity.version), identity.segments),
        dmub(mmio, map),
        smu(mmio, amd_display::SmuMailboxKind::DiscreteGpu),
        ids(mmio, time, identity.identity.version) {
    for (uint32_t i = 0; i < 6; ++i) {
      mirror(Fd::OtgMasterUpdateLock_OtgMasterUpdateLock, Fd::OtgMasterUpdateLock_UpdateLockStatus, i);
      mirror(Fd::OtgBlankControl_OtgBlankDataEn, Fd::OtgBlankControl_OtgCurrentBlankState, i);
      if (has(Fd::MpccStatus_MpccIdle, i)) set(Fd::MpccStatus_MpccIdle, 1, i);
      if (has(Fd::MpccStatus_MpccDisabled, i)) set(Fd::MpccStatus_MpccDisabled, 1, i);
      if (has(Fd::DchubpCntl_HubpNoOutstandingReq, i)) set(Fd::DchubpCntl_HubpNoOutstandingReq, 1, i);
    }
    const Fd gate = map.has_field(Fd::DomainPgConfig_DomainNPowerGate) ? Fd::DomainPgConfig_DomainNPowerGate : Fd::DomainPgConfig_DomainPowerGate;
    const Fd pg = map.has_field(Fd::DomainPgStatus_DomainNPgfsmPwrStatus) ? Fd::DomainPgStatus_DomainNPgfsmPwrStatus
                                                                         : Fd::DomainPgStatus_DomainPgfsmPwrStatus;
    for (uint32_t d = 0; d < 32 && map.has_field(gate) && map.has_field(pg); ++d) {
      uint64_t config = 0, status = 0;
      if (!map.offset(R::DomainPgConfig, d, &config) || !map.offset(R::DomainPgStatus, d, &status)) continue;
      const uint32_t bit = map.field(gate).mask(), off = map.field(pg).place(2);
      mmio.define(config).on_write([this, status, bit, off](uint64_t v) { mmio.poke(status, (v & bit) != 0 ? off : 0); });
    }
    for (auto& entry : mirrors) {
      const uint64_t offset = entry.first;
      mmio.define(offset).on_write([this, offset](uint64_t v) {
        for (const auto& [from, to] : mirrors[offset]) {
          mmio.poke_bits(offset, map.field(to).place(map.field(from).take(uint32_t(v))), map.field(to).mask());
        }
      });
    }
    set(Fd::DchubbubGlobalTimerCntl_DchubbubGlobalTimerEnable, 1);
    set(Fd::DchubbubGlobalTimerCntl_DchubbubGlobalTimerRefdiv, 2);
    set(Fd::CcDcPipeDis_DcDmcubEnable, 1);
    // DENTIST as the PMFW left it: DISPCLK DID 0x20 (q = 32: 450 MHz at 3.6 GHz), DPPCLK DID 0x40 (q = 64: 225 MHz).
    set(Fd::DentistDispclkCntl_DentistDispclkWdivider, 0x20);
    set(Fd::DentistDispclkCntl_DentistDppclkWdivider, 0x40);
    dmub.install();
    smu.answer = [this](const FakeAmdDisplaySmu::Message& m) {
      FakeAmdDisplaySmu::Reply reply;
      reply.response = (refuse_message != 0 && m.id == refuse_message) ? 0xFF : 1;
      return reply;
    };
    FakeDmubFileSpec spec;
    dmcub_file = fake_dmub_file(spec);
    vbios_image.assign(0x10000, 0x5A);
    amd_display::AmdDisplayDmubImage image;
    if (amd_display::amd_display_parse_dmub_image(ConstByteView(dmcub_file.data(), dmcub_file.size()), &image) !=
            amd_display::AmdDisplayDmubImageError::Ok ||
        !amd_display::amd_display_dmub_layout(image, uint32_t(vbios_image.size()), &layout)) {
      printf("  no DMCUB layout\n");
    }
    dmub_memory.assign(size_t(layout.total_bytes), 0xCC);
    dmub.mailbox = dmub_memory.data() + layout.window[4].offset;
    // DP on PHY A with HPD 1, HDMI on PHY B with HPD 2, an eDP panel on PHY C without HPD.
    links.count = 3;
    links.links[0].transmitter.transmitter = 0;
    links.links[0].transmitter.dig = 0;
    links.links[0].transmitter.hpd = 0;
    links.links[0].transmitter.mode = amd_display::AmdVbiosEncoderMode::DisplayPort;
    links.links[0].connector = amd_atom::AtomConnectorType::DisplayPort;
    links.links[0].has_hpd = true;
    links.links[1].transmitter.transmitter = 1;
    links.links[1].transmitter.dig = 1;
    links.links[1].transmitter.hpd = 1;
    links.links[1].transmitter.mode = amd_display::AmdVbiosEncoderMode::Hdmi;
    links.links[1].connector = amd_atom::AtomConnectorType::HdmiA;
    links.links[1].has_hpd = true;
    links.links[2].transmitter.transmitter = 2;
    links.links[2].transmitter.dig = 2;
    links.links[2].transmitter.mode = amd_display::AmdVbiosEncoderMode::DisplayPort;
    links.links[2].connector = amd_atom::AtomConnectorType::Edp;
    links.links[2].internal = true;
  }
  DisplayEngineSetup setup() {
    DisplayEngineSetup s;
    s.crystal_khz = 100'000;
    s.dentist_vco_khz = 3'600'000;
    s.links = &links;
    s.dmcub_file = ConstByteView(dmcub_file.data(), dmcub_file.size());
    s.vbios = ConstByteView(vbios_image.data(), vbios_image.size());
    s.dmub_memory = ByteView(dmub_memory.data(), dmub_memory.size());
    s.dmub_gpu_address = kDmubGpu;
    s.psp_version = kPspVersion;
    s.watermark_table = ByteView(watermarks.data(), watermarks.size());
    s.watermark_gpu_address = kWatermarkGpu;
    return s;
  }
  void mirror(Fd from, Fd to, uint32_t instance) {
    if (has(from, instance) && has(to, instance)) mirrors[at(from, instance)].push_back({from, to});
  }
  bool has(Fd f, uint32_t instance = 0) const {
    uint64_t offset = 0;
    return map.has_field(f) && map.offset(amd_display::kAmdDisplayFieldRegister[uint32_t(f)], instance, &offset);
  }
  uint64_t at(R reg, uint32_t instance = 0) const {
    uint64_t offset = 0;
    return map.offset(reg, instance, &offset) ? offset : ~uint64_t{0};
  }
  uint64_t at(Fd f, uint32_t instance = 0) const { return at(amd_display::kAmdDisplayFieldRegister[uint32_t(f)], instance); }
  uint32_t get(Fd f, uint32_t instance = 0) const { return map.field(f).take(uint32_t(mmio.peek(at(f, instance)))); }
  void set(Fd f, uint32_t v, uint32_t instance = 0) {
    if (has(f, instance)) mmio.poke_bits(at(f, instance), map.field(f).place(v), map.field(f).mask());
  }
  // The firmware posts `count` outbox 1 notifications of `type` (64 bytes each) and moves the outbox write pointer.
  void post_notifications(uint32_t count, uint8_t type) {
    uint8_t* outbox = dmub_memory.data() + layout.window[4].offset + 8192;
    uint32_t wptr = uint32_t(mmio.peek(at(R::DmcubOutboxWptr, 1)));
    for (uint32_t i = 0; i < count; ++i) {
      for (uint32_t b = 0; b < 64; ++b) outbox[wptr + b] = 0;
      outbox[wptr] = type;
      wptr = (wptr + 64) & 8191;
    }
    mmio.poke(at(R::DmcubOutboxWptr, 1), wptr);
  }
  // Nothing the engine enables is left on: HPD pins and their interrupts, the vblank of every OTG, the outbox interrupt; the DMCUB off.
  bool quiet() const {
    for (uint32_t pin = 0; pin < identity.resources.hpds; ++pin) {
      if (get(Fd::DcHpdControl_DcHpdEn, pin) != 0 || get(Fd::DcHpdIntControl_DcHpdIntEn, pin) != 0 || get(Fd::DcHpdIntControl_DcHpdRxIntEn, pin) != 0) {
        return false;
      }
    }
    for (uint32_t otg = 0; otg < identity.resources.otgs; ++otg) {
      if (get(Fd::OtgGlobalSyncStatus_VupdateNoLockIntEn, otg) != 0) return false;
    }
    if (has(Fd::DmcubInterruptEnable_DmcubOutbox1ReadyIntEn) && get(Fd::DmcubInterruptEnable_DmcubOutbox1ReadyIntEn) != 0) return false;
    return get(Fd::DmcubCntl_DmcubEnable) == 0;
  }
  std::vector<uint32_t> smu_ids() const {
    std::vector<uint32_t> out;
    for (const auto& m : smu.seen) out.push_back(m.id);
    return out;
  }
};

}  // namespace navi4xdisplaytest
