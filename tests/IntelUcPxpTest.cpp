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

// PXP and HDCP through the GSC (GuCHuC/IntelUcPxp, IntelUcHdcp; docs/Hardware/Intel/GuCHuC.GscServices.md 1, 2): the command bytes, the
// termination batch, readiness, the ARB session start with its pending resubmissions and every failure, termination by request, by
// interrupt and across suspend, API 4.2 through the mei client, several threads at once; every HDCP command against the firmware model,
// reply checks with truncation and bit flips, and the GSC transport (client 18, host sessions, pending) against the GSC model.
#include <stdint.h>
#include <stdio.h>
#include <atomic>
#include <cstring>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "DriverEventLog.hpp"
#include "FakeDriverTime.hpp"
#include "FakeIntelUcGgtt.hpp"
#include "FakeIntelUcGsc.hpp"
#include "FakeIntelUcImages.hpp"
#include "FakeIntelUcServices.hpp"
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcHdcp.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcPxp.hpp"
#include "RegisterModel.hpp"

using namespace hardware::intel_uc;
using namespace hardware::driver;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

using Bytes = std::vector<uint8_t>;
constexpr uint64_t kFloor = 0x200000, kTop = 0xFEE00000;
constexpr uint32_t kHeci1 = 0x116000;
constexpr uint32_t kKcr = 0x386000, kKcr12 = 0x32000;

UcPlatform platform(UcPlatformId id, uint16_t graphics, uint16_t media, bool media_gt, bool discrete = false) {
  UcPlatform p;
  p.platform = id;
  p.graphics_ip = graphics;
  p.media_ip = media;
  p.media_gt = media_gt;
  p.discrete = discrete;
  return p;
}
const UcPlatform kMtlMedia = platform(UcPlatformId::MeteorLake, 1270, 1300, true);
const UcPlatform kPtlMedia = platform(UcPlatformId::PantherLake, 3000, 3000, true);
const UcPlatform kNvlMedia = platform(UcPlatformId::NovaLakeP, 3500, 3500, true);
const UcPlatform kTgl = platform(UcPlatformId::TigerLake, 1200, 1200, false);

class CountingRandom final : public crypto::IRandom {
 public:
  uint64_t next = 0x1122334455667788ull;
  bool fails = false;
  uint32_t calls = 0;
  bool fill(ByteView out) override {
    ++calls;
    if (fails) return false;
    for (uint64_t i = 0; i < out.size(); ++i) out[i] = static_cast<uint8_t>(next >> (8 * (i % 8)));
    next = next * 6364136223846793005ull + 1442695040888963407ull;
    return true;
  }
};

struct Files {
  std::vector<std::string> names;
  std::vector<Bytes> data;
  std::vector<MemoryFirmwareSource::Image> images;
  void add(const char* name, Bytes bytes) {
    names.emplace_back(name);
    data.push_back(std::move(bytes));
    images.clear();
    for (size_t i = 0; i < data.size(); ++i) images.push_back({StringView(names[i].c_str()), ConstByteView(data[i].data(), data[i].size())});
  }
  MemoryFirmwareSource source() const { return MemoryFirmwareSource(ArrayView<const MemoryFirmwareSource::Image>(images.data(), images.size())); }
};

// A media GT whose GSC is loaded and proxied by the unit (UcGsc against the GSC model), with the PXP hardware model beside it.
struct Rig {
  EventLog log;
  FakeDriverTime time;
  RegisterModel gt{"gt", 0x400000};
  RegisterModel primary{"primary", 0x400000};
  FakeIntelUcGgtt ggtt;
  DmaArena arena;
  FakeIntelUcGsc model{gt, time, ggtt};
  UcPlatform p;
  UcGsc gsc;
  UcFirmware fw{arena, UcFirmwareKind::Gsc};
  Files files;
  FakeCsme csme;
  FakePxpHardware hw;
  CountingRandom random;
  UcPxpEnvironment env;

  explicit Rig(const UcPlatform& platform = kMtlMedia)
      : p(platform), gsc(gt, primary, time, ggtt, model, arena, p, kFloor, kTop), hw(gt, time, log, kKcr) {
    env.tiles = 1;
    env.has_gsccs = true;
    env.has_mei_gsc_proxy = true;
  }
  bool bring_up(uint16_t project = 0, uint16_t build = 1878) {
    fw.select(p, false);
    if (!fw.name()) return false;
    if (project == 0) project = fw.candidates().gsc_project_major;
    model.project_major = project;
    files.add(fw.name(), make_gsc(nullptr, project, 0, 10, build));
    MemoryFirmwareSource source = files.source();
    if (fw.fetch(&source, ggtt, kFloor, kTop) != UcFetchResult::Ok) return false;
    if (gsc.load(fw) != UcGscStatus::Ok) return false;
    time.advance(1000);
    return gsc.start_proxy(csme) == UcGscStatus::Ok;
  }
  void huc_authenticated() { gt.poke_bits(kHeci1 + 0xC68, 1u << 19); }
};

