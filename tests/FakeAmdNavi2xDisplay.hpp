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

// The DCN 3.0 board of the display tests (AmdNavi2xDisplayEngineTest, AmdNavi2xDisplayBlockTest): a register model with the answers
// DisplayCore's bring-up waits for, DisplayCore's DMCUB and DALSMC mailbox models, a recording VBIOS, a DMCUB file and two links (DP on
// PHY A with HPD 1, HDMI on PHY B with HPD 2).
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
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xChip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xDisplayEngine.hpp"
#include "RegisterModel.hpp"

namespace navi2xdisplaytest {

using namespace hardware;
using namespace hardware::amd_navi2x;
using namespace drivertest;
using amd_display_test::FakeAmdDisplayVbios;
using R = amd_display::AmdDisplayReg;
using Fd = amd_display::AmdDisplayField;
using S = amd_display::AmdDisplayStatus;

inline constexpr uint32_t kUclkLevel0Mhz = 96;
inline constexpr uint64_t kDmubGpu = 0x0000'0080'0010'0000ull;
inline constexpr uint64_t kWatermarkGpu = 0x0000'0080'0020'0400ull;
inline constexpr uint32_t kPspVersion = 0x00230054;

inline Navi2xIdentity identity_of(Chip chip, uint8_t major, uint8_t minor, uint8_t revision) {
  Navi2xIdentity id;
  id.chip = chip;
  id.info = chip_info(chip);
  id.dcn.major = major;
  id.dcn.minor = minor;
  id.dcn.revision = revision;
  return id;
}

inline DisplayIdentity display_of(Chip chip, uint8_t revision) {
  DisplayIdentity d;
  const S status = display_identity(identity_of(chip, 3, 0, revision), 0x73BF, 0, &d);
  if (status != S::Ok) printf("  display_identity returned %u\n", unsigned(status));
  return d;
}

// The DCN 3.0 hardware's answers (as DisplayCore's own bring-up test models them), the DMCUB and the DALSMC mailbox.
struct Rig {
  RegisterModel mmio{"dcn30", 0x1000000};
  FakeDriverTime time;
  DisplayIdentity identity;
  amd_display::AmdDisplayRegisterMap map;
  FakeAmdDisplayVbios vbios;
  FakeAmdDisplayDmub dmub;
  FakeAmdDisplaySmu smu;
  std::map<uint64_t, std::vector<std::pair<Fd, Fd>>> mirrors;
  std::vector<uint8_t> dmcub_file;
  std::vector<uint8_t> vbios_image;
  std::vector<uint8_t> dmub_memory;
  std::vector<uint8_t> watermarks = std::vector<uint8_t>(kWatermarkTableBytes, 0xEE);
  DisplayLinks links;
  bool refuse_dpm = false;

  explicit Rig(Chip chip = Chip::kNavi21, uint8_t revision = 0)
      : identity(display_of(chip, revision)),
        map(mmio, amd_display::amd_display_register_table(identity.identity.version), identity.segments),
        dmub(mmio, map),
        smu(mmio, amd_display::SmuMailboxKind::DiscreteGpu) {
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
    for (uint32_t d = 0; d < 32 && map.has_field(gate); ++d) {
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
    // DENTIST as the SMU left it: DISPCLK DID 0x20 (q = 32: 450 MHz at 3.6 GHz), DPPCLK DID 0x40 (q = 64: 225 MHz).
    set(Fd::DentistDispclkCntl_DentistDispclkWdivider, 0x20);
    set(Fd::DentistDispclkCntl_DentistDppclkWdivider, 0x40);
    dmub.install();
    smu.answer = [this](const FakeAmdDisplaySmu::Message& m) {
      FakeAmdDisplaySmu::Reply reply;
      if (m.id == 0x0B) {   // GetDpmFreqByIndex
        reply.value = kUclkLevel0Mhz;
        reply.response = refuse_dpm ? 0xFF : 1;
      }
      return reply;
    };
    FakeDmubFileSpec spec;
    dmcub_file = fake_dmub_file(spec);
    vbios_image.assign(0x10000, 0x5A);
    uint64_t bytes = 0;
    if (!dmub_buffer_bytes(ConstByteView(dmcub_file.data(), dmcub_file.size()), uint32_t(vbios_image.size()), &bytes)) printf("  no DMCUB layout\n");
    dmub_memory.assign(size_t(bytes), 0xCC);
    dmub.mailbox = nullptr;
    // A DP link on PHY A with HPD 1 and an HDMI link on PHY B with HPD 2.
    links.count = 2;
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
  // Nothing the engine enables is left on: HPD pins and their interrupts, the vblank of every OTG; the DMCUB disabled.
  bool quiet() const {
    for (uint32_t pin = 0; pin < identity.resources.hpds; ++pin) {
      if (get(Fd::DcHpdControl_DcHpdEn, pin) != 0 || get(Fd::DcHpdIntControl_DcHpdIntEn, pin) != 0 || get(Fd::DcHpdIntControl_DcHpdRxIntEn, pin) != 0) {
        return false;
      }
    }
    for (uint32_t otg = 0; otg < identity.resources.otgs; ++otg) {
      if (get(Fd::OtgGlobalSyncStatus_VupdateNoLockIntEn, otg) != 0) return false;
    }
    return get(Fd::DmcubCntl_DmcubEnable) == 0;
  }
  std::vector<uint32_t> smu_ids() const {
    std::vector<uint32_t> ids;
    for (const auto& m : smu.seen) ids.push_back(m.id);
    return ids;
  }
};

}  // namespace navi2xdisplaytest
