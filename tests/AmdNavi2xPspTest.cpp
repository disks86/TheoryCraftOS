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

// Host test of the GC 10.3 PSP firmware path (AmdNavi2xPsp; docs/Hardware/AMD/Navi2x.md 8, FirmwarePspSmu.md 7.2 and 8) on FirmwarePspSmu's
// PSP model (tests/FakeAmdFwPsp.hpp, unchanged) with made-up firmware files built here: the files of each chip's row, the parts of each the
// PSP is given and where they land in the firmware buffer, the load order the PSP receives, the Navi 21 virtual function, the APUs' TOC, and
// the failure paths (missing and malformed files, truncated and bit-flipped RLC and DMCUB headers, allocation failures, a PSP that refuses).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <vector>
#include "FakeAmdFwGpu.hpp"
#include "FakeAmdFwPsp.hpp"
#include "FakeAmdNavi2xPspFiles.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xPsp.hpp"

using namespace hardware::amd_navi2x;
namespace fw = hardware::amd_fw;
using amd_fw_test::FakeAmdFwGpu;
using amd_fw_test::FakeAmdFwPsp;
using drivertest::FakeDriverTime;
using fw::UcodeId;
using namespace navi2xpsp;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

class HeapAllocator final : public allocators::IAllocator {
 public:
  void* allocate(uint64_t size) override {
    ++live;
    return malloc(size ? size : 1);
  }
  void* allocate_aligned(uint64_t size, uint64_t alignment) override {
    ++live;
    const uint64_t rounded = (size + alignment - 1) / alignment * alignment;
    return aligned_alloc(alignment, rounded ? rounded : alignment);
  }
  void deallocate(void* p) override {
    if (p) --live;
    free(p);
  }
  int64_t live = 0;   // allocations not given back
};

IpVersion v(uint8_t major, uint8_t minor, uint8_t revision) { return IpVersion{major, minor, revision, 0, 0}; }

struct Gpu : FakeAmdFwGpu {
  Gpu() { navi2xpsp::set_psp_segments(*this); }
};

const fw::PspUcode* find_ucode(const AmdNavi2xPsp& psp, UcodeId id) {
  for (const fw::PspUcode& u : psp.ucodes()) {
    if (u.id == id) return &u;
  }
  return nullptr;
}
// The bytes of an image in the firmware buffer.
bool staged_equals(AmdNavi2xPsp& psp, UcodeId id, const uint8_t* expected, size_t size) {
  const fw::PspUcode* u = find_ucode(psp, id);
  if (!u || u->size != size) return false;
  const fw::GpuBuffer& b = psp.firmware_buffer();
  const uint64_t offset = u->gpu_address - b.gpu_address;
  if ((u->gpu_address & 0xFFF) != 0 || offset > b.cpu.size() || b.cpu.size() - offset < size) return false;
  return memcmp(b.cpu.data() + offset, expected, size) == 0;
}
bool staged_equals(AmdNavi2xPsp& psp, UcodeId id, const Bytes& expected) { return staged_equals(psp, id, expected.data(), expected.size()); }

std::vector<uint32_t> command_ids(const FakeAmdFwPsp& fake) {
  std::vector<uint32_t> out;
  for (const auto& c : fake.commands) out.push_back(c.id);
  return out;
}
int count_of(const std::vector<uint32_t>& ids, uint32_t id) {
  int n = 0;
  for (uint32_t i : ids) n += i == id;
  return n;
}

