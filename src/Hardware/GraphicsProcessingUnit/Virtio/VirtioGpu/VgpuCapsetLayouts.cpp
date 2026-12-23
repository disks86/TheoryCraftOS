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

#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuCapsetLayouts.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::virtio_gpu {

namespace {

namespace caps = wire::virgl_caps;
namespace native = wire::native;

constexpr uint32_t kCapsetVirgl = 1, kCapsetVirgl2 = 2, kCapsetVenus = 4, kCapsetDrm = 6;

// Copies min(data, raw) bytes into raw (zero-filled first) and returns their number.
uint32_t take(ByteView raw, ConstByteView data) {
  raw.fill(0);
  const uint64_t count = data.size() < raw.size() ? data.size() : raw.size();
  (void)raw.first(count).copy_from(data.first(count));   // count fits both views
  return static_cast<uint32_t>(count);
}

// A little-endian field of `bytes` bytes at `offset` of a raw copy of which `received` bytes came from the host; 0 when the host did not
// send all of it (outside the structure, or cut off).
uint64_t field(ConstByteView raw, uint32_t received, uint32_t offset, uint32_t bytes) {
  ConstByteView part;
  if (offset > received || bytes > received - offset) return 0;
  if (!raw.try_subview(Slice(offset, bytes), &part)) [[unlikely]] return 0;
  ByteReader in(part);
  return bytes == 8 ? in.le64() : in.le32();
}

// A NUL-terminated string field: up to its first NUL, within the bytes the host sent.
StringView text(ConstByteView raw, uint32_t received, uint32_t offset, uint32_t bytes) {
  ConstByteView part;
  if (offset >= received) return StringView();
  if (bytes > received - offset) bytes = received - offset;
  if (!raw.try_subview(Slice(offset, bytes), &part)) [[unlikely]] return StringView();
  uint64_t length = 0;
  while (length < part.size() && part[length] != 0) ++length;
  // The bytes are the host's: a view of chars over them (same size and alignment as uint8_t).
  return StringView(reinterpret_cast<const char*>(part.data()), length);
}

}  // namespace

// ---------------------------------------------------------------- virgl

VgpuCapsetParse VgpuVirglCaps::parse(uint32_t capset_id, ConstByteView data) {
  capset_id_ = 0;
  received_ = 0;
  if (capset_id != kCapsetVirgl && capset_id != kCapsetVirgl2) [[unlikely]] {
    ByteView(raw_).fill(0);
    return VgpuCapsetParse::WrongCapset;
  }
  if (data.size() < kV1Bytes) [[unlikely]] {
    ByteView(raw_).fill(0);
    return VgpuCapsetParse::Short;
  }
  // Capset 1 fills only the v1 part (VirglCaps companion, "Structures").
  const ConstByteView used = capset_id == kCapsetVirgl ? data.first(kV1Bytes) : data;
  received_ = take(ByteView(raw_), used);
  capset_id_ = capset_id;
  return VgpuCapsetParse::Ok;
}

uint32_t VgpuVirglCaps::u32(uint32_t offset) const {
  return static_cast<uint32_t>(field(ConstByteView(raw_), received_, offset, 4));
}

bool VgpuVirglCaps::format_supported(Mask mask, uint32_t format) const {
  static constexpr uint32_t kOffsets[] = {caps::CapsV1::kSampler,
                                          caps::CapsV1::kRender,
                                          caps::CapsV1::kDepthstencil,
                                          caps::CapsV1::kVertexbuffer,
                                          caps::CapsV2::kSupportedReadbackFormats,
                                          caps::CapsV2::kScanout,
                                          caps::CapsV2::kSupportedMultisampleFormats};
  const uint32_t which = static_cast<uint32_t>(mask);
  if (which >= sizeof(kOffsets) / sizeof(kOffsets[0]) || format >= kFormatsPerMask) [[unlikely]] return false;
  const uint32_t word = u32(kOffsets[which] + (format / 32) * 4);
  return ((word >> (format % 32)) & 1u) != 0;
}

StringView VgpuVirglCaps::renderer() const {
  return text(ConstByteView(raw_), received_, caps::CapsV2::kRenderer, caps::CapsV2::kRendererBytes);
}

