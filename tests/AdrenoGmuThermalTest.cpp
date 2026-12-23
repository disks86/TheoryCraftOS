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

// KGSL's GMU thermal mitigation in the Adreno GMU unit (AdrenoGmu/AdrenoGmuThermal, docs/Hardware/Qualcomm/AdrenoGmu.Hfi.md section 8): the A830
// and A840 profiles, every dword of THERM_TBL, the sensor mask per slice count up to the 32-sensor limit, FEATURE_CTRL(THERMAL) before the table
// against the GMU firmware model (tests/FakeAdrenoGmuFirmware.hpp), a failure of each message, and the TSENSE period and KGSL secure-init requests.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "FakeAdrenoGmuFirmware.hpp"
#include "FakeAdrenoGmuSecureWorld.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuFuses.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuThermal.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::adreno_gmu;
using drivertest::FakeAdrenoGmuFirmware;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kGmuOffset = 0x1a000 * 4;
constexpr uint32_t kHfiGmuAddress = 0x60010000;
constexpr uint32_t kA830 = 0x44050001, kA840 = 0x44050a01, kA810 = 0x44010000, kA740 = 0x43050a01;

struct World {
  RegisterModel gpu{"gpu", 0x90000};
  RegisterModel gmu{"gmu", 0x30000};
  RegisterModel rscc{"rscc", 0x10000};
  drivertest::FakeDriverTime time;
  std::vector<uint32_t> hfi_memory = std::vector<uint32_t>(AdrenoGmuHfiQueues::kBufferBytes / 4);
  const ChipInfo* chip;
  AdrenoGmuRegisterMap map;
  AdrenoGmuHfiQueues queues;
  AdrenoGmuHfiChannel channel;
  FakeAdrenoGmuFirmware firmware;

  explicit World(uint32_t chip_id) : chip(find_chip(chip_id, {})), firmware(gmu, kGmuOffset, FakeAdrenoGmuFirmware::Scheme::V2) {
    AdrenoGmuRegisterMap::Spaces spaces{&gpu, &gmu, kGmuOffset, &rscc};
    if (map.bind(*chip, chip->power, spaces) != AdrenoGmuRegisterMap::Status::Ok) printf("bind failed\n");
    ByteView memory(reinterpret_cast<uint8_t*>(hfi_memory.data()), AdrenoGmuHfiQueues::kBufferBytes);
    if (!queues.init(memory, kHfiGmuAddress, HfiVersion::V2)) printf("init failed\n");
    firmware.set_hfi_memory(memory.data(), AdrenoGmuHfiQueues::kBufferBytes, kHfiGmuAddress);
    channel.bind(map, queues, time);
  }
};

void test_profiles() {
  const ThermalProfile* a830 = kgsl_thermal_profile(*find_chip(kA830, {}));
  const ThermalProfile* a840 = kgsl_thermal_profile(*find_chip(kA840, {}));
  CHECK(a830 && a840 && a830->sensors_per_slice == 2 && a840->sensors_per_slice == 3);
  CHECK(a830->sensors_unslice == 2 && a840->sensors_unslice == 2);
  CHECK(a830->junction_limit == 900 && a830->trigger_upper == 1130 && a830->trigger_lower == 10 && a830->margin_upper == 30 &&
        a830->margin_lower == 20 && a830->throttle_hysteresis_us == 250 && a830->level_count == 3 && a830->level[0] == 50 &&
        a830->level[1] == 37 && a830->level[2] == 20 && a830->feature_enable == 1 && a830->feature_revision == 1);
  // Every other chip: no profile.
  CHECK(!kgsl_thermal_profile(*find_chip(kA810, {})) && !kgsl_thermal_profile(*find_chip(kA740, {})));
  CHECK(!kgsl_thermal_profile(*find_chip(0x44051401, {})) && !kgsl_thermal_profile(*find_chip(0x06030001, {})));
}

void test_sensor_mask() {
  const ThermalProfile& a830 = *kgsl_thermal_profile(*find_chip(kA830, {}));
  const ThermalProfile& a840 = *kgsl_thermal_profile(*find_chip(kA840, {}));
  // A830 with three slices: 2 x 3 + 2 = 8 sensors; A840 with three: 3 x 3 + 2 = 11.
  CHECK(thermal_sensor_mask(a830, 3).value_or(0) == 0xff && thermal_sensor_mask(a840, 3).value_or(0) == 0x7ff);
  CHECK(thermal_sensor_mask(a830, 0).value_or(0) == 0x3 && thermal_sensor_mask(a840, 1).value_or(0) == 0x1f);
  // n = 31 still fits; 32 and more do not.
  CHECK(thermal_sensor_mask(a830, 14).value_or(0) == 0x3fffffff && thermal_sensor_mask(a840, 9).value_or(0) == 0x1fffffff);
  CHECK(!thermal_sensor_mask(a830, 15).has_value() && !thermal_sensor_mask(a840, 10).has_value());
  CHECK(!thermal_sensor_mask(a830, 33).has_value() && !thermal_sensor_mask(a830, 0xffffffffu).has_value());
  ThermalProfile bad = a830;
  bad.level_count = 4;
  CHECK(!thermal_sensor_mask(bad, 1).has_value());
}

void test_table() {
  const ThermalProfile& a840 = *kgsl_thermal_profile(*find_chip(kA840, {}));
  HfiPayload payload;
  CHECK(build_thermal_table(a840, 3, &payload));
  const std::vector<uint32_t> expected{1, 0x00010001, 0x7ff, 900, 0, 0, 1, 1130, 10, 30, 20, 250, 3, 50, 37, 20};
  CHECK(payload.count == kThermalTableDwords && std::vector<uint32_t>(payload.word, payload.word + payload.count) == expected);
  // A refused mask leaves an empty payload.
  CHECK(!build_thermal_table(a840, 10, &payload) && payload.count == 0);
}

