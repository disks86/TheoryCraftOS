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

// Host test of the PSP load order (AmdFwPspLoader) against docs/Hardware/AMD/FirmwarePspSmu.md section 7.2 and the suspend after it, with
// tests/FakeAmdFwPsp.hpp playing the PSP. Each case checks the order and the bodies of the ring commands the PSP received, the skips of steps
// 6 to 14, and the failure paths (timeouts, refused images, allocation failures, refused TAs).
#include <stdio.h>
#include <string.h>
#include <vector>
#include "FakeAmdFwGpu.hpp"
#include "FakeAmdFwPsp.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwPspLoad.hpp"

using namespace hardware::amd_fw;
using amd_fw_test::FakeAmdFwGpu;
using amd_fw_test::FakeAmdFwPsp;
using drivertest::FakeDriverTime;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kMp0Seg0 = 0x16000, kMp0Seg1 = 0x20000, kMp0Seg2 = 0x30000, kMp0Seg3 = 0x38000;
constexpr uint32_t kLoadTa = 1, kUnloadTa = 2, kLoadAsd = 4, kSetupTmr = 5, kLoadIpFw = 6, kDestroyTmr = 7, kSetupVmr = 9, kLoadToc = 0x20,
                   kAutoload = 0x21;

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
void put32(uint8_t* p, uint32_t v) {
  for (int i = 0; i < 4; ++i) p[i] = static_cast<uint8_t>(v >> (8 * i));
}

struct Hooks final : IPspLoadHooks {
  PspStatus training = PspStatus::Ok;
  bool prepare_ok = true;
  uint8_t refuse_tas = 0;
  int trainings = 0, prepares = 0;
  size_t commands_at_prepare = 0;
  const FakeAmdFwPsp* fake = nullptr;
  std::vector<std::pair<TaImage, uint32_t>> started;
  PspStatus train_memory() override {
    ++trainings;
    return training;
  }
  bool prepare_mp1_for_unload() override {
    ++prepares;
    if (fake) commands_at_prepare = fake->commands.size();
    return prepare_ok;
  }
  bool ta_started(TaImage ta, uint32_t session, const GpuBuffer& shared) override {
    if (!shared.valid() || shared.cpu.size() < kTaSharedBytes) return false;
    started.emplace_back(ta, session);
    return !(refuse_tas & ta_bit(ta));
  }
};

// Files whose bytes say what they are.
struct Files {
  std::vector<uint8_t> kdb = std::vector<uint8_t>(0x100, 0xD1), spl = std::vector<uint8_t>(0x80, 0x5A), sys = std::vector<uint8_t>(0x200, 0x51),
                       sos = std::vector<uint8_t>(0x300, 0x50), toc = std::vector<uint8_t>(0x40, 0x70), rl = std::vector<uint8_t>(0x60, 0x6C),
                       asd = std::vector<uint8_t>(0x120, 0xA5), ras = std::vector<uint8_t>(0x90, 0x33), hdcp = std::vector<uint8_t>(0x90, 0x44),
                       dtm = std::vector<uint8_t>(0x90, 0x55), rap = std::vector<uint8_t>(0x90, 0x66), xgmi = std::vector<uint8_t>(0x90, 0x22);
  PspContainer sos_container(bool with_toc = true, bool with_rl = true) const {
    PspContainer c;
    c.images[static_cast<uint32_t>(PspImage::Kdb)] = {ConstByteView(kdb.data(), kdb.size()), 1};
    c.images[static_cast<uint32_t>(PspImage::Spl)] = {ConstByteView(spl.data(), spl.size()), 2};
    c.images[static_cast<uint32_t>(PspImage::SysDrv)] = {ConstByteView(sys.data(), sys.size()), 3};
    c.images[static_cast<uint32_t>(PspImage::Sos)] = {ConstByteView(sos.data(), sos.size()), 0x00210000};
    if (with_toc) c.images[static_cast<uint32_t>(PspImage::Toc)] = {ConstByteView(toc.data(), toc.size()), 4};
    if (with_rl) c.images[static_cast<uint32_t>(PspImage::Rl)] = {ConstByteView(rl.data(), rl.size()), 5};
    return c;
  }
  TaContainer ta_container() const {
    TaContainer t;
    t.images[static_cast<uint32_t>(TaImage::Ras)] = {ConstByteView(ras.data(), ras.size()), 1};
    t.images[static_cast<uint32_t>(TaImage::Hdcp)] = {ConstByteView(hdcp.data(), hdcp.size()), 1};
    t.images[static_cast<uint32_t>(TaImage::Dtm)] = {ConstByteView(dtm.data(), dtm.size()), 1};
    t.images[static_cast<uint32_t>(TaImage::Rap)] = {ConstByteView(rap.data(), rap.size()), 1};
    t.images[static_cast<uint32_t>(TaImage::Xgmi)] = {ConstByteView(xgmi.data(), xgmi.size()), 1};
    return t;
  }
};

// Images in a pretend firmware buffer: each at 0x10000000 + id * 0x10000, size 0x1000 + id.
std::vector<PspUcode> ucodes(std::initializer_list<UcodeId> ids) {
  std::vector<PspUcode> out;
  for (const UcodeId id : ids) {
    const uint32_t i = static_cast<uint32_t>(id);
    out.push_back(PspUcode{id, 0x10000000ull + uint64_t{i} * 0x10000, 0x1000u + i});
  }
  return out;
}

