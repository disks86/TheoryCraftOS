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

// The PowerVR Rogue device as a whole (PvrRogueDevice, PvrRogueFwImage, PvrRoguePower, PvrRogueRegistration) on the board of
// tests/FakePvrRogueBoard.hpp: the probe of section 7 for the three supported cores and a META core, the image objects, the start failures (power,
// BVNC, firmware, clock, boot, memory running out at every allocation) with everything undone, the interrupt and polled paths, runtime PM and the
// POW handshakes of section 15 (refusals, timeouts), suspend and resume, the watchdog, soft and hard reset, the failed MMU flush and the lost device,
// and the registry path with its status texts. With tests/KernelStubs.cpp and src/Kernel/Sync.cpp: no thread, every wait on the virtual clock.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>
#include "FakePvrRogueBoard.hpp"
#include "FakePvrRogueStreamBuilder.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueQuery.hpp"
#include "Hardware/GraphicsProcessingUnit/Common/ShaderBackend.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueRegisters.hpp"

using namespace hardware;
using namespace hardware::pvr_rogue;
using pvrtest::BoardCore;
using pvrtest::PvrRogueBoard;

namespace hardware::pvr_rogue {
void register_pvr_rogue(driver::DriverRegistry& registry);
}

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

struct Rig {
  PvrRogueBoard board;
  PvrRoguePower power;
  PvrRogueDevice device;
  explicit Rig(BoardCore core = BoardCore::Bxs, bool with_resources = true)
      : board(core), power(with_resources ? &board.resources : nullptr, board.node(), board.time), device(board.arena) {
    if (!with_resources) board.regs.set_dead(false);   // (the firmware left it powered)
  }
  PvrRogueDeviceConfig config() {
    PvrRogueDeviceConfig c;
    c.registers = &board.regs;
    c.register_physical = PvrRogueBoard::kRegisterBase;
    c.time = &board.time;
    c.power = &power;
    c.firmware = &board.firmware_source;
    c.interrupts = &board.lines;
    c.has_interrupt = true;
    c.interrupt = PvrRogueBoard::kInterrupt;
    return c;
  }
  bool clean() const { return board.firmware.violations().empty() && board.regs.violations().empty() && board.resources.unbalanced == 0; }
  void dump() const {
    for (const std::string& v : board.firmware.violations()) printf("  firmware: %s\n", v.c_str());
    for (const auto& v : board.regs.violations()) printf("  registers: %s\n", v.c_str());
  }
};

uint32_t count_commands(const pvrtest::FakePvrRogueFwProcessor& fw, uint32_t type, int32_t word8 = -1, int32_t word12 = -1) {
  uint32_t n = 0;
  for (const auto& c : fw.commands) {
    if (c.type != type) continue;
    uint32_t w8, w12;
    memcpy(&w8, c.bytes.data() + 8, 4);
    memcpy(&w12, c.bytes.data() + 12, 4);
    n += (word8 < 0 || w8 == uint32_t(word8)) && (word12 < 0 || w12 == uint32_t(word12));
  }
  return n;
}
constexpr uint32_t kPow = 0x2ABC0000u | 107, kHealth = 0x2ABC0000u | 115, kMmu = 0x2ABC0000u | 102;

// --- Probe.

void test_start_cores() {
  for (BoardCore core : {BoardCore::Bxs, BoardCore::Axe, BoardCore::Bxm}) {
    Rig rig(core);
    CHECK(rig.device.start(rig.config()) == DeviceError::None);
    CHECK(rig.device.started() && rig.device.powered() && rig.device.interrupt_driven());
    CHECK(rig.board.firmware.booted() && rig.board.firmware.boots() == 1);
    CHECK(rig.device.bvnc().packed() == pvrtest::board_bvnc(core));
    CHECK(rig.device.core_clock_hz() == PvrRogueBoard::kCoreClockHz);
    CHECK(rig.board.lines.attached(PvrRogueBoard::kInterrupt) == 1);
    CHECK(!rig.device.watchdog_armed());   // section 7 step 12: not at probe
    CHECK(rig.clean());
    if (!rig.clean()) rig.dump();
    // Section 4: domains a, b ..., then core, sys, mem, then the reset released (asserted first, at configure()).
    if (core == BoardCore::Bxs) CHECK(rig.board.log.in_order({"power_on gpu@fd00000 a", "power_on gpu@fd00000 b", "clock_enable gpu@fd00000 core"}));
    if (core == BoardCore::Bxm)
      CHECK(rig.board.log.in_order({"reset_assert gpu@fd00000 ", "power_on gpu@fd00000 ", "clock_enable gpu@fd00000 core", "clock_enable gpu@fd00000 sys",
                                    "clock_enable gpu@fd00000 mem", "reset_release gpu@fd00000 "}));
    if (core == BoardCore::Bxm && g_failed) rig.board.log.dump();
    if (core != BoardCore::Bxs) {
      // MIPS: the remap windows point at the boot code, boot data and exception code inside the image objects.
      const PvrRogueFwImage& image = rig.device.image();
      CHECK((rig.board.regs.peek(reg::kMipsAddrRemap1Config2) & 0xFF'FFFF'F000ull) == image.code().physical() + 0x8000);
      CHECK((rig.board.regs.peek(reg::kMipsAddrRemap2Config2) & 0xFF'FFFF'F000ull) == image.data().physical() + 0x1000);
      CHECK((rig.board.regs.peek(reg::kMipsAddrRemap3Config2) & 0xFF'FFFF'F000ull) == image.code().physical() + 0x9000);
      CHECK(image.data().offset() == 0x10000);   // base_addr & (heap_size - 1) of MIPS_PRIVATE_DATA
      CHECK(image.code().offset() == 0);
      // The ELF segment and the boot data are in the objects (and in the saved copies).
      CHECK(image.code().read8(0) == 0x11 && image.code().read8(0x8000) == 0x22 && image.data().read8(0x100) == 0x44);
      CHECK(image.saved(SectionType::Code).size() == image.code().size());
    } else {
      const PvrRogueFwImage& image = rig.device.image();
      CHECK(rig.board.regs.peek(0x3060) == (image.code().gpu_address() | (0x2000ull << 44) | (1ull << 60)));
      CHECK(image.code().read8(0) == 0xB0 && image.code().read8(0x3000) == 0xC0);
      // RISC-V boot data: the coremem objects' addresses at the start of the data object.
      CHECK(image.data().read64(0) == image.object(SectionType::CorememCode).gpu_address());
      CHECK(image.data().read32(0x14) == image.coremem_data_fw_address() && image.coremem_data_fw_address() != 0);
      CHECK(image.data().read8(0x100) == 0xD0);
    }
    rig.device.stop();
    CHECK(rig.board.resources.all_off());
    CHECK(rig.board.lines.attached(PvrRogueBoard::kInterrupt) == 0);
    CHECK(rig.board.arena.live_device_allocations() == 0);
    CHECK(rig.clean());
  }
}

