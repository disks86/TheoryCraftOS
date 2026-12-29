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

// The GuC and HuC of a Gen11 GT (Gen11IceLake/IntelIclUc, docs/Hardware/Intel/Gen11IceLake.md section 8, checklist L1) against the GuC
// model of the GuCHuC unit's tests (tests/FakeIntelUcGuc.hpp: GDRST, the boot ROM, DMA, the MMIO transport; tests/FakeIntelUcCtGuc.hpp:
// the CT channel) with a HuC-authentication answer in this file. Checks the Gen11 facts of section 8 as the hardware sees them: the files
// (icl_/ehl_ GuC 70.1.1 and HuC 9.0.0), the MMIO transport on 0x190240 + 4n with the doorbell 0x1901F0, the GuC interrupt enable
// 0x8000 << 16 in 0x190038 and its unmask in 0x1900E8, the HuC's authentication bit 0 of 0xC1DC, the POLLCS boot flag (Wa_22012773006),
// the GGTT floor; then what the unit supplies: the engines and their save/restore lists (8.4), the golden images, the slice count, the
// reset path (a crash asks the host; after_gt_reset reloads), suspend and resume, the log drained in the thread half, and every way the
// load can fail leaving nothing allocated.
#include <stdint.h>
#include <stdio.h>
#include <atomic>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeIntelUcCtGuc.hpp"
#include "FakeIntelUcGgtt.hpp"
#include "FakeIntelUcGuc.hpp"
#include "FakeIntelUcImages.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclEngine.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclUc.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclWorkarounds.hpp"

using namespace hardware::intel_icl;
using namespace hardware::intel_uc;
using namespace drivertest;
using hardware::driver::MemoryFirmwareSource;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

using Message = FakeIntelUcCtGuc::Message;
using Dwords = std::vector<uint32_t>;

// Typed in from Gen11IceLake.md 5.3 and 8, and GuCHuC.md 5.1.
constexpr uint32_t kDocScratch0 = 0x190240, kDocDoorbell = 0x1901F0, kDocIntrEnable = 0x190038, kDocIntrMask = 0x1900E8;
constexpr uint32_t kDocHucStatus = 0xC1DC, kSoftScratch0 = 0xC180;
constexpr uint32_t kPollcs = 1u << 18;   // GuCHuC.md 7.3 workaround word, Wa_22012773006

IclDevice device_of(uint16_t id, uint8_t revision) {
  IclDevice d;
  CHECK(identify(0x8086, id, revision, &d) == IdentifyResult::Ok);
  return d;
}

IclTopology topology_of(IclPlatform platform, uint32_t vebox_vdbox_disable = 0, uint32_t subslice_disable = 0) {
  IclFuses fuses;
  fuses.vebox_vdbox_disable = vebox_vdbox_disable;
  fuses.subslice_disable = subslice_disable;
  IclTopology t;
  CHECK(decode_topology(platform, fuses, &t) == hardware::intel_mem::MemStatus::Ok);
  return t;
}

struct Files {
  std::vector<std::string> names;
  std::vector<std::vector<uint8_t>> data;
  std::vector<MemoryFirmwareSource::Image> images;
  void add(const char* name, std::vector<uint8_t> bytes) {
    names.emplace_back(name);
    data.push_back(std::move(bytes));
    images.clear();
    for (size_t i = 0; i < data.size(); ++i) images.push_back({StringView(names[i].c_str()), ConstByteView(data[i].data(), data[i].size())});
  }
};

struct Forcewake final : IUcForcewake {
  std::atomic<int> gets{0}, puts{0}, depth{0};
  bool refuse = false;
  bool get_all() override {
    ++gets;
    if (refuse) return false;
    ++depth;
    return true;
  }
  void put_all() override {
    ++puts;
    --depth;
  }
};

struct Host final : IIclUcHost {
  std::vector<uint8_t> images[kIclEngineCount];
  std::atomic<int> resets{0};
  ConstByteView uc_default_image(IclEngine engine) const override {
    const std::vector<uint8_t>& v = images[static_cast<uint32_t>(engine)];
    return ConstByteView(v.data(), v.size());
  }
  void uc_reset_wanted() override { ++resets; }
};