std::vector<uint32_t> ids(const FakeAmdFwPsp& fake) {
  std::vector<uint32_t> out;
  for (const auto& c : fake.commands) out.push_back(c.id);
  return out;
}
// The firmware types of the LOAD_IP_FW commands, in order.
std::vector<uint32_t> fw_types(const FakeAmdFwPsp& fake) {
  std::vector<uint32_t> out;
  for (const auto& c : fake.commands) {
    if (c.id == kLoadIpFw) out.push_back(le32(c.body, 12));
  }
  return out;
}
const FakeAmdFwPsp::Command* first(const FakeAmdFwPsp& fake, uint32_t id) {
  for (const auto& c : fake.commands) {
    if (c.id == id) return &c;
  }
  return nullptr;
}

// MP0 11.0.0 (Navi 10): v11, RLC autoload, centralised PMFW; a cold init with every step that applies.
void test_navi10_cold() {
  Gpu gpu;
  FakeDriverTime time;
  AmdFwPsp psp(gpu, time);
  CHECK(psp.init(ip(11, 0, 0), false) == PspStatus::Ok);
  FakeAmdFwPsp fake(gpu, psp.regs(), false);
  fake.image_bytes = 0x40;
  fake.response_fw_address = 0x0000ABCD00000000ull;
  int sessions = 0;
  fake.respond = [&](const FakeAmdFwPsp::Command& c, uint8_t* r) {
    if (c.id == kLoadToc) put32(r + 16, 0x600000);
    if (c.id == kLoadTa || c.id == kLoadAsd) put32(r + 4, 0x100 + sessions++);
  };
  Hooks hooks;
  Files files;
  const PspContainer sos = files.sos_container();
  const TaContainer ta = files.ta_container();
  const auto list = ucodes({UcodeId::Vcn, UcodeId::RlcG, UcodeId::CpMec1, UcodeId::CpMec1Jt, UcodeId::CpMe, UcodeId::CpPfp, UcodeId::CpCe,
                            UcodeId::Sdma1, UcodeId::Sdma0, UcodeId::P2sTable, UcodeId::Smc});
  PspLoadInputs in;
  in.sos = &sos;
  in.ta = &ta;
  in.asd = ConstByteView(files.asd.data(), files.asd.size());
  in.ucodes = ArrayView<const PspUcode>(list.data(), list.size());
  PspLoadOptions options;
  options.memory_training = true;
  PspLoadReport report;
  AmdFwPspLoader loader(gpu, psp, hooks);
  CHECK(loader.load(ip(11, 0, 0), false, in, options, &report) == PspStatus::Ok);
  CHECK(report.failed_step == PspLoadStep::None && report.warning_count == 0);
  CHECK_EQ(hooks.trainings, 1);
  // Step 3: the four v11 stages.
  CHECK(fake.stages.size() == 4 && fake.stages[3].command == 0x20000);
  CHECK_EQ(report.sos_version, 0x00210000);   // v11 has no C2PMSG_58: the container's sOS version
  // The ring commands: LOAD_TOC, the centralised SMU before SETUP_TMR, P2S, then microcode-ID order with MEC1 JT skipped (autoload) and
  // AUTOLOAD_RLC right after RLC_G, then the ASD, the register list and the four TAs.
  const std::vector<uint32_t> expected = {kLoadToc, kLoadIpFw, kSetupTmr, kLoadIpFw, kLoadIpFw, kLoadIpFw, kLoadIpFw, kLoadIpFw, kLoadIpFw,
                                          kLoadIpFw, kLoadIpFw, kAutoload, kLoadIpFw, kLoadAsd, kLoadIpFw, kLoadTa, kLoadTa, kLoadTa, kLoadTa};
  CHECK(ids(fake) == expected);
  const std::vector<uint32_t> types = {0x12, 0x81, 0x9, 0xA, 0x3, 0x2, 0x1, 0x4, 0x8, 0xD, 0x43};
  CHECK(fw_types(fake) == types);
  // LOAD_TOC: the TOC through the private buffer.
  const auto* toc = first(fake, kLoadToc);
  CHECK(toc && le32(toc->body, 0) == static_cast<uint32_t>(psp.private_buffer().gpu_address) && le32(toc->body, 8) == files.toc.size());
  // The TMR: LOAD_TOC's size, 1 MiB aligned, and SETUP_TMR's body.
  CHECK_EQ(report.tmr_size, 0x600000);
  CHECK(loader.tmr().valid() && loader.tmr().cpu.size() == 0x600000 && (loader.tmr().gpu_address & 0xFFFFF) == 0);
  const auto* setup = first(fake, kSetupTmr);
  CHECK(setup != nullptr);
  if (setup) {
    CHECK_EQ(le32(setup->body, 0), static_cast<uint32_t>(loader.tmr().gpu_address));
    CHECK_EQ(le32(setup->body, 4), static_cast<uint32_t>(loader.tmr().gpu_address >> 32));
    CHECK_EQ(le32(setup->body, 8), 0x600000);
    CHECK_EQ(le32(setup->body, 12), kTmrFlagVirtPhyAddr);
    CHECK_EQ(le32(setup->body, 16), static_cast<uint32_t>(loader.tmr().vram_physical));
  }
  // A LOAD_IP_FW body: the image address and size from the firmware buffer.
  const auto& smc = fake.commands[1];
  CHECK_EQ(le32(smc.body, 0), 0x10000000u + 0x39 * 0x10000);
  CHECK_EQ(le32(smc.body, 8), 0x1000 + 0x39);
  CHECK(report.smu_loaded && report.autoload_started && report.asd_loaded);
  CHECK(report.loaded.has(UcodeId::CpPfp) && !report.loaded.has(UcodeId::CpMec1Jt));
  CHECK_EQ(report.tmr_address[static_cast<uint32_t>(UcodeId::CpPfp)], 0x0000ABCD00000000ull);
  // The register list went through the private buffer.
  CHECK_EQ(le32(fake.commands[14].body, 0), static_cast<uint32_t>(psp.private_buffer().gpu_address));
  CHECK_EQ(le32(fake.commands[14].body, 8), files.rl.size());
  // The TAs: RAS, HDCP, DTM, RAP in that order, each with its 16 KiB shared buffer; the hook saw each session.
  CHECK(hooks.started.size() == 4);
  if (hooks.started.size() == 4) {
    CHECK(hooks.started[0].first == TaImage::Ras && hooks.started[1].first == TaImage::Hdcp);
    CHECK(hooks.started[2].first == TaImage::Dtm && hooks.started[3].first == TaImage::Rap);
    CHECK_EQ(hooks.started[0].second, 0x101);   // 0x100 was the ASD
  }
  CHECK_EQ(le32(fake.commands[15].body, 20), kTaSharedBytes);
  CHECK(fake.commands[15].body.size() > 0 && le32(fake.commands[15].body, 8) == files.ras.size());
  CHECK(loader.ta_running(TaImage::Rap) && !loader.ta_running(TaImage::Xgmi) && loader.ta_session(TaImage::Dtm) == 0x103);
  CHECK_EQ(report.tas_loaded, ta_bit(TaImage::Ras) | ta_bit(TaImage::Hdcp) | ta_bit(TaImage::Dtm) | ta_bit(TaImage::Rap));
  CHECK(fake.ring_alive);

  // Suspend: the TAs in order, the ASD, DESTROY_TMR, the ring. The TMR stays.
  fake.commands.clear();
  CHECK(loader.suspend() == PspStatus::Ok);
  const std::vector<uint32_t> down = {kUnloadTa, kUnloadTa, kUnloadTa, kUnloadTa, kUnloadTa, kDestroyTmr};
  CHECK(ids(fake) == down);
  if (fake.commands.size() == down.size()) {
    CHECK_EQ(le32(fake.commands[0].body, 0), 0x101);
    CHECK_EQ(le32(fake.commands[4].body, 0), 0x100);   // the ASD last
  }
  CHECK(!fake.ring_alive && !psp.ring_ready() && loader.tmr().valid());
  CHECK(loader.suspend() == PspStatus::NoRing);

  // Resume: the sOS still runs (no stages), no training asked, the TMR and the TA buffers are reused.
  const size_t allocations = gpu.allocations.size();
  const size_t stages = fake.stages.size();
  fake.commands.clear();
  options.memory_training = false;
  options.resume = true;
  CHECK(loader.load(ip(11, 0, 0), false, in, options, &report) == PspStatus::Ok);
  CHECK(fake.stages.size() == stages && gpu.allocations.size() == allocations && hooks.trainings == 1);
  CHECK(ids(fake) == expected);
  CHECK(gpu.mmio.violations().empty());
}

