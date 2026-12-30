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

// Host test of the Navi 1x PSP firmware load (Navi1x.md 7.1 step 4 and section 8; FirmwarePspSmu.md 7.2, 8.6.1) against the FirmwarePspSmu
// unit's PSP model (tests/FakeAmdFwPsp.hpp, read only) on the MP0 segment bases of Navi1x.md 5.1:
//   - the loader options per chip (no APU, RAS, XGMI or training; HDCP and DTM with a display);
//   - a Navi 10 (MP0 11.0.0, centralised PMFW): the bootloader stages from `_sos`, the SMC image sent before SETUP_TMR, then every other image
//     by LOAD_IP_FW in microcode-ID order with the firmware type of the common map, each body pointing at its copy in the 4 KiB-aligned GTT
//     firmware buffer (MEC without its jump table, the three RLC lists as their own page-padded images), AUTOLOAD_RLC right after RLC_G, the
//     ASD and the HDCP/DTM TAs; the HDP flushed before the PSP reads;
//   - Navi 14 (11.0.5) with the "wks" names, Cyan Skillfish 2 (11.0.8: no sOS, no SMC, no autoload);
//   - suspend and resume into the same firmware buffer and TMR, the buffer given back by the destructor;
//   - failures: no images, the direct path, the buffer allocation failing, the bootloader hanging, a Navi 12 VF (VRAM buffer, no RLC/SMC,
//     no AUTOLOAD_RLC because the document gives no SR-IOV autoload ID: reported incomplete).
#include <stdio.h>
#include <string.h>
#include <algorithm>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdFwGpu.hpp"
#include "FakeAmdFwPsp.hpp"
#include "FakeAmdNavi1xFirmwareFiles.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xPspLoad.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xRegisters.hpp"

using namespace hardware::amd_navi1x;
using namespace navi1x_fw_test;
namespace amd_fw = hardware::amd_fw;
using amd_fw::UcodeId;
using amd_fw_test::FakeAmdFwGpu;
using amd_fw_test::FakeAmdFwPsp;
using drivertest::FakeDriverTime;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kLoadTa = 1, kLoadAsd = 4, kSetupTmr = 5, kLoadIpFw = 6, kSetupVmr = 9, kAutoload = 0x21;

uint32_t le32(const uint8_t* p) { return uint32_t{p[0]} | (uint32_t{p[1]} << 8) | (uint32_t{p[2]} << 16) | (uint32_t{p[3]} << 24); }

amd_fw::IpVersion mp0_of(Chip chip) {
  const IpVersion v = chip_info(chip).mp;
  return amd_fw::ip(v.major, v.minor, v.revision);
}

// One PSP over a fake GPU with the MP0 bases of 5.1.
struct Rig {
  FakeAmdFwGpu gpu;
  FakeDriverTime time;
  amd_fw::AmdFwPsp psp{gpu, time};
  amd_fw::IpVersion mp0;
  bool ok = false;
  std::unique_ptr<FakeAmdFwPsp> fake;
  Rig(Chip chip, bool sriov = false) : mp0(mp0_of(chip)) {
    for (uint8_t s = 0; s < 4; ++s) gpu.set_segment(amd_fw::Ip::Mp0, s, reg::mp::kSegmentBases[s]);
    ok = psp.init(mp0, sriov) == amd_fw::PspStatus::Ok;
    fake = std::make_unique<FakeAmdFwPsp>(gpu, psp.regs(), sriov);
    fake->response_tmr_size = 0x400000;   // LOAD_TOC's answer: the TMR the TOC needs
  }
};

struct Sent {
  uint32_t command;
  UcodeId id;   // Maximum when not a LOAD_IP_FW
  uint64_t address;
  uint32_t size;
  uint32_t type;
};

// The commands the PSP saw, LOAD_IP_FW resolved back to the image by its address.
std::vector<Sent> sent(const FakeAmdFwPsp& fake, const AmdNavi1xPspLoad& load) {
  std::vector<Sent> out;
  for (const FakeAmdFwPsp::Command& c : fake.commands) {
    Sent s{c.id, UcodeId::Maximum, 0, 0, 0};
    if (c.id == kLoadIpFw) {
      const uint8_t* b = c.body.data();
      s.address = uint64_t{le32(b)} | (uint64_t{le32(b + 4)} << 32);
      s.size = le32(b + 8);
      s.type = le32(b + 12);
      for (uint32_t i = 0; i < load.image_count(); ++i) {
        if (load.image(i).gpu_address == s.address) s.id = load.image(i).id;
      }
    }
    out.push_back(s);
  }
  return out;
}

