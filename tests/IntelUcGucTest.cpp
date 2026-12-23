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

// The GuC of a GT as a whole (GuCHuC/IntelUcGuc, docs/Hardware/Intel/GuCHuC.md 7.1, 15.3) against a GuC model made of the shim model
// (boot ROM, DMA, GDRST: tests/FakeIntelUcGuc.hpp), the CT model (tests/FakeIntelUcCtGuc.hpp), an SLPC and HuC model in this file, and on
// Meteor Lake the GSC model (tests/FakeIntelUcGsc.hpp). Checks the order of 7.1 (minimal load with the minimal ADS and minimal parameters,
// discovery, sanitize, full load with the HuC first), event routing, crash and fatal-error resets, recover(), suspend/resume with
// CLIENT_SOFT_RESET, runtime suspend with the GuC kept, unload, the degraded paths (HuC DMA, HuC authentication, SLPC), every init
// failure (files, boot, discovery, golden contexts, CT, forcewake, GGTT memory at every allocation), the hwconfig table on Lunar Lake, the
// main GAM controller queues on Xe3p, and several threads sending while the GuC is runtime-suspended and resumed underneath them.
#include <stdint.h>
#include <stdio.h>
#include <atomic>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeIntelUcCtGuc.hpp"
#include "FakeIntelUcGgtt.hpp"
#include "FakeIntelUcGsc.hpp"
#include "FakeIntelUcGuc.hpp"
#include "FakeIntelUcImages.hpp"
#include "FakeIntelUcRealTime.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcGuc.hpp"

using namespace hardware::intel_uc;
using namespace drivertest;
using hardware::driver::MemoryFirmwareSource;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

using Message = FakeIntelUcCtGuc::Message;
using Dwords = std::vector<uint32_t>;

// Offsets typed in from GuCHuC.md 5.1, 5.4 and 15.1.
constexpr uint32_t kGdrst = 0x941C, kSoftScratch0 = 0xC180, kHucLoadInfo = 0xC1DC, kSgIntrEnable = 0x190038, kSgIntrMask = 0x1900E8;
constexpr uint32_t kRpStateCap = 0x145998, kFreqInfoRec = 0x145EF0, kMtlRpStateCap = 0x138000, kMtlRpe = 0x13800C, kMtlMediaCap = 0x138020,
                   kMtlMediaRpe = 0x13802C, kRpnswreq = 0xA008, kMainGamctrlMode = 0xEF00;

UcPlatform platform(UcPlatformId id, uint16_t graphics, uint16_t media, bool media_gt = false) {
  UcPlatform p;
  p.platform = id;
  p.graphics_ip = graphics;
  p.media_ip = media;
  p.media_gt = media_gt;
  return p;
}
const UcPlatform kTgl = platform(UcPlatformId::TigerLake, 1200, 1200);
const UcPlatform kMtlMedia = platform(UcPlatformId::MeteorLake, 1270, 1300, true);
const UcPlatform kLnl = platform(UcPlatformId::LunarLake, 2004, 2000);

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

struct Owner final : IUcGucOwner {
  std::mutex mutex;
  FakeIntelUcGuc* guc = nullptr;
  bool fail_discover = false, fail_golden = false, fail_reset = false;
  int discovers = 0, goldens = 0, resets = 0, restarted = 0, gsc_ready = 0, log_work = 0, fast_failures = 0;
  std::vector<UcGucResetCause> causes;
  std::vector<uint16_t> events;
  std::vector<uint8_t> hwconfig;
  UcAdsEngine engines[2];
  uint8_t golden_byte = 0xA5;

  bool discover(ConstByteView table, UcGucGtDescription* out) override {
    std::lock_guard<std::mutex> guard(mutex);
    ++discovers;
    hwconfig.assign(table.begin(), table.end());
    engines[0].guc_class = kUcClassRender, engines[0].mmio_base = 0x2000;
    engines[1].guc_class = kUcClassCopy, engines[1].mmio_base = 0x22000;
    out->ads.engines = ArrayView<const UcAdsEngine>(engines, 2);
    out->ads.golden[kUcClassRender] = UcAdsGolden{0x3000, 0x1000};
    return !fail_discover;
  }
  bool record_golden_contexts(UcAds& ads) override {
    std::lock_guard<std::mutex> guard(mutex);
    ++goldens;
    const ByteView image = ads.golden_context(kUcClassRender);
    for (uint8_t& b : image) b = golden_byte;
    ads.golden_written(kUcClassRender);
    return !fail_golden && image.size() == 0x3000;
  }
  bool reset_gt() override {
    std::lock_guard<std::mutex> guard(mutex);
    ++resets;
    if (fail_reset) return false;
    // A full GT reset: every domain, the GuC among them; the HuC's authentication is gone with it.
    guc->gt.write32(kGdrst, 0x1u | 1u << 3);
    guc->gt.poke(kHucLoadInfo, 0);
    return true;
  }
  void guc_restarted() override {
    std::lock_guard<std::mutex> guard(mutex);
    ++restarted;
  }
  void reset_requested(UcGucResetCause cause) override {
    std::lock_guard<std::mutex> guard(mutex);
    causes.push_back(cause);
  }
  void on_guc_event(uint16_t action, uint32_t, ArrayView<const uint32_t>) override {
    std::lock_guard<std::mutex> guard(mutex);
    events.push_back(action);
  }
  void on_fast_request_failed(uint16_t, uint16_t, uint16_t, uint16_t) override {
    std::lock_guard<std::mutex> guard(mutex);
    ++fast_failures;
  }
  void log_work_ready() override {
    std::lock_guard<std::mutex> guard(mutex);
    ++log_work;
  }
  void gsc_load_ready() override {
    std::lock_guard<std::mutex> guard(mutex);
    ++gsc_ready;
  }
  std::vector<UcGucResetCause> reset_causes() {
    std::lock_guard<std::mutex> guard(mutex);
    return causes;
  }
};

