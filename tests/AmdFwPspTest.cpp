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

// Host test of the PSP (AmdFwPsp) against docs/Hardware/AMD/FirmwarePspSmu.md sections 6.2 to 6.4 and 7.2, with tests/FakeAmdFwPsp.hpp
// playing the PSP on the registers and memory of tests/FakeAmdFwGpu.hpp.
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <thread>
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

// Images whose bytes say which stage they are.
struct Images {
  std::vector<uint8_t> kdb = std::vector<uint8_t>(0x100, 0xD1), spl = std::vector<uint8_t>(0x80, 0x5A), sys = std::vector<uint8_t>(0x200, 0x51),
                       soc = std::vector<uint8_t>(0x40, 0xC0), sos = std::vector<uint8_t>(0x300, 0x50);
  PspContainer container() const {
    PspContainer c;
    c.images[static_cast<uint32_t>(PspImage::Kdb)] = {ConstByteView(kdb.data(), kdb.size()), 1};
    c.images[static_cast<uint32_t>(PspImage::Spl)] = {ConstByteView(spl.data(), spl.size()), 2};
    c.images[static_cast<uint32_t>(PspImage::SysDrv)] = {ConstByteView(sys.data(), sys.size()), 3};
    c.images[static_cast<uint32_t>(PspImage::SocDrv)] = {ConstByteView(soc.data(), soc.size()), 4};
    c.images[static_cast<uint32_t>(PspImage::Sos)] = {ConstByteView(sos.data(), sos.size()), 5};
    return c;
  }
};

void test_registers() {
  Gpu gpu;
  PspRegisters r;
  CHECK(resolve_psp_registers(gpu, ip(11, 0, 0), false, &r));
  CHECK_EQ(r[PspReg::C2p35], 4 * (kMp0Seg0 + 0x63));
  CHECK_EQ(r[PspReg::C2p64], 4 * (kMp0Seg0 + 0x80));
  CHECK_EQ(r[PspReg::C2p81], 4 * (kMp0Seg0 + 0x91));
  CHECK(resolve_psp_registers(gpu, ip(15, 0, 0), false, &r));
  CHECK_EQ(r[PspReg::C2p64], 4 * (kMp0Seg3 + 0x4280));
  CHECK(resolve_psp_registers(gpu, ip(15, 0, 8), false, &r));
  CHECK_EQ(r[PspReg::C2p33], 4 * (kMp0Seg1 + 0x61));
  CHECK(!resolve_psp_registers(gpu, ip(8, 0, 0), false, &r));
  FakeAmdFwGpu none;
  CHECK(!resolve_psp_registers(none, ip(11, 0, 0), false, &r));   // no MP0 segment
}

void test_bootloader_v11() {
  Gpu gpu;
  FakeDriverTime time;
  AmdFwPsp psp(gpu, time);
  CHECK(psp.init(ip(11, 0, 0), false) == PspStatus::Ok);
  CHECK(gpu.allocations.size() == 4 && gpu.allocations[0].bytes == (1u << 20) && gpu.allocations[0].alignment == (1u << 20));
  CHECK(gpu.allocations[0].placement == Placement::Gtt && gpu.allocations[1].bytes == 0x1000);
  FakeAmdFwPsp fake(gpu, psp.regs(), false);
  fake.image_bytes = 0x400;
  Images images;
  CHECK(!psp.sos_alive());
  CHECK(psp.run_bootloader(images.container()) == PspStatus::Ok);
  // v11: KDB, SPL, system driver, sOS (the SoC driver is not a v11 stage).
  CHECK(fake.stages.size() == 4);
  if (fake.stages.size() == 4) {
    CHECK_EQ(fake.stages[0].command, 0x80000);
    CHECK_EQ(fake.stages[1].command, 0x10000000);
    CHECK_EQ(fake.stages[2].command, 0x10000);
    CHECK_EQ(fake.stages[3].command, 0x20000);
    CHECK(fake.stages[0].image[0] == 0xD1 && fake.stages[0].image[0xFF] == 0xD1 && fake.stages[0].image[0x100] == 0);   // zeroed past the image
    CHECK(fake.stages[1].image[0] == 0x5A && fake.stages[1].image[0x80] == 0);   // the SPL image itself, not the KDB
    CHECK(fake.stages[2].image[0x1FF] == 0x51 && fake.stages[3].image[0x2FF] == 0x50);
    CHECK_EQ(fake.stages[3].address, psp.private_buffer().gpu_address);
  }
  CHECK(psp.sos_alive());
  CHECK(psp.sos_version() == 0);   // v11 has no sOS version register
  // A warm reload: the sOS runs, nothing is sent.
  CHECK(psp.run_bootloader(images.container()) == PspStatus::Ok && fake.stages.size() == 4);
  // A stage the variant does not run.
  CHECK(psp.load_stage(BootStage::SocDrv, ConstByteView(images.soc.data(), images.soc.size())) == PspStatus::NotSupported);
  // Images of 0 bytes and above 1 MiB.
  CHECK(psp.load_stage(BootStage::SysDrv, ConstByteView()) == PspStatus::BadImage);
  std::vector<uint8_t> big((1u << 20) + 1, 1);
  CHECK(psp.load_stage(BootStage::SysDrv, ConstByteView(big.data(), big.size())) == PspStatus::BadImage);
  std::vector<uint8_t> full(1u << 20, 2);
  CHECK(psp.load_stage(BootStage::SysDrv, ConstByteView(full.data(), full.size())) == PspStatus::Ok);
  CHECK(gpu.mmio.violations().empty());
}

