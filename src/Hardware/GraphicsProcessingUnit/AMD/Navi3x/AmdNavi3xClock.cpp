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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xClock.hpp"

namespace hardware::amd_navi3x {
namespace {

namespace gc = reg::gc;
constexpr uint32_t kApuNominalKhz = 100'000, kApuActualKhz = 99'810;

// Upper, lower, upper again; a carry between the reads takes the lower half again with the second upper value.
template <class Read>
Optional<uint64_t> read_split(Read read) {
  const uint32_t upper = read(true);
  uint32_t lower = read(false);
  const uint32_t again = read(true);
  if (again != upper) lower = read(false);
  if (again == 0xFFFFFFFFu && lower == 0xFFFFFFFFu) [[unlikely]] return {};
  return uint64_t{again} << 32 | lower;
}

}  // namespace

Optional<uint64_t> read_gpu_timestamp(driver::IRegisterSpace& mmio, uint32_t base) {
  const uint64_t upper = (uint64_t{base} + kGoldenTscCountUpper) * 4, lower = (uint64_t{base} + kGoldenTscCountLower) * 4;
  if (upper + 4 > mmio.length() || lower + 4 > mmio.length()) [[unlikely]] return {};
  return read_split([&](bool high) { return mmio.read32(high ? upper : lower); });
}

Optional<uint64_t> read_mes_mtime(AmdNavi3xGc& g) {
  const reg::Reg hi = g.at<gc::CpMesMtimeHi>(), lo = g.at<gc::CpMesMtimeLo>();
  if (uint64_t{reg::gc_dword(hi)} * 4 + 4 > g.mmio().length() || uint64_t{reg::gc_dword(lo)} * 4 + 4 > g.mmio().length()) [[unlikely]] {
    return {};
  }
  return read_split([&](bool high) { return g.read(high ? hi : lo); });
}

uint32_t reference_clock_khz(uint32_t firmware_khz, bool apu) { return apu && firmware_khz == kApuNominalKhz ? kApuActualKhz : firmware_khz; }

Optional<reg::Reg> user_readable_reg(const AmdNavi3xGc& g, uint32_t dword) {
  const reg::Reg allowed[] = {
      g.at<gc::GrbmStatus>(),        g.at<gc::GrbmStatus2>(),      g.at<gc::GrbmStatusSe0>(),     g.at<gc::GrbmStatusSe1>(),
      g.at<gc::GrbmStatusSe2>(),     g.at<gc::GrbmStatusSe3>(),    g.at<gc::Sdma0StatusReg>(),    g.at<gc::Sdma1StatusReg>(),
      g.at<gc::CpStat>(),            g.at<gc::CpStalledStat1>(),   g.at<gc::CpStalledStat2>(),    g.at<gc::CpStalledStat3>(),
      g.at<gc::CpCpfBusyStat>(),     g.at<gc::CpCpfStalledStat1>(), g.at<gc::CpCpfStatus>(),      g.at<gc::CpCpcBusyStat>(),
      g.at<gc::CpCpcStalledStat1>(), g.at<gc::CpCpcStatus>(),      g.at<gc::GbAddrConfig>(),
  };
  for (const reg::Reg r : allowed) {
    if (reg::gc_dword(r) == dword) return r;
  }
  return {};
}

bool user_readable_register(const AmdNavi3xGc& g, uint32_t dword) { return user_readable_reg(g, dword).has_value(); }

}  // namespace hardware::amd_navi3x
