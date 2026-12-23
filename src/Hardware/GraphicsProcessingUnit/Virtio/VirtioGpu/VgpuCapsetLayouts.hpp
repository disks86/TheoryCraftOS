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

// The contents of the capability sets a context type needs (docs/Hardware/Virtual/VirtioGpu.md sections 10 and 11, the VirglCaps and
// NativeContext companions): union virgl_caps (capsets VIRGL 1 and VIRGL2 2), virgl_renderer_capset_venus (4) and
// virgl_renderer_capset_drm (6). Offsets come from the generated VgpuVirglCapsTables.hpp / VgpuNativeTables.hpp.
//
// Every parser copies the GET_CAPSET data into a fixed, zero-filled array of the structure's full size and reads fields from there by
// offset, so a field the host did not send in full reads as 0 (the protocols add fields only at the end, 0 meaning "old behaviour": the
// NativeContext rule 4 of section 10), and nothing past the data is ever read. Data shorter than the structure's fixed head is refused;
// bytes beyond the structure are ignored. Capset 1 (VIRGL) fills only the v1 part: anything after it is ignored for capset 1. The host writes
// the capsets in its byte order, which the unit takes to be little-endian like every architecture it is built for (VIRGL is not offered on
// big-endian builds, section 16).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuCapsets.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuNativeTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuVirglCapsTables.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"
#include "Utility/StringView.hpp"

namespace hardware::virtio_gpu {

enum class VgpuCapsetParse : uint8_t {
  Ok,
  WrongCapset,    // the capset ID is not the one this layout belongs to
  Short,          // fewer bytes than the structure's fixed head
};

// One entry of virgl_caps_v2.video_caps.
struct VgpuVirglVideoCaps {
  uint32_t profile = 0, entrypoint = 0, max_level = 0, stacked_frames = 0;
  uint32_t max_width = 0, max_height = 0, preferred_format = 0, max_macroblocks = 0;
  bool npot_texture = false, supports_progressive = false, supports_interlaced = false, prefers_interlaced = false;
  uint32_t max_temporal_layers = 0;
};

// union virgl_caps. Float fields are kept as their IEEE bit patterns (no floating point in the AArch64 kernel).
class VgpuVirglCaps {
 public:
  enum class Mask : uint8_t { Sampler, Render, DepthStencil, VertexBuffer, Readback, Scanout, Multisample };
  static constexpr uint32_t kV1Bytes = wire::virgl_caps::CapsV1::kBytes;
  static constexpr uint32_t kV2Bytes = wire::virgl_caps::CapsV2::kBytes;
  static constexpr uint32_t kMaxVideoCaps = 32;
  static constexpr uint32_t kFormatsPerMask = 512;   // 16 words of bits
  static constexpr uint32_t kRendererBytes = 64;

  // capset_id 1 (VIRGL) or 2 (VIRGL2). Short: fewer than the v1 layout's bytes. On failure the object is left empty (capset_id() 0).
  [[nodiscard]] VgpuCapsetParse parse(uint32_t capset_id, ConstByteView data);

  uint32_t capset_id() const { return capset_id_; }
  // Bytes of the structure the host filled (the rest reads as 0).
  uint32_t received() const { return received_; }
  // The 32-bit field at byte `offset` of the union (0 for an offset outside it or not received).
  uint32_t u32(uint32_t offset) const;