void test_bootloader_v13_and_v31() {
  {
    Gpu gpu;
    FakeDriverTime time;
    AmdFwPsp psp(gpu, time);
    CHECK(psp.init(ip(13, 0, 0), false) == PspStatus::Ok);
    FakeAmdFwPsp fake(gpu, psp.regs(), false);
    fake.image_bytes = 0x10;
    Images images;
    CHECK(psp.run_bootloader(images.container()) == PspStatus::Ok);
    // v13: KDB, SPL, system, SoC, (interface, debug, RAS, SPDM absent), sOS.
    CHECK(fake.stages.size() == 5);
    if (fake.stages.size() == 5) {
      CHECK_EQ(fake.stages[3].command, 0xB0000);
      CHECK(fake.stages[3].image[0] == 0xC0);
      CHECK_EQ(fake.stages[4].command, 0x20000);
    }
    CHECK_EQ(psp.sos_version(), fake.sos_version);
    // The sOS stage waits 20 ms and then for C2PMSG_81 to change.
    CHECK(time.total_delay_us() >= 20000);
  }
  {
    Gpu gpu;
    FakeDriverTime time;
    AmdFwPsp psp(gpu, time);
    CHECK(psp.init(ip(9, 0, 0), false) == PspStatus::Ok);
    FakeAmdFwPsp fake(gpu, psp.regs(), false);
    Images images;
    CHECK(psp.run_bootloader(images.container()) == PspStatus::Ok);
    CHECK(fake.stages.size() == 2 && fake.stages[0].command == 0x10000 && fake.stages[1].command == 0x20000);
    CHECK(time.total_delay_us() >= 40000);   // 20 ms after the system driver, 20 ms after the sOS
  }
  {
    // v10 (Raven) has no bootloader stages.
    Gpu gpu;
    FakeDriverTime time;
    AmdFwPsp psp(gpu, time);
    CHECK(psp.init(ip(10, 0, 0), false) == PspStatus::Ok);
    FakeAmdFwPsp fake(gpu, psp.regs(), false);
    Images images;
    CHECK(psp.run_bootloader(images.container()) == PspStatus::Ok && fake.stages.empty());
  }
}