struct Rig {
  FakeDriverTime time;
  FakeIntelUcGuc guc;
  FakeIntelUcGgtt ggtt;
  FakeIntelUcCtGuc model;
  DmaArena arena;
  Forcewake forcewake;
  Host host;
  Files files;
  IclDevice device;
  IclTopology topology;
  IclUcOptions options;
  MemoryFirmwareSource source{ArrayView<const MemoryFirmwareSource::Image>()};
  bool no_source = false;
  bool huc_auth_sets_bit = true;
  std::mutex mutex;
  std::vector<Dwords> sent, mmio_requests;
  Optional<IntelIclUc> uc;

  Rig(uint16_t id, uint8_t revision, uint32_t vebox_vdbox_disable = 0)
      : guc(time), model(guc, ggtt), device(device_of(id, revision)),
        topology(topology_of(device.platform(), vebox_vdbox_disable)) {
    model.on_message = [this](const Message& m) { return handle(m); };
    model.other_mmio = [this](const Dwords& r) { return other_mmio(r); };
    guc.memory = [this](uint64_t address, uint64_t bytes) -> const uint8_t* { return ggtt.at(address, bytes); };
    options.load = true;
    options.log.crash_bytes = 16 * 1024;
    options.log.event_bytes = 64 * 1024;
    options.log.capture_bytes = 1024 * 1024;
    // The GT's default images: each engine class's size, a recognisable byte per engine.
    for (uint32_t i = 0; i < kIclEngineCount; ++i)
      host.images[i].assign(IntelIclContext::image_bytes(static_cast<IclEngine>(i)), static_cast<uint8_t>(0x30 + i));
  }
  // The files of section 8 for the device (the names typed in from the document's table).
  void add_files(bool huc = true) {
    const bool icl = device.platform() == IclPlatform::IceLake;
    CssSpec guc_spec;
    guc_spec.release = (70u << 16) | (1u << 8) | 1;
    files.add(icl ? "i915/icl_guc_70.1.1.bin" : "i915/ehl_guc_70.1.1.bin", make_css(guc_spec));
    if (huc) {
      CssSpec huc_spec;
      huc_spec.release = 9u << 16;
      huc_spec.module_type = 6;
      files.add(icl ? "i915/icl_huc_9.0.0.bin" : "i915/ehl_huc_9.0.0.bin", make_css(huc_spec));
    }
  }
  IntelIclUc& make() {
    source = MemoryFirmwareSource(ArrayView<const MemoryFirmwareSource::Image>(files.images.data(), files.images.size()));
    IclUcResources r;
    r.mmio = &guc.gt;
    r.time = &time;
    r.allocator = &arena;
    r.ggtt = &ggtt;
    r.forcewake = &forcewake;
    r.firmware = no_source ? nullptr : &source;
    return uc.emplace(r, host, device, topology, options);
  }
  std::vector<Message> handle(const Message& m) {
    {
      std::lock_guard<std::mutex> guard(mutex);
      sent.push_back(m.hxg);
    }
    const uint32_t action = m.hxg[0] & 0xFFFF, type = m.hxg[0] >> 28 & 7;
    if (action == 0x4000 && huc_auth_sets_bit) guc.gt.poke_bits(kDocHucStatus, 1);   // HuC authentication: 0xC1DC bit 0
    std::vector<Message> out;
    if (type == 0) out.push_back(FakeIntelUcCtGuc::reply_success(m.fence, 0));
    return out;
  }
  Dwords other_mmio(const Dwords& r) {
    {
      std::lock_guard<std::mutex> guard(mutex);
      mmio_requests.push_back(r);
    }
    if ((r[0] & 0xFFFF) == 0x5507) return Dwords{FakeIntelUcCtGuc::kSuccess};   // CLIENT_SOFT_RESET
    return {FakeIntelUcCtGuc::kFailure | 0x30};
  }
  size_t count(uint16_t action) {
    std::lock_guard<std::mutex> guard(mutex);
    size_t n = 0;
    for (const Dwords& m : sent) n += (m[0] & 0xFFFF) == action;
    return n;
  }
  size_t mmio_count(uint16_t action) {
    std::lock_guard<std::mutex> guard(mutex);
    size_t n = 0;
    for (const Dwords& m : mmio_requests) n += (m[0] & 0xFFFF) == action;
    return n;
  }
  std::vector<uint64_t> params(uint32_t index) { return guc.gt.writes_to(kSoftScratch0 + 4 * (1 + index)); }
  uint32_t copies(uint32_t flag) const {
    uint32_t n = 0;
    for (const FakeIntelUcGuc::Copy& c : guc.copies) n += (c.flags & flag) != 0;
    return n;
  }
  bool clean() {
    bool ok = true;
    for (const std::string& v : model.violations()) printf("  model: %s\n", v.c_str()), ok = false;
    for (const std::string& v : guc.violations()) printf("  guc: %s\n", v.c_str()), ok = false;
    for (const std::string& v : ggtt.violations()) printf("  ggtt: %s\n", v.c_str()), ok = false;
    if (forcewake.depth != 0) printf("  forcewake still held\n"), ok = false;
    return ok;
  }
};

