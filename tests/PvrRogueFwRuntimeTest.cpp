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

// The PowerVR Rogue firmware objects and the protocol with a running firmware (PvrRogueFwInit, PvrRogueFwRuntime, PvrRogueInterrupts), against the
// firmware model of tests/FakePvrRogueFwProcessor.hpp, which reaches the objects through the page tables as the firmware does: every init value of
// section 8, the boot wait, the kernel CCB (publication order, wrap, full ring, return slots, cleanup busy), the MMU flush, the firmware CCB drain, the
// interrupt sources of all three processors and the safety events, polling without an interrupt line, the hard-reset re-initialisation, and memory
// running out at every allocation. With tests/KernelStubs.cpp and src/Kernel/Sync.cpp (no threads): every wait runs on the virtual clock.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakePvrRogueFwBench.hpp"
#include "RegisterModel.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueFwRuntime.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueInterrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueRegisters.hpp"

using namespace hardware;
using namespace hardware::pvr_rogue;
using pvrtest::Bench;
using pvrtest::FakePvrRogueFwProcessor;
using pvrtest::FwProc;
using pvrtest::device_info;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

void test_init_values(FwProc proc) {
  Bench bench(proc, false, kTraceGroupMain | kTraceGroupPow);
  CHECK(bench.ok);
  const PvrRogueFwInit& o = bench.objects;
  // Placement: the three config-area structures at their fixed offsets.
  const uint64_t config = bench.heap.layout().config_area;
  CHECK(o.connection().offset() == config && o.osinit().offset() == config + 64 * 1024 && o.sysinit().offset() == config + 128 * 1024);
  for (const PvrRogueFwObject* object : {&o.sysdata(), &o.osdata(), &o.kccb(), &o.fwccb(), &o.trace_ctl()}) CHECK(object->offset() < config);

  // System init.
  CHECK(o.sysinit().read(fwif::RogueFwifSysinit::fault_phys_addr) == o.fault_page_physical());
  CHECK(o.sysinit().read(fwif::RogueFwifSysinit::pds_exec_base) == 0xDA00000000ull);
  CHECK(o.sysinit().read(fwif::RogueFwifSysinit::usc_exec_base) == 0xE000000000ull);
  CHECK(o.sysinit().read(fwif::RogueFwifSysinit::runtime_cfg_fw_addr) == o.runtime_cfg().fw_address());
  CHECK(o.sysinit().read(fwif::RogueFwifSysinit::trace_buf_ctl_fw_addr) == o.trace_ctl().fw_address());
  CHECK(o.sysinit().read(fwif::RogueFwifSysinit::fw_sys_data_fw_addr) == o.sysdata().fw_address());
  CHECK(o.sysinit().read(fwif::RogueFwifSysinit::gpu_util_fw_cb_ctl_fw_addr) == o.gpu_util().fw_address());
  CHECK(o.sysinit().read32(fwif::RogueFwifSysinit::coremem_data_store.offset + 8) == 0x12345000);
  CHECK(o.sysinit().read(fwif::RogueFwifSysinit::initial_core_clock_speed) == 500'000'000);
  CHECK(o.sysinit().read(fwif::RogueFwifSysinit::marker_val) == 1 && o.sysinit().read(fwif::RogueFwifSysinit::firmware_started) == 0);
  CHECK(o.sysinit().read(fwif::RogueFwifSysinit::align_checks) == 0 && o.sysinit().read(fwif::RogueFwifSysinit::hw_perf_filter) == 0);
  for (uint32_t i = 0; i < 1024; ++i) CHECK(ByteReader(o.fault_page().subview(i * 4, 4)).le32() == 0xDEADBEE0u);

  // OS init: the CCBs, the HWR info buffer, OS data, compatibility checks.
  CHECK(o.osinit().read(fwif::RogueFwifOsinit::kernel_ccbctl_fw_addr) == o.kccb_ctl().fw_address());
  CHECK(o.osinit().read(fwif::RogueFwifOsinit::kernel_ccb_fw_addr) == o.kccb().fw_address());
  CHECK(o.osinit().read(fwif::RogueFwifOsinit::kernel_ccb_rtn_slots_fw_addr) == o.kccb_rtn().fw_address());
  CHECK(o.osinit().read(fwif::RogueFwifOsinit::firmware_ccbctl_fw_addr) == o.fwccb_ctl().fw_address());
  CHECK(o.osinit().read(fwif::RogueFwifOsinit::firmware_ccb_fw_addr) == o.fwccb().fw_address());
  CHECK(o.osinit().read(fwif::RogueFwifOsinit::work_est_firmware_ccbctl_fw_addr) == 0);
  CHECK(o.osinit().read(fwif::RogueFwifOsinit::rogue_fwif_hwr_info_buf_ctl_fw_addr) == o.hwr_info().fw_address());
  CHECK(o.osinit().read(fwif::RogueFwifOsinit::fw_os_data_fw_addr) == o.osdata().fw_address());
  CHECK(o.kccb().size() == 128 * 88 && o.kccb_rtn().size() == 128 * 4 && o.fwccb().size() == 32 * 88);

  // OS data, system data (SLC of 2 KiB: data-master overlap off), runtime configuration, GPU utilisation, trace.
  CHECK(o.osdata().read(fwif::RogueFwifOsdata::power_sync_fw_addr) == o.power_sync().fw_address());
  CHECK(o.sysdata().read(fwif::RogueFwifSysdata::config_flags) == (1u << 19));
  CHECK(o.runtime_cfg().read(fwif::RogueFwifRuntimeCfg::core_clock_speed) == 500'000'000);
  CHECK(o.runtime_cfg().read(fwif::RogueFwifRuntimeCfg::active_pm_latency_persistant) == 1);
  CHECK(o.runtime_cfg().read(fwif::RogueFwifRuntimeCfg::default_dusts_num_init) == 2);
  CHECK(o.runtime_cfg().read(fwif::RogueFwifRuntimeCfg::wdg_period_us) == 0);
  CHECK(o.gpu_util().read(fwif::RogueFwifGpuUtilFwcb::last_word) == 0);
  CHECK(o.trace_ctl().read(fwif::RogueFwifTracebuf::log_type) == (kTraceGroupMain | kTraceGroupPow | 1));
  CHECK(o.trace_ctl().read(fwif::RogueFwifTracebuf::tracebuf_size_in_dwords) == 12000);
  CHECK(o.trace_ctl().read32(fwif::RogueFwifTracebuf::tracebuf.offset + 4) == o.trace_buffer(0).fw_address());
  CHECK(o.trace_ctl().read32(fwif::RogueFwifTracebuf::tracebuf.offset + fwif::RogueFwifTracebufSpace::kSize + 4) == o.trace_buffer(1).fw_address());
  CHECK(o.trace_buffer(0).size() == 48000);
  CHECK(trace_log_type(0) == 0 && trace_log_type(kTraceGroupDebug) == (kTraceGroupDebug | 1));

  // The firmware model accepts what it finds.
  CHECK(bench.firmware.boot());
  CHECK(bench.firmware.violations().empty());
  for (const std::string& v : bench.firmware.violations()) printf("  violation: %s\n", v.c_str());
}

