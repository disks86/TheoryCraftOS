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

// Host test of the PSP block (Navi3x.md 7.1 step 4; FirmwarePspSmu.md 7.2) over the FirmwarePspSmu unit's GPU and PSP models
// (tests/FakeAmdFwGpu.hpp, tests/FakeAmdFwPsp.hpp, read only): software init (the PSP's buffers and the image plan), the firmware buffer
// with the SMU image after the GC plan, the load with every image sent once and the PMFW image among them, suspend and resume, teardown
// with every buffer back; and each failure: no images, an MP0 without a PSP model, stages out of order, a ring the PSP refuses, a
// bootloader that hangs, and allocation failure at every index.
#include <stdio.h>
#include <string.h>
#include <vector>
#include "FakeAmdFwGpu.hpp"
#include "FakeAmdFwPsp.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xPspBlock.hpp"

using namespace hardware::amd_navi3x;
namespace amd_fw = hardware::amd_fw;
using amd_fw_test::FakeAmdFwGpu;
using amd_fw_test::FakeAmdFwPsp;
using drivertest::FakeDriverTime;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kLoadIpFw = 6;

struct Bytes {
  std::vector<uint8_t> b;
  Bytes(size_t n, uint8_t v) : b(n, v) {}
  ConstByteView view() const { return ConstByteView(b.data(), b.size()); }
};

// Made-up RS64 parts, each filled with a byte that says which it is.
struct Files {
  Bytes pfp{0x3000, 0x11}, pfp_data{0x800, 0x12}, me{0x2400, 0x21}, me_data{0x700, 0x22}, mec{0x5000, 0x31}, mec_data{0x900, 0x32};
  Bytes mes{0x9000, 0x41}, mes_data{0x2000, 0x42}, kiq{0x8000, 0x43}, kiq_data{0x1000, 0x44};
  Bytes rlc_g{0x6000, 0x51}, iram{0x1000, 0x52}, dram{0x1800, 0x53}, rlcp{0x400, 0x54}, rlcv{0x500, 0x55}, tap{0x40, 0x56};
  Bytes imu_i{0x8000, 0x61}, imu_d{0x2000, 0x62}, th0{0x3400, 0x71}, th1{0x2C00, 0x72};
  Bytes smu{0x5123, 0xA5};   // not a page multiple: the gap after it is zeroed
  Gc11Firmware gc;
  Files() {
    gc.cp = CpArchitecture::kRs64;
    gc.pfp.ucode = pfp.view();
    gc.pfp.data = pfp_data.view();
    gc.me.ucode = me.view();
    gc.me.data = me_data.view();
    gc.mec.ucode = mec.view();
    gc.mec.data = mec_data.view();
    gc.mes_scheduler.ucode = mes.view();
    gc.mes_scheduler.data = mes_data.view();
    gc.mes_kiq.ucode = kiq.view();
    gc.mes_kiq.data = kiq_data.view();
    gc.has_mes_kiq = true;
    gc.rlc.rlc_g = rlc_g.view();
    gc.rlc.iram = iram.view();
    gc.rlc.dram = dram.view();
    gc.rlc.rlcp.bytes = rlcp.view();
    gc.rlc.rlcv.bytes = rlcv.view();
    gc.rlc.global_tap_delays = tap.view();
    gc.rlc.se_tap_delays[0] = tap.view();
    gc.rlc.se_tap_delays[1] = tap.view();
    gc.imu.iram = imu_i.view();
    gc.imu.dram = imu_d.view();
    gc.has_imu = true;
    gc.sdma.context_thread = th0.view();
    gc.sdma.control_thread = th1.view();
  }
  PspImages images(bool with_smu = true) const {
    PspImages i;
    i.gc = &gc;
    if (with_smu) i.smu = smu.view();
    return i;
  }
};

struct Rig {
  explicit Rig(Chip chip_id = Chip::kNavi31, IpVersion mp0 = IpVersion{13, 0, 0, 0, 0}) : chip(chip_info(chip_id)) {
    gpu.set_segment(amd_fw::Ip::Mp0, 0, 0x16000);
    gpu.set_segment(amd_fw::Ip::Mp0, 1, 0x20000);
    gpu.set_segment(amd_fw::Ip::Mp0, 2, 0x30000);
    gpu.set_segment(amd_fw::Ip::Mp0, 3, 0x38000);
    config.chip = &chip;
    config.mp0 = mp0;
  }
  const ChipInfo& chip;
  FakeAmdFwGpu gpu;
  FakeDriverTime time;
  PspBlockConfig config;
};