// The failure paths of a bare-metal load.
void test_failures() {
  Files files;
  const PspContainer sos = files.sos_container();
  const TaContainer ta = files.ta_container();
  const auto list = ucodes({UcodeId::Smc, UcodeId::CpPfp, UcodeId::RlcG, UcodeId::Vcn});
  PspLoadInputs in;
  in.sos = &sos;
  in.ta = &ta;
  in.ucodes = ArrayView<const PspUcode>(list.data(), list.size());
  {
    // The training fails: nothing else happens.
    Gpu gpu;
    FakeDriverTime time;
    AmdFwPsp psp(gpu, time);
    CHECK(psp.init(ip(11, 0, 0), false) == PspStatus::Ok);
    FakeAmdFwPsp fake(gpu, psp.regs(), false);
    Hooks hooks;
    hooks.training = PspStatus::Timeout;
    AmdFwPspLoader loader(gpu, psp, hooks);
    PspLoadOptions options;
    options.memory_training = true;
    PspLoadReport report;
    CHECK(loader.load(ip(11, 0, 0), false, in, options, &report) == PspStatus::Timeout);
    CHECK(report.failed_step == PspLoadStep::Training && fake.stages.empty() && fake.ring_creates == 0);
  }
  {
    // The bootloader hangs: the load stops at step 3; no ring was made, none is destroyed.
    Gpu gpu;
    FakeDriverTime time;
    AmdFwPsp psp(gpu, time);
    CHECK(psp.init(ip(11, 0, 0), false) == PspStatus::Ok);
    FakeAmdFwPsp fake(gpu, psp.regs(), false);
    fake.bootloader_hangs = true;
    Hooks hooks;
    AmdFwPspLoader loader(gpu, psp, hooks);
    PspLoadReport report;
    CHECK(loader.load(ip(11, 0, 0), false, in, PspLoadOptions{}, &report) == PspStatus::Timeout);
    CHECK(report.failed_step == PspLoadStep::Bootloader && fake.ring_creates == 0 && fake.ring_destroys == 0);
  }
  {
    // The ring is refused.
    Gpu gpu;
    FakeDriverTime time;
    AmdFwPsp psp(gpu, time);
    CHECK(psp.init(ip(11, 0, 0), false) == PspStatus::Ok);
    FakeAmdFwPsp fake(gpu, psp.regs(), false);
    fake.ring_status = 5;
    Hooks hooks;
    AmdFwPspLoader loader(gpu, psp, hooks);
    PspLoadReport report;
    CHECK(loader.load(ip(11, 0, 0), false, in, PspLoadOptions{}, &report) == PspStatus::RingRejected);
    CHECK(report.failed_step == PspLoadStep::Ring);
  }
  {
    // LOAD_TOC sizes the TMR at 0; then the TMR allocation fails.
    Gpu gpu;
    FakeDriverTime time;
    AmdFwPsp psp(gpu, time);
    CHECK(psp.init(ip(11, 0, 0), false) == PspStatus::Ok);
    FakeAmdFwPsp fake(gpu, psp.regs(), false);
    Hooks hooks;
    AmdFwPspLoader loader(gpu, psp, hooks);
    PspLoadReport report;
    CHECK(loader.load(ip(11, 0, 0), false, in, PspLoadOptions{}, &report) == PspStatus::BadArgument);
    CHECK(report.failed_step == PspLoadStep::Toc && fake.ring_destroys == 1 && !fake.ring_alive);
    fake.response_tmr_size = 0x500000;
    gpu.fail_allocations_after = 0;
    CHECK(loader.load(ip(11, 0, 0), false, in, PspLoadOptions{}, &report) == PspStatus::NoMemory);
    CHECK(report.failed_step == PspLoadStep::Tmr && !loader.tmr().valid() && fake.ring_destroys == 2);
    // A refused LOAD_TOC is a warning on bare metal: the default 4 MiB TMR is used.
    fake.response_status = 0;
    fake.respond = [](const FakeAmdFwPsp::Command& c, uint8_t* r) {
      if (c.id == kLoadToc) put32(r, 0x77);
    };
    CHECK(loader.load(ip(11, 0, 0), false, in, PspLoadOptions{}, &report) == PspStatus::Ok);
    CHECK(report.tmr_size == kTmrDefaultBytes && report.warning_count == 1 && report.warnings[0].command == PspCommand::LoadToc);
    CHECK_EQ(report.warnings[0].status, 0x77);
  }
  {
    // A refused image is a warning on bare metal; a fence that never comes fails the load at step 10 and frees the TA buffers.
    Gpu gpu;
    FakeDriverTime time;
    AmdFwPsp psp(gpu, time);
    CHECK(psp.init(ip(11, 0, 0), false) == PspStatus::Ok);
    FakeAmdFwPsp fake(gpu, psp.regs(), false);
    fake.response_tmr_size = 0x400000;
    fake.respond = [](const FakeAmdFwPsp::Command& c, uint8_t* r) {
      if (c.id == kLoadIpFw && le32(c.body, 12) == 0x2) put32(r, 0xFFFF0005);   // CP_PFP
    };
    Hooks hooks;
    AmdFwPspLoader loader(gpu, psp, hooks);
    PspLoadReport report;
    CHECK(loader.load(ip(11, 0, 0), false, in, PspLoadOptions{}, &report) == PspStatus::Ok);
    CHECK(report.warning_count == 1 && report.warnings[0].ucode == UcodeId::CpPfp && report.warnings[0].status == 0xFFFF0005);
    CHECK(report.loaded.has(UcodeId::CpPfp) && report.tas_loaded != 0);
    const int live = gpu.live_buffers();
    fake.respond = [&fake](const FakeAmdFwPsp::Command& c, uint8_t*) {
      if (c.id == kLoadIpFw && le32(c.body, 12) == 0x8) fake.drop_fences = true;   // RLC_G is never answered
    };
    CHECK(loader.load(ip(11, 0, 0), false, in, PspLoadOptions{}, &report) == PspStatus::Timeout);
    CHECK(report.failed_step == PspLoadStep::IpFirmware && !report.autoload_started && !fake.ring_alive);
    CHECK_EQ(gpu.live_buffers(), live - 4);   // the four TA shared buffers
    CHECK(!loader.ta_running(TaImage::Ras));
  }
  {
    // Bad inputs: an ID twice, an image with no firmware type.
    Gpu gpu;
    FakeDriverTime time;
    AmdFwPsp psp(gpu, time);
    CHECK(psp.init(ip(11, 0, 0), false) == PspStatus::Ok);
    FakeAmdFwPsp fake(gpu, psp.regs(), false);
    fake.response_tmr_size = 0x400000;
    Hooks hooks;
    AmdFwPspLoader loader(gpu, psp, hooks);
    PspLoadReport report;
    const auto twice = ucodes({UcodeId::CpPfp, UcodeId::CpPfp});
    PspLoadInputs bad = in;
    bad.ucodes = ArrayView<const PspUcode>(twice.data(), twice.size());
    CHECK(loader.load(ip(11, 0, 0), false, bad, PspLoadOptions{}, &report) == PspStatus::BadArgument);
    CHECK(report.failed_step == PspLoadStep::IpFirmware);
    const auto storage = ucodes({UcodeId::Storage});
    bad.ucodes = ArrayView<const PspUcode>(storage.data(), storage.size());
    CHECK(loader.load(ip(11, 0, 0), false, bad, PspLoadOptions{}, &report) == PspStatus::BadArgument);
    // The caller's skip list keeps an image out.
    PspLoadOptions options;
    options.skip.set(UcodeId::Storage);
    CHECK(loader.load(ip(11, 0, 0), false, bad, options, &report) == PspStatus::Ok);
  }
  {
    // A TA whose own start fails is unloaded; the load goes on. A TA the caller does not want is not loaded. The ASD fails the load.
    Gpu gpu;
    FakeDriverTime time;
    AmdFwPsp psp(gpu, time);
    CHECK(psp.init(ip(11, 0, 0), false) == PspStatus::Ok);
    FakeAmdFwPsp fake(gpu, psp.regs(), false);
    fake.response_tmr_size = 0x400000;
    fake.respond = [](const FakeAmdFwPsp::Command& c, uint8_t* r) {
      if (c.id == kLoadTa) put32(r + 4, 0x40);
    };
    Hooks hooks;
    hooks.refuse_tas = ta_bit(TaImage::Rap);
    AmdFwPspLoader loader(gpu, psp, hooks);
    PspLoadOptions options;
    options.tas = static_cast<uint8_t>(0xFF & ~ta_bit(TaImage::Hdcp));
    PspLoadReport report;
    CHECK(loader.load(ip(11, 0, 0), false, in, options, &report) == PspStatus::Ok);
    CHECK_EQ(report.tas_failed, ta_bit(TaImage::Rap));
    CHECK_EQ(report.tas_loaded, ta_bit(TaImage::Ras) | ta_bit(TaImage::Dtm));
    CHECK(fake.commands.back().id == kUnloadTa);
    // The shared-buffer allocation of the first TA fails (the allocation before it is the new loader's TMR): that TA does not start.
    gpu.fail_allocations_after = 1;
    Hooks fresh;
    AmdFwPspLoader other(gpu, psp, fresh);
    CHECK(other.load(ip(11, 0, 0), false, in, PspLoadOptions{}, &report) == PspStatus::Ok);
    CHECK_EQ(report.tas_failed, ta_bit(TaImage::Ras));
    CHECK(!other.ta_running(TaImage::Ras) && other.ta_running(TaImage::Rap));
    // The ASD never answered fails the load at step 11.
    PspLoadInputs with_asd = in;
    with_asd.asd = ConstByteView(files.asd.data(), files.asd.size());
    fake.respond = [&fake](const FakeAmdFwPsp::Command& c, uint8_t*) {
      if (c.id == kLoadAsd) fake.drop_fences = true;
    };
    CHECK(loader.load(ip(11, 0, 0), false, with_asd, PspLoadOptions{}, &report) == PspStatus::Timeout);
    CHECK(report.failed_step == PspLoadStep::Asd);
  }
}