void test_bootloader_failures() {
  {
    // The bootloader never comes back: v11 tries 20 basic waits of 100 000 x 1 us.
    Gpu gpu;
    FakeDriverTime time;
    AmdFwPsp psp(gpu, time);
    CHECK(psp.init(ip(11, 0, 0), false) == PspStatus::Ok);
    FakeAmdFwPsp fake(gpu, psp.regs(), false);
    fake.bootloader_hangs = true;
    Images images;
    CHECK(psp.run_bootloader(images.container()) == PspStatus::Timeout);
    CHECK(fake.stages.size() == 1);
    CHECK(time.total_delay_us() >= 20 * 100000 && time.total_delay_us() < 21 * 100000);
  }
  {
    // v11 ready needs bits 15:0 clear: a status in them is not ready.
    Gpu gpu;
    FakeDriverTime time;
    AmdFwPsp psp(gpu, time);
    CHECK(psp.init(ip(12, 0, 1), false) == PspStatus::Ok);   // v12: one basic wait
    FakeAmdFwPsp fake(gpu, psp.regs(), false);
    gpu.mmio.poke(psp.regs()[PspReg::C2p35], 0);
    Images images;
    CHECK(psp.run_bootloader(images.container()) == PspStatus::Timeout && fake.stages.empty());
    CHECK(time.total_delay_us() >= 100000 && time.total_delay_us() < 100100);
  }
  {
    // The sOS never starts.
    Gpu gpu;
    FakeDriverTime time;
    AmdFwPsp psp(gpu, time);
    CHECK(psp.init(ip(12, 0, 1), false) == PspStatus::Ok);
    FakeAmdFwPsp fake(gpu, psp.regs(), false);
    fake.sos_never_starts = true;
    Images images;
    CHECK(psp.run_bootloader(images.container()) == PspStatus::Timeout && fake.stages.size() == 2);
  }
  {
    // Allocation failures leave nothing behind.
    for (int fail = 0; fail < 4; ++fail) {
      Gpu gpu;
      FakeDriverTime time;
      AmdFwPsp psp(gpu, time);
      gpu.fail_allocations_after = fail;
      CHECK(psp.init(ip(11, 0, 0), false) == PspStatus::NoMemory);
      CHECK(gpu.live_buffers() == 0);
      CHECK(psp.ring_create() == PspStatus::NoRing);
    }
    Gpu gpu;
    FakeDriverTime time;
    AmdFwPsp psp(gpu, time);
    CHECK(psp.init(ip(99, 0, 0), false) == PspStatus::NotSupported);
    CHECK(psp.run_bootloader(PspContainer{}) == PspStatus::NoRing);
  }
  {
    Gpu gpu;
    FakeDriverTime time;
    {
      AmdFwPsp psp(gpu, time);
      CHECK(psp.init(ip(11, 0, 0), false) == PspStatus::Ok && gpu.live_buffers() == 4);
      CHECK(psp.init(ip(11, 0, 0), false) == PspStatus::Ok && gpu.live_buffers() == 4);   // a second init does not leak
    }
    CHECK(gpu.live_buffers() == 0);
  }
}

void test_ring() {
  Gpu gpu;
  FakeDriverTime time;
  AmdFwPsp psp(gpu, time);
  CHECK(psp.init(ip(11, 0, 0), false) == PspStatus::Ok);
  FakeAmdFwPsp fake(gpu, psp.regs(), false);
  CHECK(psp.submit(PspCommand::LoadIpFw, ConstByteView()) == PspStatus::NoRing);
  CHECK(psp.ring_create() == PspStatus::Ok && psp.ring_ready());
  CHECK(fake.ring_alive && fake.ring_type == 2 && fake.ring_size == 0x1000 && fake.ring_address == psp.ring_buffer().gpu_address);
  CHECK(fake.ih_sets.empty());   // IH reroute is v3.1 only
  // LOAD_IP_FW body: address low, high, size, type.
  PspResponse response;
  fake.response_fw_address = 0x123400000ull;
  CHECK(psp.load_ip_fw(0x0000ABCD12345000ull, 0x8000, 18, &response) == PspStatus::Ok);
  CHECK(fake.commands.size() == 1);
  const auto& c = fake.commands[0];
  CHECK(c.id == 6 && le32(c.body, 0) == 0x12345000 && le32(c.body, 4) == 0xABCD && le32(c.body, 8) == 0x8000 && le32(c.body, 12) == 18);
  CHECK(response.firmware_address == 0x123400000ull && response.session_id == 0x51 && response.status == 0);
  CHECK(psp.fence_value() == 1 && gpu.hdp_flushes >= 1);
  CHECK(psp.load_ip_fw(0x1000, 0, 18) == PspStatus::BadArgument);
  CHECK(psp.load_ip_fw(0x1000, 0x10, kNoFwType) == PspStatus::BadArgument);
  // 70 commands: the frame slot wraps after 64.
  for (int i = 0; i < 70; ++i) CHECK(psp.autoload_rlc() == PspStatus::Ok);
  CHECK(fake.commands.size() == 71);
  CHECK(fake.commands[63].frame_slot == 63 && fake.commands[64].frame_slot == 0 && fake.commands[70].frame_slot == 6);
  CHECK(fake.commands[70].id == 0x21);
  CHECK(gpu.mmio.writes_to(psp.regs()[PspReg::C2p67]).back() == (71 * 16) % 1024);
  // A non-zero response status.
  fake.response_status = 0xFFFF0002u;
  CHECK(psp.load_ip_fw(0x1000, 0x10, 67, &response) == PspStatus::CommandFailed && response.status == 0xFFFF0002u);
  fake.response_status = 0;
  // A body too large for the command buffer.
  std::vector<uint8_t> body(kPspResponseOffset - kPspCommandBodyOffset + 1);
  CHECK(psp.submit(PspCommand::InvokeCmd, ConstByteView(body.data(), body.size())) == PspStatus::BadArgument);
  // The fence never comes: 20 000 polls with a 150 us sleep.
  fake.drop_fences = true;
  const uint64_t before = time.total_delay_us();
  CHECK(psp.autoload_rlc() == PspStatus::Timeout);
  CHECK(time.total_delay_us() - before == uint64_t{kPspFencePolls} * kPspFenceIntervalUs);
  fake.drop_fences = false;
  // Destroy.
  CHECK(psp.ring_destroy() == PspStatus::Ok && !psp.ring_ready() && !fake.ring_alive && fake.ring_destroys == 1);
  CHECK(gpu.mmio.writes_to(psp.regs()[PspReg::C2p64]).back() == 0x30000);
  CHECK(psp.autoload_rlc() == PspStatus::NoRing);
  // A ring create that the sOS rejects (status in bits 15:0).
  fake.ring_status = 0x12;
  CHECK(psp.ring_create() == PspStatus::RingRejected && !psp.ring_ready());
  CHECK(gpu.mmio.violations().empty());
}

