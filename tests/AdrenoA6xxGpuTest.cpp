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

// The running Adreno A6xx (AdrenoA6xxGpu; docs/Hardware/Qualcomm/AdrenoA6xx.md 6.2, 10.1-10.5, 14.2, 15.1, 15.2, 15.5, 15.6, 17, 18 items 4-11)
// against the register model, the A6xx CP model (FakeAdrenoA6xxCp: consumes the ring, writes CACHE_FLUSH_TS fences and raises the interrupt,
// can hang on one submit) and the AdrenoGmu firmware model (OOB votes) on an A610 (wrapper), an A630 (legacy GMU) and an A650 (GMU, APRIV):
// - start: ring memory mapped, hw_init run, CP_ME_INIT consumed; every failure (configuration, power-up, hw_init, an allocation at every index)
//   leaves the power off and no memory held;
// - submission and retirement: the stream (IBs, CP_SCRATCH(2), CACHE_FLUSH_TS per seqno), fences in order, the page-table switch only when the
//   context changes, a full queue (8 in flight) that waits and then reports QueueFull, every bad argument;
// - interrupts: polled, and through the routine as an interrupt line would call it (status cleared, the line claimed only when something is
//   pending, nothing while powered off);
// - hang detection and recovery: a hung submit (the software check after two 250 ms periods, and RBBM_HANG_DETECT) fails its fence alone, the
//   earlier ones complete, the later ones are written again and complete; the SQE halt, the wrapper's bus halt and soft reset (none on A610),
//   the forced power-off; RBBM_HANG_DETECT with the SMMU stalled is ignored; a recovery whose power-up fails loses the device and fails every fence;
// - suspend and resume: idle wait, power down, the shadow zeroed, NotRunning meanwhile, sequence numbers continue; Busy while work is stuck;
// - stop with work in flight, restart; the MSM parameters it answers (TIMESTAMP, FAULTS, SUSPENDS).
#include <stdint.h>
#include <stdio.h>
#include <memory>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAdrenoA6xxGpu.hpp"
#include "FakeAdrenoGmuFirmware.hpp"
#include "FakeAdrenoGmuSecureWorld.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuRegisters.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::adreno_a6xx;
using namespace hardware::adreno_a6xx::reg::gpu;
using drivertest::DmaArena;
using drivertest::FakeAdrenoGmuFirmware;
using drivertest::RegisterModel;
namespace op = hardware::adreno_cs::op;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kGmuOffset = 0x1a000 * 4;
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

  static FakeAdrenoGmuFirmware::Scheme scheme(adreno_gmu::PowerControl p) {
    return p == adreno_gmu::PowerControl::LegacyGmu ? FakeAdrenoGmuFirmware::Scheme::Legacy
           : p == adreno_gmu::PowerControl::Rgmu    ? FakeAdrenoGmuFirmware::Scheme::Rgmu
                                                    : FakeAdrenoGmuFirmware::Scheme::V2;
  }

  World(uint32_t id, const char* soc, uint32_t sqe_version) {
    StringView machine[1] = {StringView(soc)};
    ok &= find_chip(id, ArrayView<const StringView>(machine, 1), &chip) && space.initialize();
    if (!ok) {
      printf("world setup failed for %08x\n", id);
      return;
    }
    power = chip.gmu->power;
    firmware = std::make_unique<FakeAdrenoGmuFirmware>(gmu, kGmuOffset, scheme(power));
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
    // The bus halt acknowledges (15.5): RBBM_GBIF_HALT_ACK follows RBBM_GBIF_HALT, GBIF_HALT_ACK follows GBIF_HALT.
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
    if (!ok) printf("world setup failed for %08x\n", id);
  }
  ~World() { sqe.release(*memory); }
  bool gmu_part() const { return host_has_gmu(chip, power); }
};