uint32_t VgpuVirglCaps::video_caps_count() const {
  const uint32_t declared = u32(caps::CapsV2::kNumVideoCaps);
  const uint32_t limited = declared < kMaxVideoCaps ? declared : kMaxVideoCaps;
  // Only entries the host sent in full.
  if (received_ <= caps::CapsV2::kVideoCaps) return 0;
  const uint32_t sent = (received_ - caps::CapsV2::kVideoCaps) / caps::VideoCaps::kBytes;
  return limited < sent ? limited : sent;
}

Optional<VgpuVirglVideoCaps> VgpuVirglCaps::video_caps(uint32_t index) const {
  if (index >= video_caps_count()) [[unlikely]] return {};
  const uint32_t base = caps::CapsV2::kVideoCaps + index * caps::VideoCaps::kBytes;
  const uint32_t w0 = u32(base + caps::VideoCaps::kProfile);
  const uint32_t w1 = u32(base + caps::VideoCaps::kMaxWidth);
  const uint32_t w2 = u32(base + caps::VideoCaps::kPreferedFormat);
  const uint32_t w3 = u32(base + caps::VideoCaps::kNpotTexture);
  VgpuVirglVideoCaps out;
  out.profile = caps::VideoCaps::kProfileField.get(w0);
  out.entrypoint = caps::VideoCaps::kEntrypointField.get(w0);
  out.max_level = caps::VideoCaps::kMaxLevelField.get(w0);
  out.stacked_frames = caps::VideoCaps::kStackedFramesField.get(w0);
  out.max_width = caps::VideoCaps::kMaxWidthField.get(w1);
  out.max_height = caps::VideoCaps::kMaxHeightField.get(w1);
  out.preferred_format = caps::VideoCaps::kPreferedFormatField.get(w2);
  out.max_macroblocks = caps::VideoCaps::kMaxMacroblocksField.get(w2);
  out.npot_texture = caps::VideoCaps::kNpotTextureField.get(w3) != 0;
  out.supports_progressive = caps::VideoCaps::kSupportsProgressiveField.get(w3) != 0;
  out.supports_interlaced = caps::VideoCaps::kSupportsInterlacedField.get(w3) != 0;
  out.prefers_interlaced = caps::VideoCaps::kPrefersInterlacedField.get(w3) != 0;
  out.max_temporal_layers = caps::VideoCaps::kMaxTemporalLayersField.get(w3);
  return out;
}

// ---------------------------------------------------------------- Venus

VgpuCapsetParse VgpuVenusCapset::parse(uint32_t capset_id, ConstByteView data) {
  received_ = 0;
  ByteView(raw_).fill(0);
  if (capset_id != kCapsetVenus) [[unlikely]] return VgpuCapsetParse::WrongCapset;
  if (data.size() < kMinBytes) [[unlikely]] return VgpuCapsetParse::Short;
  received_ = take(ByteView(raw_), data);
  return VgpuCapsetParse::Ok;
}

uint32_t VgpuVenusCapset::u32(uint32_t offset) const {
  return static_cast<uint32_t>(field(ConstByteView(raw_), received_, offset, 4));
}

bool VgpuVenusCapset::usable(const char** why) const {
  const char* missing = nullptr;
  if (received_ == 0) [[unlikely]]
    missing = "no Venus capset";
  else if (wire_format_version() == 0) [[unlikely]]
    missing = "wire_format_version 0";
  else if (!supports_blob_id_0()) [[unlikely]]
    missing = "no supports_blob_id_0";
  else if (!allow_vk_wait_syncs()) [[unlikely]]
    missing = "no allow_vk_wait_syncs";
  else if (!supports_multiple_timelines()) [[unlikely]]
    missing = "no supports_multiple_timelines";
  if (why) *why = missing;
  return missing == nullptr;
}

bool VgpuVenusCapset::extension_supported(uint32_t number) const {
  const uint32_t first = u32(native::CapsetVenus::kVkExtensionMask1);
  if ((first & 1u) == 0) return true;   // the mask is not provided
  if (number >= kExtensionWords * 32) return false;
  const uint32_t word = u32(native::CapsetVenus::kVkExtensionMask1 + (number / 32) * 4);
  return ((word >> (number % 32)) & 1u) != 0;
}

// ---------------------------------------------------------------- DRM native context

