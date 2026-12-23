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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoVram.hpp"

namespace hardware::nv_memfifo {

namespace {

using G = NvMemFifoGeneration;
using S = NvMemFifoVramStatus;
using T = NvMemFifoRamType;

constexpr uint32_t kAllOnes = 0xffffffffu;
constexpr uint64_t kMiB = 1024 * 1024;

// Upper-heap base of mixed-memory boards (9.1 step 5).
constexpr uint64_t kGf100Upper = 0x0200000000ull;
constexpr uint64_t kGm107Upper = 0x1000000000ull;

void set_single_heap(NvMemFifoVram& v, uint64_t start, uint64_t end) {
  v.heaps[0] = NvMemFifoHeap{start, end - start, true, true};
  v.heap_count = 1;
}

// NV04/NV05 (9.1).
S detect_nv04(driver::IRegisterSpace& bar0, NvMemFifoVram& v) {
  const uint32_t boot0 = bar0.read32(kNvmfPfbBoot0);
  if (boot0 == kAllOnes) [[unlikely]] return S::Dead;
  if (boot0 & 0x100) {
    v.size = (((boot0 >> 12) & 0xf) * 2 + 2) * kMiB;
  } else {
    static constexpr uint64_t kSizes[4] = {32 * kMiB, 4 * kMiB, 8 * kMiB, 16 * kMiB};
    v.size = kSizes[boot0 & 3];
  }
  v.type = (boot0 & 0x38) <= 0x10 ? T::Sgram : T::Sdram;
  v.width_128 = (boot0 & 4) != 0;
  v.partitions = 1;
  set_single_heap(v, 0, v.size);
  return S::Ok;
}

// The NV10-NV4x type registers, by chip class (9.1).
T nv10_type(uint16_t c, driver::IRegisterSpace& bar0, uint32_t cfg0) {
  if (c == 0x10 || c == 0x11 || c == 0x15 || c == 0x17 || c == 0x18) return (cfg0 & 1) ? T::Ddr1 : T::Sdram;
  if (c == 0x4e) return T::Unknown;   // C51: nouveau leaves it unknown (stolen system memory)
  if (c == 0x49 || c == 0x4b) {
    static constexpr T kNv49[4] = {T::Ddr1, T::Ddr2, T::Gddr3, T::Unknown};
    return kNv49[bar0.read32(kNvmfNv49RamType) & 3];
  }
  const bool nv44_type = c == 0x41 || c == 0x42 || c == 0x43 || c == 0x44 || c == 0x46 || c == 0x4a || c == 0x4c || c == 0x63 ||
                         c == 0x67 || c == 0x68;
  if (nv44_type) {
    const uint32_t r = bar0.read32(kNvmfNv41RamType);
    if (r & 4) return T::Gddr3;
    if (r & 2) return T::Ddr2;
    if (r & 1) return T::Ddr1;
    return T::Unknown;
  }
  // NV20-NV3x and the NV40 class (0x40, 0x45, 0x47, 0x48): 0x001218 [9:8]; 3 is GDDR2 on the NV20 class and DDR2 on NV40.
  const uint32_t field = (bar0.read32(kNvmfNv20RamType) >> 8) & 3;
  static constexpr T kNv20[4] = {T::Sdram, T::Ddr1, T::Gddr3, T::Gddr2};
  static constexpr T kNv40[4] = {T::Sdram, T::Ddr1, T::Gddr3, T::Ddr2};
  return c >= 0x40 ? kNv40[field] : kNv20[field];
}

// NV10-NV4x, NV1A/NV1F included (9.1).
S detect_nv10(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, const NvMemFifoVramInputs& inputs, NvMemFifoVram& v) {
  if (chip.host_bridge_vram) {
    if (!inputs.host_bridge_config.has_value()) [[unlikely]] return S::NeedHostBridge;
    v.size = nvmf_host_bridge_stolen_bytes(chip.chipset, inputs.host_bridge_config.value());
    v.type = T::Stolen;
    set_single_heap(v, 0, v.size);
    return S::Ok;
  }
  const uint32_t cstatus = bar0.read32(kNvmfPfbCstatus);
  if (cstatus == kAllOnes) [[unlikely]] return S::Dead;
  v.size = cstatus & 0xff000000u;
  if (v.size == 0) [[unlikely]] return S::BadValue;
  const uint32_t cfg0 = bar0.read32(kNvmfPfbCfg0);
  v.partitions = (cfg0 & 3) + 1;
  v.type = nv10_type(chip.chipset, bar0, cfg0);
  set_single_heap(v, 0, v.size);
  return S::Ok;
}

void read_strap(driver::IRegisterSpace& bar0, NvMemFifoVram& v) {
  v.ram_strap = static_cast<uint8_t>((bar0.read32(kNvmfStrap) >> 2) & 0xf);
  v.has_ram_strap = true;
}

// The NV50-onward heap: the first 256 KiB and the last 1 MiB stay reserved (7.1 step 2).
S nv50_style_heap(NvMemFifoVram& v) {
  if (v.size <= kNvmfVgaReserve + kNvmfVbiosReserve) [[unlikely]] return S::BadValue;
  set_single_heap(v, kNvmfVgaReserve, v.size - kNvmfVbiosReserve);
  return S::Ok;
}

// MCP77/MCP79/MCP89 stolen memory (9.1).
S detect_mcp77(driver::IRegisterSpace& bar0, NvMemFifoVram& v) {
  const uint32_t base = bar0.read32(kNvmfStolenBase);
  const uint32_t size = bar0.read32(kNvmfStolenSize);
  if (base == kAllOnes || size == kAllOnes) [[unlikely]] return S::Dead;
  v.stolen_base = uint64_t{base} << 12;
  v.size = uint64_t{size} << 12;
  v.type = T::Stolen;
  const uint64_t tail = kNvmfVbiosReserve + kNvmfMcpPollerBytes;
  if (v.size <= kNvmfVgaReserve + tail) [[unlikely]] return S::BadValue;
  v.poller_base = v.size - tail;
  set_single_heap(v, kNvmfVgaReserve, v.poller_base);
  read_strap(bar0, v);
  return S::Ok;
}

// NV50-GT21x (9.1 steps 1-5).
S detect_nv50(driver::IRegisterSpace& bar0, NvMemFifoVram& v) {
  const uint32_t cstatus = bar0.read32(kNvmfPfbCstatus);
  if (cstatus == kAllOnes) [[unlikely]] return S::Dead;
  v.size = (uint64_t{cstatus & 0xff} << 32) | (cstatus & 0xffffff00u);
  const uint32_t type = bar0.read32(kNvmfNv50RamType) & 7;
  static constexpr T kTypes[8] = {T::Ddr1, T::Ddr2, T::Gddr3, T::Gddr4, T::Gddr5, T::Unknown, T::Unknown, T::Unknown};
  v.type = kTypes[type];
  v.ddr3_possible = type == 1;
  v.partition_mask = (bar0.read32(kNvmfPbusUnits) >> 16) & 0xff;
  v.partitions = static_cast<uint32_t>(__builtin_popcount(v.partition_mask));
  const uint32_t cfg0 = bar0.read32(kNvmfPfbCfg0);
  const uint32_t cfg1 = bar0.read32(kNvmfPfbCfg1);
  v.ranks = (cfg0 & 4) ? 2 : 1;
  if (v.partitions == 0) [[unlikely]] return S::BadValue;
  const uint64_t colbits = (cfg1 >> 12) & 0xf;
  const uint64_t rowbits_a = ((cfg1 >> 16) & 0xf) + 8;
  const uint64_t rowbits_b = ((cfg1 >> 20) & 0xf) + 8;
  const uint64_t banks = uint64_t{1} << (((cfg1 >> 24) & 3) + 2);
  // At most 8 partitions x 32 banks x 2^15 x 8 = 2^26: no overflow, and shifting by at most 23 stays below 2^49.
  const uint64_t rowsize = v.partitions * banks * (uint64_t{1} << colbits) * 8;
  v.predicted_size = rowsize << rowbits_a;
  if (cfg0 & 4) v.predicted_size += rowsize << rowbits_b;
  v.rblock = (bar0.read32(kNvmfPfbRblockMode) & 1) ? rowsize * 3 : rowsize;
  read_strap(bar0, v);
  return nv50_style_heap(v);
}

enum class FbpRule : uint8_t { Gf100, Gf108, Gm200 };

// GF100-GP100 per-FBP sizing (9.1 steps 1-5). The rule each chip uses: the document names GF100, GF108-GK1xx, GM200 and GP100; nouveau's
// chip table puts GF108 (0xc1) alone on the GF108 rule among the Fermis (status file, open gaps).
S detect_fbp(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, NvMemFifoVram& v) {
  const uint16_t c = chip.chipset;
  FbpRule rule = FbpRule::Gf108;
  if (chip.generation == G::Fermi && c != 0xc1) rule = FbpRule::Gf100;
  if ((c >= 0x120 && c <= 0x12a) || c == 0x130) rule = FbpRule::Gm200;
  const bool gm107_mask = c >= 0x117;
  const uint32_t fbpa_size_base = c == 0x130 ? kNvmfGp100FbpaSize : kNvmfGf100FbpaSize;
  const uint32_t fbpa_size_stride = c == 0x130 ? 0x4000 : 0x1000;

  const uint32_t fbps = bar0.read32(kNvmfFbpCount);
  if (fbps == kAllOnes) [[unlikely]] return S::Dead;
  if (fbps == 0 || fbps > 32) [[unlikely]] return S::BadValue;
  const uint32_t fbpa_disabled = bar0.read32(gm107_mask ? kNvmfGm107FbpaDisable : kNvmfGf100FbpaDisable);

  uint32_t fbpas_per_fbp = 1;
  uint32_t ltcs_per_fbp = 1;
  uint32_t fbp_disabled = 0;
  if (rule == FbpRule::Gf108) {
    const uint32_t total_fbpas = bar0.read32(kNvmfFbpaCount);
    if (total_fbpas == kAllOnes) [[unlikely]] return S::Dead;
    fbpas_per_fbp = total_fbpas / fbps;
  } else if (rule == FbpRule::Gm200) {
    fbpas_per_fbp = bar0.read32(kNvmfGm200FbpasPerFbp);
    ltcs_per_fbp = bar0.read32(kNvmfGm200LtcsPerFbp);
    fbp_disabled = bar0.read32(kNvmfGm200FbpDisable);
    if (fbpas_per_fbp == kAllOnes || ltcs_per_fbp == kAllOnes) [[unlikely]] return S::Dead;
    if (ltcs_per_fbp == 0 || ltcs_per_fbp > 31) [[unlikely]] return S::BadValue;
  }
  // The disabled masks have one bit per FBPA: every FBPA index must fit in them.
  if (fbpas_per_fbp == 0 || fbpas_per_fbp > 32 || uint64_t{fbps} * fbpas_per_fbp > 32) [[unlikely]] return S::BadValue;

  uint64_t total = 0;
  uint64_t lcomm = ~uint64_t{0};
  uint32_t ltcn = 0;
  uint32_t with_memory = 0;
  for (uint32_t fbp = 0; fbp < fbps; ++fbp) {
    uint64_t mib = 0;
    uint32_t ltcs = 0;
    if (rule == FbpRule::Gf100) {
      if (!(fbpa_disabled & (1u << fbp))) {
        const uint32_t size = bar0.read32(fbpa_size_base + fbpa_size_stride * fbp);
        if (size == kAllOnes) [[unlikely]] return S::Dead;
        mib = size;
        ltcs = 1;
      }
    } else {
      if (rule == FbpRule::Gm200 && (fbp_disabled & (1u << fbp))) continue;
      for (uint32_t i = 0; i < fbpas_per_fbp; ++i) {
        const uint32_t fbpa = fbp * fbpas_per_fbp + i;
        if (fbpa_disabled & (1u << fbpa)) continue;
        const uint32_t size = bar0.read32(fbpa_size_base + fbpa_size_stride * fbpa);
        if (size == kAllOnes) [[unlikely]] return S::Dead;
        mib += size;
      }
      if (rule == FbpRule::Gm200) {
        const uint32_t ltc_off = bar0.read32(kNvmfGm200LtcDisable + 4 * fbp);
        ltcs = static_cast<uint32_t>(__builtin_popcount(~ltc_off & ((1u << ltcs_per_fbp) - 1)));
      } else {
        ltcs = 1;
      }
    }
    if (mib == 0) continue;
    if (ltcs == 0) [[unlikely]] return S::BadValue;   // memory behind an FBP whose every L2 slice is off
    const uint64_t per_ltc = (mib / ltcs) * kMiB;
    lcomm = per_ltc < lcomm ? per_ltc : lcomm;
    total += mib * kMiB;
    ltcn += ltcs;
    ++with_memory;
  }
  if (total == 0) [[unlikely]] return S::BadValue;
  v.fbps = with_memory;
  v.ltcs = ltcn;
  v.size = total;
  v.lower = lcomm * ltcn;
  v.type = T::FromVbios;
  read_strap(bar0, v);
  if (v.lower == total) return nv50_style_heap(v);

  // Mixed memory: the lower part from 256 KiB; the rest at lcomm + upper, less 1 MiB, without compression or scanout.
  v.mixed = true;
  const uint64_t upper = total - v.lower;
  if (v.lower <= kNvmfVgaReserve || upper <= kNvmfVbiosReserve) [[unlikely]] return S::BadValue;
  const uint64_t upper_base = lcomm + (c >= 0x117 ? kGm107Upper : kGf100Upper);
  v.heaps[0] = NvMemFifoHeap{kNvmfVgaReserve, v.lower - kNvmfVgaReserve, true, true};
  v.heaps[1] = NvMemFifoHeap{upper_base, upper - kNvmfVbiosReserve, false, false};
  v.heap_count = 2;
  return S::Ok;
}

// GP102-TU10x and GA100: 0x100ce0 (5.2).
S detect_local_range(driver::IRegisterSpace& bar0, NvMemFifoVram& v) {
  const uint32_t r = bar0.read32(kNvmfLocalMemoryRange);
  if (r == kAllOnes) [[unlikely]] return S::Dead;
  const uint64_t magnitude = (r >> 4) & 0x3f;
  const uint64_t scale = r & 0xf;
  v.size = magnitude << (scale + 20);   // at most 63 << 35
  if (r & (1u << 30)) v.size = v.size / 16 * 15;
  v.type = T::FromVbios;
  read_strap(bar0, v);
  return nv50_style_heap(v);
}

// GA102 and later: 0x1183a4 in MiB.
S detect_ga102(driver::IRegisterSpace& bar0, NvMemFifoVram& v) {
  const uint32_t r = bar0.read32(kNvmfGa102LocalMemorySize);
  if (r == kAllOnes) [[unlikely]] return S::Dead;
  v.size = uint64_t{r} * kMiB;
  v.type = T::FromVbios;
  read_strap(bar0, v);
  return nv50_style_heap(v);
}

}  // namespace

const char* nvmf_ram_type_name(NvMemFifoRamType type) {
  switch (type) {
    case T::Unknown: return "unknown";
    case T::Sgram: return "SGRAM";
    case T::Sdram: return "SDRAM";
    case T::Ddr1: return "DDR1";
    case T::Ddr2: return "DDR2";
    case T::Gddr2: return "GDDR2";
    case T::Gddr3: return "GDDR3";
    case T::Gddr4: return "GDDR4";
    case T::Gddr5: return "GDDR5";
    case T::Stolen: return "stolen system memory";
    case T::FromVbios: return "from the VBIOS memory table";
  }
  return "unknown";
}

const char* nvmf_vram_status_name(NvMemFifoVramStatus status) {
  switch (status) {
    case S::Ok: return "ok";
    case S::UnknownChip: return "unknown chip";
    case S::NoVram: return "no VRAM";
    case S::NeedHostBridge: return "host bridge configuration needed";
    case S::Dead: return "GPU reads all-ones";
    case S::BadValue: return "registers describe no usable memory";
  }
  return "unknown";
}

uint64_t nvmf_host_bridge_stolen_bytes(uint16_t chipset, uint32_t config_value) {
  if (chipset == 0x1a) return (((config_value >> 6) & 31) + 1) * kMiB;    // register 0x7c
  if (chipset == 0x1f) return (((config_value >> 4) & 127) + 1) * kMiB;   // register 0x84
  return 0;
}

NvMemFifoVramStatus nvmf_detect_vram(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, const NvMemFifoVramInputs& inputs,
                                     NvMemFifoVram* out) {
  NvMemFifoVram v;
  *out = v;
  if (!chip.known()) [[unlikely]] return S::UnknownChip;
  if (chip.tegra) [[unlikely]] return S::NoVram;
  S status = S::BadValue;
  const uint16_t c = chip.chipset;
  switch (chip.generation) {
    case G::Nv04: status = detect_nv04(bar0, v); break;
    case G::Nv10: case G::Nv17: case G::Nv40: status = detect_nv10(chip, bar0, inputs, v); break;
    case G::Nv50: case G::G84: status = chip.stolen_memory ? detect_mcp77(bar0, v) : detect_nv50(bar0, v); break;
    case G::Fermi: case G::Kepler: case G::Maxwell: status = detect_fbp(chip, bar0, v); break;
    case G::Pascal: status = c == 0x130 ? detect_fbp(chip, bar0, v) : detect_local_range(bar0, v); break;
    case G::Volta: case G::Turing: status = detect_local_range(bar0, v); break;
    case G::Ampere: status = c == 0x170 ? detect_local_range(bar0, v) : detect_ga102(bar0, v); break;
    case G::Hopper: case G::Blackwell: status = detect_ga102(bar0, v); break;
    case G::Unknown: return S::UnknownChip;
  }
  if (status != S::Ok) [[unlikely]] return status;
  if (v.size == 0) [[unlikely]] return S::BadValue;
  *out = v;
  return S::Ok;
}

bool nvmf_program_niso_pollers(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, const NvMemFifoVram& vram) {
  if (!(chip.stolen_memory && (chip.generation == G::G84))) [[unlikely]] return false;
  if (vram.type != T::Stolen || vram.size < kNvmfVbiosReserve + kNvmfMcpPollerBytes || vram.poller_base != vram.size - kNvmfVbiosReserve - kNvmfMcpPollerBytes) [[unlikely]] {
    return false;
  }
  // Each value is the distance of a 32-byte poller slot from the end of stolen memory, in 32-byte units, minus 1 (5.2).
  const uint64_t end = vram.size;
  bar0.write32(kNvmfPollerDniso, static_cast<uint32_t>(((end - vram.poller_base) >> 5) - 1));
  bar0.set_bits32(kNvmfPollerCfg, 1u << 0);
  bar0.write32(kNvmfPollerHostnb, static_cast<uint32_t>(((end - (vram.poller_base + 0x20)) >> 5) - 1));
  bar0.set_bits32(kNvmfPollerCfg, 1u << 1);
  bar0.write32(kNvmfPollerFlush, static_cast<uint32_t>(((end - (vram.poller_base + 0x40)) >> 5) - 1));
  bar0.set_bits32(kNvmfPollerCfg, 1u << 16);
  return true;
}

// ---- NvMemFifoVramAllocator ----

bool NvMemFifoVramAllocator::initialize(const NvMemFifoChip& chip, const NvMemFifoVram& vram) {
  heap_count_ = 0;
  owners_.clear();
  nv50_ = false;
  rblock_ = 0;
  if (vram.heap_count == 0 || vram.heap_count > 2) [[unlikely]] return false;
  for (uint8_t i = 0; i < vram.heap_count; ++i) {
    const NvMemFifoHeap& h = vram.heaps[i];
    if (h.bytes == 0 || (h.start | h.bytes) % kNvmfVramUnit != 0 || h.bytes > ~uint64_t{0} - h.start) [[unlikely]] return false;
    heaps_[i].range = h;
    if (!heaps_[i].space[0].reset(h.start, h.bytes)) [[unlikely]] return false;
  }
  if (chip.mmu == NvMemFifoMmuFormat::Nv50 && vram.rblock != 0) {
    // One owner byte per rblock up to the end of heap 0 (rblocks count from physical address 0).
    const NvMemFifoHeap& h = vram.heaps[0];
    const uint64_t count = (h.end() + vram.rblock - 1) / vram.rblock;
    if (!owners_.put_zeros(count)) [[unlikely]] return false;
    if (!heaps_[0].space[1].reset(h.start, h.bytes)) [[unlikely]] return false;
    nv50_ = true;
    rblock_ = vram.rblock;
  }
  heap_count_ = vram.heap_count;
  return true;
}

bool NvMemFifoVramAllocator::reserve(uint64_t start, uint64_t bytes) {
  if (bytes == 0 || bytes > ~uint64_t{0} - start) [[unlikely]] return false;
  for (uint8_t i = 0; i < heap_count_; ++i) {
    Heap& heap = heaps_[i];
    if (start < heap.range.start || start + bytes > heap.range.end()) continue;
    if (!(nv50_ && i == 0)) return heap.space[0].reserve(start, bytes);
    // Whole rblocks, clipped to the heap, out of both class allocators; they then belong to no class (owner 3).
    const uint64_t first = start / rblock_;
    const uint64_t last = (start + bytes - 1) / rblock_;
    ByteView owners = owners_.writable_view();
    for (uint64_t r = first; r <= last; ++r) {
      if (owners[r] != 0) [[unlikely]] return false;
    }
    uint64_t from = first * rblock_;
    uint64_t to = (last + 1) * rblock_;
    from = from < heap.range.start ? heap.range.start : from;
    to = to > heap.range.end() ? heap.range.end() : to;
    if (!heap.space[0].reserve(from, to - from)) [[unlikely]] return false;
    if (!heap.space[1].reserve(from, to - from)) [[unlikely]] return false;   // cannot fail: unowned rblocks are free in both
    for (uint64_t r = first; r <= last; ++r) owners[r] = 3;
    return true;
  }
  return false;
}

bool NvMemFifoVramAllocator::claim_rblocks(Heap& heap, uint8_t cls, uint64_t address, uint64_t bytes) {
  ByteView owners = owners_.writable_view();
  RangeAllocator<kRecords>& other = heap.space[cls == 1 ? 1 : 0];
  const uint64_t first = address / rblock_;
  const uint64_t last = (address + bytes - 1) / rblock_;
  for (uint64_t r = first; r <= last; ++r) {
    if (owners[r] == cls) continue;
    if (owners[r] != 0) [[unlikely]] return false;   // the other class's rblocks are reserved in this class's allocator
    uint64_t from = r * rblock_;
    uint64_t to = from + rblock_;
    from = from < heap.range.start ? heap.range.start : from;
    to = to > heap.range.end() ? heap.range.end() : to;
    if (!other.reserve(from, to - from)) [[unlikely]] return false;
    owners[r] = cls;
  }
  return true;
}

void NvMemFifoVramAllocator::reset_classes(Heap& heap) {
  ByteView owners = owners_.writable_view();
  if (!heap.space[0].reset(heap.range.start, heap.range.bytes) || !heap.space[1].reset(heap.range.start, heap.range.bytes)) [[unlikely]] return;
  // Keep the explicit reservations (owner 3): reserve each run of them again.
  uint64_t r = 0;
  while (r < owners.size()) {
    if (owners[r] != 3) {
      owners[r] = 0;
      ++r;
      continue;
    }
    uint64_t end = r;
    while (end < owners.size() && owners[end] == 3) ++end;
    uint64_t from = r * rblock_;
    uint64_t to = end * rblock_;
    from = from < heap.range.start ? heap.range.start : from;
    to = to > heap.range.end() ? heap.range.end() : to;
    if (to > from) {
      (void)heap.space[0].reserve(from, to - from);   // was reserved before: the space is free again after the reset
      (void)heap.space[1].reserve(from, to - from);
    }
    r = end;
  }
}

Optional<NvMemFifoVramBlock> NvMemFifoVramAllocator::allocate_in(uint8_t index, const NvMemFifoVramRequest& request, uint64_t bytes,
                                                                 uint64_t align) {
  Heap& heap = heaps_[index];
  if (request.compressed && !heap.range.compressible) return {};
  if (request.scanout && !heap.range.scanout) return {};
  if (!(nv50_ && index == 0)) {
    const Optional<uint64_t> at = heap.space[0].allocate(bytes, align);
    if (!at.has_value()) return {};
    return NvMemFifoVramBlock{at.value(), bytes, index};
  }
  const uint8_t cls = request.swizzle_class == 0 ? 1 : request.swizzle_class;
  RangeAllocator<kRecords>& space = heap.space[cls - 1];
  const Optional<uint64_t> at = space.allocate(bytes, align);
  if (!at.has_value()) return {};
  if (!claim_rblocks(heap, cls, at.value(), bytes)) [[unlikely]] {
    (void)space.release(at.value());
    return {};
  }
  return NvMemFifoVramBlock{at.value(), bytes, index};
}

Optional<NvMemFifoVramBlock> NvMemFifoVramAllocator::allocate(const NvMemFifoVramRequest& request) {
  const uint64_t page = request.page_bytes;
  if (heap_count_ == 0 || request.bytes == 0 || page < kNvmfVramUnit || (page & (page - 1)) != 0) [[unlikely]] return {};
  if (request.swizzle_class > 2) [[unlikely]] return {};
  if (request.bytes > ~uint64_t{0} - (page - 1)) [[unlikely]] return {};
  const uint64_t bytes = (request.bytes + page - 1) & ~(page - 1);
  for (uint8_t i = 0; i < heap_count_; ++i) {
    const Optional<NvMemFifoVramBlock> block = allocate_in(i, request, bytes, page);
    if (block.has_value()) return block;
  }
  return {};
}

bool NvMemFifoVramAllocator::release(uint64_t address) {
  for (uint8_t i = 0; i < heap_count_; ++i) {
    Heap& heap = heaps_[i];
    if (address < heap.range.start || address >= heap.range.end()) continue;
    if (heap.space[0].release(address)) {
      if (nv50_ && i == 0 && heap.space[0].allocation_count() == 0 && heap.space[1].allocation_count() == 0) reset_classes(heap);
      return true;
    }
    if (nv50_ && i == 0 && heap.space[1].release(address)) {
      if (heap.space[0].allocation_count() == 0 && heap.space[1].allocation_count() == 0) reset_classes(heap);
      return true;
    }
    return false;
  }
  return false;
}

uint32_t NvMemFifoVramAllocator::allocation_count() const {
  uint32_t count = 0;
  for (uint8_t i = 0; i < heap_count_; ++i) {
    count += heaps_[i].space[0].allocation_count();
    if (nv50_ && i == 0) count += heaps_[i].space[1].allocation_count();
  }
  return count;
}

uint8_t NvMemFifoVramAllocator::rblock_owner(uint64_t address) const {
  if (!nv50_) return 0;
  const ConstByteView owners = owners_.view();
  const uint64_t r = address / rblock_;
  return r < owners.size() ? owners[r] : 0;
}

// ---- NvMemFifoTagAllocator ----

bool NvMemFifoTagAllocator::initialize(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, uint32_t tag_lines, uint64_t big_page_bytes) {
  scheme_ = NvMemFifoTagScheme::None;
  tags_ = 0;
  bytes_per_tag_ = 0;
  if (!chip.known()) [[unlikely]] return false;
  const G g = chip.generation;
  if ((g == G::Nv17 && chip.chipset >= 0x20) || g == G::Nv40 || ((g == G::Nv50 || g == G::G84) && !chip.stolen_memory)) {
    const uint32_t r = bar0.read32(kNvmfPfbZcompTags);
    if (r == kAllOnes) [[unlikely]] return false;
    tags_ = r == 0 ? 0 : r + 1;   // the register holds the count - 1; 0 means none
    if (g == G::Nv50 || g == G::G84) {
      scheme_ = NvMemFifoTagScheme::Nv50;
      bytes_per_tag_ = 64 * 1024;
    } else {
      scheme_ = NvMemFifoTagScheme::Zcomp;
    }
  } else if (g == G::Fermi || g == G::Kepler || g == G::Maxwell) {
    const bool gm20x = chip.chipset >= 0x120;
    if (!gm20x && big_page_bytes != 64 * 1024 && big_page_bytes != 128 * 1024) [[unlikely]] return false;
    scheme_ = NvMemFifoTagScheme::TagLine;
    tags_ = tag_lines;
    bytes_per_tag_ = (!gm20x && big_page_bytes == 64 * 1024) ? 64 * 1024 : 128 * 1024;
  } else {
    return true;   // no compression (pre-NV20, MCP7x, GP100+ without GSP-RM)
  }
  if (tags_ != 0 && !space_.reset(0, tags_)) [[unlikely]] return false;
  return true;
}

Optional<uint32_t> NvMemFifoTagAllocator::tags_for(uint64_t bytes, uint8_t comp_mode) const {
  if (bytes == 0 || bytes_per_tag_ == 0) [[unlikely]] return {};
  uint64_t units = bytes / bytes_per_tag_ + (bytes % bytes_per_tag_ != 0);
  if (scheme_ == NvMemFifoTagScheme::Nv50) {
    if (comp_mode != 1 && comp_mode != 2) [[unlikely]] return {};
    units *= comp_mode;
  }
  if (units > 0xffffffffu) [[unlikely]] return {};
  return static_cast<uint32_t>(units);
}

Optional<uint32_t> NvMemFifoTagAllocator::allocate(uint32_t count) {
  if (tags_ == 0 || count == 0) return {};
  const Optional<uint64_t> first = space_.allocate(count, 1);
  if (!first.has_value()) return {};
  return static_cast<uint32_t>(first.value());
}

bool NvMemFifoTagAllocator::release(uint32_t first) {
  if (tags_ == 0) [[unlikely]] return false;
  return space_.release(first);
}

}  // namespace hardware::nv_memfifo