// Navi 21 on bare metal: every file of its row, the parts the PSP takes, the load order.
void test_navi21_bare_metal() {
  Gpu gpu;
  FakeDriverTime time;
  HeapAllocator heap;
  Hooks hooks;
  Files files;
  discrete_files(files, "sienna_cichlid");
  auto source = files.source();
  AmdNavi2xPsp psp(source, gpu, time, heap, hooks);
  const ChipInfo& chip = *chip_info(Chip::kNavi21);
  CHECK(psp.init(chip, navi21_request()) == PspFwStatus::kOk);
  CHECK(psp.ready());
  // 4 SDMA instances share the one image; both VCN instances; the RLC v2.2 parts; MEC and MEC2 with their jump tables.
  CHECK_EQ(psp.ucodes().size(), 21);
  const Bytes* pfp = files.find("sienna_cichlid_pfp.bin");
  const Bytes* mec = files.find("sienna_cichlid_mec.bin");
  CHECK(staged_equals(psp, UcodeId::CpPfp, pfp->data() + 256, 0x800));                // CE, PFP, ME: the whole payload
  CHECK(staged_equals(psp, UcodeId::CpMec1, mec->data() + 256, 0x800 - 0x40));        // MEC: the code before the jump table
  CHECK(staged_equals(psp, UcodeId::CpMec1Jt, mec->data() + 256 + 0x800 - 0x40, 0x40));
  CHECK(find_ucode(psp, UcodeId::CpMec2) && find_ucode(psp, UcodeId::CpMec2Jt));
  const RlcParts parts;
  CHECK(staged_equals(psp, UcodeId::RlcG, parts.g));
  CHECK(staged_equals(psp, UcodeId::RlcRestoreListCntl, parts.cntl));
  CHECK(staged_equals(psp, UcodeId::RlcRestoreListGpmMem, parts.gpm));
  CHECK(staged_equals(psp, UcodeId::RlcRestoreListSrmMem, parts.srm));
  CHECK(staged_equals(psp, UcodeId::RlcIram, parts.iram));
  CHECK(staged_equals(psp, UcodeId::RlcDram, parts.dram));
  CHECK(!find_ucode(psp, UcodeId::RlcP) && !find_ucode(psp, UcodeId::GlobalTapDelays));   // v2.2 has neither
  for (UcodeId id : {UcodeId::Sdma0, UcodeId::Sdma1, UcodeId::Sdma2, UcodeId::Sdma3}) CHECK(staged_equals(psp, id, kSdmaPayload));
  CHECK(staged_equals(psp, UcodeId::Vcn, kVcnPayload) && staged_equals(psp, UcodeId::Vcn1, kVcnPayload));
  CHECK(staged_equals(psp, UcodeId::Smc, kSmcPayload));
  CHECK(staged_equals(psp, UcodeId::Dmcub, fill(0x300, 0xD0)));   // inst_const only, no bss_data
  CHECK(!find_ucode(psp, UcodeId::Cap));                           // bare metal: no CAP
  // The buffer: one GTT buffer, flushed through HDP.
  CHECK(psp.firmware_buffer().valid() && !psp.firmware_buffer().in_vram);
  CHECK(gpu.hdp_flushes >= 1);
  // Versions for INFO and the gates of 8.
  CHECK(psp.version(FwFile::kPfp).present && psp.version(FwFile::kPfp).version == 0x62 && psp.version(FwFile::kPfp).feature == 0x20);
  CHECK_EQ(psp.cp_versions().me, 0x40);
  CHECK_EQ(psp.cp_versions().me_feature, 0x21);
  CHECK_EQ(psp.cp_versions().mec, 0x6B);
  CHECK_EQ(psp.version(FwFile::kRlc).feature, 0x2A);
  CHECK_EQ(psp.version(FwFile::kSdma).feature, 0x46);
  CHECK_EQ(psp.version(FwFile::kDmcub).version, 0x01020300);
  CHECK_EQ(psp.version(FwFile::kSos).version, 0x00210000);
  CHECK(!psp.version(FwFile::kToc).present);
  CHECK_EQ(psp.rlc().restore_gpm_version, 0x101);
  // The options of this chip.
  CHECK(psp.options().memory_training && !psp.options().apu);
  CHECK(psp.options().tas & fw::ta_bit(fw::TaImage::Hdcp));
  CHECK(!(psp.options().tas & fw::ta_bit(fw::TaImage::Ras)));   // RAS off
  CHECK(psp.inputs().asd.size() == kAsdImage.size());             // the ASD of the TA container

  FakeAmdFwPsp fake(gpu, psp.psp().regs(), false);
  fake.image_bytes = 0x40;
  int sessions = 0;
  fake.respond = [&](const FakeAmdFwPsp::Command& c, uint8_t* r) {
    if (c.id == kLoadTa || c.id == kLoadAsd) {
      const uint32_t s = 0x100 + sessions++;
      memcpy(r + 4, &s, 4);
    }
  };
  fw::PspLoadReport report;
  CHECK(psp.load(false, false, &report) == PspFwStatus::kOk);
  CHECK(report.failed_step == fw::PspLoadStep::None);
  CHECK_EQ(hooks.trainings, 1);
  CHECK(fake.stages.size() >= 2);   // the bootloader stages of the sOS container
  CHECK(report.smu_loaded && report.autoload_started && report.asd_loaded);
  CHECK(report.loaded.has(UcodeId::CpPfp) && report.loaded.has(UcodeId::RlcG) && report.loaded.has(UcodeId::Sdma0));
  CHECK(!report.loaded.has(UcodeId::Sdma1));      // MP0 11.0.7: one image serves every SDMA instance
  CHECK(!report.loaded.has(UcodeId::CpMec1Jt));   // RLC autoload: no jump tables
  CHECK(report.loaded.has(UcodeId::Dmcub) && report.loaded.has(UcodeId::Vcn1));
  // A LOAD_IP_FW body names the image's place in the firmware buffer.
  const fw::PspUcode* pfp_u = find_ucode(psp, UcodeId::CpPfp);
  bool body_found = false;
  for (const auto& c : fake.commands) {
    if (c.id != kLoadIpFw || c.body.size() < 12) continue;
    const Bytes body(c.body.begin(), c.body.end());
    if (pfp_u && le32(body, 0) == static_cast<uint32_t>(pfp_u->gpu_address) && le32(body, 8) == pfp_u->size) body_found = true;
  }
  CHECK(body_found);
  const auto ids = command_ids(fake);
  CHECK_EQ(count_of(ids, kAutoload), 1);
  CHECK_EQ(count_of(ids, kLoadAsd), 1);
  CHECK(hooks.started.size() == 3);   // HDCP, DTM, RAP (no RAS)
  // Suspend, resume.
  CHECK(psp.suspend() == PspFwStatus::kOk);
  CHECK(psp.load(false, true, &report) == PspFwStatus::kOk);
  CHECK_EQ(hooks.trainings, 2);
  // The PSP's mode-1 reset (the reset path's fallback).
  CHECK(psp.psp_mode1_reset());
  CHECK_EQ(fake.mode1_resets, 1);
  // A second init starts over and gives the old buffer back.
  const int live = gpu.live_buffers();
  CHECK(psp.init(chip, navi21_request()) == PspFwStatus::kOk);
  CHECK_EQ(gpu.live_buffers(), live);
}

