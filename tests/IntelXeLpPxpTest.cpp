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

// The PXP arbitration session (docs/Hardware/Intel/Gen12XeLP.md 13.3) against models written from that section:
//  - KCR: KCR_INIT masked, KCR_GLOBAL_TERMINATE and the crypto bank plain, KCR_SIP reads what the models set;
//  - the CSME's "PXP" client (FakeMei): answers "initialise session" by putting session 0xf in play (KCR_SIP bit 15) and "invalidate
//    stream key" with its one-dword reply, optionally raising the state-reset-complete event; every reply field can be broken;
//  - the video engine: a recording one (any result), and the whole-GPU model of FakeIntelXeLpMachine.hpp, where the termination batch
//    runs from a ring of the kernel's own on VCS0 and its CRYPTO_KEY_EXCHANGE takes the session out of play.
// Expected bytes and dwords are 13.3's message layout and table.
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <thread>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeIntelXeLpMachine.hpp"
#include "RegisterModel.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpGt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpGtHardware.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpPxp.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpRegisters.hpp"

using namespace hardware::intel_xelp;
using drivertest::FakeDriverTime;
using drivertest::FakeIntelXeLpMachine;
using drivertest::RegisterModel;
using hardware::intel_mem::EngineClass;
using hardware::intel_mem::MemStatus;
using hardware::intel_mem::Platform;

static int g_failed = 0;
#define CHECK(...)                                                              \
  do {                                                                          \
    if (!(__VA_ARGS__)) {                                                       \
      fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #__VA_ARGS__); \
      ++g_failed;                                                               \
    }                                                                           \
  } while (0)

namespace {

constexpr uint32_t kSipArb = 1u << 15;
constexpr uint32_t kResetComplete = 1u << 3;
const uint32_t kTermination[16] = {0x68000300, 0x13000001, 0, 0, 0x0700000f, 0x68000300, 0x13604001, 0x184, 0,
                                   0x68000300, 0x76090000, 0, 0x68000300, 0, 0x05000000, 0};

XeLpFeatures features_for(uint16_t device) {
  XeLpIdentity id;
  CHECK(identify(kIntelVendor, device, 0, &id));
  return features_of(id);
}

uint32_t le32_at(const std::vector<uint8_t>& b, size_t at) {
  return at + 4 <= b.size() ? uint32_t{b[at]} | uint32_t{b[at + 1]} << 8 | uint32_t{b[at + 2]} << 16 | uint32_t{b[at + 3]} << 24 : 0xDEADu;
}
void put32(std::vector<uint8_t>& b, uint32_t v) {
  for (int i = 0; i < 4; ++i) b.push_back(static_cast<uint8_t>(v >> (8 * i)));
}

void define_kcr(RegisterModel& regs) {
  regs.define(reg::kcr::kKcrInit);
  regs.define(reg::kcr::kKcrGlobalTerminate);
  regs.define(reg::kcr::kKcrSip);
  regs.define(reg::kCryptoRsvdIntrEnable);
  regs.define(reg::kCryptoRsvdIntrMask).reset_value(0xFFFFFFFFu);
}

struct FakeMei final : hardware::intel_uc::IUcPxpMeiClient {
  RegisterModel& regs;
  XeLpPxpSession* session = nullptr;
  bool is_bound = true;
  bool transport_fails = false;
  bool session_comes_up = true;
  bool complete_on_invalidate = true;   // raise the reset-complete event while answering "invalidate"
  uint32_t status = 0;                  // the status every reply carries
  int32_t command_delta = 0;            // added to the command id of the reply
  uint32_t api = 0x00040002;
  int32_t truncate_to = -1;             // the reply cut to this many bytes
  uint32_t invalidate_payload = 4;
  std::vector<std::vector<uint8_t>> requests;

