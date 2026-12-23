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

// Host test of the codec clocks of docs/Hardware/AMD/VolcanicIslandsPolaris.md 13.3: the discrete form (CG_VCLK / CG_DCLK / CG_ECLK with
// the direct-control bit cleared) and the APU form (GNB_CLK1/2/3, divider bits only, done bit 0x10000), the order (VCLK then DCLK; VCE
// waits before and after), other bits kept, the 100 x 10 ms poll limit, refusals (no engine on Topaz, a divider above 7 bits).
#include <stdio.h>
#include <atomic>
#include "FakeAmdPolarisGpu.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisCodecClocks.hpp"

using namespace hardware::amd_polaris;
using fakepolaris::FakeAmdPolarisGpu;

static std::atomic<int> g_failed{0};
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const unsigned long long va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, va, vb); ++g_failed; } } while (0)

namespace {

void test_registers() {
  const CodecClockRegisters v = codec_clock_registers(CodecClock::Vclk, false);
  CHECK_EQ(v.control, 0xC05000A4);
  CHECK_EQ(v.status, 0xC05000A8);
  CHECK_EQ(v.clear_mask, 0x17F);   // DIR_CNTL_EN bit 8 | divider 6:0
  CHECK_EQ(v.done_mask, 1);
  const CodecClockRegisters d = codec_clock_registers(CodecClock::Dclk, false);
  CHECK_EQ(d.control, 0xC050009C);
  CHECK_EQ(d.status, 0xC05000A0);
  const CodecClockRegisters e = codec_clock_registers(CodecClock::Eclk, false);
  CHECK_EQ(e.control, 0xC05000AC);
  CHECK_EQ(e.status, 0xC05000B0);
  CHECK_EQ(e.clear_mask, 0x17F);
  const CodecClockRegisters av = codec_clock_registers(CodecClock::Vclk, true);
  CHECK_EQ(av.control, 0xD8220110);
  CHECK_EQ(av.status, 0xD822012C);
  CHECK_EQ(av.clear_mask, 0x7F);
  CHECK_EQ(av.done_mask, 0x10000);
  const CodecClockRegisters ad = codec_clock_registers(CodecClock::Dclk, true);
  CHECK_EQ(ad.control, 0xD82200F0);
  CHECK_EQ(ad.status, 0xD822010C);
  const CodecClockRegisters ae = codec_clock_registers(CodecClock::Eclk, true);
  CHECK_EQ(ae.control, 0xD8220130);
  CHECK_EQ(ae.status, 0xD822014C);
}

void test_discrete() {
  drivertest::FakeDriverTime time;
  FakeAmdPolarisGpu gpu;
  AmdPolarisAccess access(gpu, time, chip_info(Chip::Polaris10));
  // Old divider 0x55, direct control on, other bits (0x8000_0000, the toggle and its divider) kept.
  gpu.set_smc(reg::kCgVclkCntl, 0x80000000u | (0x3u << 9) | (1u << 8) | 0x55);
  gpu.set_smc(reg::kCgDclkCntl, 0x40000000u | (1u << 8) | 0x11);
  // The status bits come 30 ms after the start.
  time.at(30'000, [&] {
    gpu.set_smc(reg::kCgVclkStatus, 1);
    gpu.set_smc(reg::kCgDclkStatus, 1);
  });
  CHECK(set_uvd_clocks(access, 0x12, 0x34) == CodecClockStatus::Done);
  CHECK_EQ(gpu.smc(reg::kCgVclkCntl), 0x80000000u | (0x3u << 9) | 0x12);
  CHECK_EQ(gpu.smc(reg::kCgDclkCntl), 0x40000000u | 0x34);
  CHECK(time.total_delay_us() >= 30'000);

  // ECLK: done already, then again.
  gpu.set_smc(reg::kCgEclkCntl, (1u << 8) | 0x7F | 0x20000);
  gpu.set_smc(reg::kCgEclkStatus, 1);
  CHECK(set_vce_clock(access, 0x05) == CodecClockStatus::Done);
  CHECK_EQ(gpu.smc(reg::kCgEclkCntl), 0x20000u | 0x05);

  // VCE never ready: the first wait runs out after 100 polls of 10 ms and the control register is not written.
  gpu.set_smc(reg::kCgEclkStatus, 0);
  gpu.set_smc(reg::kCgEclkCntl, 0x1234);
  const uint64_t before = time.total_delay_us();
  CHECK(set_vce_clock(access, 0x06) == CodecClockStatus::Timeout);
  CHECK_EQ(gpu.smc(reg::kCgEclkCntl), 0x1234);
  CHECK(time.total_delay_us() - before >= uint64_t{kCodecClockPolls} * kCodecClockPollIntervalUs);

  // UVD: VCLK times out, DCLK is not touched.
  gpu.set_smc(reg::kCgVclkStatus, 0);
  gpu.set_smc(reg::kCgDclkCntl, 0x77);
  CHECK(set_uvd_clocks(access, 0x01, 0x02) == CodecClockStatus::Timeout);
  CHECK_EQ(gpu.smc(reg::kCgVclkCntl) & 0x7F, 0x01);
  CHECK_EQ(gpu.smc(reg::kCgDclkCntl), 0x77);

  // Refusals write nothing.
  gpu.set_smc(reg::kCgVclkCntl, 0x9);
  CHECK(set_uvd_clocks(access, 0x80, 0x01) == CodecClockStatus::BadDivider);
  CHECK(set_uvd_clock(access, CodecClock::Dclk, 0x100) == CodecClockStatus::BadDivider);
  CHECK(set_vce_clock(access, 0x80) == CodecClockStatus::BadDivider);
  CHECK(set_uvd_clock(access, CodecClock::Eclk, 1) == CodecClockStatus::NoEngine);
  CHECK_EQ(gpu.smc(reg::kCgVclkCntl), 0x9);
}

void test_apu() {
  drivertest::FakeDriverTime time;
  FakeAmdPolarisGpu gpu(true);
  AmdPolarisAccess access(gpu, time, chip_info(Chip::Carrizo));
  // Only bits 6:0 are cleared (bit 8 stays: there is no direct-control bit on the APU form).
  gpu.set_smc(reg::kGnbClk2DfsCntl, 0x100 | 0x7F);
  gpu.set_smc(reg::kGnbClk1DfsCntl, 0x200 | 0x01);
  gpu.set_smc(reg::kGnbClk2Status, 0x10000);
  gpu.set_smc(reg::kGnbClk1Status, 0x10000);
  CHECK(set_uvd_clocks(access, 0x0A, 0x0B) == CodecClockStatus::Done);
  CHECK_EQ(gpu.smc(reg::kGnbClk2DfsCntl), 0x100u | 0x0A);
  CHECK_EQ(gpu.smc(reg::kGnbClk1DfsCntl), 0x200u | 0x0B);
  // Bit 0 of the status is not the APU's done bit.
  gpu.set_smc(reg::kGnbClk3Status, 0x1);
  CHECK(set_vce_clock(access, 0x03) == CodecClockStatus::Timeout);
  gpu.set_smc(reg::kGnbClk3Status, 0x10000);
  gpu.set_smc(reg::kGnbClk3DfsCntl, 0x100 | 0x40);
  CHECK(set_vce_clock(access, 0x03) == CodecClockStatus::Done);
  CHECK_EQ(gpu.smc(reg::kGnbClk3DfsCntl), 0x100u | 0x03);
}

void test_no_engine() {
  drivertest::FakeDriverTime time;
  FakeAmdPolarisGpu gpu;
  AmdPolarisAccess access(gpu, time, chip_info(Chip::Topaz));
  gpu.clear_log();
  CHECK(set_uvd_clocks(access, 1, 1) == CodecClockStatus::NoEngine);
  CHECK(set_uvd_clocks(access, 0x80, 1) == CodecClockStatus::NoEngine);
  CHECK(set_vce_clock(access, 1) == CodecClockStatus::NoEngine);
  CHECK(time.total_delay_us() == 0);
  CHECK(codec_clock_status_name(CodecClockStatus::Timeout)[0] != 0);
}

}  // namespace

int main() {
  test_registers();
  test_discrete();
  test_apu();
  test_no_engine();
  if (g_failed != 0) {
    printf("AmdPolarisCodecClocksTest: %d failed\n", g_failed.load());
    return 1;
  }
  printf("AmdPolarisCodecClocksTest: all passed\n");
  return 0;
}
