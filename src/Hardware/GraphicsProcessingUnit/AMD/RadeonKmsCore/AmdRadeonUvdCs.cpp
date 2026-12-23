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

#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonUvdCs.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonRegisters.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::amd_radeon {

namespace {

namespace r = reg::r600d;

constexpr uint64_t align_up(uint64_t value, uint64_t alignment) { return (value + alignment - 1) & ~(alignment - 1); }

// What the decode message sets for the later buffer commands of the same IB.
struct Minimums {
  uint64_t dpb = uvd_cs::kDefaultDpbMinimum;
  uint64_t image = uvd_cs::kDefaultImageMinimum;
};

CsError session_error(AmdRadeonUvdSessions::Result result) {
  switch (result) {
    case AmdRadeonUvdSessions::Result::Ok: return CsError::Ok;
    case AmdRadeonUvdSessions::Result::NotFound: return CsError::NotFound;
    default: return CsError::Invalid;
  }
}

CsError process_message(const UvdCsCheck& check, ConstByteView bytes, AmdRadeonUvdSessions& sessions, Minimums* minimums) {
  uint32_t w[uvd_cs::kMessageWordsRead] = {};
  ByteReader in(bytes);
  for (uint32_t& word : w) word = in.le32();
  if (!in.ok()) [[unlikely]] return CsError::Fault;
  const uint32_t type = w[1], handle = w[2];
  if (handle == 0) [[unlikely]] return CsError::Invalid;
  switch (type) {
    case uvd::kMessageCreate: {
      if (!uvd_stream_supported(*check.chip, w[4])) [[unlikely]] return CsError::Invalid;
      return session_error(sessions.create(handle, check.client, uint64_t{w[7]} * w[8]));
    }
    case uvd::kMessageDecode: {
      const uint32_t stream = w[4], width = w[6], height = w[7], dpb = w[9], pitch = w[28];
      if (!uvd_stream_supported(*check.chip, stream)) [[unlikely]] return CsError::Invalid;
      if (width > pitch) [[unlikely]] return CsError::Invalid;
      uint64_t minimum = 0;
      if (!uvd_dpb_minimum(stream, width, height, &minimum) || dpb < minimum) [[unlikely]] return CsError::Invalid;
      const CsError found = session_error(sessions.find(handle, check.client));
      if (found != CsError::Ok) [[unlikely]] return found;
      minimums->dpb = dpb;
      minimums->image = uvd_image_bytes(width, height);
      return CsError::Ok;
    }
    case uvd::kMessageDestroy: (void)sessions.destroy(handle); return CsError::Ok;
    default: return CsError::Invalid;
  }
}

}  // namespace

bool uvd_stream_supported(const AmdRadeonChip& chip, uint32_t stream_type) {
  switch (stream_type) {
    case uvd_cs::kStreamH264:
    case uvd_cs::kStreamVc1: return true;
    case uvd_cs::kStreamMpeg2:
    case uvd_cs::kStreamMpeg4: return chip.at_least(Family::Palm);
    default: return false;
  }
}

uint64_t uvd_image_bytes(uint32_t width, uint32_t height) {
  const uint64_t pixels = uint64_t{width} * height;
  return align_up(pixels + pixels / 2, 1024);
}

bool uvd_dpb_minimum(uint32_t stream_type, uint32_t width, uint32_t height, uint64_t* out) {
  const uint64_t image = uvd_image_bytes(width, height);
  const uint64_t wmb = width / 16, hmb = align_up(height / 16, 2);
  switch (stream_type) {
    case uvd_cs::kStreamH264: *out = 17 * image + wmb * hmb * 17 * 192 + wmb * hmb * 32; return true;
    case uvd_cs::kStreamVc1: {
      const uint64_t larger = wmb > hmb ? wmb : hmb;
      *out = 3 * image + wmb * hmb * 128 + wmb * 64 + wmb * 128 + align_up(larger * 7 * 16, 64);
      return true;
    }
    case uvd_cs::kStreamMpeg2: *out = 3 * image; return true;
    case uvd_cs::kStreamMpeg4: *out = 3 * image + wmb * hmb * 64 + align_up(wmb * hmb * 32, 64); return true;
    default: return false;
  }
}