void test_boot_wait() {
  {
    Bench bench(FwProc::Meta);
    CHECK(bench.ok);
    CHECK(bench.runtime.send(make_health_check_command(), nullptr) == FwStatus::NotRunning);   // nothing before the boot
    CHECK(bench.boot());
    CHECK(bench.runtime.running());
    CHECK(bench.time.now_us() >= 2000 && bench.time.now_us() < 5'000'000);
  }
  {
    Bench bench(FwProc::RiscV);
    CHECK(bench.ok);
    CHECK(bench.runtime.wait_for_boot() == FwStatus::TimedOut);
    CHECK(bench.time.total_delay_us() >= 5'000'000 && !bench.runtime.running());
    CHECK(bench.runtime.flush_mmu(kMmuCachePt) == FwStatus::Ok && bench.firmware.kicks() == 0);   // no flush before the firmware runs
  }
}

void test_kccb(FwProc proc) {
  Bench bench(proc);
  CHECK(bench.ok && bench.boot());
  // One command: the publication order of section 6 (return slot zeroed, write offset, then MTS_SCHEDULE = 0), executed, counted.
  const size_t writes_before = bench.regs.writes().size();
  uint32_t word = 0;
  CHECK(bench.runtime.send_and_wait(make_health_check_command(), kCommandTimeoutUs, &word) == FwStatus::Ok);
  CHECK(word == kccb::kRtnExecuted);
  CHECK(bench.regs.writes().size() == writes_before + 1 && bench.regs.writes().back().offset == reg::kMtsSchedule && bench.regs.writes().back().value == 0);
  CHECK(bench.firmware.commands.size() == 1 && bench.firmware.commands[0].type == 0x2ABC0073u);
  CHECK(bench.runtime.kccb_commands_executed() == 1 && bench.runtime.kccb_empty());

  // Wrap around the 128-slot ring twice.
  for (uint32_t i = 0; i < 300; ++i) CHECK(bench.runtime.send_and_wait(make_health_check_command(), kCommandTimeoutUs) == FwStatus::Ok);
  CHECK(bench.runtime.kccb_commands_executed() == 301 && bench.firmware.commands.size() == 301);

  // A full ring: 127 commands fit (one slot stays empty), the 128th is refused after at least 1 s and 10 tries.
  bench.firmware.stalled = true;
  for (uint32_t i = 0; i < 127; ++i) CHECK(bench.runtime.send(make_health_check_command(), nullptr) == FwStatus::Ok);
  const uint64_t before = bench.time.now_us();
  CHECK(bench.runtime.send(make_health_check_command(), nullptr) == FwStatus::Busy);
  CHECK(bench.time.now_us() - before >= 1'000'000);
  CHECK(!bench.runtime.kccb_empty());
  // A slot that is never executed times out after the given time.
  CHECK(bench.runtime.wait(5, 1'000'000, &word) == FwStatus::TimedOut && (word & 1) == 0);
  CHECK(bench.runtime.wait(128, 10) == FwStatus::BadSlot);
  // The firmware resumes: everything queued runs, the ring is free again.
  bench.firmware.stalled = false;
  bench.firmware.process_kccb();
  CHECK(bench.runtime.kccb_empty() && bench.runtime.kccb_commands_executed() == 301 + 127);
  uint32_t slot = 0;
  CHECK(bench.runtime.send(make_health_check_command(), &slot) == FwStatus::Ok && bench.runtime.wait(slot, 1000) == FwStatus::Ok);

  // CLEANUP answered busy: the return word says so (the caller retries).
  bench.firmware.cleanup_busy = 1;
  CHECK(bench.runtime.send_and_wait(make_cleanup_command(CleanupType::FwCommonContext, 0xE0001000u), kCommandTimeoutUs, &word) == FwStatus::Ok);
  CHECK(word == (kccb::kRtnExecuted | kccb::kRtnCleanupBusy));
  CHECK(bench.runtime.send_and_wait(make_cleanup_command(CleanupType::HwrtData, 0xE0001000u), kCommandTimeoutUs, &word) == FwStatus::Ok);
  CHECK(word == kccb::kRtnExecuted);
  const std::vector<uint8_t>& cleanup = bench.firmware.commands.back().bytes;
  CHECK(cleanup[8] == 1 && cleanup[12] == 0x00 && cleanup[13] == 0x10 && cleanup[15] == 0xE0);

  // POW: the power-sync word and pow_state the firmware answers with.
  CHECK(bench.runtime.send_and_wait(make_force_idle_command(ForceIdleType::ForceIdle), kCommandTimeoutUs) == FwStatus::Ok);
  CHECK(bench.runtime.pow_state() == PowState::ForcedIdle && bench.objects.power_sync().read32(0) == 1);
  CHECK(bench.runtime.send_and_wait(make_power_off_command(true), kCommandTimeoutUs) == FwStatus::Ok);
  CHECK(bench.runtime.pow_state() == PowState::Off);
  const std::vector<uint8_t>& off = bench.firmware.commands.back().bytes;
  CHECK(off[8] == 1 && off[12] == 1);   // OFF_REQ, forced

  // After stopped() nothing is sent.
  bench.runtime.stopped();
  CHECK(bench.runtime.send(make_health_check_command(), nullptr) == FwStatus::NotRunning);
  CHECK(bench.firmware.violations().empty());
  for (const std::string& v : bench.firmware.violations()) printf("  violation: %s\n", v.c_str());
}

