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

// Host test of AmdFwFan against docs/Hardware/AMD/FirmwarePspSmu.md section 15.5: the FAN_CONTROL feature toggled by mode (automatic on,
// manual off, none = 100 % PWM), disabled before every manual PWM / RPM and before the THM writes, the 0 RPM rule before Sienna Cichlid,
// and that a failing feature message leaves the THM registers alone; the readings through the metrics table (15.5: from Sienna Cichlid on;
// Navi 1x and Arcturus in automatic mode; the 13.0.0 / 13.0.7 / 14.0.2 PWM in percent).
#include <stdio.h>
#include <vector>
#include "FakeAmdFwSmu.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwFan.hpp"

using namespace hardware::amd_fw;
using amd_fw_test::kRigThmSeg0;
using amd_fw_test::SwsmuRig;
using swsmu::Feature;
using swsmu::Message;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

uint64_t thm(uint32_t offset) { return 4 * (uint64_t{kRigThmSeg0} + offset); }

void test_modes() {
  SwsmuRig rig(Chip::Other, ip(11, 0, 0));   // Navi 1x, THM 11.0.2
  CHECK(rig.ok);
  AmdFwThermal thermal(rig.gpu, thm::kThm11_0_2);
  AmdFwFan fan(*rig.control, thermal);
  const uint8_t bit = rig.feature(Feature::FanControl);
  CHECK(bit < 64);
  const uint64_t mask64 = uint64_t{1} << bit;
  const uint32_t mask = static_cast<uint32_t>(mask64), high = static_cast<uint32_t>(mask64 >> 32);
  rig.gpu.mmio.poke(thm(0x68), 200);   // FMAX_DUTY100

  CHECK(fan.set_mode(FanMode::Manual).status == FanStatus::Ok && fan.mode() == FanMode::Manual);
  CHECK(fan.set_mode(FanMode::Automatic).status == FanStatus::Ok && fan.mode() == FanMode::Automatic);
  CHECK(rig.fw->sent.size() == 4);
  CHECK(rig.fw->sent[0] == rig.msg(Message::DisableSmuFeaturesLow, mask) && rig.fw->sent[1] == rig.msg(Message::DisableSmuFeaturesHigh, high));
  CHECK(rig.fw->sent[2] == rig.msg(Message::EnableSmuFeaturesLow, mask) && rig.fw->sent[3] == rig.msg(Message::EnableSmuFeaturesHigh, high));

  // "None": FAN_CONTROL off and 100 % duty (255 * 200 / 255).
  rig.fw->sent.clear();
  CHECK(fan.set_mode(FanMode::None).status == FanStatus::Ok && fan.mode() == FanMode::None);
  CHECK(rig.fw->sent.size() == 2 && rig.fw->sent[0] == rig.msg(Message::DisableSmuFeaturesLow, mask));
  CHECK_EQ(rig.gpu.mmio.peek(thm(0x67)) & 0xFF, 200);
  CHECK(((rig.gpu.mmio.peek(thm(0x69)) >> 11) & 7) == 1);

  // Manual PWM: the feature goes off before the THM write.
  rig.fw->sent.clear();
  rig.gpu.mmio.clear_log();
  CHECK(fan.set_pwm(51).status == FanStatus::Ok && fan.mode() == FanMode::Manual);
  CHECK(rig.fw->sent.size() == 2);
  CHECK_EQ(rig.gpu.mmio.peek(thm(0x67)) & 0xFF, 51 * 200 / 255);
  const auto accesses = rig.gpu.mmio.accesses();
  size_t message_at = accesses.size(), duty_at = accesses.size();
  for (size_t i = 0; i < accesses.size(); ++i) {
    if (accesses[i].write && accesses[i].offset == rig.mailbox.message && message_at == accesses.size()) message_at = i;
    if (accesses[i].write && accesses[i].offset == thm(0x67)) duty_at = i;
  }
  CHECK(message_at < duty_at && duty_at < accesses.size());

  // Static RPM.
  rig.fw->sent.clear();
  CHECK(fan.set_rpm(1500).status == FanStatus::Ok);
  CHECK_EQ(rig.gpu.mmio.peek(thm(0x6A)), 125000u << 3);
  CHECK(rig.fw->sent.size() == 2);
  // Bad arguments are refused before any message.
  rig.fw->sent.clear();
  CHECK(fan.set_pwm(256).status == FanStatus::BadArgument);
  CHECK(fan.set_rpm(0).status == FanStatus::BadArgument);
  CHECK(rig.fw->sent.empty());

  // A failing feature message: no THM write, the SMU status is passed up.
  rig.respond(Message::DisableSmuFeaturesLow, 0xFF);
  rig.gpu.mmio.clear_log();
  const FanResult r = fan.set_pwm(10);
  CHECK(r.status == FanStatus::SmuFailed && r.smu == SmuStatus::Failed);
  CHECK(rig.gpu.mmio.writes_to(thm(0x67)).empty());
  rig.respond(Message::DisableSmuFeaturesLow, 1);
}