VgpuCapsetParse VgpuDrmCapset::parse(uint32_t capset_id, ConstByteView data) {
  received_ = 0;
  ByteView(raw_).fill(0);
  if (capset_id != kCapsetDrm) [[unlikely]] return VgpuCapsetParse::WrongCapset;
  if (data.size() < kHeadBytes) [[unlikely]] return VgpuCapsetParse::Short;
  received_ = take(ByteView(raw_), data);
  return VgpuCapsetParse::Ok;
}

uint32_t VgpuDrmCapset::u32(uint32_t offset) const {
  return static_cast<uint32_t>(field(ConstByteView(raw_), received_, offset, 4));
}

uint64_t VgpuDrmCapset::u64(uint32_t offset) const { return field(ConstByteView(raw_), received_, offset, 8); }

bool VgpuDrmCapset::driver_part_complete() const {
  uint32_t end = 0;
  switch (context_type()) {
    case native::kDrmContextMsm:
      end = native::CapsetDrm::kUMsm + native::CapsetDrm::kUMsmBytes;
      break;
    case native::kDrmContextAmdgpu:
      end = native::CapsetDrm::kUAmdgpu + native::CapsetDrm::kUAmdgpuBytes;
      break;
    case native::kDrmContextI915:
      end = native::CapsetDrm::kUIntel + native::CapsetDrm::kUIntelBytes;
      break;
    default:
      return false;
  }
  return received_ >= end;
}

bool VgpuDrmCapset::amdgpu_has_vm_always_valid() const {
  return native::CapsetDrm::kUAmdgpuHasVmAlwaysValidField.get(u32(native::CapsetDrm::kUAmdgpuHasVmAlwaysValid)) != 0;
}

StringView VgpuDrmCapset::amdgpu_marketing_name() const {
  return text(ConstByteView(raw_), received_, native::CapsetDrm::kUAmdgpuMarketingName, kMarketingNameBytes);
}

// ---------------------------------------------------------------- fetching

namespace {

// GET_CAPSET of (id, version) into a buffer of the layout's full size, then the layout's parse().
template <class Layout>
VgpuCapsets::Result fetch(VgpuCapsets& capsets, uint32_t id, uint32_t version, uint32_t bytes, allocators::IAllocator& allocator,
                          Layout& out) {
  ByteBuffer data(allocator);
  if (!data.put_zeros(bytes)) [[unlikely]] return VgpuCapsets::Result::OutOfMemory;
  uint32_t copied = 0;
  const VgpuCapsets::Result result = capsets.get(id, version, data.writable_view(), &copied);
  if (result != VgpuCapsets::Result::Ok) [[unlikely]] return result;
  if (out.parse(id, data.view().first(copied)) != VgpuCapsetParse::Ok) [[unlikely]] return VgpuCapsets::Result::DeviceError;
  return VgpuCapsets::Result::Ok;
}

}  // namespace

VgpuCapsets::Result vgpu_read_virgl_caps(VgpuCapsets& capsets, VgpuVirglCaps& out) {
  VgpuCapsetInfo info;
  uint32_t id = 0;
  if (capsets.info(kCapsetVirgl2, &info))
    id = kCapsetVirgl2;
  else if (capsets.info(kCapsetVirgl, &info))
    id = kCapsetVirgl;
  if (id == 0) [[unlikely]] return VgpuCapsets::Result::Unknown;
  const VgpuCapsets::Result r = fetch(capsets, id, info.max_version, VgpuVirglCaps::kV2Bytes, capsets.allocator(), out);
  // Section 16: when reading capset 2 fails, guest virgl falls back to capset 1 (read with the v1 size).
  if (r == VgpuCapsets::Result::Ok || id != kCapsetVirgl2 || !capsets.info(kCapsetVirgl, &info)) return r;
  return fetch(capsets, kCapsetVirgl, info.max_version, VgpuVirglCaps::kV1Bytes, capsets.allocator(), out);
}

VgpuCapsets::Result vgpu_read_venus_capset(VgpuCapsets& capsets, VgpuVenusCapset& out) {
  return fetch(capsets, kCapsetVenus, 0, VgpuVenusCapset::kBytes, capsets.allocator(), out);
}

VgpuCapsets::Result vgpu_read_drm_capset(VgpuCapsets& capsets, VgpuDrmCapset& out) {
  return fetch(capsets, kCapsetDrm, 0, VgpuDrmCapset::kBytes, capsets.allocator(), out);
}

}  // namespace hardware::virtio_gpu
