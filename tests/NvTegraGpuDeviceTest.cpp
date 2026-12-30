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

// Host test of the Tegra K1/X1/X2 integrated GPU as one device (NvTegraGpuDevice, checklist G7; docs/Hardware/Nvidia/Tegra.md 4.4, 7.7, 7.8, 8.5,
// 9.4, 11.4, 14.3, 15.5) and of its driver instance (`nv-tegra-gpu`), on the board of FakeNvTegraGpuDevice.hpp.
//
// Covered: the bring-up of GK20A, GM20B (with and without secure boot) and GP10B in the order of 7.7 step 6 (power, clocks, scaling, units,
// instance memory, ACR, GR, golden context); the shader compiler of each chip's generation compiling a program; a failure at every step (missing
// netlist and ACR files named in the status, no speedo, a PLL that does not lock, a ring that does not answer, an HS ACR failure, a WPR that is too
// small, a stuck front end) and memory running out at every allocation, each leaving nothing powered, attached or allocated; the stall line (fast
// routine, deferred work, re-arm, sources nobody owns masked) and polling without it; the scaling period; suspend and resume (and a resume that
// fails, then succeeds); the instance through the registry and the driver host.
//
// Built twice: NvTegraGpuDeviceTest with real threads (tests/HostThreads.cpp) and NvTegraGpuDevicePumpTest with no thread (tests/KernelStubs.cpp),
// where the deferred work runs from poll().
//
// Run: tests/run_host_tests.sh NvTegraGpuDeviceTest
#include <stdint.h>
#include <stdio.h>
#include <atomic>
#include <chrono>
#include <string>
#include <thread>
#include "FakeNvTegraGpuDevice.hpp"
#include "FakePlatformBus.hpp"
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraGpuDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraRegistration.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraUapi.hpp"

#ifndef NV_TEGRA_GPU_TEST_NAME
#define NV_TEGRA_GPU_TEST_NAME "NvTegraGpuDeviceTest"
#endif

using namespace hardware::nv_tegra;
using drivertest::NvTegraGpuDeviceBoard;
namespace E = uapi_err;
using Chip = NvTegraGpuChip;

static std::atomic<int> g_failed{0};
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

bool starts_with(const std::string& s, const char* prefix) { return s.rfind(prefix, 0) == 0; }
bool contains(const std::string& s, const char* part) { return s.find(part) != std::string::npos; }

// Waits (in real time) until the device has serviced `count` interrupts; without a thread, poll() runs the deferred work.
bool wait_serviced(NvTegraGpuDevice& device, uint32_t count) {
  for (int i = 0; i < 4000 && device.interrupts_serviced() < count; ++i) {
    device.poll();
    std::this_thread::sleep_for(std::chrono::microseconds(250));
  }
  return device.interrupts_serviced() >= count;
}

// Nothing left powered, attached or allocated after a failed or stopped device.
void check_all_undone(NvTegraGpuDeviceBoard& board, NvTegraGpuDevice& device, uint64_t live_before, int line) {
  const bool off = board.resources.all_off();
  const bool detached = board.lines.total_attached() == 0;
  const bool freed = board.gpu.arena.live_device_allocations() == live_before;
  const bool empty = device.memory().object_count() == 0 && device.memory().leaked() == 0;
  if (!off || !detached || !freed || !empty) {
    printf("FAILED line %d: undone: off %d detached %d freed %d (live %llu, before %llu) memory empty %d\n", line, off, detached, freed,
           static_cast<unsigned long long>(board.gpu.arena.live_device_allocations()), static_cast<unsigned long long>(live_before), empty);
    ++g_failed;
  }
}

constexpr char kVertexProgram[] =
    "VERT\n"
    "DCL IN[0]\n"
    "DCL OUT[0], POSITION\n"
    "  0: MOV OUT[0], IN[0]\n"
    "  1: END\n";

