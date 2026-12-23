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

// HDMI CEC of Vc4Display (D12, docs/Hardware/Broadcom/Vc4Display.md section 12.10) against FakeVc4DisplayHdmi: the bit-timing words, enable and
// disable as exact register writes on BCM2711 (the `cec` block) and BCM2835 (inside `hdmi`, with the CPU mask), the 40 kHz divider from the cec clock
// and from the HSM (following a modeset on BCM2835), the logical address, transmit packing for 1 to 16 bytes, the TX result (good, two NACKs, a
// stray interrupt), receive of 1 to 16 bytes with the CLEAR_RECEIVE_OFF pulse, the receive ring and its overrun count, the shared BCM2835 line that
// is not CEC's, interrupts while the controller is suspended, and every refusal. Expected words are worked out by hand from the document.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "FakeVc4DisplayHdmiRig.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayHdmiCec.hpp"

using namespace hardware;
using namespace hardware::vc4_display;
using namespace drivertest;
using R = HdmiRegister;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

const DisplayMode k1080p{148500, 1920, 2008, 2052, 2200, 1080, 1084, 1089, 1125, false, false};

constexpr uint32_t kTxStatusGood = 1u << 30;
constexpr uint32_t kClearReceiveOff = 1u << 21;
constexpr uint32_t kStartXmit = 1u << 20;
constexpr uint32_t kRxCecInt = 1u << 23;
constexpr uint32_t kCpuCec = 1u << 6;

void timing_words() {
  // CNTRL_2: 60 at [30:24], 52 at [23:17], 32 at [16:11], 24 at [10:5], 16 at [4:0] = 0x3c000000 | 0x680000 | 0x10000 | 0x300 | 0x10.
  // CNTRL_3: 110, 96, 82, 68 in bytes = 0x6e605244. CNTRL_4: 172, 156, 144, 140 = 0xac9c908c. CNTRL_5 counts: 188 << 8 | 180 = 0xbcb4.
  const CecTiming t = cec_timing();
  CHECK(t.cntrl2 == 0x3c690310 && t.cntrl3 == 0x6e605244 && t.cntrl4 == 0xac9c908c && t.cntrl5_counts == 0xbcb4);
}