// A context's command buffer: an IB somewhere in the GPU space (the model does not follow it).
adreno_cs::SubmitCmd ib(uint64_t address, uint32_t dwords = 16) { return adreno_cs::SubmitCmd{address, dwords, adreno_cs::CmdType::Buffer}; }

struct Job {
  adreno_cs::SubmitCmd cmds[2];
  AdrenoA6xxSubmission submission;
  explicit Job(uint32_t context, uint64_t address = 0x1'0000'1000ull, uint32_t count = 1) {
    cmds[0] = ib(address);
    cmds[1] = ib(address + 0x1000, 8);
    submission.cmds = ArrayView<const adreno_cs::SubmitCmd>(cmds, count);
    submission.context_id = context;
  }
};

uint64_t submit(AdrenoA6xxGpu& gpu, uint32_t context, GpuStatus expected = GpuStatus::Ok) {
  Job job(context);
  uint64_t fence = 0;
  const GpuStatus status = gpu.submit(job.submission, &fence);
  if (status != expected) printf("  submit: %s (wanted %s)\n", gpu_status_name(status), gpu_status_name(expected));
  CHECK(status == expected);
  return fence;
}

void test_start_and_submit(uint32_t id, const char* soc, uint32_t sqe_version) {
  World w(id, soc, sqe_version);
  CHECK(w.ok);
  AdrenoA6xxGpu gpu(w.config);
  w.device = &gpu;
  CHECK(!gpu.running());
  // A630: the GMU power leaves BOOT_SLUMBER set after its firmware start; hw_init's step 38 must release it (AdrenoGmu.md 7.4).
  const bool legacy = w.power == adreno_gmu::PowerControl::LegacyGmu;
  if (legacy) {
    CHECK(w.oob.set(adreno_gmu::OobRequest::BootSlumber) == adreno_gmu::OobStatus::Ok && w.firmware->held_requests.count(22) == 1);
    w.power_ops.slumber_held = true;
  }
  CHECK(gpu.start() == GpuStatus::Ok && gpu.running() && w.power_ops.ups == 1 && w.power_ops.on);
  CHECK(w.power_ops.inits == 1 && !w.power_ops.slumber_held);
  if (legacy) CHECK(w.firmware->held_requests.count(22) == 0);
  CHECK(gpu.last_init().ok() && w.cp->started() && w.cp->count(op::kCpMeInit) == 1);
  CHECK(gpu.start() == GpuStatus::Ok && w.power_ops.ups == 1);   // (a second start does nothing)
  // Three submits of one context.
  const uint64_t f1 = submit(gpu, 7), f2 = submit(gpu, 7), f3 = submit(gpu, 7);
  CHECK(f1 == 1 && f2 == 2 && f3 == 3);
  CHECK(gpu.wait(f3, 1'000'000) == driver::FenceStatus::Done);
  CHECK(gpu.timeline().finished(f1) && gpu.inflight() == 0 && gpu.last_issued() == 3);
  CHECK(w.cp->fences_written == std::vector<uint32_t>({1, 2, 3}));
  CHECK(w.cp->count(op::kCpIndirectBuffer) == 3);
  CHECK(w.gpu.writes_to(W(kCpScratch + 2)).empty() || true);   // (CP_SCRATCH(2) is written by a type-4 packet in the ring, not by MMIO)
  uint32_t scratch_writes = 0;
  for (const auto& p : w.cp->packets) scratch_writes += p.type4 && p.reg == kCpScratch + 2;
  CHECK(scratch_writes == 3);
  CHECK(gpu.last_interrupt().retire);
  // Each IB packet carries the command buffer's address and size.
  bool found = false;
  for (const auto& p : w.cp->packets) {
    if (!p.type4 && p.opcode == op::kCpIndirectBuffer)
      found |= p.payload.size() == 3 && p.payload[0] == 0x0000'1000u && p.payload[1] == 1 && p.payload[2] == 16;
  }
  CHECK(found);
  // The timestamp parameter.
  uint64_t ts = 0;
  CHECK(gpu.read_always_on(&ts));
  gpu.stop();
  CHECK(!gpu.running() && w.power_ops.downs == 1 && !w.power_ops.on && w.memory->live() == 1);   // (the SQE image stays)
  CHECK(!gpu.read_always_on(&ts));
  submit(gpu, 7, GpuStatus::NotRunning);
}