// --- PXP: pure parts
void test_pxp_pure() {
  CHECK(uc_pxp_stream_id(0xF) == 0x3D);
  CHECK(uc_pxp_classify_status(0) == UcPxpFirmwareStatus::Success && uc_pxp_classify_status(0x1002) == UcPxpFirmwareStatus::WrongApi &&
        uc_pxp_classify_status(0x100E) == UcPxpFirmwareStatus::NotReady && uc_pxp_classify_status(0x101A) == UcPxpFirmwareStatus::PlatformConfig &&
        uc_pxp_classify_status(0x101F) == UcPxpFirmwareStatus::PlatformConfig && uc_pxp_classify_status(0x1037) == UcPxpFirmwareStatus::PlatformConfig &&
        uc_pxp_classify_status(0x4013) == UcPxpFirmwareStatus::NotPermitted && uc_pxp_classify_status(0x1001) == UcPxpFirmwareStatus::Failure);
  // Init 4.3: header (4.3, 0x36, stream id, 60) and 15 dwords.
  {
    uint8_t buf[128];
    ByteWriter w{ByteView(buf)};
    CHECK(uc_pxp_write_init43(w, 0xF) && w.position() == 76);
    const uint32_t want[] = {0x00040003, 0x36, 0x3D, 60, 2, 0, 0};
    for (uint32_t i = 0; i < 7; ++i) CHECK(svc_get32(buf + 4 * i) == want[i]);
    for (uint32_t i = 7; i < 19; ++i) CHECK(svc_get32(buf + 4 * i) == 0);
    ByteWriter small{ByteView(buf).first(75)};
    CHECK(!uc_pxp_write_init43(small, 0xF));
  }
  {
    uint8_t buf[64];
    ByteWriter w{ByteView(buf)};
    CHECK(uc_pxp_write_init42(w, 0xF) && w.position() == 24);
    const uint32_t want[] = {0x00040002, 0x1E, 0, 8, 2, 0xF};
    for (uint32_t i = 0; i < 6; ++i) CHECK(svc_get32(buf + 4 * i) == want[i]);
    ByteWriter inv{ByteView(buf)};
    CHECK(uc_pxp_write_invalidate(inv, kPxpApi43, 0xF) && inv.position() == 28);
    const uint32_t want_inv[] = {0x00040003, 0x07, 0x3D, 12, 0, 0, 0};
    for (uint32_t i = 0; i < 7; ++i) CHECK(svc_get32(buf + 4 * i) == want_inv[i]);
  }
  // Reply header: every truncation, and a length running past the bytes.
  {
    Bytes r;
    svc_put32(r, 0x00040003), svc_put32(r, 0x36), svc_put32(r, 0), svc_put32(r, 4), svc_put32(r, 0);
    UcPxpReplyHeader h;
    CHECK(uc_pxp_read_header(ConstByteView(r.data(), r.size()), &h) && h.command == 0x36 && h.length == 4);
    for (size_t n = 0; n < r.size(); ++n) {
      UcPxpReplyHeader t;
      const bool ok = uc_pxp_read_header(ConstByteView(r.data(), n), &t);
      CHECK(!ok);
    }
    for (int bit = 0; bit < 32; ++bit) {
      Bytes b = r;
      b[12 + bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
      UcPxpReplyHeader t;
      const bool ok = uc_pxp_read_header(ConstByteView(b.data(), b.size()), &t);
      CHECK(ok == (svc_get32(b.data() + 12) <= 4));
    }
  }
  // The termination batch, dword for dword.
  {
    uint32_t b[kPxpTerminationBatchDwords];
    uc_pxp_termination_batch(0xF, b);
    const uint32_t want[kPxpTerminationBatchDwords] = {0x68000300, 0, 0x13000002, 0, 0, 0, 0x0700000F, 0, 0x68000300, 0, 0x13604002, 0x104, 0, 0,
                                                       0x68000300, 0, 0x76090000, 0, 0x68000300, 0, 0x05000000, 0};
    for (uint32_t i = 0; i < kPxpTerminationBatchDwords; ++i) CHECK(b[i] == want[i]);
  }
  // Platforms.
  CHECK(uc_pxp_kcr_base(kMtlMedia) == kKcr && uc_pxp_api(kMtlMedia) == kPxpApi43);
  CHECK(uc_pxp_kcr_base(platform(UcPlatformId::MeteorLake, 1270, 1300, false)) == 0);
  CHECK(uc_pxp_kcr_base(kTgl) == kKcr12 && uc_pxp_api(kTgl) == kPxpApi42);
  CHECK(uc_pxp_kcr_base(platform(UcPlatformId::Dg2, 1255, 1255, false, true)) == kKcr12);
  CHECK(uc_pxp_kcr_base(platform(UcPlatformId::Battlemage, 2001, 1301, false, true)) == 0 && uc_pxp_api(platform(UcPlatformId::Skylake, 900, 900, false)) == 0);
  for (int s = 0; s <= static_cast<int>(UcPxpStatus::RandomFailed); ++s) CHECK(uc_pxp_status_name(static_cast<UcPxpStatus>(s))[0] != '?');
}

// --- PXP 4.3: readiness and init
void test_pxp_readiness() {
  {
    Rig rig;
    UcPxp pxp(rig.gt, rig.time, rig.p, rig.env, rig.gsc, rig.hw, rig.hw.buffers(), rig.random);
    CHECK(pxp.api() == kPxpApi43 && pxp.kcr_base() == kKcr);
    CHECK(pxp.readiness() == UcPxpReadiness::NotReady);   // GSC not loaded
    CHECK(pxp.start_session() == UcPxpStatus::NotReady);
    CHECK(rig.bring_up());
    CHECK(pxp.readiness() == UcPxpReadiness::NotReady);   // media IP 13.00: the HuC must be authenticated by the GSC
    rig.huc_authenticated();
    CHECK(pxp.readiness() == UcPxpReadiness::Ready);
    CHECK(pxp.start_session() == UcPxpStatus::NotReady);  // init() not called
    CHECK(rig.hw.gsc_runs() == 0);
  }
  for (int variant = 0; variant < 3; ++variant) {
    Rig rig;
    if (variant == 0) rig.env.tiles = 2;
    if (variant == 1) rig.env.has_gsccs = false;
    if (variant == 2) rig.env.has_mei_gsc_proxy = false;
    CHECK(rig.bring_up());
    rig.huc_authenticated();
    UcPxp pxp(rig.gt, rig.time, rig.p, rig.env, rig.gsc, rig.hw, rig.hw.buffers(), rig.random);
    CHECK(pxp.readiness() == UcPxpReadiness::Never);
    CHECK(pxp.init() == UcPxpStatus::Ok && pxp.start_session() == UcPxpStatus::NotSupported);
  }
  // Media IP 35: no HuC condition.
  {
    Rig rig(kNvlMedia);
    UcPxp pxp(rig.gt, rig.time, rig.p, rig.env, rig.gsc, rig.hw, rig.hw.buffers(), rig.random);
    if (rig.bring_up()) {
      CHECK(pxp.readiness() == UcPxpReadiness::Ready);
    } else {
      // No GSC file for this platform: never running, so never ready.
      CHECK(pxp.readiness() == UcPxpReadiness::NotReady);
    }
  }
  // Panther Lake: GSC builds before 1396 never get PXP.
  {
    Rig old(kPtlMedia);
    CHECK(old.bring_up(105, 1395));
    old.huc_authenticated();
    UcPxp pxp(old.gt, old.time, old.p, old.env, old.gsc, old.hw, old.hw.buffers(), old.random);
    CHECK(pxp.readiness() == UcPxpReadiness::Never);
    Rig good(kPtlMedia);
    CHECK(good.bring_up(105, 1396));
    good.huc_authenticated();
    UcPxp ok(good.gt, good.time, good.p, good.env, good.gsc, good.hw, good.hw.buffers(), good.random);
    CHECK(ok.readiness() == UcPxpReadiness::Ready);
  }
  // No PXP on the primary GT of Meteor Lake.
  {
    Rig rig(platform(UcPlatformId::MeteorLake, 1270, 1300, false));
    UcPxp pxp(rig.gt, rig.time, rig.p, rig.env, rig.gsc, rig.hw, rig.hw.buffers(), rig.random);
    CHECK(pxp.api() == 0 && pxp.readiness() == UcPxpReadiness::Never && pxp.init() == UcPxpStatus::NotSupported &&
          pxp.start_session() == UcPxpStatus::NotSupported);
  }
}

void test_pxp_init() {
  Rig rig;
  UcPxp pxp(rig.gt, rig.time, rig.p, rig.env, rig.gsc, rig.hw, rig.hw.buffers(), rig.random);
  CHECK(pxp.state() == UcPxpState::Off);
  CHECK(pxp.init() == UcPxpStatus::Ok && pxp.state() == UcPxpState::Ready);
  CHECK(rig.gt.wrote_in_order({{kKcr + 0xF0, 0x40004000}, {0x190040, 0x000E0000}, {0x1900F0, 0xFFF1FFFF}}));
  CHECK(pxp.host_session() != 0 && (pxp.host_session() >> 56) == 0);
  // The handle is made once.
  const uint64_t handle = pxp.host_session();
  CHECK(pxp.init() == UcPxpStatus::Ok && pxp.host_session() == handle);
  pxp.fini();
  CHECK(rig.gt.writes_to(0x190040).back() == 0 && rig.gt.writes_to(0x1900F0).back() == 0xFFFFFFFFull && pxp.state() == UcPxpState::Off);
  // No random bytes, and pages that are too small.
  {
    Rig r;
    r.random.fails = true;
    UcPxp p(r.gt, r.time, r.p, r.env, r.gsc, r.hw, r.hw.buffers(), r.random);
    CHECK(p.init() == UcPxpStatus::RandomFailed && p.state() == UcPxpState::Off && r.gt.writes_to(kKcr + 0xF0).empty());
  }
  {
    Rig r;
    UcPxpBuffers small = r.hw.buffers();
    small.output = small.output.first(4095);
    UcPxp p(r.gt, r.time, r.p, r.env, r.gsc, r.hw, small, r.random);
    CHECK(p.init() == UcPxpStatus::BadConfig);
  }
  CHECK(rig.hw.violations().empty());
}

struct ReadyPxp {
  Rig rig;
  UcPxp pxp;
  explicit ReadyPxp(const UcPlatform& p = kMtlMedia) : rig(p), pxp(rig.gt, rig.time, rig.p, rig.env, rig.gsc, rig.hw, rig.hw.buffers(), rig.random) {
    rig.hw.raise = [this](uint32_t v) { (void)pxp.handle_interrupt(v); };
  }
  bool up() {
    if (!rig.bring_up()) return false;
    rig.huc_authenticated();
    return pxp.init() == UcPxpStatus::Ok;
  }
};

void test_pxp_start() {
  {
    ReadyPxp r;
    CHECK(r.up());
    CHECK(r.pxp.start_session() == UcPxpStatus::Ok && r.pxp.state() == UcPxpState::Active);
    CHECK(r.rig.hw.gsc_runs() == 1 && r.rig.hw.commands() == std::vector<uint32_t>{0x36});
    CHECK(r.rig.hw.sessions().size() == 1 && r.rig.hw.sessions()[0] == r.pxp.host_session());
    // Already active: nothing more is sent.
    CHECK(r.pxp.start_session() == UcPxpStatus::Ok && r.rig.hw.gsc_runs() == 1);
    CHECK(r.pxp.key_instance() == 1);
    CHECK(r.rig.hw.violations().empty() && r.rig.model.violations().empty());
  }
  // The session exists already (KCR_SIP bit 15): no message.
  {
    ReadyPxp r;
    CHECK(r.up());
    r.rig.gt.poke_bits(kKcr + 0x260, 1u << 15);
    CHECK(r.pxp.start_session() == UcPxpStatus::Ok && r.rig.hw.gsc_runs() == 0 && r.pxp.state() == UcPxpState::Active);
  }
  // Pending: resubmitted with the GSC's handle, 50 ms apart.
  {
    ReadyPxp r;
    CHECK(r.up());
    r.rig.hw.pending_replies = 3;
    const uint64_t before = r.rig.time.total_delay_us();
    CHECK(r.pxp.start_session() == UcPxpStatus::Ok && r.rig.hw.gsc_runs() == 4);
    CHECK(r.rig.time.total_delay_us() - before >= 3 * 50'000);
    CHECK(r.rig.hw.violations().empty());
  }
  {
    ReadyPxp r;
    CHECK(r.up());
    r.rig.hw.pending_replies = 1000;
    CHECK(r.pxp.start_session() == UcPxpStatus::Pending && r.rig.hw.gsc_runs() == 40 && r.pxp.state() == UcPxpState::Ready);
  }
  // Firmware statuses.
  struct Case {
    uint32_t status;
    UcPxpStatus want;
    UcPxpState state;
  };
  const Case cases[] = {{0x100E, UcPxpStatus::NotReady, UcPxpState::Ready},
                        {0x1002, UcPxpStatus::FirmwareError, UcPxpState::Ready},
                        {0x4013, UcPxpStatus::FirmwareError, UcPxpState::Ready},
                        {0x1234, UcPxpStatus::FirmwareError, UcPxpState::Ready},
                        {0x101A, UcPxpStatus::PlatformConfig, UcPxpState::Disabled},
                        {0x101F, UcPxpStatus::PlatformConfig, UcPxpState::Disabled},
                        {0x1037, UcPxpStatus::PlatformConfig, UcPxpState::Disabled}};
  for (const Case& c : cases) {
    ReadyPxp r;
    CHECK(r.up());
    r.rig.hw.init_status = c.status;
    CHECK(r.pxp.start_session() == c.want && r.pxp.state() == c.state);
    if (c.state == UcPxpState::Disabled) {
      // Reported once, then PXP is off for good.
      CHECK(r.pxp.readiness() == UcPxpReadiness::Never && r.pxp.start_session() == UcPxpStatus::NotSupported && r.rig.hw.gsc_runs() == 1);
      CHECK(r.pxp.resume() == UcPxpStatus::NotSupported);
    }
  }
  // Engine, reply and session failures.
  for (int f = 0; f < 7; ++f) {
    ReadyPxp r;
    CHECK(r.up());
    UcPxpStatus want = UcPxpStatus::Ok;
    switch (f) {
      case 0: r.rig.hw.gsc_result = UcGscEngineResult::Timeout, want = UcPxpStatus::EngineTimeout; break;
      case 1: r.rig.hw.gsc_result = UcGscEngineResult::Error, want = UcPxpStatus::EngineError; break;
      case 2: r.rig.hw.wrong_command = true, want = UcPxpStatus::BadReply; break;
      case 3: r.rig.hw.short_reply = true, want = UcPxpStatus::BadReply; break;
      case 4: r.rig.hw.wrong_session = true, want = UcPxpStatus::BadReply; break;
      case 5: r.rig.hw.gsc_header_status = 7, want = UcPxpStatus::FirmwareError; break;
      case 6: r.rig.hw.sip_sets = false, want = UcPxpStatus::SessionTimeout; break;
    }
    CHECK(r.pxp.start_session() == want && r.pxp.state() == UcPxpState::Ready);
    if (f == 6) CHECK(r.rig.time.total_delay_us() >= 250);
  }
}

void test_pxp_terminate() {
  {
    ReadyPxp r;
    CHECK(r.up());
    CHECK(r.pxp.start_session() == UcPxpStatus::Ok);
    CHECK(r.pxp.terminate() == UcPxpStatus::Ok && r.pxp.state() == UcPxpState::Ready && r.pxp.key_instance() == 2);
    CHECK(r.rig.log.in_order({"video batch", "global terminate", "invalidate"}));
    CHECK(r.rig.hw.commands() == (std::vector<uint32_t>{0x36, 0x07}));
    CHECK(r.rig.hw.video_batches().size() == 1 && r.rig.hw.violations().empty());
    CHECK((r.rig.gt.peek(kKcr + 0x260) & (1u << 15)) == 0);
    // A new session afterwards.
    CHECK(r.pxp.start_session() == UcPxpStatus::Ok && r.pxp.state() == UcPxpState::Active && r.rig.hw.gsc_runs() == 3);
  }
  // Every step failing: Broken until resume.
  for (int f = 0; f < 6; ++f) {
    ReadyPxp r;
    CHECK(r.up());
    CHECK(r.pxp.start_session() == UcPxpStatus::Ok);
    UcPxpStatus want = UcPxpStatus::Ok;
    switch (f) {
      case 0: r.rig.hw.video_result = UcGscEngineResult::Timeout, want = UcPxpStatus::EngineTimeout; break;
      case 1: r.rig.hw.video_result = UcGscEngineResult::Error, want = UcPxpStatus::EngineError; break;
      case 2: r.rig.hw.sip_clears = false, want = UcPxpStatus::SessionTimeout; break;
      case 3: r.rig.hw.invalidate_status = 0x1001, want = UcPxpStatus::FirmwareError; break;
      case 4: r.rig.hw.reset_completes = false, want = UcPxpStatus::TerminationTimeout; break;
      case 5: r.rig.hw.gsc_result = UcGscEngineResult::Timeout, want = UcPxpStatus::EngineTimeout; break;
    }
    CHECK(r.pxp.terminate() == want && r.pxp.state() == UcPxpState::Broken && r.pxp.key_instance() == 2);
    if (f == 4) CHECK(r.rig.time.total_delay_us() >= 500'000);
    if (f < 2) CHECK(r.rig.gt.writes_to(kKcr + 0xF8).empty());   // nothing after the batch failed
    CHECK(r.pxp.start_session() == UcPxpStatus::Broken);
    // resume() re-enables KCR and terminates again.
    r.rig.hw.video_result = UcGscEngineResult::Done;
    r.rig.hw.gsc_result = UcGscEngineResult::Done;
    r.rig.hw.sip_clears = true;
    r.rig.gt.poke_bits(kKcr + 0x260, 0, 1u << 15);
    r.rig.hw.invalidate_status = 0;
    r.rig.hw.reset_completes = true;
    const size_t inits = r.rig.gt.writes_to(kKcr + 0xF0).size();
    CHECK(r.pxp.resume() == UcPxpStatus::Ok && r.pxp.state() == UcPxpState::Ready && r.rig.gt.writes_to(kKcr + 0xF0).size() == inits + 1);
    CHECK(r.pxp.start_session() == UcPxpStatus::Ok);
  }
}

void test_pxp_interrupts_and_suspend() {
  {
    ReadyPxp r;
    CHECK(r.up());
    CHECK(r.pxp.start_session() == UcPxpStatus::Ok);
    CHECK(!r.pxp.handle_interrupt(1u << 3) && !r.pxp.handle_interrupt(0));
    CHECK(r.pxp.process_events() == UcPxpStatus::Ok && r.rig.hw.video_batches().empty());   // nothing to do
    // The hardware terminated the session: the worker runs the flow.
    r.rig.gt.poke_bits(kKcr + 0x260, 0, 1u << 15);
    CHECK(r.pxp.handle_interrupt(1u << 1));
    CHECK(r.pxp.process_events() == UcPxpStatus::Ok && r.pxp.state() == UcPxpState::Ready && r.pxp.key_instance() == 2);
    CHECK(r.rig.hw.video_batches().size() == 1);
    CHECK(r.pxp.process_events() == UcPxpStatus::Ok && r.rig.hw.video_batches().size() == 1);
    // A firmware request with no worker yet: the next start terminates first.
    CHECK(r.pxp.start_session() == UcPxpStatus::Ok);
    CHECK(r.pxp.handle_interrupt(1u << 2));
    CHECK(r.pxp.start_session() == UcPxpStatus::Ok && r.pxp.state() == UcPxpState::Active && r.pxp.key_instance() == 3);
    CHECK(r.rig.hw.video_batches().size() == 2 && r.rig.hw.violations().empty());
  }
  // Suspend with an active session: objects invalid at once, termination after resume.
  {
    ReadyPxp r;
    CHECK(r.up());
    CHECK(r.pxp.start_session() == UcPxpStatus::Ok);
    r.pxp.suspend();
    CHECK(r.pxp.state() == UcPxpState::Suspended && r.pxp.key_instance() == 2);
    CHECK(r.pxp.start_session() == UcPxpStatus::Suspended && r.pxp.terminate() == UcPxpStatus::Suspended);
    CHECK(r.pxp.handle_interrupt(1u << 1) && r.pxp.process_events() == UcPxpStatus::Ok && r.rig.hw.video_batches().empty());
    const size_t inits = r.rig.gt.writes_to(kKcr + 0xF0).size();
    CHECK(r.pxp.resume() == UcPxpStatus::Ok && r.pxp.state() == UcPxpState::Ready);
    CHECK(r.rig.gt.writes_to(kKcr + 0xF0).size() == inits + 1 && r.rig.hw.video_batches().size() == 1 && r.pxp.key_instance() == 2);
    CHECK(r.pxp.start_session() == UcPxpStatus::Ok);
  }
  // Suspend without a session: no termination on resume.
  {
    ReadyPxp r;
    CHECK(r.up());
    r.pxp.suspend();
    CHECK(r.pxp.resume() == UcPxpStatus::Ok && r.rig.hw.video_batches().empty() && r.pxp.key_instance() == 1);
  }
}

void test_pxp_42() {
  EventLog log;
  FakeDriverTime time;
  RegisterModel gt("gt", 0x400000);
  FakePxpHardware hw(gt, time, log, kKcr12);
  FakePxpMei mei(gt, time, kKcr12);
  UcPxp pxp(gt, time, kTgl, mei, hw);
  mei.raise = [&](uint32_t v) { (void)pxp.handle_interrupt(v); };
  CHECK(pxp.api() == kPxpApi42 && pxp.kcr_base() == kKcr12);
  mei.is_bound = false;
  CHECK(pxp.readiness() == UcPxpReadiness::NotReady);
  mei.is_bound = true;
  CHECK(pxp.readiness() == UcPxpReadiness::Ready);
  CHECK(pxp.init() == UcPxpStatus::Ok && pxp.host_session() == 0);
  CHECK(gt.writes_to(kKcr12 + 0xF0).back() == 0x40004000);
  CHECK(pxp.start_session() == UcPxpStatus::Ok && pxp.state() == UcPxpState::Active);
  CHECK(pxp.terminate() == UcPxpStatus::Ok && pxp.state() == UcPxpState::Ready);
  CHECK(mei.commands == (std::vector<uint32_t>{0x1E, 0x07}) && hw.gsc_runs() == 0 && hw.video_batches().size() == 1);
  CHECK(mei.violations.empty() && hw.violations().empty());
  mei.fails = true;
  CHECK(pxp.start_session() == UcPxpStatus::EngineError);
  mei.fails = false;
  mei.init_status = 0x101F;
  CHECK(pxp.start_session() == UcPxpStatus::PlatformConfig && pxp.readiness() == UcPxpReadiness::Never);
  // The 4.3 constructor on a 4.2 platform (and the reverse) gives no PXP.
  UcPxp wrong(gt, time, kMtlMedia, mei, hw);
  CHECK(wrong.api() == 0 && wrong.init() == UcPxpStatus::NotSupported);
}

void test_pxp_threads() {
  ReadyPxp r;
  CHECK(r.up());
  std::atomic<int> errors{0};
  std::vector<std::thread> threads;
  for (int t = 0; t < 3; ++t) {
    threads.emplace_back([&] {
      for (int i = 0; i < 20; ++i) {
        const UcPxpStatus s = r.pxp.start_session();
        if (s != UcPxpStatus::Ok) ++errors;
        (void)r.pxp.key_instance();
      }
    });
  }
  threads.emplace_back([&] {
    for (int i = 0; i < 10; ++i) {
      r.rig.gt.poke_bits(kKcr + 0x260, 0, 1u << 15);
      if (r.pxp.handle_interrupt(1u << 1) && r.pxp.process_events() != UcPxpStatus::Ok) ++errors;
    }
  });
  for (std::thread& t : threads) t.join();
  CHECK(errors.load() == 0);
  CHECK(r.pxp.start_session() == UcPxpStatus::Ok && r.pxp.state() == UcPxpState::Active);
  CHECK(r.rig.hw.violations().empty());
}

// --- HDCP
void test_hdcp_pure() {
  UcHdcpPort p = uc_hdcp_port(11, 3, UcHdcpTranscoder::B);
  CHECK(p.type == 1 && p.physical_port == 3 && p.transcoder == 0);
  p = uc_hdcp_port(12, 3, UcHdcpTranscoder::A);
  CHECK(p.physical_port == 0 && p.transcoder == 0x10);
  CHECK(uc_hdcp_port(14, 0, UcHdcpTranscoder::D).transcoder == 0x13 && uc_hdcp_port(14, 0, UcHdcpTranscoder::Edp).transcoder == 1 &&
        uc_hdcp_port(14, 0, UcHdcpTranscoder::Dsi0).transcoder == 2 && uc_hdcp_port(14, 0, UcHdcpTranscoder::Dsi1).transcoder == 3);
  uint8_t buf[64];
  ByteWriter w{ByteView(buf)};
  const uint8_t data[2] = {0xAA, 0xBB};
  CHECK(uc_hdcp_write_request(w, kHdcpEnableAuth, uc_hdcp_port(13, 0, UcHdcpTranscoder::C), ConstByteView(data)) && w.position() == 22);
  const uint8_t want[22] = {0, 0, 1, 0, 0x07, 0x10, 3, 0, 0, 0, 0, 0, 6, 0, 0, 0, 1, 0, 0x12, 0, 0xAA, 0xBB};
  CHECK(std::memcmp(buf, want, 22) == 0);
  // A reply: every truncation and every flip of the length field.
  UcHdcpReply reply;
  CHECK(uc_hdcp_read_reply(ConstByteView(buf, 22), &reply) && reply.command == kHdcpEnableAuth && reply.data.size() == 2 && reply.port.transcoder == 0x12);
  for (size_t n = 0; n < 22; ++n) {
    UcHdcpReply t;
    const bool ok = uc_hdcp_read_reply(ConstByteView(buf, n), &t);
    CHECK(!ok);
  }
  for (int bit = 0; bit < 32; ++bit) {
    uint8_t b[22];
    std::memcpy(b, buf, 22);
    b[12 + bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    UcHdcpReply t;
    const bool ok = uc_hdcp_read_reply(ConstByteView(b, 22), &t);
    const uint32_t length = svc_get32(b + 12);
    CHECK(ok == (length >= 4 && length <= 6));
  }
  CHECK(std::strcmp(uc_hdcp_firmware_status_name(0x6008), "H' mismatch") == 0 && std::strcmp(uc_hdcp_firmware_status_name(0x6020), "HDCP error") == 0 &&
        std::strcmp(uc_hdcp_firmware_status_name(0x7000), "unknown") == 0);
  for (int s = 0; s <= static_cast<int>(UcHdcpStatus::OutOfMemory); ++s) CHECK(uc_hdcp_status_name(static_cast<UcHdcpStatus>(s))[0] != '?');
}

bool matches(const uint8_t* got, uint32_t command, uint32_t from, uint32_t count) {
  for (uint32_t i = 0; i < count; ++i)
    if (got[i] != FakeHdcpFirmware::pattern(command, from + i)) return false;
  return true;
}

void test_hdcp_flow() {
  const UcHdcpPort port = uc_hdcp_port(14, 0, UcHdcpTranscoder::A);
  Bytes cert(522, 0x11), rrx(8, 0x22), caps(3, 0x33), h(32, 0x44), ekh(16, 0x55), l(32, 0x66), info(2, 1), seq(3, 2), v(16, 3), ids(5 * 3, 4),
      m(32, 5);
  {
    FakeHdcpFirmware fw;
    UcHdcp hdcp(fw);
    UcHdcpAkeInit init;
    CHECK(hdcp.initiate_session(port, UcHdcpProtocol::DisplayPort, &init) == UcHdcpStatus::Ok);
    CHECK(matches(init.r_tx, 0x31000, 0, 8) && matches(init.tx_caps, 0x31000, 8, 3));
    CHECK(fw.requests.back()[20] == 2 && fw.requests.back()[18] == 0x10);
    UcHdcpKm km;
    CHECK(hdcp.verify_receiver_cert(port, ConstByteView(cert.data(), cert.size()), ConstByteView(rrx.data(), 8), ConstByteView(caps.data(), 3), &km) ==
          UcHdcpStatus::Ok);
    CHECK(!km.km_stored && matches(km.e_kpub_km, 0x31001, 4, 128));
    CHECK(Bytes(fw.requests.back().begin() + 20, fw.requests.back().begin() + 20 + 522) == cert);
    CHECK(hdcp.verify_h_prime(port, ConstByteView(h.data(), 32)) == UcHdcpStatus::Ok);
    CHECK(hdcp.store_pairing_info(port, ConstByteView(ekh.data(), 16)) == UcHdcpStatus::Ok);
    uint8_t rn[8];
    CHECK(hdcp.initiate_locality_check(port, rn) == UcHdcpStatus::Ok && matches(rn, 0x31004, 0, 8));
    CHECK(hdcp.verify_l_prime(port, ConstByteView(l.data(), 32)) == UcHdcpStatus::Ok);
    UcHdcpSessionKey key;
    CHECK(hdcp.get_session_key(port, &key) == UcHdcpStatus::Ok && matches(key.e_dkey_ks, 0x31006, 0, 16) && matches(key.r_iv, 0x31006, 16, 8));
    UcHdcpRepeaterAck ack;
    CHECK(hdcp.verify_repeater(port, ConstByteView(info.data(), 2), ConstByteView(seq.data(), 3), ConstByteView(v.data(), 16),
                               ConstByteView(ids.data(), ids.size()), &ack) == UcHdcpStatus::Ok);
    CHECK(ack.content_type_supported && matches(ack.v_low, 0x31008, 1, 16));
    // The receiver id table is always 31 entries, the unused ones zero.
    const Bytes& rep = fw.requests.back();
    CHECK(rep.size() == 20 + 176 && rep[20 + 21] == 4 && rep[20 + 21 + 15] == 0 && rep.back() == 0);
    const UcHdcpStream streams[2] = {{0, 1}, {1, 0}};
    CHECK(hdcp.verify_m_prime(port, ConstByteView(seq.data(), 3), ConstByteView(m.data(), 32), ArrayView<const UcHdcpStream>(streams)) == UcHdcpStatus::Ok);
    const Bytes& sm = fw.requests.back();
    CHECK(sm.size() == 20 + 3 + 32 + 2 + 4 && sm[20 + 35] == 0 && sm[20 + 36] == 2 && sm[20 + 37] == 0 && sm[20 + 38] == 1 && sm[20 + 39] == 1);
    CHECK(hdcp.enable_authentication(port, 1) == UcHdcpStatus::Ok && fw.requests.back()[20] == 1);
    CHECK(hdcp.close_session(port) == UcHdcpStatus::Ok);
    CHECK(fw.violations.empty() && hdcp.last_firmware_status() == 0);
    // km stored.
    fw.km_stored = true;
    CHECK(hdcp.verify_receiver_cert(port, ConstByteView(cert.data(), cert.size()), ConstByteView(rrx.data(), 8), ConstByteView(caps.data(), 3), &km) ==
          UcHdcpStatus::Ok);
    CHECK(km.km_stored && matches(km.e_kh_km, 0x31001, 4, 16) && matches(km.m, 0x31001, 20, 16));
    fw.content_type_supported = false;
    CHECK(hdcp.verify_repeater(port, ConstByteView(info.data(), 2), ConstByteView(seq.data(), 3), ConstByteView(v.data(), 16), ConstByteView(), &ack) ==
              UcHdcpStatus::Ok &&
          !ack.content_type_supported);
  }
  // Bad arguments never reach the firmware.
  {
    FakeHdcpFirmware fw;
    UcHdcp hdcp(fw);
    UcHdcpKm km;
    UcHdcpRepeaterAck ack;
    Bytes ids32(5 * 32, 1), ids_odd(7, 1);
    CHECK(hdcp.verify_receiver_cert(port, ConstByteView(cert.data(), 521), ConstByteView(rrx.data(), 8), ConstByteView(caps.data(), 3), &km) ==
          UcHdcpStatus::BadArgument);
    CHECK(hdcp.verify_h_prime(port, ConstByteView(h.data(), 31)) == UcHdcpStatus::BadArgument);
    CHECK(hdcp.store_pairing_info(port, ConstByteView(ekh.data(), 15)) == UcHdcpStatus::BadArgument);
    CHECK(hdcp.verify_l_prime(port, ConstByteView(l.data(), 1)) == UcHdcpStatus::BadArgument);
    CHECK(hdcp.verify_repeater(port, ConstByteView(info.data(), 2), ConstByteView(seq.data(), 3), ConstByteView(v.data(), 16),
                               ConstByteView(ids32.data(), ids32.size()), &ack) == UcHdcpStatus::BadArgument);
    CHECK(hdcp.verify_repeater(port, ConstByteView(info.data(), 2), ConstByteView(seq.data(), 3), ConstByteView(v.data(), 16),
                               ConstByteView(ids_odd.data(), ids_odd.size()), &ack) == UcHdcpStatus::BadArgument);
    std::vector<UcHdcpStream> many(3000);
    CHECK(hdcp.verify_m_prime(port, ConstByteView(seq.data(), 3), ConstByteView(m.data(), 32), ArrayView<const UcHdcpStream>(many.data(), many.size())) ==
          UcHdcpStatus::BadArgument);
    CHECK(fw.requests.empty());
  }
  // Firmware statuses and bad replies.
  {
    FakeHdcpFirmware fw;
    UcHdcp hdcp(fw);
    fw.status[0x31002] = 0x6008;
    CHECK(hdcp.verify_h_prime(port, ConstByteView(h.data(), 32)) == UcHdcpStatus::FirmwareStatus && hdcp.last_firmware_status() == 0x6008);
    fw.status[0x31000] = 0x6041;
    UcHdcpAkeInit init;
    CHECK(hdcp.initiate_session(port, UcHdcpProtocol::Hdmi, &init) == UcHdcpStatus::FirmwareStatus && hdcp.last_firmware_status() == 0x6041);
    fw.status.clear();
    fw.wrong_api = true;
    CHECK(hdcp.close_session(port) == UcHdcpStatus::BadReply);
    fw.wrong_api = false;
    fw.wrong_command = true;
    CHECK(hdcp.close_session(port) == UcHdcpStatus::BadReply);
    fw.wrong_command = false;
    for (int delta : {-1, 1, 5}) {
      fw.length_delta = delta;
      CHECK(hdcp.initiate_session(port, UcHdcpProtocol::Hdmi, &init) == UcHdcpStatus::BadReply);
    }
    fw.length_delta = 0;
    // A km-stored flag that disagrees with the length.
    UcHdcpKm km;
    for (bool stored : {false, true}) {
      fw.km_stored = stored;
      fw.flip_km_flag = true;
      CHECK(hdcp.verify_receiver_cert(port, ConstByteView(cert.data(), cert.size()), ConstByteView(rrx.data(), 8), ConstByteView(caps.data(), 3), &km) ==
            UcHdcpStatus::BadReply);
    }
    fw.flip_km_flag = false;
    fw.transport_result = UcHdcpStatus::TransportError;
    CHECK(hdcp.close_session(port) == UcHdcpStatus::TransportError);
  }
}

// The GSC transport against the GSC model.
void test_hdcp_gsc() {
  Rig rig;
  FakeHdcpFirmware fw;
  rig.model.hdcp = [&](const Bytes& q) { return fw.answer(q); };
  UcHdcpGscTransport transport(rig.gsc, rig.random);
  UcHdcp hdcp(transport);
  const UcHdcpPort port = uc_hdcp_port(14, 0, UcHdcpTranscoder::B);
  CHECK(hdcp.close_session(port) == UcHdcpStatus::NotReady);   // no GSC yet
  CHECK(rig.bring_up());
  UcHdcpAkeInit init;
  CHECK(hdcp.initiate_session(port, UcHdcpProtocol::Hdmi, &init) == UcHdcpStatus::Ok && matches(init.r_tx, 0x31000, 0, 8));
  CHECK(hdcp.close_session(port) == UcHdcpStatus::Ok);
  // Each message got its own host session (the model checks bits 63:56 and reuse).
  rig.model.hdcp_pending = 3;
  const uint64_t before = rig.time.total_delay_us();
  CHECK(hdcp.close_session(port) == UcHdcpStatus::Ok && rig.time.total_delay_us() - before >= 150'000);
  rig.model.hdcp_pending = 100;
  CHECK(hdcp.close_session(port) == UcHdcpStatus::Pending);
  rig.model.hdcp_pending = 0;
  CHECK(fw.requests.size() == 3);
  // A broken GSC reply.
  rig.model.reply_marker = 0;
  CHECK(hdcp.close_session(port) == UcHdcpStatus::BadReply);
  rig.model.reply_marker = FakeIntelUcGsc::kMarker;
  rig.model.result = UcGscEngineResult::Timeout;
  CHECK(hdcp.close_session(port) == UcHdcpStatus::TransportError);
  rig.model.result = UcGscEngineResult::Done;
  rig.random.fails = true;
  CHECK(hdcp.close_session(port) == UcHdcpStatus::TransportError);
  rig.random.fails = false;
  CHECK(fw.violations.empty());
  // Too large for one GSC message.
  uint8_t reply[16];
  uint32_t got = 0;
  Bytes big(4061, 0);
  CHECK(rig.gsc.exchange_message(18, 1, ConstByteView(big.data(), big.size()), ByteView(reply), &got, 1) == UcGscStatus::MessageTooLarge);
  // A reply larger than the caller's buffer.
  Bytes small_request(20, 0);
  small_request[2] = 1;
  CHECK(rig.gsc.exchange_message(18, 2, ConstByteView(small_request.data(), 20), ByteView(reply).first(3), &got, 1) == UcGscStatus::MessageTooLarge);
  CHECK(rig.model.violations().empty());
}

}  // namespace

int main() {
  test_pxp_pure();
  test_pxp_readiness();
  test_pxp_init();
  test_pxp_start();
  test_pxp_terminate();
  test_pxp_interrupts_and_suspend();
  test_pxp_42();
  test_pxp_threads();
  test_hdcp_pure();
  test_hdcp_flow();
  test_hdcp_gsc();
  if (g_failed) {
    printf("IntelUcPxpTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelUcPxpTest: all passed\n");
  return 0;
}
