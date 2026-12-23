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

// Host test of the Navi 12 virtual function (Navi1x.md 6.8, 14.4; AmdgpuCore.md 6.7, 6.8) against the unit's register model, a model
// host behind the mailbox (written here from AmdgpuCore.md 6.7: it acknowledges every valid message and answers with the event the test
// sets, after a delay on the fake clock), a model RLC behind SCRATCH_REG1, and the CP model for the KIQ path. Covered: bare metal (no
// mailbox traffic, direct access), the exclusive-access requests and the capability word, init data, a host that fails, reports the VF
// unusable or never answers, every route (direct, each RLC command, the KIQ in runtime mode and its absence), RLC refusals and time-outs,
// the mailbox interrupt enable and the two IH sources, the FLR flow (completion and time-out), and threads routing while the main thread
// takes and gives back exclusive access.
#include <stdio.h>
#include <map>
#include <memory>
#include <thread>
#include <vector>
#include "FakeAmdNavi1xCp.hpp"
#include "FakeAmdNavi1xDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xVf.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xIh.hpp"

using namespace hardware::amd_navi1x;
namespace ac = hardware::amd_core;
namespace mb = hardware::amd_core::mailbox_reg;
using navi1xtest::FakeAmdNavi1xCp;
using navi1xtest::FakeAmdNavi1xDevice;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kVfCaps = ac::sriov_cap::kIovEnabled | ac::sriov_cap::kIsVf | ac::sriov_cap::kRuntime;
constexpr uint32_t kGcReg = 0x2C40;     // any GC register (dword index)
constexpr uint32_t kMmhubReg = 0x1A00;  // any MMHUB register

// The host behind the mailbox.
struct FakeHost {
  explicit FakeHost(FakeAmdNavi1xDevice& device) : d(device) {
    d.bar.define(mb::kTransmitControlByte).width(1).on_write([this](uint64_t v) { on_control(static_cast<uint8_t>(v)); });
    d.bar.define(mb::kReceiveControlByte).width(1).on_write([this](uint64_t v) {
      if (v == mb::kReceiveAcknowledge) ++receive_acks;
    });
  }
  void on_control(uint8_t value) {
    if ((value & mb::kTransmitValid) == 0) {
      d.bar.poke(mb::kTransmitControlByte, 0);
      return;
    }
    const uint32_t request = static_cast<uint32_t>(d.bar.peek(uint64_t{mb::kTransmitDw0} * 4));
    requests.push_back(request);
    params.push_back({static_cast<uint32_t>(d.bar.peek(uint64_t{mb::kTransmitDw0 + 1} * 4)),
                      static_cast<uint32_t>(d.bar.peek(uint64_t{mb::kTransmitDw0 + 2} * 4))});
    d.bar.poke(uint64_t{mb::kReceiveDw0} * 4, 0);
    d.bar.poke(mb::kTransmitControlByte, mb::kTransmitValid | mb::kTransmitAcknowledged);
    uint32_t event = answer;
    if (answer_for.count(request)) event = answer_for[request];
    if (event == kNoAnswer) return;
    d.time.at(20'000, [this, event] {
      d.bar.poke(uint64_t{mb::kReceiveDw0} * 4, event);
      for (uint32_t k = 0; k < 3; ++k) d.bar.poke(uint64_t{mb::kReceiveDw0 + 1 + k} * 4, reply[k]);
    });
  }
  static constexpr uint32_t kNoAnswer = 0xFFFF;
  FakeAmdNavi1xDevice& d;
  std::vector<uint32_t> requests;
  std::vector<std::vector<uint32_t>> params;
  std::map<uint32_t, uint32_t> answer_for;
  uint32_t answer = uint32_t(ac::MailboxEvent::kReadyToAccessGpu);
  uint32_t reply[3] = {};
  int receive_acks = 0;
};

// The RLC behind the RLCG exchange: records SCRATCH_REG1 and answers with `status` (0: done), or never when `hang`.
struct FakeRlc {
  explicit FakeRlc(FakeAmdNavi1xDevice& device) : d(device) {
    d.bar.define(reg::gc::kScratchReg1).on_write([this](uint64_t v) {
      commands.push_back(static_cast<uint32_t>(v));
      if (hang) return;
      if ((v >> 28) == 1) d.bar.poke(reg::gc::kScratchReg0, read_value);
      d.bar.poke(reg::gc::kScratchReg1, status);
    });
  }
  FakeAmdNavi1xDevice& d;
  std::vector<uint32_t> commands;
  uint32_t status = 0;
  uint32_t read_value = 0;
  bool hang = false;
};

