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

// What a Mali Utgard GPU is made of and where its units are (docs/Hardware/Arm/MaliUtgard.md sections 1, 4, 5.5, 5.6 and 7.2).
//
// The GPU is one MMIO region holding a GP, one to eight PPs, an MMU per processor, one to three L2 caches, an optional PMU and on Mali-450/470 the
// broadcast unit (BCAST), the load balancer (DLBU) and the two broadcast copies of the PP and PP MMU registers. Only the devicetree compatible tells
// Mali-400 from Mali-450 (1.1); which optional units exist is found by probing (7.2): discover() below.
//
//   const Optional<Model> model = model_for_compatible(device);          // from the node's compatible strings
//   const InterruptMap lines = InterruptMap::from(device);              // the interrupts by name (mainline or vendor names, or one combined line)
//   Topology topology;
//   if (discover(region, *model, lines, &topology) != DiscoverError::None) ...   // probes the MMUs, counts the PPs
#pragma once
#include <stdint.h>
#include "Hardware/Driver/PlatformDevice.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Utility/Optional.hpp"
#include "Utility/StringView.hpp"

namespace hardware::mali_utgard {

// The register layout the driver follows. Mali-300 is programmed as a Mali-400 MP1 (1.1); Mali-200 is not supported (MaliUtgard.md 19).
enum class Model : uint8_t { Mali400, Mali450, Mali470 };
const char* model_name(Model model);

inline constexpr uint32_t kMaxPp = 8;
inline constexpr uint32_t kMaxL2 = 3;

// --- Unit bases (4.1), relative to the region.
inline constexpr uint32_t kGpBase = 0x00000;
inline constexpr uint32_t kPmuBase = 0x02000;
inline constexpr uint32_t kGpMmuBase = 0x03000;
inline constexpr uint32_t kBcastBase = 0x13000;            // Mali-450/470
inline constexpr uint32_t kDlbuBase = 0x14000;             // Mali-450/470
inline constexpr uint32_t kPpMmuBroadcastBase = 0x15000;   // Mali-450/470
inline constexpr uint32_t kPpBroadcastBase = 0x16000;      // Mali-450/470
inline constexpr uint32_t kDmaUnitBase = 0x12000;          // Mali-450: listed by the vendor driver, programmed by nobody (not touched)

// --- The size of each unit's register window, as the vendor driver maps it (4.1): what the driver gives each unit's code.
inline constexpr uint32_t kGpWindow = 0x100, kPpWindow = 0x1100, kMmuWindow = 0x100, kL2Window = 0x200, kPmuWindow = 0x100, kBcastWindow = 0x1000,
                          kDlbuWindow = 0x400;

uint32_t max_pp(Model model);
uint32_t l2_count(Model model);   // the L2 caches the layout has room for
// The base of PP `index` / of its MMU, of L2 cache `index`. The caller keeps the index below max_pp() / l2_count().
uint32_t pp_base(Model model, uint32_t index);
uint32_t pp_mmu_base(Model model, uint32_t index);
uint32_t l2_base(Model model, uint32_t index);
// The L2 cache PP `index` reads through (4.1): Mali-400 and Mali-470 cache 0; Mali-450 cache 1 + (index >> 2). The GP always uses cache 0.
uint32_t pp_l2_index(Model model, uint32_t index);
// The bytes of the region the driver must be able to reach for `pp_count` PPs (the last unit used plus its window).
uint64_t region_bytes_needed(Model model, uint32_t highest_pp);

// The BCAST bit of a PP by its register base (5.6): 0x08000 bit 0 ... 0x0E000 bit 3, 0x28000 bit 4 ... 0x2E000 bit 7, and the alias bases 0x20000,
// 0x22000, 0x24000, 0x26000 with bits 0-3. Empty for any other base.
Optional<uint32_t> bcast_bit_for_pp_base(uint32_t base);

// --- PMU power domains (5.5): the domain bit of each unit. Mali-400: GP bit 0, L2 bit 1, PP i bit 2 + i. Mali-450: bit 0 GP and L2 cache 0, bit 1 PP0
// and L2 cache 1, bit 2 PP1-PP3, bit 3 PP4-PP7 and L2 cache 2. Mali-470: bit 0 GP, PP0 and the L2 cache, bit 1 PP1-PP3.
uint32_t pmu_gp_domain(Model model);
uint32_t pmu_pp_domain(Model model, uint32_t pp);
uint32_t pmu_l2_domain(Model model, uint32_t l2);

// --- Identification (1.3).
enum class Product : uint8_t { Unknown, Mali200, Mali300, Mali400, Mali450, Mali470 };
const char* product_name(Product product);
struct Version {
  uint16_t product_id = 0;   // bits 31:16
  uint8_t major = 0;         // bits 15:8 (r<major>p<minor>)
  uint8_t minor = 0;         // bits 7:0
};
constexpr Version decode_version(uint32_t value) {
  return Version{static_cast<uint16_t>(value >> 16), static_cast<uint8_t>(value >> 8), static_cast<uint8_t>(value)};
}
// What a product id names. No source gives a Mali-470 GP id (19): a GP id answers Unknown for it.
Product gp_product(uint16_t product_id);
Product pp_product(uint16_t product_id);
// Whether the products of a GP and a PP agree with the layout chosen from the compatible. A Mali-470 is accepted with any GP id that is not another
// product's, since its own is unknown.
bool products_match(Model model, Product gp, Product pp);

// --- Revision-dependent workarounds (16). Both rows name "Mali-400 r0p0/r0p1" (DX920); the points erratum is taken from the PP's revision (the
// rasterizer), the attribute-stream one from the GP's (the vertex fetch): a Mali-400 GP and PP of one GPU carry the same revision.
// DX920 716303: points drawn after a draw with zero-area triangles can disappear; a full-screen transparent quad between the draws avoids it.
constexpr bool erratum_points_after_degenerate(uint32_t pp_version) {
  const Version v = decode_version(pp_version);
  return v.product_id == 0xCD07 && v.major == 0 && v.minor <= 1;
}
// DX920 724627: the last attribute stream the GP reads can be corrupted when its data cross a 16-byte boundary; read it as vec4 with default strides.
constexpr bool erratum_last_attribute_stream(uint32_t gp_version) {
  const Version v = decode_version(gp_version);
  return v.product_id == 0x0B07 && v.major == 0 && v.minor <= 1;
}

// --- The devicetree (1.2).
// The model a compatible string selects: the generic `arm,mali-400` / `arm,mali-450`, the vendor driver's `arm,mali400`, `arm,mali-300` (as Mali-400)
// and `arm,mali-470`, and every SoC compatible of the binding. Empty for anything else.
Optional<Model> model_for_compatible_string(StringView compatible);
// The first of the node's compatibles that selects a model.
Optional<Model> model_for_compatible(const driver::PlatformDevice& device);
// The PLB block count the frame geometry may use (10.5): 512 on Mali-400 and Mali-470, 4096 on Mali-450, 2048 on the Allwinner H5.
uint32_t max_plb_blocks(const driver::PlatformDevice& device, Model model);

// The compatibles the unit registers for (static storage).
ArrayView<const StringView> compatibles();

// --- Interrupts (4.2): every line by its name, mainline (`gp`, `gpmmu`, `pp`, `pp<n>`, `ppmmu<n>`, `pmu`) or the vendor driver's (`Mali_GP_IRQ`,
// `Mali_GP_MMU_IRQ`, `Mali_PP<n>_IRQ`, `Mali_PP<n>_MMU_IRQ` for 0-3, `IRQPP<n>`, `IRQPPMMU<n>`, `IRQPP`, `IRQPMU`), or a single `combined` line that
// every unit is wired to.
struct InterruptLine {
  uint32_t number = 0;
  bool present = false;
  bool level = true;
  bool active_high = true;
};
struct InterruptMap {
  InterruptLine gp, gp_mmu, pp_broadcast, pmu;
  InterruptLine pp[kMaxPp], pp_mmu[kMaxPp];
  bool combined = false;   // every present line above is the one `combined` line
  static InterruptMap from(const driver::PlatformDevice& device);
};

// --- Which units exist (7.2).
struct Topology {
  Model model = Model::Mali400;
  bool has_pmu = false;
  bool has_broadcast = false;      // BCAST, DLBU and the two broadcast regions (Mali-450, Mali-470)
  uint32_t l2_mask = 0;            // bit i: L2 cache i
  uint32_t pp_mask = 0;            // bit i: PP i is usable (PP, its MMU and its L2 cache present)
  uint32_t pp_count = 0;
  uint32_t pp_mmu_mask = 0;        // bit i: PP MMU i answered the probe
  bool pp_present(uint32_t index) const { return index < kMaxPp && (pp_mask >> index & 1u) != 0; }
};

enum class DiscoverError : uint8_t {
  None,
  RegionTooSmall,   // the region does not reach the required units
  NoGpInterrupt,    // `gp` or `gpmmu` is missing
  NoGpMmu,          // the GP MMU did not answer the DTE_ADDR probe
  NoPp,             // PP0 is not usable (its interrupt, its MMU or its L2 cache missing)
};
const char* discover_error_name(DiscoverError error);

// The MMU probe of 7.2: writes 0xCAFEBABE to DTE_ADDR and expects 0xCAFEB000 back. Leaves DTE_ADDR 0 afterwards when the unit answered.
[[nodiscard]] bool probe_mmu(driver::IRegisterSpace& mmu);
// Finds the units of `model` in `region` (the whole GPU region). The PMU must already have powered every domain, or there must be none (a powered-off
// MMU does not answer): the caller powers up with MaliUtgardPmu first when the topology says there is one (lines.pmu).
[[nodiscard]] DiscoverError discover(driver::IRegisterSpace& region, Model model, const InterruptMap& lines, Topology* out);

}  // namespace hardware::mali_utgard
