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

// The HFI command channel, the startup sequences and the OOB handshakes of the Adreno GMU unit (AdrenoGmu/AdrenoGmuHfiChannel,
// docs/Hardware/Qualcomm/AdrenoGmu.md sections 10.2, 10.11 and 10.12), against the GMU firmware model tests/FakeAdrenoGmuFirmware.hpp.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "FakeAdrenoGmuFirmware.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuHfiChannel.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuRegisters.hpp"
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

struct World {
  RegisterModel gpu{"gpu", 0x90000};
  RegisterModel gmu{"gmu", 0x30000};
  RegisterModel rscc{"rscc", 0x10000};
  drivertest::FakeDriverTime time;
  std::vector<uint32_t> hfi_memory = std::vector<uint32_t>(AdrenoGmuHfiQueues::kBufferBytes / 4);
  const ChipInfo* chip;
  PowerControl power;
  AdrenoGmuRegisterMap map;
  AdrenoGmuHfiQueues queues;
  AdrenoGmuHfiChannel channel;
  AdrenoGmuOob oob;
  FakeAdrenoGmuFirmware firmware;

  static FakeAdrenoGmuFirmware::Scheme scheme_of(PowerControl power) {
    return power == PowerControl::LegacyGmu ? FakeAdrenoGmuFirmware::Scheme::Legacy
           : power == PowerControl::Rgmu    ? FakeAdrenoGmuFirmware::Scheme::Rgmu
                                            : FakeAdrenoGmuFirmware::Scheme::V2;
  }
  explicit World(uint32_t chip_id)
      : chip(find_chip(chip_id, {})), power(chip->power), firmware(gmu, kGmuOffset, scheme_of(chip->power)) {
    AdrenoGmuRegisterMap::Spaces spaces{&gpu, &gmu, kGmuOffset, &rscc};
    if (map.bind(*chip, power, spaces) != AdrenoGmuRegisterMap::Status::Ok) printf("bind failed\n");
    ByteView memory(reinterpret_cast<uint8_t*>(hfi_memory.data()), AdrenoGmuHfiQueues::kBufferBytes);
    if (!queues.init(memory, kHfiGmuAddress, power == PowerControl::LegacyGmu ? HfiVersion::V1 : HfiVersion::V2)) printf("init failed\n");
    firmware.set_hfi_memory(memory.data(), AdrenoGmuHfiQueues::kBufferBytes, kHfiGmuAddress);
    channel.bind(map, queues, time);
    oob.bind(map, time, power);
  }
  uint64_t gmu_byte(uint32_t reg) const { return uint64_t{reg} * 4 - kGmuOffset; }
  std::vector<uint64_t> host_interrupts() const { return gmu.writes_to(gmu_byte(reg::gmu::kGmuHost2gmuIntrSet)); }
};

void test_send_and_ack() {
  World w(0x43050a01);
  const uint32_t payload[] = {9, 1, 0x1680};
  HfiReply reply;
  w.firmware.answers[kHfiFeatureCtrl].payload = {0xabc};
  CHECK(w.channel.send(kHfiFeatureCtrl, payload, &reply) == HfiResult::Ok);
  CHECK(w.firmware.received.size() == 1 && w.firmware.received[0].id == kHfiFeatureCtrl && w.firmware.received[0].sequence == 1);
  CHECK(w.firmware.received[0].payload == std::vector<uint32_t>({9, 1, 0x1680}));
  CHECK(reply.value == 0 && reply.count == 1 && reply.word[0] == 0xabc);
  CHECK(w.host_interrupts() == std::vector<uint64_t>({1}));
  // MSGQ was acknowledged in GMU2HOST_INTR_CLR, and the response queue is empty again.
  CHECK(w.gmu.writes_to(w.gmu_byte(reg::gmu::kGmuGmu2hostIntrClr)) == std::vector<uint64_t>({1}));
  CHECK(w.queues.field(AdrenoGmuHfiQueues::kResponse, AdrenoGmuHfiQueues::kReadIndex) ==
        w.queues.field(AdrenoGmuHfiQueues::kResponse, AdrenoGmuHfiQueues::kWriteIndex));
  // The next command gets the next sequence number.
  CHECK(w.channel.send(kHfiStart, ArrayView<const uint32_t>()) == HfiResult::Ok && w.firmware.received[1].sequence == 2);
  CHECK(w.channel.last_sequence() == 2 && w.firmware.violations.empty() && w.map.bad_accesses() == 0);
}

