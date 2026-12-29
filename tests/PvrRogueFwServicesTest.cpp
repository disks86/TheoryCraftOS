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

// The firmware services of docs/Hardware/Imagination/PowerVrRogue.FirmwareServices.md that the PowerVR Rogue unit drives (the Linux driver leaves
// them off): the KCCB commands byte by byte; partial-render buffers (creation rules, the firmware object, FWCCB ZSBUFFER_BACKING / UNBACKING
// answered with the mapping, the MMU flush and the *_UPDATE reply, failures replied with done = 0, the buffers in geometry and fragment jobs and
// their cleanup controls in the fragment KICK, a hard reset writing them again, CLEANUP type ZSBUFFER with its busy retry, the pages unbacked
// after it); SLCFLUSHINVAL of a context and a range with the poll-failure flag; the register-configuration lists and their rules, replayed after
// a hard reset; TIMER's torn read, the time-correlation ring and its factor; the core clock change in the DDK's order and its failures; and the
// multicore registers. On the board of tests/FakePvrRogueBoard.hpp with the firmware model of tests/FakePvrRogueFwProcessor.hpp.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>
#include "FakePvrRogueBoard.hpp"
#include "FakePvrRogueStreamBuilder.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueRegisters.hpp"

using namespace hardware;
using namespace hardware::pvr_rogue;
using pvrtest::BoardCore;
using pvrtest::PvrRogueBoard;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kMagic = 0x2ABC0000u;
constexpr uint32_t kPow = kMagic | 107, kCleanup = kMagic | 106, kMmu = kMagic | 102, kClock = kMagic | 204, kRegConfig = kMagic | 200;
constexpr uint64_t kZsAddress = 0x80'0100'0000ull;   // (general heap)
constexpr uint64_t kMapped = 0x80'0200'0000ull;

struct Rig {
  PvrRogueBoard board;
  PvrRoguePower power;
  PvrRogueDevice device;
  explicit Rig(BoardCore core = BoardCore::Bxs, uint32_t cores = 0, uint32_t width = 16, bool with_resources = true)
      : board(core, cores, width), power(with_resources ? &board.resources : nullptr, board.node(), board.time), device(board.arena) {
    if (!with_resources) board.regs.set_dead(false);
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
    if (!c.power->assumed_on()) return c;
    c.core_clock_hz = PvrRogueBoard::kCoreClockHz;
    return c;
  }
  bool clean() const { return board.firmware.violations().empty() && board.regs.violations().empty() && board.resources.unbalanced == 0; }
  void dump() const {
    for (const std::string& v : board.firmware.violations()) printf("  firmware: %s\n", v.c_str());
    for (const auto& v : board.regs.violations()) printf("  registers: %s\n", v.c_str());
  }
};

