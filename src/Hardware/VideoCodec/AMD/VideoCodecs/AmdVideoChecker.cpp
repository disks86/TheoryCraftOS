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

#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoChecker.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoMemory.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoPackets.hpp"

namespace hardware::amd_video {

namespace {

// Dword `index` of a little-endian byte view; false when it lies (partly) outside.
[[nodiscard]] bool dword_at_byte(ConstByteView bytes, uint64_t at, uint32_t* out);
[[nodiscard]] bool dword_at(ConstByteView bytes, uint64_t index, uint32_t* out) {
  if (index >= (bytes.size() >> 2)) [[unlikely]] return false;
  return dword_at_byte(bytes, index * 4, out);
}

// The little-endian dword at byte `at`, wherever it is aligned; false when it lies (partly) outside.
[[nodiscard]] bool dword_at_byte(ConstByteView bytes, uint64_t at, uint32_t* out) {
  if (at > bytes.size() || bytes.size() - at < 4) [[unlikely]] return false;
  *out = uint32_t{bytes[at]} | uint32_t{bytes[at + 1]} << 8 | uint32_t{bytes[at + 2]} << 16 | uint32_t{bytes[at + 3]} << 24;
  return true;
}

constexpr uint64_t kNoBuffer = 0xFFFFFFFFu;   // the minimum of a buffer no decode message has sized yet: never satisfied

constexpr uint64_t align(uint64_t value, uint64_t a) { return (value + a - 1) / a * a; }

}  // namespace

const char* check_status_name(CheckStatus status) {
  switch (status) {
    case CheckStatus::Ok: return "ok";
    case CheckStatus::BadLength: return "bad length";
    case CheckStatus::BadPacket: return "bad packet";
    case CheckStatus::BadRegister: return "bad register";
    case CheckStatus::BadCommand: return "bad command";
    case CheckStatus::Unmapped: return "unmapped buffer";
    case CheckStatus::TooSmall: return "buffer too small";
    case CheckStatus::Segment: return "buffer outside its address window";
    case CheckStatus::MessageFirst: return "buffer before the message";
    case CheckStatus::NoMessage: return "no message";
    case CheckStatus::BadMessage: return "bad message";
    case CheckStatus::BadDimensions: return "bad dimensions";
    case CheckStatus::BadCodec: return "codec not handled";
    case CheckStatus::BadDpb: return "DPB too small";
    case CheckStatus::BadHandle: return "bad handle";
    case CheckStatus::HandleInUse: return "handle in use";
    case CheckStatus::NoFreeHandle: return "no free handle";
    case CheckStatus::NoSession: return "no session";
    case CheckStatus::NotCreated: return "session not created";
    case CheckStatus::BadImageSize: return "bad image size";
    case CheckStatus::Harvested: return "instance 0 harvested";
    case CheckStatus::ExtraMessage: return "second message";
    case CheckStatus::AfterDestroy: return "packet after destroy";
  }
  return "?";
}

// ------------------------------------------------------------------------------------------------------------------------------------
// UVD sessions

void UvdSessionTable::release_owner(uint64_t owner) {
  kernel::ScopedMutex lock(mutex_);
  for (uint32_t i = 0; i < max_; ++i) {
    if (handle_[i] != 0 && owner_[i] == owner) handle_[i] = 0, owner_[i] = 0;
  }
}

uint32_t UvdSessionTable::live() const {
  kernel::ScopedMutex lock(mutex_);
  uint32_t count = 0;
  for (uint32_t i = 0; i < max_; ++i) count += handle_[i] != 0;
  return count;
}

CheckStatus UvdSessionTable::create(uint32_t handle, uint64_t owner) {
  // As the reference driver: slots are scanned in order; a slot holding the handle already is an error even after a free one.
  for (uint32_t i = 0; i < max_; ++i) {
    if (handle_[i] == handle) [[unlikely]] return CheckStatus::HandleInUse;
    if (handle_[i] == 0) {
      handle_[i] = handle, owner_[i] = owner;
      return CheckStatus::Ok;
    }
  }
  return CheckStatus::NoFreeHandle;
}

CheckStatus UvdSessionTable::lookup(uint32_t handle, uint64_t owner) const {
  for (uint32_t i = 0; i < max_; ++i) {
    if (handle_[i] == handle) return owner_[i] == owner ? CheckStatus::Ok : CheckStatus::BadHandle;
  }
  return CheckStatus::BadHandle;
}

void UvdSessionTable::destroy(uint32_t handle) {
  for (uint32_t i = 0; i < max_; ++i) {
    if (handle_[i] == handle) handle_[i] = 0, owner_[i] = 0;
  }
}

bool uvd_check_config(UvdModel model, uint64_t vcpu_buffer, bool context_buffer, UvdCheckConfig* out) {
  if (model != UvdModel::Uvd31 && model != UvdModel::Uvd42 && model != UvdModel::Uvd50 && model != UvdModel::Uvd60) [[unlikely]] {
    return false;
  }
  // The 10.4 table: CMD byte 0xEF0C, DATA0 0xEF10, DATA1 0xEF14, ENGINE_CNTL 0xEF18 (dwords 0x3BC3 to 0x3BC6); NO_OP 0x3BFF.
  UvdCheckConfig c;
  c.cmd = 0xEF0C >> 2, c.data0 = 0xEF10 >> 2, c.data1 = 0xEF14 >> 2, c.engine_cntl = 0xEF18 >> 2, c.no_op = 0x3BFF;
  c.segment_rule = model == UvdModel::Uvd31 || model == UvdModel::Uvd42;
  c.vcpu_buffer = vcpu_buffer;
  c.context_buffer = context_buffer;
  *out = c;
  return true;
}

namespace {

// Minimum sizes per command slot: [0] message, [1] DPB, [2] target, [3] feedback, [4] context (0x206), [5] IT scaling (0x204).
struct UvdSizes {
  uint64_t min[6] = {kUvdMessageMinBytes, kNoBuffer, kNoBuffer, kUvdFeedbackMinBytes, kNoBuffer, kUvdItScalingMinBytes};
};

// The decode message's buffer minimums (10.4).
CheckStatus uvd_decode_sizes(ConstByteView msg, bool context_buffer, UvdSizes* sizes) {
  uint32_t stream = 0, width = 0, height = 0, dpb = 0, pitch = 0, m59 = 0, m61 = 0;
  if (!dword_at(msg, 4, &stream) || !dword_at(msg, 6, &width) || !dword_at(msg, 7, &height) || !dword_at(msg, 9, &dpb) ||
      !dword_at(msg, 28, &pitch) || !dword_at(msg, 59, &m59) || !dword_at(msg, 61, &m61)) [[unlikely]] {
    return CheckStatus::BadMessage;
  }
  if (width < 16 || height < 16 || width > 4096 || height > 4096) [[unlikely]] return CheckStatus::BadDimensions;
  const uint64_t wmb = width / 16, hmb = align(height / 16, 2);
  uint64_t image = uint64_t{width} * height;
  image = align(image + image / 2, 1024);
  uint64_t min_dpb = 0, min_ctx = kNoBuffer;
  switch (stream) {
    case 0:     // H.264
    case 7: {   // H.264 perf
      const uint64_t refs = ((m61 >> 16) & 0xFF) + 1;
      if (refs > 17) [[unlikely]] return CheckStatus::BadDpb;
      min_dpb = image * refs;
      if (stream == 7 && context_buffer) {
        min_ctx = wmb * hmb * refs * 192;
      } else {
        min_dpb += wmb * hmb * refs * 192 + wmb * hmb * 32;
      }
      break;
    }
    case 1: {   // VC-1
      const uint64_t larger = wmb > hmb ? wmb : hmb;
      min_dpb = image * 3 + wmb * hmb * 128 + wmb * 64 + wmb * 128 + align(larger * 7 * 16, 64);
      break;
    }
    case 3: min_dpb = image * 3; break;                                                       // MPEG-2
    case 4: min_dpb = image * 3 + wmb * hmb * 64 + align(wmb * hmb * 32, 64); break;          // MPEG-4
    case 8: min_dpb = 0; break;                                                               // MJPEG
    case 16: {  // HEVC
      image = align(align(width, 16) * align(height, 16) * 3 / 2, 256);
      const uint64_t refs = (m59 & 0xFF) + 2;
      if (refs > 17) [[unlikely]] return CheckStatus::BadDpb;
      min_dpb = image * refs;
      min_ctx = (uint64_t{width} + 255) / 16 * ((uint64_t{height} + 255) / 16) * 16 * refs + 52 * 1024;
      break;
    }
    default: return CheckStatus::BadCodec;
  }
  if (width > pitch || pitch > 4096) [[unlikely]] return CheckStatus::BadDimensions;
  if (dpb < min_dpb) [[unlikely]] return CheckStatus::BadDpb;
  sizes->min[1] = dpb;
  sizes->min[2] = uint64_t{pitch} * height * 3 / 2;
  sizes->min[4] = min_ctx;
  return CheckStatus::Ok;
}

}  // namespace

CheckStatus uvd_check_ib(ArrayView<uint32_t> ib, const UvdCheckConfig& config, IIbResolver& resolver, UvdSessionTable& sessions,
                         uint64_t owner) {
  if (ib.size() % 16 != 0) [[unlikely]] return CheckStatus::BadLength;
  kernel::ScopedMutex lock(sessions.mutex_);
  UvdSizes sizes;
  bool has_message = false, have_data0 = false, have_data1 = false;
  uint64_t data0 = 0, data1 = 0;

  // One GPCOM command: relocate the buffer named by DATA0/DATA1, check its size and segment, and read the message.
  auto command = [&](uint32_t value) -> CheckStatus {
    if (!have_data0 || !have_data1) [[unlikely]] return CheckStatus::BadCommand;
    const uint32_t cmd = value >> 1;
    uint64_t minimum = 0;
    if (cmd < 4) minimum = sizes.min[cmd];
    else if (cmd == 0x204) minimum = sizes.min[5];
    else if (cmd == 0x206) minimum = sizes.min[4];
    else if (cmd != 0x100) [[unlikely]] return CheckStatus::BadCommand;
    const uint64_t address = uint64_t{ib[data0]} | uint64_t{ib[data1]} << 32;
    IbBuffer buffer;
    if (!resolver.resolve(address, &buffer) || buffer.bytes == 0) [[unlikely]] return CheckStatus::Unmapped;
    if (buffer.bytes < minimum) [[unlikely]] return CheckStatus::TooSmall;
    ib[data0] = static_cast<uint32_t>(buffer.device_address);
    ib[data1] = static_cast<uint32_t>(buffer.device_address >> 32);
    if (config.segment_rule) {
      if (!uvd_segment_ok(buffer.device_address, buffer.bytes)) [[unlikely]] return CheckStatus::Segment;
      if ((cmd == 0 || cmd == 3) && !uvd_same_segment(config.vcpu_buffer, buffer.device_address, buffer.bytes)) [[unlikely]] {
        return CheckStatus::Segment;
      }
    }
    if (cmd != 0) return has_message ? CheckStatus::Ok : CheckStatus::MessageFirst;
    has_message = true;
    if ((address & 0x3F) != 0) [[unlikely]] return CheckStatus::BadMessage;
    uint32_t type = 0, handle = 0;
    if (!dword_at(buffer.cpu, 1, &type) || !dword_at(buffer.cpu, 2, &handle)) [[unlikely]] return CheckStatus::BadMessage;
    if (handle == 0) [[unlikely]] return CheckStatus::BadHandle;
    switch (type) {
      case 0: return sessions.create(handle, owner);
      case 1: {
        const CheckStatus status = uvd_decode_sizes(buffer.cpu, config.context_buffer, &sizes);
        if (status != CheckStatus::Ok) [[unlikely]] return status;
        return sessions.lookup(handle, owner);
      }
      case 2: sessions.destroy(handle); return CheckStatus::Ok;
      default: return CheckStatus::BadMessage;
    }
  };

  for (uint64_t idx = 0; idx < ib.size();) {
    const uint32_t header = ib[idx];
    const uint32_t type = header >> 30;
    if (type == 2) {
      ++idx;
      continue;
    }
    if (type != 0) [[unlikely]] return CheckStatus::BadPacket;
    const uint32_t reg = header & 0xFFFF, count = ((header >> 16) & 0x3FFF) + 1;
    ++idx;
    for (uint32_t i = 0; i < count; ++i, ++idx) {
      if (idx >= ib.size()) [[unlikely]] return CheckStatus::BadLength;
      const uint32_t r = reg + i;
      if (r == config.data0) {
        data0 = idx, have_data0 = true;
      } else if (r == config.data1) {
        data1 = idx, have_data1 = true;
      } else if (r == config.cmd) {
        const CheckStatus status = command(ib[idx]);
        if (status != CheckStatus::Ok) [[unlikely]] return status;
      } else if (r != config.engine_cntl && r != config.no_op) [[unlikely]] {
        return CheckStatus::BadRegister;
      }
    }
  }
  return has_message ? CheckStatus::Ok : CheckStatus::NoMessage;
}

// ------------------------------------------------------------------------------------------------------------------------------------
// radeon UVD (VideoCodecs.Legacy.md 2.2)

namespace {

constexpr uint64_t kRadeonUvdMessageMin = 2048, kRadeonUvdFeedbackMin = 2048, kRadeonUvdDpbMin = 32ull << 20,
                   kRadeonUvdTargetMin = 2048ull * 1152 * 3;

// Relocates the (offset, index x 4) pair at ib[lo], ib[hi] to its absolute address and returns the buffer from there.
[[nodiscard]] CheckStatus radeon_relocate(ArrayView<uint32_t> ib, uint64_t lo, uint64_t hi, IRelocResolver& relocs, IbBuffer* out) {
  const uint32_t index_x4 = ib[hi];
  // radeon divides by 4; a value that is not a multiple of 4 names no relocation entry, so it is refused here.
  if ((index_x4 & 3) != 0) [[unlikely]] return CheckStatus::Unmapped;
  if (!relocs.resolve(index_x4 >> 2, ib[lo], out)) [[unlikely]] return CheckStatus::Unmapped;
  if (out->bytes == 0) [[unlikely]] return CheckStatus::TooSmall;   // the offset lies at or past the buffer's end
  ib[lo] = static_cast<uint32_t>(out->device_address);
  ib[hi] = static_cast<uint32_t>(out->device_address >> 32);
  return CheckStatus::Ok;
}

// The decode message's minimums under radeon: H.264 always 17 references; width and height bounded only against wrap.
CheckStatus radeon_uvd_decode_sizes(ConstByteView msg, uint64_t* min_dpb_out, uint64_t* min_target_out) {
  uint32_t stream = 0, width = 0, height = 0, dpb = 0, pitch = 0;
  if (!dword_at(msg, 4, &stream) || !dword_at(msg, 6, &width) || !dword_at(msg, 7, &height) || !dword_at(msg, 9, &dpb) ||
      !dword_at(msg, 28, &pitch)) [[unlikely]] {
    return CheckStatus::BadMessage;
  }
  if (width > kMaxRadeonSide || height > kMaxRadeonSide) [[unlikely]] return CheckStatus::BadDimensions;
  if (pitch < width) [[unlikely]] return CheckStatus::BadDimensions;
  const uint64_t wmb = width / 16, hmb = align(height / 16, 2);
  uint64_t image = uint64_t{width} * height;
  image = align(image * 3 / 2, 1024);
  uint64_t min_dpb = 0;
  switch (stream) {
    case 0: min_dpb = image * 17 + wmb * hmb * 17 * 192 + wmb * hmb * 32; break;   // H.264
    case 1: {                                                                      // VC-1
      const uint64_t larger = wmb > hmb ? wmb : hmb;
      min_dpb = image * 3 + wmb * hmb * 128 + wmb * 64 + wmb * 128 + align(larger * 7 * 16, 64);
      break;
    }
    case 3: min_dpb = image * 3; break;                                                // MPEG-2
    case 4: min_dpb = image * 3 + wmb * hmb * 64 + align(wmb * hmb * 32, 64); break;   // MPEG-4 part 2
    default: return CheckStatus::BadCodec;
  }
  if (dpb < min_dpb) [[unlikely]] return CheckStatus::BadDpb;
  *min_dpb_out = dpb;
  *min_target_out = image;
  return CheckStatus::Ok;
}

[[nodiscard]] bool radeon_uvd_codec_ok(ConstByteView msg, bool mpeg_allowed) {
  uint32_t stream = 0;
  if (!dword_at(msg, 4, &stream)) [[unlikely]] return false;
  return stream == 0 || stream == 1 || (mpeg_allowed && (stream == 3 || stream == 4));
}

}  // namespace

CheckStatus radeon_uvd_check_ib(ArrayView<uint32_t> ib, const RadeonUvdConfig& config, IRelocResolver& relocs, UvdSessionTable& sessions,
                                uint64_t owner) {
  if (ib.size() % 16 != 0) [[unlikely]] return CheckStatus::BadLength;
  constexpr uint32_t kCmd = 0xEF0C >> 2, kData0 = 0xEF10 >> 2, kData1 = 0xEF14 >> 2, kEngineCntl = 0xEF18 >> 2, kNoOp = 0xEFFC >> 2;
  kernel::ScopedMutex lock(sessions.mutex_);
  uint64_t minimum[4] = {kRadeonUvdMessageMin, kRadeonUvdDpbMin, kRadeonUvdTargetMin, kRadeonUvdFeedbackMin};
  bool has_message = false, have_data0 = false, have_data1 = false;
  uint64_t data0 = 0, data1 = 0;

  auto command = [&](uint32_t value) -> CheckStatus {
    if (!have_data0 || !have_data1) [[unlikely]] return CheckStatus::BadCommand;
    const uint32_t cmd = value >> 1;
    if (cmd >= 4 && cmd != 0x100) [[unlikely]] return CheckStatus::BadCommand;
    const uint32_t offset = ib[data0];
    IbBuffer buffer;
    const CheckStatus relocated = radeon_relocate(ib, data0, data1, relocs, &buffer);
    if (relocated != CheckStatus::Ok) [[unlikely]] return relocated;
    if (cmd < 4 && buffer.bytes < minimum[cmd]) [[unlikely]] return CheckStatus::TooSmall;
    if (!uvd_segment_ok(buffer.device_address, buffer.bytes)) [[unlikely]] return CheckStatus::Segment;
    if ((cmd == 0 || cmd == 3) && !uvd_same_segment(config.vcpu_buffer, buffer.device_address, buffer.bytes)) [[unlikely]] {
      return CheckStatus::Segment;
    }
    if (cmd != 0) return has_message ? CheckStatus::Ok : CheckStatus::MessageFirst;
    if (has_message) [[unlikely]] return CheckStatus::ExtraMessage;
    has_message = true;
    if ((offset & 0x3F) != 0) [[unlikely]] return CheckStatus::BadMessage;
    uint32_t type = 0, handle = 0;
    if (!dword_at(buffer.cpu, 1, &type) || !dword_at(buffer.cpu, 2, &handle)) [[unlikely]] return CheckStatus::BadMessage;
    if (handle == 0) [[unlikely]] return CheckStatus::BadHandle;
    switch (type) {
      case 0:
        if (!radeon_uvd_codec_ok(buffer.cpu, config.mpeg_allowed)) [[unlikely]] return CheckStatus::BadCodec;
        return sessions.create(handle, owner);
      case 1: {
        if (!radeon_uvd_codec_ok(buffer.cpu, config.mpeg_allowed)) [[unlikely]] return CheckStatus::BadCodec;
        const CheckStatus status = radeon_uvd_decode_sizes(buffer.cpu, &minimum[1], &minimum[2]);
        if (status != CheckStatus::Ok) [[unlikely]] return status;
        return sessions.lookup(handle, owner);
      }
      case 2: sessions.destroy(handle); return CheckStatus::Ok;
      default: return CheckStatus::BadMessage;
    }
  };

  for (uint64_t idx = 0; idx < ib.size();) {
    const uint32_t header = ib[idx];
    const uint32_t type = header >> 30;
    if (type == 2) {
      ++idx;
      continue;
    }
    if (type != 0) [[unlikely]] return CheckStatus::BadPacket;
    const uint32_t reg = header & 0xFFFF, count = ((header >> 16) & 0x3FFF) + 1;
    ++idx;
    for (uint32_t i = 0; i < count; ++i, ++idx) {
      if (idx >= ib.size()) [[unlikely]] return CheckStatus::BadLength;
      const uint32_t r = reg + i;
      if (r == kData0) {
        data0 = idx, have_data0 = true;
      } else if (r == kData1) {
        data1 = idx, have_data1 = true;
      } else if (r == kCmd) {
        const CheckStatus status = command(ib[idx]);
        if (status != CheckStatus::Ok) [[unlikely]] return status;
      } else if (r != kEngineCntl && r != kNoOp) [[unlikely]] {
        return CheckStatus::BadRegister;
      }
    }
  }
  return has_message ? CheckStatus::Ok : CheckStatus::NoMessage;
}

// ------------------------------------------------------------------------------------------------------------------------------------
// VCE

void VceSessionTable::release_owner(uint64_t owner) {
  kernel::ScopedMutex lock(mutex_);
  for (uint32_t i = 0; i < kVceMaxSessions; ++i) {
    if (handle_[i] != 0 && owner_[i] == owner) handle_[i] = 0, owner_[i] = 0, image_bytes_[i] = 0;
  }
}

uint32_t VceSessionTable::live() const {
  kernel::ScopedMutex lock(mutex_);
  uint32_t count = 0;
  for (uint32_t handle : handle_) count += handle != 0;
  return count;
}

namespace vce {
inline constexpr uint32_t kSession = 0x00000001, kTaskInfo = 0x00000002, kCreate = 0x01000001, kDestroy = 0x02000001,
                          kEncode = 0x03000001, kConfigExtension = 0x04000001, kPicControl = 0x04000002, kRateControl = 0x04000005,
                          kMotionEstimation = 0x04000007, kRdo = 0x04000008, kVui = 0x04000009, kContextBuffer = 0x05000001,
                          kAuxBuffer = 0x05000002, kBitstream = 0x05000004, kFeedback = 0x05000005, kClockTable = 0x05000009,
                          kHwConfig = 0x0500000c, kMvBuffer = 0x0500000d;
}  // namespace vce

CheckStatus vce_check_ib(ArrayView<uint32_t> ib, const VceCheckConfig& config, IIbResolver* resolver, VceSessionTable& sessions,
                         uint64_t owner) {
  if (config.physical && resolver == nullptr) [[unlikely]] return CheckStatus::Unmapped;
  // Structure first: every packet has a size >= 8 that is a multiple of 4 and lies inside the IB.
  for (uint64_t idx = 0; idx < ib.size();) {
    const uint32_t len = ib[idx];
    if (len < 8 || (len & 3) != 0) [[unlikely]] return CheckStatus::BadPacket;
    if (len / 4 > ib.size() - idx) [[unlikely]] return CheckStatus::BadLength;
    idx += len / 4;
  }

  kernel::ScopedMutex lock(sessions.mutex_);
  int32_t session = -1;
  uint32_t destroyed = 0, created = 0, allocated = 0;
  uint32_t fb_index = 0, bs_index = 0;

  // Relocates the address at (hi, lo) + size x index to its device address minus size x index, as the engine indexes the ring itself.
  auto relocate = [&](uint64_t lo, uint64_t hi, uint64_t size, uint32_t index) -> CheckStatus {
    if (index == 0xFFFFFFFFu) index = 0;
    const uint64_t skip = size * index;   // both below 2^32: no wrap
    uint64_t address = uint64_t{ib[lo]} | uint64_t{ib[hi]} << 32;
    if (address > UINT64_MAX - skip) [[unlikely]] return CheckStatus::Unmapped;
    address += skip;
    IbBuffer buffer;
    if (!resolver->resolve(address, &buffer)) [[unlikely]] return CheckStatus::Unmapped;
    if (buffer.bytes < size) [[unlikely]] return CheckStatus::TooSmall;
    if (buffer.device_address < skip) [[unlikely]] return CheckStatus::Segment;
    const uint64_t base = buffer.device_address - skip;
    const uint64_t span = skip + (size != 0 ? size : 1);
    if (config.low4g && !vce_low4g_ok(base, span)) [[unlikely]] return CheckStatus::Segment;
    ib[lo] = static_cast<uint32_t>(base);
    ib[hi] = static_cast<uint32_t>(base >> 32);
    return CheckStatus::Ok;
  };
  // Packet dword `at` must lie inside the packet of `len` bytes.
  auto inside = [](uint32_t len, uint32_t at) { return at < len / 4; };

  auto walk = [&]() -> CheckStatus {
    for (uint64_t idx = 0; idx < ib.size();) {
      const uint32_t len = ib[idx], cmd = ib[idx + 1];
      if (cmd != vce::kSession && session < 0) [[unlikely]] return CheckStatus::NoSession;
      const uint32_t bit = session >= 0 ? 1u << session : 0;
      CheckStatus status = CheckStatus::Ok;
      switch (cmd) {
        case vce::kSession: {
          if (!inside(len, 2)) [[unlikely]] return CheckStatus::BadPacket;
          const uint32_t handle = ib[idx + 2];
          if (handle == 0) [[unlikely]] return CheckStatus::BadHandle;
          session = -1;
          for (uint32_t i = 0; i < kVceMaxSessions && session < 0; ++i) {
            if (sessions.handle_[i] != handle) continue;
            if (sessions.owner_[i] != owner) [[unlikely]] return CheckStatus::BadHandle;
            session = static_cast<int32_t>(i);
          }
          for (uint32_t i = 0; i < kVceMaxSessions && session < 0; ++i) {
            if (sessions.handle_[i] != 0) continue;
            sessions.handle_[i] = handle, sessions.owner_[i] = owner, sessions.image_bytes_[i] = 0;
            allocated |= 1u << i;
            session = static_cast<int32_t>(i);
          }
          if (session < 0) [[unlikely]] return CheckStatus::NoFreeHandle;
          break;
        }
        case vce::kCreate: {
          created |= bit;
          if ((destroyed & bit) != 0) {
            destroyed &= ~bit;
            allocated |= bit;
          } else if ((allocated & bit) == 0) [[unlikely]] {
            return CheckStatus::HandleInUse;
          }
          if (!config.physical) break;
          if (!inside(len, 10)) [[unlikely]] return CheckStatus::BadPacket;
          const uint32_t luma = ib[idx + 8], chroma = ib[idx + 9], height_qw = ib[idx + 10];
          if (luma == 0 || chroma == 0 || height_qw == 0 || luma > 4096 || chroma > 4096 || height_qw > 2304 / 8) [[unlikely]] {
            return CheckStatus::BadImageSize;
          }
          sessions.image_bytes_[session] = luma * height_qw * 8 + chroma * height_qw * 4;
          break;
        }
        case vce::kDestroy: destroyed |= bit; break;
        default:
          if (!config.physical) break;   // VM mode: only sessions are tracked
          switch (cmd) {
            case vce::kTaskInfo:
              if (!inside(len, 7)) [[unlikely]] return CheckStatus::BadPacket;
              fb_index = ib[idx + 6], bs_index = ib[idx + 7];
              break;
            case vce::kConfigExtension:
            case vce::kPicControl:
            case vce::kRateControl:
            case vce::kMotionEstimation:
            case vce::kRdo:
            case vce::kVui:
            case vce::kAuxBuffer:
            case vce::kClockTable: break;
            case vce::kHwConfig:
              if (!config.hw_config_allowed) [[unlikely]] return CheckStatus::BadCommand;
              break;
            case vce::kEncode: {
              if (!inside(len, 15)) [[unlikely]] return CheckStatus::BadPacket;
              const uint32_t height = ib[idx + 13], luma = ib[idx + 14], chroma = ib[idx + 15];
              if (luma == 0 || chroma == 0 || height == 0 || luma > 4096 || chroma > 4096 || height > 2304) [[unlikely]] {
                return CheckStatus::BadImageSize;
              }
              status = relocate(idx + 10, idx + 9, uint64_t{luma} * height, 0);
              if (status == CheckStatus::Ok) status = relocate(idx + 12, idx + 11, uint64_t{chroma} * height / 2, 0);
              break;
            }
            case vce::kContextBuffer:
              if (!inside(len, 3)) [[unlikely]] return CheckStatus::BadPacket;
              status = relocate(idx + 3, idx + 2, uint64_t{sessions.image_bytes_[session]} * 2, 0);
              break;
            case vce::kBitstream:
              if (!inside(len, 4)) [[unlikely]] return CheckStatus::BadPacket;
              status = relocate(idx + 3, idx + 2, ib[idx + 4], bs_index);
              break;
            case vce::kFeedback:
              if (!inside(len, 3)) [[unlikely]] return CheckStatus::BadPacket;
              status = relocate(idx + 3, idx + 2, 4096, fb_index);
              break;
            case vce::kMvBuffer:
              if (!inside(len, 8)) [[unlikely]] return CheckStatus::BadPacket;
              status = relocate(idx + 3, idx + 2, sessions.image_bytes_[session], 0);
              if (status == CheckStatus::Ok) status = relocate(idx + 8, idx + 7, sessions.image_bytes_[session] / 12, 0);
              break;
            default: return CheckStatus::BadCommand;
          }
      }
      if (status != CheckStatus::Ok) [[unlikely]] return status;
      idx += len / 4;
    }
    if ((allocated & ~created) != 0) [[unlikely]] return CheckStatus::NotCreated;
    return CheckStatus::Ok;
  };

  const CheckStatus status = walk();
  // Success frees the destroyed sessions; a failure frees what this IB allocated.
  const uint32_t release = status == CheckStatus::Ok ? destroyed : allocated;
  for (uint32_t i = 0; i < kVceMaxSessions; ++i) {
    if ((release & (1u << i)) != 0) sessions.handle_[i] = 0, sessions.owner_[i] = 0, sessions.image_bytes_[i] = 0;
  }
  return status;
}

// ------------------------------------------------------------------------------------------------------------------------------------
// JPEG

namespace {
constexpr uint32_t pj_reg(uint32_t h) { return h & 0x3FFFF; }
constexpr uint32_t pj_res(uint32_t h) { return (h >> 18) & 0x3F; }
constexpr uint32_t pj_cond(uint32_t h) { return (h >> 24) & 0xF; }
constexpr uint32_t pj_type(uint32_t h) { return h >> 28; }
constexpr bool jpeg_reg_valid(uint32_t reg) { return reg >= 0x4000 && reg <= 0x41C2 && !(reg >= 0x4120 && reg <= 0x412A); }
}  // namespace

CheckStatus jpeg_check_ib(ArrayView<const uint32_t> ib) {
  for (uint64_t i = 0; i < ib.size(); i += 2) {
    const uint32_t h = ib[i];
    if (pj_res(h) != 0) [[unlikely]] return CheckStatus::BadPacket;
    switch (pj_type(h)) {
      case pj::kType0:
        if (pj_cond(h) != pj::kCondAlways) [[unlikely]] return CheckStatus::BadPacket;
        if (!jpeg_reg_valid(pj_reg(h))) [[unlikely]] return CheckStatus::BadRegister;
        break;
      case pj::kType3:
        if (pj_cond(h) != pj::kCondReadCompare) [[unlikely]] return CheckStatus::BadPacket;
        if (!jpeg_reg_valid(pj_reg(h))) [[unlikely]] return CheckStatus::BadRegister;
        break;
      case pj::kType6:
        if (h != pj::kNop) [[unlikely]] return CheckStatus::BadPacket;
        break;
      default: return CheckStatus::BadPacket;
    }
  }
  return CheckStatus::Ok;
}

CheckStatus jpeg1_check_ib(ArrayView<const uint32_t> ib) {
  constexpr uint32_t kWriteBarHigh = 0x8238, kWriteBarLow = 0x8239, kReadBarHigh = 0x825a, kReadBarLow = 0x825b, kCtxIndex = 0x8328,
                     kCtxData = 0x8329, kSoftReset = 0x83a0;
  for (uint64_t i = 0; i < ib.size(); i += 2) {
    const uint32_t h = ib[i], reg = pj_reg(h);
    if (pj_res(h) != 0 || pj_cond(h) != pj::kCondAlways) [[unlikely]] return CheckStatus::BadPacket;
    if (reg >= 0x8000 && reg <= 0x803F) continue;   // the JPEG 1.0 block's own registers: any type
    switch (pj_type(h)) {
      case pj::kType0:
        if (reg != kWriteBarHigh && reg != kWriteBarLow && reg != kReadBarHigh && reg != kReadBarLow && reg != kCtxIndex && reg != kCtxData)
            [[unlikely]] {
          return CheckStatus::BadRegister;
        }
        break;
      case 1:
        if (reg != kCtxData) [[unlikely]] return CheckStatus::BadRegister;
        break;
      case pj::kType3:
        if (reg != kSoftReset) [[unlikely]] return CheckStatus::BadRegister;
        break;
      case pj::kType6:
        if (h != pj::kNop) [[unlikely]] return CheckStatus::BadPacket;
        break;
      default: return CheckStatus::BadPacket;
    }
  }
  return CheckStatus::Ok;
}

// ------------------------------------------------------------------------------------------------------------------------------------
// Instance steering

namespace {

inline constexpr uint64_t kGmcHoleMask = 0x0000FFFFFFFFFFFFull;   // user addresses are sign-extended above bit 47
inline constexpr uint32_t kMsgCreate = 0, kMessageIdCreate = 1;

// Reads a decode message (10.9) and says whether its create entries need instance 0.
CheckStatus steering_message(uint64_t address, IIbResolver& resolver, bool* pin) {
  address &= kGmcHoleMask;
  IbBuffer buffer;
  if (!resolver.resolve(address, &buffer)) [[unlikely]] return CheckStatus::Unmapped;
  if ((address & 7) != 0 || buffer.bytes < 16) [[unlikely]] return CheckStatus::BadMessage;
  uint32_t total = 0, count = 0, type = 0;
  if (!dword_at(buffer.cpu, 1, &total) || !dword_at(buffer.cpu, 2, &count) || !dword_at(buffer.cpu, 3, &type)) [[unlikely]] {
    return CheckStatus::BadMessage;
  }
  if (total > buffer.bytes) [[unlikely]] return CheckStatus::BadMessage;
  if (type != kMsgCreate) return CheckStatus::Ok;
  const uint32_t len_dw = total / 4;
  if (len_dw < 6 || count > (len_dw - 6) / 4) [[unlikely]] return CheckStatus::BadMessage;
  for (uint32_t k = 0; k < count; ++k) {
    const uint64_t e = 6 + uint64_t{k} * 4;
    uint32_t id = 0, offset = 0, size = 0;
    if (!dword_at(buffer.cpu, e, &id) || !dword_at(buffer.cpu, e + 1, &offset) || !dword_at(buffer.cpu, e + 2, &size)) [[unlikely]] {
      return CheckStatus::BadMessage;
    }
    if (id != kMessageIdCreate) continue;
    if (size < 4 || uint64_t{offset} + size > buffer.bytes) [[unlikely]] return CheckStatus::BadMessage;
    uint32_t codec = 0;
    if (!dword_at_byte(buffer.cpu, offset, &codec)) [[unlikely]] return CheckStatus::BadMessage;
    if (codec == 0x7 || codec == 0x10 || codec == 0x11) continue;   // H.264 perf, HEVC, VP9: any instance
    *pin = true;
  }
  return CheckStatus::Ok;
}

CheckStatus finish_steering(CheckStatus status, bool pin, bool instance0_harvested, Steering* out) {
  if (status != CheckStatus::Ok) [[unlikely]] return status;
  if (pin && instance0_harvested) [[unlikely]] return CheckStatus::Harvested;
  *out = pin ? Steering::Instance0 : Steering::AnyInstance;
  return CheckStatus::Ok;
}

}  // namespace

CheckStatus vcn3_decode_steering(ArrayView<const uint32_t> ib, IIbResolver& resolver, bool instance0_harvested, Steering* out) {
  constexpr uint32_t kData0 = packet0(0x10), kData1 = packet0(0x11), kCmd = packet0(0x0F);
  uint32_t lo = 0, hi = 0;
  bool pin = false;
  for (uint64_t i = 0; i + 1 < ib.size(); i += 2) {
    const uint32_t reg = ib[i], value = ib[i + 1];
    if (reg == kData0) {
      lo = value;
    } else if (reg == kData1) {
      hi = value;
    } else if (reg == kCmd && value == 0) {
      const CheckStatus status = steering_message(uint64_t{hi} << 32 | lo, resolver, &pin);
      if (status != CheckStatus::Ok) [[unlikely]] return status;
    }
  }
  return finish_steering(CheckStatus::Ok, pin, instance0_harvested, out);
}

CheckStatus vcn4_unified_steering(ArrayView<const uint32_t> ib, IIbResolver& resolver, bool instance0_harvested, Steering* out) {
  constexpr uint32_t kSessionInit = 0x00000003, kAv1 = 2;
  // The packet with `id` from `start` on: [size bytes][id], stopping at a size below 8 or the end of the IB.
  auto find = [&](uint64_t start, uint32_t id, uint32_t* length) -> int64_t {
    for (uint64_t i = start; i + 1 < ib.size();) {
      const uint32_t len = ib[i];
      if (len < 8) break;
      if (ib[i + 1] == id) {
        *length = len;
        return static_cast<int64_t>(i);
      }
      i += len / 4;
    }
    return -1;
  };
  uint64_t idx = 0;
  uint32_t len = 0;
  for (int64_t at; (at = find(idx, kVcnEngineInfo, &len)) >= 0;) {
    idx = static_cast<uint64_t>(at);
    if (idx + 2 >= ib.size()) [[unlikely]] return CheckStatus::BadPacket;
    const uint32_t engine = ib[idx + 2];
    if (engine == static_cast<uint32_t>(UnifiedEngine::Decode)) {
      if (idx + 8 >= ib.size()) [[unlikely]] return CheckStatus::BadPacket;
      if ((ib[idx + 6] & 1) == 0) return finish_steering(CheckStatus::Ok, false, instance0_harvested, out);
      bool pin = false;
      const CheckStatus status = steering_message(uint64_t{ib[idx + 7]} << 32 | ib[idx + 8], resolver, &pin);
      return finish_steering(status, pin, instance0_harvested, out);
    }
    if (engine == static_cast<uint32_t>(UnifiedEngine::Encode)) {
      uint32_t session_len = 0;
      const int64_t s = find(idx, kSessionInit, &session_len);
      if (s >= 0 && static_cast<uint64_t>(s) + 2 < ib.size() && ib[static_cast<uint64_t>(s) + 2] == kAv1) {
        return finish_steering(CheckStatus::Ok, true, instance0_harvested, out);
      }
    }
    idx += len / 4;
  }
  return finish_steering(CheckStatus::Ok, false, instance0_harvested, out);
}

// ------------------------------------------------------------------------------------------------------------------------------------
// radeon VCE (VideoCodecs.Legacy.md 1.9)

CheckStatus radeon_vce_check_ib(ArrayView<uint32_t> ib, IRelocResolver& relocs, VceSessionTable& sessions, uint64_t owner) {
  for (uint64_t idx = 0; idx < ib.size();) {
    const uint32_t len = ib[idx];
    if (len < 8 || (len & 3) != 0) [[unlikely]] return CheckStatus::BadPacket;
    if (len / 4 > ib.size() - idx) [[unlikely]] return CheckStatus::BadLength;
    idx += len / 4;
  }

  kernel::ScopedMutex lock(sessions.mutex_);
  int32_t session = -1;
  uint32_t created = 0, allocated = 0;
  bool destroy = false;

  auto relocate = [&](uint64_t lo, uint64_t hi, uint64_t size) -> CheckStatus {
    IbBuffer buffer;
    const CheckStatus status = radeon_relocate(ib, lo, hi, relocs, &buffer);
    if (status != CheckStatus::Ok) [[unlikely]] return status;
    if (buffer.bytes < size) [[unlikely]] return CheckStatus::TooSmall;
    return CheckStatus::Ok;
  };
  auto inside = [](uint32_t len, uint32_t at) { return at < len / 4; };

  auto walk = [&]() -> CheckStatus {
    for (uint64_t idx = 0; idx < ib.size();) {
      const uint32_t len = ib[idx], cmd = ib[idx + 1];
      if (destroy) [[unlikely]] return CheckStatus::AfterDestroy;
      if (cmd != vce::kSession && session < 0) [[unlikely]] return CheckStatus::NoSession;
      const uint32_t bit = session >= 0 ? 1u << session : 0;
      CheckStatus status = CheckStatus::Ok;
      switch (cmd) {
        case vce::kSession: {
          if (!inside(len, 2)) [[unlikely]] return CheckStatus::BadPacket;
          const uint32_t handle = ib[idx + 2];
          if (handle == 0) [[unlikely]] return CheckStatus::BadHandle;
          session = -1;
          for (uint32_t i = 0; i < kVceMaxSessions && session < 0; ++i) {
            if (sessions.handle_[i] != handle) continue;
            if (sessions.owner_[i] != owner) [[unlikely]] return CheckStatus::BadHandle;
            session = static_cast<int32_t>(i);
          }
          for (uint32_t i = 0; i < kVceMaxSessions && session < 0; ++i) {
            if (sessions.handle_[i] != 0) continue;
            sessions.handle_[i] = handle, sessions.owner_[i] = owner, sessions.image_bytes_[i] = 0;
            allocated |= 1u << i;
            session = static_cast<int32_t>(i);
          }
          if (session < 0) [[unlikely]] return CheckStatus::NoFreeHandle;
          break;
        }
        case vce::kTaskInfo:
        case vce::kConfigExtension:
        case vce::kPicControl:
        case vce::kRateControl:
        case vce::kMotionEstimation:
        case vce::kRdo:
        case vce::kVui: break;
        case vce::kCreate: {
          if ((allocated & bit) == 0) [[unlikely]] return CheckStatus::HandleInUse;
          if (!inside(len, 10)) [[unlikely]] return CheckStatus::BadPacket;
          created |= bit;
          // dword 8 x dword 10 x 8 x 3 / 2; radeon does not bound the factors, the product here is checked against wrap only.
          uint64_t bytes = 0;
          if (__builtin_mul_overflow(uint64_t{ib[idx + 8]} * ib[idx + 10], uint64_t{12}, &bytes)) [[unlikely]] {
            return CheckStatus::BadImageSize;
          }
          sessions.image_bytes_[session] = bytes;
          break;
        }
        case vce::kEncode:
          if (!inside(len, 12)) [[unlikely]] return CheckStatus::BadPacket;
          status = relocate(idx + 10, idx + 9, sessions.image_bytes_[session]);
          if (status == CheckStatus::Ok) status = relocate(idx + 12, idx + 11, sessions.image_bytes_[session] / 3);
          break;
        case vce::kDestroy: destroy = true; break;
        case vce::kContextBuffer: {
          if (!inside(len, 3)) [[unlikely]] return CheckStatus::BadPacket;
          const uint64_t image = sessions.image_bytes_[session];
          status = relocate(idx + 3, idx + 2, image > UINT64_MAX / 2 ? UINT64_MAX : image * 2);
          break;
        }
        case vce::kBitstream:
          if (!inside(len, 4)) [[unlikely]] return CheckStatus::BadPacket;
          status = relocate(idx + 3, idx + 2, ib[idx + 4]);
          break;
        case vce::kFeedback:
          if (!inside(len, 3)) [[unlikely]] return CheckStatus::BadPacket;
          status = relocate(idx + 3, idx + 2, 4096);
          break;
        default: return CheckStatus::BadCommand;
      }
      if (status != CheckStatus::Ok) [[unlikely]] return status;
      idx += len / 4;
    }
    if ((allocated & ~created) != 0) [[unlikely]] return CheckStatus::NotCreated;
    return CheckStatus::Ok;
  };

  const CheckStatus status = walk();
  // Success with a destroy frees the session; a failure frees what this IB allocated.
  const uint32_t release = status == CheckStatus::Ok ? (destroy && session >= 0 ? 1u << session : 0) : allocated;
  for (uint32_t i = 0; i < kVceMaxSessions; ++i) {
    if ((release & (1u << i)) != 0) sessions.handle_[i] = 0, sessions.owner_[i] = 0, sessions.image_bytes_[i] = 0;
  }
  return status;
}

}  // namespace hardware::amd_video
