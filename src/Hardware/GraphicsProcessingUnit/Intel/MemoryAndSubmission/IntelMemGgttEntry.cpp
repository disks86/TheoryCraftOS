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

#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemGgttEntry.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"

namespace hardware::intel_mem {

namespace {

constexpr uint64_t kPageMask = 0xFFF;
constexpr uint32_t kGfxFlushControl = 0x2170;
constexpr uint32_t kPgtblCtl = 0x2020;
constexpr uint32_t kGmchControl = 0x52;
constexpr uint16_t kGmchEnable = 1u << 2;

// Haswell's 4-bit cache control value for a cache level (9.2).
uint32_t haswell_cache(const IntelMemDevice& d, CacheLevel cache) {
  switch (cache) {
    case CacheLevel::Uncached: return 0x0;
    case CacheLevel::Cached: return d.has_edram ? 0x8 : 0x2;
    case CacheLevel::DisplayWriteThrough: return d.has_edram ? 0x7 : 0x0;   // write-through needs the eDRAM; uncached otherwise
  }
  return 0;
}

}  // namespace

uint32_t ggtt_address_bits(GgttFormat format) {
  switch (format) {
    case GgttFormat::I810: case GgttFormat::I830: return 32;
    case GgttFormat::G33: return 36;
    case GgttFormat::SandyBridge: case GgttFormat::IvyBridge: case GgttFormat::Valleyview: return 40;
    case GgttFormat::Haswell: return 39;
    case GgttFormat::Gen8: case GgttFormat::Discrete: return 46;
    case GgttFormat::MeteorLake: return 52;
  }
  return 32;
}

uint32_t ggtt_pat_index(const IntelMemDevice& d, CacheLevel cache) {
  if (d.graphics_version >= 2000) return cache == CacheLevel::Cached ? 2u : 3u;
  switch (cache) {
    case CacheLevel::Uncached: return 2;
    case CacheLevel::Cached: return 3;
    case CacheLevel::DisplayWriteThrough: return 1;
  }
  return 2;
}

MemStatus ggtt_encode(const IntelMemDevice& d, const GgttPage& page, uint64_t* entry) {
  const GgttFormat format = ggtt_format(d);
  const uint64_t a = page.address;
  const uint32_t bits = ggtt_address_bits(format);
  if ((a & kPageMask) != 0 || (a >> bits) != 0) [[unlikely]] return MemStatus::BadArgument;
  const bool local_ok = format == GgttFormat::I810 || format == GgttFormat::Discrete || (format == GgttFormat::MeteorLake && platform_info(d.platform).discrete);
  if (page.local && !local_ok) [[unlikely]] return MemStatus::BadArgument;
  if (page.read_only && format != GgttFormat::Valleyview) [[unlikely]] return MemStatus::BadArgument;
  if (page.vf != 0 && format != GgttFormat::MeteorLake) [[unlikely]] return MemStatus::BadArgument;
  const bool cached = page.cache == CacheLevel::Cached;
  const uint64_t low = a & 0xFFFFF000u;
  const uint64_t high = a >> 32;
  switch (format) {
    case GgttFormat::I810: *entry = low | (page.local ? 2u : 0u) | 1u; break;
    case GgttFormat::I830: *entry = low | (cached ? 0x6u : 0u) | 1u; break;
    case GgttFormat::G33: *entry = low | (high << 4) | (cached ? 0x6u : 0u) | 1u; break;
    case GgttFormat::SandyBridge: *entry = low | (high << 4) | ((cached ? 2u : 1u) << 1) | 1u; break;
    case GgttFormat::IvyBridge: *entry = low | (high << 4) | ((cached ? 3u : 1u) << 1) | 1u; break;
    case GgttFormat::Valleyview: *entry = low | (high << 4) | (cached ? 4u : 0u) | (page.read_only ? 0u : 2u) | 1u; break;
    case GgttFormat::Haswell: {
      const uint32_t c = haswell_cache(d, page.cache);
      *entry = low | (high << 4) | (uint64_t{(c >> 3) & 1u} << 11) | ((c & 7u) << 1) | 1u;
      break;
    }
    case GgttFormat::Gen8: *entry = a | 1u; break;
    case GgttFormat::Discrete: *entry = a | (page.local ? 2u : 0u) | 1u; break;
    case GgttFormat::MeteorLake: {
      const uint32_t pat = page.pat_index < 0 ? ggtt_pat_index(d, page.cache) : static_cast<uint32_t>(page.pat_index);
      if (pat > 3 || page.vf > 1023) [[unlikely]] return MemStatus::BadArgument;
      *entry = a | (uint64_t{(pat >> 1) & 1u} << 53) | (uint64_t{pat & 1u} << 52) | (uint64_t{page.vf} << 2) | (page.local ? 2u : 0u) | 1u;
      break;
    }
  }
  return MemStatus::Ok;
}

GgttDecoded ggtt_decode(const IntelMemDevice& d, uint64_t e) {
  GgttDecoded out;
  out.valid = (e & 1u) != 0;
  const uint32_t e32 = static_cast<uint32_t>(e);
  switch (ggtt_format(d)) {
    case GgttFormat::I810:
      out.address = e32 & 0xFFFFF000u;
      out.local = (e32 & 2u) != 0;
      break;
    case GgttFormat::I830:
      out.address = e32 & 0xFFFFF000u;
      out.cache = (e32 >> 1) & 3u;
      break;
    case GgttFormat::G33:
      out.address = (uint64_t{(e32 >> 4) & 0xFu} << 32) | (e32 & 0xFFFFF000u);
      out.cache = (e32 >> 1) & 3u;
      break;
    case GgttFormat::SandyBridge: case GgttFormat::IvyBridge:
      out.address = gen6_entry_address(e32);
      out.cache = (e32 >> 1) & 3u;
      break;
    case GgttFormat::Valleyview:
      out.address = gen6_entry_address(e32);
      out.writable = (e32 & 2u) != 0;
      out.cache = (e32 >> 2) & 1u;
      break;
    case GgttFormat::Haswell:
      out.address = (uint64_t{(e32 >> 4) & 0x7Fu} << 32) | (e32 & 0xFFFFF000u);
      out.cache = ((e32 >> 1) & 7u) | (((e32 >> 11) & 1u) << 3);
      break;
    case GgttFormat::Gen8:
      out.address = e & 0x3FFFFFFFFF000ull;
      break;
    case GgttFormat::Discrete:
      out.address = e & 0x3FFFFFFFFF000ull;
      out.local = (e & 2u) != 0;
      break;
    case GgttFormat::MeteorLake:
      out.address = e & 0xFFFFFFFFFF000ull;
      out.local = (e & 2u) != 0;
      out.vf = static_cast<uint16_t>((e >> 2) & 0x3FFu);
      out.pat_index = static_cast<uint32_t>(((e >> 52) & 1u) | (((e >> 53) & 1u) << 1));
      break;
  }
  return out;
}

GttLocation gtt_location(const IntelMemDevice& d) {
  const uint32_t v = d.graphics_version;
  if (v < 300) return {1, 0x10000};
  if (v < 400) return {3, 0};
  if (d.platform == Platform::I965G || d.platform == Platform::I965GM) return {0, 512 * 1024};
  if (v < 800) return {0, 2 * 1024 * 1024};
  return {0, 8 * 1024 * 1024};
}

MemStatus gtt_enable_legacy(const IntelMemDevice& d, IntelMemUncore& uncore, driver::IRegisterSpace* bridge) {
  const uint32_t v = d.graphics_version;
  if (v >= 600) [[unlikely]] return MemStatus::Unsupported;
  // 1. Gen 2: the GMCH enable bit must stick.
  if (v < 300) {
    if (!bridge) [[unlikely]] return MemStatus::BadArgument;
    const uint16_t control = bridge->read16(kGmchControl);
    if (control == 0xFFFF) [[unlikely]] return MemStatus::Dead;
    bridge->write16(kGmchControl, static_cast<uint16_t>(control | kGmchEnable));
    if ((bridge->read16(kGmchControl) & kGmchEnable) == 0) [[unlikely]] return MemStatus::Invalid;
  }
  // 2. Gen 3 and later: flush.
  if (v >= 300 && !uncore.write32(kGfxFlushControl, 0)) [[unlikely]] return MemStatus::NoWake;
  // 3. The enable bit, where the driver owns it.
  uint32_t control = 0;
  if (!uncore.read32(kPgtblCtl, &control)) [[unlikely]] return MemStatus::NoWake;
  if (control == 0xFFFFFFFFu) [[unlikely]] return MemStatus::Dead;
  const bool firmware_owned = d.platform == Platform::G33 || d.platform == Platform::Pineview || d.platform == Platform::G4x || d.platform == Platform::Ironlake;
  if (!firmware_owned) {
    if (!uncore.write32(kPgtblCtl, control | 1u)) [[unlikely]] return MemStatus::NoWake;
    uint32_t check = 0;
    if (!uncore.read32(kPgtblCtl, &check)) [[unlikely]] return MemStatus::NoWake;
    if ((check & 1u) == 0) [[unlikely]] return MemStatus::Invalid;
  }
  // 4. Gen 3 and later: flush again.
  if (v >= 300 && !uncore.write32(kGfxFlushControl, 0)) [[unlikely]] return MemStatus::NoWake;
  return MemStatus::Ok;
}

uint64_t mi_update_gtt_dwords(uint64_t count) {
  const uint64_t commands = (count + kMiUpdateGttMaxEntries - 1) / kMiUpdateGttMaxEntries;
  return commands * 2 + count * 2;
}

bool emit_mi_update_gtt(ArrayView<uint32_t> out, uint32_t first_index, ArrayView<const uint64_t> entries, uint64_t* dwords_written) {
  *dwords_written = 0;
  const uint64_t count = entries.size();
  if (count == 0 || count > (uint64_t{1} << 20) || first_index >= (1u << 20) || count > (uint64_t{1} << 20) - first_index) [[unlikely]] return false;
  const uint64_t need = mi_update_gtt_dwords(count);
  if (out.size() < need) [[unlikely]] return false;
  uint64_t at = 0, done = 0;
  while (done < count) {
    const uint64_t n = count - done < kMiUpdateGttMaxEntries ? count - done : kMiUpdateGttMaxEntries;
    out[at++] = (kMiUpdateGttOpcode << 23) | static_cast<uint32_t>(2 * n);
    out[at++] = static_cast<uint32_t>(first_index + done) << 12;
    for (const uint64_t entry : entries.subview(done, n)) {
      out[at++] = static_cast<uint32_t>(entry);
      out[at++] = static_cast<uint32_t>(entry >> 32);
    }
    done += n;
  }
  *dwords_written = at;
  return true;
}

}  // namespace hardware::intel_mem
