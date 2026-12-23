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

// The running Adreno A6xx (AdrenoA6xxGpu) used by several threads at once, with real threads (tests/HostThreads.cpp): the deferred half runs on
// its own DeferredWork thread, the fast routine is called from every waiting thread (no interrupt line: poll()), and
// - four submitter threads each write 60 submits of their own context and wait for every fence (all must complete, the sequence numbers the CP
//   model saw are 1..240 in order, every fence of the timeline is done);
// - a reader thread asks for the always-on counter and pumps the device meanwhile;
// - a power thread suspends and resumes the GPU while the submitters run (they retry on NotRunning and Busy), and the result is the same;
// - stop() while the threads are still pumping ends cleanly.
// Built once with ASan/UBSan by the check script; run once with -fsanitize=thread as the status file says.
#include <stdint.h>
#include <stdio.h>
#include <atomic>
#include <memory>
#include <string>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAdrenoA6xxGpu.hpp"
#include "FakeAdrenoGmuFirmware.hpp"
#include "FakeAdrenoGmuSecureWorld.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxRegisters.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::adreno_a6xx;
using namespace hardware::adreno_a6xx::reg::gpu;
using drivertest::DmaArena;
using drivertest::FakeAdrenoGmuFirmware;
using drivertest::RegisterModel;

static std::atomic<int> g_failed{0};
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kGmuOffset = 0x1a000 * 4;
constexpr uint32_t kThreads = 4;
constexpr uint32_t kSubmitsPerThread = 60;
uint64_t W(uint32_t reg) { return uint64_t{reg} * 4; }

struct World {
  RegisterModel gpu{"gpu", 0x90000};
  RegisterModel gmu{"gmu", 0x30000};
  RegisterModel rscc{"rscc", 0x10000};
  drivertest::FakeDriverTime time;
  DmaArena arena;
  adreno_cs::AdrenoCsAddressSpace space{arena, adreno_cs::SpaceKind::Kernel, 48, false};
  ChipInfo chip;
  adreno_gmu::PowerControl power = adreno_gmu::PowerControl::Gmu;
  adreno_gmu::AdrenoGmuRegisterMap map;
  adreno_gmu::AdrenoGmuOob oob;
  std::unique_ptr<FakeAdrenoGmuFirmware> firmware;
  drivertest::FakeAdrenoGmuSecureWorld secure;
  std::unique_ptr<AdrenoA6xxGpuMemory> memory;
  adreno_gmu::AdrenoGmuSqe sqe;
  drivertest::FakeA6xxFirmwareSource files;
  drivertest::FakeAdrenoA6xxPower power_ops;
  UbwcProgram ubwc;
  AdrenoA6xxGpu* device = nullptr;
  std::unique_ptr<drivertest::FakeAdrenoA6xxCp> cp;
  AdrenoA6xxGpuConfig config;
  bool ok = true;

  World(uint32_t id, const char* soc, uint32_t sqe_version) {
    StringView machine[1] = {StringView(soc)};
    ok &= find_chip(id, ArrayView<const StringView>(machine, 1), &chip) && space.initialize();
    if (!ok) return;
    power = chip.gmu->power;
    const FakeAdrenoGmuFirmware::Scheme scheme = power == adreno_gmu::PowerControl::LegacyGmu ? FakeAdrenoGmuFirmware::Scheme::Legacy
                                                 : power == adreno_gmu::PowerControl::Rgmu    ? FakeAdrenoGmuFirmware::Scheme::Rgmu
                                                                                              : FakeAdrenoGmuFirmware::Scheme::V2;
    firmware = std::make_unique<FakeAdrenoGmuFirmware>(gmu, kGmuOffset, scheme);
    adreno_gmu::AdrenoGmuRegisterMap::Spaces spaces{&gpu, &gmu, kGmuOffset, &rscc, nullptr, nullptr, nullptr};
    ok &= map.bind(*chip.gmu, power, spaces) == adreno_gmu::AdrenoGmuRegisterMap::Status::Ok;
    oob.bind(map, time, power);
    memory = std::make_unique<AdrenoA6xxGpuMemory>(arena, space, allows_cached_coherent(*chip.entry));
    files.files[std::string("qcom/") + chip.entry->sqe_firmware] = drivertest::sqe_image(sqe_version);
    ok &= load_sqe(&files, arena, chip, *memory, sqe).ok();
    const Optional<UbwcConfig> u = ubwc_for_machine(ArrayView<const StringView>(machine, 1));
    const Optional<UbwcProgram> program = u ? ubwc_program(*u, *chip.entry) : Optional<UbwcProgram>();
    ok &= static_cast<bool>(program);
    if (program) ubwc = *program;
    cp = std::make_unique<drivertest::FakeAdrenoA6xxCp>(
        gpu, [this]() { return device && device->ring_memory().ready() ? &device->ring_memory().ring() : nullptr; },
        [this]() { return device && device->ring_memory().ready() ? &device->ring_memory().memptrs() : nullptr; },
        has_quirk(*chip.entry, kQuirkHwApriv));
    gpu.define(W(kRbbmGbifHalt)).on_write([this](uint64_t v) { gpu.poke(W(kRbbmGbifHaltAck), v & 1); });
    gpu.define(W(kGbifHalt)).on_write([this](uint64_t v) { gpu.poke(W(kGbifHaltAck), v & 3); });
    config.map = &map;
    config.gmu_space = &gmu;
    config.chip = chip;
    config.power = power;
    config.oob = &oob;
    config.ubwc = &ubwc;
    config.memory = memory.get();
    config.sqe = &sqe;
    config.zap = adreno_cs::ZapResult::NoNode;
    config.secure = &secure;
    config.power_ops = &power_ops;
    config.allocator = &arena;
    config.time = &time;
  }
  ~World() { sqe.release(*memory); }
};

