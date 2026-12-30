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

// The PowerVR Volcanic device as a whole (PvrRogueVolcanicDevice, PvrRogueVolcanicFwImage, the Volcanic sub-heaps of PvrRogueFirmwareHeap, and the
// Volcanic branch of PvrRogueRegistration) on the board of tests/FakePvrRogueVolcanicBoard.hpp, for three core families (RISC-V HSV 1 with ECC RAMs, META
// with two firmware threads, RISC-V HSV 4 with lockstep and page-table parity): the probe of Volcanic section 7 with the image in its sub-heaps, the
// start failures (window, core, firmware file and its fall-back names, clock, boot timeout with the boot stage, the compatibility block, power, memory
// running out at every allocation) with everything undone, the interrupt and polled paths with the firmware CCB and the safety events of section 14, runtime
// PM and the POW handshakes of section 15 (refusals, timeouts), the SPU mask, suspend and resume, the watchdog, soft and hard reset, the failed MMU flush
// and the lost device, the multicore read of section 3, and the registry path with its status texts and the probe. With tests/KernelStubs.cpp and
// src/Kernel/Sync.cpp: no thread, every wait on the virtual clock.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>
#include "FakePvrRogueVolcanicBoard.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueVolcanicDevice.hpp"

using namespace hardware;
using namespace hardware::pvr_rogue;
using pvrtest::PvrRogueVolcanicBoard;
using pvrtest::VolcanicCore;

namespace hardware::pvr_rogue {
void register_pvr_rogue(driver::DriverRegistry& registry);
}

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

// Command numbers typed from PowerVrRogue.Volcanic.md section 8.
constexpr uint32_t kPow = 0x2ABC00C8u, kHealth = 0x2ABC006Fu, kMmu = 0x2ABC0066u;
constexpr uint32_t kFwRestart = 0x2ABC006Du, kFwContextReset = 0x2ABC0069u, kFwPageFault = 0x2ABC0070u, kFwStats = 0x2ABC006Bu;
constexpr uint32_t kPowOff = 1, kPowForcedIdle = 2, kPowUnits = 3;
constexpr uint32_t kForceIdle = 1, kCancelIdle = 2, kHostTimeout = 3;

PvrRogueVolcanicInfo info_of(VolcanicCore core) {
  PvrRogueVolcanicInfo info;
  const bool found = PvrRogueVolcanicInfo::lookup(Bvnc::unpack(pvrtest::volcanic_core_facts(core).bvnc), info);
  CHECK(found);
  return info;
}

struct Rig {
  PvrRogueVolcanicBoard board;
  PvrRoguePower power;
  PvrRogueVolcanicDevice device;
  PvrRogueVolcanicInfo info;
  explicit Rig(VolcanicCore core = VolcanicCore::RiscvEcc) : board(core), power(&board.resources, board.node(), board.time), device(board.arena) {
    info = info_of(core);
    board.firmware.all_spu = volcanic_all_spu_mask(info);
    board.firmware.bindless = info.has(VFeature::BindlessImageAndTextureState);
  }
  PvrRogueVolcanicDeviceConfig config() {
    PvrRogueVolcanicDeviceConfig c;
    c.registers = &board.regs;
    c.time = &board.time;
    c.power = &power;
    c.firmware = &board.firmware_source;
    c.interrupts = &board.lines;
    c.has_interrupt = true;
    c.interrupt = PvrRogueVolcanicBoard::kInterrupt;
    c.soc_clock_hz = 400'000'000;
    return c;
  }
  bool clean() const { return board.firmware.violations().empty() && board.regs.violations().empty() && board.resources.unbalanced == 0; }
  void dump() const {
    for (const std::string& v : board.firmware.violations()) printf("  firmware: %s\n", v.c_str());
    for (const auto& v : board.regs.violations()) printf("  registers: %s\n", v.c_str());
  }
  // Time passes with the housekeeping running every 10 ms.
  void run_for(uint64_t us) {
    for (uint64_t t = 0; t < us; t += kHousekeepingUs) {
      board.time.advance(kHousekeepingUs);
      device.poll();
    }
  }
};

uint32_t count_pow(const pvrtest::FakePvrRogueVolcanicFw& fw, uint32_t type, int64_t request = -1) {
  uint32_t n = 0;
  for (const auto& c : fw.commands) n += c.type == kPow && c.u32(0) == type && (request < 0 || c.u32(4) == uint32_t(request));
  return n;
}
uint32_t count_type(const pvrtest::FakePvrRogueVolcanicFw& fw, uint32_t type) {
  uint32_t n = 0;
  for (const auto& c : fw.commands) n += c.type == type;
  return n;
}

void expect_undone(Rig& rig) {
  CHECK(rig.board.resources.all_off());
  CHECK(rig.board.lines.attached(PvrRogueVolcanicBoard::kInterrupt) == 0);
  CHECK(rig.board.arena.live_device_allocations() == 0);
  CHECK(!rig.device.started() && !rig.device.powered());
}

// --- Probe (section 7) and the image (section 8).