void check_running(NvTegraGpuDeviceBoard& board, NvTegraGpuDevice& device, const char* chip_name) {
  CHECK(device.started() && device.running() && device.failed_step() == NvTegraGpuStep::None);
  const std::string status = device.status();
  CHECK(starts_with(status, "running: "));
  CHECK(contains(status, chip_name) && contains(status, "1 GPC 2 TPC"));
  if (!contains(status, chip_name)) printf("  status: %s\n", status.c_str());
  CHECK(device.golden().size() == device.gr().context_size() && device.golden().size() != 0);
  CHECK(board.gr.saves() >= 1);
  CHECK(board.clean());
}

void test_bring_up(Chip chip, bool secure, const char* chip_name, const char* isa) {
  NvTegraGpuDeviceBoard board(chip, secure);
  const uint64_t live = board.gpu.arena.live_device_allocations();
  NvTegraGpuDevice device(board.gpu.arena);
  CHECK(device.shader_backend() == nullptr);
  const int started = device.start(board.config());
  CHECK(started == 0);
  if (started != 0) {
    printf("  %s: %s\n", chip_name, device.status());
    return;
  }
  check_running(board, device, chip_name);
  CHECK(device.chip()->chip == chip);
  // 7.7 step 2 before the identification: the clamp (or the power domain) first, then PMC_BOOT_0 names the chip.
  if (chip != Chip::Gp10b) CHECK(board.log.contains("pmc remove_clamping 3d"));
  // The ACR ran once (HS, then the LS RTOS with INIT_WPR_REGION and the bootstrap) on GM20B and GP10B with secure boot, never otherwise.
  if (board.secure) {
    CHECK(board.hs_runs == 1 && board.rtos_starts == 1 && board.acr_commands == 2);
    CHECK(device.acr() && device.acr()->booted());
  } else {
    CHECK(device.acr() == nullptr && board.hs_runs == 0);
  }
  // The MC delivers PRIVRING and LTC (and the PMU's bit with the ACR) and is armed.
  const uint32_t allowed = device.units().mc_allowed(0);
  CHECK((allowed & (kGpuMcIntrPrivring | kGpuMcIntrLtc)) == (kGpuMcIntrPrivring | kGpuMcIntrLtc));
  CHECK((allowed & 0x1000u) == 0);   // GR stays masked: no channels
  if (chip != Chip::Gp10b) CHECK(board.reg(kGpuPmcIntrEn0) == 1);
  CHECK(device.interrupt_driven() == (board.lines.attached(NvTegraGpuDeviceBoard::kStallLine) == 1));
  // The shader compiler of the generation.
  hardware::gpu::IShaderBackend* backend = device.shader_backend();
  CHECK(backend != nullptr);
  if (backend) {
    CHECK(contains(backend->name(), isa));
    if (!contains(backend->name(), isa)) printf("  backend: %s\n", backend->name());
    CHECK(backend->supports(hardware::gpu::ShaderBackendStage::Vertex) && backend->supports(hardware::gpu::ShaderBackendStage::Fragment));
    hardware::gpu::ShaderSource source;
    source.stage = hardware::gpu::ShaderBackendStage::Vertex;
    source.text = StringView(kVertexProgram);
    hardware::gpu::ShaderBinary binary(board.gpu.arena);
    const hardware::gpu::ShaderError error = backend->compile(source, hardware::gpu::ShaderOptions(), binary);
    CHECK(error == hardware::gpu::ShaderError::None && binary.code.size() > 0x50);
  }
  // A second start is refused and changes nothing.
  CHECK(device.start(board.config()) == E::kEbusy && device.running());
  device.stop();
  CHECK(!device.started() && device.shader_backend() == nullptr && std::string(device.status()) == "stopped");
  check_all_undone(board, device, live, __LINE__);
  CHECK(board.clean());
}