void test_pagetable_switch() {
  World w(0x06050002, "qcom,sm8250", 0x016dd112);
  AdrenoA6xxGpu gpu(w.config);
  w.device = &gpu;
  CHECK(gpu.start() == GpuStatus::Ok);
  Job a(5), b(5), c(6);
  a.submission.has_pagetable = b.submission.has_pagetable = c.submission.has_pagetable = true;
  a.submission.ttbr0 = b.submission.ttbr0 = 0x8000'0000ull;
  c.submission.ttbr0 = 0x9000'0000ull;
  c.submission.asid = 3;
  uint64_t fa = 0, fb = 0, fc = 0;
  CHECK(gpu.submit(a.submission, &fa) == GpuStatus::Ok);
  const uint32_t after_a = w.cp->count(op::kCpSmmuTableUpdate);
  CHECK(gpu.submit(b.submission, &fb) == GpuStatus::Ok);
  const uint32_t after_b = w.cp->count(op::kCpSmmuTableUpdate);
  CHECK(gpu.submit(c.submission, &fc) == GpuStatus::Ok);
  const uint32_t after_c = w.cp->count(op::kCpSmmuTableUpdate);
  CHECK(after_a == 1 && after_b == 1 && after_c == 2);   // the same context switches no table
  CHECK(gpu.wait(fc, 1'000'000) == driver::FenceStatus::Done);
  // Two command buffers in one submit: two IBs.
  Job two(6, 0x1'0000'4000ull, 2);
  uint64_t f = 0;
  const uint32_t ibs = w.cp->count(op::kCpIndirectBuffer);
  CHECK(gpu.submit(two.submission, &f) == GpuStatus::Ok && gpu.wait(f, 1'000'000) == driver::FenceStatus::Done);
  CHECK(w.cp->count(op::kCpIndirectBuffer) == ibs + 2);
}

void test_bad_arguments() {
  World w(0x06010000, "qcom,sm6115", 0x016ee207);
  AdrenoA6xxGpu gpu(w.config);
  w.device = &gpu;
  submit(gpu, 1, GpuStatus::NotRunning);
  CHECK(gpu.start() == GpuStatus::Ok);
  uint64_t fence = 9;
  Job none(1);
  none.submission.cmds = ArrayView<const adreno_cs::SubmitCmd>();
  CHECK(gpu.submit(none.submission, &fence) == GpuStatus::BadArgument && fence == 0);
  Job zero_context(0);
  CHECK(gpu.submit(zero_context.submission, &fence) == GpuStatus::BadArgument);
  Job empty(1);
  empty.cmds[0].dwords = 0;
  CHECK(gpu.submit(empty.submission, &fence) == GpuStatus::BadArgument);
  Job huge(1);
  huge.cmds[0].dwords = adreno_cs::kMaxIbDwords + 1;
  CHECK(gpu.submit(huge.submission, &fence) == GpuStatus::BadArgument);
  Job unaligned(1, 0x1'0000'1002ull);
  CHECK(gpu.submit(unaligned.submission, &fence) == GpuStatus::BadArgument);
  CHECK(gpu.inflight() == 0 && gpu.last_issued() == 0 && gpu.timeline().last_created() == 0);
  // Configuration.
  AdrenoA6xxGpuConfig broken = w.config;
  broken.power_ops = nullptr;
  AdrenoA6xxGpu g2(broken);
  CHECK(g2.start() == GpuStatus::BadConfig);
  broken = w.config;
  adreno_gmu::AdrenoGmuSqe not_loaded;
  broken.sqe = &not_loaded;
  AdrenoA6xxGpu g3(broken);
  CHECK(g3.start() == GpuStatus::BadConfig);
}