void test_ack_errors() {
  World w(0x43050a01);
  // A non-zero error word fails the command.
  w.firmware.answers[kHfiAcd].error = 5;
  HfiReply reply;
  CHECK(w.channel.send(kHfiAcd, ArrayView<const uint32_t>(), &reply) == HfiResult::Rejected && reply.value == 5);
  // An ERR message before the acknowledgement is counted and skipped.
  w.firmware.answers[kHfiStart].error_message_first = true;
  CHECK(w.channel.send(kHfiStart, ArrayView<const uint32_t>()) == HfiResult::Ok);
  CHECK(w.channel.error_messages() == 1 && w.channel.last_error_code() == 0x00010002u);
  // An acknowledgement of another sequence number is skipped.
  w.firmware.answers[kHfiCoreFwStart].stale_ack_first = true;
  const uint32_t zero[] = {0};
  CHECK(w.channel.send(kHfiCoreFwStart, zero) == HfiResult::Ok && w.channel.skipped_messages() == 1);
  // No acknowledgement: 1 s of 100 us polls, then a timeout.
  w.firmware.answers[kHfiTest].silent = true;
  const uint64_t before = w.time.total_delay_us();
  CHECK(w.channel.send(kHfiTest, ArrayView<const uint32_t>()) == HfiResult::Timeout);
  CHECK(w.time.total_delay_us() - before >= AdrenoGmuHfiChannel::kAckTimeoutUs);
  CHECK(w.firmware.violations.empty());
}

void test_status_word() {
  World w(0x44050a01);
  CHECK(!w.channel.status_word());
  w.channel.set_firmware_hfi_version(0x20040000);   // 2.4: no status word
  CHECK(!w.channel.status_word());
  w.channel.set_firmware_hfi_version(0x20050000);   // 2.5
  CHECK(w.channel.status_word());
  w.firmware.with_status = true;
  HfiReply reply;
  w.firmware.answers[kHfiFeatureCtrl] = FakeAdrenoGmuFirmware::Answer{0, 8, {}, false, false, false};
  const uint32_t payload[] = {kFeatureMinBw, 1, 0x1e00};
  CHECK(w.channel.send(kHfiFeatureCtrl, payload, &reply) == HfiResult::NotSupported && reply.status == 8);
  w.firmware.answers[kHfiFeatureCtrl].status = 3;
  CHECK(w.channel.send(kHfiFeatureCtrl, payload, &reply) == HfiResult::Rejected);
  w.firmware.answers[kHfiFeatureCtrl].status = 0;
  w.firmware.answers[kHfiFeatureCtrl].payload = {7};
  CHECK(w.channel.send(kHfiFeatureCtrl, payload, &reply) == HfiResult::Ok && reply.count == 1 && reply.word[0] == 7);
  // GET_VALUE: dword 2 is the value itself, not an error.
  w.firmware.answers[kHfiGetValue] = FakeAdrenoGmuFirmware::Answer{0x1234, 0, {}, false, false, false};
  const uint32_t get[] = {1, 0};
  CHECK(w.channel.send(kHfiGetValue, get, &reply) == HfiResult::Ok && reply.value == 0x1234);
  w.channel.set_firmware_hfi_version(0x30000000);   // 3.0 is after 2.5
  CHECK(w.channel.status_word());
}

