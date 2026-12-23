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

// Host test of the SMU 7 SMC (AmdFwSmc) against docs/Hardware/AMD/FirmwarePspSmu.md sections 5.3, 6.7, 6.9, 7.4 and 15.3.3, with
// tests/FakeAmdFwSmc.hpp playing the SMC behind its index/data pair: big-endian SMC RAM with unaligned heads and tails, the limits, the
// raw upload, both start paths and their failures, the firmware header, the Kaveri mailbox and query, and several threads sharing the pair.
#include <stdio.h>
#include <thread>
#include <vector>
#include "FakeAmdFwSmc.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwSmc.hpp"
#include "RegisterModel.hpp"

using namespace hardware::amd_fw;
using amd_fw_test::FakeAmdFwSmc;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

FakeAmdFwSmc::Layout fake_layout(const SmcAccessLayout& l) { return FakeAmdFwSmc::Layout{l.index, l.data, l.access_cntl, l.auto_increment}; }

ResolvedMailbox smu7_mailbox() {
  ResolvedMailbox m;
  m.message = 4 * 0x94;
  m.response = 4 * 0x95;
  m.arguments[0] = 4 * 0xA4;
  m.argument_count = 1;
  return m;
}

void test_layouts() {
  const SmcAccessLayout l = smu7_access_layout();
  CHECK(l.index == 0x1AC && l.data == 0x1AD && l.access_cntl == 0x92 && l.auto_increment == 0x800 && l.ram_limit == 0x40000);
  const SmcAccessLayout k = kv_access_layout();
  CHECK(k.index == 0x80 && k.data == 0x81 && k.access_cntl == 0x90 && k.auto_increment == 1 && k.unaligned_ram);
}

void test_ram() {
  RegisterModel mmio("mmio", 0x10000);
  FakeAmdFwSmc fake(mmio, fake_layout(smu7_access_layout()));
  AmdFwSmc smc(mmio, smu7_access_layout());
  // A register access: index, auto-increment cleared, data.
  mmio.poke(4 * 0x92, 0x800 | 0x3);
  smc.write(0x80000004, 0x1);
  CHECK(fake.load(0x80000004) == 1);
  CHECK(mmio.peek(4 * 0x92) == 0x3);   // the other access-control bits kept
  CHECK(mmio.wrote_in_order({{4 * 0x1AC, 0x80000004}, {4 * 0x92, 0x3}, {4 * 0x1AD, 1}}));
  // Big-endian byte strings: 4 + 3 bytes; the tail keeps the low byte of the SMC word.
  fake.mem[0x1004] = 0x000000EE;
  const uint8_t bytes[7] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77};
  CHECK(smc.copy_to_smc(0x1000, ConstByteView(bytes, 7), 0x40000) == SmcStatus::Ok);
  CHECK_EQ(fake.load(0x1000), 0x11223344);
  CHECK_EQ(fake.load(0x1004), 0x556677EE);
  uint8_t back[7] = {};
  CHECK(smc.copy_from_smc(0x1000, ByteView(back, 7), 0x40000) == SmcStatus::Ok);
  for (int i = 0; i < 7; ++i) CHECK(back[i] == bytes[i]);
  uint32_t value = 0;
  CHECK(smc.read_dword(0x1004, &value, 0x40000) == SmcStatus::Ok && value == 0x556677EE);
  CHECK(smc.write_dword(0x1008, 0xCAFEF00D, 0x40000) == SmcStatus::Ok && fake.load(0x1008) == 0xCAFEF00D);
  // SMU 7 dGPU: the start must be aligned; the end must stay below the limit.
  CHECK(smc.copy_to_smc(0x1001, ConstByteView(bytes, 2), 0x40000) == SmcStatus::Misaligned);
  CHECK(smc.copy_to_smc(0x3FFFC, ConstByteView(bytes, 4), 0x40000) == SmcStatus::Ok);
  CHECK(smc.copy_to_smc(0x3FFFC, ConstByteView(bytes, 5), 0x40000) == SmcStatus::OutOfRange);
  CHECK(smc.copy_to_smc(0x40000, ConstByteView(bytes, 1), 0x40000) == SmcStatus::OutOfRange);
  CHECK(smc.copy_to_smc(0xFFFFFFFC, ConstByteView(bytes, 7), 0x40000) == SmcStatus::OutOfRange);
  CHECK(smc.read_dword(0x1002, &value, 0x40000) == SmcStatus::Misaligned);
  CHECK(smc.copy_to_smc(0x100, ConstByteView(bytes, 4), 0x50000) == SmcStatus::OutOfRange);   // a limit above the RAM
  CHECK(mmio.violations().empty());
}