void test_meta_and_unsupported() {
  {
    Rig rig(BoardCore::Meta);
    CHECK(rig.device.start(rig.config()) == DeviceError::UnsupportedCore);
    CHECK(rig.board.resources.all_off() && rig.board.arena.live_device_allocations() == 0 && rig.board.arena.live_heap_allocations() == 0);
  }
  {
    Rig rig(BoardCore::Meta);
    PvrRogueDeviceConfig config = rig.config();
    config.experimental = true;
    CHECK(rig.device.start(config) == DeviceError::None);
    CHECK(rig.device.processor() == FirmwareProcessor::Meta && rig.board.firmware.booted());
    // The boot-configuration list at code + 512 starts with (SYSC_JTAG_THREAD, PRIV_EN).
    CHECK(rig.device.image().code().read32(512) == kMetaSyscJtagThreadAddress && rig.device.image().code().read32(516) == kMetaJtagPrivEn);
    CHECK(rig.device.image().code().read8(0x1000) == 1);
    CHECK(rig.clean());
    if (!rig.clean()) rig.dump();
    // META stop reads TxVECINT_BHALT through the slave port; autosuspend goes through it.
    rig.board.time.advance(kAutosuspendUs);
    rig.device.poll();
    CHECK(!rig.device.powered() && rig.board.resources.all_off());
    CHECK(rig.device.acquire() == DeviceError::None && rig.board.firmware.boots() == 2);
    rig.device.release();
    CHECK(rig.clean());
  }
}

// Every failure of start() leaves nothing on and nothing allocated.
void expect_undone(Rig& rig, uint64_t heap_before) {
  CHECK(rig.board.resources.all_off());
  CHECK(rig.board.resources.unbalanced == 0);
  CHECK(rig.board.lines.attached(PvrRogueBoard::kInterrupt) == 0);
  CHECK(rig.board.arena.live_device_allocations() == 0);
  CHECK(rig.board.arena.live_heap_allocations() == heap_before);
  CHECK(!rig.device.started());
}

void test_start_failures() {
  {  // No firmware file.
    Rig rig;
    const uint64_t heap = rig.board.arena.live_heap_allocations();
    driver::MemoryFirmwareSource empty(ArrayView<const driver::MemoryFirmwareSource::Image>{});
    PvrRogueDeviceConfig config = rig.config();
    config.firmware = &empty;
    CHECK(rig.device.start(config) == DeviceError::NoFirmware);
    CHECK(rig.device.firmware_name().view().equals("powervr/rogue_36.53.104.796_v1.fw"));
    expect_undone(rig, heap);
    config.firmware = nullptr;
    CHECK(rig.device.start(config) == DeviceError::NoFirmware);
    expect_undone(rig, heap);
  }
  {  // A file that is not open source (flags bit 0 clear in the last block).
    Rig rig;
    const uint64_t heap = rig.board.arena.live_heap_allocations();
    rig.board.file[rig.board.file.size() - 4096 + 0x1C] = 0;
    CHECK(rig.device.start(rig.config()) == DeviceError::BadFirmware);
    CHECK(rig.device.firmware_error() == FirmwareError::NotOpenSource);
    expect_undone(rig, heap);
  }
  {  // The firmware never boots: 5 s, then stopped, held in reset.
    Rig rig;
    const uint64_t heap = rig.board.arena.live_heap_allocations();
    rig.board.firmware.never_boot = true;
    const uint64_t before = rig.board.time.now_us();
    CHECK(rig.device.start(rig.config()) == DeviceError::BootTimeout);
    CHECK(rig.board.time.now_us() - before >= kFirmwareBootTimeoutUs);
    expect_undone(rig, heap);
  }
  {  // Power: each resource failing, and the rest undone.
    for (const char* step : {"power_on/a", "power_on/b", "clock_enable/core", "reset_release/"}) {
      Rig rig(std::string(step) == "reset_release/" ? BoardCore::Bxm : BoardCore::Bxs);
      const uint64_t heap = rig.board.arena.live_heap_allocations();
      const std::string s(step);
      rig.board.resources.fail(s.substr(0, s.find('/')), s.substr(s.find('/') + 1), driver::ResourceStatus::Failed);
      CHECK(rig.device.start(rig.config()) == DeviceError::NoPower);
      CHECK(rig.device.power_error() == PowerError::ResourceFailed);
      expect_undone(rig, heap);
    }
  }
  {  // The core clock rate unknown.
    Rig rig;
    const uint64_t heap = rig.board.arena.live_heap_allocations();
    rig.board.resources.set_rate(rig.board.node(), "core", 0);
    CHECK(rig.device.start(rig.config()) == DeviceError::NoClockRate);
    expect_undone(rig, heap);
  }
  {  // A register window below 64 KiB.
    Rig rig;
    drivertest::RegisterModel small("small", 0x8000);
    PvrRogueDeviceConfig config = rig.config();
    config.registers = &small;
    CHECK(rig.device.start(config) == DeviceError::BadConfig);
  }
  // Memory running out at every allocation of start().
  for (BoardCore core : {BoardCore::Bxs, BoardCore::Axe}) {
    bool started = false;
    for (uint32_t n = 0; n < 400 && !started; ++n) {
      Rig rig(core);
      const uint64_t heap = rig.board.arena.live_heap_allocations();
      rig.board.arena.fail_after(n);
      const DeviceError error = rig.device.start(rig.config());
      rig.board.arena.clear_failures();
      if (error == DeviceError::None) {
        started = true;
        CHECK(rig.clean());
        rig.device.stop();
        CHECK(rig.board.arena.live_device_allocations() == 0 && rig.board.arena.live_heap_allocations() == heap);
        break;
      }
      CHECK(error == DeviceError::OutOfMemory || error == DeviceError::NoFirmware);   // (the firmware file is read into allocated memory too)
      if (error != DeviceError::OutOfMemory && error != DeviceError::NoFirmware) printf("  allocation %u: %s\n", n, device_error_name(error));
      expect_undone(rig, heap);
    }
    CHECK(started);
  }
}

