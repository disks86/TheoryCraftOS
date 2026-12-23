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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellPrivring.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellMc.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellPoll.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellRegisters.hpp"

namespace hardware::nv_maxwell {
namespace {

struct MaskedWrite {
  uint32_t offset, value;
};
// 5.4: the GM107 (GK104 scheme) start-up writes, each replacing bits 17:0.
constexpr MaskedWrite kGk104Writes[] = {
    {0x122318, 0x1000}, {0x12231c, 0x200}, {0x122310, 0x800}, {0x122348, 0x100}, {0x1223b0, 0xfff}, {0x122348, 0x200}, {0x122358, 0x2880},
};
constexpr uint32_t kGk104Mask = 0x0003ffff;

// 7.3 step 4: MASTER_CONFIG(0x15) of SYS, MASTER_CONFIG(0x0a) of GPC, MASTER_CONFIG(8) of FBP: timeout 0x800.
constexpr uint32_t kGm20bTimeouts[] = {reg::kRingSysMasterConfig + 4 * 0x15, reg::kRingGpcMasterConfig + 4 * 0x0a, reg::kRingFbpMasterConfig + 4 * 8};
constexpr uint32_t kGm20bTimeoutValue = 0x800;
constexpr uint32_t kDecodeConfigValue = 2;
constexpr uint32_t kGp10bPriTimeout = 0x800186a0;   // enable (bit 31), period 100000

NvMaxwellStatus start_ring(driver::IRegisterSpace& bar0) {
  bar0.write32(reg::kRingMasterCg1, 0);   // second-level clock gating of the ring master on (the production value)
  bar0.write32(reg::kRingCommand, reg::kRingCmdEnumerateAndStart);
  bar0.write32(reg::kRingSysDecodeConfig, kDecodeConfigValue);
  return nvmaxwell_check_read(bar0.read32(reg::kRingSysDecodeConfig));
}

NvMaxwellStatus gm20b_start(driver::IRegisterSpace& bar0, driver::ITimeSource& time) {
  const uint32_t trim = bar0.update32(reg::kTrimSysGpc2clkOut, 0x3f, 0);   // bypass divider off
  if (nvmaxwell_is_dead(trim)) [[unlikely]] return NvMaxwellStatus::DeviceLost;
  NvMaxwellStatus status = nvmaxwell_pmc_disable(bar0, reg::kEnablePrivring);
  if (status != NvMaxwellStatus::Ok) [[unlikely]] return status;
  time.delay_us(kRingResetHoldUs);
  status = nvmaxwell_pmc_enable(bar0, reg::kEnablePrivring);
  if (status != NvMaxwellStatus::Ok) [[unlikely]] return status;
  time.delay_us(kRingResetHoldUs);
  status = start_ring(bar0);
  if (status != NvMaxwellStatus::Ok) [[unlikely]] return status;
  for (uint32_t offset : kGm20bTimeouts) bar0.write32(offset, kGm20bTimeoutValue);
  return NvMaxwellStatus::Ok;
}

uint32_t station_count(driver::IRegisterSpace& bar0, uint32_t offset) {
  const uint32_t value = bar0.read32(offset);
  return nvmaxwell_check_read(value) == NvMaxwellStatus::Ok ? (value & 0x1f) : 0;
}

void add_station(driver::IRegisterSpace& bar0, NvMaxwellPrivringReport& report, NvMaxwellStationKind kind, uint32_t base, uint32_t index,
                 bool only_if_set) {
  const uint32_t block = base + reg::kRingStationStride * index;
  const uint32_t status = bar0.read32(block + 8);
  if (only_if_set && (status == 0 || nvmaxwell_check_read(status) != NvMaxwellStatus::Ok)) return;
  if (report.station_count == NvMaxwellPrivringReport::kMaxStations) [[unlikely]] {
    report.stations_truncated = true;
    return;
  }
  NvMaxwellStationError& error = report.stations[report.station_count++];
  error.kind = kind;
  error.index = static_cast<uint8_t>(index);
  error.address = bar0.read32(block);
  error.data = bar0.read32(block + 4);
  error.status = status;
}

}  // namespace

NvMaxwellStatus nvmaxwell_privring_init(const NvMaxwellChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time) {
  switch (chip.privring) {
    case NvMaxwellPrivring::Gk104:
      for (const MaskedWrite& w : kGk104Writes) {
        if (nvmaxwell_is_dead(bar0.update32(w.offset, kGk104Mask, w.value))) [[unlikely]] return NvMaxwellStatus::DeviceLost;
        (void)bar0.read32(w.offset);   // section 6: read a privring configuration register back
      }
      return NvMaxwellStatus::Ok;
    case NvMaxwellPrivring::Gm200:
      return NvMaxwellStatus::Ok;      // set up by the VBIOS devinit
    case NvMaxwellPrivring::Gk20a:
      return gm20b_start(bar0, time);
    case NvMaxwellPrivring::Gp10b: {
      const NvMaxwellStatus status = start_ring(bar0);
      if (status != NvMaxwellStatus::Ok) [[unlikely]] return status;
      bar0.write32(reg::kPtimerPriTimeout, kGp10bPriTimeout);
      return NvMaxwellStatus::Ok;
    }
  }
  return NvMaxwellStatus::Unsupported;
}

NvMaxwellStatus nvmaxwell_privring_intr(const NvMaxwellChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time,
                                        NvMaxwellPrivringReport* report) {
  NvMaxwellPrivringReport local;
  NvMaxwellPrivringReport& r = report ? *report : local;
  r = NvMaxwellPrivringReport{};
  r.status0 = bar0.read32(reg::kRingIntrStatus0);
  r.status1 = bar0.read32(reg::kRingIntrStatus1);
  if (nvmaxwell_is_dead(r.status0) || nvmaxwell_is_dead(r.status1)) [[unlikely]] return NvMaxwellStatus::DeviceLost;

  const uint32_t hubs = station_count(bar0, reg::kRingEnumHub);
  for (uint32_t i = 0; i < hubs; ++i) add_station(bar0, r, NvMaxwellStationKind::Hub, reg::kRingHubStationError, i, true);
  const uint32_t fbps = station_count(bar0, reg::kRingEnumFbp);
  for (uint32_t i = 0; i < fbps; ++i) add_station(bar0, r, NvMaxwellStationKind::Fbp, reg::kRingFbpStationError, i, true);
  const uint32_t gpcs = station_count(bar0, reg::kRingEnumGpc);
  for (uint32_t i = 0; i < gpcs && i < 32; ++i)
    if (r.status1 & (1u << i)) add_station(bar0, r, NvMaxwellStationKind::Gpc, reg::kRingGpcStationError, i, false);

  r.timeout_save0 = bar0.read32(reg::kPtimerPriTimeoutSave0);
  r.timeout_save1 = bar0.read32(reg::kPtimerPriTimeoutSave1);
  r.timeout_fecs_code = bar0.read32(reg::kPtimerPriTimeoutFecsErrcode);

  bar0.write32(reg::kRingCommand, reg::kRingCmdAckInterrupt);
  const NvMaxwellStatus acked = nvmaxwell_poll(bar0, time, reg::kRingCommand, 0x3f, 0, kRingAckTimeoutUs, kRingAckIntervalUs);
  if (acked != NvMaxwellStatus::Ok) [[unlikely]] return acked;

  if (chip.privring == NvMaxwellPrivring::Gk20a && (r.status0 & 0x7) != 0) {
    r.ring_reset = true;
    return gm20b_start(bar0, time);
  }
  return NvMaxwellStatus::Ok;
}

}  // namespace hardware::nv_maxwell