void test_mmu_flush() {
  Bench bench(FwProc::Meta);
  CHECK(bench.ok && bench.boot());
  // A new firmware object changes the tables; the flags go out with MMUCACHE and the firmware writes the sync word.
  PvrRogueFwObject object;
  CHECK(bench.heap.allocate(4096, false, object) == FwMemoryError::None);
  bench.objects.mmu_sync().write32(0, 0xFFFFFFFF);
  const uint32_t flags = bench.heap.take_flush_flags();
  CHECK(bench.runtime.flush_mmu(flags) == FwStatus::Ok);
  CHECK(bench.firmware.mmu_flushes.size() == 1 && bench.firmware.mmu_flushes[0] == flags);
  CHECK(bench.objects.mmu_sync().read32(0) == 0);
  const std::vector<uint8_t>& command = bench.firmware.commands.back().bytes;
  uint32_t sync_address;
  memcpy(&sync_address, command.data() + 12, 4);
  CHECK(sync_address == bench.objects.mmu_sync().fw_address());
  CHECK(bench.runtime.flush_mmu(0) == FwStatus::Ok && bench.firmware.mmu_flushes.size() == 1);   // nothing changed: nothing sent
  // The firmware does not answer: the flush fails after 1 s (the caller resets).
  bench.firmware.stalled = true;
  const uint64_t before = bench.time.now_us();
  CHECK(bench.runtime.flush_mmu(kMmuCachePt | kMmuCacheTlb | kMmuCacheInterrupt) == FwStatus::TimedOut);
  CHECK(bench.time.now_us() - before >= 1'000'000);
  object.release();
  CHECK(bench.firmware.violations().empty());
}

