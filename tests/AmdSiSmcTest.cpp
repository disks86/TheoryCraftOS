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

// Host test of the GFX6 / GFX7 SMC (docs/Hardware/AMD/SouthernSeaIslands.md sections 6.4, 8.4, 15.5) against FakeAmdSiGpu: the stop,
// load and start sequences of both generations in their documented order, "running", the idle wait, big-endian SMC RAM writes with the
// partial-word merge and their bounds, the mailbox (8-bit and 16-bit results, the argument, the time-out, refusal when not running),
// several threads sending at once, and the temperature decoders.
#include <stdio.h>
#include <string.h>
#include <thread>
#include <vector>
#include "FakeAmdSiGpu.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiSmc.hpp"

using namespace hardware::amd_si;
using amdsitest::FakeAmdSiGpu;
using amdsitest::Gen;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

using Bytes = std::vector<uint8_t>;

constexpr uint32_t kReset = 0x80000000, kClock = 0x80000004, kPc = 0x80000370, kRcu = 0xC0000004, kMisc = 0x80000010;

// The index of the first SMC write of (address, value) at or after `from`, or -1.
int64_t find_write(const std::vector<std::pair<uint32_t, uint32_t>>& writes, uint32_t address, uint32_t value, int64_t from = 0) {
  for (int64_t i = from; i < static_cast<int64_t>(writes.size()); ++i) {
    if (writes[i].first == address && writes[i].second == value) return i;
  }
  return -1;
}

Bytes smc_file_gfx6(uint32_t bytes) {
  // A legacy Tahiti SMC file is 0xF458 bytes; the payload is a counting pattern.
  Bytes b(bytes);
  for (uint32_t i = 0; i < bytes; ++i) b[i] = static_cast<uint8_t>(i * 7 + 1);
  return b;
}

void test_gfx6_sequence() {
  FakeAmdSiGpu gpu(Gen::Gfx6);
  drivertest::FakeDriverTime time;
  amdsitest::TestAllocator allocator;
  AmdSiRegisterAccess access(gpu.bar, Generation::Gfx6, time);
  AmdSiSmc smc(access, Chip::Tahiti);
  AmdSiFirmwareImage image(allocator);
  const Bytes file = smc_file_gfx6(0xF458);
  CHECK(image.parse(Chip::Tahiti, FirmwareKind::Smc, FirmwareSet::RadeonLegacy, ConstByteView(file.data(), file.size())) == FirmwareError::None);
  gpu.smc_poke(kClock, 1u << 24);   // CKEN set while it runs
  CHECK(smc.load(image) == SmcStatus::Ok);
  CHECK_EQ(smc.ram_limit(), 0x10000 + 0xF458);
  // 8.4 step 1: four reads of CB_CGTT_SCLK_CTRL, then RST_REG, then CK_DISABLE.
  CHECK_EQ(gpu.bar.read_count(0x9A60), 4);
  const auto writes = gpu.smc_writes();
  const int64_t reset = find_write(writes, kReset, 1);
  const int64_t clock = find_write(writes, kClock, (1u << 24) | 1);
  CHECK(reset >= 0);
  CHECK(clock > reset);
  // The image, MSB first, at 0x10000.
  CHECK_EQ(gpu.smc_peek(0x10000), (uint32_t{file[0]} << 24) | (uint32_t{file[1]} << 16) | (uint32_t{file[2]} << 8) | file[3]);
  CHECK_EQ(gpu.smc_peek(0x10000 + 0xF454), (uint32_t{file[0xF454]} << 24) | (uint32_t{file[0xF455]} << 16) | (uint32_t{file[0xF456]} << 8) | file[0xF457]);
  CHECK(!smc.running());
  // The mailbox refuses while it is stopped, without writing a message.
  CHECK(smc.send(0x5A) == SmcStatus::NotRunning);
  CHECK(gpu.messages.empty());
  // Header addresses.
  uint32_t address = 0;
  CHECK(smc.header_address(SmcHeaderField::StateTable, &address) == SmcStatus::Ok);
  CHECK_EQ(address, gpu.smc_peek(0x10010));
  CHECK(smc.smu7_header_word(Smu7HeaderField::SoftRegisters, &address) == SmcStatus::BadAddress);   // GFX6 has no SMU7 header
  // Start: jump word at 0, clock on, reset released, in that order.
  const uint64_t before = gpu.smc_writes().size();
  CHECK(smc.start() == SmcStatus::Ok);
  const auto after = gpu.smc_writes();
  const int64_t jump = find_write(after, 0, kSmcJumpGfx6, static_cast<int64_t>(before));
  const int64_t clock_on = find_write(after, kClock, 1u << 24, jump);
  const int64_t reset_off = find_write(after, kReset, 0, clock_on);
  CHECK(jump >= 0);
  CHECK(clock_on > jump);
  CHECK(reset_off > clock_on);
  CHECK(smc.running());
  // Idle: CKEN clears after a few polls.
  uint32_t polls = 0;
  gpu.on_smc_read(kClock, [&polls](uint32_t v) { return ++polls > 3 ? (v & ~(1u << 24)) : v; });
  CHECK(smc.wait_idle());
  gpu.on_smc_read(kClock, [](uint32_t v) { return v | (1u << 24); });
  CHECK(!smc.wait_idle());
  gpu.on_smc_read(kClock, [](uint32_t v) { return v; });
}