struct Rig {
  Rig() : mailbox(d.mmio), rlcg(d.mmio, vf_rlcg_registers()), host(d), rlc(d) {}
  FakeAmdNavi1xDevice d;
  ac::AmdCoreVfMailbox mailbox;
  ac::AmdCoreRlcg rlcg;
  FakeHost host;
  FakeRlc rlc;
};

void test_bare_metal() {
  Rig r;
  AmdNavi1xVf vf(r.d.mmio, r.mailbox, nullptr, 0);
  CHECK(!vf.virtual_function() && !vf.exclusive());
  CHECK(vf.begin_init() == VfStatus::kNotVf && vf.end_init() == VfStatus::kNotVf && vf.begin_reset() == VfStatus::kNotVf);
  CHECK(vf.service_flr() == VfStatus::kNotVf);
  CHECK(r.host.requests.empty());
  CHECK(vf.write(kGcReg, 0x1234, ac::RegisterClass::kGc, true) == VfStatus::kOk && r.d.bar.peek(4ull * kGcReg) == 0x1234);
  uint32_t value = 0;
  CHECK(vf.read(kGcReg, &value, ac::RegisterClass::kGc) == VfStatus::kOk && value == 0x1234);
  CHECK(vf.read(kGcReg, nullptr, ac::RegisterClass::kGc) == VfStatus::kBadRequest);
  vf.enable_mailbox_interrupts(true);
  CHECK(r.d.bar.writes_to(4ull * mb::kIntCntl).empty());
  r.d.bar.poke(4ull * mb::kReceiveDw0, uint32_t(ac::MailboxEvent::kFlrNotification));
  CHECK(vf.on_interrupt(ih_client::kBif, ih_source::kMailboxReceived) == MailboxWork::kNone && !vf.flr_pending());
}

void test_exclusive_access() {
  Rig r;
  AmdNavi1xVf vf(r.d.mmio, r.mailbox, &r.rlcg, kVfCaps);
  CHECK(vf.virtual_function() && !vf.exclusive());
  CHECK(vf.begin_init() == VfStatus::kOk && vf.exclusive() && (vf.caps() & ac::sriov_cap::kRuntime) == 0);
  CHECK(vf.end_init() == VfStatus::kOk && !vf.exclusive() && vf.caps() == kVfCaps);
  CHECK(vf.begin_fini() == VfStatus::kOk && vf.exclusive());
  CHECK(vf.end_fini() == VfStatus::kOk && !vf.exclusive());
  CHECK(vf.begin_reset() == VfStatus::kOk && vf.exclusive());
  // REQ_GPU_INIT_ACCESS 1, REL 2, REQ_FINI 3, REL_FINI 4, REQ_RESET 5.
  CHECK(r.host.requests == std::vector<uint32_t>({1, 2, 3, 4, 5}));
  // Init data, format 2: the host grants version 2 at VRAM offset 0x7F000000, 64 KiB.
  r.host.answer_for[6] = uint32_t(ac::MailboxEvent::kReqGpuInitDataReady);
  r.host.reply[0] = 2, r.host.reply[1] = 0x7F000000u, r.host.reply[2] = 64;
  ac::InitDataLocation location;
  CHECK(vf.init_data(&location) == VfStatus::kOk && location.version == 2 && location.vram_offset == 0x7F000000u && location.bytes == 65536);
  CHECK(r.host.params.back().at(1) == 2);   // the requested format in DW2
  CHECK(vf.init_data(nullptr) == VfStatus::kBadRequest);
}

