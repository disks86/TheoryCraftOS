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

// Host test of the PSP services beyond the load path (AmdFwPsp) against docs/Hardware/AMD/FirmwarePspSmu.md sections 6.2 (15.0.3 sign of life,
// TOS unload wait, the SPL fallback), 8.9 (TA commands, BOOT_CFG), 8.12 (mode-1 reset, the 13.0.10 quirk, sOS reload, USB-C PD, SPI ROM) and
// 14.3 (the 15.0.8 PSP interrupt), with tests/FakeAmdFwPsp.hpp playing the PSP.
#include <stdio.h>
#include <vector>
#include "FakeAmdFwGpu.hpp"
#include "FakeAmdFwPsp.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwPsp.hpp"

using namespace hardware::amd_fw;
using amd_fw_test::FakeAmdFwGpu;
using amd_fw_test::FakeAmdFwPsp;
using drivertest::FakeDriverTime;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kMp0Seg0 = 0x16000, kMp0Seg1 = 0x20000, kMp0Seg2 = 0x30000, kMp0Seg3 = 0x38000;

struct Gpu : FakeAmdFwGpu {
  Gpu() {
    set_segment(Ip::Mp0, 0, kMp0Seg0);
    set_segment(Ip::Mp0, 1, kMp0Seg1);
    set_segment(Ip::Mp0, 2, kMp0Seg2);
    set_segment(Ip::Mp0, 3, kMp0Seg3);
  }
};

uint32_t le32(const std::vector<uint8_t>& b, size_t at) {
  return uint32_t{b[at]} | (uint32_t{b[at + 1]} << 8) | (uint32_t{b[at + 2]} << 16) | (uint32_t{b[at + 3]} << 24);
}

uint64_t at(FakeAmdFwGpu& gpu, uint8_t segment, uint32_t offset) { return gpu.at(Ip::Mp0, segment, offset); }

void test_sos_alive_15_0_3() {
  Gpu gpu;
  FakeDriverTime time;
  AmdFwPsp psp(gpu, time);
  CHECK(psp.init(ip(15, 0, 3), false) == PspStatus::Ok);
  // The generated MP 15.0.3 table: PCRU0 C2PMSG_35 at segment 2, 0x4263; C2PMSG_81 at 0x4291.
  CHECK_EQ(psp.regs()[PspReg::C2p35], at(gpu, 2, 0x4263));
  CHECK_EQ(psp.regs()[PspReg::C2p81], at(gpu, 2, 0x4291));
  gpu.mmio.poke(at(gpu, 2, 0x4291), 5);   // C2PMSG_81 non-zero is not the 15.0.3 sign of life
  CHECK(!psp.sos_alive());
  gpu.mmio.poke(at(gpu, 2, 0x4263), 0xAAAA);
  CHECK(psp.sos_alive());
  gpu.mmio.poke(at(gpu, 2, 0x4263), 0x8000AAAA);
  CHECK(!psp.sos_alive());
}

void test_tos_unload() {
  {
    Gpu gpu;
    FakeDriverTime time;
    AmdFwPsp psp(gpu, time);
    CHECK(psp.init(ip(11, 0, 7), false) == PspStatus::Ok);
    // C2PMSG_81 changes on each of the first three reads pairs, then settles.
    uint32_t value = 0x100;
    int reads = 0;
    gpu.mmio.define(at(gpu, 0, 0x91)).on_read([&](uint64_t) -> uint64_t { return reads++ < 5 ? ++value : value; });
    const uint64_t before = time.total_delay_us();
    CHECK(psp.wait_tos_unload() == PspStatus::Ok);
    CHECK(time.total_delay_us() - before == 3 * kTosUnloadIntervalUs);   // three tries of read, 1 ms, read
  }
  {
    Gpu gpu;
    FakeDriverTime time;
    AmdFwPsp psp(gpu, time);
    CHECK(psp.init(ip(11, 0, 7), false) == PspStatus::Ok);
    uint32_t value = 0;
    gpu.mmio.define(at(gpu, 0, 0x91)).on_read([&](uint64_t) -> uint64_t { return ++value; });   // never settles
    CHECK(psp.wait_tos_unload() == PspStatus::Timeout);
    CHECK_EQ(value, 2 * kTosUnloadTries);
  }
  {
    Gpu gpu;
    FakeDriverTime time;
    AmdFwPsp psp(gpu, time);
    CHECK(psp.init(ip(13, 0, 0), false) == PspStatus::Ok);
    CHECK(psp.wait_tos_unload() == PspStatus::NotSupported);   // v11 only
  }
}

