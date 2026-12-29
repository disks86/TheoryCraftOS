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

// Host test of the GC 11 PSP image list (C10; Navi3x.md 7.1 step 4, 8.1, 8.2; FirmwarePspSmu.md 7.2 step 10, 8.6.1): which file parts become
// which microcode ID for RS64 and F32 parts, the 4 KiB placement in the firmware buffer, the copy into it, the missing-image and bad
// jump-table refusals, the loader options per chip, and an end-to-end load through amd_fw::AmdFwPspLoader with the FirmwarePspSmu unit's
// PSP model (tests/FakeAmdFwPsp.hpp, read only): the LOAD_IP_FW commands in microcode-ID order with the firmware types of the common map,
// each body pointing at the image's copy in the firmware buffer, and AUTOLOAD_RLC right after RLC_G.
#include <stdio.h>
#include <string.h>
#include <vector>
#include "FakeAmdFwGpu.hpp"
#include "FakeAmdFwPsp.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xPspLoad.hpp"

using namespace hardware::amd_navi3x;
namespace amd_fw = hardware::amd_fw;
using amd_fw_test::FakeAmdFwGpu;
using amd_fw_test::FakeAmdFwPsp;
using drivertest::FakeDriverTime;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

// Bytes that say which part they are.
struct Bytes {
  std::vector<uint8_t> b;
  Bytes(size_t n, uint8_t v) : b(n, v) {}
  ConstByteView view() const { return ConstByteView(b.data(), b.size()); }
};

struct Files {
  Bytes pfp{0x3000, 0x11}, pfp_data{0x800, 0x12}, me{0x2400, 0x21}, me_data{0x700, 0x22}, mec{0x5000, 0x31}, mec_data{0x900, 0x32};
  Bytes mes{0x9000, 0x41}, mes_data{0x2000, 0x42}, kiq{0x8000, 0x43}, kiq_data{0x1000, 0x44};
  Bytes rlc_g{0x6000, 0x51}, iram{0x1000, 0x52}, dram{0x1800, 0x53}, rlcp{0x400, 0x54}, rlcv{0x500, 0x55}, tap{0x40, 0x56};
  Bytes imu_i{0x8000, 0x61}, imu_d{0x2000, 0x62}, th0{0x3400, 0x71}, th1{0x2C00, 0x72};
  Bytes f32{0x4000, 0x81};   // an F32 payload: code, then a 0x100-dword jump table at dword 0xF00
  Gc11Firmware rs64() const {
    Gc11Firmware f;
    f.cp = CpArchitecture::kRs64;
    f.pfp.ucode = pfp.view();
    f.pfp.data = pfp_data.view();
    f.me.ucode = me.view();
    f.me.data = me_data.view();
    f.mec.ucode = mec.view();
    f.mec.data = mec_data.view();
    f.mes_scheduler.ucode = mes.view();
    f.mes_scheduler.data = mes_data.view();
    f.mes_kiq.ucode = kiq.view();
    f.mes_kiq.data = kiq_data.view();
    f.has_mes_kiq = true;
    f.rlc.rlc_g = rlc_g.view();
    f.rlc.iram = iram.view();
    f.rlc.dram = dram.view();
    f.rlc.rlcp.bytes = rlcp.view();
    f.rlc.rlcv.bytes = rlcv.view();
    f.rlc.global_tap_delays = tap.view();
    f.rlc.se_tap_delays[0] = tap.view();
    f.rlc.se_tap_delays[1] = tap.view();
    f.imu.iram = imu_i.view();
    f.imu.dram = imu_d.view();
    f.has_imu = true;
    f.sdma.context_thread = th0.view();
    f.sdma.control_thread = th1.view();
    return f;
  }
  Gc11Firmware f32_parts() const {
    Gc11Firmware f = rs64();
    f.cp = CpArchitecture::kF32;
    for (amd_fw::GfxV1* g : {&f.pfp_f32, &f.me_f32, &f.mec_f32}) {
      g->payload = f32.view();
      g->jt_offset = 0xF00;
      g->jt_size = 0x100;
      g->jump_table = f32.view().subview(0xF00 * 4, 0x400);
    }
    return f;
  }
};

uint32_t le32(const uint8_t* p) { return uint32_t{p[0]} | (uint32_t{p[1]} << 8) | (uint32_t{p[2]} << 16) | (uint32_t{p[3]} << 24); }

std::vector<UcodeId> ids_of(const PspPlan& plan) {
  std::vector<UcodeId> out;
  for (uint32_t i = 0; i < plan.count; ++i) out.push_back(plan.images[i].id);
  return out;
}