struct Rig {
  FakeDriverTime time;
  FakeIntelUcHybridTime hybrid{time};
  FakeIntelUcGuc guc;
  FakeIntelUcGgtt ggtt;
  FakeIntelUcCtGuc model;
  DmaArena arena;
  Forcewake forcewake;
  Owner owner;
  Files files;
  UcPlatform p;
  MemoryFirmwareSource source{ArrayView<const MemoryFirmwareSource::Image>()};
  UcGucOptions options;
  Optional<UcGuc> uc;
  // GuC model state.
  std::mutex mutex;
  std::vector<Dwords> sent;           // CT messages, HXG header first
  std::vector<Dwords> mmio_requests;  // MMIO requests other than the CT ones
  uint64_t slpc_shared = 0;
  bool slpc_runs = true, huc_auth_sets_bit = true, soft_reset_answers = true;
  std::vector<uint32_t> hwconfig_table;

  explicit Rig(const UcPlatform& platform_, bool real_clock = false)
      : guc(time, false, platform_.media_gt), model(guc, ggtt), p(platform_), real_clock_(real_clock) {
    owner.guc = &guc;
    guc.memory = [this](uint64_t address, uint64_t bytes) -> const uint8_t* { return ggtt.at(address, bytes); };
    guc.gt.poke(FakeIntelUcGuc::kPmintrmsk, 0x201);
    // Fused limits: Tiger Lake RP0 1350, RP1 1000, RPn 300, RPe 350; Meteor Lake and later RP0 2250, RPn 300, RPe 1000.
    guc.gt.poke(kRpStateCap, 27u | 20u << 8 | 6u << 16);
    guc.gt.poke(kFreqInfoRec, 7u << 8 | 26u << 16);
    guc.gt.poke(kMtlRpStateCap, 135u | 18u << 16);
    guc.gt.poke(kMtlRpe, 60);
    guc.gt.poke(kMtlMediaCap, 75u | 12u << 16);
    guc.gt.poke(kMtlMediaRpe, 30);
    model.on_message = [this](const Message& m) { return handle(m); };
    model.other_mmio = [this](const Dwords& r) { return other_mmio(r); };
    options.log.crash_bytes = 16 * 1024;
    options.log.event_bytes = 64 * 1024;
    options.log.capture_bytes = 1024 * 1024;
  }

  // The usual files for this platform.
  void add_files() {
    UcFirmware probe(arena, UcFirmwareKind::Guc);
    probe.select(p, false);
    if (probe.name()) files.add(probe.name(), make_css());
    UcFirmware huc(arena, UcFirmwareKind::Huc);
    huc.select(p, false);
    if (huc.name()) {
      CssSpec spec;
      spec.release = (7u << 16) | (9u << 8) | 3;
      files.add(huc.name(), huc.candidates().huc_css_inside_cpd ? make_huc_cpd() : make_css(spec));
    }
    UcFirmware gsc(arena, UcFirmwareKind::Gsc);
    gsc.select(p, false);
    if (gsc.name()) files.add(gsc.name(), make_gsc());
  }
  UcGuc& make() {
    source = MemoryFirmwareSource(ArrayView<const MemoryFirmwareSource::Image>(files.images.data(), files.images.size()));
    UcGucResources r;
    r.gt = &guc.gt;
    r.time = real_clock_ ? static_cast<hardware::driver::ITimeSource*>(&hybrid) : &time;
    r.allocator = &arena;
    r.ggtt = &ggtt;
    r.forcewake = &forcewake;
    r.firmware = &source;
    return uc.emplace(r, owner, p, options);
  }