void test_gfx6_failures() {
  FakeAmdSiGpu gpu(Gen::Gfx6);
  drivertest::FakeDriverTime time;
  amdsitest::TestAllocator allocator;
  AmdSiRegisterAccess access(gpu.bar, Generation::Gfx6, time);
  AmdSiSmc smc(access, Chip::Tahiti);
  AmdSiFirmwareImage empty(allocator);
  CHECK(smc.load(empty) == SmcStatus::NotPresent);
  // An image of another kind.
  AmdSiFirmwareImage me(allocator);
  Bytes words(2144 * 4, 0);
  CHECK(me.parse(Chip::Tahiti, FirmwareKind::Me, FirmwareSet::RadeonLegacy, ConstByteView(words.data(), words.size())) == FirmwareError::None);
  CHECK(smc.load(me) == SmcStatus::NotPresent);
  CHECK(gpu.smc_writes().empty());
  // RAM access before a load: no limit, refused.
  uint32_t value = 0;
  CHECK(smc.read_ram_word(0x10000, &value) == SmcStatus::BadAddress);
  CHECK(smc.write_ram_word(0x10000, 1) == SmcStatus::BadAddress);
  // An APU has no SMC image to load or start.
  AmdSiRegisterAccess access7(gpu.bar, Generation::Gfx7, time);
  AmdSiSmc apu(access7, Chip::Kabini);
  CHECK(apu.apu());
  CHECK(apu.stop() == SmcStatus::NotPresent);
  CHECK(apu.start() == SmcStatus::NotPresent);
  CHECK(apu.running());
  CHECK(strcmp(smc_status_name(SmcStatus::Timeout), "no response") == 0);
}