void test_host_failures() {
  {
    Rig r;
    AmdNavi1xVf vf(r.d.mmio, r.mailbox, &r.rlcg, kVfCaps);
    r.host.answer = uint32_t(ac::MailboxEvent::kFail);
    CHECK(vf.begin_init() == VfStatus::kFailed && !vf.exclusive());
  }
  {
    Rig r;
    AmdNavi1xVf vf(r.d.mmio, r.mailbox, &r.rlcg, kVfCaps);
    r.host.answer = uint32_t(ac::MailboxEvent::kUnrecovErrNotification);
    CHECK(vf.begin_init() == VfStatus::kUnrecoverable && vf.unusable() && !vf.exclusive());
  }
  {
    Rig r;
    AmdNavi1xVf vf(r.d.mmio, r.mailbox, &r.rlcg, kVfCaps);
    r.host.answer = FakeHost::kNoAnswer;
    CHECK(vf.begin_init() == VfStatus::kTimeout && !vf.exclusive());
    CHECK(r.host.requests.size() == ac::AmdCoreVfMailbox::kAttempts);
    // A host that never answers REQ_GPU_INIT_DATA does not support it.
    ac::InitDataLocation location;
    CHECK(vf.init_data(&location) == VfStatus::kNotSupported);
    // A release expects no reply: it succeeds against the silent host.
    CHECK(vf.end_init() == VfStatus::kOk);
  }
}

// The KIQ path of runtime mode, against the CP model.
struct KiqRig {
  explicit KiqRig(FakeAmdNavi1xDevice& d)
      : wb_memory(ac::AmdCoreWriteback::kWords, 0),
        wb(ArrayView<uint32_t>(wb_memory.data(), wb_memory.size()), kWbGpu),
        doorbells("doorbells", 0x1000),
        ring_memory(1024, 0),
        ring(config(), ArrayView<uint32_t>(ring_memory.data(), ring_memory.size()), 0x90000000ull, wb, d.mmio, &doorbells),
        cp(ring_memory.data(), 1024, d.bar, [this](uint64_t address) -> uint32_t* {
          if (address < kWbGpu || address >= kWbGpu + 4ull * wb_memory.size() || (address & 3) != 0) return nullptr;
          return &wb_memory[(address - kWbGpu) / 4];
        }) {
    ok = ring.init() == ac::RingError::kNone;
    fences = std::make_unique<ac::AmdCoreFences>(wb, ring.fence_slot(), ac::ring_defaults(ac::RingType::kKiq).hw_submissions, d.time);
    cp.set_read_pointer_slot(&wb_memory[ring.rptr_slot()]);
    doorbells.define(0).on_write([this](uint64_t value) { cp.doorbell(value); });
    kiq = std::make_unique<AmdNavi1xKiq>(ring, *fences, d.time, CpFirmware{0x46, 27, 0x68, 27, 0x5B, 27});
  }
  static ac::RingConfig config() {
    ac::RingConfig c;
    c.type = ac::RingType::kKiq;
    c.use_doorbell = true;
    return c;
  }
  static constexpr uint64_t kWbGpu = 0x0000004580000000ull;
  std::vector<uint32_t> wb_memory;
  ac::AmdCoreWriteback wb;
  drivertest::RegisterModel doorbells;
  std::vector<uint32_t> ring_memory;
  ac::AmdCoreRing ring;
  std::unique_ptr<ac::AmdCoreFences> fences;
  FakeAmdNavi1xCp cp;
  std::unique_ptr<AmdNavi1xKiq> kiq;
  bool ok = false;
};

