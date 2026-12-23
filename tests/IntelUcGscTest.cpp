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

// The GSC and the HuC authentication (GuCHuC/IntelUcGsc, IntelUcHuc; docs/Hardware/Intel/GuCHuC.md 5.3, 7.5, 7.6, 8.12, 8.13, 14, 17):
// the message header and batches, the firmware load against the GSC model of FakeIntelUcGsc.hpp (stolen buffer, Wa_14018094691, FWSTS1,
// the MKHI version check), every reply check, the pending resubmissions of NEW_HUC_AUTH, the proxy against a fake CSME with every
// validation of 8.13, the interrupt enables, the Wa_14015076503 reset handshake, the GuC authentication over CT, and the user-space status.
#include <stdint.h>
#include <stdio.h>
#include <cstring>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeIntelUcCtGuc.hpp"
#include "FakeIntelUcGgtt.hpp"
#include "FakeIntelUcGsc.hpp"
#include "FakeIntelUcGuc.hpp"
#include "FakeIntelUcImages.hpp"
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcHuc.hpp"
#include "RegisterModel.hpp"

using namespace hardware::intel_uc;
using namespace hardware::driver;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

using Message = FakeIntelUcCtGuc::Message;
using Bytes = std::vector<uint8_t>;
constexpr uint64_t kFloor = 0x200000, kTop = 0xFEE00000;
constexpr uint32_t kHeci1 = 0x116000, kHeci2 = 0x117000;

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
const UcPlatform kLnlMedia = platform(UcPlatformId::LunarLake, 2004, 2000, true);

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

struct GscRig {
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
  explicit GscRig(const UcPlatform& platform = kMtlMedia) : p(platform), gsc(gt, primary, time, ggtt, model, arena, p, kFloor, kTop) {}
  bool fetch(uint16_t major = 102, size_t pad_to = 0) {
    fw.select(p, false);
    if (!fw.name()) return false;
    Bytes image = make_gsc(nullptr, major);
    if (pad_to > image.size()) image.resize(pad_to, 0x5A);
    files.add(fw.name(), image);
    MemoryFirmwareSource source = files.source();
    return fw.fetch(&source, ggtt, kFloor, kTop) == UcFetchResult::Ok;
  }
  void running(uint32_t state = 0) { gt.poke(kHeci1 + 0xC40, (1u << 9) | state); }
  std::vector<uint64_t> csr2() { return gt.writes_to(kHeci2 + 0x4); }
};