// Navi 21 as a virtual function: no sOS, TA or SMU file; CAP; the host's images skipped; AUTOLOAD after MEC2; the buffer in VRAM.
void test_navi21_vf() {
  Gpu gpu;
  FakeDriverTime time;
  HeapAllocator heap;
  Hooks hooks;
  Files files;
  discrete_files(files, "sienna_cichlid");
  files.remove("sienna_cichlid_sos.bin");
  files.remove("sienna_cichlid_ta.bin");
  files.remove("sienna_cichlid_smc.bin");
  files.add("sienna_cichlid_cap.bin", make_file(1, 0, 0x77, {}, kCapPayload));
  auto source = files.source();
  AmdNavi2xPsp psp(source, gpu, time, heap, hooks);
  PspFirmwareRequest request = navi21_request();
  request.virtual_function = true;
  CHECK(psp.init(*chip_info(Chip::kNavi21), request) == PspFwStatus::kOk);
  CHECK(staged_equals(psp, UcodeId::Cap, kCapPayload));
  CHECK(!find_ucode(psp, UcodeId::Smc));
  CHECK(psp.firmware_buffer().in_vram);
  CHECK(psp.options().skip.has(UcodeId::RlcG) && psp.options().skip.has(UcodeId::Smc) &&
        psp.options().skip.has(UcodeId::RlcRestoreListSrmMem));
  CHECK(psp.options().sriov_autoload_id == UcodeId::CpMec2);
  CHECK(psp.inputs().sos == nullptr && psp.inputs().ta == nullptr);
  FakeAmdFwPsp fake(gpu, psp.psp().regs(), true);
  fw::PspLoadReport report;
  CHECK(psp.load(false, false, &report) == PspFwStatus::kOk);
  CHECK(report.loaded.has(UcodeId::Cap) && report.loaded.has(UcodeId::CpMec2));
  CHECK(!report.loaded.has(UcodeId::RlcG) && !report.loaded.has(UcodeId::RlcRestoreListCntl));
  CHECK(report.autoload_started);
  CHECK(fake.stages.empty());   // no bootloader on a VF
  // AUTOLOAD_RLC follows the LOAD_IP_FW of MEC2 (the last LOAD_IP_FW before it).
  const auto ids = command_ids(fake);
  size_t autoload_at = ids.size();
  for (size_t i = 0; i < ids.size(); ++i) {
    if (ids[i] == kAutoload) autoload_at = i;
  }
  CHECK(autoload_at < ids.size() && autoload_at > 0 && ids[autoload_at - 1] == kLoadIpFw);
  // Without the optional CAP file the VF still loads.
  files.remove("sienna_cichlid_cap.bin");
  auto source2 = files.source();
  AmdNavi2xPsp psp2(source2, gpu, time, heap, hooks);
  CHECK(psp2.init(*chip_info(Chip::kNavi21), request) == PspFwStatus::kOk);
  CHECK(!find_ucode(psp2, UcodeId::Cap));
}

// Van Gogh: the TOC file and the ASD file; no SMU image, no TA; LOAD_TOC sizes the TMR.
void test_van_gogh() {
  Gpu gpu;
  FakeDriverTime time;
  HeapAllocator heap;
  Hooks hooks;
  Files files;
  files.add("vangogh_toc.bin", make_file(1, 0, 0x00110000, {}, kTocPayload));
  files.add("vangogh_asd.bin", make_file(1, 0, 0x21, {}, kAsdImage));
  for (const char* image : {"pfp", "me", "ce", "mec", "mec2"}) files.add(std::string("vangogh_") + image + ".bin", make_cp(0x50, 0x20, 0xB1));
  files.add("vangogh_rlc.bin", make_rlc(1));
  files.add("vangogh_sdma.bin", make_file(1, 0, 0x30, {0x10, 0, 0, 0}, kSdmaPayload));
  files.add("vangogh_vcn.bin", make_file(1, 0, 0x1, {}, kVcnPayload));
  files.add("vangogh_dmcub.bin", make_dmcub());
  auto source = files.source();
  AmdNavi2xPsp psp(source, gpu, time, heap, hooks);
  PspFirmwareRequest request;
  request.mp0 = v(11, 5, 0);
  request.gc = v(10, 3, 1);
  request.vcn = v(3, 0, 2);
  request.dcn = v(3, 0, 1);
  request.vcn_instances = 1;
  request.memory_training = true;   // ignored on an APU
  CHECK(psp.init(*chip_info(Chip::kVanGogh), request) == PspFwStatus::kOk);
  CHECK(!psp.options().memory_training && psp.options().apu);
  CHECK(!find_ucode(psp, UcodeId::Smc) && !find_ucode(psp, UcodeId::Sdma1) && !find_ucode(psp, UcodeId::Vcn1));
  CHECK(find_ucode(psp, UcodeId::RlcRestoreListCntl) && !find_ucode(psp, UcodeId::RlcIram));   // RLC v2.1
  CHECK(psp.inputs().sos != nullptr && psp.inputs().sos->image(fw::PspImage::Toc).bytes.size() == kTocPayload.size());
  CHECK(!psp.inputs().sos->image(fw::PspImage::Sos).present());
  CHECK(psp.inputs().asd.size() == kAsdImage.size() && psp.inputs().ta == nullptr);
  FakeAmdFwPsp fake(gpu, psp.psp().regs(), false);
  fake.respond = [&](const FakeAmdFwPsp::Command& c, uint8_t* r) {
    if (c.id == kLoadToc) {
      const uint32_t tmr = 0x300000;
      memcpy(r + 16, &tmr, 4);
    }
  };
  fw::PspLoadReport report;
  CHECK(psp.load(false, false, &report) == PspFwStatus::kOk);
  CHECK(fake.stages.empty());   // no sOS container: no bootloader stage
  const auto ids = command_ids(fake);
  CHECK(!ids.empty() && ids[0] == kLoadToc);
  CHECK_EQ(report.tmr_size, 0x300000);
  CHECK(report.asd_loaded && report.autoload_started);
  CHECK_EQ(hooks.trainings, 0);
}