void test_start_cores() {
  for (VolcanicCore core : {VolcanicCore::RiscvEcc, VolcanicCore::Meta, VolcanicCore::Lockstep}) {
    Rig rig(core);
    const pvrtest::VolcanicCoreFacts& facts = rig.board.facts;
    const DeviceError error = rig.device.start(rig.config());
    CHECK(error == DeviceError::None);
    if (error != DeviceError::None) printf("  start: %s (%s)\n", device_error_name(error), volcanic_error_name(rig.device.volcanic_error()));
    CHECK(rig.device.started() && rig.device.powered() && rig.device.interrupt_driven());
    CHECK(rig.board.firmware.booted() && rig.board.firmware.boots() == 1 && rig.board.releases == 1);
    CHECK(rig.device.bvnc().packed() == facts.bvnc && rig.device.processor() == (facts.riscv ? FirmwareProcessor::RiscV : FirmwareProcessor::Meta));
    CHECK(rig.device.core_clock_hz() == PvrRogueVolcanicBoard::kCoreClockHz);
    CHECK(std::string(rig.device.firmware_name().c_str()) == "rgx.fw." + pvrtest::volcanic_bvnc_text(facts.bvnc));
    CHECK(rig.device.firmware_header().ddk_major == 26 && rig.device.firmware_header().ddk_minor == 1);
    CHECK(rig.device.compat() == VolcanicCompat::Ok && rig.device.boot_stage() == 13);
    CHECK(!rig.device.watchdog_armed());   // as on Rogue: not at probe
    CHECK(rig.board.lines.attached(PvrRogueVolcanicBoard::kInterrupt) == 1);
    // The kernel catalogue in the core's MMU_CBASE_MAPPING copy (section 7), context 0.
    CHECK(rig.board.regs.peek(facts.cbase) == (rig.device.heap().catalogue_physical() >> 12));
    CHECK(rig.board.regs.peek(facts.ctx) == 0);
    // The image in its sub-heaps (section 8, "Firmware memory").
    const PvrRogueVolcanicFwImage& image = rig.device.image();
    CHECK(image.code().gpu_address() == 0xE1C0000000ull && image.code_gpu_address() == 0xE1C0000000ull);
    CHECK(image.object(VSectionType::Data).gpu_address() == 0xE1C0080000ull);
    CHECK(image.object(VSectionType::RoData).gpu_address() == 0xE1C00B0000ull);
    CHECK(image.object(VSectionType::CorememCode).valid() && image.object(VSectionType::CorememCode).offset() >= 0xD0000);
    // Every interface object lies in the main sub-heap or the config sub-heap, never in the image's.
    const PvrRogueVolcanicFwInit& o = rig.device.objects();
    for (const PvrRogueFwObject* object : {&o.sysdata(), &o.osdata(), &o.runtime_cfg(), &o.power_sync(), &o.hwr_info(), &o.mmu_sync(), &o.gpu_util(),
                                           &o.reg_cfg(), &o.trace_ctl(), &o.kccb_ctl(), &o.kccb(), &o.kccb_rtn(), &o.fwccb_ctl(), &o.fwccb()}) {
      CHECK(object->offset() >= 0xD0000);
    }
    CHECK(o.sysinit().offset() == (32ull << 20) - 192 * 1024 + 128 * 1024);
    if (facts.riscv) {
      // The ELF segments in the objects, the boot data at the start of the private data (the 32-byte shape).
      CHECK(image.code().read8(0x100) == 0x5A && image.code().read8(0x17F) == 0x5A && image.object(VSectionType::RoData).read8(0x20) == 0xC3);
      CHECK(image.object(VSectionType::Data).read64(0) == image.object(VSectionType::CorememCode).gpu_address());
      CHECK(image.object(VSectionType::Data).read64(8) == image.object(VSectionType::CorememData).gpu_address());
      CHECK(image.object(VSectionType::Data).read32(0x10) == 0x1000 && image.object(VSectionType::Data).read32(0x14) == 0x800);
      // The two boot windows over the firmware heap from the code object (region 3 fetch, region 10 load/store).
      CHECK(rig.board.regs.peek(facts.remap + 3 * 8) == 0x120000E1C0000000ull);
      CHECK(rig.board.regs.peek(facts.remap + 10 * 8) == 0x220000E1C0000000ull);
      CHECK(rig.board.regs.peek(PvrRogueVolcanicBoard::kFwcoreBoot) == 1);
    } else {
      // META: master boot, the LDR stream's code, data and the boot-configuration list at byte 512 with segment 1 over the private data.
      CHECK(rig.board.regs.peek(PvrRogueVolcanicBoard::kMetaBoot) == 1);
      CHECK(image.code().read8(0x400) == 0x77 && image.object(VSectionType::Data).read8(0x10) == 1 && image.config_writes() == 1);
      CHECK(image.code().read32(512) == 0x04830030u && image.code().read32(540) == 0xC0080000u);
    }
    CHECK(image.saved(VSectionType::Code).size() == image.code().size());
    // Section 3: the domain (two cores, both primary field 0, core 0 primary) on multicore cores; one core otherwise.
    const MulticoreInfo& mc = rig.device.multicore();
    if (rig.info.has(VFeature::GpuMulticoreSupport)) {
      CHECK(mc.read && mc.cores == 2 && mc.core[0].primary && mc.core[0].fragment && !mc.core[1].primary && mc.core[1].compute);
    } else {
      CHECK(!mc.read && mc.cores == 1 && mc.core[0].primary);
    }
    CHECK(rig.device.slc_size_kib() == (rig.info.has(VFeature::SlcSizeAdjustment) ? 512u : rig.info.value(VValue::SlcSizeInKilobytes)));
    CHECK(rig.clean());
    if (!rig.clean()) rig.dump();
    rig.device.stop();
    // A stop powers off through POW (forced idle, then off) and RGXStop.
    CHECK(count_pow(rig.board.firmware, kPowForcedIdle, kForceIdle) == 1 && count_pow(rig.board.firmware, kPowOff) == 1);
    expect_undone(rig);
    CHECK(rig.clean());
  }
}