void test_channel_failures() {
  World w(0x43050a01);
  AdrenoGmuHfiChannel unbound;
  CHECK(unbound.send(kHfiStart, ArrayView<const uint32_t>()) == HfiResult::NotReady);
  uint32_t big[HfiPayload::kMaxDwords + 1] = {};
  CHECK(w.channel.send(kHfiStart, ArrayView<const uint32_t>(big, HfiPayload::kMaxDwords + 1)) == HfiResult::BadMessage);
  CHECK(w.channel.send(0x100, ArrayView<const uint32_t>()) == HfiResult::BadMessage);
  // A full command queue: the model never drains it.
  w.firmware.answers[kHfiStart].silent = true;
  // Make the queue look full by moving its read index: read 4, write 0 leaves 3 dwords.
  const uint32_t header = (6 + 0 * 12) * 4;
  w.hfi_memory[(header + 10 * 4) / 4] = 4;
  const uint32_t payload[] = {1, 2, 3, 4};
  CHECK(w.channel.send(kHfiTest, payload) == HfiResult::QueueFull);
  CHECK(w.queues.field(AdrenoGmuHfiQueues::kCommand, AdrenoGmuHfiQueues::kDropped) == 1);
  // A corrupt response queue (write index outside the queue) is reported, not followed.
  World c(0x43050a01);
  const uint32_t response = (6 + 1 * 12) * 4;
  c.firmware.answers[kHfiStart].silent = true;
  c.hfi_memory[(response + 11 * 4) / 4] = 5000;
  c.gmu.poke(c.gmu_byte(reg::gmu::kGmuGmu2hostIntrInfo), 1);
  CHECK(c.channel.send(kHfiStart, ArrayView<const uint32_t>()) == HfiResult::Corrupt);
}

FrequencyTable table_of(std::initializer_list<uint64_t> hz) {
  FrequencyTable t;
  for (uint64_t f : hz) t.entry[t.count++].hz = f;
  return t;
}

void test_start_v2() {
  World w(0x44050a01);   // A840: CLX and limits, IFPC
  FrequencyTable gpu = table_of({0, 300'000'000, 600'000'000}), gmu = table_of({0, 200'000'000});
  gpu.entry[2].acd_level = 0xa0;
  uint32_t gx[3] = {1, 2, 3}, cx[2] = {4, 5}, dep[3] = {6, 7, 8};
  BandwidthTable bw;
  bw.levels = 1, bw.ddr_commands = 3, bw.cnoc_commands = 1;
  HfiStartInput input;
  input.perf = PerfTableInput{&gpu, &gmu, gx, cx, dep};
  input.bandwidth = &bw;
  input.ifpc = true;
  const HfiStartReport report = start_hfi_v2(w.channel, *w.chip, input);
  CHECK(report.result == HfiResult::Ok && report.sent_acd && report.sent_clx && report.sent_limits);
  std::vector<uint32_t> ids;
  for (const auto& m : w.firmware.received) ids.push_back(m.id);
  CHECK(ids == std::vector<uint32_t>({15, 3, 11, 7, 11, 8, 11, 15, 11, 14, 10}));
  const auto& r = w.firmware.received;
  CHECK(r[0].payload[1] == kTableGpuPerf && r[2].payload == std::vector<uint32_t>({kFeatureAcd, 1, 0}));
  CHECK(r[4].payload == std::vector<uint32_t>({kFeatureClx, 1, 0}) && r[6].payload == std::vector<uint32_t>({kFeatureIffPclx, 1, 0}));
  CHECK(r[7].payload[1] == kTableLimitsMit && r[8].payload == std::vector<uint32_t>({kFeatureIfpc, 1, 0x1680}) && r[9].payload == std::vector<uint32_t>({0}));
  CHECK(r[10].payload.empty());

  // A845: thin memory configuration 14, IFPC, no CLX, no ACD.
  World a845(0x44041400);
  gpu.entry[2].acd_level = 0;
  CHECK(start_hfi_v2(a845.channel, *a845.chip, input).result == HfiResult::Ok);
  ids.clear();
  for (const auto& m : a845.firmware.received) ids.push_back(m.id);
  CHECK(ids == std::vector<uint32_t>({15, 3, 11, 11, 14, 10}));
  CHECK(a845.firmware.received[3].payload == std::vector<uint32_t>({kFeatureThinMemCfg, 1, 0xe0}));

  // A740 without IFPC: PERF_TABLE (message 4), BW_TABLE, CORE_FW_START, START.
  World a740(0x43050a01);
  input.ifpc = false;
  CHECK(start_hfi_v2(a740.channel, *a740.chip, input).result == HfiResult::Ok);
  ids.clear();
  for (const auto& m : a740.firmware.received) ids.push_back(m.id);
  CHECK(ids == std::vector<uint32_t>({4, 3, 14, 10}));
  CHECK(a740.firmware.received[0].payload.size() == 58);

  // A failing step stops the sequence and names the message.
  World failing(0x44050a01);
  failing.firmware.answers[kHfiClxTable].error = 1;
  const HfiStartReport bad = start_hfi_v2(failing.channel, *failing.chip, input);
  CHECK(bad.result == HfiResult::Rejected && bad.failed_message == kHfiClxTable && failing.firmware.received.size() == 4);
  // A table the message cannot carry is refused before anything is sent for it.
  World refused(0x43050a01);
  FrequencyTable huge = table_of({0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16});
  uint32_t votes[17] = {};
  input.perf = PerfTableInput{&huge, &gmu, votes, cx, votes};
  const HfiStartReport none = start_hfi_v2(refused.channel, *refused.chip, input);
  CHECK(none.result == HfiResult::BadMessage && none.failed_message == kHfiPerfTable && refused.firmware.received.empty());
}

