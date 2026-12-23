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

// HDCP 1.x on the HDMI transmitter (DisplayMdpDpu.md 12.5.1) against tests/FakeQcomDisplayHdcp.hpp: a receiver and a repeater (with
// a KSV list crossing the 64-byte SHA block), the AKSV and entropy registers, the DDC clean-up of step 1, the receiver data writes
// plain and through a secure writer, the R0' wait, the interrupt acknowledge (polled and delivered), the refusals (no QFPROM, an
// AKSV without 20 one-bits, a bad BKSV, repeater limits, a FIFO that never gets ready, DDC failures with their retry counts), the
// failure path between attempts and the 30 re-authentications, the re-authentication after AUTH_FAIL on a running link, HDCP off,
// and HdcpDdcPort's DDC messages over HdmiDdc (address 0x74, offset byte, the 31-byte write limit).
#include <stdio.h>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeQcomDisplayHdcp.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayHdmiHdcp.hpp"
#include "RegisterModel.hpp"

using namespace hardware::qcom_display;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;
using qcomtest::FakeHdcpReceiver;
using qcomtest::FakeHdcpTransmitter;
namespace r = hardware::qcom_display::hdmi_reg::hdmi;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

constexpr uint64_t kPhysical = 0xfd922100;
constexpr uint32_t kAksvLow = 0x0f0f0f0f, kAksvHigh = 0x0f;   // 16 + 4 one-bits

struct SecureLog final : public IHdcpSecureWriter {
  RegisterModel* target = nullptr;
  std::vector<HdcpSecureWrite> writes;
  uint32_t calls = 0;
  bool fail = false;
  bool hdcp_secure_write(ArrayView<const HdcpSecureWrite> w) override {
    ++calls;
    if (fail) return false;
    for (const HdcpSecureWrite& x : w) {
      writes.push_back(x);
      target->write(x.address - kPhysical, 4, x.value);   // the secure world performs the write
    }
    return true;
  }
};

struct Rig {
  FakeDriverTime time;
  RegisterModel regs{"hdmi", 0x400};
  RegisterModel qfprom{"qfprom", 0x7000};
  FakeHdcpReceiver rx;
  FakeHdcpTransmitter tx{regs, rx};
  SecureLog secure;
  HdmiHdcp hdcp;
  explicit Rig(bool with_secure = false, bool with_qfprom = true, bool delivered = false)
      : hdcp(regs, with_qfprom ? &qfprom : nullptr, rx, time, with_secure ? &secure : nullptr, kPhysical, delivered) {
    qfprom.poke(HdmiHdcp::kAksvLow, kAksvLow);
    qfprom.poke(HdmiHdcp::kAksvHigh, 0xab00 | kAksvHigh);   // only the low 8 bits are AKSV
    secure.target = &regs;
    regs.poke(r::kHpdCtrl, r::kHpdCtrlEnable | 0x1fff);
    regs.poke(r::kCtrl, r::kCtrlEnable | r::kCtrlHdmi);
    regs.poke(r::kDdcArbitration, r::kDdcArbitrationHwArbitration | 0x1);
    regs.poke(r::kHdcpDebugCtrl, r::kHdcpDebugCtrlRngCipher | 0x100);
  }
};

