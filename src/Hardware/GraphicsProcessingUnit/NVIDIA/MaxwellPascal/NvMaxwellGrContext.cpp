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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellGrContext.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoBits.hpp"

namespace hardware::nv_maxwell {

namespace {

enum class AttribScheme : uint8_t { Maxwell, Gp100, Gp102 };

constexpr AttribScheme scheme_of(const NvMaxwellChip& chip) {
  switch (chip.gr) {
    case NvMaxwellGr::Gm107:
    case NvMaxwellGr::Gm200:
    case NvMaxwellGr::Gm20b: return AttribScheme::Maxwell;
    case NvMaxwellGr::Gp100:
    case NvMaxwellGr::Gp10b: return AttribScheme::Gp100;   // GP10B shares GP100's constants (11.2) and setup (status file, decisions)
    case NvMaxwellGr::Gp102:
    case NvMaxwellGr::Gp104:
    case NvMaxwellGr::Gp107:
    case NvMaxwellGr::Gp108: return AttribScheme::Gp102;
  }
  return AttribScheme::Maxwell;
}

NvMaxwellStatus check_topology(const NvMaxwellGrTopology& t) {
  if (t.gpc_nr == 0 || t.gpc_nr > kMaxGpcs || t.tpc_total == 0 || t.tpc_total > kMaxTpcTotal || t.ppc_nr > kMaxPpcs ||
      t.ppc_tpc_max > kMaxTpcsPerGpc) [[unlikely]]
    return NvMaxwellStatus::BadTopology;
  for (uint32_t g = 0; g < t.gpc_nr; ++g) {
    for (uint32_t p = 0; p < t.ppc_nr; ++p) {
      if (t.ppc_tpc_nr[g][p] > t.ppc_tpc_max) [[unlikely]] return NvMaxwellStatus::BadTopology;
    }
  }
  return NvMaxwellStatus::Ok;
}

}  // namespace

NvMaxwellStatus nvmaxwell_gr_buffer_sizes(const NvMaxwellChip& chip, const NvMaxwellGrTopology& t, NvMaxwellGrBufferSizes* out) {
  if (!out) [[unlikely]] return NvMaxwellStatus::BadArgument;
  const NvMaxwellStatus s = check_topology(t);
  if (s != NvMaxwellStatus::Ok) [[unlikely]] return s;
  const NvMaxwellGrConstants& k = chip.gr_constants;
  uint64_t attrib = 0;
  switch (scheme_of(chip)) {
    case AttribScheme::Maxwell: attrib = 0x20ull * (uint64_t{k.attrib_nr_max} + k.alpha_nr_max) * t.tpc_total; break;
    case AttribScheme::Gp100: {
      const uint64_t units = uint64_t{k.alpha_nr_max} * t.tpc_total + uint64_t{t.gpc_nr} * k.attrib_nr_max * chip.ppc_per_gpc * t.ppc_tpc_max;
      attrib = (units * 0x20 + 128) & ~uint64_t{127};
      break;
    }
    case AttribScheme::Gp102: {
      const uint64_t units = uint64_t{k.alpha_nr_max} * t.tpc_total + uint64_t{t.gpc_nr} * k.gfxp_nr * chip.ppc_per_gpc * t.ppc_tpc_max;
      attrib = (units * 0x20 + 127) & ~uint64_t{127};
      break;
    }
  }
  // The largest topology (8 GPCs, 31 TPCs) stays far below 4 GiB with every chip's constants; the check keeps the narrowing honest.
  if (attrib == 0 || attrib > 0xffffffffull) [[unlikely]] return NvMaxwellStatus::BadTopology;
  out->page_pool = k.page_pool_bytes;
  out->bundle = k.bundle_cb_bytes;
  out->attrib = static_cast<uint32_t>(attrib);
  return NvMaxwellStatus::Ok;
}

NvMaxwellStatus nvmaxwell_gr_buffer_writes(const NvMaxwellChip& chip, const NvMaxwellGrTopology& t, const NvMaxwellGrBufferAddresses& va,
                                           const NvMaxwellGrBufferSizes& sizes, NvMaxwellRegWrites* out) {
  if (!out) [[unlikely]] return NvMaxwellStatus::BadArgument;
  NvMaxwellGrBufferSizes want;
  const NvMaxwellStatus s = nvmaxwell_gr_buffer_sizes(chip, t, &want);
  if (s != NvMaxwellStatus::Ok) [[unlikely]] return s;
  if (sizes.page_pool != want.page_pool || sizes.bundle != want.bundle || sizes.attrib != want.attrib) [[unlikely]]
    return NvMaxwellStatus::BadArgument;
  const bool aligned = (va.page_pool & (kGrPagePoolAlign - 1)) == 0 && (va.bundle & (kGrBundleAlign - 1)) == 0 &&
                       (va.attrib & (kGrAttribAlign - 1)) == 0;
  // A buffer must lie wholly below 2^40 (each size is far below 2^40, so the subtraction cannot wrap).
  const bool below = va.page_pool <= kGrBufferVaLimit - sizes.page_pool && va.bundle <= kGrBufferVaLimit - sizes.bundle &&
                     va.attrib <= kGrBufferVaLimit - sizes.attrib;
  if (!aligned || !below) [[unlikely]] return NvMaxwellStatus::BadArgument;

  const NvMaxwellGrConstants& k = chip.gr_constants;
  const bool pascal = chip.is_pascal();
  NvMaxwellRegWrites& w = *out;
  w.count = 0;
  w.overflow = false;

  // 1. Page pool.
  const uint32_t pp = static_cast<uint32_t>(va.page_pool >> 8);
  w.add(0x40800c, pp);
  w.add(0x408010, pascal ? 0x8007d800u : 0x80000000u);
  w.add(0x419004, pp);
  w.add(0x419008, 0);
  if (!pascal) {
    w.add(0x4064cc, 0x80000000u);
    w.add(0x418e30, 0x80000000u);
  }
  // 2. Bundle circular buffer.
  const uint32_t b = static_cast<uint32_t>(va.bundle >> 8);
  const uint32_t bn = sizes.bundle >> 8;
  w.add(0x408004, b);
  w.add(0x408008, 0x80000000u | bn);
  w.add(0x418e24, b);
  w.add(0x418e28, 0x80000000u | bn);
  const uint32_t depth = sizes.bundle / 0x20;
  const uint32_t gpm = k.bundle_min_gpm_fifo_depth < depth ? k.bundle_min_gpm_fifo_depth : depth;
  w.add(0x4064c8, gpm << 16 | k.bundle_token_limit);
  // 3. Attribute circular buffer.
  const uint32_t a = static_cast<uint32_t>(va.attrib >> 12);
  w.add(0x418810, 0x80000000u | a);
  w.add(0x419848, 0x10000000u | a);
  w.add(0x419c2c, 0x10000000u | a);
  if (pascal) {
    w.add(0x419b00, a);
    w.add(0x419b04, 0x80000000u | (sizes.attrib >> 7));
  }
  // 4. Attribute setup. n runs over every GPC / PPC pair, absent PPCs included.
  const AttribScheme scheme = scheme_of(chip);
  const uint32_t ppc_nr = t.ppc_nr;
  if (scheme == AttribScheme::Maxwell) {
    w.add(0x405830, k.attrib_nr << 16 | k.alpha_nr);
    w.add(0x4064c4, (k.alpha_nr / 4) << 16 | 0xffffu);
    uint32_t bo = 0, ao = k.attrib_nr_max * t.tpc_total;
    for (uint32_t g = 0; g < t.gpc_nr; ++g) {
      for (uint32_t p = 0; p < ppc_nr; ++p) {
        if (!t.ppc_present(g, p)) continue;
        const uint32_t n = g * ppc_nr + p;
        const uint32_t as = k.alpha_nr * t.ppc_tpc_nr[g][p];
        const uint32_t bs = k.attrib_nr * t.ppc_tpc_nr[g][p];
        w.add(reg::ppc_unit(g, p, 0xc0), bs);
        w.add(reg::ppc_unit(g, p, 0xf4), bo);
        bo += k.attrib_nr_max * t.ppc_tpc_nr[g][p];
        w.add(reg::ppc_unit(g, p, 0xe4), as);
        w.add(reg::ppc_unit(g, p, 0xf8), ao);
        ao += k.alpha_nr_max * t.ppc_tpc_nr[g][p];
        w.add(0x418ea0 + 4 * n, (bs / 3) << 16 | bs);
      }
    }
  } else {
    const bool gfxp = scheme == AttribScheme::Gp102;
    w.add(0x405830, k.attrib_nr);
    w.add(0x40585c, k.alpha_nr);
    w.add(0x4064c4, (k.alpha_nr / 4) << 16 | 0xffffu);
    uint32_t ao = 0, bo = k.alpha_nr_max * t.tpc_total;
    const uint32_t bs = k.attrib_nr * t.ppc_tpc_max;
    const uint32_t gs = k.gfxp_nr * t.ppc_tpc_max;
    for (uint32_t g = 0; g < t.gpc_nr; ++g) {
      for (uint32_t p = 0; p < ppc_nr; ++p) {
        if (!t.ppc_present(g, p)) continue;
        const uint32_t n = g * ppc_nr + p;
        const uint32_t as = k.alpha_nr * t.ppc_tpc_nr[g][p];
        if (gfxp) {
          w.add(reg::ppc_unit(g, p, 0xc0), gs);
          w.add(reg::gpc_unit(g, 0xc44 + 4 * p), bs);
        } else {
          w.add(reg::ppc_unit(g, p, 0xc0), bs);
        }
        w.add(reg::ppc_unit(g, p, 0xf4), bo);
        w.add(reg::ppc_unit(g, p, 0xf0), bs);
        bo += gfxp ? gs : k.attrib_nr_max * t.ppc_tpc_max;
        w.add(reg::ppc_unit(g, p, 0xe4), as);
        w.add(reg::ppc_unit(g, p, 0xf8), ao);
        ao += k.alpha_nr_max * t.ppc_tpc_nr[g][p];
        w.add(0x418ea0 + 4 * n, bs);
      }
    }
    if (gfxp) {
      w.add(0x4181e4, 0x100);
      w.add(0x41befc, 0x100);
    } else {
      w.add(0x418eec, 0);
      w.add(0x41befc, 0);
    }
  }
  if (w.overflow) [[unlikely]] return NvMaxwellStatus::OutOfMemory;
  return NvMaxwellStatus::Ok;
}

NvMaxwellStatus NvMaxwellPatchList::add(uint32_t address, uint32_t value) {
  if (count_ >= capacity()) [[unlikely]] return NvMaxwellStatus::OutOfMemory;
  const uint64_t at = uint64_t{count_} * 8;
  if (!nv_memfifo::nvmf_store32(buffer_, at, address) || !nv_memfifo::nvmf_store32(buffer_, at + 4, value)) [[unlikely]]
    return NvMaxwellStatus::OutOfMemory;
  ++count_;
  return NvMaxwellStatus::Ok;
}

NvMaxwellStatus NvMaxwellPatchList::add(const NvMaxwellRegWrites& writes) {
  if (writes.overflow) [[unlikely]] return NvMaxwellStatus::OutOfMemory;
  for (const NvMaxwellRegWrite& x : writes.view()) {
    if (x.mask != 0xffffffffu || (x.offset & 3u) != 0) [[unlikely]] return NvMaxwellStatus::BadArgument;
  }
  if (writes.count > capacity() - count_) [[unlikely]] return NvMaxwellStatus::OutOfMemory;
  for (const NvMaxwellRegWrite& x : writes.view()) {
    const NvMaxwellStatus s = add(x.offset, x.value);
    if (s != NvMaxwellStatus::Ok) [[unlikely]] return s;
  }
  return NvMaxwellStatus::Ok;
}

NvMaxwellStatus nvmaxwell_gr_context_header(ByteView context, const NvMaxwellGrContextParams& params) {
  if (context.size() < kGrContextHeaderBytes || params.patch_va >= kGrBufferVaLimit) [[unlikely]] return NvMaxwellStatus::BadArgument;
  bool ok = true;
  if (params.nouveau_firmware) {
    if ((params.patch_va & 0xff) != 0) [[unlikely]] return NvMaxwellStatus::BadArgument;
    ok &= nv_memfifo::nvmf_store32(context, 0x00, params.patch_count);
    ok &= nv_memfifo::nvmf_store32(context, 0x04, static_cast<uint32_t>(params.patch_va >> 8));
  } else {
    struct Word {
      uint32_t offset, value;
    };
    const Word words[] = {{0x10, params.patch_count},
                          {0x14, static_cast<uint32_t>(params.patch_va)},
                          {0x18, static_cast<uint32_t>(params.patch_va >> 32)},
                          {0x1c, 1},
                          {0x20, 0},
                          {0x28, 0},
                          {0x2c, 0},
                          {0xf4, 0},
                          {0xf8, 0}};
    for (const Word& word : words) ok &= nv_memfifo::nvmf_store32(context, word.offset, word.value);
  }
  // Every offset lies inside the 256-byte header checked above.
  return ok ? NvMaxwellStatus::Ok : NvMaxwellStatus::BadArgument;
}

NvMaxwellStatus nvmaxwell_gr_context_from_golden(ConstByteView golden, ByteView context, const NvMaxwellGrContextParams& params) {
  if (golden.size() < kGrContextHeaderBytes || golden.size() > context.size()) [[unlikely]] return NvMaxwellStatus::BadArgument;
  if (params.patch_va >= kGrBufferVaLimit || (params.nouveau_firmware && (params.patch_va & 0xff) != 0)) [[unlikely]]
    return NvMaxwellStatus::BadArgument;
  if (!params.nouveau_firmware) {
    uint32_t magic = 0;
    if (!nv_memfifo::nvmf_load32(golden, kGrContextMagicOffset, &magic) || magic != kGrContextMagic) [[unlikely]]
      return NvMaxwellStatus::BadFirmware;
  }
  if (!context.first(golden.size()).copy_from(golden)) [[unlikely]] return NvMaxwellStatus::BadArgument;
  return nvmaxwell_gr_context_header(context, params);
}

NvMaxwellStatus nvmaxwell_gr_bind_context(ByteView instance, uint64_t context_va) {
  if ((context_va & 0xfffu) != 0 || context_va >= kGrBufferVaLimit || instance.size() < kInstanceGrContextHigh + 4) [[unlikely]]
    return NvMaxwellStatus::BadArgument;
  const uint32_t low = static_cast<uint32_t>(context_va) | kInstanceGrContextVirtualWfi;
  const uint32_t high = static_cast<uint32_t>(context_va >> 32) & 0xffu;
  const bool ok = nv_memfifo::nvmf_store32(instance, kInstanceGrContextLow, low) && nv_memfifo::nvmf_store32(instance, kInstanceGrContextHigh, high);
  return ok ? NvMaxwellStatus::Ok : NvMaxwellStatus::BadArgument;
}

NvMaxwellStatus nvmaxwell_gr_unbind_context(ByteView instance) {
  if (instance.size() < kInstanceGrContextHigh + 4) [[unlikely]] return NvMaxwellStatus::BadArgument;
  const bool ok = nv_memfifo::nvmf_store32(instance, kInstanceGrContextLow, 0) && nv_memfifo::nvmf_store32(instance, kInstanceGrContextHigh, 0);
  return ok ? NvMaxwellStatus::Ok : NvMaxwellStatus::BadArgument;
}

}  // namespace hardware::nv_maxwell