const UcMmioReg* find(ArrayView<const UcMmioReg> list, uint32_t offset) {
  for (const UcMmioReg& r : list)
    if (r.offset == offset) return &r;
  return nullptr;
}

// --- Section 8 on Ice Lake: the whole load

void test_ice_lake_load() {
  Rig rig(0x8A52, 7);
  rig.add_files();
  IntelIclUc& uc = rig.make();
  CHECK(uc.state() == IclUcState::Off && !uc.huc_authenticated() && uc.huc_user_status() == -95);   // -EOPNOTSUPP
  // The platform the GuCHuC unit is given: Ice Lake, graphics and media 11.0, D0, the PCI identity.
  const UcPlatform& p = uc.platform();
  CHECK(p.platform == UcPlatformId::IceLake && p.graphics_ip == 1100 && p.media_ip == 1100 && p.graphics_stepping == 0x30);
  CHECK(p.pci_device == 0x8A52 && p.pci_revision == 7 && !p.discrete && !p.media_gt && p.has_render && p.compute_engines == 0);
  CHECK(uc_wa_22012773006(p) && uc_huc_auth_scheme(p) == UcHucAuthScheme::Guc && !uc_hwconfig_available(p));

  CHECK(uc.start() == IclUcState::Running && uc.state() == IclUcState::Running);
  UcGuc* guc = uc.guc();
  if (!guc) {
    const UcGucFailure& f = uc.failure();
    printf("FAILED: the load stopped at %s (boot load error %u, ct %u, ads %u, wopcm %u)\n", uc_guc_step_name(f.step),
           static_cast<unsigned>(f.boot.error), static_cast<unsigned>(f.ct), static_cast<unsigned>(f.ads), static_cast<unsigned>(f.wopcm));
    ++g_failed;
    return;
  }
  CHECK(guc && guc->phase() == UcGucPhase::Running && guc->loads() == 1);
  // The files of the document's table.
  CHECK(std::strcmp(guc->guc_firmware().name(), kIclGucFile) == 0 && std::strcmp(kIclGucFile, "i915/icl_guc_70.1.1.bin") == 0);
  CHECK(std::strcmp(guc->huc_firmware().name(), kIclHucFile) == 0 && std::strcmp(kIclHucFile, "i915/icl_huc_9.0.0.bin") == 0);
  // Two GuC uploads after two GuC resets (GDRST bit 3 on Gen11), the HuC before the GuC in the full load.
  CHECK(rig.guc.resets == 2 && rig.copies(0x10) == 2 && rig.copies(0x200) == 1);
  // The MMIO transport went through 0x190240 + 4n and the doorbell 0x1901F0 (the CT registration is made over it).
  CHECK(kGucScratch0 == kDocScratch0 && kGucDoorbell == kDocDoorbell && kGucScratchCount == 4);
  CHECK(!rig.guc.gt.writes_to(kDocScratch0).empty() && !rig.guc.gt.writes_to(kDocDoorbell).empty() && rig.guc.doorbells > 0);
  CHECK(rig.guc.gt.writes_to(0xC4C8).empty());   // (not the Gen9 doorbell, GuCHuC.md 5.1)
  CHECK(rig.model.enabled() && guc->ct().enabled());
  // The interrupt: 0x8000 << 16 in 0x190038, bit 31 unmasked in 0x1900E8.
  CHECK(kGucIntrEnable == kDocIntrEnable && kGucIntrMask == kDocIntrMask);
  CHECK(rig.guc.gt.writes_to(kDocIntrEnable).back() == (kIclGucToHost << 16) && (rig.guc.gt.peek(kDocIntrMask) & 0x80000000u) == 0);
  // The workaround word of the full load carries POLLCS (8: Wa_22012773006); the minimal load's has none.
  const std::vector<uint64_t> wa = rig.params(1);
  CHECK(wa.size() == 2 && wa[0] == 0 && (wa[1] & kPollcs) != 0);
  // The HuC was authenticated by the GuC: 0xC1DC bit 0.
  CHECK(rig.count(0x4000) == 1 && kHucLoadInfo == kDocHucStatus);
  CHECK(uc.huc_state() == UcFirmwareState::Running && uc.huc_authenticated() && uc.degraded() && !uc.degraded()->huc_auth);
  CHECK(uc.huc_user_status() == 1);   // I915_PARAM_HUC_STATUS: authenticated
  // No SLPC on Gen11 (the host runs RPS) and no engine-activity interface (xe's).
  CHECK(rig.count(0x3003) == 0 && rig.count(0x550C) == 0 && (guc->slpc() == nullptr || !guc->slpc()->running()));
  // Every object the GuC reads lies at or above the floor and below 0xFEE00000.
  bool inside = true;
  for (const FakeIntelUcGgtt::Block& b : rig.ggtt.blocks()) inside = inside && (!b.live || (b.ggtt >= guc->ggtt_floor() && b.ggtt + b.bytes <= kGucTopAddress));
  CHECK(inside && guc->ggtt_floor() >= 2u * 1024 * 1024 && icl_guc_ggtt_floor(rig.device) == guc->ggtt_floor());
  CHECK(rig.forcewake.gets == rig.forcewake.puts);
  CHECK(uc.start() == IclUcState::Running && guc->loads() == 1);   // twice: nothing happens
  CHECK(rig.clean());
  uc.stop();
  CHECK(uc.state() == IclUcState::Off && uc.guc() == nullptr && rig.ggtt.live() == 0 && rig.mmio_count(0x5507) == 1);
  uc.stop();   // idempotent
  for (uint32_t s = 0; s <= static_cast<uint32_t>(IclUcState::Failed); ++s) CHECK(uc_state_name(static_cast<IclUcState>(s))[0] != '?');
}

