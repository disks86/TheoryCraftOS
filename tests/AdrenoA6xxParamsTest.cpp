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

// The MSM GET_PARAM values of the Adreno A6xx (AdrenoA6xxParams; docs/Hardware/Qualcomm/AdrenoA6xx.md section 17), worked out by hand from the
// document's table for an A630 (SDM845), an A650 (SM8250), an A610 (SM6115, 4 GB VA) and an A702 (QCM2290, no revn): GPU_ID, GMEM_SIZE, CHIP_ID
// with and without the speed bin in bits 47:32, MAX_FREQ, GMEM_BASE, PRIORITIES, TIMESTAMP / FAULTS / SUSPENDS through the source, VA_START /
// VA_SIZE only with a per-process table, the UBWC values and their ENOENT, UCHE_TRAP_BASE, the A7xx-only parameters at 0, bad pipe and unknown.
#include <stdint.h>
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxParams.hpp"

using namespace hardware;
using namespace hardware::adreno_a6xx;
using adreno_cs::uapi::Err;
using adreno_cs::uapi::Param;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

class Source final : public adreno_cs::uapi::IParamSource {
 public:
  bool read_always_on(uint64_t* value) override {
    if (!powered) return false;
    *value = 0x123456789ull;
    return true;
  }
  uint64_t global_faults() override { return 4; }
  uint64_t suspends() override { return 9; }
  bool powered = true;
};

struct Part {
  ChipInfo chip;
  Optional<UbwcProgram> ubwc;
  bool ok = true;
  Part(uint32_t id, const char* soc) {
    StringView machine[1] = {StringView(soc)};
    const ArrayView<const StringView> view(machine, 1);
    ok &= find_chip(id, view, &chip);
    const Optional<UbwcConfig> config = ubwc_for_machine(view);
    ok &= static_cast<bool>(config);
    if (ok) ubwc = ubwc_program(*config, *chip.entry);
    ok &= static_cast<bool>(ubwc);
    if (!ok) printf("part setup failed for %08x\n", id);
  }
};

Err get(const ParamDevice& device, const adreno_cs::uapi::FileState& file, Source& source, Param param, uint64_t* value, uint32_t pipe = 0x10) {
  adreno_cs::uapi::ParamArgs args;
  args.pipe = pipe;
  args.param = static_cast<uint32_t>(param);
  return get_param(args, device, file, source, value);
}

uint64_t must(const ParamDevice& device, const adreno_cs::uapi::FileState& file, Source& source, Param param) {
  uint64_t value = ~uint64_t{0};
  const Err e = get(device, file, source, param, &value);
  if (e != Err::Ok) printf("  param 0x%02x: %s\n", static_cast<unsigned>(param), adreno_cs::uapi::err_name(e));
  CHECK(e == Err::Ok);
  return value;
}

void test_a630() {
  Part p(0x06030001, "qcom,sdm845");
  CHECK(p.ok);
  adreno_gmu::SpeedBin bin;   // no fuse
  const ParamDevice d = param_device(p.chip, p.ubwc, bin, 710'000'000);
  adreno_cs::uapi::FileState file;
  Source s;
  CHECK(must(d, file, s, Param::GpuId) == 630);
  CHECK(must(d, file, s, Param::GmemSize) == 1024 * 1024);
  CHECK(must(d, file, s, Param::ChipId) == 0x06030001);   // revn set: no speed bin in 47:32
  CHECK(must(d, file, s, Param::MaxFreq) == 710'000'000);
  CHECK(must(d, file, s, Param::GmemBase) == 0x100000);   // GEN1
  CHECK(must(d, file, s, Param::Priorities) == 3);        // one ring x 3
  CHECK(must(d, file, s, Param::Timestamp) == 0x123456789ull);
  CHECK(must(d, file, s, Param::Faults) == 4 && must(d, file, s, Param::Suspends) == 9);
  CHECK(must(d, file, s, Param::UcheTrapBase) == 0x0001fffffffff000ull);
  CHECK(must(d, file, s, Param::HighestBankBit) == p.ubwc->highest_bank_bit);
  CHECK(must(d, file, s, Param::UbwcSwizzle) == p.ubwc->swizzle && must(d, file, s, Param::MacrotileMode) == p.ubwc->macrotile_mode);
  CHECK(must(d, file, s, Param::Raytracing) == 0 && must(d, file, s, Param::HasPrr) == 0 && must(d, file, s, Param::Aqe) == 0);
  uint64_t v = 0;
  // VA_START / VA_SIZE without a per-process table: EINVAL (17).
  CHECK(get(d, file, s, Param::VaStart, &v) == Err::Inval && get(d, file, s, Param::VaSize, &v) == Err::Inval);
  // With one: 0x100000000 and 4 GiB (the A630 entry has the 4GB_VA quirk), whatever the SMMU's input size.
  CHECK(set_per_process_range(*p.chip.entry, 48, &file));
  CHECK(must(d, file, s, Param::VaStart) == 0x100000000ull && must(d, file, s, Param::VaSize) == 0x100000000ull);
  // The timestamp of a GPU that cannot be powered.
  s.powered = false;
  CHECK(get(d, file, s, Param::Timestamp, &v) == Err::Inval);
  // Wrong pipe, write-only and unknown parameters.
  CHECK(get(d, file, s, Param::GpuId, &v, 0x11) == Err::Inval);
  CHECK(get(d, file, s, Param::Sysprof, &v) == Err::Inval && get(d, file, s, Param::EnVmBind, &v) == Err::Inval);
  CHECK(get(d, file, s, static_cast<Param>(0x40), &v) == Err::Inval);
}