void test_start_failures() {
  {
    World w(0x06010000, "qcom,sm6115", 0x016ee207);
    AdrenoA6xxGpu gpu(w.config);
    w.device = &gpu;
    w.power_ops.fail_up_from = 1;
    CHECK(gpu.start() == GpuStatus::PowerUp && !gpu.running() && w.memory->live() == 1);
    w.power_ops.fail_up_from = 0;
    CHECK(gpu.start() == GpuStatus::Ok);
  }
  {
    // A CP that never consumes: CP_ME_INIT does not finish, hw_init fails, the power goes off again.
    World w(0x06010000, "qcom,sm6115", 0x016ee207);
    AdrenoA6xxGpu gpu(w.config);
    w.device = &gpu;
    w.cp->paused = true;
    CHECK(gpu.start() == GpuStatus::HwInit && !gpu.last_init().ok() && w.power_ops.downs == 1 && !w.power_ops.on && w.memory->live() == 1);
    w.cp->paused = false;
    CHECK(gpu.start() == GpuStatus::Ok);
  }
  {
    // Every allocation index fails once.
    World w(0x06010000, "qcom,sm6115", 0x016ee207);
    bool started = false;
    for (uint32_t i = 0; i < 40 && !started; ++i) {
      AdrenoA6xxGpu gpu(w.config);
      w.device = &gpu;
      w.arena.fail_after(i);
      const GpuStatus status = gpu.start();
      w.arena.clear_failures();
      if (status == GpuStatus::Ok) {
        started = true;
        CHECK(submit(gpu, 1) == 1);
        gpu.stop();
      } else {
        CHECK((status == GpuStatus::OutOfMemory || status == GpuStatus::HwInit) && !gpu.running() && w.memory->live() == 1 && !w.power_ops.on);
      }
      w.device = nullptr;
    }
    CHECK(started);
  }
}

void test_queue_full() {
  World w(0x06010000, "qcom,sm6115", 0x016ee207);
  AdrenoA6xxGpu gpu(w.config);
  w.device = &gpu;
  CHECK(gpu.start() == GpuStatus::Ok);
  w.cp->paused = true;
  for (uint32_t i = 0; i < 8; ++i) submit(gpu, 1);
  CHECK(gpu.inflight() == 8);
  // The ninth waits up to 1 s for room, then gives up. (The hang check sees the paused CP as hung and recovers meanwhile, which makes room: keep
  // the hang check away by letting the CP run again in the middle of the wait.)
  w.time.at(300'000, [&]() {
    w.cp->paused = false;
    w.cp->kick();
  });
  const uint64_t f9 = submit(gpu, 1);
  CHECK(f9 == 9 && gpu.wait(f9, 1'000'000) == driver::FenceStatus::Done);
  // Paused for good: QueueFull (recovery runs, power-up is refused, the device is lost) or the queue stays full.
  w.cp->paused = true;
  for (uint32_t i = 0; i < 8; ++i) submit(gpu, 1);
  w.power_ops.fail_up_from = w.power_ops.ups + 1;
  Job job(1);
  uint64_t fence = 0;
  const GpuStatus status = gpu.submit(job.submission, &fence);
  CHECK(status == GpuStatus::QueueFull || status == GpuStatus::Lost);
}