struct Collect final : IFwccbHandler {
  std::vector<uint32_t> types;
  std::vector<uint32_t> first_payload;
  void on_fwccb(const FwCommand& command) override {
    types.push_back(command.type());
    first_payload.push_back(command.get32(8));
  }
};

void test_fwccb(FwProc proc) {
  Bench bench(proc);
  CHECK(bench.ok && bench.boot());
  Collect collect;
  CHECK(bench.runtime.drain_fwccb(collect) == 0);
  CHECK(bench.firmware.push_fwccb(fwccb::kFreelistGrow, {7, 0, 0, 0}));
  CHECK(bench.firmware.push_fwccb(0x12340103u));                       // no magic: dropped
  CHECK(bench.firmware.push_fwccb(fwccb::kRequestGpuRestart));
  CHECK(bench.runtime.drain_fwccb(collect) == 2);
  CHECK(collect.types.size() == 2 && collect.types[0] == fwccb::kFreelistGrow && collect.first_payload[0] == 7 && collect.types[1] == fwccb::kRequestGpuRestart);
  CHECK(bench.runtime.dropped() == 1);
  CHECK(bench.objects.fwccb_ctl().read32(0x80) == 3);
  // A full ring (31 commands) drains in one call, across the wrap.
  for (uint32_t i = 0; i < 31; ++i) CHECK(bench.firmware.push_fwccb(fwccb::kUpdateStats, {uint8_t(i), 0, 0, 0}));
  CHECK(!bench.firmware.push_fwccb(fwccb::kUpdateStats));
  CHECK(bench.runtime.drain_fwccb(collect) == 31);
  CHECK(collect.first_payload.back() == 30 && bench.objects.fwccb_ctl().read32(0x80) == (3 + 31) % 32);
  CHECK(bench.firmware.violations().empty());
}

