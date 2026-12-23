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

// PGRAPH unit counts and floorsweeping of the Kepler chips (docs/Hardware/Nvidia/NVE0Kepler.md 5.5, 7.5 "one-time discovery", 7.6,
// 11.2, 11.3, 11.6): GPCs, ROPs, TPCs per GPC and PPC TPC masks, the PBDMA count, the screen tile row offset, the tile-to-GPC map, the
// SM numbering, the zcull registers written at PGRAPH init, the floorsweep registers of the golden context, the global buffer sizes and
// the buffer and attribute-distribution registers of 11.2 and 11.3.
//
// The buffer and distribution registers are written through INvKeplerGrWriter, because the same values go once straight to the
// registers (golden context, 11.5 step 7.3) and once into each channel's mmio list (11.5, the list FECS applies when it first loads the
// context). NvKeplerDirectWriter and NvKeplerMmioList are the two sides.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerStatus.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::nv_kepler {

// This unit's limits. The largest Kepler part (GK110) has 5 GPCs of 3 TPCs and 6 ROPs. 0x405870 holds 8 GPCs of 4 bits; the ROP
// mapping of 11.6 step 3 has 32 tiles and its "shift until bit 4 is set" needs a TPC total below 32.
inline constexpr uint32_t kNvKeplerMaxGpcs = 8;
inline constexpr uint32_t kNvKeplerMaxTpcsPerGpc = 8;
inline constexpr uint32_t kNvKeplerMaxPpcsPerGpc = 2;
inline constexpr uint32_t kNvKeplerMaxRops = 8;
inline constexpr uint32_t kNvKeplerMaxTpcs = 31;
inline constexpr uint32_t kNvKeplerScreenTiles = 32;

// 5.5: the PGRAPH address helpers.
constexpr uint32_t nvk_gpc_bcast(uint32_t offset) { return 0x418000u + offset; }
constexpr uint32_t nvk_gpc(uint32_t g, uint32_t offset) { return 0x500000u + g * 0x8000u + offset; }
constexpr uint32_t nvk_ppc(uint32_t g, uint32_t p, uint32_t offset) { return 0x503000u + g * 0x8000u + p * 0x200u + offset; }
constexpr uint32_t nvk_tpc(uint32_t g, uint32_t t, uint32_t offset) { return 0x504000u + g * 0x8000u + t * 0x800u + offset; }
constexpr uint32_t nvk_rop(uint32_t r, uint32_t offset) { return 0x410000u + r * 0x400u + offset; }

struct NvKeplerSm {
  uint8_t gpc = 0, tpc = 0;
};

struct NvKeplerGrTopology {
  uint8_t gpcs = 0;                 // 0x409604 bits 4:0
  uint8_t rops = 0;                 // 0x409604 bits 20:16
  uint8_t ppcs_per_gpc = 1;         // the chip's ppc_nr (7.5)
  uint8_t tpc_max = 0;              // the largest TPC count of a GPC
  uint8_t tpc_total = 0;
  uint8_t tpcs[kNvKeplerMaxGpcs] = {};                                // GPC(g, 0x2608) bits 4:0
  uint8_t ppc_mask[kNvKeplerMaxGpcs][kNvKeplerMaxPpcsPerGpc] = {};    // GPC(g, 0x0c30 + p * 4): TPCs of the PPC; 0 = PPC absent
  uint8_t ppc_tpcs[kNvKeplerMaxGpcs][kNvKeplerMaxPpcsPerGpc] = {};    // popcount of the mask
  uint8_t row_offset = 0;           // 11.6 screen tile row offset
  uint8_t tile[kNvKeplerScreenTiles] = {};   // GPC of each screen tile; tiles at and after tpc_total are 0 (status file)
  uint8_t sm_count = 0;
  NvKeplerSm sm[kNvKeplerMaxTpcs] = {};      // SM n is TPC sm[n].tpc of GPC sm[n].gpc
};

// 7.5 discovery steps 1 and 2 (and 7.6): the counts read, then the row offset, the tile map and the SM numbering computed. DeviceLost
// for an all-ones 0x409604; BadState for no GPC, no TPC, a count above this unit's limits, or a PPC mask naming a TPC the GPC does not
// have.
[[nodiscard]] NvKeplerStatus nvk_gr_topology(driver::IRegisterSpace& bar0, const NvKeplerChip& chip, NvKeplerGrTopology* out);

// 11.6, the screen tile row offset for a TPC total (1..31); 0 for 0.
uint8_t nvk_gr_row_offset(uint32_t tpc_total);
// 11.6 "tile to GPC map" over the counts in `topology` (gpcs, tpcs, tpc_max, tpc_total); false when the counts are inconsistent.
[[nodiscard]] bool nvk_gr_tile_map(NvKeplerGrTopology* topology);
// 11.6 "SM IDs": TPC index outer, GPC inner.
void nvk_gr_sm_ids(NvKeplerGrTopology* topology);

