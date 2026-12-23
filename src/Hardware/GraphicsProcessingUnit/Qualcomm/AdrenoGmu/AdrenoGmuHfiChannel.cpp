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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuHfiChannel.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuHwsched.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuRegisters.hpp"

namespace hardware::adreno_gmu {
namespace {

constexpr uint32_t kMsgqBit = 1u << 0;
constexpr uint32_t kDoorbell = 1u << 0;   // HOST2GMU_INTR_SET bit 0: a command is waiting

// The largest message a header can describe (255 dwords) plus one: a read buffer no valid message overflows.
constexpr uint32_t kReadBufferDwords = 256;

// A HWSCHED acknowledgement whose dword 2 reads this: the GMU is hung (Hfi.md section 4).
constexpr uint32_t kHungValue = 0xffffffffu;

bool is_acknowledgement(uint32_t header) {
  // The NOP and RECORD flags (bits 18-19) share the type nibble and are not part of the type.
  const uint32_t type = HfiHeader::type(header & ~(kHfiHeaderNop | kHfiHeaderRecord));
  return HfiHeader::id(header) == kHfiAck || type == HfiHeader::kTypeAck || type == HfiHeader::kTypeAckV1;
}

}  // namespace

const char* hfi_result_name(HfiResult result) {
  switch (result) {
    case HfiResult::Ok: return "ok";
    case HfiResult::NotReady: return "not ready";
    case HfiResult::QueueFull: return "command queue full";
    case HfiResult::Timeout: return "no acknowledgement";
    case HfiResult::Rejected: return "rejected by the firmware";
    case HfiResult::NotSupported: return "unknown to the firmware";
    case HfiResult::Corrupt: return "response queue corrupt";
    case HfiResult::BadMessage: return "bad message";
    case HfiResult::FirmwareError: return "GMU error message";
    case HfiResult::Hung: return "GMU hung";
    case HfiResult::Unexpected: return "unexpected GMU message";
    case HfiResult::RequestFailed: return "GMU request not served";
  }
  return "unknown";
}

void AdrenoGmuHfiChannel::bind(AdrenoGmuRegisterMap& map, AdrenoGmuHfiQueues& queues, driver::ITimeSource& time) {
  map_ = &map;
  queues_ = &queues;
  time_ = &time;
}

bool AdrenoGmuHfiChannel::status_word() const {
  const uint32_t major = GmuVersions::major(hfi_version_), minor = GmuVersions::minor(hfi_version_);
  return major > 2 || (major == 2 && minor >= 5);
}

HfiResult AdrenoGmuHfiChannel::post(uint32_t id, uint32_t type, uint32_t flags, ArrayView<const uint32_t> payload, uint32_t* sequence_out) {
  if (!map_ || !queues_ || !time_ || !queues_->ready()) [[unlikely]] return HfiResult::NotReady;
  if (payload.size() > HfiPayload::kMaxDwords || id > 0xff) [[unlikely]] return HfiResult::BadMessage;
  // Header and payload in one buffer: the queue writes a message as one unit.
  uint32_t message[HfiPayload::kMaxDwords + 1];
  const uint32_t dwords = static_cast<uint32_t>(payload.size()) + 1;
  const uint32_t sequence = HfiHeader::next_sequence(sequence_);
  const uint32_t record = recording_ && !warmboot_never_recorded(id) ? kHfiHeaderRecord : 0u;
  message[0] = HfiHeader::make(id, dwords, type, sequence) | flags | record;
  for (uint32_t i = 0; i < payload.size(); ++i) message[i + 1] = payload[i];
  const AdrenoGmuHfiQueues::Status written = queues_->write(AdrenoGmuHfiQueues::kCommand, ArrayView<const uint32_t>(message, dwords));
  if (written == AdrenoGmuHfiQueues::Status::Full) [[unlikely]] return HfiResult::QueueFull;
  if (written != AdrenoGmuHfiQueues::Status::Ok) [[unlikely]] return HfiResult::Corrupt;
  sequence_ = sequence;
  map_->gmu_write(reg::gmu::kGmuHost2gmuIntrSet, kDoorbell);
  *sequence_out = sequence;
  return HfiResult::Ok;
}

HfiResult AdrenoGmuHfiChannel::send_reply(uint32_t id, ArrayView<const uint32_t> payload) {
  uint32_t sequence = 0;
  return post(id, HfiHeader::kTypeAck, 0, payload, &sequence);
}

HfiResult AdrenoGmuHfiChannel::send(uint32_t id, ArrayView<const uint32_t> payload, HfiReply* reply) {
  if (reply) *reply = HfiReply{};
  uint32_t sequence = 0;
  const HfiResult posted = post(id, HfiHeader::kTypeCommand, 0, payload, &sequence);
  if (posted != HfiResult::Ok) [[unlikely]] return posted;
  return wait(id, sequence, reply);
}

HfiResult AdrenoGmuHfiChannel::send_flagged(uint32_t id, uint32_t header_flags, ArrayView<const uint32_t> payload, HfiReply* reply) {
  if (reply) *reply = HfiReply{};
  if ((header_flags & ~(kHfiHeaderNop | kHfiHeaderRecord)) != 0) [[unlikely]] return HfiResult::BadMessage;
  uint32_t sequence = 0;
  const HfiResult posted = post(id, HfiHeader::kTypeCommand, header_flags, payload, &sequence);
  if (posted != HfiResult::Ok) [[unlikely]] return posted;
  return wait(id, sequence, reply);
}

HfiResult AdrenoGmuHfiChannel::wait(uint32_t id, uint32_t sequence, HfiReply* reply) {
  const bool with_status = status_word();
  const uint64_t start = time_->now_us();
  uint32_t buffer[kReadBufferDwords];
  for (;;) {
    const uint64_t elapsed = time_->now_us() - start;
    const uint64_t left = elapsed < kAckTimeoutUs ? kAckTimeoutUs - elapsed : 0;
    if (!map_->gmu_poll(reg::gmu::kGmuGmu2hostIntrInfo, kMsgqBit, kMsgqBit, *time_, left, kAckPollUs)) [[unlikely]] return HfiResult::Timeout;
    map_->gmu_write(reg::gmu::kGmuGmu2hostIntrClr, kMsgqBit);
    for (;;) {
      uint32_t length = 0;
      const AdrenoGmuHfiQueues::Status read = queues_->read(AdrenoGmuHfiQueues::kResponse, ArrayView<uint32_t>(buffer, kReadBufferDwords), &length);
      if (read == AdrenoGmuHfiQueues::Status::Empty) break;   // nothing (more) yet: wait for the next MSGQ
      if (read != AdrenoGmuHfiQueues::Status::Ok) [[unlikely]] return HfiResult::Corrupt;
      const uint32_t header = buffer[0];
      if (HfiHeader::id(header) == kHfiError) {   // logged and skipped (section 10.2); fatal in HWSCHED mode (the handler decides)
        ++error_messages_;
        last_error_code_ = length > 1 ? buffer[1] : 0;
        if (!handler_) continue;
      }
      // An acknowledgement of this command: it echoes the command's id and sequence number (the NOP and RECORD flags of bits 18-19 are not compared).
      const bool ours = is_acknowledgement(header) && length >= 3 && HfiHeader::id(buffer[1]) == id && HfiHeader::sequence(buffer[1]) == sequence;
      if (!ours) {
        // A stale acknowledgement is skipped in both modes; in HWSCHED mode every other message is the handler's.
        if (!handler_ || is_acknowledgement(header)) {
          ++skipped_;
          continue;
        }
        const HfiResult served = handler_->serve(ArrayView<const uint32_t>(buffer, length));
        if (served != HfiResult::Ok) [[unlikely]] return served;
        continue;
      }
      const uint32_t value = buffer[2];
      const uint32_t status = with_status && length > 3 ? buffer[3] : 0;
      if (reply) {
        reply->value = value;
        reply->status = status;
        const uint32_t first = with_status ? 4 : 3;
        for (uint32_t i = first; i < length && reply->count < HfiReply::kMaxWords; ++i) reply->word[reply->count++] = buffer[i];
      }
      if (handler_ && value == kHungValue) [[unlikely]] return HfiResult::Hung;
      if (with_status && status == kHfiStatusNoEntry) return HfiResult::NotSupported;
      // Before HFI 2.5 a non-zero error word fails the command; from 2.5 on the status decides, and the messages of section 10.3 still fail on a
      // non-zero dword 2 as KGSL does (GET_VALUE, whose dword 2 is the value, is the caller's to judge through `reply`).
      if (with_status && status != kHfiStatusSuccess) [[unlikely]] return HfiResult::Rejected;
      if (value != 0 && id != kHfiGetValue) [[unlikely]] return HfiResult::Rejected;
      return HfiResult::Ok;
    }
  }
}

// ------------------------------------------------------------------------------------------------------------------------------ startup

namespace {

// Sends one built message; records the failing id.
[[nodiscard]] bool step(AdrenoGmuHfiChannel& channel, uint32_t id, bool built, const HfiPayload& payload, HfiStartReport* report,
                        HfiReply* reply = nullptr) {
  if (!built) [[unlikely]] {
    report->result = HfiResult::BadMessage;
    report->failed_message = id;
    return false;
  }
  const HfiResult result = channel.send(id, payload, reply);
  if (result != HfiResult::Ok) [[unlikely]] {
    report->result = result;
    report->failed_message = id;
    return false;
  }
  return true;
}

}  // namespace

HfiStartReport start_hfi_legacy(AdrenoGmuHfiChannel& channel, const ChipInfo& chip, const HfiStartInput& input) {
  HfiStartReport report;
  HfiPayload payload;
  HfiReply reply;
  if (!input.bandwidth) [[unlikely]] {
    report.result = HfiResult::BadMessage;
    report.failed_message = kHfiBwTable;
    return report;
  }
  if (!step(channel, kHfiInit, build_init(input.debug_address, input.debug_bytes, input.boot_state, &payload), payload, &report)) [[unlikely]] {
    return report;
  }
  if (!step(channel, kHfiFwVersion, build_fw_version(&payload), payload, &report, &reply)) [[unlikely]] return report;
  report.firmware_version = reply.count ? reply.word[0] : 0;
  if (!step(channel, kHfiPerfTable, build_perf_table(PerfTableForm::V1, input.perf, &payload), payload, &report)) [[unlikely]] return report;
  if (!step(channel, kHfiBwTable, build_bw_table(*input.bandwidth, &payload), payload, &report)) [[unlikely]] return report;
  build_empty(&payload);
  report.test_failed = channel.send(kHfiTest, payload) != HfiResult::Ok;   // ignored (section 10.11)
  (void)chip;
  return report;
}

HfiStartReport start_hfi_v2(AdrenoGmuHfiChannel& channel, const ChipInfo& chip, const HfiStartInput& input) {
  HfiStartReport report;
  HfiPayload payload;
  if (!input.bandwidth || !input.perf.gpu) [[unlikely]] {
    report.result = HfiResult::BadMessage;
    report.failed_message = input.bandwidth ? kHfiPerfTable : kHfiBwTable;
    return report;
  }
  const PerfTableForm form = perf_table_form(chip);
  if (!step(channel, perf_table_message(form), build_perf_table(form, input.perf, &payload), payload, &report)) [[unlikely]] return report;
  if (!step(channel, kHfiBwTable, build_bw_table(*input.bandwidth, &payload), payload, &report)) [[unlikely]] return report;
  if (has_acd(*input.perf.gpu)) {
    if (!step(channel, kHfiFeatureCtrl, build_feature_ctrl(kFeatureAcd, 1, 0, &payload), payload, &report)) [[unlikely]] return report;
    if (!step(channel, kHfiAcd, build_acd_table(*input.perf.gpu, &payload), payload, &report)) [[unlikely]] return report;
    report.sent_acd = true;
  }
  if (chip.clx) {
    if (!step(channel, kHfiFeatureCtrl, build_feature_ctrl(kFeatureClx, 1, 0, &payload), payload, &report)) [[unlikely]] return report;
    if (!step(channel, kHfiClxTable, build_clx_table(*chip.clx, &payload), payload, &report)) [[unlikely]] return report;
    report.sent_clx = true;
    if (chip.clx->limit_count != 0) {
      if (!step(channel, kHfiFeatureCtrl, build_feature_ctrl(kFeatureIffPclx, 1, 0, &payload), payload, &report)) [[unlikely]] return report;
      if (!step(channel, kHfiTable, build_limits_table(*chip.clx, &payload), payload, &report)) [[unlikely]] return report;
      report.sent_limits = true;
    }
  }
  if (input.ifpc && !step(channel, kHfiFeatureCtrl, build_feature_ctrl(kFeatureIfpc, 1, kIfpcHysteresis, &payload), payload, &report))
      [[unlikely]] {
    return report;
  }
  if (chip.thin_memory_config != 0 &&
      !step(channel, kHfiFeatureCtrl, build_feature_ctrl(kFeatureThinMemCfg, 1, thin_memory_data(chip.thin_memory_config), &payload), payload,
            &report)) [[unlikely]] {
    return report;
  }
  if (!step(channel, kHfiCoreFwStart, build_core_fw_start(&payload), payload, &report)) [[unlikely]] return report;
  build_empty(&payload);
  (void)step(channel, kHfiStart, true, payload, &report);
  return report;
}

// ------------------------------------------------------------------------------------------------------------------------------ OOB

const char* oob_status_name(OobStatus status) {
  switch (status) {
    case OobStatus::Ok: return "ok";
    case OobStatus::Timeout: return "no acknowledgement";
    case OobStatus::NotAvailable: return "no such request";
  }
  return "unknown";
}

bool oob_bits(PowerControl power, OobRequest request, OobBits* out) {
  *out = OobBits{0, 0, 0};
  switch (power) {
    case PowerControl::LegacyGmu: {
      constexpr OobBits kLegacy[] = {{16, 24, 24}, {17, 25, 25}, {22, 30, 30}, {23, 31, 31}};
      *out = kLegacy[static_cast<uint32_t>(request)];
      return true;
    }
    case PowerControl::Gmu:
      if (request == OobRequest::Gpu) *out = OobBits{30, 31, 31};
      else if (request == OobRequest::PerfCounter) *out = OobBits{28, 30, 29};
      else return false;
      return true;
    case PowerControl::Rgmu:   // KGSL: request n sets 16 + n, is acknowledged at 16 + n and released at 24 + n
      if (request == OobRequest::Gpu) *out = OobBits{16, 16, 24};
      else if (request == OobRequest::PerfCounter) *out = OobBits{17, 17, 25};
      else return false;
      return true;
    case PowerControl::Wrapper: return false;
  }
  return false;
}

void AdrenoGmuOob::bind(AdrenoGmuRegisterMap& map, driver::ITimeSource& time, PowerControl power) {
  map_ = &map;
  time_ = &time;
  power_ = power;
  perf_counter_holders_ = 0;
  last_info_ = 0;
}

OobStatus AdrenoGmuOob::set(OobRequest request) {
  OobBits bits;
  if (!map_ || !oob_bits(power_, request, &bits)) [[unlikely]] return OobStatus::NotAvailable;
  map_->gmu_write(reg::gmu::kGmuHost2gmuIntrSet, 1u << bits.set);
  const uint32_t ack = 1u << bits.ack;
  if (!map_->gmu_poll(reg::gmu::kGmuGmu2hostIntrInfo, ack, ack, *time_, kTimeoutUs, kPollUs, &last_info_)) [[unlikely]] return OobStatus::Timeout;
  map_->gmu_write(reg::gmu::kGmuGmu2hostIntrClr, ack);
  return OobStatus::Ok;
}

OobStatus AdrenoGmuOob::clear(OobRequest request) {
  OobBits bits;
  if (!map_ || !oob_bits(power_, request, &bits)) [[unlikely]] return OobStatus::NotAvailable;
  map_->gmu_write(reg::gmu::kGmuHost2gmuIntrSet, 1u << bits.clear);
  return OobStatus::Ok;
}

OobStatus AdrenoGmuOob::acquire_perf_counter() {
  if (perf_counter_holders_ == 0) {
    const OobStatus status = set(OobRequest::PerfCounter);
    if (status != OobStatus::Ok) [[unlikely]] return status;
  }
  ++perf_counter_holders_;
  return OobStatus::Ok;
}

OobStatus AdrenoGmuOob::release_perf_counter() {
  if (perf_counter_holders_ == 0) [[unlikely]] return OobStatus::NotAvailable;   // released more often than acquired
  if (--perf_counter_holders_ != 0) return OobStatus::Ok;
  return clear(OobRequest::PerfCounter);
}

}  // namespace hardware::adreno_gmu