// --- 8.4: engines, save/restore lists, golden images, generic sysinfo

void test_engines_and_ads() {
  Rig rig(0x8A52, 7);
  rig.add_files();
  IntelIclUc& uc = rig.make();
  CHECK(uc.start() == IclUcState::Running);
  const UcAds& ads = uc.guc()->ads();
  // The render list: every 16.2 row that applies (masked ones flagged), then the 12 FORCE_TO_NONPRIV slots of each engine.
  const ArrayView<const UcMmioReg> render = uc.engine_registers(IclEngine::Rcs0);
  uint32_t rows = 0;
  for (const IclWorkaround& row : render_workarounds()) {
    if (!workaround_applies(row, rig.device)) continue;
    ++rows;
    const UcMmioReg* r = find(render, row.offset);
    CHECK(r != nullptr);
    if (r) CHECK(((r->flags & kUcRegMasked) != 0) == ((row.flags & kWaMasked) != 0));
    if (r && (row.flags & kWaMulticast)) CHECK((r->flags & kUcRegSteeringNeeded) != 0);
  }
  CHECK(render.size() == rows + 12);
  const uint32_t bases[kIclEngineCount] = {0x2000, 0x22000, 0x1C0000, 0x1D0000, 0x1C8000};
  for (uint32_t i = 0; i < kIclEngineCount; ++i) {
    const ArrayView<const UcMmioReg> list = uc.engine_registers(static_cast<IclEngine>(i));
    for (uint32_t slot = 0; slot < 12; ++slot) CHECK(find(list, bases[i] + 0x4D0 + 4 * slot) != nullptr);
    if (i != 0) CHECK(list.size() == 12);
  }
  // The golden images are the GT's default images, one per class: render 14 pages, the others 2.
  const ByteView render_golden = ads.golden_context(kUcClassRender);
  CHECK(render_golden.size() == 14 * 4096 && render_golden[0] == 0x30 && render_golden[14 * 4096 - 1] == 0x30);
  CHECK(ads.golden_context(kUcClassCopy).size() == 2 * 4096 && ads.golden_context(kUcClassCopy)[5] == 0x31);
  CHECK(ads.golden_context(kUcClassVideoDecode).size() == 2 * 4096 && ads.golden_context(kUcClassVideoDecode)[5] == 0x32);   // VCS0's
  CHECK(ads.golden_context(kUcClassVideoEnhance).size() == 2 * 4096 && ads.golden_context(kUcClassVideoEnhance)[5] == 0x34);
  CHECK(ads.golden_context(kUcClassCompute).empty());
  // generic_gt_sysinfo: one slice, SFC on the even logical VDBOX (VCS0 only).
  CHECK(uc_vdbox_sfc_mask(uc.platform(), 0b101, 0) == 0b001);
  CHECK(rig.clean());
}

