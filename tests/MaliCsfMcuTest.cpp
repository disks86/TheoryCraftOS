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

// The MCU and the global interface (MaliCsfMcu, docs/Hardware/Arm/MaliValhallCsf.md 8.2, 8.4..8.7, 15.2, 16) against the firmware model of
// tests/FakeMaliCsfMcu.hpp, which reaches its memory only through AS0's page tables: boot as an exact register sequence and the global input it
// leaves, the timer encoding, a firmware that never boots, boots FATAL, publishes a bad layout or never acknowledges, the watchdog, halt / stop
// / fast and slow restart on interfaces with the HALT bit and with the STATE field, the halt / L2 power-off order with and without TITANHW_2922,
// fatal errors, CONFIG updates, the fwlog trace buffer (wrapping, a bad offset), the core dump, and an allocation failure at every index.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <memory>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeMaliCsfFirmwareImage.hpp"
#include "FakeMaliCsfGpu.hpp"
#include "FakeMaliCsfMcu.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfMcu.hpp"

using namespace hardware;
using namespace hardware::mali_csf;
using namespace drivertest;
namespace img = drivertest::mali_csf_image;

static std::atomic<int> g_failed{0};
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kG610 = 0xA8670000, kTtuxR0p1 = 0xB8020010;
constexpr uint64_t kTimerHz = 24'000'000;
constexpr uint32_t kBaseIrqMask = (1u << 2) | (1u << 8) | (1u << 1) | (1u << 3) | (1u << 10) | (1u << 26) | (1u << 27);

FakeMaliCsfGpu::Config gpu_config(uint32_t gpu_id) {
  FakeMaliCsfGpu::Config c;
  c.gpu_id = gpu_id;
  return c;
}

FakeMaliCsfMcu::Config firmware_config(uint32_t version) {
  FakeMaliCsfMcu::Config c;
  c.version = version;
  c.code_va = img::kCodeVa;
  c.core_dump_va = img::kCoreDumpVa;
  c.verbosity_va = img::kVerbosityVa;
  c.fwlog_vars_va = img::kFwlogSizeVa;
  return c;
}

McuConfig mcu_config() {
  McuConfig c;
  c.core_en_mask = 0x50005;
  c.system_timer_hz = kTimerHz;
  c.doorbells = (0x200000 - 0x80000) / 0x10000;
  return c;
}