// --- Sessions.

AmdRadeonUvdSessions::Result AmdRadeonUvdSessions::create(uint32_t handle, uint64_t client, uint64_t image_bytes) {
  if (handle == 0) [[unlikely]] return Result::NotFound;
  kernel::ScopedMutex guard(lock_);
  Slot* free_slot = nullptr;
  for (uint32_t i = 0; i < slots_; ++i) {
    Slot& slot = table_[i];
    if (slot.handle == handle) [[unlikely]] return Result::InUse;
    if (slot.handle == 0 && free_slot == nullptr) free_slot = &slot;
  }
  if (free_slot == nullptr) [[unlikely]] return Result::Full;
  free_slot->handle = handle;
  free_slot->client = client;
  free_slot->image = image_bytes;
  return Result::Ok;
}

AmdRadeonUvdSessions::Result AmdRadeonUvdSessions::find(uint32_t handle, uint64_t client) const {
  if (handle == 0) [[unlikely]] return Result::NotFound;
  kernel::ScopedMutex guard(lock_);
  for (uint32_t i = 0; i < slots_; ++i) {
    if (table_[i].handle == handle) return table_[i].client == client ? Result::Ok : Result::OtherClient;
  }
  return Result::NotFound;
}

bool AmdRadeonUvdSessions::destroy(uint32_t handle) {
  if (handle == 0) [[unlikely]] return false;
  kernel::ScopedMutex guard(lock_);
  for (uint32_t i = 0; i < slots_; ++i) {
    if (table_[i].handle == handle) {
      table_[i] = Slot{};
      return true;
    }
  }
  return false;
}

uint32_t AmdRadeonUvdSessions::handles_of(uint64_t client, ArrayView<uint32_t> out) const {
  kernel::ScopedMutex guard(lock_);
  uint32_t count = 0;
  for (uint32_t i = 0; i < slots_; ++i) {
    const Slot& slot = table_[i];
    if (slot.handle == 0 || slot.client != client) continue;
    if (count < out.size()) out[count] = slot.handle;
    ++count;
  }
  return count;
}

uint32_t AmdRadeonUvdSessions::count() const {
  kernel::ScopedMutex guard(lock_);
  uint32_t count = 0;
  for (uint32_t i = 0; i < slots_; ++i) count += table_[i].handle != 0;
  return count;
}

uint64_t AmdRadeonUvdSessions::image_bytes(uint32_t handle) const {
  if (handle == 0) [[unlikely]] return 0;
  kernel::ScopedMutex guard(lock_);
  for (uint32_t i = 0; i < slots_; ++i) {
    if (table_[i].handle == handle) return table_[i].image;
  }
  return 0;
}

// --- The checker.