void test_ram() {
  FakeAmdSiGpu gpu(Gen::Gfx6);
  drivertest::FakeDriverTime time;
  amdsitest::TestAllocator allocator;
  AmdSiRegisterAccess access(gpu.bar, Generation::Gfx6, time);
  AmdSiSmc smc(access, Chip::CapeVerde);
  AmdSiFirmwareImage image(allocator);
  const Bytes file = smc_file_gfx6(0xEBE4);
  CHECK(image.parse(Chip::CapeVerde, FirmwareKind::Smc, FirmwareSet::RadeonLegacy, ConstByteView(file.data(), file.size())) == FirmwareError::None);
  CHECK(smc.load(image) == SmcStatus::Ok);
  const uint32_t limit = smc.ram_limit();
  CHECK_EQ(limit, 0x10000 + 0xEBE4);
  // A 6-byte table: one whole word and a partial one merged with what is there.
  gpu.smc_poke(0x10104, 0x11223344);
  const uint8_t table[] = {0xA0, 0xA1, 0xA2, 0xA3, 0xB0, 0xB1};
  CHECK(smc.write_ram(0x10100, ConstByteView(table, sizeof(table))) == SmcStatus::Ok);
  CHECK_EQ(gpu.smc_peek(0x10100), 0xA0A1A2A3);
  CHECK_EQ(gpu.smc_peek(0x10104), 0xB0B13344);
  // A 3-byte write alone.
  gpu.smc_poke(0x10200, 0xFFFFFFFF);
  CHECK(smc.write_ram(0x10200, ConstByteView(table, 3)) == SmcStatus::Ok);
  CHECK_EQ(gpu.smc_peek(0x10200), 0xA0A1A2FF);
  // Bounds: unaligned, past the limit, ending past the limit, wrapping.
  const uint64_t writes_before = gpu.smc_writes().size();
  CHECK(smc.write_ram(0x10101, ConstByteView(table, 4)) == SmcStatus::BadAddress);
  CHECK(smc.write_ram(limit, ConstByteView(table, 1)) == SmcStatus::BadAddress);
  CHECK(smc.write_ram(limit - 4, ConstByteView(table, 6)) == SmcStatus::BadAddress);
  CHECK(smc.write_ram(0xFFFFFFFC, ConstByteView(table, 6)) == SmcStatus::BadAddress);
  CHECK(smc.write_ram_word(limit - 2, 0) == SmcStatus::BadAddress);
  CHECK(smc.write_ram_word(limit, 0) == SmcStatus::BadAddress);
  CHECK_EQ(gpu.smc_writes().size(), writes_before);
  CHECK(smc.write_ram(limit - 4, ConstByteView(table, 4)) == SmcStatus::Ok);
  CHECK(smc.write_ram(limit, ConstByteView()) == SmcStatus::Ok);   // empty at the limit: nothing to do
  uint32_t value = 0;
  CHECK(smc.write_ram_word(0x10300, 0xCAFEF00D) == SmcStatus::Ok);
  CHECK(smc.read_ram_word(0x10300, &value) == SmcStatus::Ok);
  CHECK_EQ(value, 0xCAFEF00D);
}