void test_routes() {
  Rig r;
  AmdNavi1xVf vf(r.d.mmio, r.mailbox, &r.rlcg, kVfCaps);
  // Runtime mode: every access goes through the KIQ; none yet.
  CHECK(vf.route(ac::RegisterClass::kOther, true, false).path == ac::VfPath::kKiq);
  CHECK(vf.write(kGcReg, 1, ac::RegisterClass::kGc) == VfStatus::kNoKiq && r.d.bar.writes_to(4ull * kGcReg).empty());
  uint32_t value = 0;
  CHECK(vf.read(kGcReg, &value, ac::RegisterClass::kGc) == VfStatus::kNoKiq);
  {
    KiqRig k(r.d);
    CHECK(k.ok);
    vf.set_kiq(k.kiq.get());
    CHECK(vf.write(kGcReg, 0xABCD, ac::RegisterClass::kGc) == VfStatus::kOk && r.d.bar.peek(4ull * kGcReg) == 0xABCD);
    CHECK(k.cp.of(FakeAmdNavi1xCp::kWriteData).at(0).words.at(2) == kGcReg);
    r.d.bar.poke(4ull * kMmhubReg, 0x5151);
    CHECK(vf.read(kMmhubReg, &value, ac::RegisterClass::kMmhub) == VfStatus::kOk && value == 0x5151);
    CHECK(k.cp.of(FakeAmdNavi1xCp::kCopyData).size() == 1);
    // A KIQ whose ring is down.
    k.ring.set_ready(false);
    CHECK(vf.write(kGcReg, 1, ac::RegisterClass::kGc) == VfStatus::kNoKiq);
    vf.set_kiq(nullptr);
  }
  // Exclusive, no feature bits: direct, except a GC write marked for the RLC (legacy GC write, 0x8).
  CHECK(vf.begin_init() == VfStatus::kOk);
  CHECK(vf.write(kGcReg, 0x11, ac::RegisterClass::kGc) == VfStatus::kOk && r.d.bar.peek(4ull * kGcReg) == 0x11 && r.rlc.commands.empty());
  CHECK(vf.write(kGcReg, 0x22, ac::RegisterClass::kGc, true) == VfStatus::kOk);
  CHECK(r.rlc.commands.back() == (kGcReg | 0x8u << 28) && r.d.bar.peek(reg::gc::kScratchReg0) == 0x22);
  CHECK(r.d.bar.writes_to(reg::gc::kRlcSpareInt).back() == 1);
  CHECK(vf.write(kMmhubReg, 0x33, ac::RegisterClass::kMmhub, true) == VfStatus::kOk && r.d.bar.peek(4ull * kMmhubReg) == 0x33);
  // GC through the RLC (feature bit 2): write command 0, read command 1.
  vf.set_features(ac::reg_access_feature::kGcThroughRlc | ac::reg_access_feature::kMmhubThroughRlc);
  CHECK(vf.write(kGcReg, 0x44, ac::RegisterClass::kGc) == VfStatus::kOk && r.rlc.commands.back() == kGcReg);
  r.rlc.read_value = 0x9876;
  CHECK(vf.read(kGcReg, &value, ac::RegisterClass::kGc) == VfStatus::kOk && value == 0x9876 && r.rlc.commands.back() == (kGcReg | 1u << 28));
  // MMHUB marked for the RLC with feature bit 1: command 2; unmarked MMHUB stays direct.
  CHECK(vf.write(kMmhubReg, 0x55, ac::RegisterClass::kMmhub, true) == VfStatus::kOk && r.rlc.commands.back() == (kMmhubReg | 2u << 28));
  const size_t before = r.rlc.commands.size();
  CHECK(vf.write(kMmhubReg, 0x66, ac::RegisterClass::kMmhub) == VfStatus::kOk && r.rlc.commands.size() == before &&
        r.d.bar.peek(4ull * kMmhubReg) == 0x66);
  // The RLC refuses (VF gate disabled), or never answers.
  r.rlc.status = 0x04000000u;
  CHECK(vf.write(kGcReg, 1, ac::RegisterClass::kGc) == VfStatus::kFailed);
  r.rlc.status = 0;
  r.rlc.hang = true;
  CHECK(vf.write(kGcReg, 1, ac::RegisterClass::kGc) == VfStatus::kTimeout);
  r.rlc.hang = false;
  // A host without RLCG: everything direct even with the feature bits.
  Rig plain;
  AmdNavi1xVf no_rlc(plain.d.mmio, plain.mailbox, nullptr, kVfCaps);
  no_rlc.set_features(ac::reg_access_feature::kGcThroughRlc);
  CHECK(no_rlc.begin_init() == VfStatus::kOk);
  CHECK(no_rlc.write(kGcReg, 0x77, ac::RegisterClass::kGc, true) == VfStatus::kOk && plain.d.bar.peek(4ull * kGcReg) == 0x77 &&
        plain.rlc.commands.empty());
}