size_t index_of(const std::vector<Sent>& v, uint32_t command, UcodeId id = UcodeId::Maximum) {
  for (size_t i = 0; i < v.size(); ++i) {
    if (v[i].command == command && (command != kLoadIpFw || v[i].id == id)) return i;
  }
  return SIZE_MAX;
}

void test_options() {
  PspLoadContext context;
  amd_fw::PspLoadOptions o = psp_load_options(chip_info(Chip::kNavi10), context);
  CHECK(!o.apu && !o.ras_enabled && !o.xgmi_hive && !o.memory_training && o.display_hardware && !o.in_reset && !o.resume);
  CHECK(o.tas == (amd_fw::ta_bit(amd_fw::TaImage::Hdcp) | amd_fw::ta_bit(amd_fw::TaImage::Dtm)));
  CHECK(o.sriov_autoload_id == UcodeId::RlcG && o.skip.bits[0] == 0 && o.skip.bits[1] == 0);
  context.in_reset = context.resume = context.runtime_pm_baco = true;
  o = psp_load_options(chip_info(Chip::kNavi14), context);
  CHECK(o.in_reset && o.resume && o.runtime_pm_baco);
  // A chip without display pipes starts no display TA.
  ChipInfo headless = chip_info(Chip::kNavi12);
  headless.display.pipes = 0;
  o = psp_load_options(headless, PspLoadContext{});
  CHECK(!o.display_hardware && o.tas == 0);
  for (PspLoadStatus s : {PspLoadStatus::kOk, PspLoadStatus::kNotPspPath, PspLoadStatus::kNoImages, PspLoadStatus::kLayout,
                          PspLoadStatus::kNoMemory, PspLoadStatus::kLoadFailed, PspLoadStatus::kIncomplete}) {
    CHECK(psp_load_status_name(s) != nullptr && strcmp(psp_load_status_name(s), "unknown") != 0);
  }
}

