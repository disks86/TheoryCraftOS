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

// Host test of the A3xx msm parameters (AdrenoA3xxParams) against docs/Hardware/Qualcomm/AdrenoA3xx.md 17: GPU_ID, GMEM_SIZE, CHIP_ID (with the
// speed bin only for A305B), MAX_FREQ, GMEM_BASE, PRIORITIES, PP_PGTABLE, FAULTS and SUSPENDS from a running GPU on the model, the refused
// TIMESTAMP / VA_START / VA_SIZE and later-generation parameters, a wrong pipe, and SET_PARAM: SYSPROF counted over files (level 2 keeps the GPU
// powered past the 66 ms runtime suspend), EPERM without perfmon capability, EINVAL above 2 and for EN_VM_BIND, COMM / CMDLINE.
#include <stdio.h>
#include "FakeAdrenoA3xxRig.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxParams.hpp"

using namespace hardware;
using namespace hardware::adreno_a3xx;
using drivertest::A3xxRig;
namespace uapi = adreno_cs::uapi;
using uapi::Err;
using uapi::Param;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

uapi::ParamArgs args(Param param, uint64_t value = 0, uint32_t pipe = uapi::kPipe3d0) {
  uapi::ParamArgs a;
  a.pipe = pipe;
  a.param = static_cast<uint32_t>(param);
  a.value = value;
  return a;
}

struct NoGpuSource final : uapi::IParamSource {
  bool read_always_on(uint64_t*) override { return false; }
  uint64_t global_faults() override { return 5; }
  uint64_t suspends() override { return 7; }
};

Err get(Param param, const uapi::DeviceInfo& device, uapi::IParamSource& source, uint64_t* value, uint32_t pipe = uapi::kPipe3d0) {
  uapi::FileState file;
  return msm_get_param(args(param, 0, pipe), device, file, source, value);
}

void test_device_info() {
  OperatingPoints points;
  points.count = 3;
  points.points[0] = {200'000'000, 0};
  points.points[1] = {450'000'000, 0};
  points.points[2] = {320'000'000, 0};
  NoGpuSource source;
  struct Row {
    uint32_t chip_id, gpu_id, gmem;
  };
  for (const Row row : {Row{0x03000520, 305, 256 * 1024}, Row{0x03000600, 307, 128 * 1024}, Row{0x03000620, 308, 128 * 1024},
                        Row{0x03020002, 320, 512 * 1024}, Row{0x03030001, 330, 1024 * 1024}}) {
    const uapi::DeviceInfo info = msm_device_info(chip_config(row.chip_id), points, true, 0x5a);
    uint64_t v = 0;
    CHECK(get(Param::GpuId, info, source, &v) == Err::Ok && v == row.gpu_id);
    CHECK(get(Param::GmemSize, info, source, &v) == Err::Ok && v == row.gmem);
    CHECK(get(Param::ChipId, info, source, &v) == Err::Ok && v == row.chip_id);   // no speed bin: the part has a revn
    CHECK(get(Param::MaxFreq, info, source, &v) == Err::Ok && v == 450'000'000);
    CHECK(get(Param::GmemBase, info, source, &v) == Err::Ok && v == 0x100000);
    CHECK(get(Param::Priorities, info, source, &v) == Err::Ok && v == 3);
    CHECK(get(Param::PpPgtable, info, source, &v) == Err::Ok && v == 0);
    CHECK(get(Param::Faults, info, source, &v) == Err::Ok && v == 5);
    CHECK(get(Param::Suspends, info, source, &v) == Err::Ok && v == 7);
  }
  // A305B: revn 0, the speed bin in bits 63:32; GMEM_SIZE 0 when OCMEM gave none.
  {
    const uapi::DeviceInfo info = msm_device_info(chip_config(0x03000512), points, false, 0x5a);
    uint64_t v = 0;
    CHECK(get(Param::GpuId, info, source, &v) == Err::Ok && v == 0);
    CHECK(get(Param::ChipId, info, source, &v) == Err::Ok && v == (uint64_t{0x5a} << 32 | 0x03000512));
    CHECK(get(Param::GmemSize, info, source, &v) == Err::Ok && v == 0);
    const uapi::DeviceInfo with = msm_device_info(chip_config(0x03000512), points, true, 0);
    CHECK(get(Param::GmemSize, with, source, &v) == Err::Ok && v == 128 * 1024);
  }
  // Refused: TIMESTAMP, VA_START, VA_SIZE, the write-only ones, later generations, unknown numbers, another pipe.
  const uapi::DeviceInfo info = msm_device_info(chip_config(0x03020002), points, true, 0);
  for (const Param param : {Param::Timestamp, Param::VaStart, Param::VaSize, Param::Sysprof, Param::Comm, Param::Cmdline, Param::HighestBankBit,
                            Param::Raytracing, Param::UbwcSwizzle, Param::MacrotileMode, Param::UcheTrapBase, Param::HasPrr, Param::EnVmBind,
                            Param::Aqe, static_cast<Param>(0), static_cast<Param>(0x99)}) {
    uint64_t v = 0x1234;
    CHECK(get(param, info, source, &v) == Err::Inval && v == 0x1234);
  }
  uint64_t v = 0;
  CHECK(get(Param::GpuId, info, source, &v, 0x11) == Err::Inval);
  // An invalid chip gives an empty description.
  CHECK(msm_device_info(ChipConfig(), points, true, 0).gpu_id == 0 && msm_device_info(ChipConfig(), points, true, 0).max_freq_hz == 0);
}