void test_interrupts() {
  // META: TRIGVECT2 pending claims the line; the clear writes 0xFFFFFFFB, which keeps TRIGVECT3.
  {
    Bench bench(FwProc::Meta);
    CHECK(bench.ok && bench.boot());
    CHECK(!bench.runtime.on_interrupt());
    bench.firmware.set_meta_irq_state(0xC);
    CHECK(bench.runtime.on_interrupt());
    CHECK(bench.firmware.meta_irq_state() == 0x8 && bench.runtime.take_firmware_interrupts() == 1 && bench.runtime.take_firmware_interrupts() == 0);
    CHECK(bench.regs.writes_to(reg::kMetaSpMslvirqstatus).back() == 0xFFFFFFFBu);
    // A device that answers all-ones claims nothing.
    bench.regs.set_dead(true);
    CHECK(!bench.runtime.on_interrupt());
    bench.regs.set_dead(false);
  }
  // RISC-V: IRQ_OS0_EVENT_CLEAR.SOURCE written, then read back.
  {
    Bench bench(FwProc::RiscV);
    CHECK(bench.ok && bench.boot());
    bench.firmware.raise_firmware_irq();
    CHECK(bench.runtime.on_interrupt() && !bench.firmware.firmware_irq_raised());
    const std::vector<drivertest::RegisterModel::Access> accesses = bench.regs.accesses();
    bool clear_then_read = false;
    for (size_t i = 0; i + 1 < accesses.size(); ++i)
      if (accesses[i].write && accesses[i].offset == reg::kIrqOs0EventClear && accesses[i].value == 1 && !accesses[i + 1].write &&
          accesses[i + 1].offset == reg::kIrqOs0EventClear)
        clear_then_read = true;
    CHECK(clear_then_read);
  }
  // MIPS: MIPS_WRAPPER_IRQ_CLEAR.EVENT.
  {
    Bench bench(FwProc::Mips);
    CHECK(bench.ok && bench.boot());
    bench.firmware.raise_firmware_irq();
    CHECK(bench.runtime.on_interrupt() && !bench.firmware.firmware_irq_raised());
    CHECK(bench.regs.writes_to(reg::kMipsWrapperIrqClear).back() == 1);
  }
  // Safety events on a ROGUEXE core with ECC RAMs: EVENT_CLEAR.SAFETY, SAFETY_EVENT_CLEAR with FAULT_FW | WATCHDOG_TIMEOUT, FAULT_FW_STATUS written back.
  {
    Bench bench(FwProc::RiscV, true);
    CHECK(bench.ok && bench.boot());
    bench.firmware.raise_safety((1u << 2) | (1u << 4) | (1u << 0), 0x10001);
    const size_t from = bench.regs.accesses().size();
    CHECK(bench.runtime.on_interrupt());
    CHECK(bench.runtime.safety_events_seen() == ((1u << 2) | (1u << 4)) && bench.runtime.fault_fw_status_seen() == 0x10001);
    CHECK(bench.firmware.fault_fw() == 0 && (bench.firmware.event_status() & (1u << 20)) == 0);
    CHECK(bench.firmware.safety_status() == 1);   // GPU_PAGE_FAULT is not one the host clears
    (void)from;
    CHECK(bench.regs.wrote_in_order({{reg::kEventClear, 1u << 20}, {reg::kSafetyEventClearRoguexe, 0x14}, {reg::kFaultFwClear, 0x10001}}));
    // A safety line that never clears: the loop is bounded.
    bench.regs.define(reg::kEventStatus).on_read([](uint64_t) { return uint64_t{1u << 20}; });
    const SafetyEvents events = handle_safety_events(bench.regs);
    CHECK(events.rounds == kSafetyMaxRounds);
  }
  // Without safety support the safety bit is not this driver's.
  {
    Bench bench(FwProc::RiscV, false);
    CHECK(bench.ok && bench.boot());
    bench.firmware.raise_safety(1u << 2);
    CHECK(!bench.runtime.on_interrupt());
    PvrRogueDeviceInfo info;
    CHECK(!safety_events_supported(info));
    info.set(Feature::Roguexe);
    CHECK(!safety_events_supported(info));
    info.set(Feature::WatchdogTimer);
    CHECK(safety_events_supported(info));
  }
  // clear_pending_interrupts (probe step 11) acknowledges what is left over.
  {
    Bench bench(FwProc::Meta);
    CHECK(bench.ok && bench.boot());
    bench.firmware.raise_firmware_irq();
    bench.runtime.clear_pending_interrupts();
    CHECK(!bench.firmware.firmware_irq_raised());
  }
}

// No interrupt line, no thread: the firmware only runs when the driver's wait loop polls.
void test_polling() {
  Bench bench(FwProc::Meta);
  CHECK(bench.ok && bench.boot());
  bench.firmware.auto_run = false;
  struct Context {
    FakePvrRogueFwProcessor* firmware;
    uint32_t polls = 0;
  } context{&bench.firmware};
  bench.runtime.set_poll_hook(PollHook{[](void* c) {
                                         Context* ctx = static_cast<Context*>(c);
                                         ++ctx->polls;
                                         ctx->firmware->process_kccb();
                                       },
                                       &context});
  CHECK(bench.runtime.send_and_wait(make_health_check_command(), kCommandTimeoutUs) == FwStatus::Ok);
  CHECK(context.polls >= 1);
}

