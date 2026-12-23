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

#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoShared.hpp"

namespace hardware::amd_video {

namespace {

// Field offsets (VideoCodecs.SharedMemory.md). present_flag_0 is at 0 in every generation.
inline constexpr uint32_t kPresentFlag0 = 0x00;
namespace classic {
inline constexpr uint32_t kRbRptr = 0x30, kRbWptr = 0x34, kMultiQueue = 0x39, kSwRing = 0x41, kFwLog = 0x48, kSmuInterface = 0x58;
}
namespace v4 {
inline constexpr uint32_t kSqEnabled = 0x10, kSqMode = 0x11, kFwLog = 0x20, kRbSetup = 0x44, kSmuDpm = 0x78,
                          kDrmKeyWa = 0x7C, kDecouple = 0x89;
inline constexpr uint32_t kRbFlags = kRbSetup, kRbAddrLo = kRbSetup + 4, kRbAddrHi = kRbSetup + 8, kRbSize = kRbSetup + 12;
inline constexpr uint32_t kRbInfo = kRbSetup + 4, kRbInfoStride = 12;
}  // namespace v4
// fw_log member: is_enabled at 0, addr_lo 4, addr_hi 8, size 12.
inline constexpr uint32_t kLogEnabled = 0, kLogAddrLo = 4, kLogAddrHi = 8, kLogSize = 12;
// amdgpu_vcn_fwlog.
inline constexpr uint32_t kLogRptr = 0, kLogWptr = 4, kLogBufferSize = 8, kLogHeaderSize = 12, kLogWrapped = 16;

static_assert(v4::kDecouple + 8 <= 148 && classic::kSmuInterface + 4 <= 92);

// The only place the shared memory is reinterpreted: fields are accessed with their own width at an offset that is a multiple of that
// width inside a view whose start is page aligned (DMA memory), so the pointer is aligned; the view's bounds are checked by operator[]
// on the first byte and by bind() for the whole structure. Relaxed atomics keep each access a single load or store the firmware sees
// whole. All targets are little-endian, as the structure is.
uint8_t load8(ByteView m, uint32_t offset) { return __atomic_load_n(&m[offset], __ATOMIC_RELAXED); }
void store8(ByteView m, uint32_t offset, uint8_t value) { __atomic_store_n(&m[offset], value, __ATOMIC_RELAXED); }
uint32_t* word(ByteView m, uint32_t offset) {
  (void)m[offset + 3];   // bounds check of the last byte
  return reinterpret_cast<uint32_t*>(&m[offset]);
}
uint32_t load32(ByteView m, uint32_t offset) { return __atomic_load_n(word(m, offset), __ATOMIC_RELAXED); }
void store32(ByteView m, uint32_t offset, uint32_t value) { __atomic_store_n(word(m, offset), value, __ATOMIC_RELAXED); }

bool is(IpVersion v, uint8_t major, uint8_t minor, uint8_t revision) { return v.major == major && v.minor == minor && v.revision == revision; }

}  // namespace

FwSharedKind fw_shared_kind(IpVersion vcn) {
  if (vcn.major >= 5) return FwSharedKind::Vcn5;
  if (vcn.major == 4) return FwSharedKind::Vcn4;
  return FwSharedKind::Vcn1To3;
}

uint32_t fw_shared_bytes(FwSharedKind kind) {
  switch (kind) {
    case FwSharedKind::Vcn1To3: return 92;
    case FwSharedKind::Vcn4: return 148;
    case FwSharedKind::Vcn5: return 532;
  }
  return 532;
}

uint32_t fw_shared_log_offset(FwSharedKind kind) { return kind == FwSharedKind::Vcn1To3 ? classic::kFwLog : v4::kFwLog; }

bool FwShared::bind(ByteView memory, FwSharedKind kind, FwShared* out) {
  if (memory.size() < fw_shared_bytes(kind) || (reinterpret_cast<uintptr_t>(memory.data()) & 3) != 0) [[unlikely]] return false;
  out->memory_ = memory;
  out->kind_ = kind;
  return true;
}

uint32_t FwShared::present_flags() const { return load32(memory_, kPresentFlag0); }
void FwShared::set_present_flags(uint32_t bits) const { store32(memory_, kPresentFlag0, load32(memory_, kPresentFlag0) | bits); }
void FwShared::clear_present_flags(uint32_t bits) const { store32(memory_, kPresentFlag0, load32(memory_, kPresentFlag0) & ~bits); }

namespace {
// Offset of a queue's mode byte, or 0 when the structure has no such queue.
uint32_t queue_offset(FwSharedKind kind, SharedQueue queue) {
  if (kind == FwSharedKind::Vcn1To3) {
    switch (queue) {
      case SharedQueue::Decode: return classic::kMultiQueue + 0;
      case SharedQueue::EncodeGeneral: return classic::kMultiQueue + 1;
      case SharedQueue::EncodeLowLatency: return classic::kMultiQueue + 2;
      case SharedQueue::EncodeRealtime: return classic::kMultiQueue + 3;
      case SharedQueue::Unified: return 0;
    }
    return 0;
  }
  return queue == SharedQueue::Unified ? v4::kSqMode : 0;
}
}  // namespace

bool FwShared::queue_mode(SharedQueue queue, uint8_t* out) const {
  const uint32_t offset = queue_offset(kind_, queue);
  if (offset == 0) [[unlikely]] return false;
  *out = load8(memory_, offset);
  return true;
}

bool FwShared::set_queue_mode(SharedQueue queue, uint8_t bits) const {
  const uint32_t offset = queue_offset(kind_, queue);
  if (offset == 0) [[unlikely]] return false;
  store8(memory_, offset, static_cast<uint8_t>(load8(memory_, offset) | bits));
  return true;
}

bool FwShared::clear_queue_mode(SharedQueue queue, uint8_t bits) const {
  const uint32_t offset = queue_offset(kind_, queue);
  if (offset == 0) [[unlikely]] return false;
  store8(memory_, offset, static_cast<uint8_t>(load8(memory_, offset) & ~bits));
  return true;
}

bool FwShared::unified_queue_enabled() const { return kind_ != FwSharedKind::Vcn1To3 && load8(memory_, v4::kSqEnabled) != 0; }

bool FwShared::initialize(const FwSharedInit& init) const {
  const VcnModel model = vcn_model(init.vcn);
  if (model == VcnModel::None || fw_shared_kind(init.vcn) != kind_) [[unlikely]] return false;
  const uint32_t structure = fw_shared_bytes(kind_);
  if (init.log) {
    if (init.log_bytes <= kFwLogHeaderBytes || (init.log_bus & 3) != 0) [[unlikely]] return false;
    // The log area starts at page_align(structure) in the same window.
    if (memory_.size() < 4096 || init.log_bytes > memory_.size() - 4096) [[unlikely]] return false;
  }
  for (uint32_t i = 0; i < structure; ++i) store8(memory_, i, 0);

  using namespace fwshared;
  uint32_t flags = 0;
  switch (model) {
    case VcnModel::Vcn10: break;
    case VcnModel::Vcn20:
    case VcnModel::Vcn25: flags = kMultiQueue; break;
    case VcnModel::Vcn30:
      flags = kSwRing | kMultiQueue | kRb | kSmuVersionInfo;
      store8(memory_, classic::kSwRing, 0);   // the software decode ring is not used
      if (is(init.vcn, 3, 1, 2)) store8(memory_, classic::kSmuInterface, 2);
      else if (is(init.vcn, 3, 1, 1)) store8(memory_, classic::kSmuInterface, 1);
      break;
    case VcnModel::Vcn40:
    case VcnModel::Vcn405:
      flags = kUnifiedQueue | kSmuDpmInterface;
      store8(memory_, v4::kSqEnabled, 1);
      store8(memory_, v4::kSmuDpm, init.apu ? kSmuApu : kSmuDgpu);
      if (model == VcnModel::Vcn405 || is(init.vcn, 4, 0, 2)) {
        flags |= kDrmKeyInject;
        store8(memory_, v4::kDrmKeyWa, kDrmKeyAsdHandshaking);
      }
      if (model == VcnModel::Vcn405 && init.sriov) flags |= kVfRbSetup;
      break;
    case VcnModel::Vcn403:
    case VcnModel::Vcn501:
    case VcnModel::Vcn502:
      flags = kUnifiedQueue;
      store8(memory_, v4::kSqEnabled, 1);
      break;
    case VcnModel::Vcn50:
      flags = kUnifiedQueue | kSmuDpmInterface;
      store8(memory_, v4::kSqEnabled, 1);
      store8(memory_, v4::kSmuDpm, init.apu ? kSmuApu : kSmuDgpu);
      break;
    case VcnModel::None: return false;
  }
  if (init.log) {
    flags |= kFwLogging;
    const uint32_t log = fw_shared_log_offset(kind_);
    store8(memory_, log + kLogEnabled, 1);
    store32(memory_, log + kLogAddrLo, static_cast<uint32_t>(init.log_bus));
    store32(memory_, log + kLogAddrHi, static_cast<uint32_t>(init.log_bus >> 32));
    store32(memory_, log + kLogSize, init.log_bytes);
    if (!fw_log_initialize(memory_.subview(4096, init.log_bytes), init.log_bytes)) [[unlikely]] return false;
  }
  store32(memory_, kPresentFlag0, flags);
  return true;
}

bool FwShared::set_rb_rptr(uint32_t rptr) const {
  if (kind_ != FwSharedKind::Vcn1To3) [[unlikely]] return false;
  store32(memory_, classic::kRbRptr, rptr);
  return true;
}

bool FwShared::set_rb_wptr(uint32_t wptr) const {
  if (kind_ != FwSharedKind::Vcn1To3) [[unlikely]] return false;
  store32(memory_, classic::kRbWptr, wptr);
  return true;
}

bool FwShared::rb_pointers(uint32_t* rptr, uint32_t* wptr) const {
  if (kind_ != FwSharedKind::Vcn1To3) [[unlikely]] return false;
  *rptr = load32(memory_, classic::kRbRptr);
  *wptr = load32(memory_, classic::kRbWptr);
  return true;
}

bool FwShared::set_ring(uint64_t ring_address, uint32_t ring_dwords) const {
  if (kind_ == FwSharedKind::Vcn1To3 || ring_dwords == 0) [[unlikely]] return false;
  store32(memory_, v4::kRbAddrLo, static_cast<uint32_t>(ring_address));
  store32(memory_, v4::kRbAddrHi, static_cast<uint32_t>(ring_address >> 32));
  store32(memory_, v4::kRbSize, ring_dwords);
  store32(memory_, v4::kRbFlags, load32(memory_, v4::kRbFlags) | fwshared::kRbEnabled);
  set_present_flags(fwshared::kVfRbSetup);
  return true;
}

bool FwShared::set_decoupled_ring(uint32_t slot, uint64_t ring_address, uint32_t ring_dwords) const {
  if (kind_ != FwSharedKind::Vcn4 || slot >= fwshared::kMaxRbSetup || ring_dwords == 0) [[unlikely]] return false;
  const uint32_t at = v4::kRbInfo + slot * v4::kRbInfoStride;
  store32(memory_, at + 0, static_cast<uint32_t>(ring_address));
  store32(memory_, at + 4, static_cast<uint32_t>(ring_address >> 32));
  store32(memory_, at + 8, ring_dwords);
  store8(memory_, v4::kDecouple, 1);
  set_present_flags(fwshared::kVfRbDecouple);
  return true;
}

FwShared::LogInfo FwShared::log_info() const {
  const uint32_t log = fw_shared_log_offset(kind_);
  LogInfo info;
  info.enabled = load8(memory_, log + kLogEnabled) != 0;
  info.address = uint64_t{load32(memory_, log + kLogAddrHi)} << 32 | load32(memory_, log + kLogAddrLo);
  info.bytes = load32(memory_, log + kLogSize);
  return info;
}

bool fw_log_initialize(ByteView log, uint32_t bytes) {
  if (bytes <= kFwLogHeaderBytes || log.size() < bytes || (reinterpret_cast<uintptr_t>(log.data()) & 3) != 0) [[unlikely]] return false;
  store32(log, kLogHeaderSize, kFwLogHeaderBytes);
  store32(log, kLogBufferSize, bytes);
  store32(log, kLogRptr, kFwLogHeaderBytes);
  store32(log, kLogWptr, kFwLogHeaderBytes);
  store8(log, kLogWrapped, 0);
  return true;
}

FwLogStatus fw_log_read(ByteView log, ByteView out, uint64_t* copied) {
  *copied = 0;
  if (log.size() < kFwLogHeaderBytes || (reinterpret_cast<uintptr_t>(log.data()) & 3) != 0) [[unlikely]] return FwLogStatus::BadHeader;
  const uint32_t header = load32(log, kLogHeaderSize), end = load32(log, kLogBufferSize);
  uint32_t rptr = load32(log, kLogRptr);
  const uint32_t wptr = load32(log, kLogWptr);
  if (header < kFwLogHeaderBytes || end <= header || end > log.size()) [[unlikely]] return FwLogStatus::BadHeader;
  if (rptr < header || rptr > end || wptr < header || wptr > end) [[unlikely]] return FwLogStatus::BadHeader;
  if (rptr == end) rptr = header;   // the reader stopped exactly at the end last time
  const uint32_t write = wptr == end ? header : wptr;
  if (rptr == write) return FwLogStatus::Empty;
  uint64_t done = 0;
  // At most two runs: rptr to the end (or to wptr), then the start of the text to wptr.
  for (uint32_t run = 0; run < 2 && rptr != write && done < out.size(); ++run) {
    const uint32_t stop = write > rptr ? write : end;
    uint64_t count = stop - rptr;
    if (count > out.size() - done) count = out.size() - done;
    for (uint64_t i = 0; i < count; ++i) out[done + i] = load8(log, static_cast<uint32_t>(rptr + i));
    done += count;
    rptr += static_cast<uint32_t>(count);
    if (rptr == end) rptr = header;
  }
  store32(log, kLogRptr, rptr);
  *copied = done;
  return FwLogStatus::Ok;
}

}  // namespace hardware::amd_video