void test_rs64_plan() {
  Files files;
  PspPlan plan;
  CHECK(plan_psp_images(files.rs64(), chip_info(Chip::kNavi31), &plan) == PspPlanError::kNone);
  const std::vector<UcodeId> want = {
      UcodeId::CpRs64Pfp, UcodeId::CpRs64PfpP0Stack, UcodeId::CpRs64PfpP1Stack, UcodeId::CpRs64Me, UcodeId::CpRs64MeP0Stack,
      UcodeId::CpRs64MeP1Stack, UcodeId::CpRs64Mec, UcodeId::CpRs64MecP0Stack, UcodeId::CpRs64MecP1Stack, UcodeId::CpRs64MecP2Stack,
      UcodeId::CpRs64MecP3Stack, UcodeId::CpMes, UcodeId::CpMesData, UcodeId::CpMes1, UcodeId::CpMes1Data, UcodeId::RlcG,
      UcodeId::RlcIram, UcodeId::RlcDram, UcodeId::RlcP, UcodeId::RlcV, UcodeId::GlobalTapDelays, UcodeId::Se0TapDelays,
      UcodeId::Se1TapDelays, UcodeId::ImuI, UcodeId::ImuD, UcodeId::SdmaUcodeTh0, UcodeId::SdmaUcodeTh1};
  CHECK(ids_of(plan) == want);
  // The data images are the same bytes in every stack; each part 4 KiB aligned and packed in order.
  CHECK(plan.find(UcodeId::CpRs64MecP3Stack)->bytes.data() == files.mec_data.b.data());
  CHECK(plan.find(UcodeId::Se2TapDelays) == nullptr);
  uint32_t end = 0;
  for (uint32_t i = 0; i < plan.count; ++i) {
    CHECK(plan.placement[i].offset % 4096 == 0 && plan.placement[i].offset >= end && plan.placement[i].bytes == plan.images[i].bytes.size());
    end = plan.placement[i].offset + plan.placement[i].bytes;
  }
  CHECK(plan.buffer_bytes == ((end + 4095u) & ~4095u));

  // The copy into the buffer: each image at its place, the gaps zero.
  std::vector<uint8_t> buffer(plan.buffer_bytes, 0xEE);
  std::vector<amd_fw::PspUcode> list(plan.count);
  CHECK(fill_psp_buffer(plan, ByteView(buffer.data(), buffer.size()), 0x8000000000ull,
                        ArrayView<amd_fw::PspUcode>(list.data(), list.size())) == PspPlanError::kNone);
  for (uint32_t i = 0; i < plan.count; ++i) {
    CHECK(list[i].id == plan.images[i].id && list[i].gpu_address == 0x8000000000ull + plan.placement[i].offset &&
          list[i].size == plan.images[i].bytes.size());
    CHECK(memcmp(buffer.data() + plan.placement[i].offset, plan.images[i].bytes.data(), plan.images[i].bytes.size()) == 0);
  }
  const amd_fw::FirmwareBufferLayout::Placement& rlcp = plan.placement[18];
  CHECK(buffer[rlcp.offset + rlcp.bytes] == 0 && buffer[plan.buffer_bytes - 1] == 0);   // the tail of a page is zero-filled

  // Too small: the buffer, the list, or a GPU address that wraps.
  CHECK(fill_psp_buffer(plan, ByteView(buffer.data(), buffer.size() - 1), 0, ArrayView<amd_fw::PspUcode>(list.data(), list.size())) ==
        PspPlanError::kBufferTooSmall);
  CHECK(fill_psp_buffer(plan, ByteView(buffer.data(), buffer.size()), 0, ArrayView<amd_fw::PspUcode>(list.data(), list.size() - 1)) ==
        PspPlanError::kBufferTooSmall);
  CHECK(fill_psp_buffer(plan, ByteView(buffer.data(), buffer.size()), ~uint64_t{0} - 0x1000,
                        ArrayView<amd_fw::PspUcode>(list.data(), list.size())) == PspPlanError::kLayout);

  // Without the KIQ file the MES1 parts are left out.
  Gc11Firmware no_kiq = files.rs64();
  no_kiq.has_mes_kiq = false;
  CHECK(plan_psp_images(no_kiq, chip_info(Chip::kNavi31), &plan) == PspPlanError::kNone && plan.find(UcodeId::CpMes1) == nullptr &&
        plan.find(UcodeId::CpMes1Data) == nullptr && plan.count == want.size() - 2);
}