void test_reinitialize() {
  Bench bench(FwProc::Meta, false, kTraceGroupMain);
  CHECK(bench.ok && bench.boot());
  for (uint32_t i = 0; i < 5; ++i) CHECK(bench.runtime.send_and_wait(make_health_check_command(), kCommandTimeoutUs) == FwStatus::Ok);
  bench.objects.trace_buffer(1).write32(400, 0xCAFE);
  bench.objects.trace_ctl().write32(fwif::RogueFwifTracebuf::tracebuf.offset, 77);   // the firmware's trace pointer
  bench.objects.sysdata().write(fwif::RogueFwifSysdata::hwr_state_flags, kHwrStateFwFault);
  CHECK(bench.objects.kccb_ctl().read32(0) == 5);
  bench.objects.reinitialize();
  // Offsets and every init value back; the boot flag cleared; the trace control and buffers untouched.
  CHECK(bench.objects.kccb_ctl().read32(0) == 0 && bench.objects.kccb_ctl().read32(0x80) == 0 && bench.objects.kccb_ctl().read32(0x84) == 127);
  CHECK(bench.objects.sysinit().read(fwif::RogueFwifSysinit::firmware_started) == 0 && bench.objects.sysinit().read(fwif::RogueFwifSysinit::marker_val) == 1);
  CHECK(bench.objects.osdata().read(fwif::RogueFwifOsdata::kccb_cmds_executed) == 0);
  CHECK(bench.objects.sysdata().read(fwif::RogueFwifSysdata::hwr_state_flags) == 0);
  CHECK(bench.objects.trace_buffer(1).read32(400) == 0xCAFE && bench.objects.trace_ctl().read32(fwif::RogueFwifTracebuf::tracebuf.offset) == 77);
  CHECK(bench.objects.trace_ctl().read(fwif::RogueFwifTracebuf::log_type) == (kTraceGroupMain | 1));
  bench.objects.set_trace_groups(0);
  CHECK(bench.objects.trace_ctl().read(fwif::RogueFwifTracebuf::log_type) == 0);
  // The firmware boots again from the re-initialised objects.
  bench.runtime.stopped();
  CHECK(bench.boot());
  CHECK(bench.runtime.send_and_wait(make_health_check_command(), kCommandTimeoutUs) == FwStatus::Ok);
  CHECK(bench.firmware.violations().empty());
}

void test_out_of_memory() {
  for (uint32_t n = 0;; ++n) {
    drivertest::DmaArena arena;
    PvrRogueDeviceInfo info = device_info(false);
    PvrRogueFirmwareHeap heap(arena);
    CHECK(heap.initialize(FirmwareProcessor::RiscV, 40) == FwMemoryError::None);
    const uint64_t live = arena.live_device_allocations();
    PvrRogueFwInit objects(arena);
    FwInitInputs inputs;
    inputs.info = &info;
    arena.fail_after(n, true);
    const FwMemoryError error = objects.create(heap, inputs);
    arena.clear_failures();
    if (error == FwMemoryError::None) {
      CHECK(n >= 19);   // 18 objects and the fault page (plus page tables)
      objects.destroy();
      heap.shutdown();
      CHECK(arena.live_device_allocations() == 0);
      break;
    }
    CHECK(error == FwMemoryError::OutOfMemory && !objects.created());
    // Nothing left but the heap's tables (page tables stay until shutdown) and nothing in the general part.
    CHECK(heap.object_count() == 0 && heap.general_free_bytes() == heap.layout().general_end);
    CHECK(arena.live_device_allocations() >= live);
    heap.shutdown();
    CHECK(arena.live_device_allocations() == 0);
    if (n > 64) {
      CHECK(false);
      break;
    }
  }
  // Without device information nothing is created.
  drivertest::DmaArena arena;
  PvrRogueFirmwareHeap heap(arena);
  CHECK(heap.initialize(FirmwareProcessor::Meta, 40) == FwMemoryError::None);
  PvrRogueFwInit objects(arena);
  CHECK(objects.create(heap, FwInitInputs{}) == FwMemoryError::NotReady);
  heap.shutdown();
}

}  // namespace

int main() {
  test_init_values(FwProc::Meta);
  test_init_values(FwProc::RiscV);
  test_init_values(FwProc::Mips);
  test_boot_wait();
  test_kccb(FwProc::Meta);
  test_kccb(FwProc::RiscV);
  test_kccb(FwProc::Mips);
  test_mmu_flush();
  test_fwccb(FwProc::Meta);
  test_fwccb(FwProc::Mips);
  test_interrupts();
  test_polling();
  test_reinitialize();
  test_out_of_memory();
  if (g_failed) {
    printf("PvrRogueFwRuntimeTest: %d failed\n", g_failed);
    return 1;
  }
  printf("PvrRogueFwRuntimeTest: all passed\n");
  return 0;
}
