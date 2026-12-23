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
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuHwsched.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuHfi.hpp"

namespace hardware::adreno_gmu {
namespace {

[[nodiscard]] bool push_all(HfiPayload* out, ArrayView<const uint32_t> words) {
  out->clear();
  for (uint32_t word : words) {
    if (!out->push(word)) [[unlikely]] return false;
  }
  return true;
}

uint32_t low(uint64_t value) { return static_cast<uint32_t>(value); }
uint32_t high(uint64_t value) { return static_cast<uint32_t>(value >> 32); }
uint64_t join(uint32_t lo, uint32_t hi) { return uint64_t{lo} | (uint64_t{hi} << 32); }

// The common checks of every parser: the id, at least `minimum` words, and a header length that the message holds.
HwschedParse check(ArrayView<const uint32_t> message, uint32_t id, uint32_t minimum) {
  if (message.empty()) [[unlikely]] return HwschedParse::Truncated;
  const uint32_t header = message[0];
  if (HfiHeader::id(header) != id) [[unlikely]] return HwschedParse::WrongId;
  const uint32_t said = HfiHeader::dwords(header);
  if (said < minimum || said > message.size()) [[unlikely]] return HwschedParse::Truncated;
  return HwschedParse::Ok;
}

// Splits `words` into sections; false (with the reason) when one runs past the end, has an odd count, or there are too many.
HwschedParse parse_sections(ArrayView<const uint32_t> words, ContextBad* out) {
  uint32_t at = 0;
  while (at < words.size()) {
    const uint32_t head = words[at];
    const uint32_t type = head & 0xffff, dwords = head >> 16;
    ++at;
    if (dwords > words.size() - at) [[unlikely]] return HwschedParse::Truncated;
    if ((dwords & 1) != 0 || out->section_count == ContextBad::kMaxSections) [[unlikely]] return HwschedParse::BadField;
    ContextBadSectionView& section = out->section[out->section_count++];
    section.type = static_cast<uint16_t>(type);
    section.pairs = words.subview(at, dwords);
    at += dwords;
  }
  return HwschedParse::Ok;
}

}  // namespace

bool build_get_value(uint32_t type, uint32_t subtype, HfiPayload* out) {
  const uint32_t words[] = {type, subtype};
  return push_all(out, words);
}

bool build_set_value(uint32_t type, uint32_t subtype, uint32_t data, HfiPayload* out) {
  const uint32_t words[] = {type, subtype, data};
  return push_all(out, words);
}

// ------------------------------------------------------------------------------------------------------------------------------ MEM_ALLOC

HwschedParse parse_mem_alloc(ArrayView<const uint32_t> message, bool legacy, MemAllocRequest* out) {
  *out = MemAllocRequest{};
  const uint32_t length = legacy ? 10u : 11u;
  const HwschedParse status = check(message, kHfiMemAlloc, length);
  if (status != HwschedParse::Ok) [[unlikely]] return status;
  MemAllocRequest request;
  request.header = message[0];
  request.legacy = legacy;
  request.version = legacy ? 0 : message[1];
  request.gpu_address = join(message[2], message[3]);
  request.flags = message[4];
  request.kind = message[5];
  request.host_handle = message[6];
  request.gmu_handle = message[7];
  request.gmu_address = message[8];
  request.bytes = message[9];
  request.align = legacy ? 0 : message[10];
  if (request.bytes == 0 || request.kind >= kMemKindCount || request.gmu_align_log2() >= 32 || request.mapping_align_log2() >= 32) [[unlikely]] {
    return HwschedParse::BadField;
  }
  *out = request;
  return HwschedParse::Ok;
}

bool build_mem_alloc_reply(const MemAllocRequest& request, uint64_t gpu_address, uint32_t gmu_address, HfiPayload* out) {
  const uint32_t words[] = {request.header, low(gpu_address), high(gpu_address), request.flags, request.kind, request.gmu_handle,
                            request.gmu_handle, gmu_address, request.bytes, request.align};
  // The legacy descriptor has no align field.
  return push_all(out, ArrayView<const uint32_t>(words, request.legacy ? 9u : 10u));
}

// ------------------------------------------------------------------------------------------------------------------------- GMU_CNTR_REGISTER

HwschedParse parse_gmu_counter(ArrayView<const uint32_t> message, uint32_t id, GmuCounterRequest* out) {
  *out = GmuCounterRequest{};
  if (id != kHfiGmuCntrRegister && id != kHfiGmuCntrRelease) [[unlikely]] return HwschedParse::WrongId;
  const HwschedParse status = check(message, id, 3);
  if (status != HwschedParse::Ok) [[unlikely]] return status;
  out->header = message[0];
  out->group = message[1];
  out->countable = message[2];
  return HwschedParse::Ok;
}

bool build_gmu_counter_reply(const GmuCounterRequest& request, uint32_t low_register, uint32_t high_register, HfiPayload* out) {
  if (low_register > UINT32_MAX / 4 || high_register > UINT32_MAX / 4) [[unlikely]] return false;
  const uint32_t words[] = {request.header, request.group, request.countable, low_register * 4, high_register * 4};
  return push_all(out, words);
}

// ------------------------------------------------------------------------------------------------------------------------------ contexts

bool context_flags_word(const ContextRegistration& context, uint32_t* out) {
  constexpr uint32_t kFieldBits = (0xfu << 12) | (0x1fu << 20) | (0x7u << 25);
  const uint32_t type = static_cast<uint32_t>(context.type), style = static_cast<uint32_t>(context.preemption);
  if (context.priority > 0xf || type > 0x1f || style > 0x7 || (context.flags & kFieldBits) != 0) [[unlikely]] return false;
  *out = context.flags | (context.priority << 12) | (type << 20) | (style << 25);
  return true;
}

bool build_register_context(const ContextRegistration& context, HfiPayload* out) {
  out->clear();
  uint32_t flags = 0;
  if (!context_flags_word(context, &flags)) [[unlikely]] return false;
  const uint32_t words[] = {context.id, flags, low(context.page_table), high(context.page_table), context.id, context.context_bank};
  return push_all(out, words);
}

bool build_context_pointers(const ContextPointers& pointers, HfiPayload* out) {
  const uint32_t words[] = {pointers.id,
                            low(pointers.sop_address), high(pointers.sop_address),
                            low(pointers.eop_address), high(pointers.eop_address),
                            low(pointers.user_context_record), high(pointers.user_context_record),
                            kContextPointersVersion, pointers.context_queue, pointers.dcvs_profile};
  return push_all(out, words);
}

bool build_context_timestamp(uint32_t context, uint32_t timestamp, HfiPayload* out) {
  const uint32_t words[] = {context, timestamp};
  return push_all(out, words);
}

bool build_fw_halt(bool halt, HfiPayload* out) {
  const uint32_t words[] = {halt ? 1u : 0u};
  return push_all(out, words);
}

bool build_context_rule(uint32_t context, uint32_t type, uint32_t subtype, HfiPayload* out) {
  const uint32_t words[] = {context, type, subtype};
  return push_all(out, words);
}

bool build_context_priority_update(uint32_t version, uint32_t context, uint32_t priority, uint64_t flags, HfiPayload* out) {
  const uint32_t words[] = {version, context, priority, low(flags), high(flags)};
  return push_all(out, words);
}

bool build_hw_fence_info(const HwFenceInfo& info, HfiPayload* out) {
  const uint32_t words[] = {info.version,         info.gmu_context,  info.error,          low(info.context),    high(info.context),
                            low(info.timestamp),  high(info.timestamp), low(info.flags),    high(info.flags),     low(info.hash_index),
                            high(info.hash_index)};
  return push_all(out, words);
}

bool build_issue_syncobj(uint32_t version, uint32_t flags, uint32_t timestamp, ArrayView<const SyncObject> objects, HfiPayload* out) {
  out->clear();
  if (objects.size() > kMaxSyncObjects) [[unlikely]] return false;
  const uint32_t head[] = {version, flags, timestamp, static_cast<uint32_t>(objects.size())};
  if (!push_all(out, head)) [[unlikely]] return false;
  for (const SyncObject& object : objects) {
    if (object.version > 0xff) [[unlikely]] {
      out->clear();
      return false;
    }
    const uint32_t words[kSyncObjectDwords] = {kSyncObjectDwords | (object.version << 16), object.hash_index, low(object.context),
                                               high(object.context), low(object.sequence), high(object.sequence), low(object.flags),
                                               high(object.flags)};
    for (const uint32_t word : words) {
      if (!out->push(word)) [[unlikely]] {
        out->clear();
        return false;
      }
    }
  }
  return true;
}

bool build_profile_register(uint32_t version, uint32_t profile_address, uint32_t attributes_address, HfiPayload* out) {
  const uint32_t words[] = {kPlatformLaProfileRegister, version, profile_address, attributes_address};
  return push_all(out, words);
}

bool build_issue_cmd_raw(ArrayView<const uint32_t> pm4, HfiPayload* out) {
  out->clear();
  if (pm4.empty() || pm4.size() > HfiPayload::kMaxDwords) [[unlikely]] return false;
  return push_all(out, pm4);
}

bool build_warmboot_cmd(uint32_t version, WarmbootOp op, uint32_t scratch_address, uint32_t scratch_bytes, HfiPayload* out) {
  const uint32_t words[] = {version, static_cast<uint32_t>(op), scratch_address, scratch_bytes};
  return push_all(out, words);
}

// ------------------------------------------------------------------------------------------------------------------------------ retirement

HwschedParse parse_ts_retire(ArrayView<const uint32_t> message, TsRetire* out) {
  *out = TsRetire{};
  const HwschedParse status = check(message, kHfiTsRetire, 15);
  if (status != HwschedParse::Ok) [[unlikely]] return status;
  out->context = message[1];
  out->timestamp = message[2];
  out->type = message[3];
  out->submitted_to_ring = join(message[4], message[5]);
  out->start_of_pipe = join(message[6], message[7]);
  out->end_of_pipe = join(message[8], message[9]);
  out->retired_on_gmu = join(message[10], message[11]);
  out->active = join(message[12], message[13]);
  out->version = message[14];
  return HwschedParse::Ok;
}

// ------------------------------------------------------------------------------------------------------------------------------ faults

HwschedParse parse_context_bad(ArrayView<const uint32_t> message, bool legacy, ContextBad* out) {
  *out = ContextBad{};
  const uint32_t fixed = legacy ? 5u : 9u;
  const HwschedParse status = check(message, kHfiContextBad, fixed);
  if (status != HwschedParse::Ok) [[unlikely]] return status;
  const ArrayView<const uint32_t> words = message.first(HfiHeader::dwords(message[0]));
  ContextBad bad;
  bad.header = words[0];
  bad.legacy = legacy;
  if (legacy) {
    bad.graphics = ContextFault{words[1], words[2], words[3]};
    bad.error = words[4];
  } else {
    bad.version = words[1];
    bad.graphics = ContextFault{words[2], words[3], words[4]};
    bad.lpac = ContextFault{words[5], words[6], words[7]};
    bad.error = words[8];
  }
  bad.payload = words.subview(fixed, words.size() - fixed);
  const HwschedParse sections = parse_sections(bad.payload, &bad);
  if (sections != HwschedParse::Ok) [[unlikely]] return sections;
  *out = bad;
  return HwschedParse::Ok;
}

bool context_bad_value(const ContextBad& bad, uint16_t type, uint32_t key, uint32_t* value) {
  for (uint32_t s = 0; s < bad.section_count; ++s) {
    const ContextBadSectionView& section = bad.section[s];
    if (section.type != type) continue;
    for (uint32_t i = 0; i < section.pair_count(); ++i) {
      if (section.key(i) != key) continue;
      *value = section.value(i);
      return true;
    }
    return false;
  }
  return false;
}

bool build_context_bad_reply(uint32_t request_header, uint32_t error, HfiPayload* out) {
  const uint32_t words[] = {request_header, error};
  return push_all(out, words);
}

// ------------------------------------------------------------------------------------------------------------------------------ other reports

HwschedParse parse_error_message(ArrayView<const uint32_t> message, GmuErrorReport* out) {
  *out = GmuErrorReport{};
  const HwschedParse status = check(message, kHfiError, 2);
  if (status != HwschedParse::Ok) [[unlikely]] return status;
  const ArrayView<const uint32_t> words = message.first(HfiHeader::dwords(message[0]));
  out->header = words[0];
  out->code = words[1];
  // The text: the bytes of the following dwords in memory order (little-endian), up to a NUL, at most 16 characters.
  for (uint32_t i = 2; i < words.size() && out->text_length < GmuErrorReport::kMaxText; ++i) {
    for (uint32_t b = 0; b < 4 && out->text_length < GmuErrorReport::kMaxText; ++b) {
      const char c = static_cast<char>((words[i] >> (8 * b)) & 0xff);
      if (c == '\0') return HwschedParse::Ok;
      out->text[out->text_length++] = c;
    }
  }
  return HwschedParse::Ok;
}

HwschedParse parse_platform_la(ArrayView<const uint32_t> message, PlatformLaRequest* out) {
  *out = PlatformLaRequest{};
  const HwschedParse status = check(message, kHfiPlatformLa, 2);
  if (status != HwschedParse::Ok) [[unlikely]] return status;
  const uint32_t subtype = message[1];
  if (subtype != kPlatformLaScaleGmu) [[unlikely]] return HwschedParse::BadField;
  if (HfiHeader::dwords(message[0]) < 3) [[unlikely]] return HwschedParse::Truncated;
  out->header = message[0];
  out->subtype = subtype;
  out->gmu_level = message[2];
  return HwschedParse::Ok;
}

HwschedParse parse_header_only(ArrayView<const uint32_t> message, uint32_t id) { return check(message, id, 1); }

// ------------------------------------------------------------------------------------------------------------------------------ GMU DCVS

bool build_dcvs_data_table(const GmuDcvsData& data, HfiPayload* out) {
  out->clear();
  const uint32_t ddr_levels = static_cast<uint32_t>(data.ddr_frequencies.size());
  if (data.gpu_levels < 2 || data.gpu_levels > kMaxGpuLevels || data.bus.size() != data.gpu_levels - 1 || data.default_level >= data.gpu_levels ||
      ddr_levels == 0 || ddr_levels > GmuDcvsData::kMaxDdrLevels) [[unlikely]] {
    return false;
  }
  for (const DcvsBusLevel& level : data.bus) {
    const bool inside = (level.default_index < ddr_levels) & (level.minimum_index < ddr_levels) & (level.maximum_index < ddr_levels);
    const bool ordered = (level.minimum_index <= level.default_index) & (level.default_index <= level.maximum_index);
    if (!inside || !ordered) [[unlikely]] return false;
  }
  const uint32_t head[] = {0, kTableDcvs, 1, 4, data.gpu_levels, data.default_level, data.bus_width, data.ddr_channels,
                           data.gpu_levels, 3, 0, 0, 0};
  for (const uint32_t word : head)
    if (!out->push(word)) [[unlikely]] return false;
  for (const DcvsBusLevel& level : data.bus) {
    if (!out->push(level.default_index) || !out->push(level.minimum_index) || !out->push(level.maximum_index)) [[unlikely]] return false;
  }
  if (!out->push(1) || !out->push(ddr_levels)) [[unlikely]] return false;
  for (const uint32_t frequency : data.ddr_frequencies)
    if (!out->push(frequency)) [[unlikely]] return false;
  return true;
}

bool build_gmu_scaling_table(const GmuDcvsData& data, HfiPayload* out) {
  out->clear();
  const uint32_t count = static_cast<uint32_t>(data.gmu_thresholds.size());
  if (count == 0 || count > GmuDcvsData::kMaxGmuThresholds) [[unlikely]] return false;
  const uint32_t head[] = {0, kTableGmuDcvs, 1, 1, 1, 1, count};
  for (const uint32_t word : head)
    if (!out->push(word)) [[unlikely]] return false;
  for (const uint32_t threshold : data.gmu_thresholds)
    if (!out->push(threshold)) [[unlikely]] return false;
  return true;
}

}  // namespace hardware::adreno_gmu