// BCM2711 HDMI0: registers in the `cec` block (CNTRL_1 0x10 .. CNTRL_5 0x20, TX_DATA 0x28.., RX_DATA 0x38..).
void bcm2711() {
  Vc4HdmiRig rig(HdmiVariant::Bcm2711Hdmi0);
  HdmiCec cec(rig.encoder);
  // Refusals while off: nothing touched.
  const uint8_t one[1] = {0x40};
  CHECK(cec.transmit(ConstByteView(one, 1)) == CecStatus::NotEnabled);
  CHECK(cec.set_logical_address(4) == CecStatus::NotEnabled && cec.set_logical_address(16) == CecStatus::BadAddress);
  CHECK(rig.log.size() == 0 && rig.encoder.runtime_references() == 0);

  // CNTRL_5 before enable: MUX_TP_OUT (24), CLK_PRELOAD 0x45 [22:16], counts 0x12 / 0x34; they survive except the counts and the resets.
  rig.hw.poke(R::CecCntrl5, 0x01451234);
  CHECK(cec.enable() == CecStatus::Ok && cec.enabled() && rig.encoder.runtime_references() == 1);
  // Resume put address 15 and the divider 27 MHz / 40 kHz = 675 = 0x2a3 into CNTRL_1; then CNTRL_5 0x0145bcb4 with both resets (0x0c000000), then
  // without, then CNTRL_2..4.
  CHECK((rig.hw.peek(R::CecCntrl1) & 0xffff) == 0xf2a3);
  CHECK(rig.log.in_order({"cec w 0x20 0xd45bcb4", "cec w 0x20 0x145bcb4", "cec w 0x14 0x3c690310", "cec w 0x18 0x6e605244",
                          "cec w 0x1c 0xac9c908c"}));
  CHECK(rig.hw.regs.bad_accesses() == 0);   // no CPU mask on BCM2711: an access to it would be counted
  CHECK(cec.enable() == CecStatus::Ok && rig.encoder.runtime_references() == 1);   // a second enable takes no second reference

  // Logical address 4: ADDR [15:12], divider kept.
  CHECK(cec.set_logical_address(4) == CecStatus::Ok && (rig.hw.peek(R::CecCntrl1) & 0xffff) == 0x42a3);
  CHECK(cec.set_logical_address(kCecUnregistered) == CecStatus::Ok && (rig.hw.peek(R::CecCntrl1) & 0xffff) == 0xf2a3);
  CHECK(cec.set_logical_address(4) == CecStatus::Ok);

  // Transmit 5 bytes: TX_DATA_1 = 0x02010440 (little endian), TX_DATA_2 = 0x03; START low, then MESSAGE_LENGTH 4 << 16 | START | address and divider.
  rig.log.clear();
  const uint8_t five[5] = {0x40, 0x04, 0x01, 0x02, 0x03};
  CHECK(cec.transmit(ConstByteView(five, 5)) == CecStatus::Ok && cec.transmitting());
  CHECK(rig.log.in_order({"cec w 0x28 0x2010440", "cec w 0x2c 0x3", "cec w 0x10 0x42a3", "cec w 0x10 0x1442a3"}));
  CHECK(!rig.log.contains("cec w 0x30 0x0") && rig.hw.writes_to(R::CecTxData3).empty());
  CHECK(cec.transmit(ConstByteView(five, 5)) == CecStatus::Busy);
  CHECK(cec.take_transmit_done().result == CecTransmitResult::None);   // nothing yet

  // TX done, good: START cleared, result Ok once.
  rig.hw.poke(R::CecCntrl1, rig.hw.peek(R::CecCntrl1) | kTxStatusGood);
  cec.interrupt_tx();
  CHECK(!cec.transmitting() && (rig.hw.peek(R::CecCntrl1) & kStartXmit) == 0);
  CecTransmitDone done = cec.take_transmit_done();
  CHECK(done.result == CecTransmitResult::Ok && done.nacks == 0);
  CHECK(cec.take_transmit_done().result == CecTransmitResult::None);

  // 16 bytes: four words, MESSAGE_LENGTH 15; the hardware NACKs both attempts.
  uint8_t sixteen[16];
  for (uint8_t i = 0; i < 16; ++i) sixteen[i] = static_cast<uint8_t>(0x10 + i);
  rig.log.clear();
  CHECK(cec.transmit(ConstByteView(sixteen, 16)) == CecStatus::Ok);
  CHECK(rig.log.in_order({"cec w 0x28 0x13121110", "cec w 0x2c 0x17161514", "cec w 0x30 0x1b1a1918", "cec w 0x34 0x1f1e1d1c"}));
  CHECK(((rig.hw.peek(R::CecCntrl1) >> 16) & 0xf) == 15 && (rig.hw.peek(R::CecCntrl1) & kStartXmit));
  rig.hw.poke(R::CecCntrl1, rig.hw.peek(R::CecCntrl1) & ~kTxStatusGood);
  cec.interrupt_tx();
  done = cec.take_transmit_done();
  CHECK(done.result == CecTransmitResult::Nack && done.nacks == kCecHardwareAttempts);
  // A TX interrupt with nothing in flight is acknowledged but leaves no result.
  cec.interrupt_tx();
  CHECK(cec.take_transmit_done().result == CecTransmitResult::None);
  // Lengths 0 and 17 are refused without a write.
  rig.log.clear();
  uint8_t seventeen[17] = {};
  CHECK(cec.transmit(ConstByteView()) == CecStatus::BadLength && cec.transmit(ConstByteView(seventeen, 17)) == CecStatus::BadLength);
  CHECK(rig.log.size() == 0);

  // RX of 3 bytes: REC_WRD_CNT 2 [27:24]; bytes 04 8f 36 from RX_DATA_1; CLEAR_RECEIVE_OFF pulsed (set, then clear).
  const uint32_t base1 = static_cast<uint32_t>(rig.hw.peek(R::CecCntrl1)) & 0xffff;
  rig.hw.poke(R::CecCntrl1, base1 | (2u << 24));
  rig.hw.poke(R::CecRxData1, 0x00368f04);
  rig.log.clear();
  cec.interrupt_rx();
  CHECK(rig.log.in_order({"cec r 0x38 0x368f04", "cec w 0x10 " + hex(base1 | (2u << 24) | kClearReceiveOff), "cec w 0x10 " + hex(base1 | (2u << 24))}));
  CHECK(rig.hw.writes_to(R::CecRxData2).empty() && !rig.log.contains("cec r 0x3c 0x0"));
  CHECK(cec.received_waiting() == 1);
  CecMessage m;
  CHECK(cec.take_received(m) && m.length == 3 && m.bytes[0] == 0x04 && m.bytes[1] == 0x8f && m.bytes[2] == 0x36 && m.view().size() == 3);
  CHECK(!cec.take_received(m) && cec.received_waiting() == 0);

  // RX of 16 bytes.
  rig.hw.poke(R::CecCntrl1, base1 | (15u << 24));
  const uint32_t words[4] = {0x03020100, 0x07060504, 0x0b0a0908, 0x0f0e0d0c};
  rig.hw.poke(R::CecRxData1, words[0]);
  rig.hw.poke(R::CecRxData2, words[1]);
  rig.hw.poke(R::CecRxData3, words[2]);
  rig.hw.poke(R::CecRxData4, words[3]);
  cec.interrupt_rx();
  CHECK(cec.take_received(m) && m.length == 16);
  bool ordered = true;
  for (uint8_t i = 0; i < 16; ++i) ordered &= m.bytes[i] == i;
  CHECK(ordered);

  // The ring keeps 8 messages in arrival order; a ninth is counted as an overrun and dropped (the hardware is still re-armed).
  for (uint32_t i = 0; i < kCecReceiveRing + 1; ++i) {
    rig.hw.poke(R::CecCntrl1, base1);   // one byte
    rig.hw.poke(R::CecRxData1, 0xa0 + i);
    cec.interrupt_rx();
  }
  CHECK(cec.received_waiting() == kCecReceiveRing && cec.receive_overruns() == 1);
  CHECK((rig.hw.peek(R::CecCntrl1) & kClearReceiveOff) == 0);
  bool fifo = true;
  for (uint32_t i = 0; i < kCecReceiveRing; ++i) fifo &= cec.take_received(m) && m.length == 1 && m.bytes[0] == 0xa0 + i;
  CHECK(fifo && cec.received_waiting() == 0);

  // Disable: both SW resets set; a transmission in flight ends without a result; the reference goes back.
  CHECK(cec.transmit(ConstByteView(one, 1)) == CecStatus::Ok);
  rig.log.clear();
  cec.disable();
  CHECK(!cec.enabled() && !cec.transmitting() && (rig.hw.peek(R::CecCntrl5) & 0x0c000000) == 0x0c000000);
  CHECK(cec.take_transmit_done().result == CecTransmitResult::None);
  CHECK(rig.encoder.runtime_references() == 0 && rig.resources.all_off());
  // Interrupts while the controller is suspended touch nothing.
  rig.log.clear();
  cec.interrupt_rx();
  cec.interrupt_tx();
  CHECK(rig.log.size() == 0 && cec.received_waiting() == 0);
  CHECK(rig.hw.clean() && rig.hw.regs.bad_accesses() == 0);
}