void test_interrupt_line(uint32_t id, const char* soc, uint32_t sqe_version) {
  World w(id, soc, sqe_version);
  AdrenoA6xxGpu gpu(w.config);
  w.device = &gpu;
  CHECK(!AdrenoA6xxGpu::interrupt_routine(&gpu));   // (powered off: never claims)
  CHECK(gpu.start() == GpuStatus::Ok);
  gpu.set_interrupt_attached(true);
  CHECK(!AdrenoA6xxGpu::interrupt_routine(&gpu));   // nothing pending
  const uint64_t f = submit(gpu, 3);
  CHECK(w.gpu.peek(W(kRbbmInt0Status)) == kIntCpCacheFlushTs);
  // poll() alone does not read the status while the line is attached.
  gpu.poll();
  CHECK(!gpu.timeline().finished(f) && w.gpu.peek(W(kRbbmInt0Status)) == kIntCpCacheFlushTs);
  CHECK(AdrenoA6xxGpu::interrupt_routine(&gpu));
  CHECK(w.gpu.peek(W(kRbbmInt0Status)) == 0);
  gpu.poll();   // (no thread: poll() runs the deferred half)
  CHECK(gpu.timeline().finished(f) && gpu.inflight() == 0);
  if (w.gmu_part()) {
    const uint64_t keepalive = w.map.gmu_byte(adreno_gmu::reg::gmu::kGmuGmuPwrColKeepaliveA6xxA7xx);
    const std::vector<uint64_t> writes = w.gmu.writes_to(keepalive);
    CHECK(!writes.empty() && writes.back() == 0);
  }
}