void test_f32_plan() {
  Files files;
  PspPlan plan;
  CHECK(plan_psp_images(files.f32_parts(), chip_info(Chip::kNavi33), &plan) == PspPlanError::kNone);
  // PFP / ME: the payload without the jump table; MEC: the code before it; the MEC jump table on its own.
  CHECK(plan.images[0].id == UcodeId::CpPfp && plan.images[0].bytes.size() == 0x4000 - 0x400);
  CHECK(plan.images[1].id == UcodeId::CpMe && plan.images[1].bytes.size() == 0x4000 - 0x400);
  CHECK(plan.images[2].id == UcodeId::CpMec1 && plan.images[2].bytes.size() == 0xF00 * 4);
  CHECK(plan.images[3].id == UcodeId::CpMec1Jt && plan.images[3].bytes.data() == files.f32.b.data() + 0x3C00 && plan.images[3].bytes.size() == 0x400);
  CHECK(plan.find(UcodeId::CpRs64Pfp) == nullptr);
  // A jump table larger than the payload, or a MEC jump table offset past it.
  Gc11Firmware bad = files.f32_parts();
  bad.pfp_f32.jt_size = 0x1001;
  CHECK(plan_psp_images(bad, chip_info(Chip::kNavi33), &plan) == PspPlanError::kBadImage);
  bad = files.f32_parts();
  bad.mec_f32.jt_offset = 0x1001;
  CHECK(plan_psp_images(bad, chip_info(Chip::kNavi33), &plan) == PspPlanError::kBadImage);
  bad = files.f32_parts();
  bad.mec_f32.jt_offset = 0;   // no MEC code at all
  CHECK(plan_psp_images(bad, chip_info(Chip::kNavi33), &plan) == PspPlanError::kMissingImage);
}

void test_missing() {
  Files files;
  PspPlan plan;
  struct Case {
    void (*cut)(Gc11Firmware&);
  };
  const Case cases[] = {
      {[](Gc11Firmware& f) { f.pfp.ucode = ConstByteView(); }},       {[](Gc11Firmware& f) { f.me.ucode = ConstByteView(); }},
      {[](Gc11Firmware& f) { f.mec.ucode = ConstByteView(); }},       {[](Gc11Firmware& f) { f.mes_scheduler.ucode = ConstByteView(); }},
      {[](Gc11Firmware& f) { f.mes_kiq.ucode = ConstByteView(); }},   {[](Gc11Firmware& f) { f.rlc.rlc_g = ConstByteView(); }},
      {[](Gc11Firmware& f) { f.sdma.context_thread = ConstByteView(); }}, {[](Gc11Firmware& f) { f.sdma.control_thread = ConstByteView(); }},
      {[](Gc11Firmware& f) { f.imu.dram = ConstByteView(); }},        {[](Gc11Firmware& f) { f.has_imu = false; }},
  };
  for (const Case& c : cases) {
    Gc11Firmware f = files.rs64();
    c.cut(f);
    CHECK(plan_psp_images(f, chip_info(Chip::kNavi32), &plan) == PspPlanError::kMissingImage);
  }
  // An APU loads its IMU from the system firmware: no IMU file is fine there, and no IMU part is planned.
  Gc11Firmware apu = files.rs64();
  apu.has_imu = false;
  CHECK(plan_psp_images(apu, chip_info(Chip::kStrixHalo), &plan) == PspPlanError::kNone && plan.find(UcodeId::ImuI) == nullptr);
  // RLC v2.1 restore lists go in when present.
  Gc11Firmware lists = files.rs64();
  lists.rlc.restore_list_gpm.bytes = files.tap.view();
  CHECK(plan_psp_images(lists, chip_info(Chip::kNavi31), &plan) == PspPlanError::kNone && plan.find(UcodeId::RlcRestoreListGpmMem) != nullptr &&
        plan.find(UcodeId::RlcRestoreListCntl) == nullptr);
}

void test_options() {
  PspLoadContext context;
  context.ras_enabled = false;
  context.display_hardware = true;
  context.memory_training = true;
  amd_fw::PspLoadOptions o = psp_load_options(chip_info(Chip::kNavi31), context);
  CHECK(!o.apu && o.memory_training && o.skip.has(UcodeId::Sdma1) && o.skip.has(UcodeId::Sdma7) && !o.skip.has(UcodeId::Sdma0));
  CHECK(!o.skip.has(UcodeId::ImuI) && !(o.tas & amd_fw::ta_bit(amd_fw::TaImage::Ras)) && (o.tas & amd_fw::ta_bit(amd_fw::TaImage::Dtm)));
  context.has_imu = false;
  context.ras_enabled = true;
  context.display_hardware = false;
  o = psp_load_options(chip_info(Chip::kNavi31), context);
  CHECK(!o.skip.has(UcodeId::ImuI));   // a discrete chip never skips its IMU (the plan refuses the load instead)
  CHECK((o.tas & amd_fw::ta_bit(amd_fw::TaImage::Ras)) && !(o.tas & amd_fw::ta_bit(amd_fw::TaImage::Hdcp)));
  o = psp_load_options(chip_info(Chip::kPhoenix1), context);
  CHECK(o.apu && !o.memory_training && o.skip.has(UcodeId::ImuI) && o.skip.has(UcodeId::ImuD));
}