// One submit of `context`, retried while the GPU is suspended or the queue is momentarily full. Returns the fence (0: it never went in).
uint64_t submit_retrying(AdrenoA6xxGpu& gpu, uint32_t context, uint64_t address) {
  adreno_cs::SubmitCmd cmd{address, 16, adreno_cs::CmdType::Buffer};
  AdrenoA6xxSubmission job;
  job.cmds = ArrayView<const adreno_cs::SubmitCmd>(&cmd, 1);
  job.context_id = context;
  for (uint32_t attempt = 0; attempt < 100000; ++attempt) {
    uint64_t fence = 0;
    const GpuStatus status = gpu.submit(job, &fence);
    if (status == GpuStatus::Ok) return fence;
    if (status != GpuStatus::NotRunning && status != GpuStatus::QueueFull) {
      printf("  submit: %s\n", gpu_status_name(status));
      return 0;
    }
    std::this_thread::yield();
  }
  return 0;
}

void run(uint32_t id, const char* soc, uint32_t sqe_version, bool with_power_thread) {
  World w(id, soc, sqe_version);
  CHECK(w.ok);
  if (!w.ok) return;
  AdrenoA6xxGpu gpu(w.config);
  w.device = &gpu;
  CHECK(gpu.start() == GpuStatus::Ok);
  std::atomic<uint32_t> done{0};
  std::atomic<uint32_t> failed_fences{0};
  std::atomic<bool> submitters_finished{false};
  std::vector<std::thread> threads;
  for (uint32_t t = 0; t < kThreads; ++t) {
    threads.emplace_back([&, t]() {
      for (uint32_t i = 0; i < kSubmitsPerThread; ++i) {
        const uint64_t fence = submit_retrying(gpu, t + 1, 0x1'0000'0000ull + (uint64_t{t} << 20) + i * 0x100ull);
        if (fence == 0) {
          ++failed_fences;
          continue;
        }
        // The fence may be waited for while the GPU is suspended: keep waiting (the power thread resumes it).
        driver::FenceStatus status = driver::FenceStatus::TimedOut;
        for (uint32_t round = 0; round < 1000 && status == driver::FenceStatus::TimedOut; ++round) status = gpu.wait(fence, 10'000);
        if (status == driver::FenceStatus::Done) ++done;
        else ++failed_fences;
      }
    });
  }
  std::atomic<uint32_t> counter_reads{0};
  std::thread reader([&]() {
    while (!submitters_finished.load()) {
      uint64_t value = 0;
      if (gpu.read_always_on(&value)) ++counter_reads;
      gpu.poll();
      std::this_thread::yield();
    }
  });
  std::atomic<uint32_t> cycles{0};
  std::thread power;
  if (with_power_thread) {
    power = std::thread([&]() {
      while (!submitters_finished.load() && cycles.load() < 20) {
        const GpuStatus s = gpu.suspend();
        if (s == GpuStatus::Ok) {
          std::this_thread::yield();
          CHECK(gpu.resume() == GpuStatus::Ok);
          ++cycles;
        } else {
          CHECK(s == GpuStatus::Busy);   // work in flight that has not drained yet
        }
        std::this_thread::yield();
      }
    });
  }
  for (std::thread& t : threads) t.join();
  submitters_finished.store(true);
  reader.join();
  if (power.joinable()) power.join();
  // A last resume in case the power thread ended between its suspend and resume (it never does: they are paired above).
  CHECK(gpu.running());
  CHECK(failed_fences.load() == 0);
  CHECK(done.load() == kThreads * kSubmitsPerThread);
  CHECK(gpu.last_issued() == kThreads * kSubmitsPerThread && gpu.inflight() == 0);
  CHECK(gpu.recoveries() == 0 && !gpu.lost());
  // The CP wrote the fences in sequence order, each once.
  bool in_order = w.cp->fences_written.size() == kThreads * kSubmitsPerThread;
  for (uint32_t i = 0; in_order && i < w.cp->fences_written.size(); ++i) in_order = w.cp->fences_written[i] == i + 1;
  CHECK(in_order);
  for (uint64_t f = 1; f <= kThreads * kSubmitsPerThread; ++f) CHECK(gpu.timeline().wait(f, 0) == driver::FenceStatus::Done);
  if (with_power_thread) CHECK(gpu.suspends() == cycles.load());
  // stop() while another thread still pumps the device.
  std::atomic<bool> stop_pumping{false};
  std::thread pumper([&]() {
    while (!stop_pumping.load()) {
      gpu.poll();
      std::this_thread::yield();
    }
  });
  gpu.stop();
  stop_pumping.store(true);
  pumper.join();
  CHECK(!gpu.running() && !w.power_ops.on && w.memory->live() == 1);
  printf("  %s: %u fences, %u counter reads, %u suspend cycles\n", soc, done.load(), counter_reads.load(), cycles.load());
}

}  // namespace

int main() {
  run(0x06010000, "qcom,sm6115", 0x016ee207, false);   // A610: wrapper, no fence register
  run(0x06030001, "qcom,sdm845", 0x016ee207, false);   // A630: legacy GMU, fenced WPTR
  run(0x06050002, "qcom,sm8250", 0x016dd112, true);    // A650: GMU, APRIV hardware shadow, with suspend / resume
  run(0x06010000, "qcom,sm6115", 0x016ee207, true);    // A610 with suspend / resume
  if (g_failed.load()) {
    printf("AdrenoA6xxGpuThreadsTest: %d failures\n", g_failed.load());
    return 1;
  }
  printf("AdrenoA6xxGpuThreadsTest: all passed\n");
  return 0;
}