// --- Interrupts.

void test_interrupts() {
  {  // The line: a FWCCB command raised, the deferred work pumped by poll().
    Rig rig;
    CHECK(rig.device.start(rig.config()) == DeviceError::None);
    CHECK(rig.device.acquire() == DeviceError::None);
    CHECK(rig.board.firmware.push_fwccb(0x2ABC0000u | 105));   // CONTEXT_RESET_NOTIFICATION
    rig.board.raise();
    CHECK(rig.board.lines.unhandled(PvrRogueBoard::kInterrupt) == 0);
    CHECK(!rig.board.firmware.firmware_irq_raised());   // acknowledged by the fast routine
    rig.device.poll();
    CHECK(rig.device.statistics().context_resets == 1);
    // A raise with nothing pending is not this device's.
    rig.board.raise();
    CHECK(rig.board.lines.unhandled(PvrRogueBoard::kInterrupt) == 1);
    rig.device.release();
    rig.device.stop();
  }
  {  // No line: polled.
    Rig rig;
    rig.board.lines.refuse_attach = true;
    CHECK(rig.device.start(rig.config()) == DeviceError::None);
    CHECK(!rig.device.interrupt_driven());
    CHECK(rig.device.acquire() == DeviceError::None);
    CHECK(rig.board.firmware.push_fwccb(0x2ABC0000u | 107));   // UPDATE_STATS (ignored, counted)
    rig.device.poll();
    CHECK(!rig.board.firmware.firmware_irq_raised());
    CHECK(rig.device.statistics().fwccb_other == 1);
    rig.device.release();
    rig.device.stop();
    CHECK(rig.clean());
  }
}

// --- Power (section 15).

void test_runtime_pm() {
  Rig rig;
  CHECK(rig.device.start(rig.config()) == DeviceError::None);
  // Not before 50 ms.
  rig.board.time.advance(kAutosuspendUs - 10);
  rig.device.poll();
  CHECK(rig.device.powered());
  // Not while the firmware is busy (pow_state ON).
  rig.board.firmware.busy = true;
  rig.board.firmware.fw_write32(rig.board.firmware.sysdata_fw(), fwif::RogueFwifSysdata::pow_state.offset, 1);
  rig.board.time.advance(100);
  rig.device.poll();
  CHECK(rig.device.powered());
  rig.board.firmware.busy = false;
  rig.board.firmware.fw_write32(rig.board.firmware.sysdata_fw(), fwif::RogueFwifSysdata::pow_state.offset, 3);
  rig.device.poll();
  CHECK(!rig.device.powered());
  CHECK(rig.device.statistics().autosuspends == 1);
  // The POW sequence: FORCED_IDLE_REQ / FORCE_IDLE, then OFF_REQ forced.
  CHECK(count_commands(rig.board.firmware, kPow, 2, 1) == 1 && count_commands(rig.board.firmware, kPow, 1, -1) == 1);
  CHECK(rig.board.resources.all_off());
  CHECK(rig.board.lines.attached(PvrRogueBoard::kInterrupt) == 0);   // no handler on an unpowered core
  // acquire() brings it back: power on, start, boot, watchdog.
  CHECK(rig.device.acquire() == DeviceError::None);
  CHECK(rig.device.powered() && rig.board.firmware.boots() == 2 && rig.device.watchdog_armed());
  CHECK(rig.board.lines.attached(PvrRogueBoard::kInterrupt) == 1);
  // Held: no autosuspend.
  rig.board.time.advance(10 * kAutosuspendUs);
  rig.device.poll();
  CHECK(rig.device.powered());
  rig.device.release();
  rig.board.time.advance(kAutosuspendUs);
  rig.device.poll();
  CHECK(!rig.device.powered() && rig.device.statistics().autosuspends == 2);
  CHECK(rig.clean());
  if (!rig.clean()) rig.dump();
  rig.device.stop();
}

void test_power_refusals() {
  {  // OFF refused: CANCEL_FORCED_IDLE, the core stays on.
    Rig rig;
    CHECK(rig.device.start(rig.config()) == DeviceError::None);
    rig.board.firmware.refuse_off = true;
    CHECK(!rig.device.suspend());
    CHECK(rig.device.powered() && !rig.board.resources.all_off());
    CHECK(count_commands(rig.board.firmware, kPow, 2, 2) == 1);   // CANCEL_FORCED_IDLE
    CHECK(rig.device.statistics().power_refusals == 1);
    CHECK(rig.device.watchdog_armed());
    rig.board.firmware.refuse_off = false;
    CHECK(rig.device.suspend());
    CHECK(!rig.device.powered());
    rig.device.stop();
  }
  {  // Forced idle refused (pow_state not FORCED_IDLE): asked again for 1 s.
    Rig rig;
    CHECK(rig.device.start(rig.config()) == DeviceError::None);
    rig.board.firmware.refuse_pow = true;
    const uint64_t before = rig.board.time.now_us();
    CHECK(!rig.device.suspend());
    CHECK(rig.board.time.now_us() - before >= kCommandTimeoutUs);
    CHECK(count_commands(rig.board.firmware, kPow, 2, 1) > 10);
    CHECK(rig.device.powered());
    rig.board.firmware.refuse_pow = false;
    rig.device.stop();
    CHECK(rig.board.resources.all_off());
  }
  {  // The power-sync word never set: HOST_TIMEOUT sent, power-off given up.
    Rig rig;
    CHECK(rig.device.start(rig.config()) == DeviceError::None);
    rig.board.firmware.skip_power_sync = true;
    CHECK(!rig.device.suspend());
    CHECK(rig.board.firmware.host_timeouts() == 1);
    CHECK(rig.device.powered());
    // stop() takes the core away all the same.
    rig.device.stop();
    CHECK(rig.board.resources.all_off() && rig.board.arena.live_device_allocations() == 0);
  }
}