void test_interrupts_and_flr() {
  Rig r;
  AmdNavi1xVf vf(r.d.mmio, r.mailbox, &r.rlcg, kVfCaps);
  vf.enable_mailbox_interrupts(true);
  vf.enable_mailbox_interrupts(false);
  CHECK(r.d.bar.writes_to(4ull * mb::kIntCntl) == std::vector<uint64_t>({3, 0}));   // bits 0 and 1, then off
  // Source 138 and other clients need no work; another event stays in the buffer unacknowledged.
  r.d.bar.poke(4ull * mb::kReceiveDw0, uint32_t(ac::MailboxEvent::kFlrNotification));
  CHECK(vf.on_interrupt(ih_client::kBif, ih_source::kMailboxAcknowledged) == MailboxWork::kNone);
  CHECK(vf.on_interrupt(ih_client::kGrbmCp, ih_source::kMailboxReceived) == MailboxWork::kNone && !vf.flr_pending());
  r.d.bar.poke(4ull * mb::kReceiveDw0, uint32_t(ac::MailboxEvent::kSuccess));
  CHECK(vf.on_interrupt(ih_client::kBif, ih_source::kMailboxReceived) == MailboxWork::kNone && r.host.receive_acks == 0);
  CHECK(vf.service_flr() == VfStatus::kBadRequest);   // nothing announced
  // FLR_NOTIFICATION: the reset is requested; READY_TO_RESET (201) is sent and FLR_NOTIFICATION_CMPL (3) arrives.
  CHECK(vf.begin_init() == VfStatus::kOk && vf.exclusive());
  r.d.bar.poke(4ull * mb::kReceiveDw0, uint32_t(ac::MailboxEvent::kFlrNotification));
  CHECK(vf.on_interrupt(ih_client::kBif, ih_source::kMailboxReceived) == MailboxWork::kFlr && vf.flr_pending());
  r.host.answer_for[201] = uint32_t(ac::MailboxEvent::kFlrNotificationCmpl);
  const int acks = r.host.receive_acks;
  CHECK(vf.service_flr() == VfStatus::kOk && !vf.flr_pending() && !vf.exclusive());
  CHECK(r.host.requests.back() == 201 && r.host.receive_acks == acks + 1);
  // A reset that never completes (10 s): still pending.
  r.d.bar.poke(4ull * mb::kReceiveDw0, uint32_t(ac::MailboxEvent::kFlrNotification));
  CHECK(vf.on_interrupt(ih_client::kBif, ih_source::kMailboxReceived) == MailboxWork::kFlr);
  r.host.answer_for[201] = FakeHost::kNoAnswer;
  const uint64_t start = r.d.time.now_us();
  CHECK(vf.service_flr() == VfStatus::kTimeout && vf.flr_pending());
  CHECK(r.d.time.now_us() - start >= 10'000'000ull);
  // UNRECOV_ERR_NOTIFICATION.
  r.d.bar.poke(4ull * mb::kReceiveDw0, uint32_t(ac::MailboxEvent::kUnrecovErrNotification));
  CHECK(vf.on_interrupt(ih_client::kBif, ih_source::kMailboxReceived) == MailboxWork::kUnusable && vf.unusable());
}

// Four threads route accesses while the main thread takes and gives back exclusive access: every route is one of the two states'.
void test_threads() {
  Rig r;
  AmdNavi1xVf vf(r.d.mmio, r.mailbox, &r.rlcg, kVfCaps);
  vf.set_features(ac::reg_access_feature::kGcThroughRlc);
  bool stop = false;
  int bad = 0;
  std::vector<std::thread> threads;
  for (int t = 0; t < 4; ++t) {
    threads.emplace_back([&] {
      int local = 0;
      while (!__atomic_load_n(&stop, __ATOMIC_ACQUIRE)) {
        const ac::VfRoute route = vf.route(ac::RegisterClass::kGc, true, false);
        local += route.path == ac::VfPath::kDirect;   // runtime: KIQ, exclusive: RLC; never direct
      }
      __atomic_add_fetch(&bad, local, __ATOMIC_ACQ_REL);
    });
  }
  for (int i = 0; i < 20; ++i) {
    CHECK(vf.begin_init() == VfStatus::kOk);
    CHECK(vf.end_init() == VfStatus::kOk);
  }
  __atomic_store_n(&stop, true, __ATOMIC_RELEASE);
  for (std::thread& t : threads) t.join();
  CHECK(bad == 0);
}

}  // namespace

int main() {
  test_bare_metal();
  test_exclusive_access();
  test_host_failures();
  test_routes();
  test_interrupts_and_flr();
  test_threads();
  if (g_failed != 0) {
    printf("AmdNavi1xVfTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi1xVfTest: all passed\n");
  return 0;
}