void test_zero_rpm() {
  // Navi 1x: a user-set 0 PWM reads back as 0 RPM even if the tach shows a period.
  SwsmuRig rig(Chip::Other, ip(11, 0, 0));
  CHECK(rig.ok);
  AmdFwThermal thermal(rig.gpu, thm::kThm11_0_2);
  AmdFwFan fan(*rig.control, thermal);
  rig.gpu.mmio.poke(thm(0x68), 200);
  rig.gpu.mmio.poke(thm(0x6B), 1000000);   // 1500 RPM by the registers
  uint32_t rpm = 0;
  CHECK(fan.read_rpm(&rpm).status == FanStatus::Ok && rpm == 1500);
  CHECK(fan.set_pwm(0).status == FanStatus::Ok);
  CHECK(fan.read_rpm(&rpm).status == FanStatus::Ok && rpm == 0);
  CHECK(fan.set_mode(FanMode::Automatic).status == FanStatus::Ok);
  CHECK(fan.read_rpm(&rpm).status == FanStatus::Ok && rpm == 1500);
  CHECK(AmdFwFan::rpm_zero_unreliable(swsmu::Backend::Arcturus) && !AmdFwFan::rpm_zero_unreliable(swsmu::Backend::SiennaCichlid));
  // Sienna Cichlid: the registers are trusted.
  SwsmuRig sc(Chip::Other, ip(11, 0, 7));
  CHECK(sc.ok);
  AmdFwThermal sc_thermal(sc.gpu, thm::kThm11_0_2);
  AmdFwFan sc_fan(*sc.control, sc_thermal);
  sc.gpu.mmio.poke(thm(0x68), 200);
  sc.gpu.mmio.poke(thm(0x6B), 1000000);
  CHECK(sc_fan.set_pwm(0).status == FanStatus::Ok);
  CHECK(sc_fan.read_rpm(&rpm).status == FanStatus::Ok && rpm == 1500);
}

void test_no_feature() {
  // A back end without FAN_CONTROL (Renoir): NotSupported, nothing sent.
  SwsmuRig rig(Chip::Renoir, ip(12, 0, 0));
  CHECK(rig.ok);
  AmdFwThermal thermal(rig.gpu, thm::kThm11_0_2);
  AmdFwFan fan(*rig.control, thermal);
  CHECK(rig.feature(Feature::FanControl) == 0xFF);
  CHECK(fan.set_mode(FanMode::Automatic).status == FanStatus::NotSupported);
  CHECK(fan.set_pwm(100).status == FanStatus::NotSupported);
  CHECK(rig.fw->sent.empty());
}

void put16(std::vector<uint8_t>& b, uint32_t at, uint32_t v) {
  b.at(at) = static_cast<uint8_t>(v);
  b.at(at + 1) = static_cast<uint8_t>(v >> 8);
}

MetricsSource metrics_source(swsmu::Backend backend, IpVersion mp1) {
  MetricsSource s;
  s.backend = backend;
  s.mp1 = mp1;
  return s;
}