void test_suspend_resume() {
  Rig rig;
  CHECK(rig.device.start(rig.config()) == DeviceError::None);
  CHECK(rig.device.acquire() == DeviceError::None);
  CHECK(rig.device.suspend());
  CHECK(!rig.device.powered() && rig.board.resources.all_off());
  CHECK(rig.device.acquire() == DeviceError::Suspended);
  // Resumed with a user: powered again.
  CHECK(rig.device.resume() == DeviceError::None);
  CHECK(rig.device.powered() && rig.board.firmware.boots() == 2);
  rig.device.release();
  CHECK(rig.device.suspend());
  // Resumed without a user: stays off until the next acquire().
  CHECK(rig.device.resume() == DeviceError::None);
  CHECK(!rig.device.powered());
  CHECK(rig.device.acquire() == DeviceError::None && rig.device.powered() && rig.board.firmware.boots() == 3);
  rig.device.release();
  CHECK(rig.clean());
  if (!rig.clean()) rig.dump();
  rig.device.stop();
}

// --- Watchdog and recovery.

void test_watchdog() {
  Rig rig;
  CHECK(rig.device.start(rig.config()) == DeviceError::None);
  CHECK(rig.device.acquire() == DeviceError::None);   // (from power-on? no: the probe left it on; the watchdog is armed by a power-on or a reset)
  CHECK(!rig.device.watchdog_armed());
  CHECK(rig.device.suspend());
  CHECK(rig.device.resume() == DeviceError::None);    // a user holds it: powered again, watchdog armed
  CHECK(rig.device.watchdog_armed());
  // Nothing executed, nothing waiting: HEALTH_CHECK.
  rig.board.time.advance(kWatchdogPeriodUs);
  rig.device.poll();
  CHECK(rig.device.statistics().health_checks == 1 && count_commands(rig.board.firmware, kHealth) == 1);
  // The health check was executed: changed, no ping.
  rig.board.time.advance(kWatchdogPeriodUs);
  rig.device.poll();
  CHECK(rig.device.statistics().health_checks == 1);
  rig.board.time.advance(kWatchdogPeriodUs);
  rig.device.poll();
  CHECK(rig.device.statistics().health_checks == 2);
  // A hung firmware with a command waiting: two stalls, then a hard reset.
  rig.board.firmware.stalled = true;
  CHECK(rig.device.runtime()->send(make_health_check_command(), nullptr) == FwStatus::Ok);
  rig.board.time.advance(kWatchdogPeriodUs);
  rig.device.poll();   // (changed since the last look: the previous ping was executed)
  rig.board.time.advance(kWatchdogPeriodUs);
  rig.device.poll();
  CHECK(rig.device.statistics().stalls == 1 && rig.device.statistics().hard_resets == 0);
  rig.board.time.advance(kWatchdogPeriodUs);
  rig.device.poll();
  CHECK(rig.device.statistics().stalls == 2 && rig.device.statistics().hard_resets == 1);
  CHECK(rig.device.powered() && !rig.device.lost() && rig.device.watchdog_armed());
  CHECK(rig.device.runtime()->kccb_empty());   // the objects were initialised again
  CHECK(rig.board.lines.attached(PvrRogueBoard::kInterrupt) == 1);
  // The firmware works again after the power cycle.
  CHECK(rig.device.flush_mmu(kMmuCachePt) == FwStatus::Ok);
  rig.device.release();
  CHECK(rig.clean());
  if (!rig.clean()) rig.dump();
  rig.device.stop();
}

void test_soft_reset() {
  Rig rig;
  CHECK(rig.device.start(rig.config()) == DeviceError::None);
  CHECK(rig.device.acquire() == DeviceError::None);
  // The firmware asks for a restart, with its fault flags set.
  const uint32_t sysdata = rig.board.firmware.sysdata_fw();
  rig.board.firmware.fw_write32(sysdata, fwif::RogueFwifSysdata::hwr_state_flags.offset, kHwrStateFwFault | kHwrStateRestartRequested | 1);
  CHECK(rig.board.firmware.push_fwccb(0x2ABC0000u | 109));
  rig.board.raise();
  rig.device.poll();
  const PvrRogueDeviceStatistics stats = rig.device.statistics();
  CHECK(stats.restart_requests == 1 && stats.soft_resets == 1 && stats.hard_resets == 0);
  CHECK(rig.board.firmware.boots() == 2 && rig.device.powered() && rig.device.watchdog_armed());
  CHECK(rig.board.firmware.fw_read32(sysdata, fwif::RogueFwifSysdata::hwr_state_flags.offset) == 1);
  CHECK(!rig.board.resources.all_off());   // a soft reset keeps the power
  CHECK(rig.board.lines.attached(PvrRogueBoard::kInterrupt) == 1);
  // A soft reset whose POW goes unanswered becomes a hard reset.
  rig.board.firmware.skip_power_sync = true;
  CHECK(rig.device.soft_reset() == DeviceError::None);
  CHECK(rig.device.statistics().hard_resets == 1 && rig.device.powered());
  rig.board.firmware.skip_power_sync = false;
  rig.device.release();
  CHECK(rig.clean());
  if (!rig.clean()) rig.dump();
  rig.device.stop();
}

void test_flush_and_lost() {
  {  // A failed flush: hard reset, then the second flush succeeds (the power cycle ended the hang).
    Rig rig;
    CHECK(rig.device.start(rig.config()) == DeviceError::None);
    CHECK(rig.device.acquire() == DeviceError::None);
    rig.board.firmware.stalled = true;
    CHECK(rig.device.flush_mmu(kMmuCachePt | kMmuCacheTlb) == FwStatus::Ok);
    CHECK(rig.device.statistics().hard_resets == 1 && rig.device.statistics().mmu_flush_failures == 1);
    CHECK(count_commands(rig.board.firmware, kMmu) == 1);   // (the first was never executed)
    rig.device.release();
    rig.device.stop();
  }
  {  // The hang survives the reset: the second flush fails, the device is lost.
    Rig rig;
    CHECK(rig.device.start(rig.config()) == DeviceError::None);
    CHECK(rig.device.acquire() == DeviceError::None);
    rig.board.firmware.stalled = true;
    rig.board.firmware.hang_survives_power = true;
    CHECK(rig.device.flush_mmu(kMmuCachePt) == FwStatus::TimedOut);
    CHECK(rig.device.lost() && !rig.device.powered());
    CHECK(rig.board.resources.all_off());
    CHECK(rig.board.lines.attached(PvrRogueBoard::kInterrupt) == 0);
    CHECK(rig.device.acquire() == DeviceError::Lost);
    CHECK(rig.device.hard_reset() == DeviceError::Lost && rig.device.soft_reset() == DeviceError::Lost);
    rig.device.release();
    rig.device.stop();
    CHECK(rig.board.arena.live_device_allocations() == 0);
  }
  {  // A hard reset whose boot fails loses the device.
    Rig rig;
    CHECK(rig.device.start(rig.config()) == DeviceError::None);
    CHECK(rig.device.acquire() == DeviceError::None);
    rig.board.firmware.never_boot = true;
    CHECK(rig.device.hard_reset() == DeviceError::Lost);
    CHECK(rig.device.lost() && rig.board.resources.all_off());
    rig.device.stop();
  }
}