// Ice Lake with VCS0 fused off: VCS2 is the only VDBOX (logical 0); the video golden image is VCS2's.
void test_fused_vdbox() {
  Rig rig(0x8A52, 7, /*VCS0 disabled*/ 1u << 0);
  CHECK(!rig.topology.has(IclEngine::Vcs0) && rig.topology.has(IclEngine::Vcs2));
  rig.add_files();
  IntelIclUc& uc = rig.make();
  CHECK(uc.start() == IclUcState::Running);
  CHECK(uc.engine_registers(IclEngine::Vcs0).empty() && uc.engine_registers(IclEngine::Vcs2).size() == 12);
  CHECK(uc.guc()->ads().golden_context(kUcClassVideoDecode)[0] == 0x33);
  CHECK(rig.clean());
}

// --- Elkhart Lake: its own files, A0 stepping

void test_elkhart_lake() {
  Rig rig(0x4551, 0);
  rig.add_files();
  IntelIclUc& uc = rig.make();
  CHECK(uc.platform().platform == UcPlatformId::ElkhartLake && uc.platform().graphics_stepping == kSteppingA0);
  CHECK(uc.start() == IclUcState::Running);
  CHECK(std::strcmp(uc.guc()->guc_firmware().name(), "i915/ehl_guc_70.1.1.bin") == 0 && std::strcmp(kEhlGucFile, "i915/ehl_guc_70.1.1.bin") == 0);
  CHECK(std::strcmp(uc.guc()->huc_firmware().name(), "i915/ehl_huc_9.0.0.bin") == 0 && std::strcmp(kEhlHucFile, "i915/ehl_huc_9.0.0.bin") == 0);
  CHECK(uc.engine_registers(IclEngine::Vcs2).empty() && uc.huc_authenticated());
  CHECK(rig.clean());
  // Jasper Lake shares the Elkhart Lake files.
  IclDevice jsl = device_of(0x4E71, 1);
  CHECK(make_icl_uc_platform(jsl).platform == UcPlatformId::JasperLake && make_icl_uc_platform(jsl).graphics_stepping == kSteppingB0);
}

// --- Interrupts, events, the log, resets

void test_events_and_reset() {
  Rig rig(0x8A52, 7);
  rig.add_files();
  IntelIclUc& uc = rig.make();
  CHECK(uc.start() == IclUcState::Running);
  // A submission event: this unit does not use GuC submission; counted.
  CHECK(rig.model.post(FakeIntelUcCtGuc::event(0x1002, {5, 1})));
  uc.interrupt(hardware::intel_uc::kGucIntrGuc2Host);
  CHECK(uc.unexpected_events() == 1);
  // A log event: flushed by the thread half's service(), not on the receive path.
  CHECK(rig.model.post(FakeIntelUcCtGuc::event(0x8003, {})));
  uc.interrupt(hardware::intel_uc::kGucIntrGuc2Host);
  CHECK(uc.guc()->log().flush_pending());
  uc.service();
  CHECK(!uc.guc()->log().flush_pending());
  uc.service();   // nothing pending: nothing done
  // A refused fast request is counted.
  CHECK(rig.model.post(FakeIntelUcCtGuc::reply_failure(0x8000 | 9, 0x30, 0)));
  uc.interrupt(hardware::intel_uc::kGucIntrGuc2Host);
  CHECK(uc.refused_requests() == 1);
  // A crash: the host is asked once for a full GT reset, however many reports follow.
  CHECK(rig.model.post(FakeIntelUcCtGuc::event(0x8004, {})));
  CHECK(rig.model.post(FakeIntelUcCtGuc::event(0x8005, {})));
  uc.interrupt(hardware::intel_uc::kGucIntrGuc2Host);
  uc.interrupt(hardware::intel_uc::kGucIntrFatalError);
  CHECK(rig.host.resets == 1 && uc.resets_asked() >= 1);
  // Nobody but the GT may reset it: a recover() of the GuC's own is refused (the GT reset step fails).
  CHECK(uc.guc()->recover() == UcGucError::Owner && uc.guc()->failure().step == UcGucStep::GtReset);
  // The GT's full reset took the GuC and the HuC's authentication with it; after_gt_reset() loads both again.
  rig.guc.gt.write32(0x941C, 0x1u | 1u << 3);
  rig.guc.gt.poke(kDocHucStatus, 0);
  const uint64_t ads = uc.guc()->ads().ggtt();
  CHECK(uc.after_gt_reset() == IclUcState::Running && uc.reloads() == 1);
  CHECK(uc.guc()->loads() == 2 && uc.guc()->ads().ggtt() == ads && uc.guc()->ads().golden_context(kUcClassRender)[3] == 0x30);
  CHECK(uc.huc_authenticated() && rig.count(0x4000) == 2);
  // A new reset may be asked after the reload.
  uc.interrupt(hardware::intel_uc::kGucIntrFatalError);
  CHECK(rig.host.resets == 2);
  CHECK(uc.after_gt_reset() == IclUcState::Running);
  CHECK(rig.clean());
}