void test_ring_v31_reroute() {
  Gpu gpu;
  FakeDriverTime time;
  AmdFwPsp psp(gpu, time);
  CHECK(psp.init(ip(9, 0, 0), false) == PspStatus::Ok);
  FakeAmdFwPsp fake(gpu, psp.regs(), false);
  CHECK(psp.ring_create() == PspStatus::Ok);
  CHECK(fake.ih_sets.size() == 2);
  if (fake.ih_sets.size() == 2) {
    CHECK(fake.ih_sets[0].first == 3 && fake.ih_sets[0].second == 0x0015244B);
    CHECK(fake.ih_sets[1].first == 4 && fake.ih_sets[1].second == 0x0011216B);
  }
  // The reroute ran before the ring create, and each waited 20 ms.
  const auto writes = gpu.mmio.writes_to(psp.regs()[PspReg::C2p64]);
  CHECK(writes.size() == 3 && writes[0] == 0x80000 && writes[1] == 0x80000 && writes[2] == 0x20000);
  CHECK(time.total_delay_us() >= 3 * 20000);
  // Field check of the documented values: CREDIT_RETURN_ADDR 16:0, CLIENT_TYPE 19:18, RING_ID 21:20.
  CHECK((kIhRerouteVmcValue & 0x1FFFF) == 0x1244B && ((kIhRerouteVmcValue >> 18) & 3) == 1 && ((kIhRerouteVmcValue >> 20) & 3) == 1);
  CHECK((kIhRerouteUmcValue & 0x1FFFF) == 0x1216B && ((kIhRerouteUmcValue >> 18) & 3) == 0 && ((kIhRerouteUmcValue >> 20) & 3) == 1);
  CHECK(psp.program_register(1, 2) == PspStatus::NotSupported);   // bare metal
}

void test_tmr_and_toc() {
  Gpu gpu;
  FakeDriverTime time;
  AmdFwPsp psp(gpu, time);
  CHECK(psp.init(ip(13, 0, 0), false) == PspStatus::Ok);
  FakeAmdFwPsp fake(gpu, psp.regs(), false);
  CHECK(psp.ring_create() == PspStatus::Ok);
  std::vector<uint8_t> toc(0x180, 0x7C);
  fake.response_tmr_size = 0x600000;
  uint32_t tmr_size = 0;
  CHECK(psp.load_toc(ConstByteView(toc.data(), toc.size()), &tmr_size) == PspStatus::Ok && tmr_size == 0x600000);
  const auto& load = fake.commands.back();
  CHECK(load.id == 0x20 && le32(load.body, 0) == static_cast<uint32_t>(psp.private_buffer().gpu_address) && le32(load.body, 8) == 0x180);
  CHECK(psp.private_buffer().cpu[0x17F] == 0x7C && psp.private_buffer().cpu[0x180] == 0);
  GpuBuffer tmr;
  CHECK(gpu.allocate(0x600000, 1u << 20, Placement::VramOrGtt, &tmr));
  CHECK(psp.setup_tmr(tmr, 0x600000, false) == PspStatus::Ok);
  const auto& setup = fake.commands.back();
  CHECK(setup.id == 5 && le32(setup.body, 0) == static_cast<uint32_t>(tmr.gpu_address) && le32(setup.body, 4) == tmr.gpu_address >> 32);
  CHECK(le32(setup.body, 8) == 0x600000 && le32(setup.body, 12) == kTmrFlagVirtPhyAddr);
  CHECK(le32(setup.body, 16) == static_cast<uint32_t>(tmr.vram_physical) && le32(setup.body, 20) == tmr.vram_physical >> 32);
  CHECK(psp.setup_tmr(GpuBuffer{}, 0, true) == PspStatus::Ok);
  const auto& boot = fake.commands.back();
  CHECK(le32(boot.body, 0) == 0 && le32(boot.body, 4) == 0 && le32(boot.body, 8) == 0 && le32(boot.body, 12) == 2 && le32(boot.body, 16) == 0);
  CHECK(psp.setup_tmr(GpuBuffer{}, 0x1000, false) == PspStatus::BadArgument);
  CHECK(psp.destroy_tmr() == PspStatus::Ok && fake.commands.back().id == 7);
  CHECK(psp.load_toc(ConstByteView(), &tmr_size) == PspStatus::BadImage);
  gpu.release(tmr);
}