// --- Free lists through the device (section 10, section 11 FWCCB).

void test_free_lists() {
  Rig rig;
  CHECK(rig.device.start(rig.config()) == DeviceError::None);
  CHECK(rig.device.acquire() == DeviceError::None);
  constexpr uint64_t kList = 0x80'0010'0000ull;
  {
    SharedPointer<PvrRogueVmContext> vm = SharedPointer<PvrRogueVmContext>::make(rig.board.arena, rig.board.arena);
    SharedPointer<PvrRogueBuffer> bo = SharedPointer<PvrRogueBuffer>::make(rig.board.arena, rig.board.arena);
    CHECK(vm->create(rig.device.heap()) == GpuStatus::Ok && bo->create(4096, kBoPmFwProtect, true) == GpuStatus::Ok);
    CHECK(vm->map(bo, 0, kList, 4096, 0, rig.device.info(), rig.device) == GpuStatus::Ok);   // (the device is the flusher: MMUCACHE sent)
    CHECK(count_commands(rig.board.firmware, kMmu) == 1);
    SharedPointer<PvrRogueFreeList> fl = SharedPointer<PvrRogueFreeList>::make(rig.board.arena, rig.board.arena);
    FreeListArgs a;
    a.gpu_address = kList;
    a.initial_pages = 64;
    a.max_pages = 256;
    a.grow_pages = 32;
    a.grow_threshold = 0;
    a.id = rig.device.free_lists().allocate_id();
    CHECK(a.id != 0);
    CHECK(fl->create(rig.device.heap(), *vm, a) == GpuStatus::Ok && rig.device.free_lists().add(fl));
    // FREELIST_GROW: the reply on the KCCB with the list's address and 32 pages more.
    std::vector<uint8_t> id(4);
    memcpy(id.data(), &a.id, 4);
    CHECK(rig.board.firmware.push_fwccb(0x2ABC0000u | 103, id));
    rig.board.raise();
    rig.device.poll();
    CHECK(fl->current_pages() == 96);
    CHECK(count_commands(rig.board.firmware, 0x2ABC0000u | 110, int32_t(fl->fw_address()), 32) == 1);
    // An unknown ID: no reply, counted.
    const uint32_t other = a.id + 100;
    memcpy(id.data(), &other, 4);
    CHECK(rig.board.firmware.push_fwccb(0x2ABC0000u | 103, id));
    rig.board.raise();
    rig.device.poll();
    CHECK(count_commands(rig.board.firmware, 0x2ABC0000u | 110) == 1 && rig.device.statistics().free_list_failures == 1);
    // FREELISTS_RECONSTRUCTION with the list and an unknown ID: the reply names the list only.
    std::vector<uint8_t> rec(16);
    const uint32_t words[4] = {2, 1, a.id, other};
    memcpy(rec.data(), words, 16);
    CHECK(rig.board.firmware.push_fwccb(0x2ABC0000u | 104, rec));
    rig.board.raise();
    rig.device.poll();
    CHECK(count_commands(rig.board.firmware, 0x2ABC0000u | 112, 1, int32_t(a.id)) == 1);
    // A hard reset writes the list's firmware object again (step 4).
    CHECK(rig.device.hard_reset() == DeviceError::None);
    CHECK(rig.board.firmware.fw_read32(fl->fw_address(), fwif::RogueFwifFreelist::max_pages.offset) == 256);
    CHECK(rig.board.firmware.fw_read32(fl->fw_address(), fwif::RogueFwifFreelist::current_pages.offset) == 96);
    // Destruction: out of the registry, then CLEANUP.
    rig.device.free_lists().remove(fl.get());
    CHECK(rig.device.free_lists().count() == 0 && fl->cleanup(*rig.device.runtime(), rig.device.fwccb_handler()) == GpuStatus::Ok);
    fl->release();
    vm->destroy(rig.device);
  }
  rig.device.release();
  rig.device.stop();
  CHECK(rig.clean());
  if (!rig.clean()) rig.dump();
  CHECK(rig.board.arena.live_device_allocations() == 0);
}

// --- Objects and jobs through the device (sections 10, 15, 17).

std::vector<uint8_t> static_state(uint32_t entries) {
  std::vector<uint8_t> s(8 + entries * 8, 0);
  const uint32_t len = uint32_t(s.size());
  memcpy(s.data(), &len, 4);
  return s;
}

struct JobRig {
  Rig rig;
  SharedPointer<PvrRogueVmContext> vm;
  std::vector<uint8_t> compute_state = static_state(7), render_state = static_state(23), compute_stream;
  bool ok = false;
  JobRig() {
    if (rig.device.start(rig.config()) != DeviceError::None) return;
    vm = SharedPointer<PvrRogueVmContext>::make(rig.board.arena, rig.board.arena);
    ok = vm && vm->create(rig.device.heap()) == GpuStatus::Ok;
    compute_stream = pvrtest::build_stream(streams::StreamKind::Compute, rig.device.info(), 9);
  }
  ~JobRig() {
    if (vm) vm->destroy(rig.device);
    rig.device.stop();
  }
  SharedPointer<PvrRogueContext> compute() {
    ContextArgs args;
    args.type = ContextType::Compute;
    args.vm = vm;
    args.static_context_state = ConstByteView(compute_state.data(), compute_state.size());
    SharedPointer<PvrRogueContext> c;
    return rig.device.create_context(args, &c) == GpuStatus::Ok ? c : SharedPointer<PvrRogueContext>();
  }
  GpuStatus submit(const SharedPointer<PvrRogueContext>& c, SubmittedJob* result = nullptr, const JobDependency* dep = nullptr) {
    JobDesc job;
    job.type = JobType::Compute;
    job.context = c;
    job.stream = ConstByteView(compute_stream.data(), compute_stream.size());
    job.job_id = 0xDEAD;   // (the device chooses)
    if (dep) job.dependencies = ArrayView<const JobDependency>(dep, 1);
    SubmittedJob out;
    uint32_t n = 0;
    const GpuStatus status = rig.device.submit(ArrayView<const JobDesc>(&job, 1), ArrayView<SubmittedJob>(&out, 1), &n);
    if (result) *result = out;
    return status;
  }
  void complete() {
    rig.board.firmware.job_budget = UINT32_MAX;
    rig.board.firmware.run_queues();
    rig.board.raise();
    rig.device.poll();
  }
};