void test_gfx7_sequence() {
  FakeAmdSiGpu gpu(Gen::Gfx7);
  drivertest::FakeDriverTime time;
  amdsitest::TestAllocator allocator;
  AmdSiRegisterAccess access(gpu.bar, Generation::Gfx7, time);
  AmdSiSmc smc(access, Chip::Bonaire);
  AmdSiFirmwareImage image(allocator);
  Bytes file(0x1FDEC);
  for (uint32_t i = 0; i < file.size(); ++i) file[i] = static_cast<uint8_t>(i);
  CHECK(image.parse(Chip::Bonaire, FirmwareKind::Smc, FirmwareSet::RadeonLegacy, ConstByteView(file.data(), file.size())) == FirmwareError::None);
  uint32_t header_word = 0;
  CHECK(smc.smu7_header_word(Smu7HeaderField::SoftRegisters, &header_word) == SmcStatus::BadAddress);   // nothing loaded yet
  // Boot sequence never done: the load stops before touching the SMC.
  CHECK(smc.load(image) == SmcStatus::BootTimeout);
  CHECK(gpu.smc_writes().empty());
  CHECK_EQ(smc.ram_limit(), 0);
  gpu.smc_poke(kRcu, 1u << 7);
  CHECK(smc.load(image) == SmcStatus::Ok);
  const auto writes = gpu.smc_writes();
  const int64_t misc = find_write(writes, kMisc, 1);
  const int64_t clock = find_write(writes, kClock, 1, misc);
  const int64_t reset = find_write(writes, kReset, 1, clock);
  CHECK(misc >= 0);
  CHECK(clock > misc);
  CHECK(reset > clock);
  CHECK_EQ(gpu.smc_peek(0x20000), 0x00010203);
  CHECK_EQ(smc.ram_limit(), 0x20000 + 0x1FDEC);
  CHECK(smc.header_address(SmcHeaderField::StateTable, nullptr) == SmcStatus::BadAddress);   // the GFX6 layout does not apply
  // SMU7_Firmware_Header at 0x20000 (Smc companion): each field at its offset.
  CHECK(smc.smu7_header_word(Smu7HeaderField::SoftRegisters, &header_word) == SmcStatus::Ok);
  CHECK_EQ(header_word, 0x30313233);
  CHECK(smc.smu7_header_word(Smu7HeaderField::Version, &header_word) == SmcStatus::Ok);
  CHECK_EQ(header_word, 0x14151617);
  CHECK(smc.smu7_header_word(Smu7HeaderField::McArbDramTimingTable, &header_word) == SmcStatus::Ok);
  CHECK_EQ(header_word, 0x48494A4B);
  CHECK(smc.smu7_header_word(Smu7HeaderField::Signature, &header_word) == SmcStatus::Ok);
  CHECK_EQ(header_word, 0xFCFDFEFF);
  // Start without the firmware reaching its entry: time-out.
  CHECK(smc.start() == SmcStatus::StartTimeout);
  CHECK_EQ(gpu.smc_peek(0), kSmcJumpGfx7);
  CHECK(!smc.running());
  // The program counter reaches the firmware after a few polls.
  uint32_t polls = 0;
  gpu.on_smc_read(kPc, [&polls](uint32_t) { return ++polls > 5 ? 0x20104u : 0x100u; });
  CHECK(smc.start() == SmcStatus::Ok);
  CHECK(smc.running());
  CHECK(smc.wait_idle());   // GFX7: no idle wait
}

void test_mailbox() {
  // GFX6: 8-bit results.
  {
    FakeAmdSiGpu gpu(Gen::Gfx6);
    drivertest::FakeDriverTime time;
    AmdSiRegisterAccess access(gpu.bar, Generation::Gfx6, time);
    AmdSiSmc smc(access, Chip::Pitcairn);
    // Running: reset and clock bits clear (the fake starts at 0).
    CHECK(smc.running());
    CHECK(smc.send(0x1FE) == SmcStatus::Ok);
    CHECK_EQ(gpu.messages.size(), 1);
    CHECK_EQ(gpu.messages[0], 0xFE);   // 8-bit message
    CHECK(gpu.bar.read_count(0x230) >= 3);
    gpu.smc_reply = 0xFF;
    CHECK(smc.send(0x10) == SmcStatus::Failed);
    gpu.smc_reply = 0x02;
    CHECK(smc.send(0x10) == SmcStatus::UnknownResult);   // GFX6 knows 1 and 0xFF only
    gpu.smc_reply = 0x101;
    CHECK(smc.send(0x10) == SmcStatus::Ok);              // 8 bits wide
    gpu.smc_reply = 0;
    const uint64_t before = time.total_delay_us();
    CHECK(smc.send(0x10) == SmcStatus::Timeout);
    CHECK_EQ(time.total_delay_us() - before, kRegisterTimeoutPolls);
    gpu.smc_reply = 1;
    CHECK(smc.send(0x82, 5) == SmcStatus::Ok);   // the GFX6 parameter goes to SMC_SCRATCH0 before the message
    CHECK_EQ(gpu.bar.peek(0x884), 5);
    CHECK_EQ(gpu.messages.back(), 0x82);
    CHECK_EQ(smc.reply_argument(), 0);
    gpu.smc_poke(kReset, 1);
    CHECK(smc.send(0x10) == SmcStatus::NotRunning);
  }
  // GFX7: 16-bit results and the argument.
  {
    FakeAmdSiGpu gpu(Gen::Gfx7);
    drivertest::FakeDriverTime time;
    AmdSiRegisterAccess access(gpu.bar, Generation::Gfx7, time);
    AmdSiSmc smc(access, Chip::Hawaii);
    gpu.smc_poke(kPc, 0x20100);
    CHECK(smc.running());
    CHECK(smc.send(0x15E, 0xDEADBEEF) == SmcStatus::Ok);
    CHECK_EQ(gpu.messages.back(), 0x15E);
    CHECK_EQ(gpu.arguments.back(), 0xDEADBEEF);   // written before the message
    const SmcStatus expected[] = {SmcStatus::NoMore, SmcStatus::NotNow, SmcStatus::UnknownVoltageTable, SmcStatus::UnknownCommand, SmcStatus::Failed};
    const uint32_t replies[] = {2, 3, 0xFD, 0xFE, 0xFF};
    for (uint32_t i = 0; i < 5; ++i) {
      gpu.smc_reply = replies[i];
      CHECK(smc.send(0x100) == expected[i]);
    }
    gpu.smc_reply = 0x10001;   // only the low 16 bits
    CHECK(smc.send(0x100) == SmcStatus::Ok);
    gpu.bar.poke(0x290, 0x1234);
    CHECK_EQ(smc.reply_argument(), 0x1234);
    gpu.smc_poke(kPc, 0x100);
    CHECK(smc.send(0x100) == SmcStatus::NotRunning);
  }
  // APU: always running; the reply argument from the SMC space.
  {
    FakeAmdSiGpu gpu(Gen::Gfx7);
    drivertest::FakeDriverTime time;
    AmdSiRegisterAccess access(gpu.bar, Generation::Gfx7, time);
    AmdSiSmc smc(access, Chip::Kaveri);
    CHECK(smc.send(0x200, 7) == SmcStatus::Ok);
    gpu.smc_poke(0x80000068, 0x99);
    CHECK_EQ(smc.reply_argument(), 0x99);
  }
}