CsError uvd_cs_check(const UvdCsCheck& check, ArrayView<uint32_t> ib, ArrayView<const uint32_t> relocs, IAmdRadeonUvdCsBuffers& buffers,
                     AmdRadeonUvdSessions& sessions) {
  if (check.chip == nullptr || !check.has_relocs) [[unlikely]] return CsError::Invalid;
  if (ib.size() % uvd_cs::kIbWordMultiple != 0) [[unlikely]] return CsError::Invalid;
  const uint64_t reloc_entries = relocs.size() / cs::kRelocWords;
  const ArrayView<const uint32_t> words(ib.data(), ib.size());
  Minimums minimums;
  bool has_message = false;
  bool have_data0 = false, have_data1 = false;
  uint32_t data0_at = 0, data1_at = 0;
  uint32_t index = 0;
  while (index < words.size()) {
    CsPacket packet;
    const CsError parsed = cs_parse_packet(words, index, true, &packet);
    if (parsed != CsError::Ok) [[unlikely]] return parsed;
    if (packet.type == CsPacketType::Filler) {
      index += packet.words;
      continue;
    }
    if (packet.type != CsPacketType::Register || packet.count != 0) [[unlikely]] return CsError::Invalid;
    const uint32_t value_at = index + 1;
    switch (packet.reg) {
      case r::kUvdGpcomVcpuData0: data0_at = value_at, have_data0 = true; break;
      case r::kUvdGpcomVcpuData1: data1_at = value_at, have_data1 = true; break;
      case r::kUvdEngineCntl:
      case r::kUvdNoOp: break;
      case r::kUvdGpcomVcpuCmd: {
        // A command names the buffer of the DATA0/DATA1 pair written since the previous command.
        if (!have_data0 || !have_data1) [[unlikely]] return CsError::Invalid;
        have_data0 = have_data1 = false;
        const uint32_t code = ib[value_at] >> 1;
        const uint32_t offset = ib[data0_at], reloc_word = ib[data1_at];
        if (reloc_word / cs::kRelocWords >= reloc_entries) [[unlikely]] return CsError::Invalid;
        const uint32_t reloc = reloc_word / cs::kRelocWords;
        UvdCsBuffer buffer;
        if (!buffers.uvd_buffer(reloc, &buffer)) [[unlikely]] return CsError::NotFound;
        if (buffer.gpu_address > uvd::kMaxAddress || buffer.bytes > uvd::kMaxAddress - buffer.gpu_address) [[unlikely]] return CsError::Invalid;
        const uint64_t start = buffer.gpu_address + offset, end = buffer.gpu_address + buffer.bytes;
        if (end <= start) [[unlikely]] return CsError::Invalid;   // empty range: the offset is at or past the end
        uint64_t minimum = 0;
        switch (code) {
          case uvd_cs::kCodeMessage: minimum = uvd_cs::kMessageMinimum; break;
          case uvd_cs::kCodeDpb: minimum = minimums.dpb; break;
          case uvd_cs::kCodeTarget: minimum = minimums.image; break;
          case uvd_cs::kCodeFeedback: minimum = uvd_cs::kFeedbackMinimum; break;
          case uvd_cs::kCodeAny: break;
          default: return CsError::Invalid;
        }
        if (end - start < minimum) [[unlikely]] return CsError::Invalid;
        if ((start >> uvd::kSegmentShift) != ((end - 1) >> uvd::kSegmentShift)) [[unlikely]] return CsError::Invalid;
        const bool firmware_segment = code == uvd_cs::kCodeMessage || code == uvd_cs::kCodeFeedback;
        if (firmware_segment && (start >> uvd::kSegmentShift) != (check.firmware_address >> uvd::kSegmentShift)) [[unlikely]] {
          return CsError::Invalid;
        }
        if (code == uvd_cs::kCodeMessage) {
          if (has_message || (offset % uvd_cs::kMessageAlignment) != 0) [[unlikely]] return CsError::Invalid;
          uint8_t message[uvd_cs::kMessageWordsRead * 4];
          if (!buffers.uvd_read(reloc, offset, ByteView(message, sizeof(message)))) [[unlikely]] return CsError::Fault;
          const CsError processed = process_message(check, ConstByteView(message, sizeof(message)), sessions, &minimums);
          if (processed != CsError::Ok) [[unlikely]] return processed;
          has_message = true;
        } else if (!has_message) [[unlikely]] {
          return CsError::Invalid;   // the message comes first
        }
        ib[data0_at] = static_cast<uint32_t>(start);
        ib[data1_at] = static_cast<uint32_t>(start >> 32);
        break;
      }
      default: return CsError::Invalid;
    }
    index += packet.words;
  }
  return has_message ? CsError::Ok : CsError::Invalid;
}

UvdStatus uvd_close_client(AmdRadeonUvd& uvd, AmdRadeonScheduler& scheduler, AmdRadeonIbPool& pool, AmdRadeonUvdSessions& sessions,
                           uint64_t client) {
  uint32_t handles[uvd::kMaxSessions] = {};
  const uint32_t count = sessions.handles_of(client, ArrayView<uint32_t>(handles, uvd::kMaxSessions));
  UvdStatus first = UvdStatus::Ok;
  for (uint32_t i = 0; i < count && i < uvd::kMaxSessions; ++i) {
    const UvdStatus sent = uvd.send_message(scheduler, pool, uvd::kMessageDestroy, handles[i]);
    if (sent != UvdStatus::Ok && first == UvdStatus::Ok) [[unlikely]] first = sent;
    (void)sessions.destroy(handles[i]);
  }
  return first;
}

}  // namespace hardware::amd_radeon