struct Rig {
  Rig(DmaArena& a, uint32_t version = 0x0300'0000, uint32_t gpu_id = kG610, std::vector<uint8_t> file = img::image())
      : arena(a), gpu(gpu_config(gpu_id), &time), fw(gpu, time, firmware_config(version)), control(gpu.registers(), time, decode_gpu_id(gpu_id)),
        mmu(gpu.registers(), time, control, 0xFF, false), vm(a, false), loader(a), mcu(gpu.registers(), time, mmu, vm, loader, a, mcu_config()),
        image(std::move(file)) {
    ready = vm.initialize_mcu(48) == Status::Ok;
    FirmwareError error;
    ready = ready && loader.load(ConstByteView(image.data(), image.size()), vm, &error) == Status::Ok;
  }
  ~Rig() {
    if (vm.active_as() == 0) (void)mmu.disable(0);
    (void)mcu.shutdown();
    (void)loader.unload(vm);
  }
  DmaArena& arena;
  FakeDriverTime time;
  FakeMaliCsfGpu gpu;
  FakeMaliCsfMcu fw;
  MaliCsfGpuControl control;
  MaliCsfMmu mmu;
  MaliCsfVm vm;
  MaliCsfFirmwareLoader loader;
  MaliCsfMcu mcu;
  std::vector<uint8_t> image;
  bool ready = false;
  uint32_t glb_ack() const { return fw.shared(FakeMaliCsfMcu::kGlbOutput); }
  uint32_t glb_req() const { return fw.shared(FakeMaliCsfMcu::kGlbInput); }
};

bool no_violations(const Rig& rig) {
  for (const std::string& v : rig.fw.violations) printf("  firmware: %s\n", v.c_str());
  return rig.fw.violations.empty();
}

void test_timer_encoding() {
  CHECK(firmware_timer(800, kTimerHz, 0) == 19 && firmware_timer(10'000, kTimerHz, 0) == 235);
  CHECK(firmware_timer(1, 1'000'000, 0) == 1);   // ceil(1 / 1024)
  CHECK(firmware_timer(1024, 1'000'000, 0) == 1 && firmware_timer(1025, 1'000'000, 0) == 2);
  CHECK(firmware_timer(800, 0, 800'000'000) == (0x80000000u | 625));   // the core clock: bit 31
  CHECK(firmware_timer(800, kTimerHz, 800'000'000) == 19);              // the system timer wins
  CHECK(firmware_timer(800, 0, 0) == 0xFFFFFFFFu);
  CHECK(firmware_timer(~uint64_t{0}, kTimerHz, 0) == 0x7FFFFFFFu && firmware_timer(~uint64_t{0}, 0, 1) == 0xFFFFFFFFu);
  CHECK(firmware_timer(100'000'000'000ull, kTimerHz, 0) == 0x7FFFFFFFu);
  CHECK(kProgressTimer == 2560000);
}

void test_boot() {
  DmaArena arena;
  {
    Rig rig(arena);
    CHECK(rig.ready);
    CHECK(rig.mcu.ping() == Status::InvalidArgument && rig.mcu.halt() == Status::InvalidArgument);
    rig.gpu.registers().clear_log();
    const uint64_t start = rig.time.now_us();
    CHECK(rig.mcu.boot() == Status::Ok && rig.mcu.booted() && rig.mcu.layout_known() && no_violations(rig));
    CHECK(rig.mcu.boot() == Status::Busy);
    CHECK(rig.time.now_us() - start >= rig.fw.config().boot_delay_us && rig.time.now_us() - start < 2000);
    // 8.4 steps 1..3 in order: AS0 with the MCU VM, the JOB IRQs, AUTO.
    CHECK(rig.vm.active_as() == 0 && rig.gpu.read64(0x2400) == rig.vm.root());
    CHECK(rig.gpu.registers().wrote_in_order({{0x2418, 1}, {0x1004, 0xFFFFFFFF}, {0x1008, 0xFFFFFFFF}, {0x700, 2}, {0x80000, 1}}));
    CHECK(rig.fw.mcu_control_writes.size() == 1 && rig.fw.boots == 1 && rig.mcu.mcu_status() == kMcuStatusEnabled);
    CHECK(rig.gpu.registers().writes_to(0x1004).size() == 2 && rig.gpu.registers().writes_to(0x1004)[1] == (1u << 31));   // boot's interrupt cleared
    // The layout.
    const InterfaceLayout& l = rig.mcu.layout();
    CHECK(l.version == 0x0300'0000 && l.group_num == 8 && l.groups[7].stream_num == 8 && l.stream(7, 7).work_registers() == 96);
    CHECK(l.glb_input == FakeMaliCsfMcu::kGlbInput && l.glb_output == FakeMaliCsfMcu::kGlbOutput && !l.state_field());
    // 8.4 step 6: the global input as the firmware saw it at the CFG events.
    CHECK(rig.fw.glb.core_en_mask == 0x50005 && rig.fw.glb.poweroff_timer == 235 && rig.fw.glb.idle_timer == 19 && rig.fw.glb.progress_timer == 2560000);
    CHECK(rig.fw.glb.ack_irq_mask == kBaseIrqMask && (rig.fw.glb.req & 0x480) == 0x480);
    CHECK(rig.fw.doorbells[0] == 1 && ((rig.glb_req() ^ rig.glb_ack()) & 0x0000'FFFF) == 0);
    CHECK(rig.mcu.watchdog_armed() && !rig.mcu.watchdog_due());
    McuFatal fatal;
    CHECK(!rig.mcu.check_fatal(&fatal) && fatal.mcu_status == 1 && fatal.halt_status == 0);
    // Doorbells.
    CHECK(rig.mcu.ring_doorbell(5) == Status::Ok && rig.fw.doorbells[5] == 1 && rig.mcu.ring_doorbell(24) == Status::InvalidArgument);
  }
  CHECK(arena.live_device_allocations() == 0 && arena.live_heap_allocations() == 0);
}

void test_boot_state_interface() {
  DmaArena arena;
  Rig rig(arena, 0x0401'0000);
  CHECK(rig.mcu.boot() == Status::Ok && rig.mcu.layout().state_field());
  CHECK(rig.fw.glb.ack_irq_mask == (kBaseIrqMask | 0x7000));
}

void test_boot_failures() {
  DmaArena arena;
  {
    // Never boots: Timeout after 1 s, the MCU stopped and AS0 off again.
    Rig rig(arena);
    rig.fw.boot_never = true;
    const uint64_t start = rig.time.now_us();
    CHECK(rig.mcu.boot() == Status::Timeout && !rig.mcu.booted() && rig.vm.active_as() == -1);
    CHECK(rig.time.now_us() - start >= kBootTimeoutUs && rig.mcu.boot_mcu_status() == kMcuStatusDisabled);
    CHECK(rig.fw.mcu_control_writes.size() == 2 && rig.fw.mcu_control_writes[1] == 0 && (rig.gpu.registers().peek(0x1008) == 0));
    // It comes up the next time.
    rig.fw.boot_never = false;
    CHECK(rig.mcu.boot() == Status::Ok);
  }
  {
    Rig rig(arena);
    rig.fw.boot_fatal = true;
    const uint64_t start = rig.time.now_us();
    CHECK(rig.mcu.boot() == Status::FirmwareFatal && rig.time.now_us() - start < 10'000 && rig.mcu.boot_mcu_status() == kMcuStatusFatal);
    CHECK(rig.vm.active_as() == -1);
  }
  {
    // The global interrupt never comes (MCU_STATUS alone is not enough).
    Rig rig(arena);
    rig.gpu.registers().define(0x1000).on_read([](uint64_t v) { return v & 0x7FFFFFFFu; });
    CHECK(rig.mcu.boot() == Status::Timeout);
  }
  {
    // The interrupt routine took the bit first and handed it over.
    Rig rig(arena);
    rig.gpu.registers().define(0x1000).on_read([](uint64_t v) { return v & 0x7FFFFFFFu; });
    struct Ctx {
      Rig* rig;
    } ctx{&rig};
    rig.mcu.set_wait_hook(WaitHook{[](void* c) {
                                     Rig& r = *static_cast<Ctx*>(c)->rig;
                                     if (r.fw.status() == 1) r.mcu.note_global_interrupt();
                                   },
                                   &ctx});
    CHECK(rig.mcu.boot() == Status::Ok);
  }
  {
    // Never acknowledges the CFG requests: the ack wait's Timeout.
    Rig rig(arena);
    rig.fw.ignore_requests = true;
    CHECK(rig.mcu.boot() == Status::Timeout && !rig.mcu.booted() && rig.vm.active_as() == -1 && rig.mcu.layout_known());
  }
  {
    // A dead GPU.
    Rig rig(arena);
    rig.gpu.registers().set_dead(true);
    CHECK(rig.mcu.boot() != Status::Ok && !rig.mcu.booted() && rig.vm.active_as() == -1);
  }
  {
    // No doorbell page in the MMIO window.
    Rig rig(arena);
    McuConfig c = mcu_config();
    c.doorbells = 0;
    MaliCsfMcu mcu(rig.gpu.registers(), rig.time, rig.mmu, rig.vm, rig.loader, arena, c);
    CHECK(mcu.boot() == Status::InvalidArgument && rig.vm.active_as() == -1);
  }
  // Every layout rule the firmware can break.
  const FakeMaliCsfMcu::LayoutFault faults[] = {
      FakeMaliCsfMcu::LayoutFault::VersionZero,   FakeMaliCsfMcu::LayoutFault::GlbInputOutside, FakeMaliCsfMcu::LayoutFault::GroupNumLow,
      FakeMaliCsfMcu::LayoutFault::GroupNumHigh,  FakeMaliCsfMcu::LayoutFault::StreamNumLow,    FakeMaliCsfMcu::LayoutFault::StreamNumHigh,
      FakeMaliCsfMcu::LayoutFault::GroupMismatch, FakeMaliCsfMcu::LayoutFault::StreamMismatch,  FakeMaliCsfMcu::LayoutFault::Misaligned,
      FakeMaliCsfMcu::LayoutFault::CsOutputOutside};
  const InterfaceError wanted[] = {InterfaceError::NoVersion,      InterfaceError::BlockOutside,  InterfaceError::BadGroupCount,
                                   InterfaceError::BadGroupCount,  InterfaceError::BadStreamCount, InterfaceError::BadStreamCount,
                                   InterfaceError::GroupMismatch,  InterfaceError::StreamMismatch, InterfaceError::BlockOutside,
                                   InterfaceError::BlockOutside};
  for (size_t i = 0; i < sizeof(faults) / sizeof(faults[0]); ++i) {
    Rig rig(arena);
    rig.fw.layout_fault = faults[i];
    CHECK(rig.mcu.boot() == Status::BadFirmware && rig.mcu.interface_error() == wanted[i] && !rig.mcu.layout_known() && rig.vm.active_as() == -1);
    CHECK(rig.fw.mcu_control_writes.back() == 0);
  }
  // No firmware loaded.
  {
    FakeDriverTime time;
    FakeMaliCsfGpu gpu(gpu_config(kG610), &time);
    MaliCsfGpuControl control(gpu.registers(), time, decode_gpu_id(kG610));
    MaliCsfMmu mmu(gpu.registers(), time, control, 0xFF, false);
    MaliCsfVm vm(arena, false);
    CHECK(vm.initialize_mcu(48) == Status::Ok);
    MaliCsfFirmwareLoader loader(arena);
    MaliCsfMcu mcu(gpu.registers(), time, mmu, vm, loader, arena, mcu_config());
    CHECK(mcu.boot() == Status::InvalidArgument);
  }
  CHECK(arena.live_device_allocations() == 0);
}

void test_watchdog() {
  DmaArena arena;
  Rig rig(arena);
  CHECK(rig.mcu.boot() == Status::Ok);
  rig.time.advance(kWatchdogPeriodUs - 1);
  CHECK(!rig.mcu.watchdog_due());
  rig.time.advance(1);
  CHECK(rig.mcu.watchdog_due());
  const uint32_t rings = rig.fw.doorbells[0];
  CHECK(rig.mcu.ping() == Status::Ok && rig.fw.pings == 1 && rig.fw.doorbells[0] == rings + 1 && !rig.mcu.watchdog_due() && rig.mcu.watchdog_armed());
  rig.time.advance(kWatchdogPeriodUs);
  rig.fw.ignore_pings = true;
  const uint64_t start = rig.time.now_us();
  CHECK(rig.mcu.ping() == Status::Timeout && rig.time.now_us() - start >= kAckTimeoutUs && !rig.mcu.watchdog_armed() && !rig.mcu.watchdog_due());
}

void test_halt_restart(uint32_t version) {
  DmaArena arena;
  {
    Rig rig(arena, version);
    CHECK(rig.mcu.boot() == Status::Ok);
    CHECK(rig.mcu.halt() == Status::Ok && rig.mcu.halted_cleanly() && rig.mcu.mcu_status() == kMcuStatusHalt && !rig.mcu.watchdog_armed());
    if (version >= 0x0401'0000) CHECK((rig.glb_ack() & 0x7000) == 0x1000 && (rig.glb_ack() & 1) == 0);
    else CHECK((rig.glb_ack() & 1) == 1);
    CHECK(rig.mcu.stop() == Status::Ok && rig.mcu.mcu_status() == kMcuStatusDisabled && !rig.mcu.booted());
    CHECK(rig.gpu.registers().peek(0x1008) == 0);   // JOB IRQ masked
    // Fast restart: no reload, the halt request cleared first.
    bool fast = false;
    CHECK(rig.mcu.restart(true, &fast) == Status::Ok && fast && rig.mcu.fast_restarts() == 1 && rig.loader.reloads() == 0 && no_violations(rig));
    CHECK(rig.mcu.booted() && rig.mcu.watchdog_armed() && rig.fw.boots == 2 && rig.mcu.mcu_status() == kMcuStatusEnabled);
    CHECK(rig.mcu.restart(true, &fast) == Status::InvalidArgument);
    // An unclean halt: the restart is slow (every section reloaded).
    rig.fw.halt_never = true;
    CHECK(rig.mcu.halt() == Status::Timeout && !rig.mcu.halted_cleanly());
    rig.fw.halt_never = false;
    CHECK(rig.mcu.stop() == Status::Ok);
    CHECK(rig.mcu.restart(true, &fast) == Status::Ok && !fast && rig.mcu.slow_restarts() == 1 && rig.loader.reloads() == 1 && no_violations(rig));
    CHECK(rig.vm.active_as() == 0 && rig.mcu.booted());
    // A clean halt, but the fast restart fails: the slow one follows.
    CHECK(rig.mcu.halt() == Status::Ok && rig.mcu.stop() == Status::Ok);
    rig.fw.drop_boots = 1;
    CHECK(rig.mcu.restart(true, &fast) == Status::Ok && !fast && rig.mcu.slow_restarts() == 2 && rig.mcu.fast_restarts() == 1);
    // Fast not allowed (a reset): slow.
    CHECK(rig.mcu.halt() == Status::Ok && rig.mcu.stop() == Status::Ok);
    CHECK(rig.mcu.restart(false, &fast) == Status::Ok && !fast && rig.mcu.slow_restarts() == 3);
    // Both fail: the MCU is left stopped and AS0 off.
    CHECK(rig.mcu.halt() == Status::Ok && rig.mcu.stop() == Status::Ok);
    rig.fw.boot_never = true;
    CHECK(rig.mcu.restart(true, &fast) == Status::Timeout && !rig.mcu.booted() && rig.vm.active_as() == -1);
    rig.fw.boot_never = false;
    CHECK(rig.mcu.restart(true, &fast) == Status::Ok && !fast);
    // A stop that never completes is counted and reported.
    rig.fw.stop_never = true;
    CHECK(rig.mcu.stop() == Status::Timeout && rig.mcu.stop_timeouts() == 1);
  }
  CHECK(arena.live_device_allocations() == 0);
}

struct StepCounter {
  uint32_t calls = 0;
  std::vector<uint64_t>* order = nullptr;
  RegisterModel* model = nullptr;
};
Status count_step(void* context) {
  auto* s = static_cast<StepCounter*>(context);
  ++s->calls;
  if (s->model) s->model->poke(0x3FFC, s->calls);   // (a marker for the order checks: nothing reads it)
  return Status::Ok;
}

void test_power_off_order() {
  DmaArena arena;
  // Without TITANHW_2922: halt, MCU stop, the MMU step, L2 off.
  {
    Rig rig(arena, 0x0300'0000, kG610);
    MaliCsfPowerOps power(decode_gpu_id(kG610), rig.control, nullptr, L2Config{});
    CHECK(!power.mcu_disable_after_l2_off());
    CHECK(power.l2_power_on() == Status::Ok && rig.mcu.boot() == Status::Ok);
    rig.gpu.registers().clear_log();
    StepCounter step;
    CHECK(rig.mcu.halt_and_power_off(power, PowerStep{count_step, &step}) == Status::Ok && step.calls == 1 && rig.mcu.halted_cleanly());
    CHECK(rig.gpu.registers().wrote_in_order({{0x700, 0}, {0x1E0, 1}}) && !rig.gpu.registers().wrote_in_order({{0x1E0, 1}, {0x700, 0}}));
    CHECK((rig.gpu.read64(FakeMaliCsfGpu::kL2Ready) & 1) == 0 && rig.mcu.mcu_status() == kMcuStatusDisabled && rig.gpu.soft_resets == 0);
    bool fast = false;
    CHECK(power.l2_power_on() == Status::Ok && rig.mcu.restart(true, &fast) == Status::Ok && fast);
  }
  // With it (tTUx r0p1): MCU_CONTROL = 0 only after the L2 is off.
  {
    Rig rig(arena, 0x0300'0000, kTtuxR0p1);
    MaliCsfPowerOps power(decode_gpu_id(kTtuxR0p1), rig.control, nullptr, L2Config{});
    CHECK(power.mcu_disable_after_l2_off());
    CHECK(power.l2_power_on() == Status::Ok && rig.mcu.boot() == Status::Ok);
    rig.gpu.registers().clear_log();
    CHECK(rig.mcu.halt_and_power_off(power, PowerStep{}) == Status::Ok);
    CHECK(rig.gpu.registers().wrote_in_order({{0x1E0, 1}, {0x700, 0}}) && !rig.gpu.registers().wrote_in_order({{0x700, 0}, {0x1E0, 1}}));
    CHECK(rig.mcu.mcu_status() == kMcuStatusDisabled);
  }
  // An unclean halt: a soft reset instead of the L2 power-off; every step still runs and the halt's failure comes back.
  {
    Rig rig(arena);
    MaliCsfPowerOps power(decode_gpu_id(kG610), rig.control, nullptr, L2Config{});
    CHECK(power.l2_power_on() == Status::Ok && rig.mcu.boot() == Status::Ok);
    rig.fw.halt_never = true;
    StepCounter step;
    CHECK(rig.mcu.halt_and_power_off(power, PowerStep{count_step, &step}) == Status::Timeout && step.calls == 1 && rig.gpu.soft_resets == 1);
    CHECK(!rig.mcu.halted_cleanly() && rig.mcu.mcu_status() == kMcuStatusDisabled);
    rig.fw.halt_never = false;
    // The next restart is a slow one.
    bool fast = true;
    CHECK(power.l2_power_on() == Status::Ok && rig.mcu.restart(true, &fast) == Status::Ok && !fast);
  }
}

void test_fatal() {
  DmaArena arena;
  Rig rig(arena);
  McuFatal f;
  CHECK(!rig.mcu.check_fatal(&f) && f.mcu_status == 0);   // (before boot: only MCU_STATUS)
  CHECK(rig.mcu.boot() == Status::Ok);
  rig.fw.inject_fatal(0x4E, 0x1122'3344'5566'7788ull, true, true);
  CHECK(rig.mcu.check_fatal(&f) && f.fatal && f.mcu_status == kMcuStatusFatal && f.glb_fatal && f.halt_status == 0x4E && f.fatal_info == 0x1122'3344'5566'7788ull);
  // halt_status alone (a watchdog) is fatal too.
  Rig other(arena);
  CHECK(other.mcu.boot() == Status::Ok);
  other.fw.inject_fatal(0x4F, 0, false, false);
  CHECK(other.mcu.check_fatal(&f) && !f.glb_fatal && f.mcu_status == kMcuStatusEnabled && f.halt_status == 0x4F);
}

void test_config() {
  DmaArena arena;
  Rig rig(arena);
  bool restart = true;
  uint32_t value = 0;
  CHECK(rig.mcu.read_config("Log verbosity", &value) == Status::Ok && value == img::kVerbosityInitial);
  // Before boot: written now, read by the firmware at boot.
  CHECK(rig.mcu.set_config("Log verbosity", 2, &restart) == Status::Ok && !restart && rig.fw.fwcfg_updates == 0);
  CHECK(rig.mcu.set_config("Log verbosity", 4, &restart) == Status::InvalidArgument && rig.mcu.set_config("nope", 1, &restart) == Status::NotFound);
  CHECK(rig.mcu.read_config("nope", &value) == Status::NotFound);
  CHECK(rig.mcu.boot() == Status::Ok);
  uint32_t seen = 0;
  CHECK(rig.fw.read_word(img::kVerbosityVa, &seen) && seen == 2);   // the firmware's view through AS0
  // UPDATE entry while running: FWCFG_UPDATE.
  CHECK(rig.mcu.set_config("Log verbosity", 3, &restart) == Status::Ok && !restart && rig.fw.fwcfg_updates == 1);
  CHECK(rig.fw.verbosity_at_update.size() == 1 && rig.fw.verbosity_at_update[0] == 3);
  // Not UPDATE: needs a restart; kept over the slow one's reload.
  CHECK(rig.mcu.set_config("WA_CFG0", 0xABCD, &restart) == Status::Ok && restart && rig.fw.fwcfg_updates == 1);
  CHECK(rig.mcu.halt() == Status::Ok && rig.mcu.stop() == Status::Ok);
  bool fast = true;
  CHECK(rig.mcu.restart(false, &fast) == Status::Ok && !fast);
  CHECK(rig.fw.read_word(img::kWaCfgVa, &seen) && seen == 0xABCD && rig.fw.read_word(img::kVerbosityVa, &seen) && seen == 3);
  // The firmware never acknowledges FWCFG_UPDATE.
  rig.fw.ignore_requests = true;
  CHECK(rig.mcu.set_config("Log verbosity", 1, &restart) == Status::Timeout);
}

void test_trace() {
  DmaArena arena;
  Rig rig(arena);
  const uint32_t enable[2] = {0xFF, 0x1};
  CHECK(rig.mcu.setup_trace_buffer("nope", 4, {}) == Status::NotFound);
  CHECK(rig.mcu.setup_trace_buffer("fwlog", 0, {}) == Status::InvalidArgument && rig.mcu.setup_trace_buffer("fwlog", 1025, {}) == Status::InvalidArgument);
  CHECK(rig.mcu.setup_trace_buffer("fwlog", 4, ArrayView<const uint32_t>(enable, 1)) == Status::InvalidArgument);
  uint32_t bytes = 99;
  uint8_t out[64];
  CHECK(rig.mcu.read_trace("fwlog", ByteView(out, sizeof(out)), &bytes) == Status::NotFound && bytes == 0);
  CHECK(rig.mcu.setup_trace_buffer("fwlog", 4, ArrayView<const uint32_t>(enable, 2)) == Status::Ok);
  CHECK(rig.mcu.setup_trace_buffer("fwlog", 4, {}) == Status::Busy);
  CHECK(rig.mcu.boot() == Status::Ok && no_violations(rig));
  CHECK(rig.mcu.setup_trace_buffer("fwlog", 4, {}) == Status::Busy);
  CHECK(rig.fw.trace_described && rig.fw.trace.size == 4 * 4096 && rig.fw.trace.enable[0] == 0xFF && rig.fw.trace.enable[1] == 1);
  CHECK(rig.mcu.read_trace("fwlog", ByteView(out, sizeof(out)), &bytes) == Status::Ok && bytes == 0);
  CHECK(rig.fw.write_log("hello, host"));
  CHECK(rig.mcu.read_trace("fwlog", ByteView(out, 5), &bytes) == Status::Ok && bytes == 5 && memcmp(out, "hello", 5) == 0);
  CHECK(rig.mcu.read_trace("fwlog", ByteView(out, sizeof(out)), &bytes) == Status::Ok && bytes == 6 && memcmp(out, ", host", 6) == 0);
  // Wrapping: fill to 3 bytes before the end, then write across it.
  const uint32_t size = rig.fw.trace.size;
  std::vector<uint8_t> big(size);
  CHECK(rig.fw.write_log(std::string(size - 11 - 3, 'a')));
  uint32_t drained = 0;
  for (int i = 0; i < 100 && drained < size - 14; ++i) {
    CHECK(rig.mcu.read_trace("fwlog", ByteView(big.data(), big.size()), &bytes) == Status::Ok);
    drained += bytes;
    if (bytes == 0) break;
  }
  CHECK(drained == size - 14 && big[0] == 'a');
  CHECK(rig.fw.write_log("wrap-around"));
  CHECK(rig.mcu.read_trace("fwlog", ByteView(out, sizeof(out)), &bytes) == Status::Ok && bytes == 11 && memcmp(out, "wrap-around", 11) == 0);
  // The enable bitmap changes through FWCFG_UPDATE (the entry has UPDATE).
  const uint32_t more[2] = {0xF0F0, 0};
  bool restart = true;
  CHECK(rig.mcu.set_trace_enable("fwlog", ArrayView<const uint32_t>(more, 2), &restart) == Status::Ok && !restart && rig.fw.trace.enable[0] == 0xF0F0);
  CHECK(rig.mcu.set_trace_enable("fwlog", ArrayView<const uint32_t>(more, 1), &restart) == Status::InvalidArgument);
  CHECK(rig.mcu.set_trace_enable("nope", ArrayView<const uint32_t>(more, 2), &restart) == Status::NotFound);
  // A firmware offset outside the buffer.
  CHECK(rig.fw.write_word(rig.fw.trace.insert_va, size));
  CHECK(rig.mcu.read_trace("fwlog", ByteView(out, sizeof(out)), &bytes) == Status::BadFirmware && bytes == 0);
  // shutdown() refuses while AS0 is active.
  CHECK(rig.mcu.shutdown() == Status::Busy);
}

// An allocation failure at every index of the trace-buffer setup: OutOfMemory, and once everything is torn down nothing is left allocated.
void test_trace_allocation_failures() {
  bool reached_ok = false;
  for (uint32_t n = 0; n < 64 && !reached_ok; ++n) {
    DmaArena arena;
    {
      Rig rig(arena);
      CHECK(rig.ready);
      arena.fail_after(n);
      const Status s = rig.mcu.setup_trace_buffer("fwlog", 4, {});
      arena.clear_failures();
      if (s == Status::Ok) {
        reached_ok = true;
        CHECK(rig.mcu.boot() == Status::Ok && rig.fw.trace_described);
      } else {
        CHECK(s == Status::OutOfMemory);
        // A retry works and boots.
        CHECK(rig.mcu.setup_trace_buffer("fwlog", 4, {}) == Status::Ok && rig.mcu.boot() == Status::Ok && rig.fw.trace_described && no_violations(rig));
      }
    }
    CHECK(arena.live_device_allocations() == 0 && arena.live_heap_allocations() == 0);
  }
  CHECK(reached_ok);
}

// A trace setup that fails after the data buffer was mapped (the entry's data variable lies outside every section) while the MCU's AS gets stuck at
// each AS command in turn: memory whose unmap (or map) found the MMU stuck is kept, never given back while the GPU may still reach it, and goes at
// shutdown(); with a healthy MMU everything is given back at once.
void test_trace_setup_stuck() {
  img::ImageBuilder builder;
  builder.fwlog_data_va = 0x7FF0'0000;
  const std::vector<uint8_t> bad = builder.build();
  bool kept_buffer = false, kept_pages = false;
  for (uint32_t n = 0; n <= 12; ++n) {
    DmaArena arena;
    {
      Rig rig(arena, 0x0300'0000, kG610, bad);
      CHECK(rig.ready && rig.mmu.enable(0, rig.vm) == Status::Ok);
      const uint64_t before = arena.live_device_allocations();
      rig.gpu.as_stuck_at_command = n;
      const Status s = rig.mcu.setup_trace_buffer("fwlog", 4, {});
      CHECK(s == Status::BadFirmware || s == Status::MmuStuck);
      const uint32_t stale = rig.mcu.stale_trace_buffers();
      CHECK(stale <= 1);
      kept_buffer |= stale == 1;
      kept_pages |= rig.mcu.trace_pages_kept();
      if (n == 0) {
        // Healthy: the data buffer is given back, only the shared extract and insert pages stay (mapped, for the next setup).
        CHECK(s == Status::BadFirmware && stale == 0 && !rig.mcu.trace_pages_kept() && arena.live_device_allocations() <= before + 2);
      }
      // A stale buffer is still allocated: every device allocation made by the setup is accounted for by what is kept.
      if (stale == 1) CHECK(arena.live_device_allocations() >= before + 1);
      rig.gpu.as_stuck = false;
      rig.gpu.as_stuck_at_command = 0;
      CHECK(rig.mmu.disable(0) == Status::Ok);
      CHECK(rig.mcu.shutdown() == Status::Ok && rig.mcu.stale_trace_buffers() == 0 && !rig.mcu.trace_pages_kept());
    }
    CHECK(arena.live_device_allocations() == 0 && arena.live_heap_allocations() == 0);
  }
  CHECK(kept_buffer && kept_pages);
}

void test_core_dump() {
  DmaArena arena;
  {
    Rig rig(arena);
    McuCoreDump dump;
    CHECK(rig.mcu.core_dump(&dump) == Status::InvalidArgument);
    CHECK(rig.mcu.boot() == Status::Ok);
    CHECK(rig.mcu.core_dump(&dump) == Status::Ok && dump.status == 1 && dump.registers[0] == 0x1000 && dump.registers[13] == 0x100D &&
          dump.registers[15] == 0x100F);
    CHECK((rig.fw.shared(FakeMaliCsfMcu::kGlbInput + 0xFFC) >> 24) == 1);
    rig.fw.core_dump_invalid = true;
    CHECK(rig.mcu.core_dump(&dump) == Status::BadFirmware);
    rig.fw.ignore_debug = true;
    CHECK(rig.mcu.core_dump(&dump) == Status::Timeout);
  }
  {
    img::ImageBuilder b;
    b.core_dump_version = 0x0002;
    Rig rig(arena, 0x0300'0000, kG610, b.build());
    McuCoreDump dump;
    CHECK(rig.ready && rig.mcu.boot() == Status::Ok && rig.mcu.core_dump(&dump) == Status::Unsupported);
  }
  {
    img::ImageBuilder b;
    b.with_core_dump = false;
    Rig rig(arena, 0x0300'0000, kG610, b.build());
    McuCoreDump dump;
    CHECK(rig.ready && rig.mcu.boot() == Status::Ok && rig.mcu.core_dump(&dump) == Status::NotFound);
  }
}

// The unit's own window over memory and a caller-provided one behave the same.
void test_external_window() {
  DmaArena arena;
  Rig rig(arena);
  MaliCsfInterfaceWindow window(rig.loader.shared_view());
  rig.mcu.set_interface_window(&window);
  CHECK(rig.mcu.boot() == Status::Ok && &rig.mcu.window() == &window && rig.mcu.ping() == Status::Ok);
}

}  // namespace

int main() {
  test_timer_encoding();
  test_boot();
  test_boot_state_interface();
  test_boot_failures();
  test_watchdog();
  test_halt_restart(0x0300'0000);
  test_halt_restart(0x0401'0000);
  test_power_off_order();
  test_fatal();
  test_config();
  test_trace();
  test_trace_allocation_failures();
  test_trace_setup_stuck();
  test_core_dump();
  test_external_window();
  if (g_failed) {
    printf("MaliCsfMcuTest: %d failures\n", g_failed.load());
    return 1;
  }
  printf("MaliCsfMcuTest: all passed\n");
  return 0;
}
