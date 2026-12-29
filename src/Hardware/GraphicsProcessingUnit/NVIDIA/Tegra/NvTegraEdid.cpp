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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraEdid.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EdidAudio.hpp"

namespace hardware::nv_tegra {

namespace {

constexpr uint8_t kHeader[8] = {0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00};
constexpr uint32_t kDescriptorBytes = 18;
constexpr uint32_t kBaseDescriptors = 54;           // the four 18-byte descriptors of block 0 start here
constexpr uint32_t kExtensionCountByte = 126;
constexpr uint8_t kCtaTag = 0x02;
constexpr uint8_t kDataBlockAudio = 1, kDataBlockVendor = 3;
constexpr uint32_t kOuiHdmi = 0x000C03, kOuiHdmiForum = 0xC45DD8;
constexpr uint8_t kNameDescriptor = 0xFC;

// ELD (HDA 7.3.3.34.1) byte offsets and fields.
constexpr uint32_t kEldVersionByte = 0, kEldBaselineLengthByte = 2, kEldCeaMnlByte = 4, kEldSadConnByte = 5, kEldSpeakerByte = 7;
constexpr uint32_t kEldManufacturerByte = 16, kEldProductByte = 18, kEldNameByte = 20, kEldHeaderBytes = 4;
constexpr uint8_t kEldVersion2 = 2 << 3;
constexpr uint32_t kEldMaxName = 16, kEldMaxSads = 15;
constexpr uint8_t kEldConnDp = 1 << 2;

bool block_checks(ConstByteView block) {
  uint8_t sum = 0;
  for (const uint8_t byte : block) sum = static_cast<uint8_t>(sum + byte);
  return sum == 0;
}

void add_mode(NvTegraSinkInfo* out, const NvTegraMode& mode, bool preferred) {
  for (uint32_t i = 0; i < out->mode_count; ++i) {
    const NvTegraMode& m = out->modes[i].mode;
    const bool same = m.clock_khz == mode.clock_khz && m.hdisplay == mode.hdisplay && m.hsync_start == mode.hsync_start && m.hsync_end == mode.hsync_end &&
                      m.htotal == mode.htotal && m.vdisplay == mode.vdisplay && m.vsync_start == mode.vsync_start && m.vsync_end == mode.vsync_end &&
                      m.vtotal == mode.vtotal && m.hsync_negative == mode.hsync_negative && m.vsync_negative == mode.vsync_negative;
    if (same) return;
  }
  if (out->mode_count >= kSinkMaxModes) return;
  NvTegraSinkMode& slot = out->modes[out->mode_count++];
  slot.mode = mode;
  slot.refresh_millihz = mode_refresh_millihz(mode);
  slot.preferred = preferred;
}

// The detailed timings in [first, end) of a block, 18 bytes apart.
void add_descriptors(ConstByteView block, uint32_t first, uint32_t end, bool first_preferred, NvTegraSinkInfo* out) {
  for (uint32_t offset = first; offset <= end - kDescriptorBytes && offset + kDescriptorBytes <= block.size(); offset += kDescriptorBytes) {
    NvTegraMode mode;
    if (decode_detailed_timing(block.subview(offset, kDescriptorBytes), &mode)) add_mode(out, mode, first_preferred && offset == first);
  }
}

// The CTA data block collection of an extension block: [4, dtd_offset).
void parse_cta_data_blocks(ConstByteView block, uint32_t end, NvTegraSinkInfo* out) {
  uint32_t offset = 4;
  while (offset < end) {
    const uint8_t header = block[offset];
    const uint32_t tag = header >> 5, length = header & 0x1F;
    if (length > end - offset - 1) [[unlikely]] return;   // runs past the collection: the rest is not trusted
    const ConstByteView payload = block.subview(offset + 1, length);
    if (tag == kDataBlockAudio && length >= 3) out->audio = true;
    if (tag == kDataBlockVendor && length >= 3) {
      const uint32_t oui = uint32_t{payload[0]} | uint32_t{payload[1]} << 8 | uint32_t{payload[2]} << 16;
      if (oui == kOuiHdmi) out->hdmi = true;
      if (oui == kOuiHdmiForum && length >= 6) {
        out->max_tmds_khz = uint32_t{payload[4]} * 5000;
        out->scdc = (payload[5] & 0x80) != 0;
      }
    }
    offset += 1 + length;
  }
}

// The monitor name descriptor of block 0 (up to 13 bytes, ended by a line feed).
uint32_t monitor_name(ConstByteView base, uint8_t* name) {
  for (uint32_t offset = kBaseDescriptors; offset + kDescriptorBytes <= kExtensionCountByte; offset += kDescriptorBytes) {
    const ConstByteView d = base.subview(offset, kDescriptorBytes);
    if (d[0] != 0 || d[1] != 0 || d[3] != kNameDescriptor) continue;
    uint32_t length = 0;
    for (uint32_t i = 5; i < kDescriptorBytes && d[i] != 0x0A && length < kEldMaxName; ++i) name[length++] = d[i];
    return length;
  }
  return 0;
}

void build_eld(ConstByteView edid, ConstByteView base, uint8_t cta_revision, bool connector_dp, NvTegraSinkInfo* out) {
  EdidAudio::Info audio;
  EdidAudio::parse(edid, &audio);
  if (!out->audio && audio.sad_count == 0) return;
  out->audio = true;
  uint8_t* eld = out->eld;
  uint8_t name[kEldMaxName] = {};
  const uint32_t name_length = monitor_name(base, name);
  const uint32_t sads = audio.sad_count < kEldMaxSads ? audio.sad_count : kEldMaxSads;
  eld[kEldVersionByte] = kEldVersion2;
  eld[kEldCeaMnlByte] = static_cast<uint8_t>(cta_revision << 5 | name_length);
  eld[kEldSadConnByte] = static_cast<uint8_t>(sads << 4 | (connector_dp ? kEldConnDp : 0));
  eld[kEldSpeakerByte] = audio.speaker_count ? audio.speaker_allocation : 0;
  eld[kEldManufacturerByte] = base[8];
  eld[kEldManufacturerByte + 1] = base[9];
  eld[kEldProductByte] = base[10];
  eld[kEldProductByte + 1] = base[11];
  for (uint32_t i = 0; i < name_length; ++i) eld[kEldNameByte + i] = name[i];
  uint32_t at = kEldNameByte + name_length;
  for (uint32_t s = 0; s < sads; ++s) {
    const Sad& sad = audio.sads[s];
    eld[at++] = static_cast<uint8_t>((sad.format & 0xF) << 3 | (sad.channels & 7));
    eld[at++] = sad.freq & 0x7F;
    eld[at++] = sad.byte2;
  }
  // The baseline block's length in 4-byte words (everything after the 4-byte header).
  const uint32_t words = (at - kEldHeaderBytes + 3) / 4;
  eld[kEldBaselineLengthByte] = static_cast<uint8_t>(words);
  out->eld_size = kEldHeaderBytes + words * 4;
}

}  // namespace

bool decode_detailed_timing(ConstByteView d, NvTegraMode* out) {
  if (d.size() < kDescriptorBytes) [[unlikely]] return false;
  const uint32_t clock_10khz = uint32_t{d[0]} | uint32_t{d[1]} << 8;
  if (clock_10khz == 0) return false;   // a display descriptor
  const uint32_t hactive = d[2] | (d[4] >> 4) << 8, hblank = d[3] | (d[4] & 0xF) << 8;
  const uint32_t vactive = d[5] | (d[7] >> 4) << 8, vblank = d[6] | (d[7] & 0xF) << 8;
  const uint32_t hsync_offset = d[8] | (d[11] >> 6 & 3) << 8, hsync_width = d[9] | (d[11] >> 4 & 3) << 8;
  const uint32_t vsync_offset = (d[10] >> 4) | (d[11] >> 2 & 3) << 4, vsync_width = (d[10] & 0xF) | (d[11] & 3) << 4;
  const uint8_t flags = d[17];
  const bool empty = (hactive == 0) | (vactive == 0) | (hblank == 0) | (vblank == 0) | (hsync_width == 0) | (vsync_width == 0);
  if (empty || (flags & 0x80) != 0) return false;
  if (hsync_offset + hsync_width > hblank || vsync_offset + vsync_width > vblank) [[unlikely]] return false;
  NvTegraMode m;
  m.clock_khz = clock_10khz * 10;
  m.hdisplay = hactive;
  m.hsync_start = hactive + hsync_offset;
  m.hsync_end = m.hsync_start + hsync_width;
  m.htotal = hactive + hblank;
  m.vdisplay = vactive;
  m.vsync_start = vactive + vsync_offset;
  m.vsync_end = m.vsync_start + vsync_width;
  m.vtotal = vactive + vblank;
  // Bits 2 and 1: the vertical and horizontal sync polarity (positive when set), as DRM reads them for every sync type.
  m.vsync_negative = (flags & 0x04) == 0;
  m.hsync_negative = (flags & 0x02) == 0;
  *out = m;
  return true;
}

uint32_t mode_refresh_millihz(const NvTegraMode& mode) {
  const uint64_t pixels = uint64_t{mode.htotal} * mode.vtotal;
  if (pixels == 0) return 0;
  return static_cast<uint32_t>((uint64_t{mode.clock_khz} * 1'000'000 + pixels / 2) / pixels);
}

bool parse_sink(ConstByteView edid, bool connector_dp, NvTegraSinkInfo* out) {
  *out = NvTegraSinkInfo();
  ConstByteView base;
  if (!edid.try_subview(0, kEdidBlockBytes, &base)) [[unlikely]] return false;
  if (!base.first(sizeof(kHeader)).equals(ConstByteView(kHeader)) || !block_checks(base)) [[unlikely]] return false;
  // EDID 1.4 digital input: colour depth in bits 6:4 of byte 20 (1 = 6 bpc, 2 = 8 bpc).
  if ((base[20] & 0x80) != 0 && base[18] == 1 && base[19] >= 4 && (base[20] >> 4 & 7) == 1) out->bpc = 6;
  add_descriptors(base, kBaseDescriptors, kExtensionCountByte, true, out);
  uint8_t cta_revision = 0;
  const uint32_t extensions = base[kExtensionCountByte];
  for (uint32_t e = 1; e <= extensions; ++e) {
    ConstByteView block;
    if (!edid.try_subview(uint64_t{e} * kEdidBlockBytes, kEdidBlockBytes, &block)) break;   // not read
    if (!block_checks(block) || block[0] != kCtaTag) continue;
    if (cta_revision == 0) cta_revision = block[1];
    if (block[1] >= 2 && (block[3] & 0x40) != 0) out->audio = true;
    const uint32_t dtd_offset = block[2];
    if (dtd_offset < 4 || dtd_offset >= kEdidBlockBytes - 1) continue;   // 0: neither timings nor data blocks; above 126: invalid
    if (block[1] >= 3) parse_cta_data_blocks(block, dtd_offset, out);
    add_descriptors(block, dtd_offset, kEdidBlockBytes - 1, false, out);
  }
  if (!out->hdmi && !connector_dp) out->audio = false;   // a DVI sink takes no audio
  if (out->audio) build_eld(edid, base, cta_revision, connector_dp, out);
  return true;
}

NvTegraMode failsafe_mode() {
  NvTegraMode m;
  m.clock_khz = 25175;
  m.hdisplay = 640;
  m.hsync_start = 656;
  m.hsync_end = 752;
  m.htotal = 800;
  m.vdisplay = 480;
  m.vsync_start = 490;
  m.vsync_end = 492;
  m.vtotal = 525;
  m.hsync_negative = true;
  m.vsync_negative = true;
  return m;
}

}  // namespace hardware::nv_tegra