uint32_t count_commands(const pvrtest::FakePvrRogueFwProcessor& fw, uint32_t type, int64_t word8 = -1, int64_t word12 = -1) {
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
// The index in fw.commands of the first command of `type` from `from` on (or SIZE_MAX).
size_t find_command(const pvrtest::FakePvrRogueFwProcessor& fw, uint32_t type, size_t from = 0, int64_t word8 = -1, int64_t word12 = -1) {
  for (size_t i = from; i < fw.commands.size(); ++i) {
    uint32_t w8, w12;
    memcpy(&w8, fw.commands[i].bytes.data() + 8, 4);
    memcpy(&w12, fw.commands[i].bytes.data() + 12, 4);
    if (fw.commands[i].type == type && (word8 < 0 || w8 == uint32_t(word8)) && (word12 < 0 || w12 == uint32_t(word12))) return i;
  }
  return SIZE_MAX;
}
std::vector<uint8_t> id_payload(uint32_t id) {
  std::vector<uint8_t> p(4);
  memcpy(p.data(), &id, 4);
  return p;
}

// --- The commands.

void test_builders() {
  const FwCommand back = make_zs_buffer_update(true, 0xD0001234u, true);
  CHECK(back.type() == (kMagic | 108) && back.get32(8) == 0xD0001234u && back.get8(12) == 1 && back.get32(0) == (kMagic | 108));
  const FwCommand unback = make_zs_buffer_update(false, 0xD0005678u, false);
  CHECK(unback.type() == (kMagic | 109) && unback.get32(8) == 0xD0005678u && unback.get8(12) == 0);

  const FwCommand ctx = make_slc_flush_context(0xD00ABC00u, false);
  CHECK(ctx.type() == (kMagic | 105) && ctx.get32(8) == 0xD00ABC00u && ctx.get8(12) == 0 && ctx.get8(16) == 1 && ctx.get64(24) == 0 && ctx.get64(32) == 0);
  const FwCommand range = make_slc_flush_range(0x80'1234'5000ull, 0x3000, true);
  CHECK(range.get32(8) == 0 && range.get8(12) == 1 && range.get8(16) == 0 && range.get64(24) == 0x80'1234'5000ull && range.get64(32) == 0x3000);

  const FwCommand add = make_reg_config_command(RegConfigCommand::Add, RegConfigType::Frag, {0x0A08, 0xFF00, 0x1200});
  CHECK(add.type() == kRegConfig && add.get32(8) == 101 && add.get32(12) == 3 && add.get64(16) == 0x0A08 && add.get64(24) == 0xFF00 && add.get64(32) == 0x1200);
  const FwCommand clear = make_reg_config_command(RegConfigCommand::Clear);
  CHECK(clear.get32(8) == 102 && clear.get32(12) == 0 && clear.get64(16) == 0);
  CHECK(make_reg_config_command(RegConfigCommand::Enable).get32(8) == 103 && make_reg_config_command(RegConfigCommand::Disable).get32(8) == 104);
  CHECK(kRegConfigMaxRecords == 512);

  const FwCommand clock = make_core_clock_change_command(650'000'000u);
  CHECK(clock.type() == kClock && clock.get32(8) == 650'000'000u);
}

void test_reg_config_rules() {
  drivertest::DmaArena arena;
  PvrRogueRegConfigLists lists(arena);
  CHECK(lists.add(RegConfigType::PowerOn, {1, 2, 3}) == RegConfigError::None);
  CHECK(lists.add(RegConfigType::PowerOn, {4, 5, 6}) == RegConfigError::None);
  CHECK(lists.add(RegConfigType::Geom, {7, 8, 9}) == RegConfigError::None);
  CHECK(lists.check_add(RegConfigType::DustChange) == RegConfigError::OutOfOrder);   // below the last one
  CHECK(lists.check_add(RegConfigType::Geom) == RegConfigError::None);              // the same type: non-decreasing
  CHECK(lists.check_add(RegConfigType::All) == RegConfigError::BadType && lists.check_add(static_cast<RegConfigType>(9)) == RegConfigError::BadType);
  CHECK(lists.count() == 3 && lists.count(RegConfigType::PowerOn) == 2 && lists.count(RegConfigType::Geom) == 1);
  lists.set_enabled(true);
  CHECK(lists.add(RegConfigType::Tdm, {1, 1, 1}) == RegConfigError::Enabled && lists.count() == 3);
  lists.set_enabled(false);
  lists.clear();
  CHECK(lists.count() == 0 && lists.check_add(RegConfigType::PowerOn) == RegConfigError::None);
  for (uint32_t i = 0; i < 512; ++i) CHECK(lists.add(RegConfigType::Tdm, {i, 0, 0}) == RegConfigError::None);
  CHECK(lists.add(RegConfigType::Tdm, {0, 0, 0}) == RegConfigError::Full && lists.count() == 512);
  CHECK(lists.entries()[511].record.address == 511);
  CHECK(std::string(reg_config_error_name(RegConfigError::Full)) == "lists full");
}

// --- TIMER and time correlation (section 5).

void test_timer_and_correlation() {
  CHECK(time_corr_delta_factor(800'000'000u) == ((256ull * 1000000) << 20) / 800000);
  CHECK(time_corr_delta_factor(799'999'600u) == time_corr_delta_factor(800'000'000u));   // rounded to the nearest kHz
  CHECK(time_corr_delta_factor(499) == 0 && time_corr_delta_factor(500) == (256ull * 1000000) << 20);
  // d ticks of 256 clocks at 800 MHz are d * 320 ns.
  CHECK(time_corr_delta_factor(800'000'000u) == 335544320 && ((1000ull * time_corr_delta_factor(800'000'000u)) >> 20) == 320000);
  CHECK(!timer_read_torn(0) && timer_read_torn(1ull << 31) && !timer_read_torn((1ull << 31) | (1ull << 63)) && timer_read_torn(1ull << 63));

  Rig rig;
  CHECK(rig.device.start(rig.config()) == DeviceError::None);
  // An entry at the boot: the core clock, TIMER, the host time.
  const PvrRogueFwObject& util = rig.device.objects().gpu_util();
  CHECK(rig.device.statistics().time_correlations == 1);
  CHECK(util.read32(fwif::RogueFwifGpuUtilFwcb::time_corr_seq_count.offset) == 1);
  TimeCorrelation latest = latest_time_correlation(util);
  CHECK(latest.core_clock_hz == PvrRogueBoard::kCoreClockHz && latest.os_timestamp_ns == latest.os_mono_timestamp_ns);
  CHECK(latest.cr_timestamp == ((rig.board.timer_base + latest.os_timestamp_ns / 1000) & kTimerValueMask));
  const uint32_t entry1 = fwif::RogueFwifGpuUtilFwcb::time_corr.offset + 1 * fwif::RogueFwifTimeCorr::kSize;
  CHECK(util.read64(entry1 + fwif::RogueFwifTimeCorr::cr_delta_to_os_delta_kns.offset) == time_corr_delta_factor(800'000'000u));
  // The torn read is read again.
  const uint32_t reads = rig.board.timer_reads;
  rig.board.timer_tear = true;
  const uint64_t timer = read_gpu_timer(rig.board.regs);
  CHECK(rig.board.timer_reads == reads + 2 && timer == ((rig.board.timer_base + rig.board.time.now_us()) & kTimerValueMask));
  // Periodically while powered: once a second.
  rig.board.time.advance(kTimeCorrPeriodUs / 2);
  rig.device.poll();
  const uint32_t before = rig.device.statistics().time_correlations;
  rig.board.time.advance(kTimeCorrPeriodUs);
  CHECK(rig.device.acquire() == DeviceError::None);
  rig.device.poll();
  CHECK(rig.device.statistics().time_correlations == before + 1);
  rig.device.release();
  // The ring: entry (seq + 1) % 256, wrapping.
  TimeCorrelation e;
  e.core_clock_hz = 123'000'000;
  uint32_t seq = 0;
  for (uint32_t i = 0; i < 300; ++i) {
    e.cr_timestamp = i | (0xFFFFull << 48);   // (bits above 47 dropped)
    CHECK(add_time_correlation(util, e, &seq));
  }
  CHECK(seq == util.read32(fwif::RogueFwifGpuUtilFwcb::time_corr_seq_count.offset));
  latest = latest_time_correlation(util);
  CHECK(latest.cr_timestamp == 299 && latest.core_clock_hz == 123'000'000);
  const uint32_t at = fwif::RogueFwifGpuUtilFwcb::time_corr.offset + (seq % 256) * fwif::RogueFwifTimeCorr::kSize;
  CHECK(util.read64(at + fwif::RogueFwifTimeCorr::cr_timestamp.offset) == 299);
  CHECK(!add_time_correlation(PvrRogueFwObject(), e));
  // An autosuspended core gets a new entry when it is powered again.
  rig.board.time.advance(kAutosuspendUs * 2);
  rig.device.poll();
  CHECK(!rig.device.powered());
  const uint32_t off = rig.device.statistics().time_correlations;
  CHECK(rig.device.acquire() == DeviceError::None && rig.device.statistics().time_correlations == off + 1);
  rig.device.release();
  rig.device.stop();
  CHECK(rig.clean());
  if (!rig.clean()) rig.dump();
}

// --- Core clock change (section 5).

void test_clock_change() {
  Rig rig;
  auto& fw = rig.board.firmware;
  CHECK(rig.device.start(rig.config()) == DeviceError::None);
  CHECK(rig.device.acquire() == DeviceError::None);
  const size_t first = fw.commands.size();
  const uint32_t entries = rig.device.statistics().time_correlations;
  CHECK(rig.device.set_core_clock(600'000'000) == DeviceError::None);
  // The DDK's order: FORCED_IDLE, (closing entry), clock, runtime_cfg, (new entry), CORECLKSPEEDCHANGE, CANCEL_FORCED_IDLE.
  const size_t idle = find_command(fw, kPow, first, 2, 1);
  const size_t told = find_command(fw, kClock, first);
  const size_t cancel = find_command(fw, kPow, first, 2, 2);
  CHECK(idle != SIZE_MAX && told != SIZE_MAX && cancel != SIZE_MAX && idle < told && told < cancel);
  CHECK(fw.clock_changes.size() == 1 && fw.clock_changes[0] == 600'000'000u);
  CHECK(rig.board.resources.rate(rig.board.node(), "core") == 600'000'000u && rig.device.core_clock_hz() == 600'000'000u);
  CHECK(rig.device.objects().runtime_cfg().read32(fwif::RogueFwifRuntimeCfg::core_clock_speed.offset) == 600'000'000u);
  CHECK(rig.device.statistics().time_correlations == entries + 2 && rig.device.statistics().clock_changes == 1);
  const PvrRogueFwObject& util = rig.device.objects().gpu_util();
  const uint32_t seq = util.read32(fwif::RogueFwifGpuUtilFwcb::time_corr_seq_count.offset);
  const uint32_t old_entry = fwif::RogueFwifGpuUtilFwcb::time_corr.offset + ((seq - 1) % 256) * fwif::RogueFwifTimeCorr::kSize;
  CHECK(util.read32(old_entry + fwif::RogueFwifTimeCorr::core_clock_speed.offset) == 800'000'000u);
  CHECK(latest_time_correlation(util).core_clock_hz == 600'000'000u);
  // A hard reset keeps the new clock (written again from the host's value).
  CHECK(rig.device.hard_reset() == DeviceError::None);
  CHECK(rig.device.objects().runtime_cfg().read32(fwif::RogueFwifRuntimeCfg::core_clock_speed.offset) == 600'000'000u);
  CHECK(fw.sysinit32(fwif::RogueFwifSysinit::initial_core_clock_speed) == 600'000'000u);
  // Bad rates.
  CHECK(rig.device.set_core_clock(0) == DeviceError::BadConfig && rig.device.set_core_clock(uint64_t{1} << 33) == DeviceError::BadConfig);
  // The SoC refuses: forced idle cancelled, nothing changed, nothing sent to the firmware about it.
  rig.board.resources.fail("clock_set_rate", "core", driver::ResourceStatus::Failed);
  const size_t before_fail = fw.commands.size();
  CHECK(rig.device.set_core_clock(400'000'000) == DeviceError::NoPower && rig.device.power_error() == PowerError::ResourceFailed);
  CHECK(find_command(fw, kClock, before_fail) == SIZE_MAX && find_command(fw, kPow, before_fail, 2, 2) != SIZE_MAX);
  CHECK(rig.device.core_clock_hz() == 600'000'000u && rig.board.resources.rate(rig.board.node(), "core") == 600'000'000u);
  // The firmware refuses to go idle: PowerRefused, the clock untouched.
  fw.refuse_pow = true;
  CHECK(rig.device.set_core_clock(400'000'000) == DeviceError::PowerRefused && rig.device.core_clock_hz() == 600'000'000u);
  fw.refuse_pow = false;
  // No power-sync answer to CORECLKSPEEDCHANGE: PowerTimeout (the clock is already changed).
  fw.skip_clock_sync = true;
  CHECK(rig.device.set_core_clock(500'000'000) == DeviceError::PowerTimeout && rig.device.core_clock_hz() == 500'000'000u);
  fw.skip_clock_sync = false;
  // Unpowered: the SoC clock and runtime_cfg only; the next boot takes an entry at the new clock.
  rig.device.release();
  rig.board.time.advance(kAutosuspendUs * 2);
  rig.device.poll();
  CHECK(!rig.device.powered());
  const size_t off = fw.commands.size();
  CHECK(rig.device.set_core_clock(300'000'000) == DeviceError::None && fw.commands.size() == off);
  CHECK(rig.board.resources.rate(rig.board.node(), "core") == 300'000'000u);
  CHECK(rig.device.acquire() == DeviceError::None);
  CHECK(latest_time_correlation(rig.device.objects().gpu_util()).core_clock_hz == 300'000'000u);
  rig.device.release();
  rig.device.stop();
  CHECK(rig.clean());
  if (!rig.clean()) rig.dump();
  // Without a resource control the clock cannot be changed.
  Rig fixed(BoardCore::Bxs, 0, 16, false);
  CHECK(fixed.device.start(fixed.config()) == DeviceError::None);
  CHECK(fixed.device.set_core_clock(400'000'000) == DeviceError::NoPower && fixed.device.core_clock_hz() == PvrRogueBoard::kCoreClockHz);
  fixed.device.stop();
}

// --- Multicore (section 6).

void test_multicore() {
  {  // No GPU_MULTICORE_SUPPORT: one core, nothing read.
    Rig rig;
    CHECK(rig.device.start(rig.config()) == DeviceError::None);
    CHECK(!rig.device.multicore().read && rig.device.multicore().cores == 1 && rig.device.multicore().core[0].primary);
    rig.device.stop();
    CHECK(rig.clean());
  }
  {  // Three cores, banks 64 KiB apart.
    Rig rig(BoardCore::Bxs, 3, 16);
    CHECK(rig.device.start(rig.config()) == DeviceError::None);
    const MulticoreInfo& mc = rig.device.multicore();
    CHECK(rig.device.multicore_error() == MulticoreError::None && mc.read && mc.cores == 3 && mc.bank_stride == 0x10000);
    for (uint32_t i = 0; i < 3; ++i) {
      CHECK(mc.core[i].readable && mc.core[i].id == i && mc.core[i].compute && mc.core[i].fragment);
      CHECK(mc.core[i].primary == (i == 0) && mc.core[i].geometry == (i % 2 == 0));
    }
    rig.device.stop();
    CHECK(rig.clean());
    if (!rig.clean()) rig.dump();
  }
  {  // Banks 512 KiB apart: only the first lies in the register window.
    Rig rig(BoardCore::Bxm, 2, 19);
    CHECK(rig.device.start(rig.config()) == DeviceError::None);
    const MulticoreInfo& mc = rig.device.multicore();
    CHECK(mc.cores == 2 && mc.core[0].readable && !mc.core[1].readable);
    rig.device.stop();
    CHECK(rig.clean());
  }
  {  // GPU_COUNT out of range: one core reported, the error kept, the start goes on.
    Rig rig(BoardCore::Bxs, 9, 16);
    CHECK(rig.device.start(rig.config()) == DeviceError::None);
    CHECK(rig.device.multicore_error() == MulticoreError::TooManyCores && rig.device.multicore().cores == 1 && !rig.device.multicore().read);
    rig.device.stop();
  }
}

// --- SLC flush (section 3).

void test_slc_flush() {
  Rig rig;
  auto& fw = rig.board.firmware;
  CHECK(rig.device.start(rig.config()) == DeviceError::None);
  SharedPointer<PvrRogueVmContext> vm = SharedPointer<PvrRogueVmContext>::make(rig.board.arena, rig.board.arena);
  CHECK(vm->create(rig.device.heap()) == GpuStatus::Ok);
  std::vector<uint8_t> state(8 + 7 * 8, 0);
  const uint32_t len = uint32_t(state.size());
  memcpy(state.data(), &len, 4);
  ContextArgs args;
  args.type = ContextType::Compute;
  args.vm = vm;
  args.static_context_state = ConstByteView(state.data(), state.size());
  SharedPointer<PvrRogueContext> compute;
  CHECK(rig.device.create_context(args, &compute) == GpuStatus::Ok);
  // Unpowered (autosuspended): powered for it.
  rig.board.time.advance(kAutosuspendUs * 2);
  rig.device.poll();
  CHECK(!rig.device.powered());
  CHECK(rig.device.flush_slc_context(*compute, QueueKind::Compute, false) == GpuStatus::Ok && rig.device.powered());
  CHECK(fw.slc_flushes.size() == 1 && fw.slc_flushes[0].dm_context && !fw.slc_flushes[0].inval);
  CHECK(fw.slc_flushes[0].context == compute->queue_for(QueueKind::Compute)->common_context_fw_address());
  CHECK(rig.device.flush_slc_range(0x80'0000'1000ull, 0x2000, true) == GpuStatus::Ok);
  CHECK(fw.slc_flushes.size() == 2 && !fw.slc_flushes[1].dm_context && fw.slc_flushes[1].inval && fw.slc_flushes[1].address == 0x80'0000'1000ull &&
        fw.slc_flushes[1].size == 0x2000);
  // Refusals and failures.
  CHECK(rig.device.flush_slc_range(0x1000, 0, false) == GpuStatus::Invalid && rig.device.flush_slc_range(UINT64_MAX - 10, 0x100, false) == GpuStatus::Invalid);
  CHECK(rig.device.flush_slc_context(*compute, QueueKind::Geometry, false) == GpuStatus::Invalid);   // a compute context has no geometry queue
  fw.slc_poll_failure = true;
  CHECK(rig.device.flush_slc_range(0x80'0000'1000ull, 0x1000, false) == GpuStatus::Faulted);
  fw.slc_poll_failure = false;
  fw.stalled = true;
  CHECK(rig.device.flush_slc_range(0x80'0000'1000ull, 0x1000, false) == GpuStatus::TimedOut);
  fw.stalled = false;
  CHECK(rig.device.suspend());
  CHECK(rig.device.flush_slc_range(0x80'0000'1000ull, 0x1000, false) == GpuStatus::Busy);
  CHECK(rig.device.resume() == DeviceError::None);
  CHECK(rig.device.destroy_context(compute.get()) == GpuStatus::Ok);
  compute.reset();
  rig.device.poll();
  vm->destroy(rig.device);
  rig.device.stop();
  CHECK(rig.clean());
  if (!rig.clean()) rig.dump();
}

// --- Register-configuration lists (section 4).

void test_reg_config_device() {
  Rig rig;
  auto& fw = rig.board.firmware;
  CHECK(rig.device.start(rig.config()) == DeviceError::None);
  CHECK(fw.sysinit32(fwif::RogueFwifSysinit::reg_cfg_fw_addr) == rig.device.objects().reg_cfg().fw_address() && fw.reg_config_records() == 0);
  CHECK(rig.device.reg_config_add(RegConfigType::PowerOn, {0x0A10, 0xFF, 0x12}) == GpuStatus::Ok);
  CHECK(rig.device.reg_config_add(RegConfigType::Frag, {0x0A08, 0xF0, 0x30}) == GpuStatus::Ok);
  CHECK(fw.reg_config_records() == 2 && fw.reg_config_count(0) == 1 && fw.reg_config_count(3) == 1);
  CHECK(fw.reg_config_record(1) == std::vector<uint64_t>({0x0A08, 0xF0, 0x30}));
  // The rules are checked before anything is sent.
  const size_t sent = fw.commands.size();
  CHECK(rig.device.reg_config_add(RegConfigType::Geom, {1, 1, 1}) == GpuStatus::Invalid && rig.device.reg_config_error() == RegConfigError::OutOfOrder);
  CHECK(rig.device.reg_config_add(RegConfigType::All, {1, 1, 1}) == GpuStatus::Invalid && rig.device.reg_config_error() == RegConfigError::BadType);
  CHECK(fw.commands.size() == sent);
  CHECK(rig.device.reg_config_enable(true) == GpuStatus::Ok && fw.reg_config_enabled && rig.device.reg_config().enabled());
  CHECK(rig.device.reg_config_add(RegConfigType::Tdm, {1, 1, 1}) == GpuStatus::Busy && rig.device.reg_config_error() == RegConfigError::Enabled);
  // A hard reset zeroes the firmware's lists: the host sends them again, and ENABLE.
  CHECK(rig.device.hard_reset() == DeviceError::None);
  CHECK(fw.reg_config_records() == 2 && fw.reg_config_record(0) == std::vector<uint64_t>({0x0A10, 0xFF, 0x12}) && fw.reg_config_enabled);
  CHECK(rig.device.statistics().reg_config_replays == 1 && rig.device.statistics().reg_config_failures == 0);
  // A firmware that does not answer an ADD: both sides cleared so that they agree.
  CHECK(rig.device.reg_config_enable(false) == GpuStatus::Ok && !fw.reg_config_enabled);
  fw.stalled = true;
  CHECK(rig.device.reg_config_add(RegConfigType::Tdm, {9, 9, 9}) == GpuStatus::TimedOut && rig.device.reg_config().count() == 0);
  fw.stalled = false;
  fw.process_kccb();   // (the stalled commands run now: the ADD, then the CLEAR)
  CHECK(fw.reg_config_records() == 0);
  CHECK(rig.device.reg_config_add(RegConfigType::PowerOn, {2, 2, 2}) == GpuStatus::Ok && rig.device.reg_config_clear() == GpuStatus::Ok);
  CHECK(fw.reg_config_records() == 0 && rig.device.reg_config().count() == 0);
  CHECK(count_commands(fw, kRegConfig, 102) >= 2);
  rig.device.stop();
  CHECK(rig.clean());
  if (!rig.clean()) rig.dump();
}

// --- Partial-render buffers (section 2).

struct ZsRig {
  Rig rig;
  SharedPointer<PvrRogueVmContext> vm;
  bool ok = false;
  ZsRig() {
    if (rig.device.start(rig.config()) != DeviceError::None) return;
    vm = SharedPointer<PvrRogueVmContext>::make(rig.board.arena, rig.board.arena);
    ok = vm && vm->create(rig.device.heap()) == GpuStatus::Ok;
  }
  ~ZsRig() {
    if (vm) vm->destroy(rig.device);
    rig.device.stop();
  }
  void request(bool backing, uint32_t id) {
    CHECK(rig.board.firmware.push_fwccb(kMagic | (backing ? 101 : 102), id_payload(id)));
    rig.board.raise();
    rig.device.poll();
  }
};

void test_zs_buffer_creation() {
  ZsRig z;
  CHECK(z.ok);
  auto& fw = z.rig.board.firmware;
  ZsBufferArgs a;
  a.gpu_address = kZsAddress;
  a.bytes = 0x4000;
  SharedPointer<PvrRogueZsBuffer> buffer;
  CHECK(z.rig.device.create_zs_buffer(z.vm, a, &buffer) == GpuStatus::Ok && buffer->id() != 0 && buffer->on_demand() && !buffer->backed());
  CHECK(fw.fw_read32(buffer->fw_address(), fwif::RogueFwifPrbuffer::buffer_id.offset) == buffer->id());
  CHECK((fw.fw_read32(buffer->fw_address(), fwif::RogueFwifPrbuffer::on_demand.offset) & 0xFF) == 1);
  CHECK(fw.fw_read32(buffer->fw_address(), fwif::RogueFwifPrbuffer::state.offset) == uint32_t(PrBufferState::Unbacked));
  CHECK(fw.fw_read32(buffer->fw_address(), fwif::RogueFwifPrbuffer::prbuffer_flags.offset) == 0);
  CHECK(buffer->cleanup_fw_address() == buffer->fw_address() + fwif::RogueFwifPrbuffer::cleanup_sate.offset);
  CHECK(z.rig.device.zs_buffers().count() == 1 && z.rig.device.zs_buffers().find(buffer->id()).get() == buffer.get());
  // Refusals.
  SharedPointer<PvrRogueZsBuffer> bad;
  ZsBufferArgs b = a;
  b.bytes = 0x4100;
  CHECK(z.rig.device.create_zs_buffer(z.vm, b, &bad) == GpuStatus::Invalid);   // not page-aligned
  b = a;
  b.bytes = 0;
  CHECK(z.rig.device.create_zs_buffer(z.vm, b, &bad) == GpuStatus::Invalid);
  b = a;
  b.bo_flags = kBoAllowCpuUserspaceAccess;
  CHECK(z.rig.device.create_zs_buffer(z.vm, b, &bad) == GpuStatus::Invalid);
  b = a;
  b.bo_flags = 1u << 7;
  CHECK(z.rig.device.create_zs_buffer(z.vm, b, &bad) == GpuStatus::Invalid);
  CHECK(z.rig.device.create_zs_buffer(SharedPointer<PvrRogueVmContext>(), a, &bad) == GpuStatus::Invalid);
  // A resident buffer needs the user's mapping; an on-demand one must not have one.
  SharedPointer<PvrRogueBuffer> bo = SharedPointer<PvrRogueBuffer>::make(z.rig.board.arena, z.rig.board.arena);
  CHECK(bo->create(0x4000, 0, true) == GpuStatus::Ok && z.vm->map(bo, 0, kMapped, 0x4000, 0, z.rig.device.info(), z.rig.device) == GpuStatus::Ok);
  b = a;
  b.gpu_address = kMapped;
  CHECK(z.rig.device.create_zs_buffer(z.vm, b, &bad) == GpuStatus::Invalid);
  b.on_demand = false;
  b.bytes = 0x8000;
  CHECK(z.rig.device.create_zs_buffer(z.vm, b, &bad) == GpuStatus::Invalid);   // past the mapping
  b.bytes = 0x2000;
  SharedPointer<PvrRogueZsBuffer> resident;
  CHECK(z.rig.device.create_zs_buffer(z.vm, b, &resident) == GpuStatus::Ok && resident->backed() && !resident->on_demand());
  CHECK(fw.fw_read32(resident->fw_address(), fwif::RogueFwifPrbuffer::state.offset) == uint32_t(PrBufferState::Backed));
  CHECK(resident->id() != buffer->id());
  CHECK(resident->back(z.rig.device.info(), z.rig.device) == GpuStatus::Invalid);   // nothing to back
  CHECK(z.rig.device.gpu_objects().live_count() == 2 && z.rig.device.zs_buffers().count() == 2);
  // Destruction: CLEANUP type 3 (busy once: tried again), out of the registry.
  CHECK(z.rig.device.destroy_zs_buffer(resident.get()) == GpuStatus::Ok && z.rig.device.destroy_zs_buffer(resident.get()) == GpuStatus::NotFound);
  const uint32_t object = resident->fw_address();
  resident.reset();
  fw.cleanup_busy = 1;
  z.rig.device.poll();
  CHECK(count_commands(fw, kCleanup, 3, object) == 1 && z.rig.device.gpu_objects().pending_cleanups() == 1 && z.rig.device.zs_buffers().count() == 2);
  z.rig.device.poll();
  CHECK(count_commands(fw, kCleanup, 3, object) == 2 && z.rig.device.gpu_objects().pending_cleanups() == 0 && z.rig.device.zs_buffers().count() == 1);
  CHECK(z.vm->unmap(kMapped, 0x4000, z.rig.device) == GpuStatus::Ok);   // (the user's mapping stayed the user's)
  CHECK(z.rig.device.destroy_zs_buffer(buffer.get()) == GpuStatus::Ok);
  buffer.reset();
  z.rig.device.poll();
  CHECK(z.rig.device.zs_buffers().count() == 0);
  CHECK(z.rig.clean());
  if (!z.rig.clean()) z.rig.dump();
}

void test_zs_buffer_backing() {
  ZsRig z;
  CHECK(z.ok);
  auto& fw = z.rig.board.firmware;
  ZsBufferArgs a;
  a.gpu_address = kZsAddress;
  a.bytes = 0x3000;
  a.bo_flags = kBoBypassDeviceCache;
  SharedPointer<PvrRogueZsBuffer> buffer;
  CHECK(z.rig.device.create_zs_buffer(z.vm, a, &buffer) == GpuStatus::Ok);
  // ZSBUFFER_BACKING: the pages mapped (a flush), the reply with done = 1.
  const size_t flushes = fw.mmu_flushes.size();
  z.request(true, buffer->id());
  CHECK(buffer->backed() && z.vm->mapping_count() == 1 && fw.mmu_flushes.size() == flushes + 1);
  SharedPointer<PvrRogueBuffer> found;
  uint64_t offset = 0;
  CHECK(z.vm->find(kZsAddress, 0x3000, &found, &offset) && offset == 0 && found->size() == 0x3000 && found->flags() == kBoBypassDeviceCache);
  found.reset();
  CHECK(fw.zs_updates.size() == 1 && fw.zs_updates[0].backing && fw.zs_updates[0].prbuffer == buffer->fw_address() && fw.zs_updates[0].done == 1);
  // Again: already backed, done = 1, nothing mapped again.
  z.request(true, buffer->id());
  CHECK(fw.zs_updates.size() == 2 && fw.zs_updates[1].done == 1 && z.vm->mapping_count() == 1);
  // A hard reset writes the object with the state the host has.
  fw.fw_write32(buffer->fw_address(), fwif::RogueFwifPrbuffer::state.offset, uint32_t(PrBufferState::BackingPending));
  CHECK(z.rig.device.hard_reset() == DeviceError::None);
  CHECK(fw.fw_read32(buffer->fw_address(), fwif::RogueFwifPrbuffer::state.offset) == uint32_t(PrBufferState::Backed));
  CHECK(fw.fw_read32(buffer->fw_address(), fwif::RogueFwifPrbuffer::buffer_id.offset) == buffer->id());
  // ZSBUFFER_UNBACKING: unmapped (a flush), the pages freed, the reply.
  z.request(false, buffer->id());
  CHECK(!buffer->backed() && z.vm->mapping_count() == 0);
  CHECK(fw.zs_updates.size() == 3 && !fw.zs_updates[2].backing && fw.zs_updates[2].done == 1 && fw.zs_updates[2].prbuffer == buffer->fw_address());
  z.request(false, buffer->id());   // not backed: nothing to do
  CHECK(fw.zs_updates.size() == 4 && fw.zs_updates[3].done == 1);
  // Backing that fails (someone mapped the range meanwhile): done = 0.
  SharedPointer<PvrRogueBuffer> squatter = SharedPointer<PvrRogueBuffer>::make(z.rig.board.arena, z.rig.board.arena);
  CHECK(squatter->create(0x1000, 0, true) == GpuStatus::Ok && z.vm->map(squatter, 0, kZsAddress + 0x1000, 0x1000, 0, z.rig.device.info(), z.rig.device) == GpuStatus::Ok);
  const uint32_t failures = z.rig.device.statistics().zs_failures;
  z.request(true, buffer->id());
  CHECK(fw.zs_updates.size() == 5 && fw.zs_updates[4].done == 0 && !buffer->backed() && z.rig.device.statistics().zs_failures == failures + 1);
  CHECK(z.vm->unmap(kZsAddress + 0x1000, 0x1000, z.rig.device) == GpuStatus::Ok);
  // An unknown ID: no reply, counted.
  z.request(true, buffer->id() + 50);
  CHECK(fw.zs_updates.size() == 5 && z.rig.device.statistics().zs_failures == failures + 2);
  CHECK(z.rig.device.statistics().zs_requests == 5);
  // Requests wait for the housekeeping: several in one go, in order.
  CHECK(fw.push_fwccb(kMagic | 101, id_payload(buffer->id())) && fw.push_fwccb(kMagic | 102, id_payload(buffer->id())) &&
        fw.push_fwccb(kMagic | 101, id_payload(buffer->id())));
  z.rig.board.raise();
  z.rig.device.poll();
  CHECK(fw.zs_updates.size() == 8 && fw.zs_updates[5].backing && !fw.zs_updates[6].backing && fw.zs_updates[7].backing && buffer->backed());
  // The registry's queue alone: commands of another type are refused, the queue is bounded.
  PvrRogueZsBufferRegistry queue(z.rig.board.arena);
  CHECK(!queue.on_fwccb(FwCommand(kMagic | 103)));
  FwCommand req(fwccb::kZsBufferBacking);
  req.set32(FwCommand::kPayload, 7);
  for (uint32_t i = 0; i < PvrRogueZsBufferRegistry::kMaxPending; ++i) CHECK(queue.on_fwccb(req));
  CHECK(!queue.on_fwccb(req) && queue.pending() == PvrRogueZsBufferRegistry::kMaxPending);
  ZsBufferRequest taken[100];
  CHECK(queue.take_requests(ArrayView<ZsBufferRequest>(taken)) == PvrRogueZsBufferRegistry::kMaxPending && taken[0].id == 7 && taken[0].backing);
  CHECK(queue.pending() == 0);
  // Destroyed while backed: CLEANUP, then the pages unbacked (a flush) and freed.
  CHECK(z.rig.device.destroy_zs_buffer(buffer.get()) == GpuStatus::Ok);
  buffer.reset();
  z.rig.device.poll();
  CHECK(z.vm->mapping_count() == 0 && z.rig.device.zs_buffers().count() == 0 && z.rig.device.gpu_objects().pending_cleanups() == 0);
  CHECK(z.rig.clean());
  if (!z.rig.clean()) z.rig.dump();
}

void test_zs_buffer_flush_reset() {
  // The firmware hangs while a backing's MMU flush waits: the flush makes a hard reset (which writes the buffer's object again) and flushes once more;
  // the backing completes and the reply goes to the restarted firmware.
  ZsRig z;
  CHECK(z.ok);
  auto& fw = z.rig.board.firmware;
  ZsBufferArgs a;
  a.gpu_address = kZsAddress;
  a.bytes = 0x2000;
  SharedPointer<PvrRogueZsBuffer> buffer;
  CHECK(z.rig.device.create_zs_buffer(z.vm, a, &buffer) == GpuStatus::Ok);
  CHECK(z.rig.device.acquire() == DeviceError::None);
  CHECK(fw.push_fwccb(kMagic | 101, id_payload(buffer->id())));
  fw.stalled = true;
  z.rig.board.raise();
  z.rig.device.poll();
  CHECK(z.rig.device.statistics().hard_resets == 1 && z.rig.device.statistics().mmu_flush_failures == 1);
  CHECK(buffer->backed() && fw.zs_updates.size() == 1 && fw.zs_updates[0].done == 1);
  CHECK(fw.fw_read32(buffer->fw_address(), fwif::RogueFwifPrbuffer::buffer_id.offset) == buffer->id());
  z.rig.device.release();
  CHECK(z.rig.device.destroy_zs_buffer(buffer.get()) == GpuStatus::Ok);
  buffer.reset();
  z.rig.device.poll();
  CHECK(z.vm->mapping_count() == 0 && z.rig.device.zs_buffers().count() == 0);
  CHECK(z.rig.clean());
  if (!z.rig.clean()) z.rig.dump();
}

void test_zs_buffers_in_jobs() {
  ZsRig z;
  CHECK(z.ok);
  auto& fw = z.rig.board.firmware;
  auto& device = z.rig.device;
  constexpr uint64_t kList = 0x80'0010'0000ull;
  SharedPointer<PvrRogueBuffer> bo = SharedPointer<PvrRogueBuffer>::make(z.rig.board.arena, z.rig.board.arena);
  CHECK(bo->create(4096, kBoPmFwProtect, true) == GpuStatus::Ok && z.vm->map(bo, 0, kList, 4096, 0, device.info(), device) == GpuStatus::Ok);
  FreeListArgs fa;
  fa.gpu_address = kList;
  fa.initial_pages = 64;
  fa.max_pages = 256;
  fa.grow_pages = 32;
  SharedPointer<PvrRogueFreeList> list;
  CHECK(device.create_free_list(*z.vm, fa, &list) == GpuStatus::Ok);
  HwrtArgs ha;
  ha.free_lists[0] = list;
  ha.layout = {256, 256, 1, 1};
  SharedPointer<PvrRogueHwrtSet> set;
  CHECK(device.create_hwrt(ha, &set) == GpuStatus::Ok);
  ha.free_lists[0].reset();
  std::vector<uint8_t> render_state(8 + 23 * 8, 0), compute_state(8 + 7 * 8, 0);
  uint32_t len = uint32_t(render_state.size());
  memcpy(render_state.data(), &len, 4);
  len = uint32_t(compute_state.size());
  memcpy(compute_state.data(), &len, 4);
  ContextArgs ra;
  ra.vm = z.vm;
  ra.static_context_state = ConstByteView(render_state.data(), render_state.size());
  SharedPointer<PvrRogueContext> render;
  CHECK(device.create_context(ra, &render) == GpuStatus::Ok);
  ZsBufferArgs za;
  za.gpu_address = kZsAddress;
  za.bytes = 0x4000;
  SharedPointer<PvrRogueZsBuffer> depth, msaa;
  CHECK(device.create_zs_buffer(z.vm, za, &depth) == GpuStatus::Ok);
  za.gpu_address = kZsAddress + 0x10000;
  CHECK(device.create_zs_buffer(z.vm, za, &msaa) == GpuStatus::Ok);

  const std::vector<uint8_t> gs = pvrtest::build_stream(streams::StreamKind::Geom, device.info(), 1);
  const std::vector<uint8_t> fs = pvrtest::build_stream(streams::StreamKind::Frag, device.info(), 2);
  JobDesc jobs[2];
  jobs[0].type = JobType::Geometry;
  jobs[0].stream = ConstByteView(gs.data(), gs.size());
  jobs[1].type = JobType::Fragment;
  jobs[1].stream = ConstByteView(fs.data(), fs.size());
  for (JobDesc& job : jobs) {
    job.context = render;
    job.hwrt = set;
    job.pr_buffers[0] = depth;
    job.pr_buffers[1] = msaa;
  }
  SubmittedJob out[2];
  uint32_t n = 0;
  fw.job_budget = 0;   // held: the buffers stay referenced by the jobs
  CHECK(device.submit(ArrayView<const JobDesc>(jobs, 2), ArrayView<SubmittedJob>(out, 2), &n) == GpuStatus::Ok && n == 2);
  // The KICK: geometry with the HWRT data's cleanup control; fragment with the two buffers' and then the HWRT data's.
  CHECK(fw.kick_commands.size() == 2 && fw.kick_commands[0].combined && fw.kick_commands[1].combined);
  CHECK(fw.kick_commands[0].num_cleanup == 1 && fw.kick_commands[0].cleanup0 == set->cleanup_state_fw_address(0));
  CHECK(fw.kick_commands[1].num_cleanup == 3 && fw.kick_commands[1].cleanup0 == depth->cleanup_fw_address() &&
        fw.kick_commands[1].cleanup1 == msaa->cleanup_fw_address() && fw.kick_commands[1].cleanup2 == set->cleanup_state_fw_address(0));
  // A job's buffers are not cleaned up while it is in flight (nor while the descriptions here hold them).
  CHECK(device.destroy_zs_buffer(depth.get()) == GpuStatus::Ok);
  const uint32_t depth_object = depth->fw_address();
  const uint32_t depth_fw = depth->fw_address(), msaa_fw = msaa->fw_address();
  depth.reset();
  device.poll();
  CHECK(count_commands(fw, kCleanup, 3, depth_object) == 0 && device.gpu_objects().pending_cleanups() == 1);
  // The commands carry the buffers' firmware addresses.
  fw.job_budget = UINT32_MAX;
  fw.run_queues();
  z.rig.board.raise();
  device.poll();
  CHECK(fw.jobs.size() == 2);
  for (const auto& job : fw.jobs) {
    uint32_t pr0 = 0, pr1 = 0;
    CHECK(job.payload.size() >= 16);
    if (job.payload.size() < 16) continue;
    memcpy(&pr0, job.payload.data() + fwif::RogueFwifCmdGeomFragShared::pr_buffer_fw_addr.offset, 4);
    memcpy(&pr1, job.payload.data() + fwif::RogueFwifCmdGeomFragShared::pr_buffer_fw_addr.offset + 4, 4);
    CHECK(pr0 == depth_fw && pr1 == msaa_fw);
  }
  // The jobs finished (and the descriptions here let go of it): the destroyed buffer goes.
  for (JobDesc& job : jobs) job.pr_buffers[0].reset();
  device.poll();
  CHECK(count_commands(fw, kCleanup, 3, depth_object) == 1 && device.gpu_objects().pending_cleanups() == 0);
  // Refusals: a buffer on a compute job, a buffer of another VM context.
  ContextArgs ca;
  ca.type = ContextType::Compute;
  ca.vm = z.vm;
  ca.static_context_state = ConstByteView(compute_state.data(), compute_state.size());
  SharedPointer<PvrRogueContext> compute;
  CHECK(device.create_context(ca, &compute) == GpuStatus::Ok);
  const std::vector<uint8_t> cs = pvrtest::build_stream(streams::StreamKind::Compute, device.info(), 9);
  JobDesc cjob;
  cjob.type = JobType::Compute;
  cjob.context = compute;
  cjob.stream = ConstByteView(cs.data(), cs.size());
  cjob.pr_buffers[1] = msaa;
  CHECK(device.submit(ArrayView<const JobDesc>(&cjob, 1), ArrayView<SubmittedJob>(out, 1), &n) == GpuStatus::Invalid && n == 0);
  SharedPointer<PvrRogueVmContext> other = SharedPointer<PvrRogueVmContext>::make(z.rig.board.arena, z.rig.board.arena);
  CHECK(other->create(device.heap()) == GpuStatus::Ok);
  SharedPointer<PvrRogueZsBuffer> foreign;
  za.gpu_address = kZsAddress;
  CHECK(device.create_zs_buffer(other, za, &foreign) == GpuStatus::Ok);
  jobs[1].pr_buffers[0] = foreign;
  CHECK(device.submit(ArrayView<const JobDesc>(&jobs[1], 1), ArrayView<SubmittedJob>(out, 1), &n) == GpuStatus::Invalid);
  // A lone fragment job with only the MSAA buffer: that cleanup control, then the HWRT data's.
  jobs[1].pr_buffers[0].reset();
  const size_t kicks = fw.kick_commands.size();
  CHECK(device.submit(ArrayView<const JobDesc>(&jobs[1], 1), ArrayView<SubmittedJob>(out, 1), &n) == GpuStatus::Ok && n == 1);
  CHECK(fw.kick_commands.size() == kicks + 1 && fw.kick_commands[kicks].num_cleanup == 2 && fw.kick_commands[kicks].cleanup0 == msaa->cleanup_fw_address() &&
        fw.kick_commands[kicks].cleanup1 == set->cleanup_state_fw_address(0));
  device.poll();
  for (JobDesc& job : jobs) {
    job.context.reset();
    job.hwrt.reset();
    job.pr_buffers[0].reset();
    job.pr_buffers[1].reset();
  }
  cjob.context.reset();
  cjob.pr_buffers[1].reset();
  CHECK(device.destroy_zs_buffer(msaa.get()) == GpuStatus::Ok && device.destroy_zs_buffer(foreign.get()) == GpuStatus::Ok);
  CHECK(device.destroy_hwrt(set.get()) == GpuStatus::Ok && device.destroy_context(render.get()) == GpuStatus::Ok &&
        device.destroy_context(compute.get()) == GpuStatus::Ok && device.destroy_free_list(list.get()) == GpuStatus::Ok);
  msaa.reset();
  foreign.reset();
  set.reset();
  render.reset();
  compute.reset();
  list.reset();
  device.poll();
  CHECK(device.gpu_objects().pending_cleanups() == 0 && device.zs_buffers().count() == 0);
  other->destroy(device);
  CHECK(z.rig.clean());
  if (!z.rig.clean()) z.rig.dump();
}

void test_zs_buffer_lost() {
  // A lost device frees destroyed buffers without CLEANUP; a stop frees live ones (the holder keeps an empty object).
  ZsRig z;
  CHECK(z.ok);
  ZsBufferArgs a;
  a.gpu_address = kZsAddress;
  a.bytes = 0x2000;
  SharedPointer<PvrRogueZsBuffer> dead, live;
  CHECK(z.rig.device.create_zs_buffer(z.vm, a, &dead) == GpuStatus::Ok);
  a.gpu_address = kZsAddress + 0x10000;
  CHECK(z.rig.device.create_zs_buffer(z.vm, a, &live) == GpuStatus::Ok);
  z.request(true, live->id());
  CHECK(live->backed());
  CHECK(z.rig.device.destroy_zs_buffer(dead.get()) == GpuStatus::Ok);
  z.rig.board.firmware.never_boot = true;
  CHECK(z.rig.device.hard_reset() == DeviceError::Lost);
  CHECK(!dead->ready() && z.rig.device.gpu_objects().pending_cleanups() == 0);
  SharedPointer<PvrRogueZsBuffer> refused;
  CHECK(z.rig.device.create_zs_buffer(z.vm, a, &refused) == GpuStatus::Lost);
  z.vm->destroy(z.rig.device);   // (takes the backing mapping out)
  z.vm.reset();
  z.rig.device.stop();
  CHECK(!live->ready());
  dead.reset();
  live.reset();
  CHECK(z.rig.board.arena.live_device_allocations() == 0);
}

}  // namespace

int main() {
  test_builders();
  test_reg_config_rules();
  test_timer_and_correlation();
  test_clock_change();
  test_multicore();
  test_slc_flush();
  test_reg_config_device();
  test_zs_buffer_creation();
  test_zs_buffer_backing();
  test_zs_buffer_flush_reset();
  test_zs_buffers_in_jobs();
  test_zs_buffer_lost();
  if (g_failed) {
    printf("PvrRogueFwServicesTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("PvrRogueFwServicesTest: all passed\n");
  return 0;
}