void test_navi10() {
  drivertest::DmaArena heap(16ull << 20);
  Files files = discrete_files("navi10", "");
  MemoryFirmwareSource source = files.source();
  AmdNavi1xFirmware firmware(heap);
  CHECK(firmware.read(&source, request(Chip::kNavi10, 0x731F)) == FirmwareStatus::kOk);
  Rig rig(Chip::kNavi10);
  CHECK(rig.ok && rig.psp.traits().rlc_autoload && rig.psp.traits().centralised_pmfw);
  const int live_before = rig.gpu.live_buffers();
  const int flushes_before = rig.gpu.hdp_flushes;
  {
    AmdNavi1xPspLoad load(rig.gpu, rig.psp, rig.mp0);
    CHECK(load.load(chip_info(Chip::kNavi10), firmware, PspLoadContext{}) == PspLoadStatus::kOk);
    CHECK(load.report().failed_step == amd_fw::PspLoadStep::None && load.psp_status() == amd_fw::PspStatus::Ok);
    // The address the PSP answered for the VCN image (where VCN's window 0 points, 13), and 0 for an image this load did not carry.
    CHECK(load.report().loaded.has(amd_fw::UcodeId::Vcn));
    CHECK(load.image_address(amd_fw::UcodeId::Vcn) == load.report().tmr_address[static_cast<uint32_t>(amd_fw::UcodeId::Vcn)]);
    CHECK(!load.report().loaded.has(amd_fw::UcodeId::Cap) && load.image_address(amd_fw::UcodeId::Cap) == 0);
    CHECK(rig.gpu.hdp_flushes > flushes_before);

    // The firmware buffer: GTT, 4 KiB aligned, each image at its place with the bytes 8.6.1 copies, the page tails zero.
    const amd_fw::GpuBuffer& buffer = load.firmware_buffer();
    CHECK(buffer.valid() && !buffer.in_vram && buffer.gpu_address % 4096 == 0);
    bool gtt = false;
    for (const FakeAmdFwGpu::Allocation& a : rig.gpu.allocations) gtt |= a.placement == amd_fw::Placement::Gtt && a.alignment == 4096;
    CHECK(gtt);
    const std::vector<UcodeId> order = {UcodeId::Sdma0, UcodeId::Sdma1, UcodeId::CpCe, UcodeId::CpPfp, UcodeId::CpMe, UcodeId::CpMec1,
                                        UcodeId::CpMec2, UcodeId::RlcRestoreListCntl, UcodeId::RlcRestoreListGpmMem,
                                        UcodeId::RlcRestoreListSrmMem, UcodeId::RlcG, UcodeId::Smc, UcodeId::Vcn};
    CHECK(load.image_count() == order.size());
    for (uint32_t i = 0; i < load.image_count() && i < order.size(); ++i) {
      const amd_fw::PspUcode& u = load.image(i);
      CHECK(u.id == order[i] && u.gpu_address % 4096 == 0 && u.gpu_address >= buffer.gpu_address);
      if (i > 0) CHECK(u.gpu_address >= load.image(i - 1).gpu_address + load.image(i - 1).size);
    }
    auto bytes_at = [&](uint32_t i) { return buffer.cpu.data() + (load.image(i).gpu_address - buffer.gpu_address); };
    CHECK(load.image(5).size == 0x3000 - 0x400 && bytes_at(5)[0] == 0x44);   // MEC1: the code before its 1 KiB jump table
    CHECK(load.image(2).size == 0x1000 && bytes_at(2)[0x0FFF] == 0x33);      // CE whole
    CHECK(load.image(7).size == 4096 && bytes_at(7)[0] == 0xC1 && bytes_at(7)[591] == 0xC1 && bytes_at(7)[592] == 0);   // CNTL padded
    CHECK(load.image(8).size == 4096 && bytes_at(8)[1535] == 0xC2 && bytes_at(8)[1536] == 0);
    CHECK(load.image(9).size == 20480 && bytes_at(9)[16479] == 0xC3 && bytes_at(9)[16480] == 0);
    CHECK(load.image(10).size == 25088 && bytes_at(10)[0] == 0xAA);
    CHECK(load.image(11).size == 0x3000 && bytes_at(11)[0] == 0x5C && load.image(12).size == 0x4000);

    // What the PSP saw: the sOS stages, the SMC before SETUP_TMR (centralised PMFW), the rest in order, AUTOLOAD after RLC_G, ASD, TAs.
    CHECK(!rig.fake->stages.empty());
    const std::vector<Sent> s = sent(*rig.fake, load);
    const size_t smc = index_of(s, kLoadIpFw, UcodeId::Smc), tmr = index_of(s, kSetupTmr);
    CHECK(smc != SIZE_MAX && tmr != SIZE_MAX && smc < tmr);
    size_t previous = tmr;
    for (UcodeId id : order) {
      if (id == UcodeId::Smc) continue;
      const size_t at = index_of(s, kLoadIpFw, id);
      CHECK(at != SIZE_MAX && at > previous);
      if (at == SIZE_MAX) break;
      previous = at;
      CHECK(s[at].type == amd_fw::psp_fw_type(rig.mp0, id) && s[at].type != amd_fw::kNoFwType);
      for (uint32_t i = 0; i < load.image_count(); ++i) {
        if (load.image(i).id == id) CHECK(s[at].size == load.image(i).size);   // the PSP reads the page-padded size of a list
      }
    }
    const size_t rlc_g = index_of(s, kLoadIpFw, UcodeId::RlcG), autoload = index_of(s, kAutoload);
    CHECK(rlc_g != SIZE_MAX && autoload == rlc_g + 1);
    for (const Sent& x : s) CHECK(x.command != kLoadIpFw || x.id != UcodeId::Maximum);   // every body points at one of the images
    size_t sent_ids = 0;
    for (const Sent& x : s) sent_ids += x.command == kLoadIpFw;
    CHECK(sent_ids == order.size());
    CHECK(index_of(s, kLoadAsd) != SIZE_MAX && index_of(s, kLoadAsd) > autoload && load.report().asd_loaded);
    CHECK(load.report().smu_loaded && load.report().autoload_started && load.report().tas_failed == 0);
    CHECK((load.report().tas_loaded & ~(amd_fw::ta_bit(amd_fw::TaImage::Hdcp) | amd_fw::ta_bit(amd_fw::TaImage::Dtm))) == 0);
    for (const Sent& x : s) CHECK(x.command != kLoadTa || load.report().tas_loaded != 0);

    // Suspend and resume: the same firmware buffer and TMR, the images sent again.
    const uint64_t address = buffer.gpu_address;
    const size_t allocations = rig.gpu.allocations.size();
    CHECK(load.suspend() == amd_fw::PspStatus::Ok);
    rig.fake->commands.clear();
    PspLoadContext resume;
    resume.resume = true;
    CHECK(load.load(chip_info(Chip::kNavi10), firmware, resume) == PspLoadStatus::kOk);
    CHECK(load.firmware_buffer().gpu_address == address && rig.gpu.allocations.size() == allocations);
    CHECK(index_of(sent(*rig.fake, load), kLoadIpFw, UcodeId::RlcG) != SIZE_MAX);
    CHECK(rig.gpu.live_buffers() > live_before);
  }
  // The destructor gave the firmware buffer back (the loader's TMR and TA buffers with it).
  CHECK(rig.gpu.live_buffers() == live_before);
}