void test_send() {
  World w(kA840);
  const ThermalReport r = send_thermal_mitigation(w.channel, *w.chip, 0x7);
  CHECK(r.result == HfiResult::Ok && r.sent && r.sensor_mask == 0x7ff && r.failed_message == 0xffffffffu);
  CHECK(w.firmware.received.size() == 2 && w.firmware.received[0].id == kHfiFeatureCtrl && w.firmware.received[1].id == kHfiThermTable);
  CHECK(w.firmware.received[0].payload == std::vector<uint32_t>({kFeatureThermal, 1, 0}));
  CHECK(w.firmware.received[1].payload.size() == 16 && w.firmware.received[1].payload[2] == 0x7ff && w.firmware.received[1].payload[0] == 1);
  CHECK(w.firmware.violations.empty() && w.map.bad_accesses() == 0);
  // A830 with two slices enabled: 2 x 2 + 2 = 6 sensors.
  World a830(kA830);
  const ThermalReport r830 = send_thermal_mitigation(a830.channel, *a830.chip, 0x5);
  CHECK(r830.sent && r830.sensor_mask == 0x3f && a830.firmware.received[1].payload[2] == 0x3f);
}

void test_send_failures() {
  {
    World w(kA810);   // no profile: nothing is sent
    const ThermalReport r = send_thermal_mitigation(w.channel, *w.chip, 0x3);
    CHECK(r.result == HfiResult::Ok && !r.sent && w.firmware.received.empty());
  }
  {
    World w(kA840);   // a slice mask with ten slices: 32 sensors, refused before anything is sent
    const ThermalReport r = send_thermal_mitigation(w.channel, *w.chip, 0x3ff);
    CHECK(r.result == HfiResult::BadMessage && r.failed_message == kHfiThermTable && !r.sent && w.firmware.received.empty());
  }
  {
    World w(kA840);   // the feature is refused: no table
    w.firmware.answers[kHfiFeatureCtrl].error = 1;
    const ThermalReport r = send_thermal_mitigation(w.channel, *w.chip, 0x7);
    CHECK(r.result == HfiResult::Rejected && r.failed_message == kHfiFeatureCtrl && !r.sent && w.firmware.received.size() == 1);
  }
  {
    World w(kA840);   // the table is refused
    w.firmware.answers[kHfiThermTable].error = 3;
    const ThermalReport r = send_thermal_mitigation(w.channel, *w.chip, 0x7);
    CHECK(r.result == HfiResult::Rejected && r.failed_message == kHfiThermTable && !r.sent && w.firmware.received.size() == 2);
  }
  {
    World w(kA830);   // the table is never acknowledged
    w.firmware.answers[kHfiThermTable].silent = true;
    const ThermalReport r = send_thermal_mitigation(w.channel, *w.chip, 0x7);
    CHECK(r.result == HfiResult::Timeout && r.failed_message == kHfiThermTable && !r.sent);
  }
}

void test_secure_requests() {
  CHECK(tsense_period_request(true) == kGpuInitTsenseEnable);
  CHECK(tsense_period_request(false) == (kGpuInitTsenseEnable | kGpuInitTsenseMeasureDefaultDisable));
  CHECK(tsense_period_request(false) == 0x18);
  drivertest::FakeAdrenoGmuSecureWorld secure;
  CHECK(set_tsense_period(&secure, false) == SecureStatus::Ok && set_tsense_period(&secure, true) == SecureStatus::Ok);
  CHECK(secure.calls == std::vector<std::string>({"init 0x18", "init 0x8"}));
  secure.init_registers = SecureStatus::Failed;
  CHECK(set_tsense_period(&secure, true) == SecureStatus::Failed);
  secure.is_present = false;
  CHECK(set_tsense_period(&secure, true) == SecureStatus::NotSupported && set_tsense_period(nullptr, false) == SecureStatus::NotSupported);
  // KGSL's secure-init request: Linux's bits plus BCL_EN with BCL. A840 has a CLX table, A830 does not.
  const ChipInfo& a840 = *find_chip(kA840, {});
  const ChipInfo& a830 = *find_chip(kA830, {});
  CHECK(gpu_init_request_kgsl(a840, true) == 0xf && gpu_init_request_kgsl(a840, false) == 0xd);
  CHECK(gpu_init_request_kgsl(a830, true) == 0xb && gpu_init_request_kgsl(a830, false) == gpu_init_request(a830));
  // secure_init sends the request it is given.
  RegisterModel gpu{"gpu", 0x90000}, gmu{"gmu", 0x30000}, rscc{"rscc", 0x10000}, cx{"cx_mem", 0x2000};
  AdrenoGmuRegisterMap map;
  AdrenoGmuRegisterMap::Spaces spaces{&gpu, &gmu, kGmuOffset, &rscc, nullptr, nullptr, &cx};
  CHECK(map.bind(a840, a840.power, spaces) == AdrenoGmuRegisterMap::Status::Ok);
  drivertest::FakeAdrenoGmuSecureWorld world;
  CHECK(secure_init(map, a840, &world, gpu_init_request_kgsl(a840, true)).ok() && world.calls == std::vector<std::string>({"init 0xf"}));
  drivertest::FakeAdrenoGmuSecureWorld plain;
  CHECK(secure_init(map, a840, &plain).ok() && plain.calls == std::vector<std::string>({"init 0xd"}));
}

}  // namespace

int main() {
  test_profiles();
  test_sensor_mask();
  test_table();
  test_send();
  test_send_failures();
  test_secure_requests();
  if (g_failed == 0) printf("AdrenoGmuThermalTest: all passed\n");
  return g_failed == 0 ? 0 : 1;
}