// MP0 13.0.2 (Aldebaran): centralised PMFW without autoload, an 8 MiB TMR by default, REG_LIST answered TEE_ERROR_CANCEL.
void test_aldebaran() {
  Gpu gpu;
  FakeDriverTime time;
  AmdFwPsp psp(gpu, time);
  CHECK(psp.init(ip(13, 0, 2), false) == PspStatus::Ok);
  FakeAmdFwPsp fake(gpu, psp.regs(), false);
  fake.respond = [](const FakeAmdFwPsp::Command& c, uint8_t* r) {
    if (c.id == kLoadIpFw && le32(c.body, 12) == 0x43) put32(r, 0xFFFF0002);
  };
  Hooks hooks;
  Files files;
  const PspContainer sos = files.sos_container(false, true);
  const auto list = ucodes({UcodeId::Smc, UcodeId::CpMec1, UcodeId::CpMec1Jt, UcodeId::Sdma1, UcodeId::RlcG});
  PspLoadInputs in;
  in.sos = &sos;
  in.ucodes = ArrayView<const PspUcode>(list.data(), list.size());
  AmdFwPspLoader loader(gpu, psp, hooks);
  PspLoadReport report;
  CHECK(loader.load(ip(13, 0, 2), false, in, PspLoadOptions{}, &report) == PspStatus::Ok);
  CHECK(report.reg_list_already_loaded && report.warning_count == 0);
  CHECK_EQ(report.tmr_size, kTmrAldebaranBytes);
  CHECK_EQ(report.sos_version, fake.sos_version);   // v13 reads C2PMSG_58
  // SMU (step 8), SETUP_TMR, then SDMA1, MEC1 and its jump table (no autoload), RLC_G, and no AUTOLOAD_RLC; the register list.
  CHECK(ids(fake) == (std::vector<uint32_t>{kLoadIpFw, kSetupTmr, kLoadIpFw, kLoadIpFw, kLoadIpFw, kLoadIpFw, kLoadIpFw}));
  CHECK(fw_types(fake) == (std::vector<uint32_t>{0x12, 0xA, 0x4, 0x5, 0x8, 0x43}));
  // Elsewhere TEE_ERROR_CANCEL on REG_LIST is a warning.
  Gpu gpu2;
  AmdFwPsp psp2(gpu2, time);
  CHECK(psp2.init(ip(13, 0, 0), false) == PspStatus::Ok);
  FakeAmdFwPsp fake2(gpu2, psp2.regs(), false);
  fake2.respond = fake.respond;
  fake2.response_tmr_size = 0x400000;
  AmdFwPspLoader loader2(gpu2, psp2, hooks);
  CHECK(loader2.load(ip(13, 0, 0), false, in, PspLoadOptions{}, &report) == PspStatus::Ok);
  CHECK(!report.reg_list_already_loaded && report.warning_count == 1 && report.warnings[0].status == 0xFFFF0002);
}