void test_spl_fallback() {
  std::vector<uint8_t> kdb(0x100, 0xD1), spl(0x80, 0x5A), sys(0x200, 0x51), sos(0x300, 0x50);
  PspContainer c;
  c.images[static_cast<uint32_t>(PspImage::Kdb)] = {ConstByteView(kdb.data(), kdb.size()), 1};
  c.images[static_cast<uint32_t>(PspImage::Spl)] = {ConstByteView(spl.data(), spl.size()), 2};
  c.images[static_cast<uint32_t>(PspImage::SysDrv)] = {ConstByteView(sys.data(), sys.size()), 3};
  c.images[static_cast<uint32_t>(PspImage::Sos)] = {ConstByteView(sos.data(), sos.size()), 5};
  {
    // 13.0.0: the SPL image is refused once; the stage is sent again with the KDB image, and the load goes on.
    Gpu gpu;
    FakeDriverTime time;
    AmdFwPsp psp(gpu, time);
    CHECK(psp.init(ip(13, 0, 0), false) == PspStatus::Ok);
    FakeAmdFwPsp fake(gpu, psp.regs(), false);
    fake.image_bytes = 0x100;
    fake.refuse_command = 0x10000000;
    fake.refusals = 1;
    const uint64_t c2p35 = psp.regs()[PspReg::C2p35];
    // The PSP reports ready again well after the driver gave up on the refused command.
    time.at(1'500'000, [&] { gpu.mmio.poke(c2p35, 0x80000000u); });
    CHECK(psp.run_bootloader(c) == PspStatus::Ok);
    CHECK(psp.spl_fell_back_to_kdb());
    CHECK(fake.stages.size() == 5);
    if (fake.stages.size() == 5) {
      CHECK_EQ(fake.stages[0].command, 0x80000);
      CHECK_EQ(fake.stages[1].command, 0x10000000);
      CHECK(fake.stages[1].image[0] == 0x5A && fake.stages[1].image[0x80] == 0);   // the SPL image first
      CHECK_EQ(fake.stages[2].command, 0x10000000);
      CHECK(fake.stages[2].image[0] == 0xD1 && fake.stages[2].image[0xFF] == 0xD1);   // then the KDB image
      CHECK_EQ(fake.stages[3].command, 0x10000);
      CHECK_EQ(fake.stages[4].command, 0x20000);
    }
  }
  {
    // v14 has no fallback: a refused SPL image fails the load.
    Gpu gpu;
    FakeDriverTime time;
    AmdFwPsp psp(gpu, time);
    CHECK(psp.init(ip(14, 0, 2), false) == PspStatus::Ok);
    FakeAmdFwPsp fake(gpu, psp.regs(), false);
    fake.refuse_command = 0x10000000;
    fake.refusals = 1;
    CHECK(psp.run_bootloader(c) == PspStatus::Timeout);
    CHECK(!psp.spl_fell_back_to_kdb());
    CHECK(fake.stages.size() == 2);
  }
  {
    // 13.0.0, the SPL accepted: no fallback.
    Gpu gpu;
    FakeDriverTime time;
    AmdFwPsp psp(gpu, time);
    CHECK(psp.init(ip(13, 0, 7), false) == PspStatus::Ok);
    FakeAmdFwPsp fake(gpu, psp.regs(), false);
    CHECK(psp.run_bootloader(c) == PspStatus::Ok);
    CHECK(!psp.spl_fell_back_to_kdb() && fake.stages.size() == 4);
  }
}