  uint32_t max_version() const { return u32(wire::virgl_caps::CapsV1::kMaxVersion); }
  uint32_t glsl_level() const { return u32(wire::virgl_caps::CapsV1::kGlslLevel); }
  uint32_t max_render_targets() const { return u32(wire::virgl_caps::CapsV1::kMaxRenderTargets); }
  uint32_t max_samples() const { return u32(wire::virgl_caps::CapsV1::kMaxSamples); }
  uint32_t max_viewports() const { return u32(wire::virgl_caps::CapsV1::kMaxViewports); }
  uint32_t max_streamout_buffers() const { return u32(wire::virgl_caps::CapsV1::kMaxStreamoutBuffers); }
  uint32_t bool_set1() const { return u32(wire::virgl_caps::CapsV1::kBset); }
  bool bool_cap(wire::virgl_caps::Field field) const { return field.get(bool_set1()) != 0; }
  // capability_bits (VIRGL_CAP_*) and capability_bits_v2 (VIRGL_CAP_V2_*): 0 for a capset 1 host.
  uint32_t capability_bits() const { return u32(wire::virgl_caps::CapsV2::kCapabilityBits); }
  uint32_t capability_bits_v2() const { return u32(wire::virgl_caps::CapsV2::kCapabilityBitsV2); }
  bool has(uint32_t cap) const { return cap != 0 && (capability_bits() & cap) == cap; }
  bool has_v2(uint32_t cap) const { return cap != 0 && (capability_bits_v2() & cap) == cap; }
  uint32_t max_vertex_attribs() const { return u32(wire::virgl_caps::CapsV2::kMaxVertexAttribs); }
  uint32_t max_texture_2d_size() const { return u32(wire::virgl_caps::CapsV2::kMaxTexture2dSize); }
  uint32_t max_video_memory() const { return u32(wire::virgl_caps::CapsV2::kMaxVideoMemory); }
  uint32_t host_feature_check_version() const { return u32(wire::virgl_caps::CapsV2::kHostFeatureCheckVersion); }
  // A float field's bit pattern (for example CapsV2::kMaxAnisotropy).
  uint32_t float_bits(uint32_t offset) const { return u32(offset); }

  // Whether virgl format `format` is in one of the supported-format bitmasks (bit format % 32 of word format / 32). Masks of v2
  // (Readback, Scanout, Multisample) are empty for a capset 1 host.
  bool format_supported(Mask mask, uint32_t format) const;
  // The renderer string, up to its first NUL within the 64 bytes.
  StringView renderer() const;
  // min(num_video_caps, 32) entries, and only those the host sent in full.
  uint32_t video_caps_count() const;
  Optional<VgpuVirglVideoCaps> video_caps(uint32_t index) const;

 private:
  uint8_t raw_[kV2Bytes] = {};
  uint32_t capset_id_ = 0;
  uint32_t received_ = 0;
};

// virgl_renderer_capset_venus (capset 4, version 0).
class VgpuVenusCapset {
 public:
  static constexpr uint32_t kBytes = wire::native::CapsetVenus::kBytes;
  static constexpr uint32_t kMinBytes = wire::native::CapsetVenus::kVkExtensionMask1;   // up to supports_blob_id_0
  static constexpr uint32_t kExtensionWords = wire::native::CapsetVenus::kVkExtensionMask1Bytes / 4;

  [[nodiscard]] VgpuCapsetParse parse(uint32_t capset_id, ConstByteView data);
  uint32_t received() const { return received_; }
  uint32_t wire_format_version() const { return u32(wire::native::CapsetVenus::kWireFormatVersion); }
  uint32_t vk_xml_version() const { return u32(wire::native::CapsetVenus::kVkXmlVersion); }
  uint32_t vk_ext_command_serialization_spec_version() const {
    return u32(wire::native::CapsetVenus::kVkExtCommandSerializationSpecVersion);
  }
  uint32_t vk_mesa_venus_protocol_spec_version() const { return u32(wire::native::CapsetVenus::kVkMesaVenusProtocolSpecVersion); }
  bool supports_blob_id_0() const { return u32(wire::native::CapsetVenus::kSupportsBlobId0) != 0; }
  bool allow_vk_wait_syncs() const { return u32(wire::native::CapsetVenus::kAllowVkWaitSyncs) != 0; }
  bool supports_multiple_timelines() const { return u32(wire::native::CapsetVenus::kSupportsMultipleTimelines) != 0; }
  bool use_guest_vram() const { return u32(wire::native::CapsetVenus::kUseGuestVram) != 0; }
  // Section 10, Venus step 2: wire_format_version 0 is unsupported, and the guest relies on supports_blob_id_0, allow_vk_wait_syncs and
  // supports_multiple_timelines. *why (optional) names the first missing one.
  bool usable(const char** why = nullptr) const;
  // Vulkan extension number `number`: bit number % 32 of word number / 32 of vk_extension_mask1; when bit 0 of word 0 is clear the mask
  // is not provided and every extension is taken as supported by the protocol. Numbers beyond the mask are unsupported when it is given.
  bool extension_supported(uint32_t number) const;