void test_navi14_and_cyan_skillfish2() {
  drivertest::DmaArena heap(16ull << 20);
  {
    Files files = discrete_files("navi14", "_wks");
    MemoryFirmwareSource source = files.source();
    AmdNavi1xFirmware firmware(heap);
    CHECK(firmware.read(&source, request(Chip::kNavi14, 0x7341)) == FirmwareStatus::kOk);
    Rig rig(Chip::kNavi14);
    CHECK(rig.ok);
    AmdNavi1xPspLoad load(rig.gpu, rig.psp, rig.mp0);
    CHECK(load.load(chip_info(Chip::kNavi14), firmware, PspLoadContext{}) == PspLoadStatus::kOk);
    const std::vector<Sent> s = sent(*rig.fake, load);
    CHECK(index_of(s, kLoadIpFw, UcodeId::Smc) < index_of(s, kSetupTmr));
    CHECK(index_of(s, kAutoload) == index_of(s, kLoadIpFw, UcodeId::RlcG) + 1);
  }
  {
    // Cyan Skillfish 2: no sOS, SMC or VCN image; MP0 11.0.8 runs no bootloader stage here and has no PSP autoload.
    Files f;
    f.add("amdgpu/cyan_skillfish2_pfp.bin", cp_file(0x10, 27, 0x1000, 0x300, 0x40, 1));
    f.add("amdgpu/cyan_skillfish2_me.bin", cp_file(0x11, 27, 0x1000, 0x300, 0x40, 2));
    f.add("amdgpu/cyan_skillfish2_ce.bin", cp_file(0x12, 27, 0x1000, 0x300, 0x40, 3));
    f.add("amdgpu/cyan_skillfish2_mec.bin", cp_file(0x13, 27, 0x2000, 0x700, 0x40, 4));
    f.add("amdgpu/cyan_skillfish2_rlc.bin", rlc_file_v20());
    f.add("amdgpu/cyan_skillfish2_sdma.bin", common_file(0x14, 0x800, 5));
    f.add("amdgpu/cyan_skillfish2_sdma1.bin", common_file(0x15, 0x800, 6));
    MemoryFirmwareSource source = f.source();
    AmdNavi1xFirmware firmware(heap);
    CHECK(firmware.read(&source, request(Chip::kCyanSkillfish, 0x13FE)) == FirmwareStatus::kOk);
    Rig rig(Chip::kCyanSkillfish);
    CHECK(rig.ok && !rig.psp.traits().rlc_autoload);
    AmdNavi1xPspLoad load(rig.gpu, rig.psp, rig.mp0);
    CHECK(load.load(chip_info(Chip::kCyanSkillfish), firmware, PspLoadContext{}) == PspLoadStatus::kOk);
    CHECK(rig.fake->stages.empty() && load.image_count() == 7);   // SDMA0/1, CE, PFP, ME, MEC1, RLC_G (v2.0: no lists)
    const std::vector<Sent> s = sent(*rig.fake, load);
    CHECK(index_of(s, kAutoload) == SIZE_MAX && index_of(s, kLoadIpFw, UcodeId::RlcG) != SIZE_MAX);
    CHECK(index_of(s, kLoadIpFw, UcodeId::Smc) == SIZE_MAX);

    // The same firmware read for the direct path (Cyan Skillfish without a discovery table) is refused before the PSP is touched.
    CHECK(firmware.read(&source, request(Chip::kCyanSkillfish, 0x13F9)) == FirmwareStatus::kOk);
    rig.fake->commands.clear();
    CHECK(load.load(chip_info(Chip::kCyanSkillfish), firmware, PspLoadContext{}) == PspLoadStatus::kNotPspPath);
    CHECK(rig.fake->commands.empty());
  }
}