// MP0 11.0.4 (Arcturus): a reset with RAS sends PrepareMp1ForUnload before the SMU image; runtime PM with BACO skips the SMU and P2S.
void test_arcturus_reset() {
  Gpu gpu;
  FakeDriverTime time;
  AmdFwPsp psp(gpu, time);
  CHECK(psp.init(ip(11, 0, 4), false) == PspStatus::Ok);
  FakeAmdFwPsp fake(gpu, psp.regs(), false);
  Hooks hooks;
  hooks.fake = &fake;
  hooks.prepare_ok = false;
  const auto list = ucodes({UcodeId::Smc, UcodeId::P2sTable, UcodeId::CpMec1});
  PspLoadInputs in;
  in.ucodes = ArrayView<const PspUcode>(list.data(), list.size());
  AmdFwPspLoader loader(gpu, psp, hooks);
  PspLoadOptions options;
  options.in_reset = true;
  options.ras_enabled = true;
  PspLoadReport report;
  CHECK(loader.load(ip(11, 0, 4), false, in, options, &report) == PspStatus::Ok);
  // Centralised PMFW (step 8): PrepareMp1ForUnload, the SMU image, then SETUP_TMR, P2S, MEC1.
  CHECK(hooks.prepares == 1 && hooks.commands_at_prepare == 0);
  CHECK(report.prepared_mp1_for_unload && report.prepare_mp1_failed && report.smu_loaded);
  CHECK(ids(fake) == (std::vector<uint32_t>{kLoadIpFw, kSetupTmr, kLoadIpFw, kLoadIpFw}));
  CHECK(fw_types(fake) == (std::vector<uint32_t>{0x12, 0x81, 0x4}));
  CHECK_EQ(report.tmr_size, kTmrDefaultBytes);   // no TOC: the default
  // No RAS: no PrepareMp1ForUnload.
  options.ras_enabled = false;
  CHECK(loader.load(ip(11, 0, 4), false, in, options, &report) == PspStatus::Ok && hooks.prepares == 1);
  // Runtime PM with BACO: the PMFW kept running.
  fake.commands.clear();
  options.runtime_pm_baco = true;
  CHECK(loader.load(ip(11, 0, 4), false, in, options, &report) == PspStatus::Ok);
  CHECK(!report.smu_loaded && fw_types(fake) == (std::vector<uint32_t>{0x4}));
}