// Missing files: the required ones stop init with their name and leave nothing allocated; MEC2 is optional.
void test_missing_files() {
  const ChipInfo& chip = *chip_info(Chip::kNavi22);
  PspFirmwareRequest request;
  request.mp0 = v(11, 0, 11);
  request.gc = v(10, 3, 2);
  request.vcn = v(3, 0, 0);
  request.dcn = v(3, 0, 0);
  request.vcn_instances = 2;
  request.vcn_harvest = 0x1;   // instance 0 harvested: only instance 1's image
  for (const char* missing : {"navy_flounder_sos.bin", "navy_flounder_ta.bin", "navy_flounder_smc.bin", "navy_flounder_pfp.bin",
                              "navy_flounder_rlc.bin", "navy_flounder_sdma.bin", "navy_flounder_vcn.bin", "navy_flounder_dmcub.bin"}) {
    Gpu gpu;
    FakeDriverTime time;
    HeapAllocator heap;
    Hooks hooks;
    Files files;
    discrete_files(files, "navy_flounder");
    files.remove(missing);
    auto source = files.source();
    AmdNavi2xPsp psp(source, gpu, time, heap, hooks);
    CHECK(psp.init(chip, request) == PspFwStatus::kMissingFile);
    CHECK(heap.live == 0);   // the files read before the missing one are given back at once
    CHECK(std::string(psp.missing_name().data(), psp.missing_name().size()) == std::string("amdgpu/") + missing);
    CHECK(!psp.ready() && !psp.firmware_buffer().valid());
    fw::PspLoadReport report;
    CHECK(psp.load(false, false, &report) == PspFwStatus::kNotReady);
    CHECK(psp.suspend() == PspFwStatus::kNotReady);
  }
  Gpu gpu;
  FakeDriverTime time;
  HeapAllocator heap;
  Hooks hooks;
  Files files;
  discrete_files(files, "navy_flounder", false);
  auto source = files.source();
  AmdNavi2xPsp psp(source, gpu, time, heap, hooks);
  CHECK(psp.init(chip, request) == PspFwStatus::kOk);
  CHECK(!find_ucode(psp, UcodeId::CpMec2) && find_ucode(psp, UcodeId::CpMec1));
  CHECK(!find_ucode(psp, UcodeId::Vcn) && find_ucode(psp, UcodeId::Vcn1));
  CHECK(find_ucode(psp, UcodeId::Sdma1) && !find_ucode(psp, UcodeId::Sdma2));   // Navi 22: two SDMA instances
  // No display: no DMCUB image is read (and none is needed).
  files.remove("navy_flounder_dmcub.bin");
  auto source2 = files.source();
  AmdNavi2xPsp psp2(source2, gpu, time, heap, hooks);
  PspFirmwareRequest headless = request;
  headless.display = false;
  CHECK(psp2.init(chip, headless) == PspFwStatus::kOk);
  CHECK(!find_ucode(psp2, UcodeId::Dmcub));
  CHECK(!(psp2.options().tas & fw::ta_bit(fw::TaImage::Hdcp)));
  // Every VCN instance harvested: no VCN file is needed.
  files.remove("navy_flounder_vcn.bin");
  auto source3 = files.source();
  AmdNavi2xPsp psp3(source3, gpu, time, heap, hooks);
  headless.vcn_harvest = 0x3;
  CHECK(psp3.init(chip, headless) == PspFwStatus::kOk);
}