void test_start_failures() {
  {  // No firmware source, then no file: the first name the DDK asks for.
    Rig rig;
    PvrRogueVolcanicDeviceConfig c = rig.config();
    c.firmware = nullptr;
    CHECK(rig.device.start(c) == DeviceError::NoFirmware && std::string(rig.device.firmware_name().c_str()) == "rgx.fw.35.2.1632.34");
    expect_undone(rig);
  }
  {  // The DDK's fall-back names: rgx.fw.B.Vp.N.C, then rgx.fw.
    for (const char* name : {"rgx.fw.35.2p.1632.34", "rgx.fw"}) {
      Rig rig;
      rig.board.name = name;
      rig.board.image = {StringView(rig.board.name.c_str()), ConstByteView(rig.board.file.data(), rig.board.file.size())};
      CHECK(rig.device.start(rig.config()) == DeviceError::None && std::string(rig.device.firmware_name().c_str()) == name);
      rig.device.stop();
      expect_undone(rig);
    }
  }
  {  // A file built for another core.
    Rig rig;
    pvrtest::FirmwareFile f = pvrtest::volcanic_firmware(VolcanicCore::RiscvEcc);
    f.bvnc = (35ull << 48) | (2ull << 32) | (1632ull << 16) | 35;
    rig.board.file = f.build_file();
    rig.board.image = {StringView(rig.board.name.c_str()), ConstByteView(rig.board.file.data(), rig.board.file.size())};
    CHECK(rig.device.start(rig.config()) == DeviceError::BadFirmware && rig.device.firmware_error() == VolcanicFirmwareError::WrongBvnc);
    expect_undone(rig);
  }
  {  // An image whose load leaves the layout.
    Rig rig;
    pvrtest::FirmwareFile f = pvrtest::volcanic_firmware(VolcanicCore::RiscvEcc);
    f.processor_image = pvrtest::build_elf({{1, 0x50000000, 0x10, {1}}});
    rig.board.file = f.build_file();
    rig.board.image = {StringView(rig.board.name.c_str()), ConstByteView(rig.board.file.data(), rig.board.file.size())};
    CHECK(rig.device.start(rig.config()) == DeviceError::BadFirmware && rig.device.firmware_error() == VolcanicFirmwareError::AddressOutside);
    expect_undone(rig);
  }
  {  // An HSV 4 core in a 64 KiB window (section 4: it needs 1 MiB).
    Rig rig(VolcanicCore::Lockstep);
    drivertest::RegisterModel small("small", 0x10000, nullptr, true);
    small.define(0x20).width(8).reset_value(rig.board.facts.bvnc).read_only();
    PvrRogueVolcanicDeviceConfig c = rig.config();
    c.registers = &small;
    CHECK(rig.device.start(c) == DeviceError::BadConfig && rig.device.volcanic_error() == VolcanicError::WindowTooSmall);
    expect_undone(rig);
    CHECK(small.violations().empty());
  }
  {  // CORE_ID 0, and a B.N.C outside the tables.
    for (uint64_t id : {0ull, (35ull << 48) | (2ull << 32) | (999ull << 16) | 1}) {
      Rig rig;
      rig.board.regs.define(0x20).width(8).reset_value(id).read_only();
      CHECK(rig.device.start(rig.config()) == DeviceError::UnsupportedCore);
      CHECK(rig.device.volcanic_error() == (id == 0 ? VolcanicError::NoCoreId : VolcanicError::UnknownCore));
      expect_undone(rig);
    }
  }
  {  // No clock rate.
    Rig rig;
    rig.board.resources.set_rate(rig.board.node(), "core", 0);
    CHECK(rig.device.start(rig.config()) == DeviceError::NoClockRate);
    expect_undone(rig);
  }
  {  // The power domain refuses.
    Rig rig;
    rig.board.resources.fail("power_on", "a", driver::ResourceStatus::Failed);
    CHECK(rig.device.start(rig.config()) == DeviceError::NoPower && rig.device.power_error() == PowerError::ResourceFailed);
    expect_undone(rig);
  }
  {  // The firmware never boots: stopped again after 5 s, the boot stage it reached kept.
    Rig rig;
    rig.board.never_boot = true;
    rig.board.firmware.boot_stage = 5;
    const uint64_t before = rig.board.time.now_us();
    CHECK(rig.device.start(rig.config()) == DeviceError::BootTimeout && rig.device.boot_stage() == 5);
    CHECK(rig.board.time.now_us() - before >= 5'000'000);
    CHECK(rig.board.regs.read_count(PvrRogueVolcanicBoard::kJonesIdle) != 0);   // RGXStop ran
    expect_undone(rig);
  }
  {  // The compatibility block: another DDK version, another core, a strict option, nothing filled.
    struct Case {
      uint32_t ddk;
      uint64_t bvnc;
      uint32_t options;
      bool fill;
      VolcanicCompat want;
    };
    const uint64_t good = pvrtest::volcanic_core_facts(VolcanicCore::RiscvEcc).bvnc;
    const Case cases[] = {{(26u << 16) | 2, good, 1u << 4, true, VolcanicCompat::DdkVersion},
                          {(26u << 16) | 1, good + 1, 1u << 4, true, VolcanicCompat::Bvnc},
                          {(26u << 16) | 1, good, (1u << 4) | (1u << 11), true, VolcanicCompat::BuildOptions},
                          {(26u << 16) | 1, good, 1u << 4, false, VolcanicCompat::NotUpdated}};
    for (const Case& k : cases) {
      Rig rig;
      rig.board.firmware.fw_ddk_version = k.ddk;
      rig.board.firmware.fw_bvnc = k.bvnc;
      rig.board.firmware.fw_build_options = k.options;
      rig.board.firmware.fill_compat = k.fill;
      CHECK(rig.device.start(rig.config()) == DeviceError::Incompatible && rig.device.compat() == k.want);
      expect_undone(rig);
    }
  }
  {  // An SPU mask that leaves no SPU.
    Rig rig;
    PvrRogueVolcanicDeviceConfig c = rig.config();
    c.available_spu_mask = 0;
    CHECK(rig.device.start(c) == DeviceError::BadConfig && rig.device.init_error() == VolcanicInitError::SpuMask);
    expect_undone(rig);
  }
  // Memory running out at every allocation: refused cleanly each time, then started.
  for (VolcanicCore core : {VolcanicCore::RiscvEcc, VolcanicCore::Meta}) {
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
      CHECK(error == DeviceError::OutOfMemory || error == DeviceError::NoFirmware);   // (the file is read into allocated memory too)
      if (error != DeviceError::OutOfMemory && error != DeviceError::NoFirmware) printf("  allocation %u: %s\n", n, device_error_name(error));
      expect_undone(rig);
      CHECK(rig.board.arena.live_heap_allocations() == heap);
    }
    CHECK(started);
  }
}