 private:
  uint32_t u32(uint32_t offset) const;
  uint8_t raw_[kBytes] = {};
  uint32_t received_ = 0;
};

// virgl_renderer_capset_drm (capset 6, version 0).
class VgpuDrmCapset {
 public:
  static constexpr uint32_t kBytes = wire::native::CapsetDrm::kBytes;
  static constexpr uint32_t kHeadBytes = wire::native::CapsetDrm::kU;   // the six header fields
  static constexpr uint32_t kMarketingNameBytes = wire::native::CapsetDrm::kUAmdgpuMarketingNameBytes;

  [[nodiscard]] VgpuCapsetParse parse(uint32_t capset_id, ConstByteView data);
  uint32_t received() const { return received_; }
  uint32_t wire_format_version() const { return u32(wire::native::CapsetDrm::kWireFormatVersion); }
  uint32_t version_major() const { return u32(wire::native::CapsetDrm::kVersionMajor); }
  uint32_t version_minor() const { return u32(wire::native::CapsetDrm::kVersionMinor); }
  uint32_t version_patchlevel() const { return u32(wire::native::CapsetDrm::kVersionPatchlevel); }
  // VIRTGPU_DRM_CONTEXT_* (msm 1, amdgpu 2, i915 3, asahi 4, panfrost 5, panthor 6). A type other than the wanted one is not an error: another
  // driver claims the device (section 10, native contexts step 1).
  uint32_t context_type() const { return u32(wire::native::CapsetDrm::kContextType); }
  // Whether the host sent the whole driver-specific part of context_type() (msm, amdgpu, i915: their union member; other types: the
  // companion has no layout, so only the header is defined and this is false).
  bool driver_part_complete() const;

  // The union's fields by the generated offsets (CapsetDrm::kUMsm*, kUAmdgpu*, kUIntel*): 0 when not received.
  uint32_t u32(uint32_t offset) const;
  uint64_t u64(uint32_t offset) const;
  // amdgpu: has_vm_always_valid (bit 0 of the word after address32_hi), a field of the embedded libdrm amdgpu_gpu_info
  // (AmdgpuGpuInfo::k* offsets), and the marketing name up to its first NUL.
  bool amdgpu_has_vm_always_valid() const;
  uint32_t amdgpu_gpu_info_u32(uint32_t offset) const { return u32(wire::native::CapsetDrm::kUAmdgpuGpuInfo + offset); }
  uint64_t amdgpu_gpu_info_u64(uint32_t offset) const { return u64(wire::native::CapsetDrm::kUAmdgpuGpuInfo + offset); }
  StringView amdgpu_marketing_name() const;

 private:
  uint8_t raw_[kBytes] = {};
  uint32_t received_ = 0;
};

// Fetch (through the GET_CAPSET cache) and parse. virgl: capset 2 (VIRGL2) at its max_version when the device reports it, otherwise capset
// 1 at its max_version (section 11, "Capabilities"); Venus and DRM: version 0 (section 10). DeviceError: data the layout refuses (Short).
[[nodiscard]] VgpuCapsets::Result vgpu_read_virgl_caps(VgpuCapsets& capsets, VgpuVirglCaps& out);
[[nodiscard]] VgpuCapsets::Result vgpu_read_venus_capset(VgpuCapsets& capsets, VgpuVenusCapset& out);
[[nodiscard]] VgpuCapsets::Result vgpu_read_drm_capset(VgpuCapsets& capsets, VgpuDrmCapset& out);

}  // namespace hardware::virtio_gpu