void test_ram_kaveri_unaligned() {
  RegisterModel mmio("mmio", 0x10000);
  FakeAmdFwSmc fake(mmio, fake_layout(kv_access_layout()));
  AmdFwSmc smc(mmio, kv_access_layout());
  fake.mem[0x2000] = 0xA0A1A2A3;
  fake.mem[0x2004] = 0xB0B1B2B3;
  const uint8_t bytes[3] = {0x01, 0x02, 0x03};
  // Starting at byte 2 of a dword: bytes 2, 3 of 0x2000 and byte 0 of 0x2004.
  CHECK(smc.copy_to_smc(0x2002, ConstByteView(bytes, 3), 0x40000) == SmcStatus::Ok);
  CHECK_EQ(fake.load(0x2000), 0xA0A10102);
  CHECK_EQ(fake.load(0x2004), 0x03B1B2B3);
  uint8_t back[3] = {};
  CHECK(smc.copy_from_smc(0x2002, ByteView(back, 3), 0x40000) == SmcStatus::Ok);
  CHECK(back[0] == 1 && back[1] == 2 && back[2] == 3);
  // Within one dword.
  CHECK(smc.copy_to_smc(0x2005, ConstByteView(bytes, 1), 0x40000) == SmcStatus::Ok);
  CHECK_EQ(fake.load(0x2004), 0x0301B2B3);
}

void test_upload() {
  RegisterModel mmio("mmio", 0x10000);
  FakeAmdFwSmc fake(mmio, fake_layout(smu7_access_layout()));
  AmdFwSmc smc(mmio, smu7_access_layout());
  std::vector<uint8_t> image = {0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08};
  CHECK(smc.upload_firmware(ConstByteView(image.data(), image.size())) == SmcStatus::Ok);
  // Raw from the file (a little-endian load), auto-increment from 0x20000.
  CHECK(fake.uploaded.size() == 2 && fake.uploaded[0] == 0x04030201 && fake.uploaded[1] == 0x08070605);
  CHECK(fake.load(0x20000) == 0x04030201 && fake.load(0x20004) == 0x08070605);
  CHECK((mmio.peek(4 * 0x92) & 0x800) == 0);   // auto-increment off again
  std::vector<uint8_t> odd(6, 1), big(0x20004, 1);
  CHECK(smc.upload_firmware(ConstByteView(odd.data(), odd.size())) == SmcStatus::BadImage);
  CHECK(smc.upload_firmware(ConstByteView(big.data(), big.size())) == SmcStatus::BadImage);
  CHECK(smc.upload_firmware(ConstByteView()) == SmcStatus::BadImage);
  std::vector<uint8_t> full(0x20000, 2);
  CHECK(smc.upload_firmware(ConstByteView(full.data(), full.size())) == SmcStatus::Ok);
}

void test_start_non_protected() {
  RegisterModel mmio("mmio", 0x10000);
  FakeDriverTime time;
  FakeAmdFwSmc fake(mmio, fake_layout(smu7_access_layout()));
  fake.mem[FakeAmdFwSmc::kClockCntl] = 1;   // clock stopped: not running
  fake.mem[FakeAmdFwSmc::kSmuFirmware] = 1u << 17;   // hard key, non-protected
  AmdFwSmc smc(mmio, smu7_access_layout());
  LegacyMailbox mailbox(mmio, time, smu7_mailbox(), LegacyKind::Smu7);
  const Smu7State state = smu7_probe(smc);
  CHECK(!state.running && !state.protected_mode && state.hard_key);
  std::vector<uint8_t> image(0x100, 0xAB);
  CHECK(smu7_start(smc, mailbox, time, state, ConstByteView(image.data(), image.size())) == SmcStatus::Ok);
  CHECK(fake.starts == 1);
  CHECK_EQ(fake.load(0), 0xE0008040);
  CHECK(fake.load(FakeAmdFwSmc::kFirmwareFlags) == 1 && (fake.load(FakeAmdFwSmc::kClockCntl) & 1) == 0);
  CHECK(fake.messages.empty());   // no Test message in non-protected mode
  // Already running: nothing is done.
  fake.mem[FakeAmdFwSmc::kPc] = 0x20100;
  const Smu7State running = smu7_probe(smc);
  CHECK(running.running);
  const uint64_t writes = mmio.write_count();
  CHECK(smu7_start(smc, mailbox, time, running, ConstByteView(image.data(), image.size())) == SmcStatus::Ok);
  CHECK(mmio.write_count() == writes);
  // The boot sequence never done: timeout before anything is written.
  RegisterModel mmio2("mmio", 0x10000);
  FakeAmdFwSmc fake2(mmio2, fake_layout(smu7_access_layout()));
  fake2.mem[FakeAmdFwSmc::kClockCntl] = 1;
  fake2.mem[FakeAmdFwSmc::kRcuUcEvents] = 0;
  AmdFwSmc smc2(mmio2, smu7_access_layout());
  LegacyMailbox mailbox2(mmio2, time, smu7_mailbox(), LegacyKind::Smu7);
  const uint64_t before = time.total_delay_us();
  CHECK(smu7_start(smc2, mailbox2, time, smu7_probe(smc2), ConstByteView(image.data(), image.size())) == SmcStatus::Timeout);
  CHECK(time.total_delay_us() - before >= kPowerplayPolls);
  CHECK(fake2.uploaded.empty());
  // The firmware never enables its interrupts.
  RegisterModel mmio3("mmio", 0x10000);
  FakeAmdFwSmc fake3(mmio3, fake_layout(smu7_access_layout()));
  fake3.mem[FakeAmdFwSmc::kClockCntl] = 1;
  fake3.never_start = true;
  AmdFwSmc smc3(mmio3, smu7_access_layout());
  LegacyMailbox mailbox3(mmio3, time, smu7_mailbox(), LegacyKind::Smu7);
  CHECK(smu7_start(smc3, mailbox3, time, smu7_probe(smc3), ConstByteView(image.data(), image.size())) == SmcStatus::Timeout);
  CHECK(smu7_start(smc3, mailbox3, time, smu7_probe(smc3), ConstByteView(image.data(), 6)) == SmcStatus::BadImage);
}