void test_start_legacy() {
  World w(0x06030001);   // A630
  FrequencyTable gpu = table_of({0, 300'000'000}), gmu = table_of({0, 200'000'000});
  uint32_t gx[2] = {1, 2}, cx[2] = {3, 4};
  BandwidthTable bw;
  bw.levels = 1;
  HfiStartInput input;
  input.perf = PerfTableInput{&gpu, &gmu, gx, cx, {}};
  input.bandwidth = &bw;
  input.debug_address = 0x60020000;
  input.debug_bytes = 0x4000;
  w.firmware.answers[kHfiFwVersion].payload = {0x100a0002};
  w.firmware.answers[kHfiTest].error = 1;   // ignored
  const HfiStartReport report = start_hfi_legacy(w.channel, *w.chip, input);
  CHECK(report.result == HfiResult::Ok && report.firmware_version == 0x100a0002 && report.test_failed);
  std::vector<uint32_t> ids;
  for (const auto& m : w.firmware.received) ids.push_back(m.id);
  CHECK(ids == std::vector<uint32_t>({0, 1, 4, 3, 5}));
  CHECK(w.firmware.received[0].payload == std::vector<uint32_t>({0, 0x60020000, 0x4000, 1}));
  CHECK(w.firmware.received[1].payload == std::vector<uint32_t>({0x100a0000}) && w.firmware.received[2].payload.size() == 42);
  CHECK(w.firmware.received[3].payload.size() == 159 && w.firmware.received[4].payload.empty());
  CHECK(w.firmware.violations.empty());
}