void test_running_gpu() {
  A3xxRig rig;
  AdrenoA3xxGpu gpu;
  CHECK(gpu.start(rig.configure()) == AdrenoA3xxGpu::StartError::None);
  AdrenoA3xxParamSource source(gpu);
  const uapi::DeviceInfo info = msm_device_info(rig.chip, rig.config.points, true, 0);
  uint64_t v = 99;
  CHECK(get(Param::Faults, info, source, &v) == Err::Ok && v == 0);
  CHECK(get(Param::Suspends, info, source, &v) == Err::Ok && v == 0);
  CHECK(get(Param::Timestamp, info, source, &v) == Err::Inval);

  // A protected-register write from an IB: one fault.
  hardware::adreno_cs::SubmitCmd bad = rig.buffer({adreno_cs::pkt0(0x0010, 1), 0});
  uint64_t fence = 0;
  CHECK(gpu.submit(ArrayView<const hardware::adreno_cs::SubmitCmd>(&bad, 1), 1, &fence) == AdrenoA3xxGpu::SubmitStatus::Ok);
  CHECK(gpu.wait(fence, 1'000'000) == driver::FenceStatus::Failed);
  CHECK(get(Param::Faults, info, source, &v) == Err::Ok && v == gpu.faults() && v == 1);

  // SYSPROF 2 from one file keeps the GPU on past the runtime suspend; a second file at 1 does not; giving 2 back lets it suspend.
  uapi::FileState a, c;
  a.perfmon_capable = c.perfmon_capable = true;
  uapi::SetAction action;
  CHECK(msm_set_param(args(Param::Sysprof, 2), a, &gpu, &action) == Err::Ok && action == uapi::SetAction::Sysprof && a.sysprof == 2);
  CHECK(msm_set_param(args(Param::Sysprof, 1), c, &gpu, &action) == Err::Ok && c.sysprof == 1);
  CHECK(gpu.sysprof_files() == 2 && gpu.sysprof_power_holds() == 1);
  rig.time.advance(200'000);
  gpu.service();
  CHECK(gpu.powered());
  CHECK(get(Param::Suspends, info, source, &v) == Err::Ok && v == 0);
  CHECK(msm_set_param(args(Param::Sysprof, 0), a, &gpu, &action) == Err::Ok && a.sysprof == 0);
  CHECK(gpu.sysprof_files() == 1 && gpu.sysprof_power_holds() == 0);
  rig.time.advance(70'000);
  gpu.service();
  CHECK(!gpu.powered());
  CHECK(get(Param::Suspends, info, source, &v) == Err::Ok && v == 1);
  // Level 2 again powers the GPU up at once (full initialisation).
  const size_t inits = rig.gpu.me_inits.size();
  CHECK(msm_set_param(args(Param::Sysprof, 2), a, &gpu, &action) == Err::Ok);
  CHECK(gpu.powered() && rig.gpu.me_inits.size() == inits + 1);
  // Closing the files gives their levels back.
  msm_release_file(a, &gpu);
  msm_release_file(c, &gpu);
  CHECK(a.sysprof == 0 && c.sysprof == 0 && gpu.sysprof_files() == 0 && gpu.sysprof_power_holds() == 0);
  // The GPU refuses a level it was not given.
  CHECK(!gpu.change_sysprof(2, 0) && !gpu.change_sysprof(0, 3));

  // Level 2 when the GPU cannot power up: EBUSY, the file keeps its level.
  rig.time.advance(70'000);
  gpu.service();
  CHECK(!gpu.powered());
  rig.resources.fail("power_on", "", driver::ResourceStatus::Failed);
  CHECK(msm_set_param(args(Param::Sysprof, 2), a, &gpu, &action) == Err::Busy && a.sysprof == 0 && action == uapi::SetAction::None);
  CHECK(gpu.sysprof_files() == 0);
  gpu.stop();
}

void test_set_param() {
  uapi::FileState file;
  uapi::SetAction action;
  CHECK(msm_set_param(args(Param::Sysprof, 1), file, nullptr, &action) == Err::Perm && file.sysprof == 0);
  file.perfmon_capable = true;
  CHECK(msm_set_param(args(Param::Sysprof, 3), file, nullptr, &action) == Err::Inval && file.sysprof == 0);
  CHECK(msm_set_param(args(Param::Sysprof, 1, 0x11), file, nullptr, &action) == Err::Inval);
  CHECK(msm_set_param(args(Param::Sysprof, 1), file, nullptr, &action) == Err::Ok && file.sysprof == 1);
  CHECK(msm_set_param(args(Param::EnVmBind, 1), file, nullptr, &action) == Err::Inval && !file.vm_bind_mode);
  CHECK(msm_set_param(args(Param::Comm, 0x1000), file, nullptr, &action) == Err::Ok && action == uapi::SetAction::Comm);
  uapi::ParamArgs cmdline = args(Param::Cmdline, 0);
  cmdline.len = 8;
  CHECK(msm_set_param(cmdline, file, nullptr, &action) == Err::Fault);
  for (const Param param : {Param::GpuId, Param::ChipId, Param::Timestamp, Param::VaStart}) CHECK(msm_set_param(args(param, 1), file, nullptr, &action) == Err::Inval);
  msm_release_file(file, nullptr);
  CHECK(file.sysprof == 0);
}

}  // namespace

int main() {
  test_device_info();
  test_running_gpu();
  test_set_param();
  if (g_failed) {
    printf("AdrenoA3xxParamsTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA3xxParamsTest: all passed\n");
  return 0;
}