void test_start_protected() {
  FakeDriverTime time;
  std::vector<uint8_t> image(0x100, 0xCD);
  {
    RegisterModel mmio("mmio", 0x10000);
    FakeAmdFwSmc fake(mmio, fake_layout(smu7_access_layout()));
    fake.mem[FakeAmdFwSmc::kClockCntl] = 1;
    fake.mem[FakeAmdFwSmc::kSmuFirmware] = (1u << 16) | (1u << 17);
    fake.mem[FakeAmdFwSmc::kSmuStatus] = 0xDEAD;
    AmdFwSmc smc(mmio, smu7_access_layout());
    LegacyMailbox mailbox(mmio, time, smu7_mailbox(), LegacyKind::Smu7);
    const Smu7State state = smu7_probe(smc);
    CHECK(state.protected_mode && state.hard_key);
    Smu7StartResult result;
    CHECK(smu7_start(smc, mailbox, time, state, ConstByteView(image.data(), image.size()), &result) == SmcStatus::Ok);
    CHECK(result.test_message == SmuStatus::Ok);
    CHECK(fake.messages.size() == 1 && fake.messages[0] == 0x100 && fake.arguments[0] == 0x20000);
    CHECK(fake.starts == 2);   // the start, then the reset pulse after the pass
    CHECK(fake.load(FakeAmdFwSmc::kFirmwareFlags) == 1);
    CHECK(fake.load(0) == 0);   // no jump in protected mode
  }
  {
    // SMU_PASS stays 0: the start failed.
    RegisterModel mmio("mmio", 0x10000);
    FakeAmdFwSmc fake(mmio, fake_layout(smu7_access_layout()));
    fake.mem[FakeAmdFwSmc::kClockCntl] = 1;
    fake.mem[FakeAmdFwSmc::kSmuFirmware] = 1u << 16;
    fake.pass = false;
    AmdFwSmc smc(mmio, smu7_access_layout());
    LegacyMailbox mailbox(mmio, time, smu7_mailbox(), LegacyKind::Smu7);
    CHECK(smu7_start(smc, mailbox, time, smu7_probe(smc), ConstByteView(image.data(), image.size())) == SmcStatus::StartFailed);
    CHECK(fake.starts == 1);
  }
  {
    // The firmware never enables its interrupts after the release.
    RegisterModel mmio("mmio", 0x10000);
    FakeAmdFwSmc fake(mmio, fake_layout(smu7_access_layout()));
    fake.mem[FakeAmdFwSmc::kClockCntl] = 1;
    fake.mem[FakeAmdFwSmc::kSmuFirmware] = 1u << 16;
    fake.never_start = true;
    AmdFwSmc smc(mmio, smu7_access_layout());
    LegacyMailbox mailbox(mmio, time, smu7_mailbox(), LegacyKind::Smu7);
    CHECK(smu7_start(smc, mailbox, time, smu7_probe(smc), ConstByteView(image.data(), image.size())) == SmcStatus::Timeout);
    CHECK(fake.messages.empty());
  }
}