void test_ta() {
  Gpu gpu;
  FakeDriverTime time;
  AmdFwPsp psp(gpu, time);
  CHECK(psp.init(ip(13, 0, 0), false) == PspStatus::Ok);
  FakeAmdFwPsp fake(gpu, psp.regs(), false);
  CHECK(psp.ring_create() == PspStatus::Ok);
  GpuBuffer shared;
  CHECK(gpu.allocate(kTaSharedBytes, 0x1000, Placement::VramOrGtt, &shared));
  std::vector<uint8_t> ta(0x2000, 0x7A);
  uint32_t session = 0;
  CHECK(psp.load_ta(ConstByteView(ta.data(), ta.size()), shared, false, &session) == PspStatus::Ok);
  CHECK_EQ(session, 0x51);
  CHECK(fake.commands.size() == 1);
  if (!fake.commands.empty()) {
    const auto& b = fake.commands[0].body;
    CHECK_EQ(fake.commands[0].id, 1);
    CHECK_EQ(le32(b, 0) | (uint64_t{le32(b, 4)} << 32), psp.private_buffer().gpu_address);
    CHECK_EQ(le32(b, 8), 0x2000);
    CHECK_EQ(le32(b, 12) | (uint64_t{le32(b, 16)} << 32), shared.gpu_address);
    CHECK_EQ(le32(b, 20), 16384);
  }
  CHECK(psp.private_buffer().cpu[0x1FFF] == 0x7A && psp.private_buffer().cpu[0x2000] == 0);
  // The ASD: LOAD_ASD with no shared buffer.
  CHECK(psp.load_ta(ConstByteView(ta.data(), ta.size()), GpuBuffer{}, true, &session) == PspStatus::Ok);
  if (fake.commands.size() == 2) {
    CHECK_EQ(fake.commands[1].id, 4);
    CHECK(le32(fake.commands[1].body, 12) == 0 && le32(fake.commands[1].body, 16) == 0 && le32(fake.commands[1].body, 20) == 0);
  }
  // A TA without its shared buffer, and an empty image.
  CHECK(psp.load_ta(ConstByteView(ta.data(), ta.size()), GpuBuffer{}, false, &session) == PspStatus::BadArgument);
  CHECK(psp.load_ta(ConstByteView(), shared, false, &session) == PspStatus::BadImage);
  CHECK(fake.commands.size() == 2);
  CHECK(psp.invoke_ta(0x51, 3) == PspStatus::Ok);
  CHECK(psp.unload_ta(0x51) == PspStatus::Ok);
  if (fake.commands.size() == 4) {
    CHECK(fake.commands[2].id == 3 && le32(fake.commands[2].body, 0) == 0x51 && le32(fake.commands[2].body, 4) == 3);
    CHECK(fake.commands[3].id == 2 && le32(fake.commands[3].body, 0) == 0x51);
  }
  // BOOT_CFG: set GECC, then get.
  CHECK(psp.boot_config(PspBootConfigCommand::Set, 1) == PspStatus::Ok);
  fake.response_specific0 = 1;
  uint32_t config = 0;
  CHECK(psp.boot_config(PspBootConfigCommand::Get, 0, &config) == PspStatus::Ok && config == 1);
  if (fake.commands.size() == 6) {
    const auto& set = fake.commands[4].body;
    CHECK(fake.commands[4].id == 0x22 && le32(set, 4) == 1 && le32(set, 8) == 1 && le32(set, 12) == 1);
    CHECK(le32(fake.commands[5].body, 4) == 2 && le32(fake.commands[5].body, 8) == 0);
  }
  // A failing TA command reports the status.
  fake.response_status = 0xA001;
  PspResponse response;
  CHECK(psp.invoke_ta(0x51, 1, &response) == PspStatus::CommandFailed && response.status == 0xA001);
  gpu.release(shared);
  CHECK(gpu.mmio.violations().empty());
}