static void test_receiver() {
  Rig t;
  const uint64_t start = t.time.total_delay_us();
  CHECK(t.hdcp.authenticate() == HdcpError::None && t.hdcp.state() == HdcpState::Authenticated && !t.hdcp.repeater());
  CHECK(t.hdcp.aksv() == (uint64_t{kAksvHigh} << 32 | kAksvLow) && t.hdcp.bksv() == 0x0f5a5a5a5aull);
  CHECK(t.regs.peek(r::kHdcpSwLowerAksv) == kAksvLow && t.regs.peek(r::kHdcpSwUpperAksv) == kAksvHigh);
  CHECK(t.regs.peek(r::kHdcpEntropyCtrl0) == 0xb1ffb0ff && t.regs.peek(r::kHdcpEntropyCtrl1) == 0xf00dface);
  CHECK(t.regs.peek(r::kHdcpDebugCtrl) == 0x100);
  CHECK(t.regs.peek(r::kHdcpRcvportData0) == 0x5a5a5a5a && t.regs.peek(r::kHdcpRcvportData1) == 0x0f);
  CHECK(t.regs.peek(r::kHdcpRcvportData12) == 0x80 && t.regs.writes_to(r::kHdcpRcvportData20) == std::vector<uint64_t>({0x1234}));
  CHECK(t.regs.peek(r::kHdcpCtrl) == (r::kHdcpCtrlEnable | r::kHdcpCtrlEncryptionEnable));
  CHECK(t.regs.peek(r::kCtrl) == (r::kCtrlEnable | r::kCtrlHdmi | r::kCtrlEncrypted));
  CHECK(t.regs.peek(r::kDdcArbitration) == (r::kDdcArbitrationHwArbitration | 0x1));
  // Software DDC during authentication: HW_ARBITRATION was cleared first.
  const std::vector<uint64_t> arb = t.regs.writes_to(r::kDdcArbitration);
  CHECK(arb.size() == 2 && arb[0] == 0x1 && arb[1] == (r::kDdcArbitrationHwArbitration | 0x1));
  CHECK(t.regs.writes_to(r::kHdcpIntCtrl).front() == 0xe6);   // step 6: both acks, both masks, the fail-info ack
  CHECK(t.rx.got_an && t.rx.an[0] == 0x44 && t.rx.an[7] == 0x55 && t.rx.aksv[0] == 0x0f && t.rx.aksv[4] == 0x0f);
  CHECK(t.time.total_delay_us() - start >= HdmiHdcp::kR0WaitUs && t.hdcp.reauthentications() == 0);
  CHECK(t.regs.writes_to(r::kHdcpReset).empty() && t.regs.writes_to(r::kHdcpShaData).empty());
  // No stale DDC failure: the DDC clean-up writes nothing.
  CHECK(t.regs.writes_to(r::kHdcpDdcCtrl0).empty() && t.regs.writes_to(r::kDdcCtrl).empty());

  // Stale DDC failure and NACK0: both clean-ups, with 20 ms pulses.
  Rig s;
  s.regs.poke(r::kHdcpDdcStatus, r::kHdcpDdcStatusXferDone | r::kHdcpDdcStatusFailed | r::kHdcpDdcStatusNack0);
  CHECK(s.hdcp.authenticate() == HdcpError::None);
  CHECK(s.regs.writes_to(r::kHdcpDdcCtrl0) == std::vector<uint64_t>({1, 0}) && (s.regs.peek(r::kHdcpDdcCtrl1) & 1) == 1);
  CHECK(s.regs.writes_to(r::kDdcCtrl) == std::vector<uint64_t>({r::kDdcCtrlSwStatusReset, 0, r::kDdcCtrlSoftReset, 0}));
}

static void test_repeater() {
  Rig t;
  t.rx.make_repeater(13);   // 65 bytes: a second SHA block
  t.rx.fifo_ready_after = 3;
  CHECK(t.hdcp.authenticate() == HdcpError::None && t.hdcp.repeater() && t.hdcp.device_count() == 13 && t.hdcp.depth() == 1);
  CHECK(t.tx.sha == t.rx.ksv_list && t.tx.sha_done && t.tx.sha_resets == 1);
  const std::vector<uint64_t> sha = t.regs.writes_to(r::kHdcpShaData);
  CHECK(sha.size() == 65 && (sha.back() & 1) == 1 && (sha[63] & 1) == 0 && sha[0] == (uint64_t{0x30} << 16));
  CHECK(t.regs.writes_to(r::kHdcpShaCtrl) == std::vector<uint64_t>({1, 0}));
  CHECK(t.regs.peek(r::kHdcpRcvportData12) == (0xc0u | 0x20u | (13u | 1u << 8) << 8));
  CHECK(t.regs.peek(r::kHdcpRcvportData7) == 0xc3c2c1c0u && t.regs.peek(r::kHdcpRcvportData11) == 0xd3d2d1d0u);
  CHECK((t.regs.peek(r::kCtrl) & r::kCtrlEncrypted) != 0);

  // Limits: count 0, MAX_DEVS_EXCEEDED, MAX_CASCADE_EXCEEDED, a FIFO that is never ready. Each fails every attempt.
  const uint16_t bad_status[] = {0x0000 | 1u << 8, 0x0080 | 3, 0x0800 | 3};
  for (uint16_t bs : bad_status) {
    Rig b;
    b.rx.make_repeater(3);
    b.rx.bstatus = bs;
    CHECK(b.hdcp.authenticate() == HdcpError::GaveUp && b.hdcp.last_error() == HdcpError::Repeater && b.hdcp.state() == HdcpState::Failed);
    CHECK((b.regs.peek(r::kCtrl) & r::kCtrlEncrypted) == 0);
  }
  Rig never;
  never.rx.make_repeater(2);
  never.rx.fifo_ready_after = 1'000'000;
  CHECK(never.hdcp.authenticate() == HdcpError::GaveUp && never.hdcp.last_error() == HdcpError::Repeater);
  // V' wrong: no V match.
  Rig wrong;
  wrong.rx.make_repeater(2);
  // The receiver's V' changes after it was read (as a wrong V' would): the hardware's V does not match.
  wrong.regs.define(r::kHdcpShaCtrl).on_write([&](uint64_t v) {
    if (v & 1) wrong.rx.v[0] ^= 1;
  });
  CHECK(wrong.hdcp.authenticate() == HdcpError::GaveUp && wrong.hdcp.last_error() == HdcpError::VMismatch);
}