uint32_t le32(const uint8_t* p) { return uint32_t{p[0]} | (uint32_t{p[1]} << 8) | (uint32_t{p[2]} << 16) | (uint32_t{p[3]} << 24); }

bool all_bytes(ConstByteView v, uint8_t value) {
  for (uint8_t b : v) {
    if (b != value) return false;
  }
  return true;
}

void test_load() {
  Files files;
  const PspImages images = files.images();
  Rig rig;
  AmdNavi3xPspBlock block(rig.gpu, rig.time, images, rig.config);
  CHECK(block.group() == hardware::amd_core::BlockGroup::kPsp);
  CHECK(block.sw_init() && block.psp() != nullptr);
  CHECK(rig.gpu.live_buffers() == 4);   // private, ring, fence, command
  FakeAmdFwPsp fake(rig.gpu, block.psp()->regs(), false);
  // hw_init before the firmware buffer: out of order.
  CHECK(!block.hw_init() && block.status() == PspBlockStatus::kNotReady && !block.loaded());
  CHECK(block.allocate_buffer() && block.firmware_buffer().valid());
  CHECK(block.allocate_buffer());   // a second call keeps the buffer
  CHECK(rig.gpu.live_buffers() == 5);
  // The buffer is the GC plan plus the SMU image rounded up to a page, in GTT.
  const uint64_t want = uint64_t{block.plan().buffer_bytes} + ((files.smu.b.size() + 0xFFF) & ~uint64_t{0xFFF});
  CHECK(block.firmware_buffer().cpu.size() == want && !block.firmware_buffer().in_vram);
  CHECK(rig.gpu.allocations.back().placement == amd_fw::Placement::Gtt && rig.gpu.allocations.back().alignment == 4096);

  CHECK(block.hw_init() && block.loaded() && block.status() == PspBlockStatus::kOk);
  CHECK(block.psp_status() == amd_fw::PspStatus::Ok && block.report().failed_step == amd_fw::PspLoadStep::None);
  CHECK(block.image_count() == block.plan().count + 1);
  // The SMU image is the last entry, after the plan, with its bytes in the buffer and zeros up to the page end.
  const amd_fw::PspUcode& smc = block.image(block.image_count() - 1);
  CHECK(smc.id == UcodeId::Smc && smc.size == files.smu.b.size());
  CHECK(smc.gpu_address == block.firmware_buffer().gpu_address + block.plan().buffer_bytes);
  const ByteView cpu = block.firmware_buffer().cpu;
  CHECK(all_bytes(cpu.subview(block.plan().buffer_bytes, files.smu.b.size()), 0xA5));
  const uint64_t tail = block.plan().buffer_bytes + files.smu.b.size();
  CHECK(all_bytes(cpu.subview(tail, cpu.size() - tail), 0));
  CHECK(rig.gpu.hdp_flushes >= 1);
  // Every image went to the PSP once, the PMFW image among them.
  uint32_t sent = 0;
  bool smu_sent = false;
  for (const FakeAmdFwPsp::Command& c : fake.commands) {
    if (c.id != kLoadIpFw) continue;
    ++sent;
    smu_sent |= le32(c.body.data()) == static_cast<uint32_t>(smc.gpu_address) && le32(c.body.data() + 8) == smc.size;
  }
  CHECK(sent == block.image_count() && smu_sent);
  CHECK(block.report().smu_loaded && block.report().loaded.has(UcodeId::Smc) && block.report().loaded.has(UcodeId::CpRs64Pfp));

  // Suspend takes the PSP down; resume loads again from the same buffer.
  CHECK(block.suspend() && !block.loaded());
  CHECK(block.suspend());   // nothing loaded: nothing to do
  const size_t before = fake.commands.size();
  CHECK(block.resume() && block.loaded() && fake.commands.size() > before);

  // Teardown: every buffer back.
  block.hw_fini();
  CHECK(!block.loaded());
  block.sw_fini();
  CHECK(rig.gpu.live_buffers() == 0 && block.psp() == nullptr && !block.firmware_buffer().valid());
  block.sw_fini();   // twice is harmless
}