void test_mode1() {
  for (const IpVersion v : {ip(9, 0, 0), ip(11, 0, 0), ip(12, 0, 1)}) {
    Gpu gpu;
    FakeDriverTime time;
    AmdFwPsp psp(gpu, time);
    CHECK(psp.init(v, false) == PspStatus::Ok);
    FakeAmdFwPsp fake(gpu, psp.regs(), false);
    CHECK(psp.ring_create() == PspStatus::Ok);
    const uint64_t before = time.total_delay_us();
    CHECK(psp.mode1_reset() == PspStatus::Ok);
    CHECK(fake.mode1_resets == 1);
    CHECK(time.total_delay_us() - before >= kMode1WaitUs);
    CHECK(!psp.ring_ready());
    CHECK(gpu.mmio.writes_to(psp.regs()[PspReg::C2p64]).back() == 0x70000);
  }
  {
    // v3.1 waits for C2PMSG_33 bit 31; v12 for C2PMSG_33 & 0x8000FFFF == 0x80000000.
    Gpu gpu;
    FakeDriverTime time;
    AmdFwPsp psp(gpu, time);
    CHECK(psp.init(ip(12, 0, 1), false) == PspStatus::Ok);
    FakeAmdFwPsp fake(gpu, psp.regs(), false);
    gpu.mmio.poke(psp.regs()[PspReg::C2p33], 0x80000001u);
    CHECK(psp.mode1_reset() == PspStatus::Timeout);
    Gpu gpu31;
    AmdFwPsp psp31(gpu31, time);
    CHECK(psp31.init(ip(9, 0, 0), false) == PspStatus::Ok);
    FakeAmdFwPsp fake31(gpu31, psp31.regs(), false);
    gpu31.mmio.poke(psp31.regs()[PspReg::C2p33], 0x80000001u);
    CHECK(psp31.mode1_reset() == PspStatus::Ok);   // bit 31 alone
    gpu31.mmio.poke(psp31.regs()[PspReg::C2p33], 0);
    CHECK(psp31.mode1_reset() == PspStatus::Timeout);
  }
  {
    // v11 does no wait after the reset; the sOS must be ready before it.
    Gpu gpu;
    FakeDriverTime time;
    AmdFwPsp psp(gpu, time);
    CHECK(psp.init(ip(11, 0, 7), false) == PspStatus::Ok);
    FakeAmdFwPsp fake(gpu, psp.regs(), false);
    gpu.mmio.poke(psp.regs()[PspReg::C2p33], 0);
    CHECK(psp.mode1_reset() == PspStatus::Ok);
    gpu.mmio.poke(psp.regs()[PspReg::C2p64], 0x80000003u);
    CHECK(psp.mode1_reset() == PspStatus::Timeout && fake.mode1_resets == 1);
  }
  for (const IpVersion v : {ip(10, 0, 0), ip(13, 0, 0), ip(14, 0, 2)}) {
    Gpu gpu;
    FakeDriverTime time;
    AmdFwPsp psp(gpu, time);
    CHECK(psp.init(v, false) == PspStatus::Ok);
    CHECK(psp.mode1_reset() == PspStatus::NotSupported);
  }
}

void test_quirks() {
  {
    Gpu gpu;
    FakeDriverTime time;
    AmdFwPsp psp(gpu, time);
    CHECK(psp.init(ip(13, 0, 10), false) == PspStatus::Ok);
    gpu.mmio.poke(psp.regs()[PspReg::C2p67], 0x30);
    const uint64_t before = time.total_delay_us();
    CHECK(psp.fatal_error_quirk() == PspStatus::Ok);
    CHECK_EQ(gpu.mmio.peek(psp.regs()[PspReg::C2p67]), 0x40);
    CHECK(time.total_delay_us() - before == kFatalQuirkWaitUs);
    CHECK(!psp.sos_reload_needed(1));   // 13.0.10 never reloads the sOS
  }
  {
    Gpu gpu;
    FakeDriverTime time;
    AmdFwPsp psp(gpu, time);
    CHECK(psp.init(ip(13, 0, 0), false) == PspStatus::Ok);
    CHECK(psp.fatal_error_quirk() == PspStatus::NotSupported);
  }
  for (const IpVersion v : {ip(13, 0, 2), ip(13, 0, 6), ip(13, 0, 14)}) {
    Gpu gpu;
    FakeDriverTime time;
    AmdFwPsp psp(gpu, time);
    CHECK(psp.init(v, false) == PspStatus::Ok);
    gpu.mmio.poke(psp.regs()[PspReg::C2p58], 0x00360040);
    CHECK(!psp.sos_reload_needed(0x00360040));
    CHECK(psp.sos_reload_needed(0x00360041));
  }
}