// Several threads send at once: every message gets its own exchange (the mailbox lock keeps message, poll and result together).
void test_mailbox_threads() {
  FakeAmdSiGpu gpu(Gen::Gfx7);
  drivertest::FakeDriverTime time;
  AmdSiRegisterAccess access(gpu.bar, Generation::Gfx7, time);
  AmdSiSmc smc(access, Chip::Kabini);
  constexpr uint32_t kThreads = 4, kRounds = 100;
  std::vector<std::thread> threads;
  std::vector<uint32_t> ok(kThreads, 0);
  for (uint32_t t = 0; t < kThreads; ++t) {
    threads.emplace_back([&smc, &ok, t]() {
      for (uint32_t i = 0; i < kRounds; ++i) ok[t] += smc.send(0x100 + t, t * 1000 + i) == SmcStatus::Ok;
    });
  }
  for (auto& thread : threads) thread.join();
  for (uint32_t t = 0; t < kThreads; ++t) CHECK_EQ(ok[t], kRounds);
  CHECK_EQ(gpu.messages.size(), kThreads * kRounds);
  // Each message was preceded by its own thread's argument.
  bool paired = true;
  for (uint64_t i = 0; i < gpu.messages.size(); ++i) paired &= gpu.arguments[i] / 1000 == gpu.messages[i] - 0x100;
  CHECK(paired);
}