// 7.6: the PBDMAs. 0x000204 = 0xffffffff, read back, then the old value written again; the present mask (and its popcount) is the
// read-back. Empty for an all-ones read back (device lost) or no PBDMA.
struct NvKeplerPbdmas {
  uint32_t mask = 0;
  uint32_t count = 0;
};
[[nodiscard]] Optional<NvKeplerPbdmas> nvk_pbdma_probe(driver::IRegisterSpace& bar0);

// 11.6 "Zcull (at PGRAPH init)", 7.5 init step 7: the 0x418980 tile words, then per GPC 0x0914, 0x0910 and 0x0918, then 0x41bfd4.
void nvk_gr_zcull_init(driver::IRegisterSpace& bar0, const NvKeplerGrTopology& topology);

// 11.6 "Floorsweep registers in the golden context", steps 1 to 7 in order. `chip` gives the 0x419f78 bits to clear.
void nvk_gr_floorsweep(driver::IRegisterSpace& bar0, const NvKeplerChip& chip, const NvKeplerGrTopology& topology);

// ---- 11.2 and 11.3: the global buffers and the attribute distribution ----

class INvKeplerGrWriter {
 public:
  virtual void write(uint32_t address, uint32_t value) = 0;

 protected:
  ~INvKeplerGrWriter() = default;
};

// Writes straight to the registers.
class NvKeplerDirectWriter final : public INvKeplerGrWriter {
 public:
  explicit NvKeplerDirectWriter(driver::IRegisterSpace& bar0) : bar0_(bar0) {}
  void write(uint32_t address, uint32_t value) override { bar0_.write32(address, value); }

 private:
  driver::IRegisterSpace& bar0_;
};

// A channel's mmio list (11.5): (register, value) pairs of little-endian 32-bit words in a buffer the caller owns (0x1000 bytes in the
// reference, so at most 512 pairs). A write that does not fit is dropped and remembered; the list must not be used then.
class NvKeplerMmioList final : public INvKeplerGrWriter {
 public:
  explicit NvKeplerMmioList(ByteView storage) : storage_(storage) {}
  void write(uint32_t address, uint32_t value) override;
  uint32_t pairs() const { return pairs_; }
  bool overflowed() const { return overflowed_; }
  // The pair at `index` (for tests and debugging); false outside the list.
  [[nodiscard]] bool pair(uint32_t index, uint32_t* address, uint32_t* value) const;

 private:
  ByteView storage_;
  uint32_t pairs_ = 0;
  bool overflowed_ = false;
};

inline constexpr uint32_t kNvKeplerMmioListBytes = 0x1000;
inline constexpr uint32_t kNvKeplerPagePoolBytes = 0x8000;
inline constexpr uint32_t kNvKeplerPagePoolAlign = 0x100;
inline constexpr uint32_t kNvKeplerBundleAlign = 0x100;
inline constexpr uint32_t kNvKeplerAttribAlign = 0x1000;

// 7.5 discovery step 3 and 11.2: the attribute CB size, 0x20 * (attrib_nr_max + alpha_nr_max) * total TPCs.
constexpr uint32_t nvk_attrib_cb_bytes(uint32_t tpc_total) { return 0x20u * (kNvKeplerAttribNrMax + kNvKeplerAlphaNrMax) * tpc_total; }

// 11.2, the page pool registers: 0x40800c = VA >> 8, 0x408010 = 0x80000000, 0x419004 = VA >> 8, 0x419008 = 0, 0x4064cc = 0x80000000.
// 11.2, the bundle CB: 0x408004 = VA >> 8, 0x408008 = 0x80000000 | (size >> 8), 0x418808, 0x41880c the same, 0x4064c8 = (state_limit <<
// 16) | token_limit. 11.2, the attribute CB: 0x418810 = 0x80000000 | (VA >> 12), 0x419848 = 0x10000000 | (VA >> 12).
// 11.3: 0x405830, 0x4064c4, the PPC 0x0c0/0x0e4 words, then 0x17e91c and 0x17e920 with the values read from them now.
// BadArgument for a virtual address that does not have the buffer's alignment, does not fit the register field (40 bits), or a bundle
// size that is not a multiple of 256 bytes.
struct NvKeplerGrBuffers {
  uint64_t pagepool_va = 0;
  uint64_t bundle_va = 0;
  uint32_t bundle_bytes = 0x3000;
  uint64_t attrib_va = 0;
};
[[nodiscard]] NvKeplerStatus nvk_gr_write_buffers(INvKeplerGrWriter& out, driver::IRegisterSpace& bar0, const NvKeplerChip& chip,
                                                  const NvKeplerGrTopology& topology, const NvKeplerGrBuffers& buffers);
// 11.3 steps 1 to 3 alone.
void nvk_gr_attrib_distribution(INvKeplerGrWriter& out, const NvKeplerGrTopology& topology);

}  // namespace hardware::nv_kepler