// BCM2835: CEC registers inside `hdmi` (CNTRL_1 0xe8 .. CNTRL_5 0xf8, TX 0xfc.., RX 0x10c..), the CPU interrupt registers at 0x340.., the HSM as the
// CEC clock.
void bcm2835() {
  Vc4HdmiRig rig(HdmiVariant::Bcm2835);
  // A typical firmware HSM of 163.68 MHz: divider 4092 = 0xffc.
  rig.resources.set_rate(rig.device, "hdmi", 163'680'000);
  HdmiCec cec(rig.encoder);
  CHECK(cec.enable() == CecStatus::Ok);
  CHECK((rig.hw.peek(R::CecCntrl1) & 0xffff) == 0xfffc);
  // Resume masks every CPU interrupt (0x350), then enable unmasks CEC (0x354 = 0x40), after CNTRL_2..4.
  CHECK(rig.log.in_order({"hdmi w 0x350 0xffffffff", "hdmi w 0xf8 0xc00bcb4", "hdmi w 0xf8 0xbcb4", "hdmi w 0xec 0x3c690310",
                          "hdmi w 0xf0 0x6e605244", "hdmi w 0xf4 0xac9c908c", "hdmi w 0x354 0x40"}));
  // A modeset moves the HSM (1.01 x 148.5 MHz = 149985000 Hz): the divider follows, 149985000 / 40000 = 3749 = 0xea5.
  CHECK(rig.encoder.pre_configure(k1080p));
  CHECK((rig.hw.peek(R::CecCntrl1) & 0xfff) == 0xea5);
  // An HSM too fast for the 12-bit field saturates at 0xfff.
  rig.resources.set_rate(rig.device, "hdmi", 216'000'000);
  rig.encoder.update_cec_divider();
  CHECK((rig.hw.peek(R::CecCntrl1) & 0xfff) == 0xfff);

  // The shared line, not CEC's: CPU_STATUS bit 6 clear -> false, nothing written.
  rig.log.clear();
  CHECK(!cec.interrupt_bcm2835());
  CHECK(rig.log.in_order({"hdmi r 0x340 0x0"}) && rig.hw.writes_to(R::CecCpuClear).empty());

  // RX through the shared line: CNTRL_5 bit 23 set; two bytes; then CPU_CLEAR = 0x40.
  rig.hw.poke(R::CecCpuStatus, kCpuCec);
  rig.hw.poke(R::CecCntrl5, rig.hw.peek(R::CecCntrl5) | kRxCecInt);
  rig.hw.poke(R::CecCntrl1, (rig.hw.peek(R::CecCntrl1) & 0xffff) | (1u << 24));
  rig.hw.poke(R::CecRxData1, 0x8f04);
  rig.log.clear();
  CHECK(cec.interrupt_bcm2835());
  CecMessage m;
  CHECK(cec.take_received(m) && m.length == 2 && m.bytes[0] == 0x04 && m.bytes[1] == 0x8f);
  CHECK(rig.hw.writes_to(R::CecCpuClear) == std::vector<uint64_t>({kCpuCec}));
  CHECK(rig.log.find("hdmi w 0x348 0x40") > rig.log.find("hdmi r 0x10c 0x8f04"));

  // TX through the shared line: bit 23 clear; good result.
  const uint8_t msg[2] = {0x4f, 0x36};
  CHECK(cec.transmit(ConstByteView(msg, 2)) == CecStatus::Ok);
  CHECK(rig.hw.peek(R::CecTxData1) == 0x364f);
  rig.hw.poke(R::CecCntrl5, rig.hw.peek(R::CecCntrl5) & ~kRxCecInt);
  rig.hw.poke(R::CecCntrl1, rig.hw.peek(R::CecCntrl1) | kTxStatusGood);
  CHECK(cec.interrupt_bcm2835());
  CHECK(cec.take_transmit_done().result == CecTransmitResult::Ok && cec.received_waiting() == 0);

  // Disable: CPU_MASK_SET = 0x40, then the resets.
  rig.encoder.power_down();
  rig.log.clear();
  cec.disable();
  CHECK(rig.log.in_order({"hdmi w 0x350 0x40", "hdmi w 0xf8 " + hex((rig.hw.peek(R::CecCntrl5) | 0x0c000000))}));
  CHECK(rig.encoder.runtime_references() == 0 && rig.resources.all_off());
  // Suspended: a BCM2835 access would stall, so the routine does not read and answers "not mine".
  rig.log.clear();
  CHECK(!cec.interrupt_bcm2835() && rig.log.size() == 0);
  CHECK(rig.hw.clean() && rig.hw.regs.bad_accesses() == 0);
}