// --- Interrupts and the firmware CCB (section 14).

void test_interrupts() {
  for (bool line : {true, false}) {
    Rig rig;
    PvrRogueVolcanicDeviceConfig c = rig.config();
    c.has_interrupt = line;
    CHECK(rig.device.start(c) == DeviceError::None);
    CHECK(rig.device.interrupt_driven() == line);
    // A context reset, a page fault and a statistics update; the deferred work drains them when the interrupt count moved.
    CHECK(rig.board.firmware.push_fwccb(kFwContextReset) && rig.board.firmware.push_fwccb(kFwPageFault) && rig.board.firmware.push_fwccb(kFwStats, {}, 0));
    if (line) rig.board.raise();
    rig.device.poll();
    PvrRogueVolcanicDeviceStatistics s = rig.device.statistics();
    CHECK(s.context_resets == 1 && s.page_faults == 1 && s.fwccb_other == 1);
    CHECK(rig.board.firmware.fwccb_read_offset() == 3);
    // The firmware's interrupt was acknowledged (IRQ_OS0_EVENT_CLEAR).
    CHECK(rig.board.firmware.irq_clears >= 1);
    // An interrupt that is not this device's (nothing pending): the routine says so.
    if (line) {
      const uint32_t clears = rig.board.firmware.irq_clears;
      rig.board.raise();
      CHECK(rig.board.firmware.irq_clears == clears);
    }
    // A firmware CCB command without the magic is dropped.
    CHECK(rig.board.firmware.push_fwccb(0x12345678u));
    if (line) rig.board.raise();
    rig.device.poll();
    CHECK(rig.device.runtime()->dropped() == 1 && rig.device.statistics().fwccb_other == 1);
    CHECK(rig.clean());
    rig.device.stop();
    expect_undone(rig);
  }
}

void test_safety_events() {
  // 35.2.1632.34: WATCHDOG_TIMER with PIPEDM 0 (bit 19) and ECC_RAMS (FAULT_FW, bit 14).
  Rig rig;
  CHECK(rig.device.start(rig.config()) == DeviceError::None);
  rig.board.firmware.raise_safety(1u << 19);
  rig.board.raise();
  rig.device.poll();
  CHECK(rig.device.last_reset_reason() == VolcanicResetReason::FwWatchdog && rig.device.statistics().safety_events == 1);
  // An uncorrected SLC ECC error (FAULT_FW_STATUS bit 1), written back to FAULT_FW_CLEAR.
  rig.board.fault_fw = 1u << 1;
  rig.board.firmware.raise_safety(1u << 14);
  rig.board.raise();
  rig.device.poll();
  CHECK(rig.device.last_reset_reason() == VolcanicResetReason::FwEccErr && rig.board.fault_fw == 0);
  // A corrected one (bit 17).
  rig.board.fault_fw = 1u << 17;
  rig.board.firmware.raise_safety(1u << 14);
  rig.board.raise();
  rig.device.poll();
  CHECK(rig.device.last_reset_reason() == VolcanicResetReason::FwEccOk && rig.device.statistics().safety_events == 3);
  // The firmware recovers by itself: nothing was reset.
  CHECK(rig.device.statistics().hard_resets == 0 && rig.device.statistics().soft_resets == 0 && rig.board.firmware.boots() == 1);
  CHECK(rig.clean());
  rig.device.stop();
  expect_undone(rig);
}

// --- Runtime PM (section 15).