void test_usbc_pd() {
  Gpu gpu;
  FakeDriverTime time;
  AmdFwPsp psp(gpu, time);
  CHECK(psp.init(ip(11, 0, 7), false) == PspStatus::Ok);
  FakeAmdFwPsp fake(gpu, psp.regs(), false);
  GpuBuffer image;
  CHECK(gpu.allocate(1u << 20, 1u << 20, Placement::Vram, &image));
  CHECK(psp.usbc_pd_load(image) == PspStatus::Ok);
  CHECK(fake.stages.size() == 1 && fake.stages[0].command == 0x4800000 && fake.stages[0].address == image.gpu_address);
  CHECK(gpu.mmio.wrote_in_order({{psp.regs()[PspReg::C2p36], image.gpu_address >> 20}, {psp.regs()[PspReg::C2p35], 0x4800000}}));
  fake.pd_status = 0x12;
  CHECK(psp.usbc_pd_load(image) == PspStatus::CommandFailed);
  fake.pd_version = 0x00410020;
  uint32_t version = 0;
  CHECK(psp.usbc_pd_version(&version) == PspStatus::Ok && version == 0x00410020);
  // Never done: up to 240 s, polled every second.
  fake.bootloader_hangs = true;
  fake.pd_status = 0;
  gpu.mmio.define(psp.regs()[PspReg::C2p35]).on_write([&](uint64_t) { gpu.mmio.poke(psp.regs()[PspReg::C2p35], 0x4800000); });
  const uint64_t before = time.total_delay_us();
  CHECK(psp.usbc_pd_load(image) == PspStatus::Timeout);
  CHECK(time.total_delay_us() - before >= kUsbcPdWaitUs && time.total_delay_us() - before <= kUsbcPdWaitUs + kUsbcPdPollUs);
  // An image buffer that is not 1 MiB aligned, and a variant without the service.
  GpuBuffer odd = image;
  odd.gpu_address += 0x1000;
  CHECK(psp.usbc_pd_load(odd) == PspStatus::BadArgument);
  AmdFwPsp other(gpu, time);
  CHECK(other.init(ip(11, 0, 5), false) == PspStatus::Ok);
  CHECK(other.usbc_pd_load(image) == PspStatus::NotSupported);
  gpu.release(image);
}

void test_spi_rom() {
  Gpu gpu;
  FakeDriverTime time;
  AmdFwPsp psp(gpu, time);
  CHECK(psp.init(ip(13, 0, 0), false) == PspStatus::Ok);
  FakeAmdFwPsp fake(gpu, psp.regs(), false);
  GpuBuffer image;
  CHECK(gpu.allocate(0x200000, 0x1000, Placement::Vram, &image));
  CHECK(psp.spi_rom_update(image) == PspStatus::Ok);
  CHECK(fake.spi_commands.size() == 3);
  if (fake.spi_commands.size() == 3) {
    CHECK(fake.spi_commands[0].first == 2 && fake.spi_commands[0].second == static_cast<uint32_t>(image.gpu_address));
    CHECK(fake.spi_commands[1].first == 3 && fake.spi_commands[1].second == static_cast<uint32_t>(image.gpu_address >> 32));
    CHECK(fake.spi_commands[2].first == 4);
  }
  const uint64_t c115 = psp.regs()[PspReg::C2p115], c116 = psp.regs()[PspReg::C2p116], c73 = psp.regs()[PspReg::C2p73];
  CHECK(gpu.mmio.wrote_in_order({{c116, static_cast<uint32_t>(image.gpu_address)}, {c115, 2u << 16}, {c73, 1}, {c116, image.gpu_address >> 32},
                                 {c115, 3u << 16}, {c73, 1}, {c115, 4u << 16}, {c73, 1}}));
  fake.spi_commands.clear();
  CHECK(psp.spi_rom_dump(image) == PspStatus::Ok);
  CHECK(fake.spi_commands.size() == 3 && fake.spi_commands[0].first == 0xF && fake.spi_commands[1].first == 0x10 &&
        fake.spi_commands[2].first == 0x11);
  // A failure status, a long command that never finishes (60 s), and the PSP not ready to start.
  fake.spi_status = 5;
  CHECK(psp.spi_rom_update(image) == PspStatus::CommandFailed);
  fake.spi_status = 0;
  fake.spi_hangs = true;
  const uint64_t before = time.total_delay_us();
  CHECK(psp.spi_rom_update(image) == PspStatus::Timeout);
  CHECK(time.total_delay_us() - before >= kPspBasicWaitPolls);   // the first short command gives up after one basic wait
  gpu.mmio.poke(c115, 0);
  CHECK(psp.spi_rom_update(image) == PspStatus::Timeout);
  AmdFwPsp other(gpu, time);
  CHECK(other.init(ip(13, 0, 6), false) == PspStatus::Ok);
  CHECK(other.spi_rom_update(image) == PspStatus::NotSupported);
  gpu.release(image);
}

