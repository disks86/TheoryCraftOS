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

#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaIdentify.hpp"

namespace hardware::vmw_svga {

namespace {
constexpr uint32_t kDefaultWidth = 1280, kDefaultHeight = 800;        // 7.1 step 4
constexpr uint64_t kGmrMemoryWithoutGmr2 = uint64_t{512} << 20;        // 7.1 step 5
constexpr uint32_t kTextureLimitWithoutGb = 8192;                     // 7.1 step 6
}  // namespace

const char* identify_status_name(IdentifyStatus status) {
  switch (status) {
    case IdentifyStatus::Ok: return "ok";
    case IdentifyStatus::SpaceTooSmall: return "register window too small";
    case IdentifyStatus::NoDevice: return "no device answers";
    case IdentifyStatus::Refused: return "device version not supported";
  }
  return "unknown";
}

IdentifyStatus identify(VmwSvgaRegisterFile& registers, IVmwSvgaFifoMemory* fifo, bool dma_usable, VmwSvgaDeviceInfo& out) {
  out = VmwSvgaDeviceInfo();
  out.personality = registers.personality();
  if (!registers.space_fits()) [[unlikely]] return IdentifyStatus::SpaceTooSmall;
  const bool svga3 = out.personality == Personality::Svga3;

  // Step 2: the highest version the unit speaks for the personality, then what the device accepted.
  const uint32_t wanted = svga3 ? reg::kId3 : reg::kId2;
  registers.write(reg::kRegId, wanted);
  out.id = registers.read(reg::kRegId);
  if (out.id == 0xFFFFFFFFu) [[unlikely]] return IdentifyStatus::NoDevice;
  const bool accepted = svga3 ? out.id == reg::kId3 : (out.id == reg::kId2 || out.id == reg::kId3);
  if (!accepted) [[unlikely]] return IdentifyStatus::Refused;

  // Step 3.
  out.capabilities = registers.read(reg::kRegCapabilities);
  out.capabilities2 = out.has(reg::kCapCap2Register) ? registers.read(reg::kRegCap2) : 0;

  // Step 4.
  out.vram_bytes = registers.read(reg::kRegVramSize);
  out.fifo_bytes = svga3 ? 0 : registers.read(reg::kRegMemSize);
  out.max_width = registers.read(reg::kRegMaxWidth);
  out.max_height = registers.read(reg::kRegMaxHeight);
  const uint32_t current_width = registers.read(reg::kRegWidth), current_height = registers.read(reg::kRegHeight);
  out.initial_width = current_width > kDefaultWidth ? current_width : kDefaultWidth;
  out.initial_height = current_height > kDefaultHeight ? current_height : kDefaultHeight;
  if (out.initial_width > out.max_width || out.initial_height > out.max_height) {
    out.initial_width = kDefaultWidth;
    out.initial_height = kDefaultHeight;
  }

  // Step 5.
  if (out.has(reg::kCapGmr) || out.has(reg::kCapGmr2)) {
    out.gmr_max_ids = registers.read(reg::kRegGmrMaxIds);
    out.gmr_max_descriptor_length = out.has(reg::kCapGmr) ? registers.read(reg::kRegGmrMaxDescriptorLength) : 0;
  }
  if (out.has(reg::kCapGmr2)) {
    out.gmr_max_pages = registers.read(reg::kRegGmrsMaxPages);
    const uint32_t memory = registers.read(reg::kRegMemorySize);
    out.gmr_memory_bytes = memory > out.vram_bytes ? uint64_t{memory} - out.vram_bytes : 0;
  } else {
    out.gmr_memory_bytes = kGmrMemoryWithoutGmr2;
  }

  // Step 6 (and step 10: every devcap of a guest-backed device).
  if (out.has(reg::kCapGbobjects)) {
    const uint32_t kib = registers.read(out.has2(reg::kCap2GbMemsize2) ? reg::kRegGbobjectMemSizeKb : reg::kRegSuggestedGbobjectMemSizeKb);
    out.mob_memory_bytes = uint64_t{kib} * 1024;   // (in KiB because the byte count may not fit 32 bits)
    out.max_primary_bytes = registers.read(reg::kRegMaxPrimaryMem);
    out.mob_max_bytes = registers.read(reg::kRegMobMaxSize);
    out.screen_target_max_width = registers.read(reg::kRegScreentargetMaxWidth);
    out.screen_target_max_height = registers.read(reg::kRegScreentargetMaxHeight);
    for (uint32_t index = 0; index < VmwSvgaDevcaps::kCount; ++index) out.devcaps.set(index, registers.read_dev_cap(index));
    out.max_texture_width = out.devcaps.value(reg::kDevcapMaxTextureWidth);
    out.max_texture_height = out.devcaps.value(reg::kDevcapMaxTextureHeight);
  } else {
    out.max_primary_bytes = out.vram_bytes;
    out.max_texture_width = kTextureLimitWithoutGb;
    out.max_texture_height = kTextureLimitWithoutGb;
  }

  // Step 8: the FIFO capability word is published before CONFIG_DONE (Linux relies on it); SVGA3 has no FIFO.
  if (!svga3 && out.has(reg::kCapExtendedFifo) && fifo && fifo->length() > reg::kFifoCapabilities * 4)
    out.fifo_capabilities_early = fifo->load(reg::kFifoCapabilities * 4);
  out.pitch_lock = out.has(reg::kCapDisplayTopology) || out.has(reg::kCapPitchlock) ||
                   (out.has(reg::kCapExtendedFifo) && (out.fifo_capabilities_early & reg::kFifoCapPitchlock) != 0);

  // Step 11.
  out.gmrs_usable = out.has(reg::kCapGmr) || out.has(reg::kCapGmr2);
  out.mobs_usable = out.has(reg::kCapGbobjects) && dma_usable;
  out.command_buffers = out.has(reg::kCapCommandBuffers);

  // Step 12.
  if (out.mobs_usable && out.has(reg::kCapDx) && out.devcaps.value(reg::kDevcapDxcontext) != 0) {
    out.shader_model = ShaderModel::Sm40;
    if (out.has2(reg::kCap2Dx2) && out.devcaps.value(reg::kDevcapSm41) != 0) {
      out.shader_model = ShaderModel::Sm41;
      if (out.has2(reg::kCap2Dx3) && out.devcaps.value(reg::kDevcapSm5) != 0) {
        out.shader_model = ShaderModel::Sm50;
        out.gl43 = out.devcaps.value(reg::kDevcapGl43) != 0;
      }
    }
  }

  // Step 13.
  if (out.mobs_usable) out.backend = DisplayBackend::ScreenTargets;
  else if (out.gmrs_usable && out.has(reg::kCapScreenObject2)) out.backend = DisplayBackend::ScreenObjects;
  else out.backend = DisplayBackend::LegacyUnit;

  // Step 14.3's notion of a command path.
  const bool buffers = out.has(reg::kCapCommandBuffers) || out.has(reg::kCapCmdBuffers2);
  out.has_command_path = svga3 ? (buffers && out.has(reg::kCapGbobjects)) : (out.fifo_bytes != 0 || buffers);
  return IdentifyStatus::Ok;
}

FifoCapsStatus parse_fifo_caps(ArrayView<const uint32_t> words, VmwSvgaDevcaps& out) {
  out.clear();
  uint64_t best = ~uint64_t{0};   // word position of the chosen record
  uint32_t best_type = 0;
  uint64_t at = 0;
  for (;;) {
    uint32_t length = 0, type = 0;
    if (!words.try_get(at, &length)) [[unlikely]] return FifoCapsStatus::Malformed;   // the chain must end with a 0 length inside the words
    if (length == 0) break;
    if (length < 2 || length > words.size() - at) [[unlikely]] return FifoCapsStatus::Malformed;
    type = words[at + 1];
    if (type < reg::kDevcapMax && (best == ~uint64_t{0} || type >= best_type)) {
      best = at;
      best_type = type;
    }
    at += length;
  }
  if (best == ~uint64_t{0}) return FifoCapsStatus::NoRecord;
  const uint32_t length = words[best];
  const uint32_t pairs = (length - 2) / 2;
  for (uint32_t i = 0; i < pairs; ++i) out.set(words[best + 2 + 2 * i], words[best + 3 + 2 * i]);
  return FifoCapsStatus::Ok;
}

bool three_d_available(const VmwSvgaDeviceInfo& info, uint32_t fifo_min, uint32_t hardware_version) {
  if (!info.has(reg::kCap3d) || info.backend == DisplayBackend::LegacyUnit) return false;
  if (info.has(reg::kCapGbobjects)) return info.mobs_usable && info.devcaps.value(reg::kDevcap3d) != 0;
  return info.has(reg::kCapExtendedFifo) && fifo_min > reg::kFifo3dHwversion * 4 && hardware_version != 0 &&
         hardware_version >= reg::kHwversionWs8B1;
}

}  // namespace hardware::vmw_svga