constexpr uint32_t kCleanup = 0x2ABC0000u | 106;
// CLEANUP commands of a type for one object (count_commands takes a negative word as "any", and these addresses have bit 31 set).
uint32_t count_cleanups(const pvrtest::FakePvrRogueFwProcessor& fw, uint32_t type, uint32_t object) {
  uint32_t n = 0;
  for (const auto& c : fw.commands) {
    uint32_t w8, w12;
    memcpy(&w8, c.bytes.data() + 8, 4);
    memcpy(&w12, c.bytes.data() + 12, 4);
    n += c.type == kCleanup && w8 == type && w12 == object;
  }
  return n;
}

void test_jobs() {
  JobRig j;
  CHECK(j.ok);
  auto& fw = j.rig.board.firmware;
  SharedPointer<PvrRogueContext> a = j.compute(), b = j.compute();
  CHECK(a && b && a->id() != b->id() && a->id() != 0);
  CHECK(j.rig.device.gpu_objects().live_count() == 2);

  // A held job keeps the core powered.
  fw.job_budget = 0;
  SubmittedJob first;
  CHECK(j.submit(a, &first) == GpuStatus::Ok && first.sequence == 1 && j.rig.device.gpu_objects().jobs_in_flight() == 1);
  CHECK(j.rig.device.statistics().jobs_submitted == 1);
  j.rig.board.time.advance(10 * kAutosuspendUs);
  j.rig.device.poll();
  CHECK(j.rig.device.powered());
  // It completes: the update raises the firmware interrupt, the deferred work lets the job go.
  j.complete();
  CHECK(fw.jobs.size() == 1 && fw.jobs[0].ext_ref == 1 && fw.jobs[0].int_ref == 1);   // the device's job ID
  CHECK(j.rig.device.gpu_objects().jobs_in_flight() == 0 && first.queue->fences().wait(1, 0) == driver::FenceStatus::Done);
  j.rig.board.time.advance(kAutosuspendUs);
  j.rig.device.poll();
  CHECK(!j.rig.device.powered());
  // A submission powers the core again; a dependency on another context's finished job adds nothing to wait for.
  JobDependency done{a, QueueKind::Compute, 1};
  SubmittedJob second;
  CHECK(j.submit(b, &second, &done) == GpuStatus::Ok && j.rig.device.powered() && fw.boots() == 2);
  CHECK(fw.jobs.size() == 2 && fw.jobs[1].ext_ref == 2 && fw.jobs[1].waited.empty());
  j.rig.device.poll();
  CHECK(j.rig.device.gpu_objects().jobs_in_flight() == 0);

  // A hard reset with a job pending on `a`: its fence fails, `a` is faulted; `b` had nothing pending and goes on.
  fw.job_budget = 0;
  SubmittedJob held;
  CHECK(j.submit(a, &held) == GpuStatus::Ok && held.sequence == 2);
  // A job on `b` waiting on it (holding `a` while in flight).
  JobDependency on_a{a, QueueKind::Compute, 2};
  SubmittedJob waiting;
  CHECK(j.submit(b, &waiting, &on_a) == GpuStatus::Ok && waiting.sequence == 2);
  CHECK(j.rig.device.gpu_objects().jobs_in_flight() == 2);
  CHECK(j.rig.device.hard_reset() == DeviceError::None);
  CHECK(held.queue->fences().wait(2, 0) == driver::FenceStatus::Failed && waiting.queue->fences().wait(2, 0) == driver::FenceStatus::Failed);
  CHECK(a->faulty() && b->faulty());   // both had a job pending
  CHECK(a->queue(0)->timeline_value() == 2 && a->queue(0)->cccb().write_offset() == 0);
  CHECK(j.rig.device.gpu_objects().jobs_in_flight() == 0);
  CHECK(j.submit(a) == GpuStatus::Faulted);
  SharedPointer<PvrRogueContext> c = j.compute();
  SubmittedJob fresh;
  fw.job_budget = UINT32_MAX;
  CHECK(c && j.submit(c, &fresh) == GpuStatus::Ok && fresh.sequence == 1);
  j.rig.device.poll();
  CHECK(fresh.queue->fences().wait(1, 0) == driver::FenceStatus::Done);

  // Destruction: queued, CLEANUP once nothing holds it, CLEANUP_BUSY tried again on the next run.
  const uint32_t common_b = b->queue(0)->common_context_fw_address();
  CHECK(j.rig.device.destroy_context(b.get()) == GpuStatus::Ok);
  CHECK(j.rig.device.destroy_context(b.get()) == GpuStatus::NotFound);
  j.rig.device.poll();
  CHECK(count_cleanups(fw, 0, common_b) == 0 && j.rig.device.gpu_objects().pending_cleanups() == 1);   // still held here
  b.reset();
  fw.cleanup_busy = 1;
  j.rig.device.poll();
  CHECK(count_cleanups(fw, 0, common_b) == 1 && j.rig.device.gpu_objects().pending_cleanups() == 1);
  j.rig.device.poll();
  CHECK(count_cleanups(fw, 0, common_b) == 2 && j.rig.device.gpu_objects().pending_cleanups() == 0);
  // A destroyed context while the core is off: powered for its CLEANUP.
  j.rig.board.time.advance(kAutosuspendUs);
  j.rig.device.poll();
  CHECK(!j.rig.device.powered());
  const uint32_t common_c = c->queue(0)->common_context_fw_address();
  CHECK(j.rig.device.destroy_context(c.get()) == GpuStatus::Ok);
  j.rig.device.poll();
  CHECK(!j.rig.device.powered());   // still held: not powered for nothing
  c.reset();
  j.rig.device.poll();
  CHECK(count_cleanups(fw, 0, common_c) == 1 && j.rig.device.gpu_objects().pending_cleanups() == 0);
  CHECK(j.rig.device.gpu_objects().live_count() == 1);

  // Lost: every pending fence fails, nothing more is accepted.
  fw.job_budget = 0;
  SharedPointer<PvrRogueContext> d = j.compute();
  SubmittedJob pending;
  CHECK(d && j.submit(d, &pending) == GpuStatus::Ok);
  fw.never_boot = true;
  CHECK(j.rig.device.hard_reset() == DeviceError::Lost);
  CHECK(pending.queue->fences().wait(pending.sequence, 0) == driver::FenceStatus::Failed && d->faulty());
  CHECK(j.submit(d) == GpuStatus::Lost && j.compute().get() == nullptr);
  CHECK(j.rig.device.gpu_objects().jobs_in_flight() == 0);
  CHECK(j.rig.clean());
  if (!j.rig.clean()) j.rig.dump();
}