void test_sriov() {
  Gpu gpu;
  FakeDriverTime time;
  AmdFwPsp psp(gpu, time);
  CHECK(psp.init(ip(13, 0, 2), true, true) == PspStatus::Ok);
  CHECK(gpu.allocations[0].placement == Placement::Vram);
  CHECK(psp.regs().has(PspReg::C2p101));
  FakeAmdFwPsp fake(gpu, psp.regs(), true);
  CHECK(psp.ring_create() == PspStatus::Ok);
  const auto writes = gpu.mmio.writes_to(psp.regs()[PspReg::C2p101]);
  CHECK(writes.size() == 2 && writes[0] == 0xC0000 && writes[1] == 0x20000);   // stop first, then INIT_GPCOM_RING
  CHECK(fake.ring_address == psp.ring_buffer().gpu_address);
  CHECK(psp.autoload_rlc() == PspStatus::Ok && fake.commands.size() == 1);
  CHECK(gpu.mmio.writes_to(psp.regs()[PspReg::C2p102]).back() == 16);
  CHECK(gpu.mmio.writes_to(psp.regs()[PspReg::C2p101]).back() == 0x90000);
  GpuBuffer vmr;
  CHECK(gpu.allocate(0x400000, 1u << 20, Placement::Vram, &vmr));
  CHECK(psp.setup_tmr(vmr, 0x400000, false) == PspStatus::Ok);
  CHECK(fake.commands.back().id == 9 && le32(fake.commands.back().body, 12) == (kTmrFlagSriov | kTmrFlagVirtPhyAddr));
  CHECK(psp.destroy_tmr() == PspStatus::Ok && fake.commands.back().id == 0xA);
  gpu.mmio.clear_log();
  CHECK(psp.program_register(3, 0x0015244B) == PspStatus::Ok);
  CHECK(gpu.mmio.wrote_exactly({{psp.regs()[PspReg::C2p101], 0x80000}, {psp.regs()[PspReg::C2p102], 3}, {psp.regs()[PspReg::C2p103], 0x0015244B}}));
  CHECK(psp.ring_destroy() == PspStatus::Ok && gpu.mmio.writes_to(psp.regs()[PspReg::C2p101]).back() == 0xC0000);
  CHECK(psp.ih_reroute() == PspStatus::NotSupported);
  gpu.release(vmr);
}

void test_threads() {
  Gpu gpu;
  FakeDriverTime time;
  AmdFwPsp psp(gpu, time);
  CHECK(psp.init(ip(11, 0, 0), false) == PspStatus::Ok);
  FakeAmdFwPsp fake(gpu, psp.regs(), false);
  CHECK(psp.ring_create() == PspStatus::Ok);
  std::atomic<int> failures{0};
  std::vector<std::thread> threads;
  for (uint32_t t = 0; t < 4; ++t) {
    threads.emplace_back([&, t] {
      for (uint32_t i = 0; i < 100; ++i) {
        if (psp.load_ip_fw(0x100000 * (t + 1) + i * 0x1000, 0x100, 10 + t) != PspStatus::Ok) ++failures;
      }
    });
  }
  for (auto& t : threads) t.join();
  CHECK(failures.load() == 0 && fake.commands.size() == 400 && psp.fence_value() == 400);
  // Every command reached the PSP with its own body intact.
  uint32_t per_type[4] = {};
  for (const auto& c : fake.commands) {
    const uint32_t type = le32(c.body, 12);
    if (type >= 10 && type < 14) {
      ++per_type[type - 10];
      CHECK((le32(c.body, 0) & 0xFFF00000u) == 0x100000u * (type - 9));
    }
  }
  CHECK(per_type[0] == 100 && per_type[1] == 100 && per_type[2] == 100 && per_type[3] == 100);
}

}  // namespace

int main() {
  test_registers();
  test_bootloader_v11();
  test_bootloader_v13_and_v31();
  test_bootloader_failures();
  test_ring();
  test_ring_v31_reroute();
  test_tmr_and_toc();
  test_sriov();
  test_threads();
  if (g_failed) {
    printf("AmdFwPspTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdFwPspTest: all passed\n");
  return 0;
}