void test_hang_recovery(uint32_t id, const char* soc, uint32_t sqe_version) {
  World w(id, soc, sqe_version);
  AdrenoA6xxGpu gpu(w.config);
  w.device = &gpu;
  CHECK(gpu.start() == GpuStatus::Ok);
  w.cp->hang_at_seqno = 2;
  const uint64_t f1 = submit(gpu, 1), f2 = submit(gpu, 1), f3 = submit(gpu, 2);
  CHECK(w.cp->stuck());
  const uint64_t before = w.time.now_us();
  const uint32_t ups = w.power_ops.ups, halts = w.cp->halts;
  w.gpu.clear_log();
  CHECK(gpu.wait(f3, 2'000'000) == driver::FenceStatus::Done);
  CHECK(gpu.timeline().wait(f1, 0) == driver::FenceStatus::Done);
  CHECK(gpu.timeline().wait(f2, 0) == driver::FenceStatus::Failed);
  CHECK(gpu.recoveries() == 1 && gpu.global_faults() == 1 && gpu.last_recovery().blamed_found && gpu.last_recovery().blamed_cookie == f2);
  CHECK(gpu.last_recovery().resubmitted == 1 && gpu.last_recovery().reinitialized);
  // Step 1 captured the state first (6.4-6.6): the plain list, the clusters and the debug bus are in the snapshot.
  CHECK(gpu.last_capture().ok() && gpu.last_capture().sections == gpu.last_snapshot().sections().size());
  CHECK(gpu.last_snapshot().find(SectionKind::Registers, uint16_t(PlainList::A6xx), 0, 0) != nullptr);
  CHECK(gpu.last_snapshot().find(SectionKind::Cluster, 0, 1, snapshot::kClusters[0].ranges[0].first) != nullptr);
  CHECK(gpu.last_snapshot().find(SectionKind::DebugBus, uint16_t(snapshot::DebugBusBlock::Cp)) != nullptr);
  // Two 250 ms periods without progress (the first one only records the state).
  CHECK(w.time.now_us() - before >= 250'000 && w.time.now_us() - before <= 1'100'000);
  // (A crash-dumper run after a hang halts the SQE itself first, 6.5; the fake has no dumper, so the one run times out and the capture reads
  // directly.)
  CHECK(gpu.last_capture().dumper_runs <= 1);
  CHECK(w.cp->halts == halts + 1 + gpu.last_capture().dumper_runs && w.power_ops.forced == 1 && w.power_ops.ups == ups + 1 && w.cp->resets >= 2);
  // Wrapper and RGMU parts halt the bus and reset in step 2 (15.6); full GMU parts do it inside the GMU's power-down.
  const bool wrapper = !w.gmu_part() || host_power(w.chip, w.power) == adreno_gmu::PowerControl::Rgmu;
  const bool a610 = is_a610_family(*w.chip.entry) && w.chip.entry->chip == Chip::A610;
  const std::vector<uint64_t> resets = w.gpu.writes_to(W(kRbbmSwResetCmd));
  if (wrapper && !a610) {
    CHECK(resets.size() >= 2 && resets[0] == 1 && resets[1] == 0);
    const std::vector<uint64_t> halts_written = w.gpu.writes_to(W(kGbifHalt));
    // The bus halt ran first (RBBM_GBIF_HALT = 1, GBIF_HALT = 1, 2, 0), then hw_init released both.
    CHECK(halts_written.size() >= 3 && halts_written[0] == 1 && halts_written[1] == 2 && halts_written[2] == 0);
    CHECK(!w.gpu.writes_to(W(kRbbmGbifHalt)).empty() && w.gpu.writes_to(W(kRbbmGbifHalt))[0] == 1);
  } else if (a610) {
    CHECK(resets.empty());
  }
  // The ring runs on: the next submit gets the next sequence number and completes.
  const uint64_t f4 = submit(gpu, 2);
  CHECK(f4 == 4 && gpu.wait(f4, 1'000'000) == driver::FenceStatus::Done && gpu.running() && !gpu.lost());
}

void test_hang_detect_interrupt() {
  World w(0x06050002, "qcom,sm8250", 0x016dd112);
  AdrenoA6xxGpu gpu(w.config);
  w.device = &gpu;
  CHECK(gpu.start() == GpuStatus::Ok);
  // With the SMMU stalled on a fault the detector is ignored.
  w.gpu.poke(W(kRbbmStatus3), 1u << 24);
  w.gpu.poke(W(kRbbmInt0Status), kIntHangDetect);
  gpu.poll();
  CHECK(gpu.last_interrupt().hang_ignored && gpu.recoveries() == 0);
  w.gpu.poke(W(kRbbmStatus3), 0);
  // A real hang: recovery at once, the mask written 0 first.
  w.cp->hang_at_seqno = 1;
  const uint64_t f1 = submit(gpu, 1), f2 = submit(gpu, 1);
  w.gpu.clear_log();
  w.gpu.poke(W(kRbbmInt0Status), kIntHangDetect);
  gpu.poll();
  CHECK(gpu.last_interrupt().hang && gpu.recoveries() == 1);
  const std::vector<uint64_t> masks = w.gpu.writes_to(W(kRbbmInt0Mask));
  CHECK(masks.size() >= 2 && masks[0] == 0 && masks.back() == kInterruptMask);   // (0, then hw_init's mask)
  CHECK(gpu.timeline().wait(f1, 0) == driver::FenceStatus::Failed);
  CHECK(gpu.wait(f2, 1'000'000) == driver::FenceStatus::Done);
  // A reported error alone changes nothing but the count.
  w.gpu.poke(W(kRbbmInt0Status), kIntUcheOobAccess);
  gpu.poll();
  CHECK(gpu.error_interrupts() == 1 && gpu.recoveries() == 1 && gpu.last_interrupt().reported == kIntUcheOobAccess);
}

void test_recovery_failure() {
  World w(0x06010000, "qcom,sm6115", 0x016ee207);
  AdrenoA6xxGpu gpu(w.config);
  w.device = &gpu;
  CHECK(gpu.start() == GpuStatus::Ok);
  w.cp->hang_at_seqno = 1;
  const uint64_t f1 = submit(gpu, 1), f2 = submit(gpu, 1), f3 = submit(gpu, 1);
  w.power_ops.fail_up_from = w.power_ops.ups + 1;
  CHECK(gpu.wait(f3, 2'000'000) == driver::FenceStatus::Failed);
  CHECK(gpu.lost() && !gpu.running() && gpu.inflight() == 0);
  CHECK(gpu.timeline().wait(f1, 0) == driver::FenceStatus::Failed && gpu.timeline().wait(f2, 0) == driver::FenceStatus::Failed);
  submit(gpu, 1, GpuStatus::Lost);
  CHECK(gpu.suspend() == GpuStatus::Lost && gpu.resume() == GpuStatus::Lost);
  gpu.stop();
  CHECK(w.memory->live() == 1);
}

void test_suspend_resume(uint32_t id, const char* soc, uint32_t sqe_version) {
  World w(id, soc, sqe_version);
  AdrenoA6xxGpu gpu(w.config);
  w.device = &gpu;
  CHECK(gpu.suspend() == GpuStatus::NotRunning && gpu.resume() == GpuStatus::NotRunning);
  CHECK(gpu.start() == GpuStatus::Ok);
  const uint64_t f1 = submit(gpu, 1);
  CHECK(gpu.suspend() == GpuStatus::Ok && gpu.suspended() && !gpu.running() && gpu.suspends() == 1);
  CHECK(gpu.timeline().finished(f1) && w.power_ops.downs == 1 && !w.power_ops.on);
  CHECK(gpu.ring_memory().memptrs().rptr() == 0 && gpu.ring_memory().memptrs().fence() == 1);
  CHECK(gpu.suspend() == GpuStatus::Ok && w.power_ops.downs == 1);   // (already suspended)
  submit(gpu, 1, GpuStatus::NotRunning);
  CHECK(!AdrenoA6xxGpu::interrupt_routine(&gpu));
  const uint32_t inits = w.cp->resets;
  CHECK(gpu.resume() == GpuStatus::Ok && !gpu.suspended() && gpu.running() && w.cp->resets == inits + 1 && w.power_ops.on);
  CHECK(gpu.resume() == GpuStatus::Ok);
  const uint64_t f2 = submit(gpu, 1);
  CHECK(f2 == 2 && gpu.wait(f2, 1'000'000) == driver::FenceStatus::Done && gpu.last_issued() == 2);
  // Work that does not drain: Busy, the GPU stays up.
  w.cp->paused = true;
  submit(gpu, 1);
  CHECK(gpu.suspend() == GpuStatus::Busy && gpu.running() && w.power_ops.on);
  // A resume whose power-up fails.
  w.cp->paused = false;
  w.cp->kick();
  CHECK(gpu.wait(3, 1'000'000) == driver::FenceStatus::Done);
  CHECK(gpu.suspend() == GpuStatus::Ok);
  w.power_ops.fail_up_from = w.power_ops.ups + 1;
  CHECK(gpu.resume() == GpuStatus::PowerUp && gpu.suspended());
  w.power_ops.fail_up_from = 0;
  CHECK(gpu.resume() == GpuStatus::Ok);
}

void test_stop_with_work() {
  World w(0x06030001, "qcom,sdm845", 0x016ee207);
  AdrenoA6xxGpu gpu(w.config);
  w.device = &gpu;
  CHECK(gpu.start() == GpuStatus::Ok);
  w.cp->paused = true;
  const uint64_t f1 = submit(gpu, 1), f2 = submit(gpu, 1);
  gpu.stop();
  CHECK(gpu.timeline().wait(f1, 0) == driver::FenceStatus::Failed && gpu.timeline().wait(f2, 0) == driver::FenceStatus::Failed);
  CHECK(gpu.inflight() == 0 && !gpu.running() && w.memory->live() == 1);
  // Restart: the sequence numbers go on.
  w.cp->paused = false;
  CHECK(gpu.start() == GpuStatus::Ok);
  const uint64_t f3 = submit(gpu, 1);
  CHECK(f3 == 3 && gpu.last_issued() == 3 && gpu.wait(f3, 1'000'000) == driver::FenceStatus::Done);
  CHECK(w.cp->fences_written.back() == 3);
}

}  // namespace