void test_temperature() {
  CHECK_EQ(decode_thermal_status(60u << 9), 60);
  CHECK_EQ(decode_thermal_status((0x1FFu << 9) | 0x1FF), 0x1FF);
  CHECK_EQ(decode_thermal_status(0x1FF), 0);   // ASIC_MAX_TEMP bits are not the reading
  CHECK_EQ(decode_apu_temperature(0), 0);
  CHECK_EQ(decode_apu_temperature(8 * 99), 50);
  CHECK_EQ(decode_apu_temperature(8 * 10), -39);
  {
    FakeAmdSiGpu gpu(Gen::Gfx6);
    drivertest::FakeDriverTime time;
    AmdSiRegisterAccess access(gpu.bar, Generation::Gfx6, time);
    AmdSiSmc smc(access, Chip::Oland);
    gpu.bar.poke(0x714, 45u << 9);
    CHECK_EQ(smc.temperature_millicelsius(), 45000);
  }
  {
    FakeAmdSiGpu gpu(Gen::Gfx7);
    drivertest::FakeDriverTime time;
    AmdSiRegisterAccess access(gpu.bar, Generation::Gfx7, time);
    AmdSiSmc smc(access, Chip::Bonaire);
    gpu.smc_poke(0xC0300014, 70u << 9);
    CHECK_EQ(smc.temperature_millicelsius(), 70000);
    AmdSiSmc apu(access, Chip::Mullins);
    gpu.smc_poke(0xC0300E0C, 8 * 89);
    CHECK_EQ(apu.temperature_millicelsius(), 40000);
  }
}

}  // namespace

void test_timer_reference() {
  // Pure rule of 15.5.
  CHECK_EQ(timer_reference_khz(Generation::Gfx6, false, 27000, 0, 0, 0), 27000);
  CHECK_EQ(timer_reference_khz(Generation::Gfx6, false, 27000, 1u << 1, 0, 0), 6750);
  CHECK_EQ(timer_reference_khz(Generation::Gfx6, false, 27000, 1u << 1, 1u << 8, 0), kTclkKhz);   // MUX_TCLK_TO_XCLK wins
  CHECK_EQ(timer_reference_khz(Generation::Gfx7, true, 10000, 1u << 1, 1u << 8, 0), 10000);       // APU: only GPU_COUNTER_CLK counts
  CHECK_EQ(timer_reference_khz(Generation::Gfx7, true, 10000, 0, 0, 1u << 15), 5000);
  CHECK_EQ(timer_reference_khz(Generation::Gfx7, false, 10000, 0, 1u << 8, 1u << 15), 10000);    // discrete: no TCLK mux, no counter bit
  CHECK_EQ(timer_reference_khz(Generation::Gfx7, false, 10000, 1u << 1, 0, 0), 2500);
  // Through the registers: GFX6 direct, GFX7 in the SMC space.
  {
    FakeAmdSiGpu gpu(Gen::Gfx6);
    drivertest::FakeDriverTime time;
    AmdSiRegisterAccess access(gpu.bar, Generation::Gfx6, time);
    AmdSiSmc smc(access, Chip::Pitcairn);
    gpu.bar.poke(0x660, 1u << 1);
    CHECK_EQ(smc.timer_reference_khz(27000), 6750);
    gpu.bar.poke(0x664, 1u << 8);
    CHECK_EQ(smc.timer_reference_khz(27000), kTclkKhz);
  }
  {
    FakeAmdSiGpu gpu(Gen::Gfx7);
    drivertest::FakeDriverTime time;
    AmdSiRegisterAccess access(gpu.bar, Generation::Gfx7, time);
    AmdSiSmc discrete(access, Chip::Hawaii);
    AmdSiSmc apu(access, Chip::Kaveri);
    CHECK_EQ(discrete.timer_reference_khz(10000), 10000);
    gpu.smc_poke(0xC05001A0, 1u << 1);
    CHECK_EQ(discrete.timer_reference_khz(10000), 2500);
    CHECK_EQ(apu.timer_reference_khz(10000), 10000);
    gpu.smc_poke(0xC0200000, 1u << 15);
    CHECK_EQ(apu.timer_reference_khz(10000), 5000);
  }
}

int main() {
  test_timer_reference();
  test_gfx6_sequence();
  test_gfx6_failures();
  test_ram();
  test_gfx7_sequence();
  test_mailbox();
  test_mailbox_threads();
  test_temperature();
  if (g_failed) {
    printf("AmdSiSmcTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdSiSmcTest: all passed\n");
  return 0;
}