// Bad requests and malformed files.
void test_bad_input() {
  const ChipInfo& chip = *chip_info(Chip::kNavi21);
  {
    // Mendocino with a VCN version 8 does not list.
    Gpu gpu;
    FakeDriverTime time;
    HeapAllocator heap;
    Hooks hooks;
    Files files;
    auto source = files.source();
    AmdNavi2xPsp psp(source, gpu, time, heap, hooks);
    PspFirmwareRequest r;
    r.mp0 = v(13, 0, 8);
    r.vcn = v(3, 9, 0);
    r.vcn_instances = 1;
    for (const char* image : {"pfp", "me", "ce", "mec", "rlc"}) {
      files.add(std::string("gc_10_3_7_") + image + ".bin", std::string(image) == "rlc" ? make_rlc(2) : make_cp(1, 1, 1));
    }
    files.add("psp_13_0_8_toc.bin", make_file(1, 0, 1, {}, kTocPayload));
    files.add("psp_13_0_8_ta.bin", make_container(1, {{1, kAsdImage}}));
    files.add("sdma_5_2_7.bin", make_file(1, 0, 1, {0, 0, 0, 0}, kSdmaPayload));
    auto source2 = files.source();
    AmdNavi2xPsp psp2(source2, gpu, time, heap, hooks);
    CHECK(psp2.init(*chip_info(Chip::kMendocino), r) == PspFwStatus::kBadArgument);
    CHECK(psp2.failed_file() == FwFile::kVcn);
    r.vcn_instances = 3;
    CHECK(psp.init(chip, r) == PspFwStatus::kBadArgument);
    // An unknown DCN version.
    r.vcn_instances = 0;
    r.dcn = v(9, 9, 9);
    CHECK(psp2.init(*chip_info(Chip::kMendocino), r) == PspFwStatus::kBadArgument);
    CHECK(psp2.failed_file() == FwFile::kDmcub);
  }
  // Each malformed file stops init with its kind and the parser's reason.
  struct Bad {
    const char* name;
    FwFile file;
  };
  for (const Bad& bad : {Bad{"sienna_cichlid_sos.bin", FwFile::kSos}, Bad{"sienna_cichlid_ta.bin", FwFile::kTa},
                         Bad{"sienna_cichlid_smc.bin", FwFile::kSmc}, Bad{"sienna_cichlid_mec.bin", FwFile::kMec},
                         Bad{"sienna_cichlid_rlc.bin", FwFile::kRlc}, Bad{"sienna_cichlid_sdma.bin", FwFile::kSdma},
                         Bad{"sienna_cichlid_vcn.bin", FwFile::kVcn}, Bad{"sienna_cichlid_dmcub.bin", FwFile::kDmcub}}) {
    Gpu gpu;
    FakeDriverTime time;
    HeapAllocator heap;
    Hooks hooks;
    Files files;
    discrete_files(files, "sienna_cichlid");
    Bytes* f = files.find(bad.name);
    f->pop_back();   // the file size no longer matches size_bytes
    auto source = files.source();
    AmdNavi2xPsp psp(source, gpu, time, heap, hooks);
    CHECK(psp.init(chip, navi21_request()) == PspFwStatus::kBadFile);
    CHECK(psp.failed_file() == bad.file);
    CHECK(psp.header_error() == fw::HeaderError::SizeMismatch);
    CHECK(!psp.firmware_buffer().valid());
  }
  {
    // A jump table larger than the MEC payload, an RLC v1 file, a DMCUB whose inst_const leaves the payload.
    Gpu gpu;
    FakeDriverTime time;
    HeapAllocator heap;
    Hooks hooks;
    Files files;
    discrete_files(files, "sienna_cichlid");
    *files.find("sienna_cichlid_rlc.bin") = make_file(1, 0, 1, {1, 2, 3, 4, 5}, fill(0x100, 1));
    auto source = files.source();
    AmdNavi2xPsp psp(source, gpu, time, heap, hooks);
    CHECK(psp.init(chip, navi21_request()) == PspFwStatus::kBadFile);
    CHECK(psp.header_error() == fw::HeaderError::BadVersion && psp.failed_file() == FwFile::kRlc);
    *files.find("sienna_cichlid_rlc.bin") = make_rlc(2);
    *files.find("sienna_cichlid_dmcub.bin") = make_dmcub(0x300, 0x40);
    put32(*files.find("sienna_cichlid_dmcub.bin"), 32, 0x400);   // inst_const_bytes past the payload
    auto source2 = files.source();
    AmdNavi2xPsp psp2(source2, gpu, time, heap, hooks);
    CHECK(psp2.init(chip, navi21_request()) == PspFwStatus::kBadFile);
    CHECK(psp2.header_error() == fw::HeaderError::BadOffset && psp2.failed_file() == FwFile::kDmcub);
  }
}