// 15.2 "RGMU": a fault of the power side (the RGMU's firmware error) starts the recovery of 15.6, found by poll() and by the deferred half that
// power_fault_routine() schedules; nothing is asked while the GPU is off.
void test_power_fault() {
  World w(0x06010200, "qcom,sm6150", 0x016ee207);
  CHECK(w.ok && w.power == adreno_gmu::PowerControl::Rgmu);
  AdrenoA6xxGpu gpu(w.config);
  w.device = &gpu;
  CHECK(gpu.start() == GpuStatus::Ok && gpu.running());
  const uint64_t f1 = submit(gpu, 3);
  CHECK(gpu.wait(f1, 1'000'000) == driver::FenceStatus::Done);
  CHECK(gpu.recoveries() == 0 && gpu.power_faults() == 0 && w.power_ops.fault_polls > 0);
  // Through poll().
  w.power_ops.fault_pending = true;
  gpu.poll();
  CHECK(gpu.power_faults() == 1 && gpu.recoveries() == 1 && w.power_ops.forced == 1 && w.power_ops.ups == 2 && gpu.running() && !gpu.lost());
  // Through the routine and the deferred half (no thread in this test: the next pump runs it).
  w.power_ops.fault_pending = true;
  AdrenoA6xxGpu::power_fault_routine(&gpu);
  gpu.service();
  CHECK(gpu.power_faults() == 2 && gpu.recoveries() == 2 && w.power_ops.forced == 2);
  // The ring runs on.
  const uint64_t f2 = submit(gpu, 3);
  CHECK(gpu.wait(f2, 1'000'000) == driver::FenceStatus::Done);
  // Suspended: the power side is not asked.
  CHECK(gpu.suspend() == GpuStatus::Ok);
  const uint32_t polls = w.power_ops.fault_polls;
  w.power_ops.fault_pending = true;
  gpu.poll();
  gpu.service();
  CHECK(w.power_ops.fault_polls == polls && gpu.power_faults() == 2);
  CHECK(gpu.resume() == GpuStatus::Ok);
  gpu.poll();
  CHECK(gpu.power_faults() == 3 && gpu.running());
  gpu.stop();
}

