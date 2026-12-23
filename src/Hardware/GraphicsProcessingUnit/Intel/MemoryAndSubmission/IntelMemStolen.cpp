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

#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStolen.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"

namespace hardware::intel_mem {

const char* mem_status_name(MemStatus status) {
  switch (status) {
    case MemStatus::Ok: return "ok";
    case MemStatus::Dead: return "device does not answer";
    case MemStatus::Invalid: return "invalid hardware value";
    case MemStatus::Unsupported: return "not on this platform";
    case MemStatus::BadArgument: return "bad argument";
    case MemStatus::Timeout: return "timeout";
    case MemStatus::OutOfMemory: return "out of memory";
    case MemStatus::NoSpace: return "no space";
    case MemStatus::Busy: return "busy";
    case MemStatus::NotReady: return "not ready";
    case MemStatus::NoWake: return "forcewake failed";
  }
  return "?";
}

namespace {

constexpr bool is(const IntelMemDevice& d, Platform p) { return d.platform == p; }
inline bool discrete(const IntelMemDevice& d) { return platform_info(d.platform).discrete; }
constexpr bool i830_class(const IntelMemDevice& d) { return is(d, Platform::I830) || is(d, Platform::I845G); }
constexpr bool g33_class(const IntelMemDevice& d) {   // the 9.1 row "G33, Pineview, 965, G4x, Ironlake"
  return is(d, Platform::G33) || is(d, Platform::Pineview) || is(d, Platform::I965G) || is(d, Platform::I965GM) || is(d, Platform::G4x) ||
         is(d, Platform::Ironlake);
}
constexpr bool mtl_class(const IntelMemDevice& d) { return is(d, Platform::MeteorLake) || is(d, Platform::ArrowLake); }

// Stolen sizes of the i85x to Ironlake rows, by GMS code (bits 7:4); 0 = not listed. Code 0 means "none" on these parts.
constexpr uint16_t kGmsMiB[16] = {0, 1, 4, 8, 16, 32, 48, 64, 128, 256, 96, 160, 224, 352, 0, 0};

[[nodiscard]] bool read_uncore(IntelMemUncore& uncore, uint32_t offset, uint32_t* value) {
  if (!uncore.read32(offset, value)) [[unlikely]] return false;
  return *value != 0xFFFFFFFFu;
}

// A 64-bit register read as two dwords, low first (the registers of 4.2 are not counters: no retry needed).
[[nodiscard]] MemStatus read_uncore64(IntelMemUncore& uncore, uint32_t offset, uint64_t* value) {
  uint32_t low = 0, high = 0;
  if (!uncore.read32(offset, &low) || !uncore.read32(offset + 4, &high)) [[unlikely]] return MemStatus::NoWake;
  if (low == 0xFFFFFFFFu && high == 0xFFFFFFFFu) [[unlikely]] return MemStatus::Dead;
  *value = (uint64_t{high} << 32) | low;
  return MemStatus::Ok;
}

// The TSEG size of the gen 2 bridges (9.1).
uint64_t tseg_bytes(const IntelMemDevice& d, driver::IRegisterSpace& bridge) {
  if (is(d, Platform::I830)) {
    const uint8_t esmramc = bridge.read8(0x91);
    if ((esmramc & 1u) == 0) return 0;
    return (esmramc & 2u) ? kMiB : 512 * kKiB;
  }
  if (is(d, Platform::I85x)) return (bridge.read8(0x61) & 1u) ? kMiB : 0;
  // i845G (and i865, see the status file): ESMRAMC at 0x9e, bit 0 enable, bits 2:1 = 2 for 512 KiB, 3 for 1 MiB.
  const uint8_t esmramc = bridge.read8(0x9e);
  if ((esmramc & 1u) == 0) return 0;
  const uint32_t code = (esmramc >> 1) & 3u;
  return code == 3 ? kMiB : code == 2 ? 512 * kKiB : 0;
}

}  // namespace

GmchSource gmch_source(const IntelMemDevice& d) {
  if (d.graphics_version < 600) return GmchSource::Bridge;
  if (d.graphics_version >= 1250 && discrete(d)) return GmchSource::Fixed;
  if (d.graphics_version >= 1270) return GmchSource::Ggc;
  return GmchSource::Device;
}

MemStatus decode_stolen_size(const IntelMemDevice& d, uint32_t control, uint64_t* bytes) {
  *bytes = 0;
  const uint32_t v = d.graphics_version;
  if (i830_class(d)) {
    switch ((control >> 4) & 7u) {
      case 0: case 1: return MemStatus::Ok;   // disabled, or local memory instead of stolen
      case 2: *bytes = 512 * kKiB; return MemStatus::Ok;
      case 3: *bytes = kMiB; return MemStatus::Ok;
      case 4: *bytes = 8 * kMiB; return MemStatus::Ok;
      default: return MemStatus::Invalid;
    }
  }
  if (v < 600) {
    const uint32_t code = (control >> 4) & 0xFu;
    const uint32_t limit = g33_class(d) ? 0xd : 7;
    if (code > limit) [[unlikely]] return MemStatus::Invalid;
    *bytes = uint64_t{kGmsMiB[code]} * kMiB;
    return MemStatus::Ok;
  }
  switch (gmch_source(d)) {
    case GmchSource::Fixed: return MemStatus::Unsupported;   // stolen runs from DSMBASE to the end of local memory
    case GmchSource::Ggc: {
      const uint32_t code = (control >> 8) & 0xFFu;
      if (code <= 4) *bytes = uint64_t{code} * 32 * kMiB;
      else if (code >= 0xf0 && code <= 0xfe) *bytes = uint64_t{code - 0xf0 + 1} * 4 * kMiB;
      else [[unlikely]] return MemStatus::Invalid;
      return MemStatus::Ok;
    }
    default: break;
  }
  if (v < 800) {   // gen 6, 7 (Valleyview and Haswell included)
    *bytes = uint64_t{(control >> 3) & 0x1Fu} * 32 * kMiB;
    return MemStatus::Ok;
  }
  if (is(d, Platform::Cherryview)) {
    const uint32_t code = (control >> 3) & 0x1Fu;
    if (code < 0x11) *bytes = uint64_t{code} * 32 * kMiB;
    else if (code < 0x17) *bytes = uint64_t{code - 0x11} * 4 * kMiB + 8 * kMiB;
    else *bytes = uint64_t{code - 0x17} * 4 * kMiB + 36 * kMiB;
    return MemStatus::Ok;
  }
  const uint32_t code = (control >> 8) & 0xFFu;
  if (v < 900 || code < 0xf0) *bytes = uint64_t{code} * 32 * kMiB;
  else *bytes = uint64_t{code - 0xf0} * 4 * kMiB + 4 * kMiB;
  return MemStatus::Ok;
}

uint64_t pgtbl_size_bytes(uint32_t code) {
  constexpr uint64_t kSizes[8] = {512 * kKiB, 256 * kKiB, 128 * kKiB, kMiB, 2 * kMiB, 1536 * kKiB, 0, 0};
  return kSizes[code & 7u];
}

bool pgtbl_size_code(uint64_t gtt_bytes, uint32_t* code) {
  for (uint32_t c = 0; c < 6; ++c) {
    if (pgtbl_size_bytes(c) == gtt_bytes) {
      *code = c;
      return true;
    }
  }
  return false;
}

MemStatus decode_gtt_size(const IntelMemDevice& d, uint32_t control, uint32_t pgtbl_ctl, uint64_t aperture_bytes, uint64_t* gtt_bytes) {
  *gtt_bytes = 0;
  const uint32_t v = d.graphics_version;
  if (i830_class(d)) {
    *gtt_bytes = i830_aperture_bytes(control) / 4096 * 4;
    return MemStatus::Ok;
  }
  if (v < 400 && !is(d, Platform::G33) && !is(d, Platform::Pineview)) {   // i85x, i865, 915, 945: one entry per aperture page
    if (aperture_bytes == 0 || (aperture_bytes & 4095) != 0) [[unlikely]] return MemStatus::BadArgument;
    *gtt_bytes = aperture_bytes / 4096 * 4;
    return MemStatus::Ok;
  }
  if (is(d, Platform::G33) || is(d, Platform::Pineview)) {
    const uint32_t code = (control >> 8) & 3u;
    if (code != 1 && code != 2) [[unlikely]] return MemStatus::Invalid;
    *gtt_bytes = uint64_t{code} * kMiB;
    return MemStatus::Ok;
  }
  if (is(d, Platform::I965G) || is(d, Platform::I965GM)) {
    const uint64_t bytes = pgtbl_size_bytes((pgtbl_ctl >> 1) & 7u);
    if (bytes == 0) [[unlikely]] return MemStatus::Invalid;
    *gtt_bytes = bytes;
    return MemStatus::Ok;
  }
  if (v < 600) {   // G4x, Ironlake: bits 11:8
    switch ((control >> 8) & 0xFu) {
      case 1: case 9: *gtt_bytes = kMiB; return MemStatus::Ok;
      case 0xa: *gtt_bytes = 1536 * kKiB; return MemStatus::Ok;
      case 3: case 0xb: *gtt_bytes = 2 * kMiB; return MemStatus::Ok;
      default: return MemStatus::Invalid;
    }
  }
  switch (gmch_source(d)) {
    case GmchSource::Fixed: *gtt_bytes = 8 * kMiB; return MemStatus::Ok;
    case GmchSource::Ggc:
      if (((control >> 6) & 3u) != 3) [[unlikely]] return MemStatus::Invalid;   // must read 3 (8 MiB)
      *gtt_bytes = 8 * kMiB;
      return MemStatus::Ok;
    default: break;
  }
  if (v < 800) {
    const uint32_t mib = (control >> 8) & 3u;
    if (mib != 1 && mib != 2) [[unlikely]] return MemStatus::Invalid;
    *gtt_bytes = uint64_t{mib} * kMiB;
    return MemStatus::Ok;
  }
  if (is(d, Platform::Cherryview)) {
    *gtt_bytes = kMiB << ((control >> 8) & 3u);
    return MemStatus::Ok;
  }
  const uint32_t code = (control >> 6) & 3u;
  *gtt_bytes = code == 0 ? 0 : (kMiB << code);
  return MemStatus::Ok;
}

uint64_t ggtt_entries(const IntelMemDevice& d, uint64_t gtt_bytes) { return gtt_bytes / ggtt_entry_bytes(d); }

uint64_t ggtt_address_space(const IntelMemDevice& d, uint64_t gtt_bytes) {
  const uint64_t bytes = ggtt_entries(d, gtt_bytes) * 4096;
  return bytes < 4 * kGiB ? bytes : 4 * kGiB;
}

uint64_t pgtbl_gtt_address(const IntelMemDevice& d, uint32_t pgtbl_ctl) {
  uint64_t address = pgtbl_ctl & 0xFFFFF000u;
  if (d.graphics_version >= 400) address |= uint64_t{(pgtbl_ctl >> 4) & 0xFu} << 32;
  return address;
}

MemStatus decode_wopcm_size(uint64_t stolen_reserved, uint64_t* bytes) {
  constexpr uint8_t kMiBByCode[8] = {1, 2, 4, 8, 0, 16, 32, 0};
  const uint32_t code = static_cast<uint32_t>(stolen_reserved >> 7) & 7u;
  *bytes = uint64_t{kMiBByCode[code]} * kMiB;
  return *bytes ? MemStatus::Ok : MemStatus::Invalid;
}

namespace {

// The base of stolen memory (9.1, "Stolen base"). `stolen_bytes` is needed by the gen 2 rows (base = top - TSEG - stolen).
MemStatus stolen_base(const IntelMemDevice& d, IntelMemUncore& uncore, const StolenSources& s, uint64_t stolen_bytes, StolenLayout* out) {
  const uint32_t v = d.graphics_version;
  if (v < 300) {
    if (!s.bridge) [[unlikely]] return MemStatus::BadArgument;
    driver::IRegisterSpace& bridge = *s.bridge;
    if (is(d, Platform::I865G)) {
      const uint16_t toud = bridge.read16(0xc4);
      if (toud == 0xFFFF) [[unlikely]] return MemStatus::Dead;
      out->stolen_base = uint64_t{toud} * 64 * kKiB + tseg_bytes(d, bridge);
      return MemStatus::Ok;
    }
    uint8_t drb3 = 0;
    if (is(d, Platform::I85x)) {
      if (!s.bridge_function1) [[unlikely]] return MemStatus::BadArgument;
      drb3 = s.bridge_function1->read8(0x43);
    } else {
      drb3 = bridge.read8(0x63);
    }
    if (drb3 == 0xFF) [[unlikely]] return MemStatus::Dead;
    const uint64_t top = uint64_t{drb3} * 32 * kMiB;
    const uint64_t below = tseg_bytes(d, bridge) + stolen_bytes;
    if (below > top) [[unlikely]] return MemStatus::Invalid;
    out->stolen_base = top - below;
    return MemStatus::Ok;
  }
  if (discrete(d)) {
    uint64_t dsm = 0;
    const MemStatus st = read_uncore64(uncore, kDsmBase, &dsm);
    if (st != MemStatus::Ok) [[unlikely]] return st;
    out->stolen_base = dsm & ~uint64_t{0xFFFFF};
    out->stolen_in_local_memory = true;
    return MemStatus::Ok;
  }
  if (v >= 1270) {
    out->stolen_through_bar2 = true;
    out->stolen_base = s.bar2_base + kGsmBytes;
    if (mtl_class(d)) {   // Wa_22018444074
      uint32_t access = 0;
      if (!uncore.read32(kMtlPcodeStolenAccess, &access)) [[unlikely]] return MemStatus::NoWake;
      if (access == 1) {
        uint64_t gsm = 0;
        const MemStatus st = read_uncore64(uncore, kGsmBase, &gsm);
        if (st != MemStatus::Ok) [[unlikely]] return st;
        out->direct_stolen_access = true;
        out->stolen_through_bar2 = false;
        out->gsm_base = gsm & ~uint64_t{0xFFFFF};
        out->stolen_base = out->gsm_base + kGsmBytes;
      }
    }
    return MemStatus::Ok;
  }
  if (!s.device) [[unlikely]] return MemStatus::BadArgument;
  if (v >= 1100) {
    const uint32_t low = s.device->read32(kBsmLow), high = s.device->read32(kBsmHigh);
    if (low == 0xFFFFFFFFu && high == 0xFFFFFFFFu) [[unlikely]] return MemStatus::Dead;
    out->stolen_base = ((uint64_t{high} << 32) | low) & ~uint64_t{0xFFFFF};
    return MemStatus::Ok;
  }
  const uint32_t bsm = s.device->read32(kBsm);
  if (bsm == 0xFFFFFFFFu) [[unlikely]] return MemStatus::Dead;
  out->stolen_base = bsm & 0xFFF00000u;
  return MemStatus::Ok;
}

// The reserved area at the top of stolen memory (9.1). Leaves reserved_bytes 0 when nothing is reserved; Invalid when the area does not
// lie inside stolen memory.
MemStatus reserved_area(const IntelMemDevice& d, IntelMemUncore& uncore, const StolenSources& s, StolenLayout* out) {
  const uint32_t v = d.graphics_version;
  const uint64_t top = out->stolen_end();
  uint64_t base = 0, size = 0;
  bool to_top = false;
  if (is(d, Platform::G4x)) {
    uint32_t value = 0;
    if (!read_uncore(uncore, d.mobile ? kCtgStolenReserved : kElkStolenReserved, &value)) [[unlikely]] return MemStatus::Dead;
    if ((value & 1u) == 0) return MemStatus::Ok;
    base = uint64_t{value & 0xFFF0u} << 16;
    to_top = true;
  } else if (v < 600) {
    return MemStatus::Ok;   // no reserved area before G4x, nor on Ironlake
  } else if (v < 1100) {
    uint32_t value = 0;
    if (!read_uncore(uncore, kStolenReserved, &value)) [[unlikely]] return MemStatus::Dead;
    if ((value & 1u) == 0) return MemStatus::Ok;
    if (is(d, Platform::SandyBridge)) {
      base = value & 0xFFF00000u;
      constexpr uint64_t kSizes[4] = {kMiB, 512 * kKiB, 256 * kKiB, 128 * kKiB};
      size = kSizes[(value >> 4) & 3u];
    } else if (is(d, Platform::Valleyview)) {
      size = kMiB;
      base = top >= size ? top - size : 0;
    } else if (v < 800) {   // Ivy Bridge, Haswell
      base = value & 0xFFFC0000u;
      size = (value & (1u << 5)) ? 256 * kKiB : kMiB;
    } else if (is(d, Platform::Cherryview) || is(d, Platform::Broxton) || is(d, Platform::Geminilake)) {
      base = value & 0xFFF00000u;
      size = kMiB << ((value >> 7) & 3u);
    } else {   // Broadwell and the Skylake class
      base = value & 0xFFF00000u;
      to_top = true;
    }
  } else {
    uint64_t value = 0;
    const MemStatus st = read_uncore64(uncore, kStolenReserved, &value);
    if (st != MemStatus::Ok) [[unlikely]] return st;
    if (v >= 1200) {
      const MemStatus w = decode_wopcm_size(value, &out->wopcm_bytes);
      if (w != MemStatus::Ok) out->wopcm_bytes = 0;   // (an unlisted code: the GuC rules of 9.2 then use the firmware sizes)
    }
    if ((value & 1u) == 0) return MemStatus::Ok;
    size = kMiB << ((value >> 7) & 3u);
    base = mtl_class(d) || (v >= 1270 && !discrete(d)) ? (top >= size ? top - size : 0) : (value & ~uint64_t{0xFFFFF});
  }
  if (base == 0) return MemStatus::Ok;   // 9.1: a zero base reserves nothing
  if (to_top) {
    if (base < out->stolen_base || base > top) [[unlikely]] return MemStatus::Invalid;
    size = top - base;
  } else if (base < out->stolen_base || base > top || size > top - base) [[unlikely]] {
    return MemStatus::Invalid;
  }
  out->reserved_base = base;
  out->reserved_bytes = size;
  // The Meteor Lake media GT's PSMI buffer: from that address up, everything is reserved too.
  if (mtl_class(d) && s.media) {
    uint32_t low = 0, high = 0;
    if (!s.media->read32(kMtlGscPsmiBaseLow, &low) || !s.media->read32(kMtlGscPsmiBaseHigh, &high)) [[unlikely]] return MemStatus::NoWake;
    const uint64_t psmi = ((uint64_t{high} << 32) | low) & ~uint64_t{0x3F};
    if (psmi >= out->stolen_base && psmi < top && psmi < out->reserved_base) {
      out->reserved_base = psmi;
      out->reserved_bytes = top - psmi;
    }
  }
  return MemStatus::Ok;
}

}  // namespace

MemStatus probe_stolen(const IntelMemDevice& d, IntelMemUncore& uncore, const StolenSources& s, StolenLayout* out) {
  *out = StolenLayout{};
  if (!d.valid()) [[unlikely]] return MemStatus::BadArgument;
  const uint32_t v = d.graphics_version;
  // The control word.
  uint32_t control = 0;
  switch (gmch_source(d)) {
    case GmchSource::Bridge: {
      if (!s.bridge) [[unlikely]] return MemStatus::BadArgument;
      const uint16_t value = s.bridge->read16(kI830GmchControl);
      if (value == 0xFFFF) [[unlikely]] return MemStatus::Dead;
      control = value;
      break;
    }
    case GmchSource::Device: {
      if (!s.device) [[unlikely]] return MemStatus::BadArgument;
      const uint16_t value = s.device->read16(kSnbGmchControl);
      if (value == 0xFFFF) [[unlikely]] return MemStatus::Dead;
      control = value;
      break;
    }
    case GmchSource::Ggc:
      if (!read_uncore(uncore, kGgc, &control)) [[unlikely]] return MemStatus::Dead;
      break;
    case GmchSource::Fixed: break;
  }
  out->control = control;
  // The GTT size; 965 reads PGTBL_CTL, G4x and Ironlake rewrite it to match the control word.
  uint32_t pgtbl = 0;
  if (v >= 400 && v < 600) {
    if (!read_uncore(uncore, kPgtblCtl, &pgtbl)) [[unlikely]] return MemStatus::Dead;
  }
  const uint64_t aperture = i830_class(d) ? i830_aperture_bytes(control) : s.aperture_bytes;
  MemStatus st = decode_gtt_size(d, control, pgtbl, aperture, &out->gtt_bytes);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  if (is(d, Platform::G4x) || is(d, Platform::Ironlake)) {
    uint32_t code = 0;
    if (!pgtbl_size_code(out->gtt_bytes, &code)) [[unlikely]] return MemStatus::Invalid;
    uint32_t ctl2 = 0;
    if (!read_uncore(uncore, kPgtblCtl2, &ctl2)) [[unlikely]] return MemStatus::Dead;
    if (!uncore.write32(kPgtblCtl2, ctl2 & ~1u)) [[unlikely]] return MemStatus::NoWake;
    if (!uncore.write32(kPgtblCtl, (pgtbl & ~0xEu) | (code << 1))) [[unlikely]] return MemStatus::NoWake;
  }
  out->ggtt_entries = ggtt_entries(d, out->gtt_bytes);
  out->ggtt_bytes = ggtt_address_space(d, out->gtt_bytes);
  // Stolen size and base.
  uint64_t stolen = 0;
  if (gmch_source(d) != GmchSource::Fixed && !is(d, Platform::Dg1)) {
    st = decode_stolen_size(d, control, &stolen);
    if (st != MemStatus::Ok) [[unlikely]] return st;
  }
  st = stolen_base(d, uncore, s, stolen, out);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  if (discrete(d)) {   // stolen runs from DSMBASE to the end of local memory
    uint64_t local = s.local_memory_bytes;
    if (local == 0 && !is(d, Platform::Dg1)) {
      uint32_t range = 0;
      if (!read_uncore(uncore, kXehpTile0AddrRange, &range)) [[unlikely]] return MemStatus::Dead;
      local = uint64_t{(range >> 8) & 0xFFu} * kGiB;
    }
    if (local == 0 || out->stolen_base >= local) [[unlikely]] return MemStatus::Invalid;
    stolen = local - out->stolen_base;
  }
  out->stolen_bytes = stolen;
  // Gen 2 to 4 (not G33, Pineview, G4x): the GTT may lie inside stolen memory. Keep the larger piece beside it.
  if (v < 450 && !is(d, Platform::G33) && !is(d, Platform::Pineview) && stolen != 0) {
    uint32_t ctl = pgtbl;
    if (v < 400 && !read_uncore(uncore, kPgtblCtl, &ctl)) [[unlikely]] return MemStatus::Dead;
    const uint64_t gtt = pgtbl_gtt_address(d, ctl);
    const uint64_t gtt_end = gtt + out->gtt_bytes;
    if (gtt < out->stolen_end() && gtt_end > out->stolen_base) {
      const uint64_t from = gtt > out->stolen_base ? gtt : out->stolen_base;
      const uint64_t to = gtt_end < out->stolen_end() ? gtt_end : out->stolen_end();
      out->gtt_in_stolen_base = from;
      out->gtt_in_stolen_bytes = to - from;
      const uint64_t below = from - out->stolen_base, above = out->stolen_end() - to;
      if (above > below) out->stolen_base = to;
      out->stolen_bytes = above > below ? above : below;
    }
  }
  // The reserved area; an inconsistent one makes stolen memory unusable rather than risk handing out firmware memory.
  bool consistent = true;
  if (out->stolen_bytes != 0) {
    st = reserved_area(d, uncore, s, out);
    if (st == MemStatus::Invalid) [[unlikely]] {
      consistent = false;
    } else if (st != MemStatus::Ok) [[unlikely]] {
      return st;
    }
  }
  const bool vtd_blocks = d.vtd_active && v < 800;
  out->stolen_usable = consistent && !s.virtualized && !vtd_blocks && out->stolen_bytes != 0;
  return MemStatus::Ok;
}

}  // namespace hardware::intel_mem
