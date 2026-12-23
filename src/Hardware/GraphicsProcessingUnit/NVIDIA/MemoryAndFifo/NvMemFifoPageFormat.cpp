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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoPageFormat.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoBits.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoKinds.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoMmuVer3.hpp"

namespace hardware::nv_memfifo {

namespace {

using A = NvMemFifoAperture;
using F = NvMemFifoMmuFormat;
using G = NvMemFifoGeneration;
using namespace ver3;   // the generated VER3 field definitions (Tables section 3)

constexpr uint64_t kPage = 4096;
constexpr uint64_t bit(bool value, uint32_t at) { return uint64_t{value} << at; }
constexpr bool fits(uint64_t value, uint32_t bits) { return bits >= 64 || (value >> bits) == 0; }
constexpr uint8_t code(A a) { return static_cast<uint8_t>(a); }   // 0 VRAM, 1 peer, 2 coherent, 3 non-coherent: the PTE encoding
constexpr bool is_system(A a) { return a == A::SystemCoherent || a == A::SystemNonCoherent; }

// The 2-bit PDE aperture of GF100/VER2/VER3: 0 invalid, 1 VRAM, 2 coherent, 3 non-coherent.
constexpr uint64_t pde_code(A a) { return a == A::Vram ? 1 : code(a); }
constexpr A pde_aperture(uint64_t c) { return c == 1 ? A::Vram : static_cast<A>(c); }

// Fields a format does not carry must stay at their defaults.
bool only(const NvMemFifoPte& p, bool peer, bool vol, bool enc, bool atomic, bool ace, bool gf100_extra, bool comptag, bool nv50_extra) {
  if (!peer && p.peer != 0) return false;
  if (!vol && p.volatile_) return false;
  if (!enc && p.encrypted) return false;
  if (!atomic && p.atomic_disable) return false;
  if (!ace && p.access_counting) return false;
  if (!gf100_extra && (p.lock || p.read_disable || p.write_disable)) return false;
  if (!comptag && p.comptag != 0) return false;
  if (!nv50_extra && (p.comp_mode != 0 || p.contiguous_log2 != 0)) return false;
  return true;
}

uint8_t markers(const NvMemFifoPte& p) { return uint8_t{p.sparse} + uint8_t{p.use_small_table} + uint8_t{p.mapped_nowhere}; }

// The PTE aperture code with the Tegra rules (9.5.2): no VRAM; GM20B and GP10B take only non-coherent memory, encoded as 0.
Optional<uint64_t> tegra_aware_code(const NvMemFifoChip& chip, A a) {
  if (chip.tegra) {
    if (a == A::Vram || a == A::Peer) [[unlikely]] return {};
    if (chip.system_noncoherent_aperture == 0) {
      if (a != A::SystemNonCoherent) [[unlikely]] return {};
      return uint64_t{0};
    }
  }
  return uint64_t{code(a)};
}
A tegra_aware_aperture(const NvMemFifoChip& chip, uint64_t c) {
  if (chip.tegra && chip.system_noncoherent_aperture == 0 && c == 0) return A::SystemNonCoherent;
  return static_cast<A>(c);
}

// ---- NV50 (9.5.1) ----

bool nv50_pte(const NvMemFifoChip&, const NvMemFifoPte& p, uint64_t* out) {
  if (!p.valid) {
    if (markers(p) != 0) [[unlikely]] return false;   // the NV50 format has no sparse or LPT markers
    *out = 0;
    return true;
  }
  if (!only(p, false, false, false, false, false, false, true, true)) [[unlikely]] return false;
  if (p.aperture == A::Peer || (p.address & (kPage - 1)) != 0 || !fits(p.address, 40)) [[unlikely]] return false;
  if (!fits(p.kind, 7) || p.comp_mode > 2 || !fits(p.comptag, 15) || p.contiguous_log2 > 7) [[unlikely]] return false;
  *out = 1 | bit(p.read_only, 3) | (uint64_t{code(p.aperture)} << 4) | bit(p.privileged, 6) | (uint64_t{p.contiguous_log2} << 7) |
         p.address | (uint64_t{p.kind} << 40) | (uint64_t{p.comp_mode} << 47) | (uint64_t{p.comptag} << 49);
  return true;
}

NvMemFifoPte nv50_pte_decode(uint64_t e) {
  NvMemFifoPte p;
  p.valid = e & 1;
  if (!p.valid) return p;
  p.read_only = (e >> 3) & 1;
  p.aperture = static_cast<A>((e >> 4) & 3);
  p.privileged = (e >> 6) & 1;
  p.contiguous_log2 = (e >> 7) & 7;
  p.address = e & 0x000000fffffff000ull;
  p.kind = (e >> 40) & 0x7f;
  p.comp_mode = (e >> 47) & 3;
  p.comptag = static_cast<uint32_t>(e >> 49);
  return p;
}

bool gt215_class(const NvMemFifoChip& chip) {
  const uint16_t c = chip.chipset;
  return c == 0xa3 || c == 0xa5 || c == 0xa8 || c == 0xaf;
}

bool nv50_pde(const NvMemFifoChip& chip, const NvMemFifoPde& d, uint64_t* out) {
  if (d.sparse) [[unlikely]] return false;
  const NvMemFifoPdeTable& t = d.table;
  if (!t.present) {
    *out = kNvmfNv50UnusedPde;
    return true;
  }
  if (t.aperture == A::Peer || t.volatile_ || t.peer != 0) [[unlikely]] return false;
  if (d.nv50_page == NvMemFifoNv50PageSize::None || d.nv50_table_size > 3) [[unlikely]] return false;
  if (d.nv50_page == NvMemFifoNv50PageSize::Medium16K && !gt215_class(chip)) [[unlikely]] return false;
  if ((t.address & (kPage - 1)) != 0 || !fits(t.address, 40)) [[unlikely]] return false;
  *out = static_cast<uint64_t>(d.nv50_page) | (uint64_t{code(t.aperture)} << 2) | (uint64_t{d.nv50_table_size} << 5) | t.address;
  return true;
}

NvMemFifoPde nv50_pde_decode(uint64_t e) {
  NvMemFifoPde d;
  d.nv50_page = static_cast<NvMemFifoNv50PageSize>(e & 3);
  d.table.present = (e & 3) != 0;
  if (!d.table.present) return d;
  d.table.aperture = static_cast<A>((e >> 2) & 3);
  d.nv50_table_size = (e >> 5) & 3;
  d.table.address = e & 0x000000fffffff000ull;
  return d;
}

// ---- GF100 (9.5.2) ----

bool gf100_pte(const NvMemFifoChip& chip, const NvMemFifoPte& p, uint64_t* out) {
  if (!p.valid) {
    if (markers(p) > 1 || p.mapped_nowhere) [[unlikely]] return false;
    if (p.sparse && !chip.sparse) [[unlikely]] return false;
    if (p.use_small_table && !chip.at_least(G::Kepler)) [[unlikely]] return false;
    *out = p.sparse ? (uint64_t{1} << 32) : (p.use_small_table ? kNvmfGf100LptUseSmall : 0);
    return true;
  }
  if (!only(p, true, true, true, false, false, true, true, false)) [[unlikely]] return false;
  const Optional<uint64_t> ap = tegra_aware_code(chip, p.aperture);
  if (!ap.has_value() || (p.address & (kPage - 1)) != 0) [[unlikely]] return false;
  const uint64_t frame = p.address >> 12;
  const bool local = p.aperture == A::Vram || p.aperture == A::Peer;
  if (local ? (!fits(frame, 25) || p.peer > 7) : (!fits(frame, 28) || p.peer != 0)) [[unlikely]] return false;
  if (!fits(p.comptag, 17)) [[unlikely]] return false;
  *out = 1 | bit(p.privileged, 1) | bit(p.read_only, 2) | bit(p.encrypted, 3) | (frame << 4) | (uint64_t{p.peer} << 29) |
         bit(p.volatile_, 32) | (ap.value() << 33) | bit(p.lock, 35) | (uint64_t{p.kind} << 36) | (uint64_t{p.comptag} << 44) |
         bit(p.read_disable, 62) | bit(p.write_disable, 63);
  return true;
}

NvMemFifoPte gf100_pte_decode(const NvMemFifoChip& chip, uint64_t e) {
  NvMemFifoPte p;
  p.valid = e & 1;
  if (!p.valid) {
    p.sparse = chip.sparse && ((e >> 32) & 1);
    p.use_small_table = !p.sparse && ((e >> 1) & 1);
    return p;
  }
  p.privileged = (e >> 1) & 1;
  p.read_only = (e >> 2) & 1;
  p.encrypted = (e >> 3) & 1;
  p.volatile_ = (e >> 32) & 1;
  p.aperture = tegra_aware_aperture(chip, (e >> 33) & 3);
  const bool local = p.aperture == A::Vram || p.aperture == A::Peer;
  p.address = ((e >> 4) & (local ? 0x1ffffffull : 0xfffffffull)) << 12;
  p.peer = local ? static_cast<uint8_t>((e >> 29) & 7) : 0;
  p.lock = (e >> 35) & 1;
  p.kind = static_cast<uint8_t>(e >> 36);
  p.comptag = static_cast<uint32_t>((e >> 44) & 0x1ffff);
  p.read_disable = (e >> 62) & 1;
  p.write_disable = (e >> 63) & 1;
  return p;
}

bool gf100_table_ok(const NvMemFifoChip& chip, const NvMemFifoPdeTable& t) {
  if (!t.present) return !t.volatile_ && t.peer == 0;
  if (t.aperture == A::Peer || (t.address & (kPage - 1)) != 0) return false;
  if (chip.tegra && t.aperture == A::Vram) return false;
  return true;
}

bool gf100_dual(const NvMemFifoChip& chip, const NvMemFifoDualPde& d, NvMemFifoEntry128* out) {
  if (d.is_pte || d.gf100_size > 3 || !gf100_table_ok(chip, d.big) || !gf100_table_ok(chip, d.small)) [[unlikely]] return false;
  if (d.sparse && (!chip.sparse || d.big.present)) [[unlikely]] return false;
  uint64_t e = uint64_t{d.gf100_size} << 2;
  if (d.big.present) {
    const uint64_t frame = d.big.address >> 12;
    const bool vram = d.big.aperture == A::Vram;
    if (vram ? (!fits(frame, 24) || d.big.peer > 15) : (!fits(frame, 28) || d.big.peer != 0)) [[unlikely]] return false;
    e |= pde_code(d.big.aperture) | (frame << 4) | (uint64_t{d.big.peer} << 28) | bit(d.big.volatile_, 35);
  }
  if (d.small.present) {
    const uint64_t frame = d.small.address >> 12;
    if (!fits(frame, 28) || d.small.peer != 0) [[unlikely]] return false;
    e |= (pde_code(d.small.aperture) << 32) | bit(d.small.volatile_, 34) | (frame << 36);
  }
  if (d.sparse) e |= uint64_t{1} << 35;
  out->lo = e;
  out->hi = 0;
  return true;
}

NvMemFifoDualPde gf100_dual_decode(const NvMemFifoChip& chip, uint64_t e) {
  NvMemFifoDualPde d;
  d.gf100_size = (e >> 2) & 3;
  const uint64_t big = e & 3;
  const uint64_t small = (e >> 32) & 3;
  if (big != 0) {
    d.big.present = true;
    d.big.aperture = pde_aperture(big);
    const bool vram = d.big.aperture == A::Vram;
    d.big.address = ((e >> 4) & (vram ? 0xffffffull : 0xfffffffull)) << 12;
    d.big.peer = vram ? static_cast<uint8_t>((e >> 28) & 15) : 0;
    d.big.volatile_ = (e >> 35) & 1;
  } else {
    d.sparse = chip.sparse && ((e >> 35) & 1);
  }
  if (small != 0) {
    d.small.present = true;
    d.small.aperture = pde_aperture(small);
    d.small.volatile_ = (e >> 34) & 1;
    d.small.address = (e >> 36) << 12;
  }
  return d;
}

// ---- VER2 (9.5.3) ----

bool ver2_pte(const NvMemFifoChip& chip, const NvMemFifoPte& p, uint64_t* out) {
  if (!p.valid) {
    if (markers(p) > 1 || p.mapped_nowhere) [[unlikely]] return false;
    *out = p.sparse ? 0x8 : (p.use_small_table ? 0x20 : 0);
    return true;
  }
  if (!only(p, true, true, true, true, false, false, true, false)) [[unlikely]] return false;
  const Optional<uint64_t> ap = tegra_aware_code(chip, p.aperture);
  if (!ap.has_value() || (p.address & (kPage - 1)) != 0) [[unlikely]] return false;
  const uint64_t frame = p.address >> 12;
  uint64_t e = 1 | (ap.value() << 1) | bit(p.volatile_, 3) | bit(p.encrypted, 4) | bit(p.privileged, 5) | bit(p.read_only, 6) |
               bit(p.atomic_disable, 7) | (uint64_t{p.kind} << 56);
  if (p.aperture == A::Vram || p.aperture == A::Peer) {
    if (!fits(frame, 25) || p.peer > 7 || !fits(p.comptag, 18)) [[unlikely]] return false;
    e |= (frame << 8) | (uint64_t{p.peer} << 33) | (uint64_t{p.comptag} << 36);
  } else {
    if (!fits(frame, 46) || p.peer != 0 || p.comptag != 0) [[unlikely]] return false;
    e |= frame << 8;
  }
  *out = e;
  return true;
}

NvMemFifoPte ver2_pte_decode(const NvMemFifoChip& chip, uint64_t e) {
  NvMemFifoPte p;
  p.valid = e & 1;
  if (!p.valid) {
    p.sparse = (e >> 3) & 1;
    p.use_small_table = !p.sparse && ((e >> 5) & 1);
    return p;
  }
  p.aperture = tegra_aware_aperture(chip, (e >> 1) & 3);
  p.volatile_ = (e >> 3) & 1;
  p.encrypted = (e >> 4) & 1;
  p.privileged = (e >> 5) & 1;
  p.read_only = (e >> 6) & 1;
  p.atomic_disable = (e >> 7) & 1;
  p.kind = static_cast<uint8_t>(e >> 56);
  if (p.aperture == A::Vram || p.aperture == A::Peer) {
    p.address = ((e >> 8) & 0x1ffffffull) << 12;
    p.peer = (e >> 33) & 7;
    p.comptag = static_cast<uint32_t>((e >> 36) & 0x3ffff);
  } else {
    p.address = ((e >> 8) & 0x3fffffffffffull) << 12;
  }
  return p;
}

// A VER2 table pointer: `shift` is where the address field starts (8 for a PDE / small half, 4 for the big half) and `unit` the address
// granularity (12 bits, or 8 for the 256-byte aligned big-page table).
bool ver2_table(const NvMemFifoPdeTable& t, uint32_t unit, uint32_t sys_bits, uint32_t vram_bits, bool peer_field, uint64_t* out) {
  if (!t.present) {
    if (t.volatile_ || t.peer != 0) [[unlikely]] return false;
    *out = 0;
    return true;
  }
  if (t.aperture == A::Peer || (t.address & ((uint64_t{1} << unit) - 1)) != 0) [[unlikely]] return false;
  const uint64_t frame = t.address >> unit;
  const uint32_t field = unit == 12 ? 8 : 4;
  uint64_t e = (pde_code(t.aperture) << 1) | bit(t.volatile_, 3);
  if (t.aperture == A::Vram) {
    if (!fits(frame, vram_bits) || (peer_field ? t.peer > 7 : t.peer != 0)) [[unlikely]] return false;
    e |= (frame << field) | (uint64_t{t.peer} << 33);
  } else {
    if (!fits(frame, sys_bits) || t.peer != 0) [[unlikely]] return false;
    e |= frame << field;
  }
  *out = e;
  return true;
}

NvMemFifoPdeTable ver2_table_decode(uint64_t e, uint32_t unit, bool peer_field) {
  NvMemFifoPdeTable t;
  const uint64_t ap = (e >> 1) & 3;
  if (ap == 0) return t;
  t.present = true;
  t.aperture = pde_aperture(ap);
  t.volatile_ = (e >> 3) & 1;
  const uint32_t field = unit == 12 ? 8 : 4;
  if (t.aperture == A::Vram) {
    const uint32_t bits = unit == 12 ? 25 : 29;
    t.address = ((e >> field) & ((uint64_t{1} << bits) - 1)) << unit;
    t.peer = peer_field ? static_cast<uint8_t>((e >> 33) & 7) : 0;
  } else {
    const uint32_t bits = unit == 12 ? 46 : 50;
    t.address = ((e >> field) & ((uint64_t{1} << bits) - 1)) << unit;
  }
  return t;
}

bool ver2_pde(const NvMemFifoPde& d, uint64_t* out) {
  if (d.sparse) {
    if (d.table.present) [[unlikely]] return false;
    *out = 0x8;   // aperture 0 with the volatile bit
    return true;
  }
  return ver2_table(d.table, 12, 46, 25, true, out);
}

NvMemFifoPde ver2_pde_decode(uint64_t e) {
  NvMemFifoPde d;
  d.table = ver2_table_decode(e, 12, true);
  d.sparse = !d.table.present && ((e >> 3) & 1);
  return d;
}

bool two_mib_pte(const NvMemFifoChip& chip, const NvMemFifoDualPde& d, NvMemFifoEntry128* out) {
  if (!d.pte.valid || (d.pte.address & ((uint64_t{1} << 21) - 1)) != 0 || d.big.present || d.small.present || d.sparse) [[unlikely]] {
    return false;
  }
  out->hi = 0;
  return nvmf_encode_pte(chip, d.pte, &out->lo);
}

bool ver2_dual(const NvMemFifoChip& chip, const NvMemFifoDualPde& d, NvMemFifoEntry128* out) {
  if (d.gf100_size != 0) [[unlikely]] return false;
  if (d.is_pte) return two_mib_pte(chip, d, out);
  if (d.sparse && d.big.present) [[unlikely]] return false;
  uint64_t lo = 0, hi = 0;
  if (!ver2_table(d.big, 8, 50, 29, true, &lo) || !ver2_table(d.small, 12, 46, 25, false, &hi)) [[unlikely]] return false;
  if (d.sparse) lo |= 0x8;
  out->lo = lo;
  out->hi = hi;
  return true;
}

NvMemFifoDualPde ver2_dual_decode(const NvMemFifoChip& chip, NvMemFifoEntry128 e) {
  NvMemFifoDualPde d;
  if (e.lo & 1) {
    d.is_pte = true;
    d.pte = ver2_pte_decode(chip, e.lo);
    return d;
  }
  d.big = ver2_table_decode(e.lo, 8, true);
  d.small = ver2_table_decode(e.hi, 12, false);
  d.sparse = !d.big.present && ((e.lo >> 3) & 1);
  return d;
}

// ---- VER3 (9.5.4; the field definitions are the generated Tables section 3) ----

uint64_t ver3_pte_pcf(const NvMemFifoPte& p) {
  return uint64_t{p.volatile_} | bit(p.privileged, 1) | bit(p.read_only, 2) | bit(p.atomic_disable, 3) | bit(!p.access_counting, 4);
}

bool ver3_pte(const NvMemFifoChip&, const NvMemFifoPte& p, uint64_t* out) {
  if (!p.valid) {
    if (markers(p) > 1) [[unlikely]] return false;
    uint64_t pcf = NV_MMU_VER3_PTE_PCF_INVALID;
    if (p.sparse) pcf = NV_MMU_VER3_PTE_PCF_SPARSE;
    if (p.mapped_nowhere) pcf = NV_MMU_VER3_PTE_PCF_MAPPING_NOWHERE;
    if (p.use_small_table) pcf = NV_MMU_VER3_PTE_PCF_NO_VALID_4KB_PAGE;
    *out = NV_MMU_VER3_PTE_PCF.place(pcf);
    return true;
  }
  if (!only(p, true, true, false, true, true, false, false, false)) [[unlikely]] return false;
  if ((p.address & (kPage - 1)) != 0 || !NV_MMU_VER3_PTE_KIND.fits(p.kind) || !NV_MMU_VER3_PTE_PEER_ID.fits(p.peer)) [[unlikely]] return false;
  const uint64_t frame = p.address >> 12;
  const bool vram = p.aperture == A::Vram;
  if (vram ? !NV_MMU_VER3_PTE_ADDRESS_VID.fits(frame) : !NV_MMU_VER3_PTE_ADDRESS_SYS.fits(frame)) [[unlikely]] return false;
  if (is_system(p.aperture) && p.peer != 0) [[unlikely]] return false;
  *out = NV_MMU_VER3_PTE_VALID.place(1) | NV_MMU_VER3_PTE_APERTURE.place(code(p.aperture)) | NV_MMU_VER3_PTE_PCF.place(ver3_pte_pcf(p)) |
         NV_MMU_VER3_PTE_KIND.place(p.kind) | (vram ? NV_MMU_VER3_PTE_ADDRESS_VID : NV_MMU_VER3_PTE_ADDRESS_SYS).place(frame) |
         NV_MMU_VER3_PTE_PEER_ID.place(p.peer);
  return true;
}

NvMemFifoPte ver3_pte_decode(uint64_t e) {
  NvMemFifoPte p;
  p.valid = NV_MMU_VER3_PTE_VALID.take(e) != 0;
  const uint64_t pcf = NV_MMU_VER3_PTE_PCF.take(e);
  if (!p.valid) {
    p.sparse = pcf == NV_MMU_VER3_PTE_PCF_SPARSE;
    p.mapped_nowhere = pcf == NV_MMU_VER3_PTE_PCF_MAPPING_NOWHERE;
    p.use_small_table = pcf == NV_MMU_VER3_PTE_PCF_NO_VALID_4KB_PAGE;
    return p;
  }
  p.aperture = static_cast<A>(NV_MMU_VER3_PTE_APERTURE.take(e));
  p.volatile_ = pcf & 1;
  p.privileged = (pcf >> 1) & 1;
  p.read_only = (pcf >> 2) & 1;
  p.atomic_disable = (pcf >> 3) & 1;
  p.access_counting = ((pcf >> 4) & 1) == 0;
  p.kind = static_cast<uint8_t>(NV_MMU_VER3_PTE_KIND.take(e));
  p.address = (p.aperture == A::Vram ? NV_MMU_VER3_PTE_ADDRESS_VID : NV_MMU_VER3_PTE_ADDRESS_SYS).take(e) << 12;
  p.peer = static_cast<uint8_t>(NV_MMU_VER3_PTE_PEER_ID.take(e));
  return p;
}

uint64_t ver3_pde_pcf(const NvMemFifoPdeTable& t) { return uint64_t{t.volatile_} | bit(!t.ats_allowed, 1); }

bool ver3_table_ok(const NvMemFifoPdeTable& t, uint64_t align) {
  if (!t.present) return !t.volatile_ && t.peer == 0;
  return t.aperture != A::Peer && t.peer == 0 && (t.address & (align - 1)) == 0;
}

bool ver3_pde(const NvMemFifoPde& d, uint64_t* out) {
  const NvMemFifoPdeTable& t = d.table;
  if (!ver3_table_ok(t, kPage)) [[unlikely]] return false;
  if (d.sparse) {
    if (t.present) [[unlikely]] return false;
    // Sparse: aperture 0 with PCF 1 (ATS allowed) or 3 (not allowed).
    *out = NV_MMU_VER3_PDE_PCF.place(t.ats_allowed ? NV_MMU_VER3_PDE_PCF_SPARSE_ATS_ALLOWED : NV_MMU_VER3_PDE_PCF_SPARSE_ATS_NOT_ALLOWED);
    return true;
  }
  if (!t.present) {
    *out = 0;
    return true;
  }
  const uint64_t frame = t.address >> 12;
  if (!NV_MMU_VER3_PDE_ADDRESS.fits(frame)) [[unlikely]] return false;
  *out = NV_MMU_VER3_PDE_APERTURE.place(pde_code(t.aperture)) | NV_MMU_VER3_PDE_PCF.place(ver3_pde_pcf(t)) | NV_MMU_VER3_PDE_ADDRESS.place(frame);
  return true;
}

NvMemFifoPdeTable ver3_table_from(uint64_t ap, uint64_t pcf, uint64_t address) {
  NvMemFifoPdeTable t;
  if (ap == 0) return t;
  t.present = true;
  t.aperture = pde_aperture(ap);
  t.volatile_ = pcf & 1;
  t.ats_allowed = ((pcf >> 1) & 1) == 0;
  t.address = address;
  return t;
}

NvMemFifoPde ver3_pde_decode(uint64_t e) {
  NvMemFifoPde d;
  const uint64_t ap = NV_MMU_VER3_PDE_APERTURE.take(e);
  const uint64_t pcf = NV_MMU_VER3_PDE_PCF.take(e);
  d.table = ver3_table_from(ap, pcf, NV_MMU_VER3_PDE_ADDRESS.take(e) << 12);
  if (ap == 0) {
    d.sparse = (pcf & 1) != 0;
    d.table.ats_allowed = ((pcf >> 1) & 1) == 0;
  }
  return d;
}

bool ver3_dual(const NvMemFifoChip& chip, const NvMemFifoDualPde& d, NvMemFifoEntry128* out) {
  if (d.gf100_size != 0) [[unlikely]] return false;
  if (d.is_pte) return two_mib_pte(chip, d, out);
  if (!ver3_table_ok(d.big, 256) || !ver3_table_ok(d.small, kPage) || (d.sparse && d.big.present)) [[unlikely]] return false;
  uint64_t lo = 0, hi = 0;
  if (d.big.present) {
    const uint64_t frame = d.big.address >> 8;
    if (!NV_MMU_VER3_DUAL_PDE_ADDRESS_BIG.fits(frame)) [[unlikely]] return false;
    NV_MMU_VER3_DUAL_PDE_APERTURE_BIG.place128(lo, hi, pde_code(d.big.aperture));
    NV_MMU_VER3_DUAL_PDE_PCF_BIG.place128(lo, hi, ver3_pde_pcf(d.big));
    NV_MMU_VER3_DUAL_PDE_ADDRESS_BIG.place128(lo, hi, frame);
  } else if (d.sparse) {
    NV_MMU_VER3_DUAL_PDE_PCF_BIG.place128(lo, hi, NV_MMU_VER3_DUAL_PDE_PCF_BIG_SPARSE_ATS_ALLOWED);
  }
  if (d.small.present) {
    const uint64_t frame = d.small.address >> 12;
    if (!NV_MMU_VER3_DUAL_PDE_ADDRESS_SMALL.fits(frame)) [[unlikely]] return false;
    NV_MMU_VER3_DUAL_PDE_APERTURE_SMALL.place128(lo, hi, pde_code(d.small.aperture));
    NV_MMU_VER3_DUAL_PDE_PCF_SMALL.place128(lo, hi, ver3_pde_pcf(d.small));
    NV_MMU_VER3_DUAL_PDE_ADDRESS_SMALL.place128(lo, hi, frame);
  }
  out->lo = lo;
  out->hi = hi;
  return true;
}

NvMemFifoDualPde ver3_dual_decode(NvMemFifoEntry128 e) {
  NvMemFifoDualPde d;
  if (e.lo & 1) {
    d.is_pte = true;
    d.pte = ver3_pte_decode(e.lo);
    return d;
  }
  const uint64_t big_ap = NV_MMU_VER3_DUAL_PDE_APERTURE_BIG.take128(e.lo, e.hi);
  const uint64_t big_pcf = NV_MMU_VER3_DUAL_PDE_PCF_BIG.take128(e.lo, e.hi);
  d.big = ver3_table_from(big_ap, big_pcf, NV_MMU_VER3_DUAL_PDE_ADDRESS_BIG.take128(e.lo, e.hi) << 8);
  d.sparse = big_ap == 0 && (big_pcf & 1) != 0;
  d.small = ver3_table_from(NV_MMU_VER3_DUAL_PDE_APERTURE_SMALL.take128(e.lo, e.hi), NV_MMU_VER3_DUAL_PDE_PCF_SMALL.take128(e.lo, e.hi),
                            NV_MMU_VER3_DUAL_PDE_ADDRESS_SMALL.take128(e.lo, e.hi) << 12);
  return d;
}

// ---- Kind tables ----

enum class KindTable : uint8_t { None, Nv50, Gf100, Gm200, Tu102 };

KindTable kind_table(const NvMemFifoChip& chip) {
  switch (chip.mmu) {
    case F::None: return KindTable::None;
    case F::Nv50: return KindTable::Nv50;
    default: break;
  }
  if (chip.at_least(G::Turing)) return KindTable::Tu102;
  if (chip.at_least(G::Pascal) || chip.chipset >= 0x120) return KindTable::Gm200;
  return KindTable::Gf100;
}

// The table entry of `kind`, or empty for a kind outside the table or the invalid marker.
Optional<uint8_t> kind_entry(const NvMemFifoChip& chip, uint8_t kind) {
  switch (kind_table(chip)) {
    case KindTable::Nv50:
      if (kind >= 128 || kinds::kNv50[kind] == kinds::kNv50Invalid) return {};
      return kinds::kNv50[kind];
    case KindTable::Gf100:
      if (kinds::kGf100[kind] == kinds::kGf100Invalid) return {};
      return kinds::kGf100[kind];
    case KindTable::Gm200:
      if (kinds::kGm200[kind] == kinds::kGm200Invalid) return {};
      return kinds::kGm200[kind];
    case KindTable::Tu102:
      if (kind >= 16 || kinds::kTu102[kind] == kinds::kTu102Invalid) return {};
      return kinds::kTu102[kind];
    case KindTable::None: break;
  }
  return {};
}

}  // namespace

bool nvmf_encode_pte(const NvMemFifoChip& chip, const NvMemFifoPte& pte, uint64_t* out) {
  switch (chip.mmu) {
    case F::Nv50: return nv50_pte(chip, pte, out);
    case F::Gf100: return gf100_pte(chip, pte, out);
    case F::Ver2: return ver2_pte(chip, pte, out);
    case F::Ver3: return ver3_pte(chip, pte, out);
    case F::None: break;
  }
  return false;
}

NvMemFifoPte nvmf_decode_pte(const NvMemFifoChip& chip, uint64_t entry) {
  switch (chip.mmu) {
    case F::Nv50: return nv50_pte_decode(entry);
    case F::Gf100: return gf100_pte_decode(chip, entry);
    case F::Ver2: return ver2_pte_decode(chip, entry);
    case F::Ver3: return ver3_pte_decode(entry);
    case F::None: break;
  }
  return NvMemFifoPte{};
}

bool nvmf_encode_pde(const NvMemFifoChip& chip, const NvMemFifoPde& pde, uint64_t* out) {
  switch (chip.mmu) {
    case F::Nv50: return nv50_pde(chip, pde, out);
    case F::Ver2: return ver2_pde(pde, out);
    case F::Ver3: return ver3_pde(pde, out);
    case F::Gf100: case F::None: break;
  }
  return false;
}

NvMemFifoPde nvmf_decode_pde(const NvMemFifoChip& chip, uint64_t entry) {
  switch (chip.mmu) {
    case F::Nv50: return nv50_pde_decode(entry);
    case F::Ver2: return ver2_pde_decode(entry);
    case F::Ver3: return ver3_pde_decode(entry);
    case F::Gf100: case F::None: break;
  }
  return NvMemFifoPde{};
}

bool nvmf_encode_dual_pde(const NvMemFifoChip& chip, const NvMemFifoDualPde& pde, NvMemFifoEntry128* out) {
  switch (chip.mmu) {
    case F::Gf100: return gf100_dual(chip, pde, out);
    case F::Ver2: return ver2_dual(chip, pde, out);
    case F::Ver3: return ver3_dual(chip, pde, out);
    case F::Nv50: case F::None: break;
  }
  return false;
}

NvMemFifoDualPde nvmf_decode_dual_pde(const NvMemFifoChip& chip, NvMemFifoEntry128 entry) {
  switch (chip.mmu) {
    case F::Gf100: return gf100_dual_decode(chip, entry.lo);
    case F::Ver2: return ver2_dual_decode(chip, entry);
    case F::Ver3: return ver3_dual_decode(entry);
    case F::Nv50: case F::None: break;
  }
  return NvMemFifoDualPde{};
}

NvMemFifoPdeTable nvmf_ver3_default_pde(NvMemFifoAperture aperture, uint64_t address) {
  NvMemFifoPdeTable t;
  t.present = true;
  t.aperture = aperture;
  t.address = address;
  // PCF 2 (cached, no ATS) for VRAM, 1 (uncached, ATS) for coherent, 0 (cached, ATS) for non-coherent.
  t.volatile_ = aperture == A::SystemCoherent;
  t.ats_allowed = aperture != A::Vram;
  return t;
}

bool nvmf_nv50_vram_target(const NvMemFifoChip& chip, uint64_t stolen_base, uint64_t offset, NvMemFifoAperture* aperture, uint64_t* address) {
  if (chip.mmu != F::Nv50) [[unlikely]] return false;
  if (!chip.stolen_memory) {
    if (!fits(offset, 40)) [[unlikely]] return false;
    *aperture = A::Vram;
    *address = offset;
    return true;
  }
  if (offset > (uint64_t{1} << 40) - stolen_base || !fits(stolen_base, 40)) [[unlikely]] return false;
  if (!fits(stolen_base + offset, 40)) [[unlikely]] return false;
  *aperture = A::SystemNonCoherent;
  *address = stolen_base + offset;
  return true;
}

Optional<uint32_t> nvmf_comptagline(const NvMemFifoChip& chip, uint32_t big_page_bytes, uint32_t first, uint64_t offset, uint64_t physical,
                                    uint8_t nv50_comp) {
  uint64_t line = 0;
  switch (chip.mmu) {
    case F::Nv50:
      if (nv50_comp != 1 && nv50_comp != 2) [[unlikely]] return {};
      line = uint64_t{first} + (offset >> 16) * nv50_comp;
      if (!fits(line, 15)) [[unlikely]] return {};
      return static_cast<uint32_t>(line);
    case F::Gf100: {
      if (big_page_bytes != 64 * 1024 && big_page_bytes != 128 * 1024) [[unlikely]] return {};
      const bool gm20x = chip.chipset >= 0x120;
      if (gm20x && big_page_bytes == 64 * 1024) {
        line = uint64_t{first} + (offset >> 17);
        if (!fits(line, 16)) [[unlikely]] return {};
        return static_cast<uint32_t>(line | (((physical >> 16) & 1) << 16));
      }
      line = uint64_t{first} + offset / (gm20x ? 128 * 1024 : big_page_bytes);
      if (!fits(line, 17)) [[unlikely]] return {};
      return static_cast<uint32_t>(line);
    }
    case F::Ver2:
      line = uint64_t{first} + (offset >> 16);
      if (!fits(line, 18)) [[unlikely]] return {};
      return static_cast<uint32_t>(line);
    case F::Ver3: case F::None: break;   // VER3 PTEs have no tag field: compression is GSP-RM's
  }
  return {};
}

bool nvmf_page_levels(const NvMemFifoChip& chip, uint32_t big_page_bytes, NvMemFifoLevels* out) {
  NvMemFifoLevels l;
  *out = l;
  auto level = [](uint8_t shift, uint8_t bits, uint8_t bytes, bool dual = false, bool pte = false, uint32_t align = 4096) {
    NvMemFifoLevel v;
    v.va_shift = shift;
    v.index_bits = bits;
    v.entry_bytes = bytes;
    v.dual = dual;
    v.may_be_pte = pte;
    v.table_align = align;
    return v;
  };
  switch (chip.mmu) {
    case F::Nv50:
      l.va_bits = 40;
      l.levels[0] = level(29, 11, 8);
      l.levels[1] = level(12, 17, 8);
      l.big = level(16, 13, 8);
      l.count = 2;
      l.big_page_bytes = 64 * 1024;
      break;
    case F::Gf100:
      if (big_page_bytes == 128 * 1024) {
        l.levels[0] = level(27, 13, 8, true);
        l.levels[1] = level(12, 15, 8);
        l.big = level(17, 10, 8);
      } else if (big_page_bytes == 64 * 1024) {
        l.levels[0] = level(26, 14, 8, true);
        l.levels[1] = level(12, 14, 8);
        l.big = level(16, 10, 8);
      } else [[unlikely]] {
        return false;
      }
      l.va_bits = 40;
      l.count = 2;
      l.big_page_bytes = big_page_bytes;
      break;
    case F::Ver2:
      l.va_bits = 49;
      l.levels[0] = level(47, 2, 8);
      l.levels[1] = level(38, 9, 8);
      l.levels[2] = level(29, 9, 8);
      l.levels[3] = level(21, 8, 16, true, true);
      l.levels[4] = level(12, 9, 8);
      l.big = level(16, 5, 8, false, false, 0x100);
      l.count = 5;
      l.big_page_bytes = 64 * 1024;
      break;
    case F::Ver3:
      l.va_bits = 57;
      l.levels[0] = level(56, 1, 8);
      l.levels[1] = level(47, 9, 8);
      l.levels[2] = level(38, 9, 8);
      l.levels[3] = level(29, 9, 8);
      l.levels[4] = level(21, 8, 16, true, true);
      l.levels[5] = level(12, 9, 8);
      l.big = level(16, 5, 8, false, false, 0x100);
      l.count = 6;
      l.big_page_bytes = 64 * 1024;
      break;
    case F::None:
      return false;
  }
  *out = l;
  return true;
}

bool nvmf_nv50_page_table(const NvMemFifoChip& chip, uint8_t page_shift, uint8_t table_size, NvMemFifoLevel* out) {
  if (chip.mmu != F::Nv50 || table_size > 3) [[unlikely]] return false;
  if (page_shift != 12 && page_shift != 16 && !(page_shift == 14 && gt215_class(chip))) [[unlikely]] return false;
  // A full table covers the PDE's 512 MiB; the size field divides it by 4, 8 or 16.
  static constexpr uint8_t kShrink[4] = {0, 2, 3, 4};
  NvMemFifoLevel v;
  v.va_shift = page_shift;
  v.index_bits = static_cast<uint8_t>(29 - page_shift - kShrink[table_size]);
  v.entry_bytes = 8;
  *out = v;
  return true;
}

bool nvmf_kind_valid(const NvMemFifoChip& chip, uint8_t kind) { return kind_entry(chip, kind).has_value(); }

bool nvmf_kind_compressed(const NvMemFifoChip& chip, uint8_t kind) {
  if (chip.mmu == F::Nv50) return false;   // NV50 compression is the PTE's mode field, not the kind
  const Optional<uint8_t> entry = kind_entry(chip, kind);
  return entry.has_value() && entry.value() != kind;
}

NvMemFifoKindStatus nvmf_choose_kind(const NvMemFifoChip& chip, uint8_t kind, NvMemFifoAperture aperture, uint8_t page_shift,
                                     bool tags_allocated, uint8_t nv50_comp, NvMemFifoKindChoice* out) {
  *out = NvMemFifoKindChoice{};
  const Optional<uint8_t> entry = kind_entry(chip, kind);
  if (!entry.has_value()) [[unlikely]] return NvMemFifoKindStatus::Invalid;
  if (chip.mmu == F::Nv50) {
    if (is_system(aperture) && kind != 0 && chip.chipset == 0x50) [[unlikely]] return NvMemFifoKindStatus::SystemKindRefused;
    if (nv50_comp > 2) [[unlikely]] return NvMemFifoKindStatus::CompressionRefused;
    if (nv50_comp != 0 && (aperture != A::Vram || page_shift != 16 || chip.stolen_memory || !tags_allocated)) [[unlikely]] {
      return NvMemFifoKindStatus::CompressionRefused;
    }
    out->kind = kind;
    out->compressed = nv50_comp != 0;
    out->swizzle_class = entry.value();
    return NvMemFifoKindStatus::Ok;
  }
  if (nv50_comp != 0) [[unlikely]] return NvMemFifoKindStatus::CompressionRefused;
  const bool compressed = entry.value() != kind;
  const bool can_compress = aperture == A::Vram && page_shift >= 16 && tags_allocated;
  out->compressed = compressed && can_compress;
  out->kind = out->compressed ? kind : entry.value();
  return NvMemFifoKindStatus::Ok;
}

}  // namespace hardware::nv_memfifo
