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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostCrashDump.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::mali_bifrost {

namespace {

// The GPU control and job control registers that can be read (the write-only ones are left out: a read returns nothing defined).
constexpr uint32_t kGlobalRegisters[] = {
    reg::kGpuId, reg::kL2Features, reg::kCoreFeatures, reg::kTilerFeatures, reg::kMemFeatures, reg::kMmuFeatures, reg::kAsPresent, reg::kJsPresent,
    reg::kGpuIntRawstat, reg::kGpuIntMask, reg::kGpuIntStat, reg::kGpuStatus, reg::kLatestFlushId, reg::kGpuFaultStatus, reg::kGpuFaultAddressLo,
    reg::kGpuFaultAddressHi, reg::kAfbcFeatures, reg::kPwrOverride0, reg::kPwrOverride1, reg::kPerfcntBaseLo, reg::kPerfcntBaseHi, reg::kPerfcntCfg,
    reg::kPrfcntJmEn, reg::kPrfcntShaderEn, reg::kPrfcntTilerEn, reg::kPrfcntMmuL2En, reg::kCycleCountLo, reg::kCycleCountHi, reg::kTimestampLo,
    reg::kTimestampHi, reg::kThreadMaxThreads, reg::kThreadMaxWorkgroupSize, reg::kThreadMaxBarrierSize, reg::kThreadFeatures,
    reg::texture_features(0), reg::texture_features(1), reg::texture_features(2), reg::texture_features(3),
    reg::js_features(0), reg::js_features(1), reg::js_features(2), reg::js_features(3), reg::js_features(4), reg::js_features(5), reg::js_features(6),
    reg::js_features(7), reg::js_features(8), reg::js_features(9), reg::js_features(10), reg::js_features(11), reg::js_features(12),
    reg::js_features(13), reg::js_features(14), reg::js_features(15),
    reg::kShaderPresentLo, reg::kShaderPresentHi, reg::kTilerPresentLo, reg::kTilerPresentHi, reg::kL2PresentLo, reg::kL2PresentHi,
    reg::kShaderReadyLo, reg::kShaderReadyHi, reg::kTilerReadyLo, reg::kTilerReadyHi, reg::kL2ReadyLo, reg::kL2ReadyHi,
    reg::kShaderPwrtransLo, reg::kShaderPwrtransHi, reg::kTilerPwrtransLo, reg::kTilerPwrtransHi, reg::kL2PwrtransLo, reg::kL2PwrtransHi,
    reg::kShaderPwractiveLo, reg::kShaderPwractiveHi, reg::kTilerPwractiveLo, reg::kTilerPwractiveHi, reg::kL2PwractiveLo, reg::kL2PwractiveHi,
    reg::kRevidr, reg::kCoherencyFeatures, reg::kCoherencyEnable, reg::kThreadTlsAlloc,
    reg::kStackPresentLo, reg::kStackPresentHi, reg::kStackReadyLo, reg::kStackReadyHi, reg::kStackPwrtransLo, reg::kStackPwrtransHi,
    reg::kJmConfig, reg::kShaderConfig, reg::kTilerConfig, reg::kL2MmuConfig,
    reg::kJobIntRawstat, reg::kJobIntMask, reg::kJobIntStat, reg::kJobIntJsState, reg::kJobIntThrottle,
    reg::kMmuIntRawstat, reg::kMmuIntMask, reg::kMmuIntStat,
};
constexpr uint32_t kSlotRegisters[] = {
    reg::kJsHeadLo, reg::kJsHeadHi, reg::kJsTailLo, reg::kJsTailHi, reg::kJsAffinityLo, reg::kJsAffinityHi, reg::kJsConfig, reg::kJsXaffinity,
    reg::kJsStatus, reg::kJsFlushId, reg::kJsEvent0, reg::kJsEvent1, reg::kJsEventMask, reg::kJsHeadNextLo, reg::kJsHeadNextHi, reg::kJsTailNextLo,
    reg::kJsAffinityNextLo, reg::kJsAffinityNextHi, reg::kJsConfigNext, reg::kJsXaffinityNext, reg::kJsCommandNext, reg::kJsFlushIdNext,
    reg::kJsEventMaskNext,
};
constexpr uint32_t kSpaceRegisters[] = {
    reg::kAsTranstabLo, reg::kAsTranstabHi, reg::kAsMemattrLo, reg::kAsMemattrHi, reg::kAsLockaddrLo, reg::kAsLockaddrHi, reg::kAsFaultstatus,
    reg::kAsFaultaddressLo, reg::kAsFaultaddressHi, reg::kAsStatus, reg::kAsTranscfgLo, reg::kAsTranscfgHi, reg::kAsFaultextraLo, reg::kAsFaultextraHi,
};

uint64_t pages_of(uint64_t bytes) { return (bytes + crash_dump::kPageBytes - 1) / crash_dump::kPageBytes; }

// Little-endian reads inside a view whose size the caller checked.
uint32_t load32(ConstByteView view, uint64_t offset) {
  ByteReader reader(view.subview(offset, 4));
  return reader.le32();
}
uint64_t load64(ConstByteView view, uint64_t offset) {
  ByteReader reader(view.subview(offset, 8));
  return reader.le64();
}

}  // namespace

bool collect_crash_registers(driver::IRegisterSpace& registers, const Properties& properties, ByteBuffer& out) {
  const uint64_t start = out.view().size();
  auto put = [&](uint32_t offset) { return out.put32(offset) && out.put32(registers.read32(offset)); };
  bool ok = true;
  for (uint32_t offset : kGlobalRegisters) ok = ok && put(offset);
  const uint32_t js_present = properties.raw.js_present;
  for (uint32_t slot = 0; slot < reg::kJobSlotCount; ++slot) {
    if (!((js_present >> slot) & 1)) continue;
    for (uint32_t offset : kSlotRegisters) ok = ok && put(reg::js(slot, offset));
  }
  const uint32_t as_present = properties.raw.as_present;
  for (uint32_t as = 0; as < reg::kAddressSpaceCount; ++as) {
    if (!((as_present >> as) & 1)) continue;
    for (uint32_t offset : kSpaceRegisters) ok = ok && put(reg::as(as, offset));
  }
  if (!ok) [[unlikely]] out.truncate(start);
  return ok;
}

bool build_crash_dump(ConstByteView register_pairs, uint64_t job_chain, uint32_t gpu_id, ArrayView<const CrashSource> sources, uint64_t max_bytes,
                      ByteBuffer& out) {
  out.clear();
  // The header fields are u32: no dump past 4 GiB.
  if (max_bytes > UINT32_MAX) max_bytes = UINT32_MAX;
  // The fixed part: REG, BOMAP and TRAILER headers and the registers.
  uint64_t objects = 3;
  uint64_t total = 3 * uint64_t{crash_dump::kHeaderBytes} + register_pairs.size();
  if (register_pairs.size() % 8 != 0 || total > max_bytes) [[unlikely]] return false;
  // Every buffer that still fits costs a header, its page addresses and its contents.
  uint64_t taken = 0, pages = 0;
  for (const CrashSource& source : sources) {
    const uint64_t page_count = pages_of(source.contents.size());
    if (page_count > UINT32_MAX || pages > UINT32_MAX - page_count) break;
    const uint64_t cost = crash_dump::kHeaderBytes + page_count * 8 + source.contents.size();
    if (cost > max_bytes - total) break;
    total += cost;
    pages += page_count;
    ++objects;
    ++taken;
  }
  if (!out.put_zeros(total)) [[unlikely]] return false;
  ByteView file = out.writable_view();
  const uint64_t payloads = objects * crash_dump::kHeaderBytes;
  uint64_t header = 0, data = payloads;
  auto start_header = [&](uint32_t type, uint64_t size) {
    ByteWriter writer(file.subview(header, crash_dump::kHeaderBytes));
    writer.le32(crash_dump::kMagic);
    writer.le32(type);
    writer.le32(static_cast<uint32_t>(size));
    writer.le32(static_cast<uint32_t>(data));
    const uint64_t at = header;
    header += crash_dump::kHeaderBytes;
    data += size;
    return file.subview(at + crash_dump::kUnionOffset, crash_dump::kUnionBytes);
  };
  // REG.
  {
    const uint64_t at = data;
    ByteView un = start_header(crash_dump::kTypeRegisters, register_pairs.size());
    ByteWriter writer(un);
    writer.le64(job_chain);
    writer.le32(gpu_id);
    writer.le32(crash_dump::kVersionMajor);
    writer.le32(crash_dump::kVersionMinor);
    writer.le32(0);   // (padding before the u64)
    writer.le64(taken);
    (void)file.subview(at, register_pairs.size()).copy_from(register_pairs);
  }
  // BOMAP: the page addresses, buffer after buffer.
  {
    const uint64_t at = data;
    (void)start_header(crash_dump::kTypeBoMap, pages * 8);
    ByteWriter writer(file.subview(at, pages * 8));
    for (uint64_t i = 0; i < taken; ++i) {
      const CrashSource& source = sources[i];
      for (uint64_t page = 0, n = pages_of(source.contents.size()); page < n; ++page) writer.le64(source.bus + page * crash_dump::kPageBytes);
    }
  }
  // One BO per buffer.
  uint64_t first_page = 0;
  for (uint64_t i = 0; i < taken; ++i) {
    const CrashSource& source = sources[i];
    const uint64_t at = data;
    const uint64_t page_count = pages_of(source.contents.size());
    ByteWriter writer(start_header(crash_dump::kTypeBo, source.contents.size()));
    writer.le32(1);   // valid: the contents follow
    writer.le32(0);   // (padding before the u64)
    writer.le64(source.gpu_va);
    writer.le32(static_cast<uint32_t>(first_page));
    writer.le32(static_cast<uint32_t>(page_count));
    (void)file.subview(at, source.contents.size()).copy_from(source.contents);
    first_page += page_count;
  }
  (void)start_header(crash_dump::kTypeTrailer, 0);
  return true;
}

bool CrashDumpReader::next(CrashObject* out) {
  if (finished_ || failed_) return false;
  ConstByteView header;
  if (!dump_.try_subview(position_, crash_dump::kHeaderBytes, &header)) [[unlikely]] {
    failed_ = true;
    return false;
  }
  ByteReader reader(header);
  const uint32_t magic = reader.le32(), type = reader.le32(), size = reader.le32(), offset = reader.le32();
  ConstByteView payload;
  if (magic != crash_dump::kMagic || type > crash_dump::kTypeTrailer || !dump_.try_subview(offset, size, &payload)) [[unlikely]] {
    failed_ = true;
    return false;
  }
  // A payload must lie after the headers; the trailer has none.
  if ((type == crash_dump::kTypeTrailer && size != 0) || (size != 0 && offset < position_ + crash_dump::kHeaderBytes)) [[unlikely]] {
    failed_ = true;
    return false;
  }
  if (type == crash_dump::kTypeRegisters && size % 8 != 0) [[unlikely]] {
    failed_ = true;
    return false;
  }
  out->type = type;
  out->payload = payload;
  out->header_union = header.subview(crash_dump::kUnionOffset, crash_dump::kUnionBytes);
  position_ += crash_dump::kHeaderBytes;
  if (type == crash_dump::kTypeTrailer) finished_ = true;
  return true;
}

bool read_register_header(const CrashObject& object, CrashRegisterHeader* out) {
  if (object.type != crash_dump::kTypeRegisters || object.header_union.size() < 32) [[unlikely]] return false;
  out->job_chain = load64(object.header_union, 0);
  out->gpu_id = load32(object.header_union, 8);
  out->major = load32(object.header_union, 12);
  out->minor = load32(object.header_union, 16);
  out->buffers = load64(object.header_union, 24);
  return true;
}

bool read_buffer_header(const CrashObject& object, CrashBufferHeader* out) {
  if (object.type != crash_dump::kTypeBo || object.header_union.size() < 24) [[unlikely]] return false;
  out->valid = load32(object.header_union, 0);
  out->gpu_va = load64(object.header_union, 8);
  out->first_page = load32(object.header_union, 16);
  out->pages = load32(object.header_union, 20);
  return true;
}

bool crash_register(const CrashObject& object, uint32_t offset, uint32_t* value) {
  if (object.type != crash_dump::kTypeRegisters) [[unlikely]] return false;
  ByteReader reader(object.payload);
  while (reader.remaining() >= 8) {
    const uint32_t at = reader.le32(), v = reader.le32();
    if (at == offset) {
      *value = v;
      return true;
    }
  }
  return false;
}

}  // namespace hardware::mali_bifrost