void test_a650_gen3() {
  Part p(0x06050002, "qcom,sm8250");
  adreno_gmu::SpeedBin bin;
  bin.reported = 3;
  const ParamDevice d = param_device(p.chip, p.ubwc, bin, 587'000'000);
  adreno_cs::uapi::FileState file;
  Source s;
  CHECK(must(d, file, s, Param::GpuId) == 650 && must(d, file, s, Param::GmemBase) == 0);   // GEN3: GMEM at 0
  CHECK(must(d, file, s, Param::GmemSize) == p.chip.entry->gmem_bytes);
  CHECK(must(d, file, s, Param::ChipId) == 0x06050002);   // revn set: the speed bin stays out
  CHECK(must(d, file, s, Param::HighestBankBit) == 16);   // SM8250's row
  // No 4GB_VA quirk: 2^IAS - 4 GiB.
  uint64_t v = 0;
  CHECK(get(d, file, s, Param::VaSize, &v) == Err::Inval);
  CHECK(set_per_process_range(*p.chip.entry, 48, &file));
  CHECK(must(d, file, s, Param::VaStart) == 0x100000000ull && must(d, file, s, Param::VaSize) == (uint64_t{1} << 48) - 0x100000000ull);
  CHECK(set_per_process_range(*p.chip.entry, 39, &file) && must(d, file, s, Param::VaSize) == (uint64_t{1} << 39) - 0x100000000ull);
  CHECK(set_per_process_range(*p.chip.entry, 64, &file) && must(d, file, s, Param::VaSize) == ~uint64_t{0} - 0xffffffffull);
  // An SMMU that gives no TTBR1 configuration: 4 GiB.
  CHECK(set_per_process_range(*p.chip.entry, 0, &file) && must(d, file, s, Param::VaSize) == 0x100000000ull);
  // An input-address size the rule refuses leaves the file alone.
  adreno_cs::uapi::FileState other;
  CHECK(!set_per_process_range(*p.chip.entry, 32, &other) && !other.per_process_vm);
  CHECK(!set_per_process_range(*p.chip.entry, 65, &other) && !other.per_process_vm);
}

void test_a610_4gb() {
  Part p(0x06010000, "qcom,sm6115");
  adreno_gmu::SpeedBin bin;
  const ParamDevice d = param_device(p.chip, p.ubwc, bin, 950'000'000);
  adreno_cs::uapi::FileState file;
  Source s;
  CHECK(must(d, file, s, Param::GpuId) == 610 && must(d, file, s, Param::GmemSize) == 128 * 1024 + 4 * 1024);
  CHECK(set_per_process_range(*p.chip.entry, 48, &file) && must(d, file, s, Param::VaSize) == 0x100000000ull);   // 4GB_VA
}

void test_a702_no_revn() {
  Part p(0x07000200, "qcom,qcm2290");
  CHECK(p.chip.entry && p.chip.entry->revn == 0);
  {
    adreno_gmu::SpeedBin bin;   // no fuse: 0xffff in 47:32
    const ParamDevice d = param_device(p.chip, p.ubwc, bin, 845'000'000);
    adreno_cs::uapi::FileState file;
    Source s;
    CHECK(must(d, file, s, Param::GpuId) == 0);
    CHECK(must(d, file, s, Param::ChipId) == (0xffffull << 32 | 0x07000200));
    CHECK(must(d, file, s, Param::ChipId) == chip_id_parameter(p.chip, bin));
  }
  {
    adreno_gmu::SpeedBin bin;
    bin.reported = 0x00a5;
    const ParamDevice d = param_device(p.chip, p.ubwc, bin, 845'000'000);
    adreno_cs::uapi::FileState file;
    Source s;
    CHECK(must(d, file, s, Param::ChipId) == (0xa5ull << 32 | 0x07000200));
    CHECK(must(d, file, s, Param::ChipId) == chip_id_parameter(p.chip, bin));
  }
  // A704 on the A702 entry: its own chip id is reported.
  Part a704(0x07000400, "qcom,qcm2290");
  if (a704.ok) {
    adreno_gmu::SpeedBin bin;
    const ParamDevice d = param_device(a704.chip, a704.ubwc, bin, 1);
    adreno_cs::uapi::FileState file;
    Source s;
    CHECK((must(d, file, s, Param::ChipId) & 0xffffffffu) == 0x07000400);
  }
}

void test_no_ubwc_entry() {
  Part p(0x06030001, "qcom,sdm845");
  adreno_gmu::SpeedBin bin;
  const ParamDevice d = param_device(p.chip, Optional<UbwcProgram>(), bin, 1);
  adreno_cs::uapi::FileState file;
  Source s;
  uint64_t v = 7;
  CHECK(!d.has_ubwc_config);
  CHECK(get(d, file, s, Param::HighestBankBit, &v) == Err::NoEnt && get(d, file, s, Param::UbwcSwizzle, &v) == Err::NoEnt);
  CHECK(get(d, file, s, Param::MacrotileMode, &v) == Err::NoEnt && v == 7);
  CHECK(must(d, file, s, Param::GpuId) == 630);   // the rest answers as before
  // A wrong pipe is EINVAL before ENOENT.
  CHECK(get(d, file, s, Param::HighestBankBit, &v, 0) == Err::Inval);
}

}  // namespace

int main() {
  test_a630();
  test_a650_gen3();
  test_a610_4gb();
  test_a702_no_revn();
  test_no_ubwc_entry();
  if (g_failed != 0) {
    printf("AdrenoA6xxParamsTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("AdrenoA6xxParamsTest: all passed\n");
  return 0;
}