// Builds a board, lets `change` break it, starts and checks the failure.
template <class Change>
void expect_failure(Chip chip, Change change, int expected, NvTegraGpuStep step, const char* status_part, int line) {
  NvTegraGpuDeviceBoard board(chip);
  NvTegraGpuDevice device(board.gpu.arena);
  change(board);
  const uint64_t live = board.gpu.arena.live_device_allocations();
  const int error = device.start(board.config());
  const std::string status = device.status();
  if (error != expected || device.failed_step() != step || !contains(status, status_part)) {
    printf("FAILED line %d: start %d (wanted %d), step %s, status \"%s\"\n", line, error, expected, nv_tegra_gpu_step_name(device.failed_step()),
           status.c_str());
    ++g_failed;
  }
  CHECK(!device.started() && device.shader_backend() == nullptr);
  check_all_undone(board, device, live, line);
}

void test_failures() {
  using B = NvTegraGpuDeviceBoard;
  // Firmware (read before anything is powered).
  expect_failure(Chip::Gk20a, [](B& b) { b.files.map.erase("nvidia/gk20a/sw_ctx.bin"); }, E::kEnoent, NvTegraGpuStep::Firmware,
                 "no firmware: nvidia/gk20a/sw_ctx.bin", __LINE__);
  expect_failure(Chip::Gm20b, [](B& b) { b.files.map.erase("nvidia/gm20b/pmu/sig.bin"); }, E::kEnoent, NvTegraGpuStep::Firmware, "pmu/sig.bin",
                 __LINE__);
  expect_failure(Chip::Gp10b, [](B& b) { b.files.map["nvidia/gp10b/acr/ucode_load.bin"].resize(0x30); }, E::kEinval, NvTegraGpuStep::Firmware,
                 "bad firmware: ", __LINE__);
  {
    NvTegraGpuDeviceBoard board(Chip::Gk20a);
    board.files.map.erase("nvidia/gk20a/sw_nonctx.bin");
    NvTegraGpuDevice device(board.gpu.arena);
    CHECK(device.start(board.config()) == E::kEnoent);
    CHECK(board.resources.enable_count(board.node, "gpu") == 0 && !board.log.contains("pmc remove_clamping 3d"));   // nothing was powered
  }
  // Power and clocks.
  expect_failure(Chip::Gm20b, [](B& b) { b.fuses.has_speedo = false; }, E::kEnodev, NvTegraGpuStep::Clocks, "no speedo", __LINE__);
  expect_failure(Chip::Gk20a, [](B& b) { b.clocks.never_lock = true; }, E::kEtimedout, NvTegraGpuStep::Clocks, "clocks: ", __LINE__);
  expect_failure(Chip::Gm20b, [](B& b) { b.pmc.answer = hardware::driver::ResourceStatus::Failed; }, E::kEio, NvTegraGpuStep::Power, "power: ",
                 __LINE__);
  // The priv ring never completes its command.
  expect_failure(Chip::Gm20b, [](B& b) { b.gpu.bar.define(0x12004c).self_clearing(0, 0); }, E::kEtimedout, NvTegraGpuStep::Units, "priv ring",
                 __LINE__);
  // Secure boot: the HS ACR fails; the WPR is too small for the blob.
  expect_failure(Chip::Gm20b, [](B& b) { b.hs_result = 0x1; }, E::kEio, NvTegraGpuStep::SecureBoot, "secure boot: ", __LINE__);
  expect_failure(Chip::Gp10b, [](B& b) { b.wpr_end = b.wpr_start + 0x1000; }, E::kErange, NvTegraGpuStep::SecureBoot, "carve-out", __LINE__);
  // The front end never powers up for the golden context.
  expect_failure(Chip::Gk20a, [](B& b) { b.gr.fe_stuck = true; }, E::kEtimedout, NvTegraGpuStep::Golden, "golden context", __LINE__);
  // A configuration this device does not drive.
  {
    NvTegraGpuDeviceBoard board(Chip::Gp10b);
    NvTegraGpuDevice device(board.gpu.arena);
    NvTegraGpuDevice::Config config = board.config();
    config.secure_boot = false;
    CHECK(device.start(config) == E::kEinval && device.failed_step() == NvTegraGpuStep::Config);
    NvTegraGpuDevice other(board.gpu.arena);
    config = board.config();
    config.firmware = nullptr;
    CHECK(other.start(config) == E::kEinval);
    CHECK(board.resources.all_off());
  }
}