// MP0 14.0.2 (Navi 48): the firmware reservation query, a boot-time TMR with autoload (LOAD_TOC, no allocation, no SETUP_TMR).
void test_navi48_reservation() {
  Files files;
  const PspContainer sos = files.sos_container(true, false);
  const auto list = ucodes({UcodeId::RlcG});
  PspLoadInputs in;
  in.sos = &sos;
  in.ucodes = ArrayView<const PspUcode>(list.data(), list.size());
  for (int variant = 0; variant < 5; ++variant) {
    Gpu gpu;
    gpu.vram = 16ull << 30;
    FakeDriverTime time;
    AmdFwPsp psp(gpu, time);
    CHECK(psp.init(ip(14, 0, 2), false) == PspStatus::Ok);
    FakeAmdFwPsp fake(gpu, psp.regs(), false);
    fake.sos_version = variant == 1 ? 0x3B0E0C : 0x3B0E0D;
    fake.response_tmr_size = 0x900000;
    fake.respond = [&](const FakeAmdFwPsp::Command& c, uint8_t* r) {
      const uint64_t top = gpu.vram;
      if (c.id == 0x50) {
        if (variant == 3) {
          put32(r, kPspErrUnknownCommand);
          return;
        }
        const uint64_t address = variant == 2 ? top - 0x200000 : top - 0x180000;
        put32(r + 64, static_cast<uint32_t>(address >> 32));
        put32(r + 68, static_cast<uint32_t>(address));
        put32(r + 72, 0x180000);
      } else if (c.id == 0x51) {
        const uint64_t ext = top - 0x180000 - 0x40000;
        put32(r + 64, static_cast<uint32_t>(ext >> 32));
        put32(r + 68, static_cast<uint32_t>(ext));
        put32(r + 72, 0x40000);
      }
    };
    Hooks hooks;
    AmdFwPspLoader loader(gpu, psp, hooks);
    PspLoadOptions options;
    options.resume = variant == 4;
    PspLoadReport report;
    CHECK(loader.load(ip(14, 0, 2), false, in, options, &report) == PspStatus::Ok);
    const std::vector<uint32_t> cmds = ids(fake);
    const bool queried = variant != 1 && variant != 4;
    if (queried) {
      CHECK(cmds.size() >= 2 && cmds[0] == 0x50);
      if (variant != 3) CHECK(cmds.size() >= 2 && cmds[1] == 0x51);
    }
    // LOAD_TOC, no allocation (boot-time TMR), no SETUP_TMR (boot-time TMR with autoload), RLC_G, AUTOLOAD_RLC.
    CHECK(cmds.size() >= 3 && cmds[cmds.size() - 3] == kLoadToc && cmds[cmds.size() - 2] == kLoadIpFw && cmds.back() == kAutoload);
    CHECK(!loader.tmr().valid() && report.tmr_size == 0);
    if (variant == 0) {
      CHECK(report.reservation.valid && !report.reservation_misplaced);
      CHECK_EQ(report.reservation.address, gpu.vram - 0x180000);
      CHECK_EQ(report.reservation.size, 0x200000);       // rounded up to 1 MiB
      CHECK_EQ(report.reservation.ext_address, gpu.vram - 0x1C0000);
      CHECK_EQ(report.reservation.ext_size, 0x100000);
    } else if (variant == 2) {
      CHECK(!report.reservation.valid && report.reservation_misplaced);
    } else {
      CHECK(!report.reservation.valid && !report.reservation_misplaced);
    }
  }
}

