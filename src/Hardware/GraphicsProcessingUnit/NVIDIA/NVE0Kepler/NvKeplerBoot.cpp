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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerBoot.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerRegisters.hpp"

namespace hardware::nv_kepler {

NvKeplerStatus nvk_identify(driver::IRegisterSpace& bar0, NvKeplerIdentity* out) {
  if (!out) [[unlikely]] return NvKeplerStatus::BadArgument;
  NvKeplerIdentity id;
  const uint32_t boot1 = bar0.read32(reg::kBoot1);
  if (boot1 == 0xffffffffu) [[unlikely]] return NvKeplerStatus::DeviceLost;
  if (boot1 != 0) {
    bar0.write32(reg::kBoot1, reg::kBoot1BigEndian);
    id.swapped_endian = true;
    if (bar0.read32(reg::kBoot1) != 0) [[unlikely]] return NvKeplerStatus::DeviceLost;   // the switch did not take
  }
  id.boot0 = bar0.read32(reg::kBoot0);
  if (id.boot0 == 0xffffffffu) [[unlikely]] return NvKeplerStatus::DeviceLost;
  if (!nv_kepler_identify(id.boot0, &id.chip)) [[unlikely]] return NvKeplerStatus::UnknownChip;
  const Optional<uint32_t> crystal = nv_kepler_crystal_khz(bar0.read32(reg::kStrap));
  if (!crystal.has_value()) [[unlikely]] return NvKeplerStatus::DeviceLost;
  id.crystal_khz = crystal.value();
  *out = id;
  return NvKeplerStatus::Ok;
}

void nvk_privring_init(driver::IRegisterSpace& bar0) {
  struct Step {
    uint32_t offset, value;
  };
  static constexpr Step kSteps[] = {
      {0x122318, 0x00001000}, {0x12231c, 0x00000200}, {0x122310, 0x00000800}, {0x122348, 0x00000100},
      {0x1223b0, 0x00000fff}, {0x122348, 0x00000200}, {0x122358, 0x00002880},
  };
  for (const Step& step : kSteps) (void)bar0.update32(step.offset, 0x0003ffffu, step.value);
}

NvKeplerPcieSpeed nvk_pcie_cap_speed(uint32_t speed_capability) {
  static constexpr NvKeplerPcieSpeed kTable[4] = {NvKeplerPcieSpeed::Unknown, NvKeplerPcieSpeed::Gen1, NvKeplerPcieSpeed::Gen2,
                                                  NvKeplerPcieSpeed::Gen3};
  return kTable[(speed_capability >> 16) & 3u];
}

NvKeplerPcieSpeed nvk_pcie_max_speed(uint32_t speed_capability) {
  static constexpr NvKeplerPcieSpeed kTable[4] = {NvKeplerPcieSpeed::Gen3, NvKeplerPcieSpeed::Gen2, NvKeplerPcieSpeed::Gen1,
                                                  NvKeplerPcieSpeed::Unknown};
  return kTable[(speed_capability >> 20) & 3u];
}

NvKeplerPcieSpeed nvk_pcie_target_speed(uint32_t link_control_2) { return nvk_pcie_cap_speed((link_control_2 & 3u) << 16); }

NvKeplerStatus nvk_pcie_init(driver::IRegisterSpace& bar0, NvKeplerPcieInit* out) {
  if (!out) [[unlikely]] return NvKeplerStatus::BadArgument;
  NvKeplerPcieInit r;
  const uint32_t version = bar0.read32(reg::kPcieVersion);
  if (version == 0xffffffffu) [[unlikely]] return NvKeplerStatus::DeviceLost;
  r.version2 = (version & 1u) != 0;
  if (!r.version2) {
    *out = r;
    return NvKeplerStatus::Ok;
  }
  const uint32_t capability = bar0.read32(reg::kPcieSpeedCapability);
  const uint32_t link_control_2 = bar0.read32(reg::kPciMirror + 0xa8);
  if (capability == 0xffffffffu) [[unlikely]] return NvKeplerStatus::DeviceLost;
  r.speed_controls = (capability & (1u << 2)) != 0;
  r.cap_before = r.cap_after = nvk_pcie_cap_speed(capability);
  r.max = nvk_pcie_max_speed(capability);
  r.target_before = r.target_after = nvk_pcie_target_speed(link_control_2);
  if (!r.speed_controls) {
    *out = r;
    return NvKeplerStatus::Ok;
  }
  if (r.cap_before == NvKeplerPcieSpeed::Unknown || r.max == NvKeplerPcieSpeed::Unknown || r.target_before == NvKeplerPcieSpeed::Unknown)
      [[unlikely]] {
    *out = r;
    return NvKeplerStatus::BadState;
  }
  const uint32_t code = static_cast<uint32_t>(r.max);   // Gen1 1, Gen2 2, Gen3 3: the cap and target encodings
  if (static_cast<uint8_t>(r.cap_before) < static_cast<uint8_t>(r.max)) {
    (void)bar0.update32(reg::kPcieSpeedCapability, 3u << 16, code << 16);
    if (r.max == NvKeplerPcieSpeed::Gen1) {
      bar0.clear_bits32(reg::kPcieVersion, 1u << 7);
    } else {
      bar0.set_bits32(reg::kPcieVersion, 1u << 7);
    }
    r.cap_after = r.max;
  }
  if (static_cast<uint8_t>(r.target_before) < static_cast<uint8_t>(r.max)) {
    (void)bar0.update32(reg::kPciMirror + 0xa8, 3u, code);
    r.target_after = r.max;
  }
  *out = r;
  return NvKeplerStatus::Ok;
}

namespace {

constexpr uint32_t kLtssmDirectiveMask = 0xfu, kLtssmChangeSpeed = 0x1u, kLtssmActive = 1u << 4;
constexpr uint32_t kLinkSpeedShift = 18, kLinkWidthShift = 20, kLinkSpeedMask = 3u << kLinkSpeedShift, kLinkWidthMask = 7u << kLinkWidthShift;

// 0x08c040 bits 19:18: 0 = 8.0, 1 = 5.0, 2 = 2.5 GT/s (index: NvKeplerPcieSpeed).
constexpr uint32_t kLinkSpeedCode[4] = {0, 2, 1, 0};

// Config 0x88 bits 19:16 (1, 2, 3; anything else is not in the document's table).
NvKeplerPcieSpeed link_status_speed(uint32_t status) {
  const uint32_t code = (status >> 16) & 0xfu;
  return code - 1 < 3 ? static_cast<NvKeplerPcieSpeed>(code) : NvKeplerPcieSpeed::Unknown;
}

// Config 0x88 bits 25:20 (lanes) to the 0x08c040 bits 22:20 width code (0 x16, 4 x8, 5 x4, 6 x2, 7 x1); false for another width.
bool width_code(uint32_t status, uint32_t* code) {
  switch ((status >> 20) & 0x3fu) {
    case 16: *code = 0; return true;
    case 8: *code = 4; return true;
    case 4: *code = 5; return true;
    case 2: *code = 6; return true;
    case 1: *code = 7; return true;
    default: return false;
  }
}

// Waits for LTSSM idle and the directive back at normal. DeviceLost on all ones.
NvKeplerStatus ltssm_idle(driver::IRegisterSpace& bar0, driver::ITimeSource& time) {
  uint32_t last = 0;
  const bool idle = bar0.poll32(reg::kPcieLinkControl, kLtssmDirectiveMask | kLtssmActive, 0, time, kNvKeplerPcieLtssmWaitUs,
                                kNvKeplerPollIntervalUs, &last);
  if (last == 0xffffffffu) [[unlikely]] return NvKeplerStatus::DeviceLost;
  return idle ? NvKeplerStatus::Ok : NvKeplerStatus::Timeout;
}

}  // namespace

NvKeplerStatus nvk_pcie_set_speed(driver::IRegisterSpace& bar0, driver::ITimeSource& time, NvKeplerPcieSpeed wanted,
                                  NvKeplerPcieSpeedChange* out) {
  if (!out || wanted == NvKeplerPcieSpeed::Unknown) [[unlikely]] return NvKeplerStatus::BadArgument;
  NvKeplerPcieSpeedChange r;
  const uint32_t capability = bar0.read32(reg::kPcieSpeedCapability);
  const uint32_t link_control_2 = bar0.read32(reg::kPciMirror + 0xa8);
  const uint32_t status = bar0.read32(kNvKeplerPcieLinkStatus);
  if (capability == 0xffffffffu || status == 0xffffffffu) [[unlikely]] {
    *out = r;
    return NvKeplerStatus::DeviceLost;
  }
  if ((capability & (1u << 2)) == 0) [[unlikely]] {
    *out = r;
    return NvKeplerStatus::Unsupported;
  }
  const NvKeplerPcieSpeed cap = nvk_pcie_cap_speed(capability), target = nvk_pcie_target_speed(link_control_2);
  r.before = r.after = link_status_speed(status);
  if (cap == NvKeplerPcieSpeed::Unknown || target == NvKeplerPcieSpeed::Unknown || r.before == NvKeplerPcieSpeed::Unknown) [[unlikely]] {
    *out = r;
    return NvKeplerStatus::BadState;
  }
  const uint8_t limit = static_cast<uint8_t>(cap) < static_cast<uint8_t>(target) ? static_cast<uint8_t>(cap) : static_cast<uint8_t>(target);
  r.limited = static_cast<uint8_t>(wanted) < limit ? wanted : static_cast<NvKeplerPcieSpeed>(limit);
  if (r.limited == r.before) {
    *out = r;
    return NvKeplerStatus::Ok;
  }
  uint32_t width = 0;
  const bool known_width = width_code(status, &width);
  const uint32_t speed_field = kLinkSpeedCode[static_cast<uint8_t>(r.limited)] << kLinkSpeedShift;
  NvKeplerStatus result = NvKeplerStatus::Timeout;
  while (r.attempts < kNvKeplerPcieSpeedAttempts) {
    ++r.attempts;
    NvKeplerStatus step = ltssm_idle(bar0, time);
    if (step == NvKeplerStatus::DeviceLost) [[unlikely]] {
      result = step;
      break;
    }
    if (step != NvKeplerStatus::Ok) [[unlikely]] continue;
    // Target speed and width, written until they read back (bounded by the same wait).
    const uint32_t fields = kLinkSpeedMask | (known_width ? kLinkWidthMask : 0u);
    const uint32_t want = speed_field | (known_width ? width << kLinkWidthShift : 0u);
    const uint64_t write_deadline = time.now_us() + kNvKeplerPcieLtssmWaitUs;
    bool written = false;
    for (;;) {
      const uint32_t now = bar0.read32(reg::kPcieLinkControl);
      if (now == 0xffffffffu) [[unlikely]] break;
      if ((now & fields) == want) {
        written = true;
        break;
      }
      bar0.write32(reg::kPcieLinkControl, (now & ~fields) | want);
      if (time.now_us() >= write_deadline) [[unlikely]] break;
      time.delay_us(kNvKeplerPollIntervalUs);
    }
    if (!written) [[unlikely]] {
      if (bar0.read32(reg::kPcieLinkControl) == 0xffffffffu) {
        result = NvKeplerStatus::DeviceLost;
        break;
      }
      continue;
    }
    (void)bar0.update32(reg::kPcieLinkControl, kLtssmDirectiveMask, kLtssmChangeSpeed);
    step = ltssm_idle(bar0, time);
    if (step == NvKeplerStatus::DeviceLost) [[unlikely]] {
      result = step;
      break;
    }
    const uint32_t after = bar0.read32(kNvKeplerPcieLinkStatus);
    if (after == 0xffffffffu) [[unlikely]] {
      result = NvKeplerStatus::DeviceLost;
      break;
    }
    r.after = link_status_speed(after);
    if (step == NvKeplerStatus::Ok && r.after == r.limited) {
      result = NvKeplerStatus::Ok;
      break;
    }
  }
  if (result == NvKeplerStatus::Timeout) [[unlikely]] {
    // Step 6: the current speed goes back as the target so a later change starts from the link's real state.
    const NvKeplerPcieSpeed current = r.after == NvKeplerPcieSpeed::Unknown ? r.before : r.after;
    (void)bar0.update32(reg::kPcieLinkControl, kLinkSpeedMask, kLinkSpeedCode[static_cast<uint8_t>(current)] << kLinkSpeedShift);
  }
  *out = r;
  return result;
}

bool nvk_pci_init(driver::IRegisterSpace& bar0) {
  const uint32_t device_capabilities = bar0.read32(reg::kPciMirror + 0x7c);
  if ((device_capabilities & (1u << 5)) != 0) {
    bar0.set_bits32(reg::kPciMirror + 0x80, 1u << 8);
    return true;
  }
  bar0.clear_bits32(reg::kPciMirror + 0x41c, 3u << 5);
  return false;
}

NvKeplerStatus nvk_mc_init(driver::IRegisterSpace& bar0, uint32_t stall_sources, uint32_t nonstall_sources) {
  bar0.write32(reg::kPmcEnable, 0xffffffffu);
  (void)bar0.read32(reg::kPmcEnable);
  if (bar0.read32(reg::kBoot0) == 0xffffffffu) [[unlikely]] return NvKeplerStatus::DeviceLost;
  bar0.write32(reg::kPmcIntrMask0, 0);
  bar0.write32(reg::kPmcIntrMask0 + 4, 0);
  bar0.write32(reg::kPmcIntrMask0, stall_sources);
  bar0.write32(reg::kPmcIntrMask0 + 4, nonstall_sources);
  bar0.write32(reg::kPmcIntrEn0, 1);
  bar0.write32(reg::kPmcIntrEn0 + 4, 1);
  return NvKeplerStatus::Ok;
}

void nvk_mc_disarm(driver::IRegisterSpace& bar0) {
  bar0.write32(reg::kPmcIntrEn0, 0);
  bar0.write32(reg::kPmcIntrEn0 + 4, 0);
  (void)bar0.read32(reg::kPmcIntrEn0);
}

void nvk_mc_rearm(driver::IRegisterSpace& bar0) {
  bar0.write32(reg::kPmcIntrEn0, 1);
  bar0.write32(reg::kPmcIntrEn0 + 4, 1);
}

NvKeplerStatus nvk_mc_reset(driver::IRegisterSpace& bar0, uint32_t bits) {
  if (bits == 0) [[unlikely]] return NvKeplerStatus::BadArgument;
  bar0.clear_bits32(reg::kPmcEnable, bits);
  (void)bar0.read32(reg::kPmcEnable);
  bar0.set_bits32(reg::kPmcEnable, bits);
  (void)bar0.read32(reg::kPmcEnable);
  return NvKeplerStatus::Ok;
}

void nvk_mc_enable(driver::IRegisterSpace& bar0, uint32_t bits, bool enable) {
  if (enable) {
    bar0.set_bits32(reg::kPmcEnable, bits);
  } else {
    bar0.clear_bits32(reg::kPmcEnable, bits);
  }
  (void)bar0.read32(reg::kPmcEnable);
}

void nvk_msi_rearm(driver::IRegisterSpace& bar0) { bar0.write8(reg::kPciMirror + 0x68, 0xff); }

Optional<uint32_t> nvk_fuse_read(driver::IRegisterSpace& bar0, uint32_t offset) {
  if ((offset & 3u) != 0 || offset >= 0x1000) [[unlikely]] return {};
  const uint32_t saved_a = bar0.read32(reg::kFuseEnableA);
  const uint32_t saved_b = bar0.read32(reg::kFuseEnableB);
  if (saved_a == 0xffffffffu && saved_b == 0xffffffffu) [[unlikely]] return {};
  if ((saved_a & (1u << 11)) == 0) bar0.write32(reg::kFuseEnableA, saved_a | (1u << 11));
  if ((saved_b & 1u) == 0) bar0.write32(reg::kFuseEnableB, saved_b | 1u);
  const uint32_t value = bar0.read32(reg::kFuseWindow + offset);
  if ((saved_b & 1u) == 0) bar0.write32(reg::kFuseEnableB, saved_b);
  if ((saved_a & (1u << 11)) == 0) bar0.write32(reg::kFuseEnableA, saved_a);
  return value;
}

Optional<uint32_t> nvk_speedo(driver::IRegisterSpace& bar0) {
  bar0.write32(reg::kFuseSpeedoControl, 0);
  const Optional<uint32_t> speedo = nvk_fuse_read(bar0, reg::kFuseSpeedo);
  bar0.write32(reg::kFuseSpeedoControl, 0x41);
  return speedo;
}

NvKeplerStatus nvk_privring_intr(driver::IRegisterSpace& bar0, driver::ITimeSource& time, NvKeplerPrivRingIntr* out) {
  if (!out) [[unlikely]] return NvKeplerStatus::BadArgument;
  NvKeplerPrivRingIntr r;
  r.status0 = bar0.read32(reg::kPrivRingIntr0);
  r.status1 = bar0.read32(reg::kPrivRingIntr1);
  if (r.status0 == 0xffffffffu && r.status1 == 0xffffffffu) [[unlikely]] {
    *out = r;
    return NvKeplerStatus::DeviceLost;
  }
  const uint32_t hubs = bar0.read32(reg::kPrivRingHubStations);
  const uint32_t rops = bar0.read32(reg::kPrivRingRopStations);
  const uint32_t gpcs = bar0.read32(reg::kPrivRingGpcStations);
  auto record = [&](NvKeplerPrivStation station, uint32_t base, uint32_t index) {
    if (r.count == kNvKeplerMaxPrivFaults) {
      r.truncated = true;
      return;
    }
    NvKeplerPrivFault& f = r.faults[r.count++];
    f.station = station;
    f.index = static_cast<uint8_t>(index);
    const uint32_t at = base + index * reg::kPrivStationStride;
    f.address = bar0.read32(at);
    f.data = bar0.read32(at + 4);
    f.status = bar0.read32(at + 8);
  };
  for (uint32_t i = 0; i < 8; ++i)
    if ((r.status0 & (1u << (8 + i))) != 0 && i < hubs) record(NvKeplerPrivStation::Hub, reg::kPrivHubError, i);
  for (uint32_t i = 0; i < 16; ++i)
    if ((r.status0 & (1u << (16 + i))) != 0 && i < rops) record(NvKeplerPrivStation::Rop, reg::kPrivRopError, i);
  for (uint32_t g = 0; g < 32; ++g)
    if ((r.status1 & (1u << g)) != 0 && g < gpcs) record(NvKeplerPrivStation::Gpc, reg::kPrivGpcError, g);
  (void)bar0.update32(reg::kPrivRingCommand, 0x3fu, 0x2u);
  *out = r;
  if (!bar0.poll32(reg::kPrivRingCommand, 0x3fu, 0, time, kNvKeplerWaitUs, kNvKeplerPollIntervalUs)) [[unlikely]]
    return NvKeplerStatus::Timeout;
  return NvKeplerStatus::Ok;
}

void nvk_pbus_init(driver::IRegisterSpace& bar0) {
  bar0.write32(reg::kPbusIntr, 0xffffffffu);
  bar0.write32(reg::kPbusIntrEn, 0x0000000eu);
}

NvKeplerStatus nvk_pbus_intr(driver::IRegisterSpace& bar0, NvKeplerPbusIntr* out) {
  if (!out) [[unlikely]] return NvKeplerStatus::BadArgument;
  NvKeplerPbusIntr r;
  const uint32_t status = bar0.read32(reg::kPbusIntr);
  if (status == 0xffffffffu) [[unlikely]] return NvKeplerStatus::DeviceLost;
  const uint32_t enabled = bar0.read32(reg::kPbusIntrEn);
  r.pending = status & enabled;
  r.faults = r.pending & 0xe;
  if (r.faults) {
    const uint32_t fault = bar0.read32(reg::kPbusFaultAddress);
    r.address = fault & 0x00fffffcu;
    r.write = (fault & 0x2) != 0;
    r.data = bar0.read32(reg::kPbusFaultData);
    bar0.write32(reg::kPbusFaultAddress, 0);
    bar0.write32(reg::kPbusIntr, r.faults);
  }
  r.disabled = r.pending & ~0xeu;
  if (r.disabled) (void)bar0.update32(reg::kPbusIntrEn, r.disabled, 0);
  *out = r;
  return NvKeplerStatus::Ok;
}

}  // namespace hardware::nv_kepler