void test_metrics_readings() {
  uint32_t rpm = 0, pwm = 0;
  // Sienna Cichlid (V1 layout, CurrFanSpeed at 0x66): the metrics win over the registers, also after a manual 0.
  {
    SwsmuRig rig(Chip::Other, ip(11, 0, 7));
    CHECK(rig.ok);
    AmdFwThermal thermal(rig.gpu, thm::kThm11_0_2);
    AmdFwFan fan(*rig.control, thermal);
    rig.gpu.mmio.poke(thm(0x68), 200);
    rig.gpu.mmio.poke(thm(0x6B), 1000000);   // 1500 RPM by the registers
    AmdFwMetricsReader reader;
    CHECK(reader.init(metrics_source(swsmu::Backend::SiennaCichlid, ip(11, 0, 7))));
    std::vector<uint8_t> m(reader.bytes(), 0);
    put16(m, 0x66, 2222);
    const ConstByteView mv(m.data(), m.size());
    CHECK(fan.read_rpm(reader, mv, &rpm).status == FanStatus::Ok && rpm == 2222);
    CHECK(fan.set_pwm(0).status == FanStatus::Ok);
    put16(m, 0x66, 0);
    CHECK(fan.read_rpm(reader, mv, &rpm).status == FanStatus::Ok && rpm == 0);
    // No PWM in the Sienna metrics: the registers.
    CHECK(!reader.reports(MetricsSensor::FanPwm));
    CHECK(fan.read_pwm(reader, mv, &pwm).status == fan.read_pwm(&pwm).status);
    // A truncated copy is refused.
    const FanResult r = fan.read_rpm(reader, ConstByteView(m.data(), 10), &rpm);
    CHECK(r.status == FanStatus::BadArgument && r.smu == SmuStatus::InvalidArgument);
    CHECK(AmdFwFan::rpm_from_metrics(swsmu::Backend::SiennaCichlid) && !AmdFwFan::rpm_from_metrics(swsmu::Backend::Navi10));
  }
  // Navi 1x: automatic from the metrics (legacy layout, 0x3E), manual from the registers with the 0 RPM rule.
  {
    SwsmuRig rig(Chip::Other, ip(11, 0, 0));
    CHECK(rig.ok);
    AmdFwThermal thermal(rig.gpu, thm::kThm11_0_2);
    AmdFwFan fan(*rig.control, thermal);
    rig.gpu.mmio.poke(thm(0x68), 200);
    rig.gpu.mmio.poke(thm(0x6B), 1000000);
    AmdFwMetricsReader reader;
    CHECK(reader.init(metrics_source(swsmu::Backend::Navi10, ip(11, 0, 0))));
    std::vector<uint8_t> m(reader.bytes(), 0);
    put16(m, 0x3E, 1700);
    const ConstByteView mv(m.data(), m.size());
    CHECK(fan.mode() == FanMode::Automatic);
    CHECK(fan.read_rpm(reader, mv, &rpm).status == FanStatus::Ok && rpm == 1700);
    CHECK(fan.set_mode(FanMode::Manual).status == FanStatus::Ok);
    CHECK(fan.read_rpm(reader, mv, &rpm).status == FanStatus::Ok && rpm == 1500);
    CHECK(fan.set_pwm(0).status == FanStatus::Ok);
    CHECK(fan.read_rpm(reader, mv, &rpm).status == FanStatus::Ok && rpm == 0);
    // A reader of another back end, or none, is refused.
    AmdFwMetricsReader other;
    CHECK(fan.read_rpm(other, mv, &rpm).status == FanStatus::BadArgument);
    CHECK(other.init(metrics_source(swsmu::Backend::SiennaCichlid, ip(11, 0, 7))));
    CHECK(fan.read_rpm(other, mv, &rpm).status == FanStatus::BadArgument);
    CHECK(fan.read_pwm(other, mv, &pwm).status == FanStatus::BadArgument);
  }
  // 13.0.0: RPM at 0x98 and PWM (percent) at 0x96 of the metrics.
  {
    SwsmuRig rig(Chip::Other, ip(13, 0, 0));
    CHECK(rig.ok);
    AmdFwThermal thermal(rig.gpu, thm::kThm11_0_2);
    AmdFwFan fan(*rig.control, thermal);
    AmdFwMetricsReader reader;
    CHECK(reader.init(metrics_source(swsmu::Backend::Smu13_0_0, ip(13, 0, 0))));
    std::vector<uint8_t> m(reader.bytes(), 0);
    m.at(0x96) = 60;
    put16(m, 0x98, 3100);
    const ConstByteView mv(m.data(), m.size());
    CHECK(fan.read_rpm(reader, mv, &rpm).status == FanStatus::Ok && rpm == 3100);
    CHECK(fan.read_pwm(reader, mv, &pwm).status == FanStatus::Ok && pwm == 153);
  }
}

}  // namespace

int main() {
  test_modes();
  test_zero_rpm();
  test_no_feature();
  test_metrics_readings();
  if (g_failed) {
    printf("AmdFwFanTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdFwFanTest: all passed\n");
  return 0;
}