void test_pure() {
  Bytes buf(64, 0xEE);
  ByteWriter w(ByteView(buf.data(), buf.size()));
  uc_gsc_write_header(w, 17, 0x1100000000000022ull, 0x3344, 100);
  CHECK(w.ok() && w.position() == 36);
  const uint8_t expect[36] = {0x5A, 0x87, 0x78, 0xA5, 17, 0, 1, 0, 0x22, 0, 0, 0, 0, 0, 0, 0x11, 0x44, 0x33, 0, 0, 0, 0, 0, 0, 100, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
  CHECK(std::memcmp(buf.data(), expect, 36) == 0);
  UcGscHeader h;
  CHECK(uc_gsc_read_header(ConstByteView(buf.data(), 36), &h) && h.client == 17 && h.version == 1 && h.host_session == 0x1100000000000022ull &&
        h.gsc_handle == 0x3344 && h.size == 100 && h.flags == 0 && h.status == 0);
  CHECK(!uc_gsc_read_header(ConstByteView(buf.data(), 35), &h));
  for (int bit = 0; bit < 32; ++bit) {
    Bytes b(buf.begin(), buf.begin() + 36);
    b[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    CHECK(!uc_gsc_read_header(ConstByteView(b.data(), b.size()), &h));
  }
  uint32_t heci[8];
  uc_gsc_heci_packet(0x1'2345'6000ull, 64, 0x7000, 4096, heci);
  CHECK(heci[0] == 0x40000006 && heci[1] == 0x23456000 && heci[2] == 1 && heci[3] == 64 && heci[4] == 0x7000 && heci[5] == 0 && heci[6] == 4096 &&
        heci[7] == 0);
  uint32_t load[4];
  uc_gsc_fw_load_packet(0x800000, 4u << 20, load);
  CHECK(load[0] == 0x40400002 && load[1] == 0x800000 && load[2] == 0 && load[3] == (1024u | 0x80000000u));
  CHECK(proxy_hdr(2, 0x1234) == 0x12340002);
  // Kinds and HECI bases (5.3, 14).
  CHECK(uc_gsc_kind(kMtlMedia) == UcGscKind::DriverLoaded && uc_gsc_kind(platform(UcPlatformId::MeteorLake, 1270, 1300, false)) == UcGscKind::None);
  CHECK(uc_gsc_kind(platform(UcPlatformId::Dg2, 1255, 1255, false, true)) == UcGscKind::HeciGscfi);
  CHECK(uc_gsc_kind(platform(UcPlatformId::Battlemage, 2001, 1301, false, true)) == UcGscKind::None);
  CHECK(uc_gsc_kind(platform(UcPlatformId::TigerLake, 1200, 1200, false)) == UcGscKind::None);
  CHECK(uc_heci_bases(kMtlMedia).heci1 == 0x116000 && uc_heci_bases(kMtlMedia).heci2 == 0x117000);
  CHECK(uc_heci_bases(platform(UcPlatformId::Dg2, 1255, 1255, false)).heci1 == 0x373000 &&
        uc_heci_bases(platform(UcPlatformId::Battlemage, 2001, 1301, false)).heci2 == 0x374000);
  CHECK(uc_heci_bases(platform(UcPlatformId::Dg1, 1210, 1210, false)).heci1 == 0 && uc_heci_bases(platform(UcPlatformId::Dg1, 1210, 1210, false)).heci2 == 0x259000);
  CHECK(uc_heci_bases(platform(UcPlatformId::Pvc, 1260, 1260, false)).heci2 == 0x285000);
  for (int s = 0; s <= static_cast<int>(UcGscStatus::AuthTimeout); ++s) CHECK(uc_gsc_status_name(static_cast<UcGscStatus>(s))[0] != '?');
}

void test_load() {
  {
    GscRig rig(platform(UcPlatformId::MeteorLake, 1270, 1300, false));
    CHECK(rig.gsc.load(rig.fw) == UcGscStatus::NotSupported);
  }
  GscRig rig;
  CHECK(rig.gsc.load(rig.fw) == UcGscStatus::NoImage);
  CHECK(rig.fetch());
  CHECK(rig.gsc.load(rig.fw) == UcGscStatus::Ok);
  CHECK(rig.gsc.state() == UcGscState::Transferred && rig.fw.state() == UcFirmwareState::Transferred && rig.gsc.needs_flr());
  const std::vector<FakeIntelUcGsc::Batch> b = rig.model.batches();
  CHECK(b.size() == 2 && b[0].dwords[0] == 0x40400002 && b[1].client == 7);
  // The buffer: the file, then zeros, in a 4 MiB stolen-memory block.
  const Bytes loaded = rig.model.loaded();
  const Bytes& file = rig.files.data[0];
  CHECK(loaded.size() == 4u << 20 && std::memcmp(loaded.data(), file.data(), file.size()) == 0);
  bool zero = true;
  for (size_t i = file.size(); i < loaded.size(); ++i) zero &= loaded[i] == 0;
  CHECK(zero);
  bool stolen = false;
  for (const auto& block : rig.ggtt.blocks()) stolen |= block.live && block.bytes == (4u << 20) && block.place == UcMemoryPlace::Stolen;
  CHECK(stolen);
  CHECK(rig.primary.writes_to(0xE534).empty());   // Meteor Lake: no Wa_14018094691
  UcGscCompatibility compat;
  CHECK(rig.gsc.query_compatibility(&compat) == UcGscStatus::Ok && compat.project_major == 102 && compat.compat_major == 1 && compat.compat_minor == 7);
  CHECK(rig.model.violations().empty() && rig.ggtt.violations().empty());

  // Lunar Lake: Wa_14018094691 on the primary GT before the upload.
  {
    GscRig lnl(kLnlMedia);
    lnl.model.project_major = 104;
    CHECK(lnl.fetch(104));
    CHECK(lnl.gsc.load(lnl.fw) == UcGscStatus::Ok);
    CHECK(lnl.primary.writes_to(0xE534) == std::vector<uint64_t>({0x80000000u}));
    CHECK(lnl.model.violations().empty());
  }
  // Already loaded (a driver reload): no upload; proxy state 5 makes it Running.
  {
    GscRig again;
    CHECK(again.fetch());
    again.running(5);
    CHECK(again.gsc.load(again.fw) == UcGscStatus::Ok && again.gsc.state() == UcGscState::Running && again.fw.state() == UcFirmwareState::Running);
    CHECK(again.model.batches().size() == 1 && again.model.batches()[0].client == 7 && !again.gsc.needs_flr());
  }
  // Failures.
  const auto failing = [](auto setup, UcGscStatus expect, UcFirmwareState state) {
    GscRig r;
    CHECK(r.fetch());
    setup(r);
    CHECK(r.gsc.load(r.fw) == expect);
    CHECK(r.fw.state() == state);
    CHECK(r.gsc.state() == UcGscState::NotLoaded);
  };
  failing([](GscRig& r) { r.model.result = UcGscEngineResult::Timeout; }, UcGscStatus::EngineTimeout, UcFirmwareState::LoadFailed);
  failing([](GscRig& r) { r.model.result = UcGscEngineResult::Error; }, UcGscStatus::EngineError, UcFirmwareState::LoadFailed);
  failing([](GscRig& r) { r.model.init_completes = false; }, UcGscStatus::InitTimeout, UcFirmwareState::LoadFailed);
  failing([](GscRig& r) { r.model.project_major = 103; }, UcGscStatus::WrongVersion, UcFirmwareState::LoadFailed);
  failing([](GscRig& r) { r.model.compat_major = 2; }, UcGscStatus::WrongVersion, UcFirmwareState::LoadFailed);
  failing([](GscRig& r) { r.model.mkhi_result = 1; }, UcGscStatus::ReplyStatus, UcFirmwareState::LoadFailed);
  failing([](GscRig& r) { r.model.reply_marker = 0x12345678; }, UcGscStatus::BadReply, UcFirmwareState::LoadFailed);
  failing([](GscRig& r) { r.model.reply_status = 3; }, UcGscStatus::ReplyStatus, UcFirmwareState::LoadFailed);
  failing([](GscRig& r) { r.model.reply_size_delta = -1; }, UcGscStatus::BadReply, UcFirmwareState::LoadFailed);
  failing([](GscRig& r) { r.model.reply_size_delta = 8000; }, UcGscStatus::BadReply, UcFirmwareState::LoadFailed);
  failing([](GscRig& r) { r.model.skip_reply = true; }, UcGscStatus::BadReply, UcFirmwareState::LoadFailed);   // the poisoned header stays
  failing([](GscRig& r) { r.ggtt.fail_after(0); }, UcGscStatus::OutOfMemory, UcFirmwareState::Loadable);
  {
    GscRig big;
    CHECK(big.fetch(102, (4u << 20) + 1));
    CHECK(big.gsc.load(big.fw) == UcGscStatus::TooLarge && big.model.batches().empty());
  }
  // The init wait is 500 ms.
  {
    GscRig slow;
    CHECK(slow.fetch());
    slow.model.init_us = 499'000;
    CHECK(slow.gsc.load(slow.fw) == UcGscStatus::Ok);
    GscRig late;
    CHECK(late.fetch());
    late.model.init_us = 510'000;
    CHECK(late.gsc.load(late.fw) == UcGscStatus::InitTimeout);
  }
  // A GT reset keeps the GSC; an FLR loses it.
  rig.gsc.lost_power();
  CHECK(rig.gsc.state() == UcGscState::NotLoaded && !rig.gsc.needs_flr() && rig.fw.state() == UcFirmwareState::Loadable);
  // MKHI query needs the firmware.
  GscRig cold;
  CHECK(cold.gsc.query_compatibility(&compat) == UcGscStatus::NotLoaded);
}

void test_huc_auth_by_gsc() {
  GscRig rig;
  uint32_t pxp = 77;
  CHECK(rig.gsc.authenticate_huc(0x12345000, 0x8000, &pxp) == UcGscStatus::NotLoaded);
  rig.running(5);
  CHECK(!rig.gsc.huc_authenticated());
  CHECK(rig.gsc.authenticate_huc(0x1'2345'6000ull, 0x8000, &pxp) == UcGscStatus::Ok && pxp == 0 && rig.gsc.huc_authenticated());
  CHECK(rig.model.huc_address == 0x1'2345'6000ull && rig.model.huc_size == 0x8000);
  CHECK(rig.model.batches().size() == 1 && rig.model.batches()[0].client == 17 && rig.model.batches()[0].input.size() == 36 + 28);
  // Pending twice: resubmitted with the GSC's handle, 50 ms apart.
  {
    GscRig r;
    r.running(5);
    r.model.pending_replies = 2;
    const uint64_t t0 = r.time.now_us();
    CHECK(r.gsc.authenticate_huc(0x400000, 0x1000, &pxp) == UcGscStatus::Ok);
    CHECK(r.model.batches().size() == 3 && r.time.now_us() - t0 >= 100'000);
    CHECK(r.model.violations().empty());
  }
  {
    GscRig r;
    r.running(5);
    r.model.pending_replies = 5;
    CHECK(r.gsc.authenticate_huc(0x400000, 0x1000, &pxp) == UcGscStatus::Pending && r.model.batches().size() == 5);
  }
  {
    GscRig r;
    r.running(5);
    r.model.pxp_status = 0x4013;   // already authenticated
    CHECK(r.gsc.authenticate_huc(0x400000, 0x1000, &pxp) == UcGscStatus::Ok && pxp == 0x4013);
  }
  {
    GscRig r;
    r.running(5);
    r.model.pxp_status = 0x1002;
    CHECK(r.gsc.authenticate_huc(0x400000, 0x1000, &pxp) == UcGscStatus::ReplyStatus && pxp == 0x1002);
  }
  {
    GscRig r;
    r.running(5);
    r.model.auth_sets_bit = false;
    CHECK(r.gsc.authenticate_huc(0x400000, 0x1000, &pxp) == UcGscStatus::AuthTimeout);
  }
  {
    GscRig r;
    r.running(5);
    r.model.reply_size_delta = -1;   // shorter than header + PXP header
    CHECK(r.gsc.authenticate_huc(0x400000, 0x1000, &pxp) == UcGscStatus::BadReply);
  }
  CHECK(rig.model.violations().empty());
}

void test_proxy() {
  GscRig rig;
  FakeCsme csme;
  CHECK(rig.gsc.start_proxy(csme) == UcGscStatus::NotLoaded);
  CHECK(rig.fetch());
  CHECK(rig.gsc.load(rig.fw) == UcGscStatus::Ok);
  rig.time.advance(1000);
  CHECK(rig.gsc.start_proxy(csme) == UcGscStatus::Ok);
  CHECK(rig.gsc.state() == UcGscState::Running && rig.fw.state() == UcFirmwareState::Running);
  // CSME got the GSC's proxy header and payload.
  CHECK(csme.sent.size() == 1);
  if (csme.sent.size() == 1) {
    const Bytes want = {0x02, 0, 8, 0, 0, 0, 2, 0, 0, 0, 3, 0, 0, 0, 0, 0, 1, 2, 3, 4, 5, 6, 7, 8};
    CHECK(csme.sent[0] == want);
  }
  // CSME's answer went back to the GSC in a client-10 message: query, answer.
  const std::vector<FakeIntelUcGsc::Batch> b = rig.model.batches();
  CHECK(b.size() == 4 && b[2].client == 10 && b[3].client == 10 && b[3].input.size() == 36 + 16 + 3);
  // HECI2 CSR: IE set, IS acknowledged, never RST.
  const std::vector<uint64_t> csr = rig.csr2();
  bool rst = false, ie = false, is = false;
  for (uint64_t v : csr) rst |= (v & 0x10) != 0, ie |= (v & 1) != 0, is |= (v & 2) != 0;
  CHECK(!rst && ie && is);
  CHECK(rig.model.violations().empty());
  // Another exchange on a HECI2 interrupt, with three CSME round trips.
  rig.model.proxy_rounds = 3;
  CHECK(rig.gsc.proxy_exchange(csme) == UcGscStatus::Ok && rig.model.csme_rounds() == 3 && csme.sent.size() == 4);

  const auto failing = [](auto setup, UcGscStatus expect) {
    GscRig r;
    r.running(0);
    FakeCsme c;
    c.time = &r.time;
    setup(r, c);
    CHECK(r.gsc.start_proxy(c) == expect);
  };
  failing([](GscRig&, FakeCsme& c) { c.send_fails = true; }, UcGscStatus::CsmeError);
  failing([](GscRig&, FakeCsme& c) { c.receive_fails = true; }, UcGscStatus::CsmeError);
  failing([](GscRig&, FakeCsme& c) { c.is_bound = false; }, UcGscStatus::CsmeUnavailable);
  failing([](GscRig&, FakeCsme& c) { c.is_bound = false, c.bind_after_us = 5'000'000; }, UcGscStatus::Ok);
  failing([](GscRig& r, FakeCsme&) { r.model.gsc_source = 0x10000; }, UcGscStatus::ProxyProtocol);
  failing([](GscRig& r, FakeCsme&) { r.model.gsc_destination = 0x10000; }, UcGscStatus::ProxyProtocol);
  failing([](GscRig& r, FakeCsme&) { r.model.gsc_type = 0; }, UcGscStatus::ProxyProtocol);
  failing([](GscRig& r, FakeCsme&) { r.model.to_csme_payload.clear(); }, UcGscStatus::ProxyProtocol);   // payload of length 0
  failing([](GscRig& r, FakeCsme&) { r.model.gsc_type = 4, r.model.to_csme_payload.clear(); }, UcGscStatus::Ok);
  failing([](GscRig& r, FakeCsme&) { r.model.reply_size_delta = -4; }, UcGscStatus::ProxyProtocol);   // length past the message
  failing([](GscRig&, FakeCsme& c) { c.answer_source = 0x20000; }, UcGscStatus::ProxyProtocol);
  failing([](GscRig&, FakeCsme& c) { c.answer_destination = 0x10000; }, UcGscStatus::ProxyProtocol);
  failing([](GscRig&, FakeCsme& c) { c.answer_length_delta = 1; }, UcGscStatus::ProxyProtocol);
  failing([](GscRig&, FakeCsme& c) { c.short_answer = 15; }, UcGscStatus::ProxyProtocol);
  failing([](GscRig& r, FakeCsme&) { r.model.end_status = 1; }, UcGscStatus::ProxyProtocol);
  failing([](GscRig& r, FakeCsme&) { r.model.proxy_reaches_state5 = false; }, UcGscStatus::ProxyTimeout);
  failing([](GscRig& r, FakeCsme&) { r.model.proxy_rounds = 1000; }, UcGscStatus::ProxyProtocol);   // more than 64 rounds
  failing([](GscRig& r, FakeCsme&) { r.model.result = UcGscEngineResult::Timeout; }, UcGscStatus::EngineTimeout);
  failing([](GscRig& r, FakeCsme&) { r.ggtt.fail_after(0); }, UcGscStatus::OutOfMemory);
}

void test_interrupts_and_reset() {
  GscRig rig;
  rig.gsc.enable_interrupts(0x0001);
  CHECK(rig.gt.writes_to(0x190044) == std::vector<uint64_t>({0x4021}));
  CHECK(rig.gt.writes_to(0x1900F4) == std::vector<uint64_t>({0xFFFFFFDEu}));
  CHECK(rig.gt.writes_to(0x1900E4) == std::vector<uint64_t>({0xBFFFFFFFu}));
  rig.gsc.disable_interrupts();
  CHECK(rig.gt.writes_to(0x190044).back() == 0 && rig.gt.writes_to(0x1900F4).back() == 0xFFFFFFFFu && rig.gt.writes_to(0x1900E4).back() == 0xFFFFFFFFu);
  {
    GscRig dg2(platform(UcPlatformId::Dg2, 1255, 1255, false, true));
    dg2.gsc.enable_interrupts(0x0001);
    CHECK(dg2.gt.writes_to(0x190044) == std::vector<uint64_t>({0x4000}) && dg2.gt.writes_to(0x1900F4) == std::vector<uint64_t>({0xFFFFBFFFu}));
    CHECK(dg2.gt.writes_to(0x1900E4).empty());
    dg2.gsc.disable_interrupts();
    CHECK(dg2.gt.writes_to(0x1900E4).empty() && dg2.gt.writes_to(0x190044).back() == 0);
  }
  {
    GscRig tgl(platform(UcPlatformId::TigerLake, 1200, 1200, false));
    tgl.gsc.enable_interrupts(1);
    tgl.gsc.disable_interrupts();
    CHECK(tgl.gt.writes().empty());
  }
  // Wa_14015076503 (Meteor Lake, media 13.00): only with the firmware loaded.
  rig.gt.clear_log();
  rig.gsc.prepare_engine_reset();
  CHECK(rig.gt.writes().empty());
  rig.running(5);
  rig.gt.poke(kHeci2 + 0x4, 0x19);   // IE, RDY and RST read back set: RST must not be written back
  const uint64_t t0 = rig.time.now_us();
  rig.gsc.prepare_engine_reset();
  CHECK((rig.gt.peek(kHeci2 + 0xC4C) & 1) == 1 && rig.time.now_us() - t0 >= 200'000);
  CHECK(rig.csr2().size() == 1 && rig.csr2()[0] == (0x19u & ~0x10u) + 4);
  rig.gt.poke(0x11CA28, 3);
  CHECK(rig.gsc.finish_engine_reset() && (rig.gt.peek(kHeci2 + 0xC4C) & 1) == 0);
  rig.gt.poke(0x11CA28, 1);   // timer expired: dead
  CHECK(!rig.gsc.finish_engine_reset() && rig.gsc.state() == UcGscState::NotLoaded);
  {
    GscRig lnl(kLnlMedia);   // media 20.00: no handshake
    lnl.running(5);
    lnl.gsc.prepare_engine_reset();
    CHECK(lnl.gt.writes().empty());
  }
}

// --- HuC

struct HucRig {
  FakeDriverTime time;
  FakeIntelUcGuc guc{time, false, true};
  FakeIntelUcGgtt ggtt;
  FakeIntelUcCtGuc model{guc, ggtt};
  DmaArena arena;
  UcPlatform p = kMtlMedia;
  UcMmioTransport mmio{guc.gt, time, p};
  UcCtChannel ct{mmio, ggtt, time, p, kFloor, kTop};
  FakeIntelUcGsc gsc_model{guc.gt, time, ggtt};
  UcGsc gsc{guc.gt, guc.gt, time, ggtt, gsc_model, arena, p, kFloor, kTop};
  UcHuc huc{guc.gt, time, p};
  UcFirmware fw{arena, UcFirmwareKind::Huc};
  Files files;
  std::vector<std::vector<uint32_t>> sent;
  bool refuse = false, sets_bit = true;
  HucRig() {
    model.on_message = [this](const Message& m) {
      sent.push_back(m.hxg);
      if (m.hxg[0] == 0x4000 && sets_bit && !refuse) time.at(3'000, [this] { guc.gt.poke_bits(0xC1DC, 1); });
      return std::vector<Message>{refuse ? FakeIntelUcCtGuc::reply_failure(m.fence, 0x30, 0) : FakeIntelUcCtGuc::reply_success(m.fence, 0)};
    };
    CHECK(ct.enable() == UcCtStatus::Ok);
  }
  bool transfer() {
    fw.select(p, false);
    files.add(fw.name(), make_huc_cpd());
    MemoryFirmwareSource source = files.source();
    return fw.fetch(&source, ggtt, kFloor, kTop) == UcFetchResult::Ok && fw.mark_loadable() && fw.mark_transferred();
  }
};

void test_huc() {
  CHECK(uc_huc_auth_scheme(platform(UcPlatformId::Skylake, 900, 900, false)) == UcHucAuthScheme::Guc);
  CHECK(uc_huc_auth_scheme(platform(UcPlatformId::TigerLake, 1200, 1200, false)) == UcHucAuthScheme::Guc);
  CHECK(uc_huc_auth_scheme(platform(UcPlatformId::Dg1, 1210, 1210, false, true)) == UcHucAuthScheme::Guc);
  CHECK(uc_huc_auth_scheme(platform(UcPlatformId::Dg2, 1255, 1255, false, true)) == UcHucAuthScheme::GscOnly);
  CHECK(uc_huc_auth_scheme(kMtlMedia) == UcHucAuthScheme::GucThenGsc && uc_huc_auth_scheme(kLnlMedia) == UcHucAuthScheme::GucThenGsc);
  // Status registers: HUC_STATUS2 bit 7 on Gen9, HUC_KERNEL_LOAD_INFO bit 0 after.
  {
    FakeDriverTime t;
    RegisterModel r("gt", 0x400000);
    UcHuc gen9(r, t, platform(UcPlatformId::Skylake, 900, 900, false));
    UcHuc gen12(r, t, platform(UcPlatformId::TigerLake, 1200, 1200, false));
    r.poke(0xC1DC, 1);
    CHECK(!gen9.guc_authenticated() && gen12.guc_authenticated());
    r.poke(0xC1DC, 0);
    r.poke(0xD3B0, 0x80);
    CHECK(gen9.guc_authenticated() && !gen12.guc_authenticated());
  }

  HucRig rig;
  CHECK(rig.huc.authenticate_by_guc(rig.ct, rig.fw) == UcHucStatus::NotReady);
  CHECK(rig.transfer());
  uint32_t signature = 0;
  CHECK(UcHuc::signature_ggtt(rig.fw, &signature) && signature == rig.fw.ggtt() + rig.fw.css().signature_offset());
  CHECK(rig.fw.css().css_offset != 0);   // the CSS sits inside the CPD
  CHECK(uc_huc_user_status(rig.fw.state(), UcFetchResult::Ok, rig.huc.scheme(), false) == UcHucUserStatus::NotLoaded);
  // The GSC step before the GuC's: refused.
  CHECK(rig.huc.authenticate_by_gsc(rig.gsc, rig.fw) == UcHucStatus::NotReady);
  CHECK(rig.huc.authenticate_by_guc(rig.ct, rig.fw) == UcHucStatus::Ok && rig.fw.state() == UcFirmwareState::Running);
  CHECK(rig.sent.size() == 1 && rig.sent[0] == std::vector<uint32_t>({0x00004000, signature}));
  CHECK(uc_huc_user_status(rig.fw.state(), UcFetchResult::Ok, rig.huc.scheme(), rig.gsc.huc_authenticated()) == UcHucUserStatus::ClearMediaOnly);
  // The GSC step: NotLoaded until the GSC firmware runs.
  CHECK(rig.huc.authenticate_by_gsc(rig.gsc, rig.fw) == UcHucStatus::Gsc && rig.huc.gsc_status() == UcGscStatus::NotLoaded);
  rig.guc.gt.poke(kHeci1 + 0xC40, (1u << 9) | 5);
  CHECK(rig.huc.authenticate_by_gsc(rig.gsc, rig.fw) == UcHucStatus::Ok);
  CHECK(rig.gsc_model.huc_address == rig.fw.ggtt() && rig.gsc_model.huc_size == rig.fw.size());
  CHECK(uc_huc_user_status(rig.fw.state(), UcFetchResult::Ok, rig.huc.scheme(), rig.gsc.huc_authenticated()) == UcHucUserStatus::Authenticated);
  CHECK(uc_huc_user_status_value(UcHucUserStatus::Authenticated) == 1 && uc_huc_user_status_value(UcHucUserStatus::ClearMediaOnly) == 2);
  // Already authenticated: no further message.
  const size_t batches = rig.gsc_model.batches().size();
  CHECK(rig.huc.authenticate_by_gsc(rig.gsc, rig.fw) == UcHucStatus::Ok && rig.gsc_model.batches().size() == batches);
  // After a GuC reset the firmware goes back to Loadable; once transferred again with the bit still set nothing is sent.
  rig.fw.guc_was_reset();
  CHECK(rig.fw.mark_transferred());
  CHECK(rig.huc.authenticate_by_guc(rig.ct, rig.fw) == UcHucStatus::Ok && rig.sent.size() == 1);
  CHECK(rig.model.violations().empty() && rig.gsc_model.violations().empty());

  {
    HucRig r;
    CHECK(r.transfer());
    r.refuse = true;
    CHECK(r.huc.authenticate_by_guc(r.ct, r.fw) == UcHucStatus::Transport && r.fw.state() == UcFirmwareState::LoadFailed);
    CHECK(uc_huc_user_status(r.fw.state(), UcFetchResult::Ok, r.huc.scheme(), false) == UcHucUserStatus::LoadFailed);
  }
  {
    HucRig r;
    CHECK(r.transfer());
    r.sets_bit = false;
    const uint64_t t0 = r.time.now_us();
    CHECK(r.huc.authenticate_by_guc(r.ct, r.fw) == UcHucStatus::AuthTimeout && r.fw.state() == UcFirmwareState::LoadFailed);
    CHECK(r.time.now_us() - t0 >= 100'000);
  }
  {
    HucRig r;
    CHECK(r.transfer());
    r.gsc_model.pxp_status = 0x101A;
    CHECK(r.huc.authenticate_by_guc(r.ct, r.fw) == UcHucStatus::Ok);
    r.guc.gt.poke(kHeci1 + 0xC40, 1u << 9);
    CHECK(r.huc.authenticate_by_gsc(r.gsc, r.fw) == UcHucStatus::Gsc && r.huc.gsc_status() == UcGscStatus::ReplyStatus && r.huc.pxp_status() == 0x101A);
  }
  {
    FakeDriverTime t;
    RegisterModel r("gt", 0x400000);
    UcHuc tgl(r, t, platform(UcPlatformId::TigerLake, 1200, 1200, false));
    DmaArena arena;
    UcFirmware fw(arena, UcFirmwareKind::Huc);
    FakeIntelUcGgtt g;
    FakeIntelUcGsc m(r, t, g);
    UcGsc none(r, r, t, g, m, arena, platform(UcPlatformId::TigerLake, 1200, 1200, false), kFloor, kTop);
    CHECK(tgl.authenticate_by_gsc(none, fw) == UcHucStatus::NotSupported);
    UcHuc dg2(r, t, platform(UcPlatformId::Dg2, 1255, 1255, false, true));
    HucRig unused;
    CHECK(dg2.authenticate_by_guc(unused.ct, fw) == UcHucStatus::NotSupported);
  }
  // User status for every firmware state (17).
  using S = UcFirmwareState;
  const UcHucAuthScheme g = UcHucAuthScheme::Guc;
  CHECK(uc_huc_user_status(S::NotSupported, UcFetchResult::Ok, g, false) == UcHucUserStatus::NoDevice);
  CHECK(uc_huc_user_status(S::Disabled, UcFetchResult::Ok, g, false) == UcHucUserStatus::Disabled);
  CHECK(uc_huc_user_status(S::Missing, UcFetchResult::Missing, g, false) == UcHucUserStatus::Missing);
  CHECK(uc_huc_user_status(S::Error, UcFetchResult::BadImage, g, false) == UcHucUserStatus::InvalidImage);
  CHECK(uc_huc_user_status(S::Selected, UcFetchResult::OutOfMemory, g, false) == UcHucUserStatus::NoMemory);
  CHECK(uc_huc_user_status(S::Selected, UcFetchResult::Ok, g, false) == UcHucUserStatus::NotLoaded);
  CHECK(uc_huc_user_status(S::Loadable, UcFetchResult::Ok, g, false) == UcHucUserStatus::NotLoaded);
  CHECK(uc_huc_user_status(S::Running, UcFetchResult::Ok, g, false) == UcHucUserStatus::Authenticated);
  CHECK(uc_huc_user_status_value(UcHucUserStatus::NoDevice) == -19 && uc_huc_user_status_value(UcHucUserStatus::Disabled) == -95 &&
        uc_huc_user_status_value(UcHucUserStatus::Missing) == -65 && uc_huc_user_status_value(UcHucUserStatus::InvalidImage) == -8 &&
        uc_huc_user_status_value(UcHucUserStatus::NoMemory) == -12 && uc_huc_user_status_value(UcHucUserStatus::LoadFailed) == -5 &&
        uc_huc_user_status_value(UcHucUserStatus::NotLoaded) == 0);
}

}  // namespace

int main() {
  test_pure();
  test_load();
  test_huc_auth_by_gsc();
  test_proxy();
  test_interrupts_and_reset();
  test_huc();
  if (g_failed) {
    printf("IntelUcGscTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelUcGscTest: all passed\n");
  return 0;
}