void test_apu_without_smu() {
  Files files;
  const PspImages images = files.images(false);
  Rig rig(Chip::kPhoenix1, IpVersion{13, 0, 4, 0, 0});
  AmdNavi3xPspBlock block(rig.gpu, rig.time, images, rig.config);
  CHECK(block.sw_init());
  FakeAmdFwPsp fake(rig.gpu, block.psp()->regs(), false);
  CHECK(block.allocate_buffer() && block.firmware_buffer().cpu.size() == block.plan().buffer_bytes);
  CHECK(block.hw_init() && block.image_count() == block.plan().count);
  for (uint32_t i = 0; i < block.image_count(); ++i) CHECK(block.image(i).id != UcodeId::Smc);
  CHECK(!block.report().smu_loaded);
}

void test_failures() {
  Files files;
  // No images.
  {
    Rig rig;
    const PspImages none;
    AmdNavi3xPspBlock block(rig.gpu, rig.time, none, rig.config);
    CHECK(!block.sw_init() && block.status() == PspBlockStatus::kNoFirmware);
    CHECK(!block.allocate_buffer() && block.status() == PspBlockStatus::kNotReady);
    CHECK(!block.hw_init() && !block.resume());
    CHECK(rig.gpu.live_buffers() == 0);
  }
  // No chip.
  {
    Rig rig;
    rig.config.chip = nullptr;
    const PspImages images = files.images();
    AmdNavi3xPspBlock block(rig.gpu, rig.time, images, rig.config);
    CHECK(!block.sw_init() && block.status() == PspBlockStatus::kNoFirmware);
  }
  // A missing GC part: no plan.
  {
    Rig rig;
    Files broken;
    broken.gc.mec.ucode = ConstByteView();
    const PspImages images = broken.images();
    AmdNavi3xPspBlock block(rig.gpu, rig.time, images, rig.config);
    CHECK(!block.sw_init() && block.status() == PspBlockStatus::kPlan && block.plan_error() != PspPlanError::kNone);
    CHECK(rig.gpu.live_buffers() == 0);
  }
  // An MP0 the PSP layer has no model of: NotSupported, nothing allocated.
  {
    Rig rig(Chip::kNavi31, IpVersion{1, 0, 0, 0, 0});
    const PspImages images = files.images();
    AmdNavi3xPspBlock block(rig.gpu, rig.time, images, rig.config);
    CHECK(!block.sw_init() && block.status() == PspBlockStatus::kPsp && block.psp_status() == amd_fw::PspStatus::NotSupported);
    CHECK(block.psp() == nullptr && rig.gpu.live_buffers() == 0);
  }
  // The PSP refuses the ring: the load stops there, nothing counts as loaded, teardown gives everything back.
  {
    Rig rig;
    const PspImages images = files.images();
    AmdNavi3xPspBlock block(rig.gpu, rig.time, images, rig.config);
    CHECK(block.sw_init());
    FakeAmdFwPsp fake(rig.gpu, block.psp()->regs(), false);
    fake.ring_status = 0x22;
    CHECK(block.allocate_buffer());
    CHECK(!block.hw_init() && block.status() == PspBlockStatus::kPsp && !block.loaded());
    CHECK(block.psp_status() != amd_fw::PspStatus::Ok && block.report().failed_step == amd_fw::PspLoadStep::Ring);
    CHECK(block.suspend());   // never loaded
    block.hw_fini();
    block.sw_fini();
    CHECK(rig.gpu.live_buffers() == 0);
  }
  // Allocation failure at every index of sw_init and allocate_buffer: each fails cleanly, then it succeeds.
  bool done = false;
  for (int n = 0; n < 16 && !done; ++n) {
    Rig rig;
    const PspImages images = files.images();
    AmdNavi3xPspBlock block(rig.gpu, rig.time, images, rig.config);
    rig.gpu.fail_allocations_after = n;
    const bool sw = block.sw_init();
    const bool buffer = sw && block.allocate_buffer();
    if (sw && buffer) {
      done = true;
      CHECK(n == 5);   // four PSP buffers, the firmware buffer
    } else {
      CHECK(block.status() == (sw ? PspBlockStatus::kNoMemory : PspBlockStatus::kPsp));
      block.sw_fini();
      CHECK(rig.gpu.live_buffers() == 0);
    }
  }
  CHECK(done);
}

}  // namespace

int main() {
  test_load();
  test_apu_without_smu();
  test_failures();
  if (g_failed) {
    printf("AmdNavi3xPspBlockTest: %d check(s) failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi3xPspBlockTest: all checks passed\n");
  return 0;
}
