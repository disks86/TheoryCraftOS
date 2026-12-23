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

// Kernel-to-user parameters of the Adreno A7xx unit (docs/Hardware/Qualcomm/AdrenoA7xx.md section 17): every parameter for the A740, the
// A750 with and without the ray-tracing fuse, the A730 and A702 (GPU_ID by model, no speed bin in CHIP_ID), TIMESTAMP from the always-on
// counter and its failure while the GPU is off or dead, and the state checks.
#include <stdint.h>
#include <stdio.h>
#include "FakeAdrenoA7xxCp.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxParams.hpp"

using namespace hardware;
using namespace hardware::adreno_a7xx;
using drivertest::FakeAdrenoA7xx;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kA740 = 0x43050a01, kA750 = 0x43051401, kA702 = 0x07000200, kA730 = 0x07030001;

uint64_t get(const ParamState& state, Param param) {
  uint64_t value = 0xdeadbeef;
  CHECK(query_param(state, param, &value) == ParamStatus::Ok);
  return value;
}

ParamState state_for(const ChipConfig& chip) {
  ParamState s;
  s.chip = &chip;
  s.speed_bin_fuse = 0x2d;
  s.max_hz = 680000000;
  s.rings = 4;
  s.faults = 7;
  s.suspends = 3;
  s.process = adreno_cs::va_range(adreno_cs::SpaceKind::Process, 48, false);
  CHECK(ubwc_values(chip, chip.ubwc, &s.ubwc));
  return s;
}

void test_a740() {
  const ChipConfig& chip = *identify_chip_id(kA740).chip;
  ParamState s = state_for(chip);
  CHECK(get(s, Param::GpuId) == 0);
  CHECK(get(s, Param::ChipId) == (0x43050a01ull | 0x2dull << 32));
  CHECK(get(s, Param::GmemSize) == chip.gmem_bytes && chip.gmem_bytes != 0);
  CHECK(get(s, Param::GmemBase) == 0);
  CHECK(get(s, Param::MaxFreq) == 680000000);
  CHECK(get(s, Param::Priorities) == 12);
  CHECK(get(s, Param::Faults) == 7 && get(s, Param::Suspends) == 3);
  CHECK(get(s, Param::VaStart) == 0x100000000ull && get(s, Param::VaSize) == (1ull << 48) - 0x100000000ull);
  CHECK(get(s, Param::HighestBankBit) == s.ubwc.highest_bank_bit && s.ubwc.highest_bank_bit >= 13);
  CHECK(get(s, Param::UbwcSwizzle) == s.ubwc.swizzle);
  CHECK(get(s, Param::MacrotileMode) == 1);   // UBWC 4.0 (>= 3.1): 8-channel
  CHECK(get(s, Param::Raytracing) == 1);       // the A740 always
  CHECK(get(s, Param::UcheTrapBase) == 0x1fffffffff000ull);
  CHECK(get(s, Param::HasPrr) == 0);
  s.prr = true;
  CHECK(get(s, Param::HasPrr) == 1);
  // The speed bin keeps 16 bits.
  s.speed_bin_fuse = 0x12345;
  CHECK(get(s, Param::ChipId) == (0x43050a01ull | 0x2345ull << 32));
  // Without split tables (9.1).
  s.process = adreno_cs::va_range(adreno_cs::SpaceKind::Process, 48, true);
  CHECK(get(s, Param::VaSize) == 0x100000000ull);
}

void test_other_chips() {
  {
    const ChipConfig& chip = *identify_chip_id(kA750).chip;
    ParamState s = state_for(chip);
    CHECK(get(s, Param::Raytracing) == 0);
    s.raytracing_fused = true;
    CHECK(get(s, Param::Raytracing) == 1);
  }
  {
    const ChipConfig& chip = *identify_chip_id(kA730).chip;
    ParamState s = state_for(chip);
    s.raytracing_fused = true;   // only the A750 reads the fuse
    CHECK(get(s, Param::GpuId) == 730);
    CHECK(get(s, Param::ChipId) == 0x07030001ull);   // a model number: no speed bin
    CHECK(get(s, Param::Raytracing) == 0);
  }
  {
    const ChipConfig& chip = *identify_chip_id(kA702).chip;
    ParamState s = state_for(chip);
    s.rings = 1;
    CHECK(get(s, Param::GpuId) == 702 && get(s, Param::ChipId) == 0x07000200ull);
    CHECK(get(s, Param::Priorities) == 3);
  }
}

void test_timestamp() {
  using namespace reg::gmu;
  FakeAdrenoA7xx w(kA740);
  ParamState s = state_for(*w.identity.chip);
  uint64_t value = 0;
  CHECK(query_param(s, Param::Timestamp, &value) == ParamStatus::Unavailable);   // GPU off: no map
  s.map = &w.map;
  w.gmu.define(w.g(kGmuAlwaysOnCounterH)).reset_value(0x1);
  w.gmu.define(w.g(kGmuAlwaysOnCounterL)).reset_value(0x2345);
  CHECK(query_param(s, Param::Timestamp, &value) == ParamStatus::Ok && value == 0x1'00002345ull);
  w.gmu.set_dead(true);
  CHECK(query_param(s, Param::Timestamp, &value) == ParamStatus::Unavailable);
}

void test_state() {
  ParamState empty;
  uint64_t value = 0;
  CHECK(query_param(empty, Param::GpuId, &value) == ParamStatus::NotReady);
  ParamState s = state_for(*identify_chip_id(kA740).chip);
  CHECK(query_param(s, static_cast<Param>(kParamCount), &value) == ParamStatus::Unknown);
  for (uint32_t p = 0; p < kParamCount; ++p) CHECK(param_name(static_cast<Param>(p))[0] != 'u');
  CHECK(StringView(param_name(Param::UcheTrapBase)).equals("UCHE_TRAP_BASE"));
}

}  // namespace

int main() {
  test_a740();
  test_other_chips();
  test_timestamp();
  test_state();
  if (g_failed) {
    printf("AdrenoA7xxParamsTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA7xxParamsTest: all passed\n");
  return 0;
}