void test_failures() {
  drivertest::DmaArena heap(16ull << 20);
  Files files = discrete_files("navi10", "");
  MemoryFirmwareSource source = files.source();
  AmdNavi1xFirmware firmware(heap);
  CHECK(firmware.read(&source, request(Chip::kNavi10, 0x731F)) == FirmwareStatus::kOk);

  {  // Nothing read: no images to load.
    Rig rig(Chip::kNavi10);
    AmdNavi1xFirmware empty(heap);
    AmdNavi1xPspLoad load(rig.gpu, rig.psp, rig.mp0);
    CHECK(load.load(chip_info(Chip::kNavi10), empty, PspLoadContext{}) == PspLoadStatus::kNoImages && rig.fake->commands.empty());
  }
  {  // The firmware buffer cannot be allocated: nothing sent, nothing kept.
    Rig rig(Chip::kNavi10);
    const int live = rig.gpu.live_buffers();
    AmdNavi1xPspLoad load(rig.gpu, rig.psp, rig.mp0);
    rig.gpu.fail_allocations_after = 0;
    CHECK(load.load(chip_info(Chip::kNavi10), firmware, PspLoadContext{}) == PspLoadStatus::kNoMemory);
    CHECK(rig.fake->commands.empty() && rig.fake->stages.empty() && rig.gpu.live_buffers() == live && !load.firmware_buffer().valid());
    // The next try (memory back) goes through.
    CHECK(load.load(chip_info(Chip::kNavi10), firmware, PspLoadContext{}) == PspLoadStatus::kOk);
  }
  {  // The TMR cannot be allocated (the allocation after the firmware buffer): the load stops at the TMR step.
    Rig rig(Chip::kNavi10);
    AmdNavi1xPspLoad load(rig.gpu, rig.psp, rig.mp0);
    rig.gpu.fail_allocations_after = 1;
    CHECK(load.load(chip_info(Chip::kNavi10), firmware, PspLoadContext{}) == PspLoadStatus::kLoadFailed);
    CHECK(load.psp_status() == amd_fw::PspStatus::NoMemory && load.report().failed_step == amd_fw::PspLoadStep::Tmr);
    CHECK(!rig.fake->ring_alive);   // every failure destroys the KM ring (7.2)
  }
  {  // The bootloader never comes back: the load stops there, before any LOAD_IP_FW.
    Rig rig(Chip::kNavi10);
    rig.fake->bootloader_hangs = true;
    AmdNavi1xPspLoad load(rig.gpu, rig.psp, rig.mp0);
    CHECK(load.load(chip_info(Chip::kNavi10), firmware, PspLoadContext{}) == PspLoadStatus::kLoadFailed);
    CHECK(load.psp_status() == amd_fw::PspStatus::Timeout && load.report().failed_step == amd_fw::PspLoadStep::Bootloader);
    CHECK(index_of(sent(*rig.fake, load), kLoadIpFw, UcodeId::Sdma0) == SIZE_MAX);
  }
  {  // A Navi 12 virtual function: the buffer in VRAM, no RLC or SMC images, SETUP_VMR; no AUTOLOAD_RLC (no documented ID): incomplete.
    Files vf_files = discrete_files("navi12", "");
    MemoryFirmwareSource vf_source = vf_files.source();
    AmdNavi1xFirmware vf(heap);
    CHECK(vf.read(&vf_source, request(Chip::kNavi12, 0x7360, 0xC1, true)) == FirmwareStatus::kOk);
    Rig rig(Chip::kNavi12, true);
    CHECK(rig.ok);
    AmdNavi1xPspLoad load(rig.gpu, rig.psp, rig.mp0);
    PspLoadContext context;
    context.virtual_function = true;
    CHECK(load.load(chip_info(Chip::kNavi12), vf, context) == PspLoadStatus::kIncomplete);
    CHECK(load.firmware_buffer().in_vram && rig.fake->stages.empty());
    for (uint32_t i = 0; i < load.image_count(); ++i) {
      CHECK(load.image(i).id != UcodeId::RlcG && load.image(i).id != UcodeId::Smc && load.image(i).id != UcodeId::RlcRestoreListCntl);
    }
    const std::vector<Sent> s = sent(*rig.fake, load);
    CHECK(index_of(s, kAutoload) == SIZE_MAX && index_of(s, kSetupTmr) == SIZE_MAX);
    // 7.2 step 9: SETUP_VMR is skipped for a VF on MP0 >= 11.0.7 (Navi 12 is 11.0.9).
    CHECK(index_of(s, kSetupVmr) == SIZE_MAX && amd_fw::tmr_setup_skipped(rig.mp0, rig.psp.traits(), true));
    CHECK(index_of(s, kLoadIpFw, UcodeId::Sdma0) != SIZE_MAX && index_of(s, kLoadIpFw, UcodeId::CpMec1) != SIZE_MAX);
  }
}

}  // namespace

int main() {
  test_options();
  test_navi10();
  test_navi14_and_cyan_skillfish2();
  test_failures();
  if (g_failed) {
    printf("AmdNavi1xPspLoadTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi1xPspLoadTest: all passed\n");
  return 0;
}