// MP0 15.0.8: the PSP interrupt, one SDMA image, no IMU, its own firmware-type map, no SETUP_TMR; suspend disables the interrupt.
void test_mp0_15_0_8() {
  Gpu gpu;
  FakeDriverTime time;
  AmdFwPsp psp(gpu, time);
  CHECK(psp.init(ip(15, 0, 8), false) == PspStatus::Ok);
  FakeAmdFwPsp fake(gpu, psp.regs(), false);
  const uint64_t ctrl = psp.regs()[PspReg::IhSwIntCtrl];
  gpu.mmio.poke(ctrl, 1);
  Hooks hooks;
  const auto list = ucodes({UcodeId::Sdma0, UcodeId::Sdma1, UcodeId::Sdma5, UcodeId::ImuI, UcodeId::ImuD, UcodeId::CpMes, UcodeId::RlcG});
  PspLoadInputs in;
  in.ucodes = ArrayView<const PspUcode>(list.data(), list.size());
  AmdFwPspLoader loader(gpu, psp, hooks);
  PspLoadReport report;
  CHECK(loader.load(ip(15, 0, 8), false, in, PspLoadOptions{}, &report) == PspStatus::Ok);
  CHECK_EQ(gpu.mmio.peek(ctrl) & 1, 0);
  CHECK(fw_types(fake) == (std::vector<uint32_t>{0x9, 0x4C, 0x8}));
  CHECK(ids(fake).back() == kAutoload && first(fake, kSetupTmr) == nullptr);
  fake.commands.clear();
  CHECK(loader.suspend() == PspStatus::Ok);
  CHECK(fake.commands.empty());   // no TA, no ASD, the TMR was never set up
  CHECK_EQ(gpu.mmio.peek(ctrl) & 1, 1);
  CHECK(psp_fw_type(ip(15, 0, 3), UcodeId::SdmaRs64) == 0x9 && psp_fw_type(ip(15, 0, 3), UcodeId::CpCe) == kNoFwType);
  CHECK(psp_fw_type(ip(11, 0, 0), UcodeId::Maximum) == kNoFwType);
}

// MP0 9.0.0 (Vega 10, v3.1): the SMU reload quirk, SETUP_TMR before the SMU (not centralised, no autoload).
void test_vega10_reload_quirk() {
  for (int running = 0; running < 2; ++running) {
    Gpu gpu;
    gpu.smn[0x03B00000u | 0x3010028u] = running ? 1u : 0u;
    FakeDriverTime time;
    AmdFwPsp psp(gpu, time);
    CHECK(psp.init(ip(9, 0, 0), false) == PspStatus::Ok);
    FakeAmdFwPsp fake(gpu, psp.regs(), false);
    bool is_running = !running;
    CHECK(psp.smu_firmware_running(&is_running) && is_running == (running != 0));
    Hooks hooks;
    const auto list = ucodes({UcodeId::Smc, UcodeId::CpMec1, UcodeId::CpMec1Jt});
    PspLoadInputs in;
    in.ucodes = ArrayView<const PspUcode>(list.data(), list.size());
    AmdFwPspLoader loader(gpu, psp, hooks);
    PspLoadReport report;
    CHECK(loader.load(ip(9, 0, 0), false, in, PspLoadOptions{}, &report) == PspStatus::Ok);
    CHECK(ids(fake)[0] == kSetupTmr);
    if (running) {
      CHECK(fw_types(fake) == (std::vector<uint32_t>{0x4, 0x5}) && !report.smu_loaded);
    } else {
      CHECK(fw_types(fake) == (std::vector<uint32_t>{0x4, 0x5, 0x12}) && report.smu_loaded);
    }
  }
}

// An SR-IOV VF: MP0 11.0.7 (Sienna Cichlid). No bootloader, no LOAD_TOC, no SETUP_VMR (>= 11.0.7), no SMU, no ASD; autoload after the
// chip's autoload ID; in a reset on a hive the XGMI TA. A refused image stops a VF; "not supported" skips it.
void test_sriov() {
  Files files;
  const PspContainer sos = files.sos_container(true, false);
  const TaContainer ta = files.ta_container();
  const auto list = ucodes({UcodeId::Smc, UcodeId::Sdma0, UcodeId::Sdma1, UcodeId::CpMec1, UcodeId::RlcG, UcodeId::Vcn});
  PspLoadInputs in;
  in.sos = &sos;
  in.ta = &ta;
  in.asd = ConstByteView(files.asd.data(), files.asd.size());
  in.ucodes = ArrayView<const PspUcode>(list.data(), list.size());
  Gpu gpu;
  FakeDriverTime time;
  AmdFwPsp psp(gpu, time);
  CHECK(psp.init(ip(11, 0, 7), true) == PspStatus::Ok);
  FakeAmdFwPsp fake(gpu, psp.regs(), true);
  Hooks hooks;
  AmdFwPspLoader loader(gpu, psp, hooks);
  PspLoadOptions options;
  options.sriov_autoload_id = UcodeId::CpMec1;
  options.tas = ta_bit(TaImage::Ras);
  PspLoadReport report;
  CHECK(loader.load(ip(11, 0, 7), true, in, options, &report) == PspStatus::Ok);
  CHECK(fake.stages.empty());
  // SDMA1 skipped (one image on 11.0.7), autoload after MEC1, the RAS TA.
  CHECK(ids(fake) == (std::vector<uint32_t>{kLoadIpFw, kLoadIpFw, kAutoload, kLoadIpFw, kLoadIpFw, kLoadTa}));
  CHECK(fw_types(fake) == (std::vector<uint32_t>{0x9, 0x4, 0x8, 0xD}));
  CHECK(loader.tmr().valid() && report.tmr_size == kTmrDefaultBytes && !report.smu_loaded && !report.asd_loaded);
  // A reset on a hive: the TMR is kept (no allocation), the XGMI TA is started before the others.
  const size_t allocations = gpu.allocations.size();
  fake.commands.clear();
  options.in_reset = true;
  options.xgmi_hive = true;
  CHECK(loader.load(ip(11, 0, 7), true, in, options, &report) == PspStatus::Ok);
  CHECK(report.xgmi_loaded && loader.ta_running(TaImage::Xgmi));
  CHECK_EQ(gpu.allocations.size(), allocations + 1);   // the XGMI shared buffer only
  CHECK(ids(fake).size() >= 2 && ids(fake)[ids(fake).size() - 2] == kLoadTa && le32(fake.commands[fake.commands.size() - 2].body, 8) == files.xgmi.size());
  // Suspend: XGMI first, no DESTROY_VMR (skipped on >= 11.0.7).
  fake.commands.clear();
  CHECK(loader.suspend() == PspStatus::Ok);
  CHECK(ids(fake) == (std::vector<uint32_t>{kUnloadTa, kUnloadTa}));
  // "Not supported" skips the image; another status stops the VF.
  fake.respond = [](const FakeAmdFwPsp::Command& c, uint8_t* r) {
    if (c.id == kLoadIpFw && le32(c.body, 12) == 0xD) put32(r, 0xFFFF000A);
  };
  options.in_reset = false;
  CHECK(loader.load(ip(11, 0, 7), true, in, options, &report) == PspStatus::Ok);
  CHECK(!report.loaded.has(UcodeId::Vcn) && report.warning_count == 0);
  fake.respond = [](const FakeAmdFwPsp::Command& c, uint8_t* r) {
    if (c.id == kLoadIpFw && le32(c.body, 12) == 0xD) put32(r, 0xFFFF0001);
  };
  CHECK(loader.load(ip(11, 0, 7), true, in, options, &report) == PspStatus::CommandFailed);
  CHECK(report.failed_step == PspLoadStep::IpFirmware);

  // MP0 11.0.4 under SR-IOV (< 11.0.7): SETUP_VMR with the SR-IOV flag.
  Gpu gpu2;
  AmdFwPsp psp2(gpu2, time);
  CHECK(psp2.init(ip(11, 0, 4), true) == PspStatus::Ok);
  FakeAmdFwPsp fake2(gpu2, psp2.regs(), true);
  AmdFwPspLoader loader2(gpu2, psp2, hooks);
  PspLoadInputs none;
  CHECK(loader2.load(ip(11, 0, 4), true, none, PspLoadOptions{}, &report) == PspStatus::Ok);
  const auto* vmr = first(fake2, kSetupVmr);
  CHECK(vmr && le32(vmr->body, 12) == (kTmrFlagSriov | kTmrFlagVirtPhyAddr));
  fake2.commands.clear();
  CHECK(loader2.suspend() == PspStatus::Ok);
  CHECK(ids(fake2) == (std::vector<uint32_t>{0xA}));   // DESTROY_VMR
}