  uint32_t* slpc_word(uint32_t offset) { return reinterpret_cast<uint32_t*>(ggtt.at(slpc_shared + offset, 4)); }
  std::vector<Message> handle(const Message& m) {
    {
      std::lock_guard<std::mutex> guard(mutex);
      sent.push_back(m.hxg);
    }
    const uint32_t action = m.hxg[0] & 0xFFFF, type = m.hxg[0] >> 28 & 7;
    std::vector<Message> out;
    if (action == 0x3003) {   // SLPC
      const uint32_t event = m.hxg[1] >> 8;
      if (event == 0) {
        slpc_shared = m.hxg[2];
        if (slpc_runs)
          if (uint32_t* w = slpc_word(4)) __atomic_store_n(w, 3u, __ATOMIC_RELEASE);
      } else if (event == 5) {
        if (uint32_t* w = slpc_word(132)) *w = ((50u * 3 + 25) / 50) | ((300u * 3 + 25) / 50) << 8;   // max 50, min 300 MHz
      }
    } else if (action == 0x4000 && huc_auth_sets_bit) {
      guc.gt.poke_bits(kHucLoadInfo, 1);
    }
    if (type == 0) out.push_back(FakeIntelUcCtGuc::reply_success(m.fence, 0));
    return out;
  }
  Dwords other_mmio(const Dwords& r) {
    {
      std::lock_guard<std::mutex> guard(mutex);
      mmio_requests.push_back(r);
    }
    const uint32_t action = r[0] & 0xFFFF;
    if (action == 0x5507) return soft_reset_answers ? Dwords{FakeIntelUcCtGuc::kSuccess} : Dwords{};
    if (action == 0x4100) {
      const uint32_t size = static_cast<uint32_t>(hwconfig_table.size() * 4);
      if (r[1] == 0 && r[2] == 0 && r[3] == 0) return {FakeIntelUcCtGuc::kSuccess | size};
      uint8_t* memory = ggtt.at(r[1] | uint64_t{r[2]} << 32, r[3]);
      if (!memory) return {FakeIntelUcCtGuc::kFailure | 1};
      std::memcpy(memory, hwconfig_table.data(), r[3] < size ? r[3] : size);
      return {FakeIntelUcCtGuc::kSuccess | r[3]};
    }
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
  // The boot parameter `index` (SOFT_SCRATCH(1 + index)) of every upload so far.
  std::vector<uint64_t> params(uint32_t index) { return guc.gt.writes_to(kSoftScratch0 + 4 * (1 + index)); }
  uint32_t huc_copies() const {
    uint32_t n = 0;
    for (const FakeIntelUcGuc::Copy& c : guc.copies) n += (c.flags & 0x200) != 0;
    return n;
  }
  uint32_t guc_copies() const {
    uint32_t n = 0;
    for (const FakeIntelUcGuc::Copy& c : guc.copies) n += (c.flags & 0x10) != 0;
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

 private:
  bool real_clock_;
};

// --- 7.1 on Tiger Lake

void test_bring_up() {
  Rig rig(kTgl);
  rig.add_files();
  UcGuc& uc = rig.make();
  CHECK(uc.phase() == UcGucPhase::Off);
  CHECK(uc.init() == UcGucError::Ok);
  CHECK(uc.phase() == UcGucPhase::Running && uc.loads() == 1 && uc.failure().step == UcGucStep::None);
  const UcGucDegraded& d = uc.degraded();
  CHECK(!d.huc_upload && !d.huc_auth && !d.slpc && !d.gucrc && !d.activity);
  // Two uploads, each after a GuC reset: the minimal one without the HuC, the full one with the HuC first.
  CHECK(rig.guc.resets == 2 && rig.guc_copies() == 2 && rig.huc_copies() == 1);
  CHECK(rig.guc.copies.size() == 3 && (rig.guc.copies[0].flags & 0x10) && (rig.guc.copies[1].flags & 0x200) && (rig.guc.copies[2].flags & 0x10));
  // Boot parameters: the minimal ADS with feature and workaround words 0, then the full ADS with SLPC on.
  const std::vector<uint64_t> ads = rig.params(4), feature = rig.params(2), wa = rig.params(1);
  CHECK(ads.size() == 2 && ads[0] != ads[1] && ads[1] == ((uc.ads().ggtt() >> 12) << 1));
  CHECK(feature.size() == 2 && feature[0] == 0 && (feature[1] & (1u << 2)) && (feature[1] & (1u << 4)));
  CHECK(wa.size() == 2 && wa[0] == 0);
  CHECK(rig.params(0).size() == 2 && rig.params(0)[0] != 0 && rig.params(0)[0] == rig.params(0)[1]);   // the same log both times
  // CT registered after each boot; the minimal ADS is gone, the full one holds the owner's golden image.
  CHECK(rig.model.control_calls(1) == 2 && rig.model.enabled() && uc.ct().enabled());
  CHECK(!uc.ads().minimal() && uc.ads().golden_context(kUcClassRender).size() == 0x3000 && uc.ads().golden_context(kUcClassRender)[17] == 0xA5);
  CHECK(rig.owner.discovers == 1 && rig.owner.goldens == 1 && rig.owner.restarted == 0 && rig.owner.gsc_ready == 0);
  CHECK(rig.owner.hwconfig.empty());   // Tiger Lake has no table
  // The interrupt: enable in the upper half, the primary GT's bit unmasked.
  CHECK(rig.guc.gt.writes_to(kSgIntrEnable).back() == 0x80000000u && (rig.guc.gt.peek(kSgIntrMask) & 0x80000000u) == 0);
  // SLPC started and RC handed over; engine activity registered; the HuC authenticated by the GuC.
  CHECK(uc.slpc() && uc.slpc()->running() && rig.count(0x3004) == 1 && rig.count(0x550C) == 1);
  CHECK(rig.count(0x4000) == 1 && uc.huc_firmware().state() == UcFirmwareState::Running && uc.guc_firmware().state() == UcFirmwareState::Running);
  CHECK(uc.wopcm().huc_loading_agent && uc.fused() && uc.fused()->rp0_mhz == 1350);
  // Everything the GuC reads is at or above the floor.
  bool above = true;
  for (const FakeIntelUcGgtt::Block& b : rig.ggtt.blocks()) above = above && (!b.live || b.ggtt >= uc.ggtt_floor());
  CHECK(above && uc.ggtt_floor() >= uc.wopcm().wopcm_size);
  CHECK(rig.forcewake.gets == rig.forcewake.puts);
  // init() twice: refused.
  CHECK(uc.init() == UcGucError::WrongPhase);
  CHECK(rig.clean());
  uc.unload();
  CHECK(uc.phase() == UcGucPhase::Off && rig.ggtt.live() == 0);
  // The unload frequency request: min(cap, RPe) = 350 MHz = ratio 21.
  CHECK(!rig.guc.gt.writes_to(kRpnswreq).empty() && (rig.guc.gt.writes_to(kRpnswreq).back() >> 23) == 21);
  for (uint32_t s = 0; s <= static_cast<uint32_t>(UcGucStep::CtStop); ++s) CHECK(uc_guc_step_name(static_cast<UcGucStep>(s))[0] != '?');
  for (uint32_t e = 0; e <= static_cast<uint32_t>(UcGucError::Busy); ++e) CHECK(uc_guc_error_name(static_cast<UcGucError>(e))[0] != '?');
  for (uint32_t s = 0; s <= static_cast<uint32_t>(UcGucPhase::Failed); ++s) CHECK(uc_guc_phase_name(static_cast<UcGucPhase>(s))[0] != '?');
}

// --- Events and resets

void test_events_and_recover() {
  Rig rig(kTgl);
  rig.add_files();
  UcGuc& uc = rig.make();
  CHECK(uc.init() == UcGucError::Ok);
  // Submission events go to the owner; log events stay with the log and wake its worker.
  CHECK(rig.model.post(FakeIntelUcCtGuc::event(0x1002, {5, 1})));
  CHECK(rig.model.post(FakeIntelUcCtGuc::event(0x8003, {})));
  uc.handle_interrupt(kGucIntrGuc2Host);
  CHECK(rig.owner.events == std::vector<uint16_t>({0x1002}) && rig.owner.log_work == 1 && uc.log().flush_pending());
  // A crash: one reset request, however many reports follow.
  CHECK(rig.model.post(FakeIntelUcCtGuc::event(0x8004, {})));
  CHECK(rig.model.post(FakeIntelUcCtGuc::event(0x8005, {})));
  uc.handle_interrupt(kGucIntrGuc2Host | kGucIntrFatalError);
  CHECK(rig.owner.reset_causes() == std::vector<UcGucResetCause>({UcGucResetCause::Crash}));
  // recover(): the owner's GT reset, then 7.1 step 6 again; the golden image stays, the contexts are the owner's to re-register.
  const uint64_t ads_ggtt = uc.ads().ggtt();
  CHECK(uc.recover() == UcGucError::Ok);
  CHECK(uc.phase() == UcGucPhase::Running && uc.loads() == 2 && rig.owner.resets == 1 && rig.owner.restarted == 1 && rig.owner.goldens == 1);
  CHECK(uc.ads().ggtt() == ads_ggtt && uc.ads().golden_context(kUcClassRender)[0] == 0xA5);
  CHECK(rig.huc_copies() == 2 && rig.count(0x4000) == 2 && uc.huc_firmware().state() == UcFirmwareState::Running);
  CHECK(rig.model.control_calls(1) == 3 && rig.count(0x550C) == 2);
  // After a reload a new request may be made again; a fatal error asks once.
  uc.handle_interrupt(kGucIntrFatalError);
  uc.handle_interrupt(kGucIntrFatalError);
  CHECK(rig.owner.reset_causes().size() == 2 && rig.owner.reset_causes()[1] == UcGucResetCause::FatalError);
  CHECK(uc.recover() == UcGucError::Ok);
  // A broken channel: the owner is asked to reset.
  rig.model.post_raw({0x0000F001, 0x12345678});   // format 15: not HXG
  uc.handle_interrupt(kGucIntrGuc2Host);
  CHECK(uc.ct().broken() && rig.owner.reset_causes().back() == UcGucResetCause::CtBroken);
  CHECK(uc.recover() == UcGucError::Ok && !uc.ct().broken());
  // SOFT_SCRATCH(15) crash bit while polling: a reset request, and the bit is cleared.
  rig.guc.gt.poke(kSoftScratch0 + 4 * 15, 1u << 1);
  uc.poll_scratch();
  CHECK(rig.owner.reset_causes().back() == UcGucResetCause::Crash && (rig.guc.gt.peek(kSoftScratch0 + 4 * 15) & 2) == 0);
  // A refused fast request reaches the owner.
  CHECK(rig.model.post(FakeIntelUcCtGuc::reply_failure(0x8000 | 77, 0x30, 0)));
  uc.handle_interrupt(kGucIntrGuc2Host);
  CHECK(rig.owner.fast_failures == 1);
  // The owner's GT reset fails: the GuC is Failed; a later recover() works.
  rig.owner.fail_reset = true;
  CHECK(uc.recover() == UcGucError::Owner && uc.phase() == UcGucPhase::Failed && uc.failure().step == UcGucStep::GtReset);
  CHECK(!uc.ct().enabled());
  rig.owner.fail_reset = false;
  CHECK(uc.recover() == UcGucError::Ok && uc.phase() == UcGucPhase::Running);
  CHECK(rig.clean());
}

// --- 15.3 suspend and resume

void test_suspend_resume() {
  Rig rig(kTgl);
  rig.add_files();
  UcGuc& uc = rig.make();
  CHECK(uc.resume() == UcGucError::WrongPhase && uc.recover() == UcGucError::WrongPhase);   // nothing loaded yet
  CHECK(uc.suspend() == UcGucError::WrongPhase);
  CHECK(uc.init() == UcGucError::Ok);
  CHECK(uc.resume() == UcGucError::WrongPhase);
  // A completion still due: suspend waits for it (it comes 300 ms later).
  const Dwords mode = {hxg_request(HxgType::FastRequest, 0x1001), 9, 1};
  CHECK(uc.ct().send_fast(ArrayView<const uint32_t>(mode.data(), mode.size()), 4) == UcCtStatus::Ok);
  rig.model.post_later(300'000, FakeIntelUcCtGuc::event(0x1002, {9, 1}));
  const uint64_t t0 = rig.time.now_us();
  CHECK(uc.suspend() == UcGucError::Ok);
  const uint64_t waited = rig.time.now_us() - t0;
  CHECK(waited >= 300'000 && waited < 1'000'000);
  CHECK(uc.phase() == UcGucPhase::Suspended && rig.mmio_count(0x5507) == 1 && !uc.ct().enabled());
  CHECK(rig.owner.events.size() == 1 && rig.owner.events[0] == 0x1002);
  CHECK(uc.guc_firmware().state() == UcFirmwareState::Loadable && uc.huc_firmware().state() == UcFirmwareState::Loadable);
  CHECK(rig.guc.gt.peek(kSgIntrEnable) == 0 && rig.guc.gt.peek(kSgIntrMask) == 0xFFFFFFFFu);
  CHECK(uc.suspend() == UcGucError::Ok);   // already suspended
  CHECK(uc.runtime_suspend() == UcGucError::WrongPhase);
  CHECK(uc.resume() == UcGucError::Ok);
  CHECK(uc.phase() == UcGucPhase::Running && rig.owner.restarted == 1 && rig.owner.resets == 0 && uc.loads() == 2);
  // A completion that never comes: suspend gives up after 1 s and soft-resets anyway.
  CHECK(uc.ct().send_fast(ArrayView<const uint32_t>(mode.data(), mode.size()), 4) == UcCtStatus::Ok);
  const uint64_t t1 = rig.time.now_us();
  CHECK(uc.suspend() == UcGucError::Ok && rig.time.now_us() - t1 >= kCtResponseTimeoutUs);
  // The GuC does not answer CLIENT_SOFT_RESET: reported, still suspended, and resume() reloads it.
  CHECK(uc.resume() == UcGucError::Ok);
  rig.soft_reset_answers = false;
  CHECK(uc.suspend() == UcGucError::Transport && uc.phase() == UcGucPhase::Suspended && uc.failure().step == UcGucStep::SoftReset);
  CHECK(uc.failure().mmio == UcMmioStatus::Lost);
  rig.soft_reset_answers = true;
  CHECK(uc.resume() == UcGucError::Ok && uc.phase() == UcGucPhase::Running);
  CHECK(rig.clean());
  uc.unload();
  CHECK(rig.ggtt.live() == 0);
}

// --- 15.3 runtime suspend with the GuC kept

void test_runtime_suspend() {
  Rig rig(kTgl);
  rig.add_files();
  UcGuc& uc = rig.make();
  CHECK(uc.runtime_suspend() == UcGucError::WrongPhase && uc.runtime_resume() == UcGucError::WrongPhase);
  CHECK(uc.init() == UcGucError::Ok);
  CHECK(uc.runtime_resume() == UcGucError::Ok);   // already running
  // Outstanding work: Busy, nothing changed.
  const Dwords mode = {hxg_request(HxgType::FastRequest, 0x1001), 3, 1};
  CHECK(uc.ct().send_fast(ArrayView<const uint32_t>(mode.data(), mode.size()), 4) == UcCtStatus::Ok);
  CHECK(uc.runtime_suspend() == UcGucError::Busy && uc.phase() == UcGucPhase::Running && uc.ct().enabled());
  CHECK(rig.model.post(FakeIntelUcCtGuc::event(0x1002, {3, 1})));
  const uint32_t resets = rig.guc.resets, uploads = rig.guc_copies();
  CHECK(uc.runtime_suspend() == UcGucError::Ok && uc.phase() == UcGucPhase::RuntimeSuspended);
  CHECK(uc.runtime_suspend() == UcGucError::Ok);
  CHECK(rig.model.enabled() && rig.model.control_calls(0) == 0 && !uc.ct().enabled() && uc.ct().stopped());
  CHECK(rig.guc.gt.peek(kSgIntrEnable) == 0);
  // An event the GuC posts meanwhile, and an interrupt that should not have come: nothing is read while stopped.
  CHECK(rig.model.post(FakeIntelUcCtGuc::event(0x1002, {4, 0})));
  uc.handle_interrupt(kGucIntrGuc2Host);
  CHECK(rig.owner.events.size() == 1);
  CHECK(uc.runtime_resume() == UcGucError::Ok && uc.phase() == UcGucPhase::Running);
  CHECK(rig.owner.events.size() == 2 && rig.guc.gt.peek(kSgIntrEnable) == 0x80000000u);
  CHECK(rig.guc.resets == resets && rig.guc_copies() == uploads);   // the GuC stayed loaded
  CHECK(rig.model.h2g_descriptor(0) == rig.model.h2g_descriptor(1));
  // The channel works after the restart.
  CHECK(uc.ct().send_fast(ArrayView<const uint32_t>(mode.data(), mode.size()), 4) == UcCtStatus::Ok);
  CHECK(rig.model.post(FakeIntelUcCtGuc::event(0x1002, {3, 1})));
  uc.handle_interrupt(kGucIntrGuc2Host);
  CHECK(uc.ct().credits_available() == uc.ct().credits_total());
  // suspend() straight from runtime suspend: the GuC is soft-reset in order.
  CHECK(uc.runtime_suspend() == UcGucError::Ok);
  CHECK(uc.suspend() == UcGucError::Ok && rig.mmio_count(0x5507) == 1 && uc.phase() == UcGucPhase::Suspended);
  CHECK(uc.resume() == UcGucError::Ok);
  // A head outside the ring at runtime resume: the channel is broken, the GuC Failed, and recover() reloads it.
  CHECK(uc.runtime_suspend() == UcGucError::Ok);
  rig.model.poke_h2g_descriptor(0, 1u << 20);
  CHECK(uc.runtime_resume() == UcGucError::Transport && uc.phase() == UcGucPhase::Failed && uc.failure().step == UcGucStep::CtStop);
  CHECK(rig.owner.reset_causes().back() == UcGucResetCause::CtBroken);
  CHECK(uc.recover() == UcGucError::Ok && uc.phase() == UcGucPhase::Running);
  CHECK(rig.clean());
}

// --- What the GT runs without

void test_degraded() {
  {
    // The HuC's DMA hangs: the GuC is loaded without it.
    Rig rig(kTgl);
    rig.add_files();
    rig.guc.huc_dma_sticks = true;
    UcGuc& uc = rig.make();
    CHECK(uc.init() == UcGucError::Ok && uc.phase() == UcGucPhase::Running);
    CHECK(uc.degraded().huc_upload && uc.huc_firmware().state() == UcFirmwareState::LoadFailed && rig.count(0x4000) == 0);
    CHECK(rig.clean());
  }
  {
    // The GuC does not authenticate the HuC; SLPC never runs.
    Rig rig(kTgl);
    rig.add_files();
    rig.huc_auth_sets_bit = false;
    rig.slpc_runs = false;
    UcGuc& uc = rig.make();
    CHECK(uc.init() == UcGucError::Ok);
    CHECK(uc.degraded().huc_auth && uc.degraded().huc_status == UcHucStatus::AuthTimeout);
    CHECK(uc.degraded().slpc && uc.degraded().slpc_status == UcSlpcStatus::StartTimeout && rig.count(0x3004) == 0);
    CHECK(uc.huc_firmware().state() == UcFirmwareState::LoadFailed);
  }
  {
    // No HuC file, SLPC and engine activity turned off: nothing of them is sent, the FEATURE word has no SLPC bit.
    Rig rig(kTgl);
    UcFirmware probe(rig.arena, UcFirmwareKind::Guc);
    probe.select(kTgl, false);
    rig.files.add(probe.name(), make_css());
    rig.options.slpc = false;
    rig.options.engine_activity = false;
    UcGuc& uc = rig.make();
    CHECK(uc.init() == UcGucError::Ok);
    CHECK(uc.huc_firmware().state() == UcFirmwareState::Missing && rig.huc_copies() == 0);
    CHECK(rig.count(0x3003) == 0 && rig.count(0x550C) == 0 && (rig.params(2).back() & (1u << 2)) == 0);
  }
}

// --- init() failures

void test_init_failures() {
  {
    // Turned off: NotSupported, nothing fetched.
    Rig rig(kTgl);
    rig.add_files();
    rig.options.disable_guc = true;
    UcGuc& uc = rig.make();
    CHECK(uc.init() == UcGucError::NotSupported && uc.phase() == UcGucPhase::Off && rig.ggtt.live() == 0);
  }
  {
    // No GuC file yet: FirmwareMissing; once it is there, init() works.
    Rig rig(kTgl);
    UcGuc& uc = rig.make();
    CHECK(uc.init() == UcGucError::FirmwareMissing && uc.phase() == UcGucPhase::Failed && uc.failure().step == UcGucStep::Fetch);
    rig.add_files();
    rig.source = MemoryFirmwareSource(ArrayView<const MemoryFirmwareSource::Image>(rig.files.images.data(), rig.files.images.size()));
    CHECK(uc.init() == UcGucError::Ok && uc.phase() == UcGucPhase::Running);
  }
  {
    // A truncated GuC file.
    Rig rig(kTgl);
    UcFirmware probe(rig.arena, UcFirmwareKind::Guc);
    probe.select(kTgl, false);
    std::vector<uint8_t> file = make_css();
    file.resize(100);
    rig.files.add(probe.name(), file);
    UcGuc& uc = rig.make();
    CHECK(uc.init() == UcGucError::FirmwareBad && uc.failure().fetch == UcFetchResult::BadImage);
  }
  {
    // The firmware reports a failure during the minimal boot.
    Rig rig(kTgl);
    rig.add_files();
    rig.guc.boot_ukernel = 0x71;
    UcGuc& uc = rig.make();
    CHECK(uc.init() == UcGucError::Hardware && uc.failure().step == UcGucStep::MinimalBoot);
    CHECK(uc.failure().boot.error == UcLoadError::BootFailed && uc.failure().boot.status.ukernel == 0x71);
    CHECK(uc.guc_firmware().state() == UcFirmwareState::LoadFailed && rig.forcewake.depth == 0);
    // The firmware behaves the next time.
    rig.guc.boot_ukernel = 0xF0;
    CHECK(uc.init() == UcGucError::Ok);
  }
  {
    // Forcewake does not wake: nothing is programmed.
    Rig rig(kTgl);
    rig.add_files();
    rig.forcewake.refuse = true;
    UcGuc& uc = rig.make();
    CHECK(uc.init() == UcGucError::Hardware && uc.failure().step == UcGucStep::Wopcm && uc.failure().boot.forcewake_timeout);
    CHECK(rig.guc.gt.writes_to(FakeIntelUcGuc::kWopcmSize).empty());
  }
  {
    // The owner's discovery fails: the GuC is left sanitized (CT down).
    Rig rig(kTgl);
    rig.add_files();
    rig.owner.fail_discover = true;
    UcGuc& uc = rig.make();
    CHECK(uc.init() == UcGucError::Owner && uc.failure().step == UcGucStep::Discovery && !uc.ct().enabled());
    CHECK(uc.guc_firmware().state() == UcFirmwareState::Loadable);
  }
  {
    Rig rig(kTgl);
    rig.add_files();
    rig.owner.fail_golden = true;
    UcGuc& uc = rig.make();
    CHECK(uc.init() == UcGucError::Owner && uc.failure().step == UcGucStep::Golden);
    // recover() needs a load that worked first.
    CHECK(uc.recover() == UcGucError::WrongPhase);
  }
  {
    // CT registration refused after the minimal boot.
    Rig rig(kTgl);
    rig.add_files();
    rig.model.refuse_control = true;
    UcGuc& uc = rig.make();
    CHECK(uc.init() == UcGucError::Transport && uc.failure().step == UcGucStep::MinimalCt && uc.failure().ct == UcCtStatus::RegisterFailed);
  }
  // GGTT memory runs out at every allocation in turn: a clean error each time, and nothing left behind after unload().
  uint64_t needed = 0;
  {
    Rig rig(kTgl);
    rig.add_files();
    UcGuc& uc = rig.make();
    CHECK(uc.init() == UcGucError::Ok);
    needed = rig.ggtt.allocations();
  }
  CHECK(needed > 5);
  for (uint64_t n = 0; n < needed; ++n) {
    Rig rig(kTgl);
    rig.add_files();
    UcGuc& uc = rig.make();
    rig.ggtt.fail_after(static_cast<int64_t>(n));
    const UcGucError error = uc.init();
    // A HuC, SLPC or activity buffer that finds no memory only degrades the load.
    if (error == UcGucError::Ok) {
      CHECK(uc.degraded().slpc || uc.degraded().activity || uc.huc_firmware().state() != UcFirmwareState::Running);
    } else {
      CHECK(uc.phase() == UcGucPhase::Failed && uc.failure().step != UcGucStep::None);
    }
    rig.ggtt.fail_after(-1);
    uc.unload();
    CHECK(rig.ggtt.live() == 0 && rig.ggtt.violations().empty() && rig.forcewake.depth == 0);
  }
}

// --- Meteor Lake media GT: HuC in a CPD, the GSC

void test_meteor_lake_media() {
  Rig rig(kMtlMedia);
  rig.add_files();
  FakeIntelUcGsc gsc_model(rig.guc.gt, rig.time, rig.ggtt);
  UcGsc gsc(rig.guc.gt, rig.guc.gt, rig.time, rig.ggtt, gsc_model, rig.arena, kMtlMedia, uc_guc_ggtt_floor(kMtlMedia), kGucGgttTop);
  UcGuc& uc = rig.make();
  CHECK(uc.load_gsc(gsc, nullptr) == UcGscStatus::NotLoaded);   // before init()
  CHECK(uc.init() == UcGucError::Ok);
  CHECK(uc.huc_firmware().state() == UcFirmwareState::Running && rig.count(0x4000) == 1);
  CHECK(rig.owner.gsc_ready == 1 && uc.gsc_firmware().state() == UcFirmwareState::Available);
  // The media GT's interrupt bit is in the lower half.
  CHECK((rig.guc.gt.peek(kSgIntrMask) & 0x8000u) == 0);
  // The GSC worker: load, then the HuC's second authentication with the whole HuC buffer.
  CHECK(uc.load_gsc(gsc, nullptr) == UcGscStatus::Ok);
  CHECK(gsc.state() == UcGscState::Transferred && gsc_model.huc_address == uc.huc_firmware().ggtt() && gsc_model.huc_size == uc.huc_firmware().size());
  CHECK(!uc.degraded().huc_auth && gsc.huc_authenticated());
  // After a GT reset the GSC firmware is still there: the worker runs again, the GSC is not reloaded.
  CHECK(uc.recover() == UcGucError::Ok && rig.owner.gsc_ready == 2);
  const size_t loads = gsc_model.batches().size();
  CHECK(uc.load_gsc(gsc, nullptr) == UcGscStatus::Ok);
  bool reloaded = false;
  const std::vector<FakeIntelUcGsc::Batch> b = gsc_model.batches();
  for (size_t i = loads; i < b.size(); ++i) reloaded |= !b[i].dwords.empty() && b[i].dwords[0] == 0x40400002;
  CHECK(!reloaded);
  CHECK(gsc_model.violations().empty() && rig.clean());
}

// --- Lunar Lake primary GT: the hwconfig table; Xe3p: the main GAM controller queues

void test_hwconfig_and_gamctrl() {
  {
    Rig rig(kLnl);
    rig.add_files();
    rig.hwconfig_table = {1, 1, 4, 2, 2, 0x10, 0x20};   // key 1 = {4}, key 2 = {0x10, 0x20}
    UcGuc& uc = rig.make();
    CHECK(uc.init() == UcGucError::Ok);
    CHECK(rig.mmio_count(0x4100) == 2 && rig.owner.hwconfig.size() == 28 && uc.hwconfig().present());
    uint32_t value = 0;
    CHECK(uc.hwconfig().value(2, &value) && value == 0x10);
    CHECK(rig.guc.gt.writes_to(kMainGamctrlMode).empty());
    CHECK(rig.clean());
  }
  {
    // A table that does not walk: init stops at the hwconfig step.
    Rig rig(kLnl);
    rig.add_files();
    rig.hwconfig_table = {1, 5, 0};
    UcGuc& uc = rig.make();
    CHECK(uc.init() == UcGucError::Transport && uc.failure().step == UcGucStep::Hwconfig && uc.failure().hwconfig == UcHwconfigStatus::Malformed);
  }
  {
    UcPlatform nvl = platform(UcPlatformId::NovaLakeS, 3500, 3500);
    Rig rig(nvl);
    UcFirmware probe(rig.arena, UcFirmwareKind::Guc);
    probe.select(nvl, false);
    CHECK(probe.name() != nullptr);
    CssSpec spec;
    spec.release = (70u << 16) | (71u << 8);
    if (probe.name()) rig.files.add(probe.name(), make_css(spec));
    rig.hwconfig_table = {1, 1, 4};
    UcGuc& uc = rig.make();
    CHECK(uc.init() == UcGucError::Ok);
    // MAIN_GAMCTRL_MODE = QUEUE_SELECT before the full upload, and FEATURE bit 9 in it (not in the minimal one).
    CHECK(rig.guc.gt.writes_to(kMainGamctrlMode) == std::vector<uint64_t>({1}));
    CHECK(rig.params(2).size() == 2 && rig.params(2)[0] == 0 && (rig.params(2)[1] & (1u << 9)));
    CHECK(rig.clean());
  }
}

// --- Threads: senders, an interrupt thread and runtime suspend/resume underneath them

void test_threads() {
  Rig rig(kTgl, true);
  rig.add_files();
  UcGuc& uc = rig.make();
  CHECK(uc.init() == UcGucError::Ok);
  constexpr uint32_t kSenders = 3, kRequests = 60;
  std::atomic<bool> done{false};
  std::atomic<uint32_t> wrong{0}, answered{0}, paused{0};
  std::vector<std::thread> threads;
  for (uint32_t t = 0; t < kSenders; ++t) {
    threads.emplace_back([&, t] {
      for (uint32_t i = 0; i < kRequests;) {
        const Dwords m = {hxg_request(HxgType::Request, 0x0509), t * 1000 + i};
        UcCtReply reply;
        const UcCtStatus s = uc.ct().send_blocking(ArrayView<const uint32_t>(m.data(), m.size()), ArrayView<uint32_t>(), &reply);
        if (s == UcCtStatus::Ok) {
          ++answered;
          ++i;
        } else if (s == UcCtStatus::NotEnabled) {
          ++paused;   // runtime-suspended: the owner would queue it; try again
          std::this_thread::sleep_for(std::chrono::microseconds(200));
        } else {
          ++wrong;
          ++i;
        }
      }
    });
  }
  std::thread interrupts([&] {
    while (!done.load()) {
      uc.handle_interrupt(kGucIntrGuc2Host);
      std::this_thread::yield();
    }
  });
  uint32_t cycles = 0, busy = 0;
  while (answered.load() < kSenders * kRequests && wrong.load() == 0) {
    const UcGucError s = uc.runtime_suspend();
    if (s == UcGucError::Busy) {
      ++busy;
      std::this_thread::yield();
      continue;
    }
    CHECK(s == UcGucError::Ok);
    std::this_thread::sleep_for(std::chrono::microseconds(300));
    CHECK(uc.runtime_resume() == UcGucError::Ok);
    ++cycles;
    std::this_thread::sleep_for(std::chrono::microseconds(500));
  }
  for (std::thread& t : threads) t.join();
  done.store(true);
  interrupts.join();
  CHECK(wrong.load() == 0 && answered.load() == kSenders * kRequests);
  CHECK(uc.phase() == UcGucPhase::Running && !uc.ct().broken() && uc.ct().credits_available() == uc.ct().credits_total());
  CHECK(rig.owner.reset_causes().empty());
  CHECK(rig.clean());
  (void)cycles;
  (void)busy;
}

}  // namespace

int main() {
  test_bring_up();
  test_events_and_recover();
  test_suspend_resume();
  test_runtime_suspend();
  test_degraded();
  test_init_failures();
  test_meteor_lake_media();
  test_hwconfig_and_gamctrl();
  test_threads();
  if (g_failed) {
    printf("IntelUcGucTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelUcGucTest: all passed\n");
  return 0;
}