void test_render_objects() {
  JobRig j;
  CHECK(j.ok);
  auto& fw = j.rig.board.firmware;
  constexpr uint64_t kList = 0x80'0010'0000ull;
  SharedPointer<PvrRogueBuffer> bo = SharedPointer<PvrRogueBuffer>::make(j.rig.board.arena, j.rig.board.arena);
  CHECK(bo->create(4096, kBoPmFwProtect, true) == GpuStatus::Ok && j.vm->map(bo, 0, kList, 4096, 0, j.rig.device.info(), j.rig.device) == GpuStatus::Ok);
  FreeListArgs fa;
  fa.gpu_address = kList;
  fa.initial_pages = 64;
  fa.max_pages = 256;
  fa.grow_pages = 32;
  SharedPointer<PvrRogueFreeList> list;
  CHECK(j.rig.device.create_free_list(*j.vm, fa, &list) == GpuStatus::Ok && list->id() != 0 && j.rig.device.free_lists().count() == 1);
  HwrtArgs ha;
  ha.free_lists[0] = list;
  ha.layout = {256, 256, 1, 1};
  SharedPointer<PvrRogueHwrtSet> set;
  CHECK(j.rig.device.create_hwrt(ha, &set) == GpuStatus::Ok);
  ha.free_lists[0].reset();
  ContextArgs ra;
  ra.vm = j.vm;
  ra.static_context_state = ConstByteView(j.render_state.data(), j.render_state.size());
  SharedPointer<PvrRogueContext> render;
  CHECK(j.rig.device.create_context(ra, &render) == GpuStatus::Ok);
  CHECK(j.rig.device.gpu_objects().live_count() == 3);
  // A geometry/fragment pair through the device.
  const std::vector<uint8_t> gs = pvrtest::build_stream(streams::StreamKind::Geom, j.rig.device.info(), 1);
  const std::vector<uint8_t> fs = pvrtest::build_stream(streams::StreamKind::Frag, j.rig.device.info(), 2);
  JobDesc jobs[2];
  jobs[0].type = JobType::Geometry;
  jobs[0].stream = ConstByteView(gs.data(), gs.size());
  jobs[1].type = JobType::Fragment;
  jobs[1].stream = ConstByteView(fs.data(), fs.size());
  for (JobDesc& job : jobs) {
    job.context = render;
    job.hwrt = set;
  }
  SubmittedJob out[2];
  uint32_t n = 0;
  CHECK(j.rig.device.submit(ArrayView<const JobDesc>(jobs, 2), ArrayView<SubmittedJob>(out, 2), &n) == GpuStatus::Ok && n == 2);
  CHECK(count_commands(fw, 0x2ABC0000u | 117) == 1 && fw.jobs.size() == 2);
  j.rig.device.poll();
  CHECK(j.rig.device.gpu_objects().jobs_in_flight() == 0);
  for (JobDesc& job : jobs) {
    job.context.reset();
    job.hwrt.reset();
  }
  // A hard reset writes the HWRT data again (step 4): its common object's values are back.
  const uint32_t common = set->common().fw_address();
  const uint32_t te_screen = fw.fw_read32(common, fwif::RogueFwifHwrtdataCommon::te_screen.offset);
  CHECK(te_screen == set->layout().te_screen && te_screen != 0);
  CHECK(j.rig.device.hard_reset() == DeviceError::None);
  CHECK(fw.fw_read32(common, fwif::RogueFwifHwrtdataCommon::te_screen.offset) == te_screen);
  CHECK(!render->faulty());   // nothing was pending
  // Destruction in any order: the free list waits for the HWRT set that holds it.
  CHECK(j.rig.device.destroy_free_list(list.get()) == GpuStatus::Ok);
  list.reset();
  j.rig.device.poll();
  CHECK(count_commands(fw, kCleanup, 2) == 0);   // the set still holds the list
  CHECK(j.rig.device.destroy_hwrt(set.get()) == GpuStatus::Ok && j.rig.device.destroy_context(render.get()) == GpuStatus::Ok);
  set.reset();
  render.reset();
  j.rig.device.poll();
  CHECK(count_commands(fw, kCleanup, 1) == 2 && count_commands(fw, kCleanup, 0) == 2 && count_commands(fw, kCleanup, 2) == 1);
  CHECK(j.rig.device.gpu_objects().pending_cleanups() == 0 && j.rig.device.free_lists().count() == 0);
  CHECK(j.rig.clean());
  if (!j.rig.clean()) j.rig.dump();
}

void test_objects_at_stop() {
  // Objects still alive when the device stops: their firmware memory is freed with the heap, pending fences fail, the holder keeps an empty object.
  JobRig j;
  CHECK(j.ok);
  SharedPointer<PvrRogueContext> survivor = j.compute();
  CHECK(survivor && survivor->ready());
  j.rig.board.firmware.job_budget = 0;
  SubmittedJob pending;
  CHECK(j.submit(survivor, &pending) == GpuStatus::Ok);
  j.vm->destroy(j.rig.device);
  j.vm.reset();
  j.rig.device.stop();
  CHECK(!survivor->ready() && pending.queue->fences().wait(pending.sequence, 0) == driver::FenceStatus::Failed);
  CHECK(j.rig.board.arena.live_device_allocations() == 0);
  survivor.reset();
}