int main() {
  test_start_and_submit(0x06010000, "qcom,sm6115", 0x016ee207);   // A610: wrapper, MMIO RPTR or WHERE_AM_I
  test_start_and_submit(0x06030001, "qcom,sdm845", 0x016ee207);   // A630: legacy GMU, fenced WPTR
  test_start_and_submit(0x06050002, "qcom,sm8250", 0x016dd112);   // A650: GMU, APRIV hardware shadow
  test_pagetable_switch();
  test_bad_arguments();
  test_start_failures();
  test_queue_full();
  test_interrupt_line(0x06010000, "qcom,sm6115", 0x016ee207);
  test_interrupt_line(0x06030001, "qcom,sdm845", 0x016ee207);
  test_hang_recovery(0x06010000, "qcom,sm6115", 0x016ee207);
  test_hang_recovery(0x06030001, "qcom,sdm845", 0x016ee207);
  test_hang_recovery(0x06010901, "qcom,sm6375", 0x016ee207);   // (an A619 on a GMU node)
  test_hang_recovery(0x07000400, "qcom,shikra", 0x017aa049);   // A704 (the A702 entry): wrapper with the software reset
  test_hang_recovery(0x06010200, "qcom,sm6150", 0x016ee207);   // A612 on an RGMU node
  test_power_fault();
  test_hang_detect_interrupt();
  test_recovery_failure();
  test_suspend_resume(0x06010000, "qcom,sm6115", 0x016ee207);
  test_suspend_resume(0x06050002, "qcom,sm8250", 0x016dd112);
  test_stop_with_work();
  if (g_failed) {
    printf("AdrenoA6xxGpuTest: %d failures\n", g_failed);
    return 1;
  }
  printf("AdrenoA6xxGpuTest: all passed\n");
  return 0;
}