// --- 15.3 suspend and resume

void test_suspend_resume() {
  Rig rig(0x8A52, 7);
  rig.add_files();
  IntelIclUc& uc = rig.make();
  CHECK(uc.start() == IclUcState::Running);
  uc.suspend();
  CHECK(rig.mmio_count(0x5507) == 1 && uc.guc()->phase() == UcGucPhase::Suspended && !uc.huc_authenticated());
  CHECK(rig.guc.gt.peek(kDocIntrEnable) == 0 && rig.guc.gt.peek(kDocIntrMask) == 0xFFFFFFFFu);
  rig.guc.gt.poke(kDocHucStatus, 0);   // the GT lost power
  CHECK(uc.resume() == IclUcState::Running && uc.guc()->loads() == 2 && uc.huc_authenticated());
  CHECK(rig.guc.gt.peek(kDocIntrEnable) == 0x80000000u);
  // A load that fails on resume: the GT runs on without the GuC, everything given back.
  uc.suspend();
  rig.guc.boot_ukernel = 0x20;   // anything but "ready"
  CHECK(uc.resume() == IclUcState::Failed && uc.guc() == nullptr && rig.ggtt.live() == 0);
  CHECK(uc.failure().step == UcGucStep::Boot);
  CHECK(uc.resume() == IclUcState::Failed);   // nothing left to resume
  uc.suspend();
  CHECK(rig.clean());
}

// --- What the GT runs without