// --- Through the registry.

void test_registry() {
  for (BoardCore core : {BoardCore::Bxs, BoardCore::Axe, BoardCore::Bxm}) {
    PvrRogueBoard board(core);
    driver::DriverRegistry registry;
    register_pvr_rogue(registry);
    CHECK(registry.count() == 1 && registry.by_name("pvr-rogue") != nullptr);
    driver::DriverHost host(registry, board.services());
    const driver::DriverHost::Started started = host.start_platform_devices(board.bus);
    CHECK(started.matched == 1 && started.started == 1);
    driver::IDriverInstance* instance = host.instance(0);
    CHECK(instance != nullptr);
    if (!instance) continue;
    const std::string status = instance->status();
    const std::string want = "running: BVNC " + pvrtest::bvnc_text(pvrtest::board_bvnc(core)) + (core == BoardCore::Bxs ? ", RISC-V" : ", MIPS") +
                             " firmware 1.1, interrupts";
    CHECK(status == want);
    if (status != want) printf("  status: %s\n", status.c_str());
    // The probe: the core model and BVNC, no memory of its own, no sensor.
    IGpuProbe* probe = instance->probe();
    CHECK(probe != nullptr);
    if (probe) {
      const char* model = core == BoardCore::Bxs ? "BXS-4-64" : core == BoardCore::Axe ? "AXE-1-16M" : "BXM-4-64";
      const std::string name = std::string("PowerVR ") + model + " (" + pvrtest::bvnc_text(pvrtest::board_bvnc(core)) + ")";
      CHECK(probe->start() && name == probe->name() && std::string(probe->status()) == "identified");
      CHECK(probe->vram_bytes() == 0 && probe->temperature_millicelsius() == -1 && probe->resume());
    }
    // The shader compiler: the USC backend, vertex and fragment programs, a fragment program compiled through it.
    gpu::IShaderBackend* backend = instance->shader_backend();
    CHECK(backend != nullptr);
    if (backend) {
      CHECK(std::string(backend->name()) == "PowerVR Rogue USC" && backend->supports(gpu::ShaderBackendStage::Vertex) &&
            backend->supports(gpu::ShaderBackendStage::Fragment) && !backend->supports(gpu::ShaderBackendStage::Compute));
      static constexpr const char kFragment[] = "FRAG\nDCL OUT[0], COLOR\nIMM[0] FLT32 { 1.0, 0.5, 0.25, 1.0 }\n  0: MOV OUT[0], IMM[0]\n  1: END\n";
      gpu::ShaderSource source;
      source.stage = gpu::ShaderBackendStage::Fragment;
      source.text = StringView(kFragment);
      gpu::ShaderBinary binary(board.arena);
      CHECK(backend->compile(source, gpu::ShaderOptions(), binary) == gpu::ShaderError::None && binary.code.size() != 0 &&
            binary.metadata.color_outputs == 1);
    }
    CHECK(host.suspend_all() == 1 && std::string(instance->status()) == "suspended" && board.resources.all_off());
    CHECK(host.resume_all() == 1);
    host.stop_all();
    CHECK(board.resources.all_off() && board.arena.live_device_allocations() == 0);
  }
  {  // No firmware source: the status names the file, the device is left off.
    PvrRogueBoard board(BoardCore::Axe);
    driver::DriverRegistry registry;
    register_pvr_rogue(registry);
    driver::DriverServices services = board.services();
    services.firmware = nullptr;
    driver::DriverHost host(registry, services);
    const driver::DriverHost::Started started = host.start_platform_devices(board.bus);
    CHECK(started.matched == 1 && started.started == 0);
    CHECK(board.resources.all_off() && board.arena.live_device_allocations() == 0);
    // (The failed instance is dropped by the host; build one by hand to read its status.)
    driver::DriverBindContext context;
    context.services = services;
    context.platform_device = &board.node();
    UniquePointer<driver::IDriverInstance> instance = registry.at(0)->create(context);
    CHECK(instance && !instance->start());
    CHECK(instance && std::string(instance->status()) == "no firmware: powervr/rogue_33.15.11.3_v1.fw");
  }
  {  // No resource control: the core clock from the fixed clock provider; power left to the firmware.
    PvrRogueBoard board(BoardCore::Bxs);
    hardware::driver::PlatformDevice clock = drivertest::FakePlatformBus::make("clock-800m", "fixed-clock");
    clock.phandle = 7;
    const uint32_t index = board.bus.add(clock);
    board.bus.set_property(index, "clock-frequency", {0x2F, 0xAF, 0x08, 0x00});   // 800 000 000, big-endian
    board.regs.set_dead(false);
    driver::DriverRegistry registry;
    register_pvr_rogue(registry);
    driver::DriverServices services = board.services();
    services.resources = nullptr;
    driver::DriverHost host(registry, services);
    const driver::DriverHost::Started started = host.start_platform_devices(board.bus);
    CHECK(started.started == 1);
    driver::IDriverInstance* instance = host.instance(0);
    CHECK(instance && std::string(instance->status()).find("power left to the firmware") != std::string::npos);
    host.stop_all();
  }
  {  // Unsupported core: the status names the BVNC.
    PvrRogueBoard board(BoardCore::Meta);
    driver::DriverRegistry registry;
    register_pvr_rogue(registry);
    driver::DriverBindContext context;
    context.services = board.services();
    context.platform_device = &board.node();
    UniquePointer<driver::IDriverInstance> instance = registry.at(0)->create(context);
    CHECK(instance && !instance->start());
    CHECK(instance && std::string(instance->status()) == "unsupported core: BVNC 22.68.54.30");
    CHECK(board.resources.all_off());
  }
}

}  // namespace

int main() {
  test_start_cores();
  test_meta_and_unsupported();
  test_start_failures();
  test_interrupts();
  test_runtime_pm();
  test_power_refusals();
  test_suspend_resume();
  test_watchdog();
  test_soft_reset();
  test_flush_and_lost();
  test_free_lists();
  test_jobs();
  test_render_objects();
  test_objects_at_stop();
  test_registry();
  if (g_failed) {
    printf("PvrRogueDeviceTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("PvrRogueDeviceTest: all passed\n");
  return 0;
}