static void test_refusals() {
  Rig none(false, false);
  CHECK(none.hdcp.authenticate() == HdcpError::Unavailable && none.regs.writes_to(r::kHdcpCtrl).empty() && none.rx.reads == 0);
  Rig weak;
  weak.qfprom.poke(HdmiHdcp::kAksvLow, 0x0f0f0f0e);
  CHECK(weak.hdcp.authenticate() == HdcpError::Unavailable && weak.hdcp.reauthentications() == 0 && weak.rx.reads == 0);
  // A BKSV without 20 one-bits: every attempt fails, 30 re-authentications with the failure path between them.
  Rig bad;
  bad.rx.bksv[0] = 0x5b;
  CHECK(bad.hdcp.authenticate() == HdcpError::GaveUp && bad.hdcp.last_error() == HdcpError::BadBksv);
  CHECK(bad.hdcp.reauthentications() == 30 && bad.regs.writes_to(r::kHdcpReset).size() == 31);
  CHECK(bad.regs.writes_to(r::kHdcpRcvportData0).empty() && (bad.regs.peek(r::kCtrl) & r::kCtrlEncrypted) == 0);
  CHECK((bad.regs.peek(r::kHpdCtrl) & r::kHpdCtrlEnable) != 0 && bad.regs.peek(r::kHdcpCtrl) == 0);
  // DDC: four failed Bcaps reads are retried within one attempt; five fail it.
  Rig flaky;
  flaky.rx.fail_reads = 4;
  CHECK(flaky.hdcp.authenticate() == HdcpError::None && flaky.hdcp.reauthentications() == 0);
  Rig dead;
  dead.rx.fail_reads = 5;
  CHECK(dead.hdcp.authenticate() == HdcpError::None && dead.hdcp.reauthentications() == 1);
  // Keys never valid.
  Rig keys;
  keys.tx.key_state = 4;
  CHECK(keys.hdcp.authenticate() == HdcpError::GaveUp && keys.hdcp.last_error() == HdcpError::Keys);
  // AUTH_FAIL on the first attempt, success on the second.
  Rig once;
  once.tx.fail_auth = 1;
  CHECK(once.hdcp.authenticate() == HdcpError::None && once.hdcp.reauthentications() == 1 && once.tx.r0_writes == 2);
  CHECK(once.regs.writes_to(r::kHdcpReset).size() == 1);
  // No interrupt at all within 10 s.
  Rig silent;
  silent.tx.answer = false;
  const uint64_t start = silent.time.total_delay_us();
  CHECK(silent.hdcp.authenticate() == HdcpError::GaveUp && silent.hdcp.last_error() == HdcpError::AuthFailed);
  CHECK(silent.time.total_delay_us() - start >= 31ull * HdmiHdcp::kAuthTimeoutUs);
}

static void test_secure_and_service() {
  Rig t(true);
  CHECK(t.hdcp.authenticate() == HdcpError::None);
  // The (TZ) writes went through the secure writer: Bcaps, then Bksv in one call.
  CHECK(t.secure.calls == 2 && t.secure.writes.size() == 3);
  CHECK(t.secure.writes[0].address == kPhysical + r::kHdcpRcvportData12 && t.secure.writes[1].address == kPhysical + r::kHdcpRcvportData0);
  CHECK(t.secure.writes[2].address == kPhysical + r::kHdcpRcvportData1 && t.secure.writes[2].value == 0x0f);
  Rig refused(true);
  refused.secure.fail = true;
  CHECK(refused.hdcp.authenticate() == HdcpError::GaveUp && refused.hdcp.last_error() == HdcpError::Secure);

  // AUTH_FAIL on the running link: service() runs the failure path and authenticates again.
  CHECK(t.hdcp.service() == HdcpError::None);
  t.tx.link_failure();
  CHECK(t.hdcp.service() == HdcpError::None && t.hdcp.state() == HdcpState::Authenticated && t.hdcp.reauthentications() == 1);
  CHECK(t.regs.writes_to(r::kHdcpReset).size() == 1 && t.tx.r0_writes == 2);
  // The acknowledge carries the fail ack and the info ack.
  bool fail_ack = false;
  for (uint64_t v : t.regs.writes_to(r::kHdcpIntCtrl)) fail_ack |= (v & (r::kHdcpIntCtrlAuthFailAck | r::kHdcpIntCtrlAuthFailInfoAck)) == 0xa0;
  CHECK(fail_ack);

  // Delivered interrupts: the routine acknowledges and the authentication sees the event.
  Rig d(false, true, true);
  d.tx.regs.define(r::kHdcpRcvportData20).on_write([&](uint64_t v) {
    d.tx.ri_ok = v == 0x1234;
    d.tx.int_status |= r::kHdcpIntCtrlAuthSuccessInt;
    CHECK(d.hdcp.handle_interrupt());   // as the interrupt routine would, right away
  });
  CHECK(d.hdcp.authenticate() == HdcpError::None);
  CHECK(!d.hdcp.handle_interrupt());   // nothing pending

  // Off.
  t.hdcp.off();
  CHECK(t.hdcp.state() == HdcpState::Off && t.regs.peek(r::kHdcpCtrl) == 0 && t.regs.peek(r::kHdcpIntCtrl) == 0);
  CHECK((t.regs.peek(r::kCtrl) & r::kCtrlEncrypted) == 0 && (t.regs.peek(r::kHpdCtrl) & r::kHpdCtrlEnable) != 0);
  const std::vector<uint64_t> hpd = t.regs.writes_to(r::kHpdCtrl);
  CHECK(hpd.size() >= 2 && (hpd[hpd.size() - 2] & r::kHpdCtrlEnable) == 0);
}