void test_header() {
  RegisterModel mmio("mmio", 0x10000);
  FakeAmdFwSmc fake(mmio, fake_layout(smu7_access_layout()));
  AmdFwSmc smc(mmio, smu7_access_layout());
  fake.mem[0x20014] = 0x01020304;   // Version
  fake.mem[0x20020] = 0x00020100;   // EntryPoint
  fake.mem[0x20030] = 0x0003F800;   // SoftRegisters
  fake.mem[0x20034] = 0x0003C000;   // DpmTable
  fake.mem[0x20038] = 0x0003E000;   // FanTable
  Smu7FirmwareHeader h;
  CHECK(smu7_read_header(smc, &h) == SmcStatus::Ok);
  CHECK(h.version == 0x01020304 && h.entry_point == 0x20100 && h.soft_registers == 0x3F800 && h.dpm_table == 0x3C000 && h.fan_table == 0x3E000);
  uint32_t offset = 0;
  CHECK(smu7_ucode_load_status_offset(Chip::Topaz, &offset) && offset == 0x68);
  CHECK(smu7_ucode_load_status_offset(Chip::Polaris10, &offset) && offset == 0x6C);
  CHECK(smu7_ucode_load_status_offset(Chip::VegaM, &offset) && offset == 0x6C);
  CHECK(!smu7_ucode_load_status_offset(Chip::Carrizo, &offset));
}

void test_kaveri_mailbox() {
  RegisterModel mmio("mmio", 0x10000);
  FakeDriverTime time;
  FakeAmdFwSmc fake(mmio, fake_layout(kv_access_layout()));
  AmdFwSmc smc(mmio, kv_access_layout());
  LegacyMailbox mailbox(mmio, time, smu7_mailbox(), LegacyKind::Smu7Fusion);
  fake.mem[kKvSysconMsgArg0] = 0x1F;
  mmio.poke(4 * 0x95, 0);   // the previous response is not waited for
  uint32_t mask = 0;
  CHECK(kv_query(mailbox, smc, 0x162, &mask) == SmuStatus::Ok && mask == 0x1F);
  CHECK(mmio.writes_to(4 * 0x95).empty());   // no response clear before the message
  CHECK(mmio.writes_to(4 * 0xA4).empty());   // no argument for a query
  CHECK(mailbox.send(0x145, 0x7, true) == SmuStatus::Ok);
  CHECK(mmio.wrote_in_order({{4 * 0xA4, 7}, {4 * 0x94, 0x145}}));
  for (const uint32_t bad : {0xFFu, 0xFEu, 0x2u}) {
    fake.message_response = bad;
    CHECK(mailbox.send(0x14E) != SmuStatus::Ok);
  }
  fake.message_response = 0;
  CHECK(mailbox.send(0x14E) == SmuStatus::Timeout);
  fake.mem[0xC0300E0C] = (49 + 45) * 8;
  CHECK(kv_temperature(smc) == 45);
}

void test_threads() {
  // Several threads using the pair at once: each word must land where its thread meant it.
  RegisterModel mmio("mmio", 0x10000);
  FakeAmdFwSmc fake(mmio, fake_layout(smu7_access_layout()));
  AmdFwSmc smc(mmio, smu7_access_layout());
  std::vector<std::thread> threads;
  for (uint32_t t = 0; t < 4; ++t) {
    threads.emplace_back([&smc, t] {
      for (uint32_t i = 0; i < 200; ++i) {
        const uint8_t b[4] = {static_cast<uint8_t>(t), static_cast<uint8_t>(i), 0x5A, static_cast<uint8_t>(t ^ i)};
        (void)smc.copy_to_smc(0x8000 + t * 0x1000 + i * 4, ConstByteView(b, 4), 0x40000);
      }
    });
  }
  for (auto& th : threads) th.join();
  for (uint32_t t = 0; t < 4; ++t) {
    for (uint32_t i = 0; i < 200; ++i) {
      const uint32_t want = (t << 24) | ((i & 0xFF) << 16) | 0x5A00 | ((t ^ i) & 0xFF);
      if (fake.load(0x8000 + t * 0x1000 + i * 4) != want) {
        CHECK(false);
        return;
      }
    }
  }
}

}  // namespace

int main() {
  test_layouts();
  test_ram();
  test_ram_kaveri_unaligned();
  test_upload();
  test_start_non_protected();
  test_start_protected();
  test_header();
  test_kaveri_mailbox();
  test_threads();
  if (g_failed) {
    printf("AmdFwSmcTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdFwSmcTest: all passed\n");
  return 0;
}