// RLC and DMCUB headers: every version, then truncation and bit flips (no read leaves the file; the sanitizers watch).
void test_rlc_and_dmcub_parsers() {
  const RlcParts parts;
  for (uint16_t minor = 0; minor <= 5; ++minor) {
    const Bytes f = make_rlc(minor);
    RlcImages r;
    CHECK(parse_rlc_v2(ConstByteView(f.data(), f.size()), &r) == fw::HeaderError::None);
    CHECK_EQ(r.minor, minor);
    CHECK_EQ(r.feature_version, 0x2A);
    CHECK(r.g.size() == parts.g.size() && memcmp(r.g.data(), parts.g.data(), parts.g.size()) == 0);
    CHECK_EQ(r.restore_srm.size(), minor >= 1 ? parts.srm.size() : 0);
    CHECK_EQ(r.iram.size(), minor >= 2 ? parts.iram.size() : 0);
    CHECK_EQ(r.rlcv.size(), minor >= 3 ? parts.rlcv.size() : 0);
    CHECK_EQ(r.tap_delays[4].size(), minor >= 4 ? 8 : 0);
    if (minor >= 3) CHECK(r.rlcv.size() && r.rlcv.data()[0] == 0x68 && r.rlcp_version == 0x300 && r.rlcv_feature == 0x31);
    if (minor >= 4) CHECK(r.tap_delays[2].data()[0] == 0x72);
    if (minor >= 1) CHECK(r.restore_cntl_version == 0x100 && r.restore_srm_feature == 0x12);
  }
  // Empty parts stay empty.
  RlcParts empty;
  empty.gpm.clear();
  empty.iram.clear();
  const Bytes some = make_rlc(2, empty);
  RlcImages r;
  CHECK(parse_rlc_v2(ConstByteView(some.data(), some.size()), &r) == fw::HeaderError::None);
  CHECK(r.restore_gpm.empty() && r.iram.empty() && r.dram.size() == 0x40);
  // A part offset past the file.
  Bytes far = make_rlc(2);
  put32(far, kRlcSrmOffsetAt, static_cast<uint32_t>(far.size()));
  CHECK(parse_rlc_v2(ConstByteView(far.data(), far.size()), &r) == fw::HeaderError::BadOffset);
  // A part whose offset + size wraps.
  put32(far, kRlcSrmOffsetAt, 0xFFFFFFF0u);
  CHECK(parse_rlc_v2(ConstByteView(far.data(), far.size()), &r) == fw::HeaderError::BadOffset);
  // Truncation: every length, with size_bytes patched to agree so the parse goes past the size check.
  const Bytes full = make_rlc(4);
  for (size_t n = 0; n < full.size(); ++n) {
    Bytes cut(full.begin(), full.begin() + n);
    if (n >= 4) put32(cut, 0, static_cast<uint32_t>(n));
    RlcImages out;
    out.minor = 0xEEEE;
    const fw::HeaderError e = parse_rlc_v2(ConstByteView(cut.data(), cut.size()), &out);
    CHECK(e != fw::HeaderError::None);
    CHECK_EQ(out.minor, 0xEEEE);   // a failed parse leaves `out` alone
  }
  // Bit flips in the headers.
  for (size_t bit = 0; bit < 256 * 8; ++bit) {
    Bytes flipped = full;
    flipped[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    RlcImages out;
    (void)parse_rlc_v2(ConstByteView(flipped.data(), flipped.size()), &out);
    ConstByteView image;
    uint32_t version = 0;
    Bytes dmcub = make_dmcub();
    if (bit / 8 < dmcub.size()) dmcub[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    if (dmcub_psp_image(ConstByteView(dmcub.data(), dmcub.size()), &image, &version) == fw::HeaderError::None) {
      CHECK(image.data() >= dmcub.data() && image.data() + image.size() <= dmcub.data() + dmcub.size());
    }
  }
  // DMCUB: the image, a zero inst_const, a v2 header, truncation.
  const Bytes d = make_dmcub(0x200, 0x10);
  ConstByteView image;
  uint32_t version = 0;
  CHECK(dmcub_psp_image(ConstByteView(d.data(), d.size()), &image, &version) == fw::HeaderError::None);
  CHECK(image.size() == 0x200 && version == 0x01020300 && image.data() == d.data() + 256);
  Bytes zero = d;
  put32(zero, 32, 0);
  CHECK(dmcub_psp_image(ConstByteView(zero.data(), zero.size()), &image, &version) == fw::HeaderError::BadOffset);
  Bytes v2 = d;
  v2[8] = 2;
  CHECK(dmcub_psp_image(ConstByteView(v2.data(), v2.size()), &image, &version) == fw::HeaderError::BadVersion);
  for (size_t n = 0; n < 40; ++n) {
    Bytes cut(d.begin(), d.begin() + n);
    if (n >= 4) put32(cut, 0, static_cast<uint32_t>(n));
    CHECK(dmcub_psp_image(ConstByteView(cut.data(), cut.size()), &image, &version) != fw::HeaderError::None);
  }
}

// Allocation failures and a PSP that does not answer.
void test_failures() {
  const ChipInfo& chip = *chip_info(Chip::kNavi23);
  PspFirmwareRequest request;
  request.mp0 = v(11, 0, 12);
  request.gc = v(10, 3, 4);
  request.vcn = v(3, 0, 16);
  request.dcn = v(3, 0, 2);
  request.vcn_instances = 1;
  {
    // The PSP's own ring memory cannot be allocated.
    Gpu gpu;
    FakeDriverTime time;
    HeapAllocator heap;
    Hooks hooks;
    Files files;
    discrete_files(files, "dimgrey_cavefish");
    auto source = files.source();
    AmdNavi2xPsp psp(source, gpu, time, heap, hooks);
    gpu.fail_allocations_after = 0;
    CHECK(psp.init(chip, request) == PspFwStatus::kPspFailed);
    CHECK(psp.psp_status() == fw::PspStatus::NoMemory);
  }
  {
    // The firmware buffer cannot be allocated (after the PSP's buffers).
    Gpu gpu;
    FakeDriverTime time;
    HeapAllocator heap;
    Hooks hooks;
    Files files;
    discrete_files(files, "dimgrey_cavefish");
    auto source = files.source();
    AmdNavi2xPsp psp(source, gpu, time, heap, hooks);
    CHECK(psp.init(chip, request) == PspFwStatus::kOk);
    const size_t psp_buffers = gpu.allocations.size() - 1;
    AmdNavi2xPsp psp2(source, gpu, time, heap, hooks);
    gpu.fail_allocations_after = static_cast<int>(psp_buffers);
    CHECK(psp2.init(chip, request) == PspFwStatus::kNoMemory);
    CHECK(!psp2.firmware_buffer().valid() && !psp2.ready());
  }
  {
    // The KM ring is refused: the load stops at the ring step.
    Gpu gpu;
    FakeDriverTime time;
    HeapAllocator heap;
    Hooks hooks;
    Files files;
    discrete_files(files, "dimgrey_cavefish");
    auto source = files.source();
    AmdNavi2xPsp psp(source, gpu, time, heap, hooks);
    CHECK(psp.init(chip, request) == PspFwStatus::kOk);
    FakeAmdFwPsp fake(gpu, psp.psp().regs(), false);
    fake.ring_status = 1;
    fw::PspLoadReport report;
    CHECK(psp.load(false, false, &report) == PspFwStatus::kPspFailed);
    CHECK(report.failed_step == fw::PspLoadStep::Ring);
    CHECK(psp.psp_status() == fw::PspStatus::RingRejected);
  }
  {
    // The bootloader never comes back.
    Gpu gpu;
    FakeDriverTime time;
    HeapAllocator heap;
    Hooks hooks;
    Files files;
    discrete_files(files, "dimgrey_cavefish");
    auto source = files.source();
    AmdNavi2xPsp psp(source, gpu, time, heap, hooks);
    CHECK(psp.init(chip, request) == PspFwStatus::kOk);
    FakeAmdFwPsp fake(gpu, psp.psp().regs(), false);
    fake.bootloader_hangs = true;
    fw::PspLoadReport report;
    CHECK(psp.load(false, false, &report) == PspFwStatus::kPspFailed);
    CHECK(report.failed_step == fw::PspLoadStep::Bootloader);
    CHECK(psp.psp_status() == fw::PspStatus::Timeout);
  }
  CHECK(std::string(psp_fw_status_name(PspFwStatus::kMissingFile)) == "firmware file missing");
  CHECK(std::string(fw_file_label(FwFile::kDmcub)) == "DMCUB");
  CHECK(vf_skipped_images(v(11, 0, 11)).bits[0] == 0 && vf_skipped_images(v(11, 0, 11)).bits[1] == 0);
  CHECK(vf_autoload_image(v(11, 0, 11)) == UcodeId::RlcG);
}

}  // namespace

// FW_VERSION of the files (AmdNavi2xPsp::file_versions, Navi2x.md 17): the v2 descriptors give their version as version and feature,
// the RLC parts their header fields, DMCUB and the plain-header files feature 0, the standalone v1 files the word after the header,
// a v1 sOS container its feature word; nothing for an image the chip's files do not carry, and nothing after release().
static bool entry_is(const PspFileVersions& f, hardware::amd_core::InfoFirmware which, uint32_t version, uint32_t feature) {
  const hardware::amd_core::AmdInfoFirmware* e = f.find(which);
  return e != nullptr && e->version == version && e->feature == feature;
}

static void test_file_versions() {
  using hardware::amd_core::InfoFirmware;
  {
    Gpu gpu;
    FakeDriverTime time;
    HeapAllocator heap;
    Hooks hooks;
    Files files;
    discrete_files(files, "sienna_cichlid");
    auto source = files.source();
    AmdNavi2xPsp psp(source, gpu, time, heap, hooks);
    const PspFileVersions before = psp.file_versions();
    for (bool r : before.read) CHECK(!r);
    CHECK(psp.init(*chip_info(Chip::kNavi21), navi21_request()) == PspFwStatus::kOk);
    const PspFileVersions f = psp.file_versions();
    CHECK(entry_is(f, InfoFirmware::kSos, 0x00210001, 0x00210001));   // v2.0 container: descriptor type 1 = 0x00210000 + 1
    CHECK(entry_is(f, InfoFirmware::kAsd, 0x00300001, 0x00300001));
    CHECK(entry_is(f, InfoFirmware::kTaRas, 0x00300003, 0x00300003));
    CHECK(entry_is(f, InfoFirmware::kTaHdcp, 0x00300004, 0x00300004));
    CHECK(entry_is(f, InfoFirmware::kTaDtm, 0x00300005, 0x00300005));
    CHECK(entry_is(f, InfoFirmware::kTaRap, 0x00300006, 0x00300006));
    CHECK(!f.find(InfoFirmware::kTaXgmi) && !f.find(InfoFirmware::kTaSecureDisplay));   // not in this TA container
    CHECK(entry_is(f, InfoFirmware::kRlc, 0x80, 0x2A));
    CHECK(entry_is(f, InfoFirmware::kRlcSrlc, 0x100, 0x10));
    CHECK(entry_is(f, InfoFirmware::kRlcSrlg, 0x101, 0x11));
    CHECK(entry_is(f, InfoFirmware::kRlcSrls, 0x102, 0x12));
    CHECK(!f.find(InfoFirmware::kRlcp) && !f.find(InfoFirmware::kRlcv));   // RLC v2.2 has no RLCP / RLCV
    CHECK(entry_is(f, InfoFirmware::kPfp, 0x62, 0x20));
    CHECK(entry_is(f, InfoFirmware::kMe, 0x40, 0x21));
    CHECK(entry_is(f, InfoFirmware::kCe, 0x25, 0x22));
    CHECK(entry_is(f, InfoFirmware::kMec1, 0x6B, 0x23) && entry_is(f, InfoFirmware::kMec2, 0x6B, 0x23));
    CHECK(entry_is(f, InfoFirmware::kSdma, 0x4C, 0x46));
    CHECK(entry_is(f, InfoFirmware::kSmc, 0x003A4900, 0));
    CHECK(entry_is(f, InfoFirmware::kVcn, 0x0110101B, 0));
    CHECK(entry_is(f, InfoFirmware::kDmcub, 0x01020300, 0));
    CHECK(!f.find(InfoFirmware::kToc) && !f.find(InfoFirmware::kCap) && !f.find(InfoFirmware::kMes) && !f.find(InfoFirmware::kUvd));
    CHECK_EQ(f.cp.me, 0x40);
    CHECK_EQ(f.cp.me_feature, 0x21);
    CHECK_EQ(f.sdma_version, 0x4C);
    psp.release();
    const PspFileVersions after = psp.file_versions();
    for (bool r : after.read) CHECK(!r);
    CHECK_EQ(heap.live, 0);
  }
  {
    // A v1.0 sOS container: the header version and the word after the header.
    Gpu gpu;
    FakeDriverTime time;
    HeapAllocator heap;
    Hooks hooks;
    Files files;
    discrete_files(files, "sienna_cichlid");
    files.remove("sienna_cichlid_sos.bin");
    Bytes payload = kSysImage;
    payload.insert(payload.end(), kSosImage.begin(), kSosImage.end());
    files.add("sienna_cichlid_sos.bin", make_file(1, 0, 0x00220000, {0x0000ABCD, 0x00220005, static_cast<uint32_t>(kSysImage.size()),
                                                                   static_cast<uint32_t>(kSosImage.size())}, payload));
    auto source = files.source();
    AmdNavi2xPsp psp(source, gpu, time, heap, hooks);
    CHECK(psp.init(*chip_info(Chip::kNavi21), navi21_request()) == PspFwStatus::kOk);
    CHECK(entry_is(psp.file_versions(), InfoFirmware::kSos, 0x00220000, 0x0000ABCD));
  }
  {
    // Van Gogh: TOC and ASD as standalone v1 files, RLC v2.1 with its lists, no sOS, no TA container, no SMC.
    Gpu gpu;
    FakeDriverTime time;
    HeapAllocator heap;
    Hooks hooks;
    Files files;
    files.add("vangogh_toc.bin", make_file(1, 0, 0x00110000, {0x77}, kTocPayload));
    files.add("vangogh_asd.bin", make_file(1, 0, 0x21, {0x5A}, kAsdImage));
    for (const char* image : {"pfp", "me", "ce", "mec", "mec2"}) files.add(std::string("vangogh_") + image + ".bin", make_cp(0x50, 0x20, 0xB1));
    files.add("vangogh_rlc.bin", make_rlc(3));
    files.add("vangogh_sdma.bin", make_file(1, 0, 0x30, {0x10, 0, 0, 0}, kSdmaPayload));
    files.add("vangogh_vcn.bin", make_file(1, 0, 0x1, {}, kVcnPayload));
    files.add("vangogh_dmcub.bin", make_dmcub());
    auto source = files.source();
    AmdNavi2xPsp psp(source, gpu, time, heap, hooks);
    PspFirmwareRequest request;
    request.mp0 = v(11, 5, 0);
    request.gc = v(10, 3, 1);
    request.vcn = v(3, 0, 2);
    request.dcn = v(3, 0, 1);
    request.vcn_instances = 1;
    CHECK(psp.init(*chip_info(Chip::kVanGogh), request) == PspFwStatus::kOk);
    const PspFileVersions f = psp.file_versions();
    CHECK(entry_is(f, InfoFirmware::kToc, 0x00110000, 0x77));
    CHECK(entry_is(f, InfoFirmware::kAsd, 0x21, 0x5A));
    CHECK(!f.find(InfoFirmware::kSos) && !f.find(InfoFirmware::kSmc) && !f.find(InfoFirmware::kTaRas));
    CHECK(entry_is(f, InfoFirmware::kRlcp, 0x300, 0x30) && entry_is(f, InfoFirmware::kRlcv, 0x301, 0x31));   // RLC v2.3
    CHECK(entry_is(f, InfoFirmware::kSdma, 0x30, 0x10));
  }
}

int main() {
  test_navi21_bare_metal();
  test_navi21_vf();
  test_van_gogh();
  test_missing_files();
  test_bad_input();
  test_rlc_and_dmcub_parsers();
  test_failures();
  test_file_versions();
  if (g_failed) {
    printf("AmdNavi2xPspTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi2xPspTest: all passed\n");
  return 0;
}