// HdcpDdcPort over HdmiDdc: a DDC model that completes every transfer and serves the FIFO back.
static void test_ddc_port() {
  FakeDriverTime time;
  RegisterModel regs("hdmi", 0x400);
  std::vector<uint8_t> stream;
  uint32_t int_ctrl = 0;
  uint8_t fifo[256] = {};
  uint32_t read_index = 0;
  bool dummy = false;
  regs.define(r::kDdcData).on_write([&](uint64_t v) {
    if (v & (1u << 0)) {   // RW: a read-back index
      read_index = static_cast<uint32_t>((v >> 16) & 0xff);
      dummy = true;
      return;
    }
    if ((v & r::kDdcDataIndexWrite) && ((v >> 16) & 0xff) == 0) stream.clear();
    stream.push_back(static_cast<uint8_t>(v >> r::kDdcDataDataShift));
  }).on_read([&](uint64_t) -> uint64_t {
    if (dummy) {
      dummy = false;
      return 0;
    }
    return uint64_t{fifo[read_index++ & 0xff]} << r::kDdcDataDataShift;
  });
  regs.define(r::kDdcIntCtrl).on_write([&](uint64_t v) {
    if (v & r::kDdcIntCtrlSwDoneAck) int_ctrl &= ~r::kDdcIntCtrlSwDoneInt;
    int_ctrl = (int_ctrl & r::kDdcIntCtrlSwDoneInt) | (static_cast<uint32_t>(v) & r::kDdcIntCtrlSwDoneMask);
  }).on_read([&](uint64_t) -> uint64_t { return int_ctrl; });
  regs.define(r::kDdcCtrl).on_write([&](uint64_t v) {
    if (v & r::kDdcCtrlGo) {
      for (uint32_t i = 0; i < 256; ++i) fifo[i] = static_cast<uint8_t>(0xa0 + i);
      int_ctrl |= r::kDdcIntCtrlSwDoneInt;
    }
  });
  HdmiDdc ddc(regs, time, false);
  HdcpDdcPort port(ddc);
  uint8_t out[5] = {};
  CHECK(port.hdcp_read(0x00, ArrayView<uint8_t>(out, 5)));
  CHECK(stream.size() == 3 && stream[0] == 0x74 && stream[1] == 0x00 && stream[2] == 0x75);
  // Read data of the second transaction starts after its address byte: FIFO index 3.
  CHECK(out[0] == 0xa3 && out[4] == 0xa7);
  const uint8_t an[8] = {1, 2, 3, 4, 5, 6, 7, 8};
  CHECK(port.hdcp_write(0x18, ArrayView<const uint8_t>(an, 8)));
  CHECK(stream.size() == 10 && stream[0] == 0x74 && stream[1] == 0x18 && stream[2] == 1 && stream[9] == 8);
  uint8_t big[32] = {};
  CHECK(!port.hdcp_write(0x18, ArrayView<const uint8_t>(big, 32)) && port.hdcp_write(0x18, ArrayView<const uint8_t>(big, 31)));
  CHECK(!port.hdcp_write(0x18, ArrayView<const uint8_t>(big, 0)) && !port.hdcp_read(0x43, ArrayView<uint8_t>(out, 0)));
}

int main() {
  test_receiver();
  test_repeater();
  test_refusals();
  test_secure_and_service();
  test_ddc_port();
  if (g_failed) { printf("QcomDisplayHdmiHdcpTest: %d failed\n", g_failed); return 1; }
  printf("QcomDisplayHdmiHdcpTest: all passed\n");
  return 0;
}
