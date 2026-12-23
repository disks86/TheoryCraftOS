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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpTopology.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"

namespace hardware::intel_xelp {

using intel_mem::MemStatus;

intel_mem::SteerTopology XeLpTopology::steering() const {
  intel_mem::SteerTopology t;
  t.dss_mask = dss_mask;
  t.mirror_fuse3 = mirror_fuse3;
  return t;
}

MemStatus decode_topology(const XeLpIdentity& identity, const XeLpFuseRegisters& raw, XeLpTopology* out) {
  if (out == nullptr || !identity.valid()) [[unlikely]] return MemStatus::BadArgument;
  const uint32_t values[] = {raw.mirror_fuse3, raw.eu_disable, raw.slice_enable, raw.dss_enable, raw.vebox_vdbox};
  for (uint32_t v : values)
    if (v == 0xFFFFFFFFu) [[unlikely]] return MemStatus::Dead;
  const XeLpFeatures features = features_of(identity);
  XeLpTopology t;
  // Slices: one on every Xe-LP part.
  t.slice_mask = static_cast<uint8_t>(raw.slice_enable & 0xFFu);
  if (t.slice_mask != 1) [[unlikely]] return MemStatus::Invalid;
  // Dual-subslices: at most six exist; the GT size bounds how many may be present.
  if ((raw.dss_enable & ~uint32_t{0x3F}) != 0) [[unlikely]] return MemStatus::Invalid;
  t.dss_mask = static_cast<uint8_t>(raw.dss_enable & 0x3Fu);
  if (t.dss_mask == 0 || t.dss_count() > features.max_dss) [[unlikely]] return MemStatus::Invalid;
  // EUs: bit k of EU_DISABLE is EU pair k (EUs 2k and 2k + 1) of every present DSS.
  const uint32_t pairs = ~raw.eu_disable & 0xFFu;
  for (uint32_t k = 0; k < 8; ++k)
    if ((pairs >> k) & 1u) t.eu_mask = static_cast<uint16_t>(t.eu_mask | (3u << (2 * k)));
  t.eus_per_dss = static_cast<uint8_t>(2u * static_cast<uint32_t>(__builtin_popcount(pairs)));
  if (t.eus_per_dss == 0) [[unlikely]] return MemStatus::Invalid;
  // L3 banks: each set bit of ~MIRROR_FUSE3 & 0xf is a pair (used for steering, not for counting).
  t.mirror_fuse3 = raw.mirror_fuse3;
  t.l3_bank_pairs = static_cast<uint8_t>(~raw.mirror_fuse3 & 0xFu);
  // Video boxes: a clear disable bit is a present box, among the boxes the platform can have.
  const intel_mem::MediaEngineMask media = intel_mem::media_engines_from_fuse(mem_device(identity), raw.vebox_vdbox);
  t.video = static_cast<uint8_t>(media.video & features.possible_video);
  t.video_enhance = static_cast<uint8_t>(media.video_enhance & features.possible_video_enhance);
  // SFC: an even decode box always has access; an odd one only when the even box before it is fused off. An enhancement box always.
  for (uint32_t box = 0; box < 8; ++box) {
    if (((t.video >> box) & 1u) == 0) continue;
    const bool even = (box & 1u) == 0;
    const bool partner_off = ((t.video >> (box & ~1u)) & 1u) == 0;
    if (even || partner_off) t.video_sfc = static_cast<uint8_t>(t.video_sfc | (1u << box));
  }
  t.video_enhance_sfc = t.video_enhance;
  *out = t;
  return MemStatus::Ok;
}

MemStatus read_fuses(intel_mem::IntelMemUncore& uncore, XeLpFuseRegisters* out) {
  if (out == nullptr) [[unlikely]] return MemStatus::BadArgument;
  XeLpFuseRegisters raw;
  if (!uncore.read32(reg::kMirrorFuse3, &raw.mirror_fuse3)) [[unlikely]] return MemStatus::NoWake;
  if (!uncore.read32(reg::kEuDisable, &raw.eu_disable)) [[unlikely]] return MemStatus::NoWake;
  if (!uncore.read32(reg::kGtSliceEnable, &raw.slice_enable)) [[unlikely]] return MemStatus::NoWake;
  if (!uncore.read32(reg::kGtGeometryDssEnable, &raw.dss_enable)) [[unlikely]] return MemStatus::NoWake;
  if (!uncore.read32(reg::kGtVeboxVdboxDisable, &raw.vebox_vdbox)) [[unlikely]] return MemStatus::NoWake;
  *out = raw;
  return MemStatus::Ok;
}

MemStatus read_topology(intel_mem::IntelMemUncore& uncore, const XeLpIdentity& identity, XeLpTopology* out) {
  XeLpFuseRegisters raw;
  const MemStatus status = read_fuses(uncore, &raw);
  if (status != MemStatus::Ok) [[unlikely]] return status;
  return decode_topology(identity, raw, out);
}

}  // namespace hardware::intel_xelp