// MP0 13.0.6: the P2S table needs sOS >= 0x36003C (dGPU) or 0x36013D (APU); the auxiliary sOS rule.
void test_p2s_gate_and_aux() {
  for (int c = 0; c < 4; ++c) {
    const bool apu = c >= 2;
    const uint32_t sos = (c & 1) ? (apu ? 0x36013D : 0x36003C) : (apu ? 0x36013C : 0x36003B);
    Gpu gpu;
    FakeDriverTime time;
    AmdFwPsp psp(gpu, time);
    CHECK(psp.init(ip(13, 0, 6), false) == PspStatus::Ok);
    FakeAmdFwPsp fake(gpu, psp.regs(), false);
    gpu.mmio.poke(psp.regs()[PspReg::C2p58], sos);
    gpu.mmio.poke(psp.regs()[PspReg::C2p81], 1);   // the sOS runs: its version comes from C2PMSG_58
    Files files;
    const PspContainer container = files.sos_container(false, false);
    const auto list = ucodes({UcodeId::P2sTable, UcodeId::CpMec1});
    PspLoadInputs in;
    in.sos = &container;
    in.ucodes = ArrayView<const PspUcode>(list.data(), list.size());
    Hooks hooks;
    AmdFwPspLoader loader(gpu, psp, hooks);
    PspLoadOptions options;
    options.apu = apu;
    PspLoadReport report;
    CHECK(loader.load(ip(13, 0, 6), false, in, options, &report) == PspStatus::Ok);
    CHECK_EQ(report.sos_version, sos);
    // Boot-time TMR without autoload: no TMR init, SETUP_TMR with zeros.
    const auto* setup = first(fake, kSetupTmr);
    CHECK(setup && le32(setup->body, 0) == 0 && le32(setup->body, 8) == 0 && !loader.tmr().valid());
    CHECK(report.loaded.has(UcodeId::P2sTable) == ((c & 1) != 0));
  }
  Gpu gpu;
  FakeDriverTime time;
  AmdFwPsp psp(gpu, time);
  CHECK(psp.init(ip(13, 0, 6), false) == PspStatus::Ok);
  gpu.smn[0x3B10090] = 0x557200;
  CHECK(psp.aux_sos_required());
  gpu.smn[0x3B10090] = 0x557300;
  CHECK(!psp.aux_sos_required());
  AmdFwPsp other(gpu, time);
  CHECK(other.init(ip(13, 0, 2), false) == PspStatus::Ok);
  gpu.smn[0x3B10090] = 0;
  CHECK(!other.aux_sos_required());
  bool running = false;
  CHECK(!other.smu_firmware_running(&running));   // v13 has no such check
  AmdFwPsp v11(gpu, time);
  CHECK(v11.init(ip(11, 0, 2), false) == PspStatus::Ok);
  gpu.smn[0x03B00000u | 0x3010024u] = 0x3;
  CHECK(v11.smu_firmware_running(&running) && running);
}

}  // namespace

int main() {
  test_navi10_cold();
  test_failures();
  test_aldebaran();
  test_arcturus_reset();
  test_navi48_reservation();
  test_mp0_15_0_8();
  test_vega10_reload_quirk();
  test_sriov();
  test_p2s_gate_and_aux();
  if (g_failed) {
    printf("AmdFwPspLoadTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdFwPspLoadTest: all passed\n");
  return 0;
}