void test_without() {
  {
    // Not wanted: start() does nothing.
    Rig rig(0x8A52, 7);
    rig.add_files();
    rig.options.load = false;
    IntelIclUc& uc = rig.make();
    CHECK(uc.start() == IclUcState::Off && rig.guc.resets == 0 && rig.ggtt.allocations() == 0);
  }
  {
    // No firmware source (no file system yet): Missing, the hardware untouched.
    Rig rig(0x8A52, 7);
    rig.no_source = true;
    IntelIclUc& uc = rig.make();
    CHECK(uc.start() == IclUcState::Missing && uc.failure().step == UcGucStep::Fetch && rig.guc.resets == 0 && uc.huc_user_status() == -65);
    CHECK(rig.guc.gt.writes_to(kDocIntrEnable).empty() && rig.ggtt.live() == 0);
  }
  {
    // No GuC file: Missing, nothing kept; a later start() with the file works.
    Rig rig(0x8A52, 7);
    IntelIclUc& uc = rig.make();
    CHECK(uc.start() == IclUcState::Missing && uc.guc() == nullptr && rig.ggtt.live() == 0 && rig.guc.resets == 0);
    rig.add_files();
    rig.source = MemoryFirmwareSource(ArrayView<const MemoryFirmwareSource::Image>(rig.files.images.data(), rig.files.images.size()));
    CHECK(uc.start() == IclUcState::Running);
    CHECK(rig.clean());
  }
  {
    // A GuC file of another version (8 names exact versions): refused, Failed.
    Rig rig(0x8A52, 7);
    CssSpec spec;
    spec.release = (70u << 16) | (2u << 8);
    rig.files.add("i915/icl_guc_70.1.1.bin", make_css(spec));
    IntelIclUc& uc = rig.make();
    const IclUcState state = uc.start();
    CHECK((state == IclUcState::Failed || state == IclUcState::Missing) && uc.guc() == nullptr && rig.ggtt.live() == 0);
    CHECK(rig.guc.resets == 0);
  }
  {
    // The GuC alone (no HuC wanted): no HuC copy, no authentication.
    Rig rig(0x8A52, 7);
    rig.add_files();
    rig.options.huc = false;
    IntelIclUc& uc = rig.make();
    CHECK(uc.start() == IclUcState::Running && rig.copies(0x200) == 0 && rig.count(0x4000) == 0 && !uc.huc_authenticated());
    CHECK(uc.huc_state() != UcFirmwareState::Running && uc.huc_user_status() == -95);   // disabled: -EOPNOTSUPP
    CHECK(rig.clean());
  }
  {
    // No HuC file: the GuC runs alone.
    Rig rig(0x8A52, 7);
    rig.add_files(false);
    IntelIclUc& uc = rig.make();
    CHECK(uc.start() == IclUcState::Running && uc.huc_state() == UcFirmwareState::Missing && !uc.huc_authenticated());
    CHECK(uc.huc_user_status() == -65);   // -ENOPKG
  }
  {
    // The GuC does not authenticate the HuC: running, degraded, bit 0 clear.
    Rig rig(0x8A52, 7);
    rig.add_files();
    rig.huc_auth_sets_bit = false;
    IntelIclUc& uc = rig.make();
    CHECK(uc.start() == IclUcState::Running && uc.degraded()->huc_auth && !uc.huc_authenticated());
  }
  {
    // The boot ROM refuses the image (a bad signature): Failed at the minimal boot, nothing kept.
    Rig rig(0x8A52, 7);
    rig.add_files();
    rig.guc.memory = [&rig](uint64_t address, uint64_t bytes) -> const uint8_t* {
      const uint8_t* p = rig.ggtt.at(address, bytes);
      return bytes == 256 ? nullptr : p;   // the signature cannot be read
    };
    IntelIclUc& uc = rig.make();
    CHECK(uc.start() == IclUcState::Failed && uc.failure().step == UcGucStep::MinimalBoot && rig.ggtt.live() == 0);
    CHECK(uc.huc_user_status() == -5);   // the HuC went with the GuC: -EIO
  }
  {
    // The GuC's reset never completes (GDRST bit 3 stays set).
    Rig rig(0x8A52, 7);
    rig.add_files();
    rig.guc.reset_sticks = true;
    IntelIclUc& uc = rig.make();
    CHECK(uc.start() == IclUcState::Failed && rig.ggtt.live() == 0);
  }
  {
    // Forcewake cannot be taken.
    Rig rig(0x8A52, 7);
    rig.add_files();
    rig.forcewake.refuse = true;
    IntelIclUc& uc = rig.make();
    CHECK(uc.start() == IclUcState::Failed && rig.ggtt.live() == 0);
  }
  {
    // The GT has no default image to give (the golden contexts cannot be recorded): Failed at that step.
    Rig rig(0x8A52, 7);
    rig.add_files();
    rig.host.images[0].resize(4096);
    IntelIclUc& uc = rig.make();
    CHECK(uc.start() == IclUcState::Failed && uc.failure().step == UcGucStep::Golden && rig.ggtt.live() == 0);
  }
  // Out of GGTT memory at every allocation of the load: Failed (or OutOfMemory's Failed), never a leak.
  for (int n = 0; n < 16; ++n) {
    Rig rig(0x8A52, 7);
    rig.add_files();
    rig.ggtt.fail_after(n);
    IntelIclUc& uc = rig.make();
    const IclUcState state = uc.start();
    if (state == IclUcState::Running) {
      uc.stop();
      break;
    }
    CHECK(state == IclUcState::Failed && rig.ggtt.live() == 0 && rig.forcewake.depth == 0);
  }
}

}  // namespace

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  test_ice_lake_load();
  test_engines_and_ads();
  test_fused_vdbox();
  test_elkhart_lake();
  test_events_and_reset();
  test_suspend_resume();
  test_without();
  if (g_failed) {
    printf("IntelIclUcTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("IntelIclUcTest: all passed\n");
  return 0;
}