// Memory runs out at every allocation of start(): each failure undoes everything; the walk ends with a start that succeeds.
void test_allocation_failures(Chip chip) {
  bool succeeded = false;
  uint32_t n = 0;
  for (; n < 4000 && !succeeded; ++n) {
    NvTegraGpuDeviceBoard board(chip);
    NvTegraGpuDevice device(board.gpu.arena);
    const uint64_t live = board.gpu.arena.live_device_allocations();
    const uint64_t heap = board.gpu.arena.live_heap_allocations();
    board.gpu.arena.fail_after(n);
    const int error = device.start(board.config());
    board.gpu.arena.clear_failures();
    if (error == 0) {
      succeeded = true;
      device.stop();
    } else if (error != E::kEnomem && error != E::kEinval && error != E::kEio && error != E::kEnoent) {   // a file read that cannot allocate is a missing file (IFirmwareSource::read says only no)
      printf("FAILED: allocation %u: start %d at %s (%s)\n", n, error, nv_tegra_gpu_step_name(device.failed_step()), device.status());
      ++g_failed;
    }
    check_all_undone(board, device, live, __LINE__);
    device.stop();
    if (board.gpu.arena.live_heap_allocations() > heap + 64) {   // the netlist and ACR files of a failed start are given back by stop / destruction
      printf("FAILED: allocation %u: heap %llu after, %llu before\n", n, static_cast<unsigned long long>(board.gpu.arena.live_heap_allocations()),
             static_cast<unsigned long long>(heap));
      ++g_failed;
    }
  }
  CHECK(succeeded && n > 10);
  printf("  allocation walk: %u failing starts before one succeeded\n", n - 1);
}

void test_interrupts() {
  NvTegraGpuDeviceBoard board(Chip::Gm20b);
  NvTegraGpuDevice device(board.gpu.arena);
  CHECK(device.start(board.config()) == 0);
  CHECK(device.interrupt_driven() && board.lines.attached(NvTegraGpuDeviceBoard::kStallLine) == 1);
  // Nothing pending: not this device's interrupt.
  board.gpu.bar.poke(kGpuPmcIntr0, 0);
  CHECK(!board.lines.raise(NvTegraGpuDeviceBoard::kStallLine));
  // A ring error: the fast routine holds the MC off, the work services the ring and arms the MC again.
  const uint32_t before = device.units().privring_interrupts();
  board.gpu.bar.poke(0x120058, 0x100);   // a station error, the ring is up
  board.gpu.bar.poke(kGpuPmcIntr0, kGpuMcIntrPrivring);
  CHECK(board.lines.raise(NvTegraGpuDeviceBoard::kStallLine));
  CHECK(wait_serviced(device, 1));
  CHECK(device.units().privring_interrupts() == before + 1);
  CHECK(board.reg(kGpuPmcIntrEn0) == 1);   // armed again
  // A source nothing here owns (GR, bit 12): masked from now on and counted.
  board.gpu.bar.poke(kGpuPmcIntr0, 0x1000);
  CHECK(board.lines.raise(NvTegraGpuDeviceBoard::kStallLine));
  CHECK(wait_serviced(device, 2));
  CHECK(device.interrupts_unhandled() == 1 && (device.units().mc_allowed(0) & 0x1000u) == 0);
  // The PMU's message interrupt drains the RTOS queue.
  board.gpu.bar.poke(kGpuPmcIntr0, 0x01000000);
  CHECK(board.lines.raise(NvTegraGpuDeviceBoard::kStallLine));
  CHECK(wait_serviced(device, 3));
  CHECK(device.interrupts_unhandled() == 1);
  board.gpu.bar.poke(kGpuPmcIntr0, 0);
  device.stop();
  CHECK(board.lines.total_attached() == 0);
  CHECK(!board.lines.raise(NvTegraGpuDeviceBoard::kStallLine));   // detached
  CHECK(board.clean());
}