// BCM2712 HDMI1: same `cec` layout; enable fails when the controller cannot be resumed; the destructor disables.
void bcm2712_and_failures() {
  {
    Vc4HdmiRig rig(HdmiVariant::Bcm2712Hdmi1);
    rig.resources.fail("clock_enable", "hdmi", driver::ResourceStatus::Failed);
    HdmiCec cec(rig.encoder);
    CHECK(cec.enable() == CecStatus::PowerFailed && !cec.enabled() && rig.encoder.runtime_references() == 0 && rig.resources.all_off());
    CHECK(rig.hw.writes_to(R::CecCntrl5).empty());
    // The next try works.
    CHECK(cec.enable() == CecStatus::Ok && rig.encoder.runtime_references() == 1);
  }
  {
    Vc4HdmiRig rig(HdmiVariant::Bcm2712Hdmi1);
    {
      HdmiCec cec(rig.encoder);
      CHECK(cec.enable() == CecStatus::Ok);
      CHECK((rig.hw.peek(R::CecCntrl1) & 0xffff) == 0xf2a3);
    }
    CHECK(rig.encoder.runtime_references() == 0 && rig.resources.all_off());
    CHECK((rig.hw.peek(R::CecCntrl5) & 0x0c000000) == 0x0c000000 && rig.hw.regs.bad_accesses() == 0);
  }
  for (uint32_t i = 0; i <= static_cast<uint32_t>(CecStatus::Busy); ++i) CHECK(cec_status_name(static_cast<CecStatus>(i))[0] != '?');
}

}  // namespace

int main() {
  timing_words();
  bcm2711();
  bcm2835();
  bcm2712_and_failures();
  if (g_failed) {
    printf("Vc4DisplayHdmiCecTest: %d failed\n", g_failed);
    return 1;
  }
  printf("Vc4DisplayHdmiCecTest: all passed\n");
  return 0;
}