void test_spi_long_wait() {
  Gpu gpu;
  FakeDriverTime time;
  AmdFwPsp psp(gpu, time);
  CHECK(psp.init(ip(14, 0, 2), false) == PspStatus::Ok);
  FakeAmdFwPsp fake(gpu, psp.regs(), false);
  GpuBuffer image;
  CHECK(gpu.allocate(0x1000, 0x1000, Placement::Vram, &image));
  // The flash command (4) never reports done: 60 s of 1 ms polls.
  const uint64_t c115 = psp.regs()[PspReg::C2p115];
  gpu.mmio.define(psp.regs()[PspReg::C2p73]).on_write([&](uint64_t) {
    const uint32_t command = static_cast<uint32_t>(gpu.mmio.peek(c115) >> 16);
    if (command != 4) gpu.mmio.poke(c115, 0x80000000u | (command << 16));
  });
  const uint64_t before = time.total_delay_us();
  CHECK(psp.spi_rom_update(image) == PspStatus::Timeout);
  CHECK(time.total_delay_us() - before >= kSpiLongWaitUs);
  gpu.release(image);
}

void test_interrupt() {
  Gpu gpu;
  FakeDriverTime time;
  AmdFwPsp psp(gpu, time);
  CHECK(psp.init(ip(15, 0, 8), false) == PspStatus::Ok);
  const uint64_t sw_int = at(gpu, 1, 0x141), ctrl = at(gpu, 1, 0x142);
  CHECK_EQ(psp.regs()[PspReg::IhSwInt], sw_int);
  CHECK_EQ(psp.regs()[PspReg::IhSwIntCtrl], ctrl);
  gpu.mmio.poke(sw_int, 0xFFFF0101);
  gpu.mmio.poke(ctrl, 0x1);
  CHECK(psp.interrupt_enable() == PspStatus::Ok);
  CHECK_EQ(gpu.mmio.peek(sw_int), 0xFFFF00FE);   // ID 0xFE, VALID 0, the other bits kept
  CHECK_EQ(gpu.mmio.peek(ctrl), 0);
  CHECK(psp.interrupt_ack() == PspStatus::Ok);
  CHECK_EQ(gpu.mmio.peek(ctrl), 0x100);
  CHECK(psp.interrupt_disable() == PspStatus::Ok);
  CHECK_EQ(gpu.mmio.peek(ctrl), 0x101);
  AmdFwPsp other(gpu, time);
  CHECK(other.init(ip(15, 0, 0), false) == PspStatus::Ok);
  CHECK(other.interrupt_enable() == PspStatus::NotSupported);   // the pair exists on 15.0.0, the driver does not use it
  PspEventDecoded e = decode_psp_event(0x01000002);
  CHECK(e.known && e.category == 1 && e.command == 2);
  e = decode_psp_event(0x02000007);
  CHECK(!e.known && e.category == 2 && e.command == 7);
}

}  // namespace

int main() {
  test_sos_alive_15_0_3();
  test_tos_unload();
  test_spl_fallback();
  test_ta();
  test_mode1();
  test_quirks();
  test_usbc_pd();
  test_spi_rom();
  test_spi_long_wait();
  test_interrupt();
  if (g_failed) {
    printf("AmdFwPspServicesTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdFwPspServicesTest: all passed\n");
  return 0;
}