void test_polling_and_scaling() {
  NvTegraGpuDeviceBoard board(Chip::Gk20a);
  board.lines.refuse_attach = true;
  NvTegraGpuDevice device(board.gpu.arena);
  CHECK(device.start(board.config()) == 0);
  CHECK(!device.interrupt_driven() && contains(device.status(), "polled"));
  board.gpu.bar.poke(0x120058, 0x100);
  board.gpu.bar.poke(kGpuPmcIntr0, kGpuMcIntrPrivring);
  device.poll();
  CHECK(device.interrupts_serviced() == 1);
  board.gpu.bar.poke(kGpuPmcIntr0, 0);
  device.poll();
  CHECK(device.interrupts_serviced() == 1);
  // The scaling period (15.5): nothing before 50 ms, one step after.
  CHECK(device.scaling_steps() == 0);
  board.gpu.time.advance(kGpuScalingIntervalMs * 1000 / 2);
  device.poll();
  CHECK(device.scaling_steps() == 0);
  board.gpu.time.advance(kGpuScalingIntervalMs * 1000 / 2);
  device.poll();
  CHECK(device.scaling_steps() == 1 && device.scaling_failures() == 0);
  device.poll();
  CHECK(device.scaling_steps() == 1);
  device.stop();
  CHECK(board.resources.all_off() && board.clean());
}

void test_scaling_thread() {
  NvTegraGpuDeviceBoard board(Chip::Gm20b);
  NvTegraGpuDevice device(board.gpu.arena);
  NvTegraGpuDevice::Config config = board.config();
  config.scaling_thread = true;
  CHECK(device.start(config) == 0);
  if (device.threaded()) {
    // The thread waits through the (virtual) clock, so its periods pass at once.
    for (int i = 0; i < 4000 && device.scaling_steps() < 3; ++i) std::this_thread::sleep_for(std::chrono::microseconds(250));
    CHECK(device.scaling_steps() >= 3);
  } else {
    board.gpu.time.advance(kGpuScalingIntervalMs * 1000);
    device.poll();
    CHECK(device.scaling_steps() == 1);
  }
  CHECK(device.suspend() == 0);
  const uint32_t steps = device.scaling_steps();
  board.gpu.time.advance(kGpuScalingIntervalMs * 1000);
  device.poll();
  CHECK(device.scaling_steps() == steps);   // not while suspended
  device.stop();
  CHECK(board.resources.all_off() && board.clean());
}

void test_suspend_resume(Chip chip) {
  NvTegraGpuDeviceBoard board(chip);
  const uint64_t live = board.gpu.arena.live_device_allocations();
  NvTegraGpuDevice device(board.gpu.arena);
  CHECK(device.suspend() == E::kEbusy && device.resume() == E::kEbusy);
  CHECK(device.start(board.config()) == 0);
  const uint32_t reads = board.files.reads;
  CHECK(device.suspend() == 0 && !device.running() && device.started());
  CHECK(std::string(device.status()) == "suspended" && board.resources.all_off() && board.lines.total_attached() == 0);
  CHECK(device.memory().object_count() == 0 && board.gpu.arena.live_device_allocations() == live);
  CHECK(device.shader_backend() != nullptr);   // software only: there while suspended
  CHECK(device.suspend() == 0);                // twice: nothing more to do
  CHECK(device.resume() == 0 && device.running());
  CHECK(starts_with(device.status(), "running (resumed): "));
  CHECK(board.files.reads == reads);           // the firmware is not read again
  CHECK(board.gr.saves() == 2);                // a new golden context
  if (board.secure) CHECK(board.hs_runs == 2 && board.rtos_starts == 2);
  // A resume that fails leaves the device suspended and powered down; the next one succeeds.
  CHECK(device.suspend() == 0);
  board.gr.fe_stuck = true;   // the front end does not come back (GP10B's clock is the BPMP's, so not the PLL)
  const int resumed = device.resume();
  CHECK(resumed == E::kEtimedout && !device.running() && device.failed_step() == NvTegraGpuStep::Golden);
  if (resumed != E::kEtimedout) printf("  resume %d: %s\n", resumed, device.status());
  CHECK(board.resources.all_off() && device.memory().object_count() == 0);
  board.gr.fe_stuck = false;
  CHECK(device.resume() == 0 && device.running());
  device.stop();
  check_all_undone(board, device, live, __LINE__);
  CHECK(board.clean());
}

