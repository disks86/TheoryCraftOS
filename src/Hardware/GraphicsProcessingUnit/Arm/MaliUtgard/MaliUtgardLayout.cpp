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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardLayout.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardRegisters.hpp"

namespace hardware::mali_utgard {

namespace {

// 4.1: the PP and PP MMU bases. PP0-3 and their MMUs are at the same places on every model; PP4-7 only on Mali-450.
constexpr uint32_t kPpBases[kMaxPp] = {0x08000, 0x0A000, 0x0C000, 0x0E000, 0x28000, 0x2A000, 0x2C000, 0x2E000};
constexpr uint32_t kPpMmuBases[kMaxPp] = {0x04000, 0x05000, 0x06000, 0x07000, 0x1C000, 0x1D000, 0x1E000, 0x1F000};
// L2 caches by index: Mali-400 has cache 0 at 0x01000; Mali-450 cache 0 at 0x10000, 1 at 0x01000, 2 at 0x11000; Mali-470 one cache at 0x01000.
constexpr uint32_t kL2Bases450[kMaxL2] = {0x10000, 0x01000, 0x11000};

struct CompatibleModel {
  StringView compatible;
  Model model;
};
// 1.2: the generic compatibles, the vendor driver's, and every SoC compatible of the binding.
constexpr CompatibleModel kCompatibleModels[] = {
    {"arm,mali-400", Model::Mali400},
    {"arm,mali-450", Model::Mali450},
    {"arm,mali400", Model::Mali400},   // vendor driver spelling (no hyphen)
    {"arm,mali-300", Model::Mali400},  // vendor driver: programmed as a Mali-400 MP1 (1.1)
    {"arm,mali-470", Model::Mali470},  // vendor driver only
    {"allwinner,sun4i-a10-mali", Model::Mali400},
    {"allwinner,sun7i-a20-mali", Model::Mali400},
    {"allwinner,sun8i-a23-mali", Model::Mali400},
    {"allwinner,sun8i-h3-mali", Model::Mali400},
    {"allwinner,sun8i-r40-mali", Model::Mali400},
    {"allwinner,sun50i-a64-mali", Model::Mali400},
    {"rockchip,rk3036-mali", Model::Mali400},
    {"rockchip,rk3066-mali", Model::Mali400},
    {"rockchip,rk3128-mali", Model::Mali400},
    {"rockchip,rk3188-mali", Model::Mali400},
    {"rockchip,rk3228-mali", Model::Mali400},
    {"samsung,exynos4210-mali", Model::Mali400},
    {"st,stih410-mali", Model::Mali400},
    {"stericsson,db8500-mali", Model::Mali400},
    {"xlnx,zynqmp-mali", Model::Mali400},
    {"allwinner,sun50i-h5-mali", Model::Mali450},
    {"amlogic,meson8-mali", Model::Mali450},
    {"amlogic,meson8b-mali", Model::Mali450},
    {"amlogic,meson-gxbb-mali", Model::Mali450},
    {"amlogic,meson-gxl-mali", Model::Mali450},
    {"hisilicon,hi6220-mali", Model::Mali450},
    {"mediatek,mt7623-mali", Model::Mali450},
    {"rockchip,rk3328-mali", Model::Mali450},
    {"rockchip,rk3528-mali", Model::Mali450},
};
// The registry matches on the generic and vendor compatibles; the SoC ones are always followed by a generic one in a binding-conformant tree, but a
// tree that names only the SoC is matched too.
constexpr StringView kRegistered[] = {
    "arm,mali-400", "arm,mali-450", "arm,mali400", "arm,mali-300", "arm,mali-470",
    "allwinner,sun4i-a10-mali", "allwinner,sun7i-a20-mali", "allwinner,sun8i-a23-mali", "allwinner,sun8i-h3-mali", "allwinner,sun8i-r40-mali",
    "allwinner,sun50i-a64-mali", "rockchip,rk3036-mali", "rockchip,rk3066-mali", "rockchip,rk3128-mali", "rockchip,rk3188-mali",
    "rockchip,rk3228-mali", "samsung,exynos4210-mali", "st,stih410-mali", "stericsson,db8500-mali", "xlnx,zynqmp-mali",
    "allwinner,sun50i-h5-mali", "amlogic,meson8-mali", "amlogic,meson8b-mali", "amlogic,meson-gxbb-mali", "amlogic,meson-gxl-mali",
    "hisilicon,hi6220-mali", "mediatek,mt7623-mali", "rockchip,rk3328-mali", "rockchip,rk3528-mali",
};
static_assert(sizeof(kRegistered) / sizeof(kRegistered[0]) == sizeof(kCompatibleModels) / sizeof(kCompatibleModels[0]));

constexpr uint64_t kInvalidBase = 0;   // (never a valid PP or MMU base)

// The register window of every unit lies inside the region.
bool reaches(const driver::IRegisterSpace& region, uint64_t base, uint64_t window) {
  return base <= region.length() && window <= region.length() - base;
}

void take(InterruptLine& line, const driver::PlatformInterrupt& from) {
  line.number = from.number;
  line.present = true;
  line.level = from.level;
  line.active_high = from.active_high;
}

// "<prefix><n><suffix>" for n in 0..7: the PP number, or empty.
Optional<uint32_t> numbered(StringView name, StringView prefix, StringView suffix) {
  if (name.size() != prefix.size() + 1 + suffix.size() || !name.starts_with(prefix)) return {};
  const char digit = name[prefix.size()];
  const uint32_t n = static_cast<uint32_t>(digit - '0');
  if (n >= kMaxPp) return {};
  if (!name.substr(prefix.size() + 1).equals(suffix)) return {};
  return n;
}

}  // namespace

const char* model_name(Model model) {
  switch (model) {
    case Model::Mali400: return "Mali-400";
    case Model::Mali450: return "Mali-450";
    case Model::Mali470: return "Mali-470";
  }
  return "Mali";
}

uint32_t max_pp(Model model) { return model == Model::Mali450 ? 8 : 4; }
uint32_t l2_count(Model model) { return model == Model::Mali450 ? 3 : 1; }

uint32_t pp_base(Model model, uint32_t index) { return index < max_pp(model) ? kPpBases[index] : kInvalidBase; }
uint32_t pp_mmu_base(Model model, uint32_t index) { return index < max_pp(model) ? kPpMmuBases[index] : kInvalidBase; }
uint32_t l2_base(Model model, uint32_t index) {
  if (model == Model::Mali450) return index < kMaxL2 ? kL2Bases450[index] : kInvalidBase;
  return index == 0 ? 0x01000u : kInvalidBase;
}
uint32_t pp_l2_index(Model model, uint32_t index) { return model == Model::Mali450 ? 1 + (index >> 2) : 0; }

uint64_t region_bytes_needed(Model model, uint32_t highest_pp) {
  uint64_t end = uint64_t{pp_base(model, highest_pp)} + kPpWindow;
  if (model != Model::Mali400) {
    const uint64_t broadcast_end = uint64_t{kPpBroadcastBase} + kPpWindow;
    end = end > broadcast_end ? end : broadcast_end;
  }
  return end;
}

Optional<uint32_t> bcast_bit_for_pp_base(uint32_t base) {
  for (uint32_t i = 0; i < kMaxPp; ++i)
    if (kPpBases[i] == base) return i;
  // The alias mappings of PP0-PP3 some Mali-450 integrations have (5.6).
  if (base >= 0x20000 && base <= 0x26000 && (base & 0x1FFF) == 0) return (base - 0x20000) >> 13;
  return {};
}

uint32_t pmu_gp_domain(Model) { return 1u << 0; }
uint32_t pmu_pp_domain(Model model, uint32_t pp) {
  switch (model) {
    case Model::Mali400: return reg::pmu_power_pp_mask(pp);
    case Model::Mali450: return pp == 0 ? reg::kPmuPowerPp0Mask : pp < 4 ? reg::kPmuPowerPp13Mask : reg::kPmuPowerPp47Mask;
    case Model::Mali470: return pp == 0 ? 1u << 0 : 1u << 1;
  }
  return 0;
}
uint32_t pmu_l2_domain(Model model, uint32_t l2) {
  switch (model) {
    case Model::Mali400: return reg::kPmuPowerL2Mask;
    case Model::Mali450: return l2 == 0 ? 1u << 0 : l2 == 1 ? 1u << 1 : 1u << 3;
    case Model::Mali470: return 1u << 0;
  }
  return 0;
}

const char* product_name(Product product) {
  switch (product) {
    case Product::Mali200: return "Mali-200";
    case Product::Mali300: return "Mali-300";
    case Product::Mali400: return "Mali-400";
    case Product::Mali450: return "Mali-450";
    case Product::Mali470: return "Mali-470";
    case Product::Unknown: break;
  }
  return "unknown";
}

Product gp_product(uint16_t id) {
  switch (id) {
    case 0x0A07: return Product::Mali200;
    case 0x0C07: return Product::Mali300;
    case 0x0B07: return Product::Mali400;
    case 0x0D07: return Product::Mali450;
  }
  return Product::Unknown;
}
Product pp_product(uint16_t id) {
  switch (id) {
    case 0xC807: return Product::Mali200;
    case 0xCE07: return Product::Mali300;
    case 0xCD07: return Product::Mali400;
    case 0xCF07: return Product::Mali450;
    case 0xCF08: return Product::Mali470;
  }
  return Product::Unknown;
}

bool products_match(Model model, Product gp, Product pp) {
  switch (model) {
    case Model::Mali400:
      return (gp == Product::Mali400 && pp == Product::Mali400) || (gp == Product::Mali300 && pp == Product::Mali300);
    case Model::Mali450: return gp == Product::Mali450 && pp == Product::Mali450;
    case Model::Mali470: return pp == Product::Mali470 && (gp == Product::Unknown || gp == Product::Mali450);
  }
  return false;
}

Optional<Model> model_for_compatible_string(StringView compatible) {
  for (const CompatibleModel& entry : kCompatibleModels)
    if (entry.compatible.equals(compatible)) return entry.model;
  return {};
}

Optional<Model> model_for_compatible(const driver::PlatformDevice& device) {
  // The generic compatible decides (1.1), wherever it stands in the list; a SoC compatible only when there is no generic one.
  Optional<Model> soc;
  for (uint32_t i = 0; i < device.compatible_count && i < driver::PlatformDevice::kMaxCompatibles; ++i) {
    const StringView text = device.compatible[i].view();
    const Optional<Model> model = model_for_compatible_string(text);
    if (!model) continue;
    if (text.starts_with(StringView("arm,"))) return model;
    if (!soc) soc = model;
  }
  return soc;
}

uint32_t max_plb_blocks(const driver::PlatformDevice& device, Model model) {
  if (model != Model::Mali450) return 512;
  return device.is_compatible("allwinner,sun50i-h5-mali") ? 2048 : 4096;
}

ArrayView<const StringView> compatibles() { return ArrayView<const StringView>(kRegistered, sizeof(kRegistered) / sizeof(kRegistered[0])); }

InterruptMap InterruptMap::from(const driver::PlatformDevice& device) {
  InterruptMap map;
  for (const driver::PlatformInterrupt& line : device.interrupt_view()) {
    const StringView name = line.name.view();
    if (name.equals("gp") || name.equals("Mali_GP_IRQ")) take(map.gp, line);
    else if (name.equals("gpmmu") || name.equals("Mali_GP_MMU_IRQ")) take(map.gp_mmu, line);
    else if (name.equals("pp") || name.equals("IRQPP")) take(map.pp_broadcast, line);
    else if (name.equals("pmu") || name.equals("IRQPMU")) take(map.pmu, line);
    else if (name.equals("combined")) {
      // One line for everything (the DB8500): every unit's handler shares it (4.2).
      map.combined = true;
      take(map.gp, line);
      take(map.gp_mmu, line);
      take(map.pp_broadcast, line);
      for (uint32_t i = 0; i < kMaxPp; ++i) {
        take(map.pp[i], line);
        take(map.pp_mmu[i], line);
      }
      return map;
    } else if (const Optional<uint32_t> n = numbered(name, "ppmmu", "")) take(map.pp_mmu[*n], line);
    else if (const Optional<uint32_t> n = numbered(name, "pp", "")) take(map.pp[*n], line);
    else if (const Optional<uint32_t> n = numbered(name, "Mali_PP", "_MMU_IRQ")) take(map.pp_mmu[*n], line);
    else if (const Optional<uint32_t> n = numbered(name, "Mali_PP", "_IRQ")) take(map.pp[*n], line);
    else if (const Optional<uint32_t> n = numbered(name, "IRQPPMMU", "")) take(map.pp_mmu[*n], line);
    else if (const Optional<uint32_t> n = numbered(name, "IRQPP", "")) take(map.pp[*n], line);
  }
  return map;
}

const char* discover_error_name(DiscoverError error) {
  switch (error) {
    case DiscoverError::None: return "ok";
    case DiscoverError::RegionTooSmall: return "the register region is too small for the model";
    case DiscoverError::NoGpInterrupt: return "the gp or gpmmu interrupt is missing";
    case DiscoverError::NoGpMmu: return "the GP MMU does not answer";
    case DiscoverError::NoPp: return "PP0 is not usable";
  }
  return "?";
}

bool probe_mmu(driver::IRegisterSpace& mmu) {
  mmu.write32(reg::kMmuDteAddr, 0xCAFEBABE);
  const bool answered = mmu.read32(reg::kMmuDteAddr) == 0xCAFEB000;
  if (answered) mmu.write32(reg::kMmuDteAddr, 0);
  return answered;
}

DiscoverError discover(driver::IRegisterSpace& region, Model model, const InterruptMap& lines, Topology* out) {
  Topology topology;
  topology.model = model;
  topology.has_broadcast = model != Model::Mali400;
  if (region.length() < region_bytes_needed(model, 0)) [[unlikely]] return DiscoverError::RegionTooSmall;
  if (!lines.gp.present || !lines.gp_mmu.present) [[unlikely]] return DiscoverError::NoGpInterrupt;
  {
    driver::RegisterWindow gp_mmu(region, kGpMmuBase, kMmuWindow);
    if (!probe_mmu(gp_mmu)) [[unlikely]] return DiscoverError::NoGpMmu;
  }
  // A PMU exists when its line is listed (7.2). On a single combined line nothing tells (there is no ID register): it is taken as absent, so the
  // domains count as always on, which is what a tree without `pmu` means too.
  topology.has_pmu = lines.pmu.present && !lines.combined;
  // L2 cache 0 always; on Mali-450 cache 1 too (both required, 4.1). Cache 2 only with a PP4-PP7 (below).
  topology.l2_mask = model == Model::Mali450 ? 0x3u : 0x1u;
  for (uint32_t i = 0; i < max_pp(model); ++i) {
    const uint32_t base = pp_base(model, i), mmu_base = pp_mmu_base(model, i);
    if (!reaches(region, base, kPpWindow) || !reaches(region, mmu_base, kMmuWindow)) continue;   // the region stops before it
    if (!lines.pp[i].present) continue;
    // On Mali-450 the PPs may also report through the broadcast line only when their own lines are listed: the binding lists pp<n> for every PP.
    driver::RegisterWindow mmu(region, mmu_base, kMmuWindow);
    if (!probe_mmu(mmu)) continue;
    topology.pp_mmu_mask |= 1u << i;
    const uint32_t l2 = pp_l2_index(model, i);
    if (l2 == 2) {
      // L2 cache 2 exists exactly when a PP4-PP7 does (4.1); it must lie inside the region.
      if (!reaches(region, l2_base(model, 2), kL2Window)) continue;
      topology.l2_mask |= 1u << 2;
    }
    topology.pp_mask |= 1u << i;
    ++topology.pp_count;
  }
  if (!topology.pp_present(0)) [[unlikely]] return DiscoverError::NoPp;
  *out = topology;
  return DiscoverError::None;
}

}  // namespace hardware::mali_utgard