void test_oob_v2() {
  World w(0x43050a01);
  CHECK(w.oob.set(OobRequest::Gpu) == OobStatus::Ok);
  CHECK(w.host_interrupts() == std::vector<uint64_t>({1u << 30}));
  CHECK(w.gmu.writes_to(w.gmu_byte(reg::gmu::kGmuGmu2hostIntrClr)) == std::vector<uint64_t>({1u << 31}));
  CHECK(w.gmu.peek(w.gmu_byte(reg::gmu::kGmuGmu2hostIntrInfo)) == 0);
  CHECK(w.oob.clear(OobRequest::Gpu) == OobStatus::Ok && w.host_interrupts().back() == (1u << 31) && w.firmware.held_requests.empty());
  CHECK(w.oob.set(OobRequest::BootSlumber) == OobStatus::NotAvailable && w.oob.clear(OobRequest::Dcvs) == OobStatus::NotAvailable);
  // Perf counters: reference-counted, set at the first holder (bit 28, ack 30), cleared at the last (bit 29).
  CHECK(w.oob.acquire_perf_counter() == OobStatus::Ok && w.oob.acquire_perf_counter() == OobStatus::Ok && w.oob.perf_counter_holders() == 2);
  CHECK(w.firmware.oob_log == std::vector<uint32_t>({30, 31, 28}));
  CHECK(w.oob.release_perf_counter() == OobStatus::Ok && w.firmware.held_requests.count(28) == 1);
  CHECK(w.oob.release_perf_counter() == OobStatus::Ok && w.firmware.held_requests.empty() && w.firmware.oob_log.back() == 29);
  CHECK(w.oob.release_perf_counter() == OobStatus::NotAvailable);
  // No acknowledgement: 10 ms of 100 us polls, then a timeout with GMU2HOST_INTR_INFO kept for the log.
  w.firmware.oob_answers = false;
  w.gmu.poke(w.gmu_byte(reg::gmu::kGmuGmu2hostIntrInfo), 0x4);
  const uint64_t before = w.time.total_delay_us();
  CHECK(w.oob.set(OobRequest::Gpu) == OobStatus::Timeout && w.oob.last_info() == 0x4);
  CHECK(w.time.total_delay_us() - before >= AdrenoGmuOob::kTimeoutUs);
  CHECK(w.oob.acquire_perf_counter() == OobStatus::Timeout && w.oob.perf_counter_holders() == 0);
  CHECK(w.firmware.violations.empty());
}

void test_oob_legacy_and_rgmu() {
  World legacy(0x06030001);
  CHECK(legacy.oob.set(OobRequest::BootSlumber) == OobStatus::Ok && legacy.host_interrupts().back() == (1u << 22));
  CHECK(legacy.gmu.writes_to(legacy.gmu_byte(reg::gmu::kGmuGmu2hostIntrClr)).back() == (1u << 30));
  CHECK(legacy.oob.clear(OobRequest::BootSlumber) == OobStatus::Ok && legacy.host_interrupts().back() == (1u << 30));
  CHECK(legacy.oob.set(OobRequest::Dcvs) == OobStatus::Ok && legacy.host_interrupts().back() == (1u << 23));
  CHECK(legacy.oob.set(OobRequest::Gpu) == OobStatus::Ok && legacy.host_interrupts().back() == (1u << 16));
  CHECK(legacy.gmu.writes_to(legacy.gmu_byte(reg::gmu::kGmuGmu2hostIntrClr)).back() == (1u << 24));
  CHECK(legacy.oob.set(OobRequest::PerfCounter) == OobStatus::Ok && legacy.host_interrupts().back() == (1u << 17));
  CHECK(legacy.firmware.violations.empty());

  World rgmu(0x06010200);   // A612
  CHECK(rgmu.oob.set(OobRequest::Gpu) == OobStatus::Ok && rgmu.host_interrupts().back() == (1u << 16));
  CHECK(rgmu.gmu.writes_to(rgmu.gmu_byte(reg::gmu::kGmuGmu2hostIntrClr)).back() == (1u << 16));
  CHECK(rgmu.oob.clear(OobRequest::Gpu) == OobStatus::Ok && rgmu.host_interrupts().back() == (1u << 24));
  CHECK(rgmu.oob.acquire_perf_counter() == OobStatus::Ok && rgmu.host_interrupts().back() == (1u << 17));
  CHECK(rgmu.oob.set(OobRequest::BootSlumber) == OobStatus::NotAvailable);
  CHECK(rgmu.firmware.violations.empty());

  OobBits bits;
  CHECK(!oob_bits(PowerControl::Wrapper, OobRequest::Gpu, &bits));
  AdrenoGmuOob unbound;
  CHECK(unbound.set(OobRequest::Gpu) == OobStatus::NotAvailable);
}

}  // namespace

int main() {
  test_send_and_ack();
  test_ack_errors();
  test_status_word();
  test_channel_failures();
  test_start_v2();
  test_start_legacy();
  test_oob_v2();
  test_oob_legacy_and_rgmu();
  if (g_failed) {
    printf("AdrenoGmuHfiChannelTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("AdrenoGmuHfiChannelTest: all passed\n");
  return 0;
}