void test_registration() {
  // Without the SoC fuses (R14) a GM20B cannot pick its voltage table: the instance does not start and the device stays untouched.
  {
    NvTegraGpuDeviceBoard board(Chip::Gm20b);
    drivertest::FakePlatformBus bus;
    (void)bus.add(board.node);
    hardware::driver::DriverRegistry registry;
    register_nv_tegra(registry);
    CHECK(registry.by_name("nv-tegra-gpu") != nullptr && registry.by_name("nv-tegra-host1x") != nullptr);
    set_nv_tegra_gpu_platform(nullptr, &board.pmc, nullptr);
    {
      hardware::driver::DriverHost host(registry, board.services());
      const hardware::driver::DriverHost::Started started = host.start_platform_devices(bus);
      CHECK(started.matched == 1 && started.started == 0);
    }
    CHECK(board.resources.all_off() && board.lines.total_attached() == 0);
  }
  // With them: running, the shader compiler offered, suspend and resume through the host.
  {
    NvTegraGpuDeviceBoard board(Chip::Gm20b);
    drivertest::FakePlatformBus bus;
    (void)bus.add(board.node);
    hardware::driver::DriverRegistry registry;
    register_nv_tegra(registry);
    set_nv_tegra_gpu_platform(&board.fuses, &board.pmc, nullptr);
    {
      hardware::driver::DriverHost host(registry, board.services());
      const hardware::driver::DriverHost::Started started = host.start_platform_devices(bus);
      CHECK(started.matched == 1 && started.started == 1);
      hardware::driver::IDriverInstance* instance = host.instance(0);
      CHECK(instance != nullptr);
      if (instance) {
        CHECK(std::string(instance->name()) == "NVIDIA Tegra GPU");
        CHECK(starts_with(instance->status(), "running: GM20B"));
        if (!starts_with(instance->status(), "running: GM20B")) printf("  status: %s\n", instance->status());
        CHECK(instance->shader_backend() != nullptr && instance->graphics_device() == nullptr && instance->display() == nullptr);
        CHECK(nv_tegra_gpu_device(*instance) != nullptr && nv_tegra_drm_device(*instance) == nullptr);
        CHECK(board.spaces.opens >= 1);
        (void)host.suspend_all();
        CHECK(board.resources.all_off() && std::string(instance->status()) == "suspended");
        (void)host.resume_all();
        CHECK(host.count() == 1 && starts_with(instance->status(), "running (resumed): GM20B"));
      }
      host.stop_all();
    }
    CHECK(board.resources.all_off() && board.lines.total_attached() == 0);
    CHECK(board.clean());
    set_nv_tegra_gpu_platform(nullptr, nullptr, nullptr);
  }
}

}  // namespace

int main(int argc, char**) {
  test_bring_up(Chip::Gk20a, false, "GK20A", "SM 3");
  test_bring_up(Chip::Gm20b, true, "GM20B", "SM 5");
  test_bring_up(Chip::Gm20b, false, "GM20B", "SM 5");
  test_bring_up(Chip::Gp10b, true, "GP10B", "SM 6");
  test_failures();
  test_interrupts();
  test_polling_and_scaling();
  test_scaling_thread();
  test_suspend_resume(Chip::Gk20a);
  test_suspend_resume(Chip::Gp10b);
  test_registration();
  if (argc < 2) {   // any argument: the quick cases only (while working on the device)
    test_allocation_failures(Chip::Gk20a);
    test_allocation_failures(Chip::Gm20b);
    test_allocation_failures(Chip::Gp10b);
  }
  if (g_failed != 0) {
    printf("%s: %d failed\n", NV_TEGRA_GPU_TEST_NAME, g_failed.load());
    return 1;
  }
  printf("%s: all passed\n", NV_TEGRA_GPU_TEST_NAME);
  return 0;
}