// The whole PSP load of a Navi 31 (MP0 13.0.0) with this plan, against the FirmwarePspSmu unit's PSP model.
void test_through_loader() {
  constexpr uint32_t kLoadIpFw = 6, kAutoload = 0x21;
  Files files;
  FakeAmdFwGpu gpu;
  gpu.set_segment(amd_fw::Ip::Mp0, 0, 0x16000);
  gpu.set_segment(amd_fw::Ip::Mp0, 1, 0x20000);
  gpu.set_segment(amd_fw::Ip::Mp0, 2, 0x30000);
  gpu.set_segment(amd_fw::Ip::Mp0, 3, 0x38000);
  FakeDriverTime time;
  amd_fw::AmdFwPsp psp(gpu, time);
  const amd_fw::IpVersion mp0 = amd_fw::ip(13, 0, 0);
  CHECK(psp.init(mp0, false) == amd_fw::PspStatus::Ok);
  FakeAmdFwPsp fake(gpu, psp.regs(), false);

  PspPlan plan;
  CHECK(plan_psp_images(files.rs64(), chip_info(Chip::kNavi31), &plan) == PspPlanError::kNone);
  amd_fw::GpuBuffer firmware;
  CHECK(gpu.allocate(plan.buffer_bytes, 4096, amd_fw::Placement::Gtt, &firmware));
  std::vector<amd_fw::PspUcode> list(plan.count);
  CHECK(fill_psp_buffer(plan, firmware.cpu, firmware.gpu_address, ArrayView<amd_fw::PspUcode>(list.data(), list.size())) ==
        PspPlanError::kNone);

  struct Hooks final : amd_fw::IPspLoadHooks {
    amd_fw::PspStatus train_memory() override { return amd_fw::PspStatus::Ok; }
    bool prepare_mp1_for_unload() override { return true; }
    bool ta_started(amd_fw::TaImage, uint32_t, const amd_fw::GpuBuffer&) override { return true; }
  } hooks;
  amd_fw::PspLoadInputs inputs;
  inputs.ucodes = ArrayView<const amd_fw::PspUcode>(list.data(), list.size());
  PspLoadContext context;
  amd_fw::PspLoadOptions options = psp_load_options(chip_info(Chip::kNavi31), context);
  amd_fw::PspLoadReport report;
  amd_fw::AmdFwPspLoader loader(gpu, psp, hooks);
  CHECK(loader.load(mp0, false, inputs, options, &report) == amd_fw::PspStatus::Ok);
  CHECK(report.failed_step == amd_fw::PspLoadStep::None);

  // Every planned image was sent once, in microcode-ID order, with its type and the address and size of its copy.
  std::vector<std::pair<uint32_t, uint32_t>> sent;   // (command id, body word 3 = type)
  std::vector<amd_fw::PspUcode> sorted = list;
  for (size_t i = 0; i < sorted.size(); ++i) {
    for (size_t j = i + 1; j < sorted.size(); ++j) {
      if (static_cast<uint32_t>(sorted[j].id) < static_cast<uint32_t>(sorted[i].id)) std::swap(sorted[i], sorted[j]);
    }
  }
  size_t next = 0;
  bool autoload_after_rlc_g = false;
  for (size_t c = 0; c < fake.commands.size(); ++c) {
    const FakeAmdFwPsp::Command& command = fake.commands[c];
    if (command.id == kAutoload) {
      autoload_after_rlc_g = next > 0 && sorted[next - 1].id == UcodeId::RlcG;
      continue;
    }
    if (command.id != kLoadIpFw) continue;
    CHECK(next < sorted.size());
    if (next >= sorted.size()) break;
    const amd_fw::PspUcode& u = sorted[next++];
    const uint8_t* b = command.body.data();
    const uint32_t lo = le32(b), hi = le32(b + 4), size = le32(b + 8),
                   type = le32(b + 12);
    CHECK(lo == static_cast<uint32_t>(u.gpu_address) && hi == static_cast<uint32_t>(u.gpu_address >> 32) && size == u.size);
    const uint16_t want_type = amd_fw::psp_fw_type(mp0, u.id);
    CHECK(want_type != amd_fw::kNoFwType && type == want_type);
  }
  CHECK(next == sorted.size());
  CHECK(autoload_after_rlc_g == psp.traits().rlc_autoload);
  CHECK(report.loaded.has(UcodeId::CpRs64Pfp) && report.loaded.has(UcodeId::SdmaUcodeTh1) && report.loaded.has(UcodeId::ImuD));
  gpu.release(firmware);
}

}  // namespace

int main() {
  test_rs64_plan();
  test_f32_plan();
  test_missing();
  test_options();
  test_through_loader();
  if (g_failed) {
    printf("AmdNavi3xPspLoadTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi3xPspLoadTest: all passed\n");
  return 0;
}