  explicit FakeMei(RegisterModel& r) : regs(r) {}
  bool bound() override { return is_bound; }
  bool exchange(ConstByteView request, ByteView reply, uint32_t* received) override {
    requests.emplace_back(request.data(), request.data() + request.size());
    if (transport_fails) return false;
    const std::vector<uint8_t>& q = requests.back();
    const uint32_t command = le32_at(q, 4);
    const uint32_t payload = command == 0x7 ? invalidate_payload : 0;
    std::vector<uint8_t> r;
    put32(r, api);
    put32(r, command + command_delta);
    put32(r, status);
    put32(r, payload);
    for (uint32_t i = 0; i < payload; ++i) r.push_back(0);
    if (status == 0 && command == 0x1e && session_comes_up) regs.poke(reg::kcr::kKcrSip, regs.peek(reg::kcr::kKcrSip) | kSipArb);
    if (status == 0 && command == 0x7 && complete_on_invalidate && session) session->handle_interrupt(kResetComplete);
    if (truncate_to >= 0 && static_cast<size_t>(truncate_to) < r.size()) r.resize(truncate_to);
    if (r.size() > reply.size()) return false;
    memcpy(reply.data(), r.data(), r.size());
    *received = static_cast<uint32_t>(r.size());
    return true;
  }
};

struct RecordingEngine final : IXeLpPxpEngine {
  RegisterModel& regs;
  MemStatus result = MemStatus::Ok;
  bool clears_session = true;
  std::vector<std::vector<uint32_t>> batches;
  std::vector<uint64_t> timeouts;
  explicit RecordingEngine(RegisterModel& r) : regs(r) {}
  MemStatus run_video_batch(ArrayView<const uint32_t> batch, uint64_t timeout_us) override {
    batches.emplace_back(batch.begin(), batch.end());
    timeouts.push_back(timeout_us);
    if (result == MemStatus::Ok && clears_session) regs.poke(reg::kcr::kKcrSip, regs.peek(reg::kcr::kKcrSip) & ~kSipArb);
    return result;
  }
};

struct Rig {
  RegisterModel regs{"kcr", 4u << 20};
  FakeDriverTime time;
  FakeMei mei{regs};
  RecordingEngine engine{regs};
  XeLpPxpSession session;
  explicit Rig(uint16_t device = 0x9a49) : session(features_for(device), regs, time, mei, engine) {
    define_kcr(regs);
    mei.session = &session;
  }
};

bool same_batch(const std::vector<uint32_t>& got) {
  if (got.size() != 16) return false;
  for (uint32_t i = 0; i < 16; ++i)
    if (got[i] != kTermination[i]) return false;
  return true;
}

// Start, a second start, termination on request, the reset-complete event, start again.
void test_start_and_terminate() {
  Rig r;
  CHECK(r.session.supported());
  CHECK(r.session.start_session() == XeLpPxpStatus::NotReady);   // before init()
  CHECK(r.mei.requests.empty());
  CHECK(r.session.init() == XeLpPxpStatus::Ok && r.session.state() == XeLpPxpState::Ready);
  CHECK(r.regs.peek(reg::kCryptoRsvdIntrEnable) == 0x000e0000u && r.regs.peek(reg::kCryptoRsvdIntrMask) == 0xfff1ffffu);

  CHECK(r.session.start_session() == XeLpPxpStatus::Ok);
  CHECK(r.session.state() == XeLpPxpState::Active && r.session.active() && r.session.key_instance() == 1);
  CHECK(r.regs.writes_to(reg::kcr::kKcrInit) == (std::vector<uint64_t>{0x40004000u}));
  // 13.3: API 4.2, command 0x1e, payload length 8: protection mode 2 and session 0xf.
  CHECK(r.mei.requests.size() == 1);
  const std::vector<uint8_t>& init = r.mei.requests[0];
  CHECK(init.size() == 24 && le32_at(init, 0) == 0x00040002u && le32_at(init, 4) == 0x1eu && le32_at(init, 12) == 8u);
  CHECK(le32_at(init, 16) == 2u && le32_at(init, 20) == 0xfu);
  CHECK(r.session.start_session() == XeLpPxpStatus::Ok && r.mei.requests.size() == 1);   // already active

  // Termination: the batch of 13.3 with the video class's timeout, the session out of play, the global terminate, then invalidate.
  r.mei.complete_on_invalidate = false;
  CHECK(r.session.terminate() == XeLpPxpStatus::Ok);
  CHECK(r.engine.batches.size() == 1 && same_batch(r.engine.batches[0]));
  CHECK(r.engine.timeouts[0] == XeLpPxpSession::batch_timeout_us() && r.engine.timeouts[0] != 0);
  CHECK(r.regs.writes_to(reg::kcr::kKcrGlobalTerminate) == (std::vector<uint64_t>{1u}));
  CHECK(r.mei.requests.size() == 2);
  const std::vector<uint8_t>& inv = r.mei.requests[1];
  // Stream id: session valid (bit 0), display type (bit 1 clear), session 0xf in bits 17:2; three reserved dwords.
  CHECK(inv.size() == 28 && le32_at(inv, 4) == 0x7u && le32_at(inv, 8) == (1u | (0xfu << 2)) && le32_at(inv, 12) == 12u);
  CHECK(le32_at(inv, 16) == 0 && le32_at(inv, 20) == 0 && le32_at(inv, 24) == 0);
  CHECK(!r.session.active() && r.session.key_instance() == 2);
  CHECK(r.session.state() == XeLpPxpState::Terminating);
  // Without the reset-complete event a start waits 250 ms, then reports NotReady and sends nothing.
  const uint64_t t0 = r.time.now_us();
  CHECK(r.session.start_session() == XeLpPxpStatus::NotReady);
  CHECK(r.time.now_us() - t0 >= pxp::kSessionTimeoutUs && r.mei.requests.size() == 2);
  // Bit 3 completes it; the event alone needs no work.
  CHECK(!r.session.handle_interrupt(kResetComplete));
  CHECK(r.session.process_events() == XeLpPxpStatus::Ok && r.session.state() == XeLpPxpState::Ready);
  CHECK(r.session.start_session() == XeLpPxpStatus::Ok && r.session.state() == XeLpPxpState::Active);
  CHECK(r.regs.writes_to(reg::kcr::kKcrInit).size() == 2);

  // With the event raised during the exchange the termination ends Ready.
  r.mei.complete_on_invalidate = true;
  CHECK(r.session.terminate() == XeLpPxpStatus::Ok && r.session.state() == XeLpPxpState::Ready);
  r.session.fini();
  CHECK(r.session.state() == XeLpPxpState::Off);
  CHECK(r.regs.peek(reg::kCryptoRsvdIntrEnable) == 0 && r.regs.peek(reg::kCryptoRsvdIntrMask) == 0xFFFFFFFFu);
  CHECK(r.session.terminate() == XeLpPxpStatus::NotReady);
  CHECK(r.regs.violations().empty());
}

// Events 1 and 2: inactive at once (the key instance moves in the interrupt routine), the termination on the worker or the next start.
void test_events() {
  for (uint32_t bit : {1u << 1, 1u << 2}) {
    Rig r;
    CHECK(r.session.init() == XeLpPxpStatus::Ok && r.session.start_session() == XeLpPxpStatus::Ok);
    CHECK(r.session.handle_interrupt(bit));
    CHECK(!r.session.active() && r.session.key_instance() == 2);
    CHECK(r.engine.batches.empty());
    CHECK(r.session.process_events() == XeLpPxpStatus::Ok);
    CHECK(r.engine.batches.size() == 1 && r.session.state() == XeLpPxpState::Ready && r.session.key_instance() == 2);
    // A second event before the next start: start runs the termination first, then starts.
    CHECK(r.session.start_session() == XeLpPxpStatus::Ok);
    CHECK(r.session.handle_interrupt(bit | kResetComplete));
    CHECK(r.session.start_session() == XeLpPxpStatus::Ok);
    CHECK(r.engine.batches.size() == 2 && r.session.state() == XeLpPxpState::Active && r.session.key_instance() == 3);
    // Nothing pending: process_events does nothing.
    CHECK(r.session.process_events() == XeLpPxpStatus::Ok && r.engine.batches.size() == 2);
  }
  // Bit 0 and the other bits mean nothing to PXP.
  Rig r;
  CHECK(!r.session.handle_interrupt(1u << 0) && !r.session.handle_interrupt(0));
}

// Every way a start fails.
void test_start_failures() {
  struct Case {
    const char* what;
    void (*set)(Rig&);
    XeLpPxpStatus want;
  };
  const Case cases[] = {
      {"not bound", [](Rig& r) { r.mei.is_bound = false; }, XeLpPxpStatus::NotReady},
      {"transport", [](Rig& r) { r.mei.transport_fails = true; }, XeLpPxpStatus::TransportError},
      {"wrong api", [](Rig& r) { r.mei.status = 0x1002; }, XeLpPxpStatus::WrongApi},
      {"not ready", [](Rig& r) { r.mei.status = 0x100e; }, XeLpPxpStatus::NotReady},
      {"kf1 not verified", [](Rig& r) { r.mei.status = 0x101a; }, XeLpPxpStatus::Disabled},
      {"kf1 bad", [](Rig& r) { r.mei.status = 0x101f; }, XeLpPxpStatus::Disabled},
      {"not permitted", [](Rig& r) { r.mei.status = 0x4013; }, XeLpPxpStatus::NotPermitted},
      {"other status", [](Rig& r) { r.mei.status = 0x5; }, XeLpPxpStatus::FirmwareError},
      {"other command", [](Rig& r) { r.mei.command_delta = 1; }, XeLpPxpStatus::BadReply},
      {"other api", [](Rig& r) { r.mei.api = 0x00040003; }, XeLpPxpStatus::BadReply},
      {"short reply", [](Rig& r) { r.mei.truncate_to = 15; }, XeLpPxpStatus::BadReply},
      {"no session", [](Rig& r) { r.mei.session_comes_up = false; }, XeLpPxpStatus::SessionTimeout},
  };
  for (const Case& c : cases) {
    Rig r;
    CHECK(r.session.init() == XeLpPxpStatus::Ok);
    c.set(r);
    const uint64_t t0 = r.time.now_us();
    const XeLpPxpStatus st = r.session.start_session();
    if (st != c.want) fprintf(stderr, "  %s: %s\n", c.what, xelp_pxp_status_name(st));
    CHECK(st == c.want && !r.session.active());
    if (c.want == XeLpPxpStatus::SessionTimeout) CHECK(r.time.now_us() - t0 >= pxp::kSessionTimeoutUs);
    if (c.want == XeLpPxpStatus::Disabled) {
      // For good: init, start and resume all refuse.
      CHECK(r.session.state() == XeLpPxpState::Disabled);
      r.mei.status = 0;
      CHECK(r.session.init() == XeLpPxpStatus::Disabled && r.session.start_session() == XeLpPxpStatus::Disabled);
      r.session.suspend();
      CHECK(r.session.resume() == XeLpPxpStatus::Disabled);
    } else {
      CHECK(r.session.state() == XeLpPxpState::Ready);
    }
  }
  // KCR_SIP reading all-ones: Dead.
  Rig r;
  CHECK(r.session.init() == XeLpPxpStatus::Ok);
  r.mei.session_comes_up = false;
  r.regs.poke(reg::kcr::kKcrSip, 0xFFFFFFFFu);
  CHECK(r.session.start_session() == XeLpPxpStatus::Dead);
  // DG1 has no PXP.
  Rig dg1(0x4905);
  CHECK(!dg1.session.supported());
  CHECK(dg1.session.init() == XeLpPxpStatus::NotSupported && dg1.session.start_session() == XeLpPxpStatus::NotSupported);
  CHECK(dg1.session.terminate() == XeLpPxpStatus::NotSupported && dg1.session.process_events() == XeLpPxpStatus::NotSupported);
  CHECK(!dg1.session.handle_interrupt(1u << 1) && dg1.mei.requests.empty() && dg1.regs.writes_to(reg::kCryptoRsvdIntrEnable).empty());
}

// Every way a termination fails: the session is left Broken (no start) until init() or resume().
void test_termination_failures() {
  struct Case {
    const char* what;
    void (*set)(Rig&);
    XeLpPxpStatus want;
    bool global_terminate;
  };
  const Case cases[] = {
      {"engine hung", [](Rig& r) { r.engine.result = MemStatus::Timeout; }, XeLpPxpStatus::EngineTimeout, false},
      {"engine refused", [](Rig& r) { r.engine.result = MemStatus::NotReady; }, XeLpPxpStatus::EngineError, false},
      {"session stays", [](Rig& r) { r.engine.clears_session = false; }, XeLpPxpStatus::SessionTimeout, false},
      {"invalidate refused", [](Rig& r) { r.mei.status = 0x5; }, XeLpPxpStatus::FirmwareError, true},
      {"invalidate no payload", [](Rig& r) { r.mei.invalidate_payload = 0; }, XeLpPxpStatus::BadReply, true},
      {"transport", [](Rig& r) { r.mei.transport_fails = true; }, XeLpPxpStatus::TransportError, true},
      {"not bound", [](Rig& r) { r.mei.is_bound = false; }, XeLpPxpStatus::NotReady, true},
  };
  for (const Case& c : cases) {
    Rig r;
    CHECK(r.session.init() == XeLpPxpStatus::Ok && r.session.start_session() == XeLpPxpStatus::Ok);
    c.set(r);
    const XeLpPxpStatus st = r.session.terminate();
    if (st != c.want) fprintf(stderr, "  %s: %s\n", c.what, xelp_pxp_status_name(st));
    CHECK(st == c.want);
    CHECK(r.session.state() == XeLpPxpState::Broken && !r.session.active() && r.session.key_instance() == 2);
    CHECK(r.regs.writes_to(reg::kcr::kKcrGlobalTerminate).empty() == !c.global_terminate);
    CHECK(r.session.start_session() == XeLpPxpStatus::Broken && r.session.terminate() == XeLpPxpStatus::Broken);
    // init() tries again; a session the firmware still holds is ended first by the next termination.
    r.engine.result = MemStatus::Ok;
    r.engine.clears_session = true;
    r.mei.status = 0;
    r.mei.invalidate_payload = 4;
    r.mei.transport_fails = false;
    r.mei.is_bound = true;
    r.regs.poke(reg::kcr::kKcrSip, 0);
    CHECK(r.session.init() == XeLpPxpStatus::Ok && r.session.start_session() == XeLpPxpStatus::Ok);
  }
  // A platform-configuration status while invalidating disables PXP for good.
  Rig r;
  CHECK(r.session.init() == XeLpPxpStatus::Ok && r.session.start_session() == XeLpPxpStatus::Ok);
  r.mei.status = 0x101a;
  CHECK(r.session.terminate() == XeLpPxpStatus::Disabled && r.session.state() == XeLpPxpState::Disabled);
}

// Replies cut at every length and with every bit of the header flipped: never accepted unless intact, never out of bounds.
void test_broken_replies() {
  for (int32_t cut = 0; cut < 20; ++cut) {
    Rig r;
    CHECK(r.session.init() == XeLpPxpStatus::Ok);
    r.mei.truncate_to = cut;
    const XeLpPxpStatus st = r.session.start_session();
    CHECK(cut >= 16 ? st == XeLpPxpStatus::Ok : st == XeLpPxpStatus::BadReply);
  }
  // "Invalidate" cut inside its payload dword.
  for (int32_t cut = 16; cut < 20; ++cut) {
    Rig r;
    CHECK(r.session.init() == XeLpPxpStatus::Ok && r.session.start_session() == XeLpPxpStatus::Ok);
    r.mei.truncate_to = cut;
    CHECK(r.session.terminate() == XeLpPxpStatus::BadReply);
  }
  // Bit flips in the header fields the session checks (API, command, status, length).
  struct FlipMei final : hardware::intel_uc::IUcPxpMeiClient {
    RegisterModel& regs;
    uint32_t bit;
    explicit FlipMei(RegisterModel& r, uint32_t b) : regs(r), bit(b) {}
    bool bound() override { return true; }
    bool exchange(ConstByteView request, ByteView reply, uint32_t* received) override {
      uint8_t r[16] = {0x02, 0, 0x04, 0, 0x1e, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
      (void)request;
      r[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
      regs.poke(reg::kcr::kKcrSip, kSipArb);
      memcpy(reply.data(), r, sizeof r);
      *received = sizeof r;
      return true;
    }
  };
  for (uint32_t bit = 0; bit < 128; ++bit) {
    RegisterModel regs("kcr", 4u << 20);
    define_kcr(regs);
    FakeDriverTime time;
    FlipMei mei(regs, bit);
    RecordingEngine engine(regs);
    XeLpPxpSession session(features_for(0x9a49), regs, time, mei, engine);
    CHECK(session.init() == XeLpPxpStatus::Ok);
    const XeLpPxpStatus st = session.start_session();
    // Every flip of API, command, status or length (beyond the received bytes) is refused.
    if (st == XeLpPxpStatus::Ok) fprintf(stderr, "  flip %u accepted\n", bit);
    CHECK(st != XeLpPxpStatus::Ok);
  }
}

// 13.3: keys are lost across a power transition. An active session's objects become invalid at suspend; the resume ends the session
// at the firmware as well before a new one starts.
void test_suspend_resume() {
  Rig r;
  CHECK(r.session.init() == XeLpPxpStatus::Ok && r.session.start_session() == XeLpPxpStatus::Ok);
  r.session.suspend();
  CHECK(r.session.state() == XeLpPxpState::Suspended && !r.session.active() && r.session.key_instance() == 2);
  CHECK(r.regs.peek(reg::kCryptoRsvdIntrEnable) == 0);
  CHECK(r.session.start_session() == XeLpPxpStatus::Suspended && r.session.terminate() == XeLpPxpStatus::Suspended);
  r.session.suspend();   // twice is once
  CHECK(r.session.resume() == XeLpPxpStatus::Ok);
  CHECK(r.engine.batches.size() == 1 && r.session.state() == XeLpPxpState::Ready);
  CHECK(r.regs.peek(reg::kCryptoRsvdIntrEnable) == 0x000e0000u);
  CHECK(r.session.resume() == XeLpPxpStatus::NotReady);   // not suspended
  // Not active at suspend: no termination on resume.
  r.session.suspend();
  CHECK(r.session.resume() == XeLpPxpStatus::Ok && r.engine.batches.size() == 1);
  CHECK(r.session.start_session() == XeLpPxpStatus::Ok);
}

// The interrupt routine raising events while a worker starts and ends sessions.
void test_threads() {
  Rig r;
  CHECK(r.session.init() == XeLpPxpStatus::Ok);
  std::atomic<bool> stop{false};
  std::atomic<uint32_t> raised{0};
  std::thread irq([&] {
    uint32_t n = 0;
    while (!stop.load()) {
      if (r.session.handle_interrupt((n & 1) ? (1u << 1) : kResetComplete)) raised.fetch_add(1);
      ++n;
      std::this_thread::yield();
    }
  });
  uint32_t ok = 0;
  // At least 300 rounds, and on until the interrupt thread has raised a few termination events (it may start late).
  for (uint32_t i = 0; i < 200'000 && (i < 300 || raised.load() < 20); ++i) {
    const XeLpPxpStatus st = r.session.start_session();
    ok += st == XeLpPxpStatus::Ok;
    (void)r.session.process_events();
    r.time.advance(10);
  }
  stop.store(true);
  irq.join();
  CHECK(raised.load() > 0);
  (void)ok;   // how many starts won depends on the scheduling
  // Once the events stop, the state is consistent: what is pending is terminated, the reset completes, a start works.
  const uint32_t key = r.session.key_instance();
  (void)r.session.handle_interrupt(kResetComplete);
  CHECK(r.session.process_events() == XeLpPxpStatus::Ok);
  (void)r.session.handle_interrupt(kResetComplete);
  CHECK(r.session.start_session() == XeLpPxpStatus::Ok && r.session.active());
  CHECK(r.session.key_instance() >= key);
  r.session.fini();
  CHECK(!r.session.active());
}

// ------------------------------------------------------------------------------------------- on the whole-GPU model

XeLpGtHardwareConfig config_of(FakeIntelXeLpMachine& m, uint16_t device) {
  XeLpGtHardwareConfig c;
  CHECK(identify(kIntelVendor, device, 0, &c.identity));
  c.registers = &m.regs;
  c.gtt = &m.gtt;
  c.config = &m.config;
  c.bar2_bytes = 256 * FakeIntelXeLpMachine::kMiB;
  c.time = &m.gt.rig.time;
  c.allocator = &m.arena;
  return c;
}

bool has(const std::vector<uint32_t>& v, uint32_t value) {
  for (uint32_t x : v)
    if (x == value) return true;
  return false;
}

// The termination batch through IntelXeLpGt::run_kernel_batch on Tiger Lake: run on VCS0 from a context made from the video class's
// default image (no restore inhibit), started from the ring as a privileged GGTT batch with the batch exactly as 13.3 gives it.
void test_on_machine() {
  FakeIntelXeLpMachine m(Platform::TigerLake);
  define_kcr(m.regs);
  m.on_batch = [&](uint32_t base, const std::vector<uint32_t>& batch) {
    if (base == FakeIntelXeLpMachine::kVcs0 && has(batch, 0x76090000u)) m.regs.poke(reg::kcr::kKcrSip, m.regs.peek(reg::kcr::kKcrSip) & ~kSipArb);
  };
  {
    IntelXeLpGtHardware hw(config_of(m, 0x9a49));
    CHECK(hw.prepare() == MemStatus::Ok);
    IntelXeLpGt gt(hw);
    XeLpGtPxpEngine engine(gt);
    FakeMei mei(m.regs);
    XeLpPxpSession session(hw.features(), m.regs, m.gt.rig.time, mei, engine);
    mei.session = &session;
    // The GT not running yet: the batch cannot run.
    CHECK(session.init() == XeLpPxpStatus::Ok && session.start_session() == XeLpPxpStatus::Ok);
    CHECK(session.terminate() == XeLpPxpStatus::EngineError && session.state() == XeLpPxpState::Broken);
    CHECK(gt.initialize() == MemStatus::Ok);
    const size_t before = m.runs().size();
    CHECK(session.init() == XeLpPxpStatus::Ok);
    m.regs.poke(reg::kcr::kKcrSip, 0);
    CHECK(session.start_session() == XeLpPxpStatus::Ok);
    CHECK(session.terminate() == XeLpPxpStatus::Ok && session.state() == XeLpPxpState::Ready);
    const auto runs = m.runs();
    CHECK(runs.size() == before + 1);
    if (runs.size() == before + 1) {
      const FakeIntelXeLpMachine::Run& run = runs.back();
      CHECK(run.engine == FakeIntelXeLpMachine::kVcs0 && run.in_device_memory && !run.restore_inhibit);
      CHECK(((run.descriptor >> 37) & 0x7FFu) == IntelXeLpGtHardware::kKernelBatchTag);
      CHECK(run.ring.size() >= 3 && run.ring[0] == 0x18800001u && !run.batch_ppgtt && run.tail % 8 == 0);
      // The batch up to its MI_BATCH_BUFFER_END: 13.3's fifteen dwords.
      CHECK(run.batch.size() == 15);
      for (uint32_t i = 0; i < run.batch.size() && i < 15; ++i) CHECK(run.batch[i] == kTermination[i]);
    }
    CHECK(!hw.reset_wanted());

    // A batch that never completes: EngineTimeout after the video class's timeout, the engine stopped, a reset wanted; recover() then
    // brings the engines back and the next termination works.
    CHECK(session.start_session() == XeLpPxpStatus::Ok);
    m.hang = true;
    const uint64_t t0 = m.gt.rig.time.now_us();
    CHECK(session.terminate() == XeLpPxpStatus::EngineTimeout);
    CHECK(m.gt.rig.time.now_us() - t0 >= XeLpPxpSession::batch_timeout_us());
    CHECK(hw.reset_wanted() && session.state() == XeLpPxpState::Broken);
    CHECK((m.gt.masked_value(FakeIntelXeLpMachine::kVcs0 + 0x9c) & (1u << 8)) != 0);   // STOP_RING
    m.hang = false;
    CHECK(gt.recover(true) == MemStatus::Ok);
    CHECK(session.init() == XeLpPxpStatus::Ok && session.terminate() == XeLpPxpStatus::Ok);
    // Preempted instead of completed: Invalid from the GT, an engine error for PXP.
    m.preempted = true;
    CHECK(gt.run_kernel_batch(EngineClass::Video, ArrayView<const uint32_t>(kTermination, 16), 1'000'000) == MemStatus::Invalid);
    m.preempted = false;

    // The GT's own refusals.
    const ArrayView<const uint32_t> batch(kTermination, 16);
    CHECK(gt.run_kernel_batch(EngineClass::Video, ArrayView<const uint32_t>(), 1000) == MemStatus::BadArgument);
    CHECK(gt.run_kernel_batch(EngineClass::Video, batch, 0) == MemStatus::BadArgument);
    CHECK(gt.run_kernel_batch(EngineClass::Compute, batch, 1000) == MemStatus::BadArgument);
    std::vector<uint32_t> big(IntelXeLpGtHardware::kKernelBatchMaxDwords + 1, 0);
    CHECK(gt.run_kernel_batch(EngineClass::Video, ArrayView<const uint32_t>(big.data(), static_cast<uint32_t>(big.size())), 1000) ==
          MemStatus::BadArgument);
    // Other classes run their batches too (the blitter here), each a run on its first engine.
    const size_t n = m.runs().size();
    CHECK(gt.run_kernel_batch(EngineClass::Copy, batch, 1'000'000) == MemStatus::Ok);
    CHECK(m.runs().size() == n + 1 && m.runs().back().engine == FakeIntelXeLpMachine::kBlitter);
    // Allocation failures: OutOfMemory, nothing kept.
    const uint64_t live = m.arena.live_device_allocations();
    for (uint32_t k = 0; k < 3; ++k) {
      m.arena.fail_after(k);
      CHECK(gt.run_kernel_batch(EngineClass::Video, batch, 1'000'000) == MemStatus::OutOfMemory);
      m.arena.clear_failures();
      CHECK(m.arena.live_device_allocations() == live);
    }
    CHECK(gt.run_kernel_batch(EngineClass::Video, batch, 1'000'000) == MemStatus::Ok);
    CHECK(gt.stop() == MemStatus::Ok);
    CHECK(gt.run_kernel_batch(EngineClass::Video, batch, 1'000'000) == MemStatus::NotReady);
    CHECK(hw.run_kernel_batch(EngineClass::Video, batch, 1'000'000) == MemStatus::NotReady);
    session.fini();
  }
  CHECK(m.arena.live_device_allocations() == 0);
  CHECK(m.regs.violations().empty() && m.gtt.violations().empty());
}

}  // namespace

int main() {
  test_start_and_terminate();
  test_events();
  test_start_failures();
  test_termination_failures();
  test_broken_replies();
  test_suspend_resume();
  test_threads();
  test_on_machine();
  if (g_failed) {
    fprintf(stderr, "IntelXeLpPxpTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelXeLpPxpTest: all passed\n");
  return 0;
}