void test_runtime_pm() {
  Rig rig;
  CHECK(rig.device.start(rig.config()) == DeviceError::None);
  // Idle at probe: it autosuspends after 50 ms with POW forced idle, then off, RGXStop and the power cut.
  rig.run_for(40'000);
  CHECK(rig.device.powered());
  rig.run_for(20'000);
  CHECK(!rig.device.powered() && rig.device.statistics().autosuspends == 1 && rig.board.resources.all_off());
  CHECK(count_pow(rig.board.firmware, kPowForcedIdle, kForceIdle) == 1 && count_pow(rig.board.firmware, kPowOff) == 1);
  CHECK(rig.board.lines.attached(PvrRogueVolcanicBoard::kInterrupt) == 0);
  // acquire() powers it up again: RGXStart, a second boot over the kept objects, the line, the watchdog.
  CHECK(rig.device.acquire() == DeviceError::None);
  CHECK(rig.device.powered() && rig.board.firmware.boots() == 2 && rig.board.releases == 2 && rig.device.watchdog_armed());
  CHECK(rig.board.lines.attached(PvrRogueVolcanicBoard::kInterrupt) == 1);
  // Held: no autosuspend.
  rig.run_for(200'000);
  CHECK(rig.device.powered());
  rig.device.release();
  rig.run_for(60'000);
  CHECK(!rig.device.powered() && rig.device.statistics().autosuspends == 2);
  // A firmware that is not idle is not powered off.
  CHECK(rig.device.acquire() == DeviceError::None);
  rig.device.release();
  rig.board.firmware.auto_run = false;
  CHECK(rig.device.runtime()->send(volcanic_health_check_command(), nullptr) == FwStatus::Ok);   // (left in the kernel CCB)
  rig.run_for(100'000);
  CHECK(rig.device.powered());
  rig.board.firmware.auto_run = true;
  rig.board.firmware.process_kccb();
  rig.run_for(60'000);
  CHECK(!rig.device.powered());
  CHECK(rig.device.statistics().power_ons == 3);
  CHECK(rig.clean());
  if (!rig.clean()) rig.dump();
  rig.device.stop();
  expect_undone(rig);
}

void test_power_refusals() {
  {  // FORCE_IDLE refused twice, then granted.
    Rig rig;
    CHECK(rig.device.start(rig.config()) == DeviceError::None);
    rig.board.firmware.refuse_force_idle = 2;
    rig.run_for(60'000);
    CHECK(!rig.device.powered() && rig.device.statistics().power_refusals == 2);
    CHECK(count_pow(rig.board.firmware, kPowForcedIdle, kForceIdle) == 3);
    rig.device.stop();
    expect_undone(rig);
  }
  {  // FORCE_IDLE refused for 1 s: the power-off is given up and the forced idle cancelled; tried again later.
    Rig rig;
    CHECK(rig.device.start(rig.config()) == DeviceError::None);
    rig.board.firmware.refuse_force_idle = 1'000'000;
    CHECK(!rig.device.suspend());
    CHECK(rig.device.powered() && count_pow(rig.board.firmware, kPowForcedIdle, kCancelIdle) == 1);
    rig.board.firmware.refuse_force_idle = 0;
    CHECK(rig.device.suspend() && !rig.device.powered());
    CHECK(rig.device.resume() == DeviceError::None);
    rig.device.stop();
    expect_undone(rig);
  }
  {  // OFF_REQ refused: the core stays powered, the forced idle is cancelled.
    Rig rig;
    CHECK(rig.device.start(rig.config()) == DeviceError::None);
    rig.board.firmware.refuse_off = true;
    CHECK(!rig.device.suspend() && rig.device.powered());
    CHECK(count_pow(rig.board.firmware, kPowForcedIdle, kCancelIdle) == 1);
    rig.board.firmware.refuse_off = false;
    rig.device.stop();
    expect_undone(rig);
  }
  {  // The power-sync word never turns non-zero: HOST_TIMEOUT, the core stays powered; a stop takes it away all the same.
    Rig rig;
    CHECK(rig.device.start(rig.config()) == DeviceError::None);
    rig.board.firmware.skip_power_sync = true;
    CHECK(!rig.device.suspend() && rig.device.powered());
    CHECK(count_pow(rig.board.firmware, kPowForcedIdle, kHostTimeout) == 1);
    rig.device.stop();
    expect_undone(rig);
  }
}

void test_suspend_resume() {
  Rig rig;
  CHECK(rig.device.start(rig.config()) == DeviceError::None);
  CHECK(rig.device.acquire() == DeviceError::None);
  CHECK(rig.device.suspend() && !rig.device.powered() && rig.board.resources.all_off());
  CHECK(rig.device.acquire() == DeviceError::Suspended);
  // A user held it: resume powers it up again.
  CHECK(rig.device.resume() == DeviceError::None && rig.device.powered() && rig.board.firmware.boots() == 2);
  rig.device.release();
  CHECK(rig.device.suspend());
  rig.device.release();   // (nobody holds it any more: an unbalanced release is ignored)
  CHECK(rig.device.resume() == DeviceError::None && !rig.device.powered());   // powered by the next acquire()
  CHECK(rig.clean());
  rig.device.stop();
  expect_undone(rig);
}

// --- SPU mask (section 15, RGXPowUnitsChange).

void test_spu_mask() {
  Rig rig;
  const uint32_t all = volcanic_all_spu_mask(rig.info);
  CHECK(all == 0x3);   // (two SPUs on 35.2.1632.34)
  CHECK(rig.device.start(rig.config()) == DeviceError::None);
  using SpuChange = PvrRogueVolcanicFwRuntime::SpuChange;
  CHECK(rig.device.spu_mask() == all);
  // Running: forced idle, NUM_UNITS_CHANGE with the new mask (no RAC on POWER_ISLAND_VERSION < 3), cancelled idle.
  CHECK(rig.device.change_spu_mask(0x1) == SpuChange::Done && rig.device.spu_mask() == 0x1);
  CHECK(rig.board.firmware.unit_changes.size() == 1 && rig.board.firmware.unit_changes[0].first == 0x1);
  CHECK(count_pow(rig.board.firmware, kPowForcedIdle, kForceIdle) == 1 && count_pow(rig.board.firmware, kPowUnits) == 1 &&
        count_pow(rig.board.firmware, kPowForcedIdle, kCancelIdle) == 1);
  // Bad masks: nothing sent, nothing changed.
  const size_t commands = rig.board.firmware.commands.size();
  CHECK(rig.device.change_spu_mask(0) == SpuChange::BadMask && rig.device.change_spu_mask(0x4) == SpuChange::BadMask);
  CHECK(rig.board.firmware.commands.size() == commands && rig.device.spu_mask() == 0x1);
  // The firmware will not idle: NotIdle, the mask kept.
  rig.board.firmware.refuse_force_idle = 1'000'000;
  CHECK(rig.device.change_spu_mask(0x2) == SpuChange::NotIdle && rig.device.spu_mask() == 0x1);
  rig.board.firmware.refuse_force_idle = 0;
  // Off: stored, taken by the next boot (the firmware model checks RUNTIME_CFG at boot).
  rig.run_for(60'000);
  CHECK(!rig.device.powered());
  CHECK(rig.device.change_spu_mask(0x2) == SpuChange::Stored && rig.device.spu_mask() == 0x2);
  CHECK(rig.device.acquire() == DeviceError::None && rig.board.firmware.boots() == 2);
  CHECK(rig.device.objects().runtime_cfg().read(vfwif::RuntimeCfg::ui32PowUnitsState) == 0x2);
  rig.device.release();
  CHECK(rig.device.statistics().spu_changes == 2);
  CHECK(rig.clean());
  if (!rig.clean()) rig.dump();
  rig.device.stop();
  expect_undone(rig);
}

// --- Watchdog and recovery.

void test_watchdog() {
  Rig rig;
  CHECK(rig.device.start(rig.config()) == DeviceError::None);
  CHECK(rig.device.acquire() == DeviceError::None && rig.device.watchdog_armed());
  // Idle firmware: HEALTH_CHECK every 500 ms.
  rig.run_for(510'000);
  CHECK(rig.device.statistics().health_checks == 1 && count_type(rig.board.firmware, kHealth) == 1);
  // A hung firmware: the next period sees the health check done, the one after sends another, which stays in the kernel CCB; two stalled periods
  // are a hard reset.
  rig.board.firmware.stalled = true;
  rig.run_for(500'000);   // (the health check counted as progress)
  rig.run_for(500'000);   // (a second health check sent, not taken)
  CHECK(rig.device.statistics().health_checks == 2 && !rig.device.runtime()->kccb_empty());
  rig.run_for(500'000);
  CHECK(rig.device.statistics().stalls == 1 && rig.device.statistics().hard_resets == 0);
  const uint32_t cuts = rig.board.power_cuts;
  rig.board.firmware.stalled = false;   // (the reset brings it back)
  rig.run_for(500'000);
  CHECK(rig.device.statistics().stalls == 2 && rig.device.statistics().hard_resets == 1);
  // Hard reset: no POW, RGXStop, power cut, every object initialised again (the CCBs empty), the image copied in again, a new boot.
  CHECK(rig.board.power_cuts == cuts + 1 && rig.board.firmware.boots() == 2 && rig.device.powered() && rig.device.watchdog_armed());
  CHECK(rig.device.runtime()->kccb_empty() && rig.device.objects().kccb_ctl().read32(0) == 0);
  CHECK(rig.board.lines.attached(PvrRogueVolcanicBoard::kInterrupt) == 1);
  rig.device.release();
  CHECK(rig.clean());
  if (!rig.clean()) rig.dump();
  rig.device.stop();
  expect_undone(rig);
}

void test_soft_reset() {
  {  // REQUEST_GPU_RESTART: POW forced idle and off, RGXStop, the HWR flags cleared, a new boot (the objects kept).
    Rig rig;
    CHECK(rig.device.start(rig.config()) == DeviceError::None);
    const vfwif::Member flags = rig.device.objects().layout().sysdata_hwr_state_flags;
    rig.device.objects().sysdata().write32(flags.offset, 0x40 | 0x80 | 0x1);
    const uint32_t cuts = rig.board.power_cuts;
    CHECK(rig.board.firmware.push_fwccb(kFwRestart));
    rig.board.raise();
    rig.device.poll();
    PvrRogueVolcanicDeviceStatistics s = rig.device.statistics();
    CHECK(s.restart_requests == 1 && s.soft_resets == 1 && s.hard_resets == 0);
    CHECK(rig.board.firmware.boots() == 2 && rig.board.power_cuts == cuts && rig.device.powered() && rig.device.watchdog_armed());
    CHECK(rig.device.objects().sysdata().read32(flags.offset) == 0x1);
    CHECK(count_pow(rig.board.firmware, kPowForcedIdle, kForceIdle) == 1 && count_pow(rig.board.firmware, kPowOff) == 1);
    CHECK(rig.board.lines.attached(PvrRogueVolcanicBoard::kInterrupt) == 1);
    CHECK(rig.clean());
    if (!rig.clean()) rig.dump();
    rig.device.stop();
    expect_undone(rig);
  }
  {  // A firmware that does not answer the forced idle: the soft reset becomes a hard reset.
    Rig rig;
    CHECK(rig.device.start(rig.config()) == DeviceError::None);
    rig.board.firmware.skip_power_sync = true;
    CHECK(rig.device.soft_reset() == DeviceError::None);
    rig.board.firmware.skip_power_sync = false;
    CHECK(rig.device.statistics().soft_resets == 1 && rig.device.statistics().hard_resets == 1 && rig.board.firmware.boots() == 2);
    rig.device.stop();
    expect_undone(rig);
  }
  {  // Unpowered: nothing to restart.
    Rig rig;
    CHECK(rig.device.start(rig.config()) == DeviceError::None);
    rig.run_for(60'000);
    CHECK(!rig.device.powered() && rig.device.soft_reset() == DeviceError::None && rig.device.hard_reset() == DeviceError::None);
    CHECK(rig.board.firmware.boots() == 1);
    rig.device.stop();
    expect_undone(rig);
  }
}

void test_flush_and_lost() {
  {  // MMUCACHE with the Volcanic flags only (no Rogue TLB bits).
    Rig rig;
    CHECK(rig.device.start(rig.config()) == DeviceError::None);
    CHECK(rig.device.flush_mmu(0x1 | 0x2 | 0x4 | 0x8 | 0x10 | 0x800) == FwStatus::Ok);
    CHECK(rig.board.firmware.mmu_flushes.size() == 1 && rig.board.firmware.mmu_flushes[0] == (0x1u | 0x2 | 0x4 | 0x800));
    CHECK(rig.device.flush_mmu(0) == FwStatus::Ok && rig.board.firmware.mmu_flushes.size() == 1);   // nothing to flush
    // A flush that does not complete: hard reset and one more try, which works.
    rig.board.firmware.stalled = true;
    rig.board.time.at(500'000, [&rig] { rig.board.firmware.stalled = false; });   // (the kick of the first one is lost; the reset brings it back)
    const FwStatus retried = rig.device.flush_mmu(0x1);
    CHECK(retried == FwStatus::Ok);
    if (retried != FwStatus::Ok)
      printf("  flush %d: failures %u resets %u lost %d stalled %d %s\n", int(retried), rig.device.statistics().mmu_flush_failures,
             rig.device.statistics().hard_resets, rig.device.lost(), rig.board.firmware.stalled, volcanic_error_name(rig.device.volcanic_error()));
    CHECK(rig.device.statistics().mmu_flush_failures == 1 && rig.device.statistics().hard_resets == 1 && !rig.device.lost());
    CHECK(rig.clean());
    rig.device.stop();
    expect_undone(rig);
  }
  {  // It never completes: the device is lost (line off, power off, every request refused).
    Rig rig;
    CHECK(rig.device.start(rig.config()) == DeviceError::None);
    rig.board.firmware.stalled = true;
    CHECK(rig.device.flush_mmu(0x1) == FwStatus::TimedOut);
    CHECK(rig.device.lost() && !rig.device.powered() && rig.device.statistics().mmu_flush_failures == 2);
    CHECK(rig.board.resources.all_off() && rig.board.lines.attached(PvrRogueVolcanicBoard::kInterrupt) == 0);
    CHECK(rig.device.acquire() == DeviceError::Lost && rig.device.hard_reset() == DeviceError::Lost && rig.device.flush_mmu(1) == FwStatus::NotRunning);
    CHECK(rig.device.suspend() && rig.device.resume() == DeviceError::Lost);
    rig.device.stop();
    expect_undone(rig);
  }
  {  // A hard reset whose firmware does not boot again: lost.
    Rig rig;
    CHECK(rig.device.start(rig.config()) == DeviceError::None);
    rig.board.never_boot = true;
    CHECK(rig.device.hard_reset() == DeviceError::Lost && rig.device.lost() && rig.board.resources.all_off());
    rig.device.stop();
    expect_undone(rig);
  }
  {  // RGXStop times out in a hard reset (JONES never idle): lost.
    Rig rig;
    CHECK(rig.device.start(rig.config()) == DeviceError::None);
    rig.board.regs.define(PvrRogueVolcanicBoard::kJonesIdle).reset_value(0);
    CHECK(rig.device.hard_reset() == DeviceError::Lost && rig.device.volcanic_error() == VolcanicError::JonesBusy);
    rig.device.stop();
    expect_undone(rig);
  }
}

// --- Section 3, multi-core.

void test_multicore() {
  PvrRogueVolcanicInfo multi = info_of(VolcanicCore::RiscvEcc), single = info_of(VolcanicCore::Meta);
  CHECK(multi.has(VFeature::GpuMulticoreSupport) && !single.has(VFeature::GpuMulticoreSupport));
  drivertest::RegisterModel regs("mc", 0x10000, nullptr, true);
  uint32_t domain = 3, word = 0;
  regs.define(0x24F8).width(4).on_read([&](uint64_t) { return uint64_t{domain}; });
  regs.define(0x24E8).width(4).on_read([&](uint64_t) { return uint64_t{word}; });
  MulticoreInfo out;
  // ID 1; cores 0 and 1 name primary 1, core 2 names 0: core 1 primary, core 0 a member, core 2 outside the domain.
  word = 1 | (1u << 3) | (1u << 6) | (0u << 9);
  CHECK(read_volcanic_multicore(regs, multi, &out) == MulticoreError::None);
  CHECK(out.read && out.cores == 3);
  CHECK(out.core[1].id == 1 && out.core[1].primary && out.core[1].compute && out.core[1].geometry && out.core[1].fragment && out.core[1].readable);
  CHECK(out.core[0].id == 0 && !out.core[0].primary && out.core[0].fragment && out.core[0].readable);
  CHECK(out.core[2].id == 2 && !out.core[2].primary && !out.core[2].compute && !out.core[2].readable);
  // Eight cores, the top one at bits 26:24.
  domain = 8;
  word = 7u | (7u << 24);
  CHECK(read_volcanic_multicore(regs, multi, &out) == MulticoreError::None && out.cores == 8 && out.core[7].primary && !out.core[0].compute);
  // GPU_COUNT 0 and 9: refused, one core reported.
  for (uint32_t bad : {0u, 9u}) {
    domain = bad;
    CHECK(read_volcanic_multicore(regs, multi, &out) == MulticoreError::TooManyCores && out.cores == 1 && out.core[0].primary);
  }
  // Without the feature nothing is read.
  const uint64_t reads = regs.read_count(0x24F8);
  CHECK(read_volcanic_multicore(regs, single, &out) == MulticoreError::None && !out.read && out.cores == 1 && regs.read_count(0x24F8) == reads);
  CHECK(regs.violations().empty());
  CHECK(volcanic_core_model_name(Bvnc{30, 3, 408, 101}) != nullptr && std::string(volcanic_core_model_name(Bvnc{35, 9, 408, 101})) == "BXM-8-256");
  CHECK(volcanic_core_model_name(Bvnc{35, 2, 1632, 34}) == nullptr);
}

// --- Through the registry: the Rogue device hands a Volcanic core over.

void test_registry() {
  for (VolcanicCore core : {VolcanicCore::RiscvEcc, VolcanicCore::Meta, VolcanicCore::Lockstep}) {
    PvrRogueVolcanicBoard board(core);
    const PvrRogueVolcanicInfo info = info_of(core);
    board.firmware.all_spu = volcanic_all_spu_mask(info);
    board.firmware.bindless = info.has(VFeature::BindlessImageAndTextureState);
    driver::DriverRegistry registry;
    register_pvr_rogue(registry);
    driver::DriverHost host(registry, board.services());
    const driver::DriverHost::Started started = host.start_platform_devices(board.bus);
    CHECK(started.matched == 1 && started.started == 1);
    driver::IDriverInstance* instance = host.instance(0);
    CHECK(instance != nullptr);
    if (!instance) continue;
    const std::string text = pvrtest::volcanic_bvnc_text(board.facts.bvnc);
    const std::string status = instance->status();
    const std::string want = "running: Volcanic BVNC " + text + (board.facts.riscv ? ", RISC-V" : ", META") + " firmware DDK 26.1, interrupts";
    CHECK(status == want);
    if (status != want) printf("  status: %s\n", status.c_str());
    // The Rogue device looked at CORE_ID first (one power cycle), then the Volcanic device started.
    CHECK(board.power_cuts == 1 && board.firmware.boots() == 1);
    IGpuProbe* probe = instance->probe();
    CHECK(probe != nullptr);
    if (probe) {
      const std::string name = std::string("PowerVR ") + (core == VolcanicCore::Meta ? "BXM-8-256" : "Volcanic") + " (" + text + ")";
      CHECK(probe->start() && name == probe->name() && std::string(probe->status()) == "identified");
      CHECK(probe->vram_bytes() == 0 && probe->temperature_millicelsius() == -1 && probe->resume());
    }
    // No shader compiler on a Volcanic core (its USC instruction set is not in the document).
    CHECK(instance->shader_backend() == nullptr);
    CHECK(host.suspend_all() == 1 && std::string(instance->status()) == "suspended" && board.resources.all_off());
    const uint32_t resumed = host.resume_all();
    CHECK(resumed == 1 && std::string(instance->status()) == "running: resumed" + want.substr(7));
    if (resumed != 1 || std::string(instance->status()) != "running: resumed" + want.substr(7)) printf("  resumed %u: %s\n", resumed, instance->status());
    host.stop_all();
    CHECK(board.resources.all_off() && board.arena.live_device_allocations() == 0);
    CHECK(board.firmware.violations().empty() && board.regs.violations().empty());
    for (const std::string& v : board.firmware.violations()) printf("  firmware: %s\n", v.c_str());
    for (const auto& v : board.regs.violations()) printf("  registers: %s\n", v.c_str());
  }
  {  // No firmware file: the status names the first file the DDK asks for.
    PvrRogueVolcanicBoard board;
    driver::DriverRegistry registry;
    register_pvr_rogue(registry);
    driver::DriverServices services = board.services();
    services.firmware = nullptr;
    driver::DriverBindContext context;
    context.services = services;
    context.platform_device = &board.node();
    UniquePointer<driver::IDriverInstance> instance = registry.at(0)->create(context);
    CHECK(instance && !instance->start());
    CHECK(instance && std::string(instance->status()) == "Volcanic: no firmware: rgx.fw.35.2.1632.34");
    CHECK(instance && instance->probe() == nullptr);
    CHECK(board.resources.all_off() && board.arena.live_device_allocations() == 0);
  }
  {  // A firmware that does not boot: the status names the boot stage.
    PvrRogueVolcanicBoard board;
    board.never_boot = true;
    board.firmware.boot_stage = 4;
    driver::DriverRegistry registry;
    register_pvr_rogue(registry);
    driver::DriverBindContext context;
    context.services = board.services();
    context.platform_device = &board.node();
    UniquePointer<driver::IDriverInstance> instance = registry.at(0)->create(context);
    CHECK(instance && !instance->start());
    CHECK(instance && std::string(instance->status()) == "Volcanic: firmware did not boot: stage 4");
    CHECK(board.resources.all_off());
  }
}

}  // namespace

int main() {
  test_start_cores();
  test_start_failures();
  test_interrupts();
  test_safety_events();
  test_runtime_pm();
  test_power_refusals();
  test_suspend_resume();
  test_spu_mask();
  test_watchdog();
  test_soft_reset();
  test_flush_and_lost();
  test_multicore();
  test_registry();
  if (g_failed) {
    printf("PvrRogueVolcanicDeviceTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("PvrRogueVolcanicDeviceTest: all passed\n");
  return 0;
}
