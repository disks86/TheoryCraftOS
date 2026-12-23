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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoCoreInit.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoCapClasses.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoHeadMethods.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoInstance.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoMethodsEvo.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoMethodsNvd.hpp"

namespace hardware::nv_evo {
namespace {

namespace e5 = evo::c507d;
namespace e9 = evo::c907d;
namespace n3 = nvd::cc37d;
namespace n5 = nvd::cc57d;
namespace na = nvd::cca7d;

static_assert(e9::SetContextDmaNotifier::offset() == e5::SetContextDmaNotifier::offset() && e9::GetCapabilities::offset() == e5::GetCapabilities::offset() &&
              e9::SetNotifierControl::offset() == e5::SetNotifierControl::offset() && e9::SetNotifierControl::kNotify.mask() == e5::SetNotifierControl::kNotify.mask());
static_assert(n5::SetContextDmaNotifier::offset() == n3::SetContextDmaNotifier::offset() &&
              n5::WindowSetWindowUsageBounds::offset(31) == n3::WindowSetWindowUsageBounds::offset(31) &&
              na::WindowSetWindowFormatUsageBounds::offset(31) == n3::WindowSetWindowFormatUsageBounds::offset(31) &&
              na::WindowSetWindowRotatedFormatUsageBounds::offset(31) == n3::WindowSetWindowRotatedFormatUsageBounds::offset(31) &&
              na::WindowSetWindowUsageBounds::kIlutAllowed.mask() == n5::WindowSetWindowUsageBounds::kIlutAllowed.mask() &&
              nvd::cc77d::WindowSetWindowUsageBounds::kIlutAllowed.mask() == n5::WindowSetWindowUsageBounds::kIlutAllowed.mask());

// The notifier layouts of the EVO core classes: NOTIFIER_1 (507d, 827d, 837d), NOTIFIER_2 (857d, 887d), NOTIFIER_3 (907d to 987d).
enum class CapsLayout : uint8_t { None, N1, N2, N3 };
CapsLayout caps_layout(const NvEvoChip& chip) {
  if (chip.family == NvEvoFamily::Evo2) return CapsLayout::N3;
  if (chip.family != NvEvoFamily::Evo1) return CapsLayout::None;
  return chip.classes.core == 0x857d || chip.classes.core == 0x887d ? CapsLayout::N2 : CapsLayout::N1;
}

// The word and field positions, tied to the generated notifier tables.
namespace n1 = evo::c507d;
namespace n2 = evo::c857d;
namespace n3w = evo::c907d;
static_assert(n1::NvDispCoreNotifier1CapabilitiesCapSor08::kWord == 8 && n1::NvDispCoreNotifier1CapabilitiesCapSor19::kWord == 9 &&
              n1::NvDispCoreNotifier1CapabilitiesCapHead013::kWord == 13 && n1::NvDispCoreNotifier1CapabilitiesCapHead117::kWord == 17 &&
              evo::c837d::CoreNotifier1CapabilitiesCapSor19::kWord == 9 && evo::c827d::CoreNotifier1Capabilities1::kNvmUsable4iso.shift == 2);
static_assert(n2::CoreNotifier2CapabilitiesCapSor017::kWord == 17 && n2::CoreNotifier2CapabilitiesCapSor731::kWord == 31 &&
              n2::CoreNotifier2CapabilitiesCapSor017::kDpA.shift == 10 && n2::CoreNotifier2CapabilitiesCapSor017::kDpB.shift == 11 &&
              evo::c887d::CoreNotifier2CapabilitiesCapSor731::kWord == 31);
static_assert(n3w::CoreNotifier3CapabilitiesCapSor020::kWord == 20 && n3w::CoreNotifier3CapabilitiesCapSor734::kWord == 34 &&
              n3w::CoreNotifier3CapabilitiesCapSor021::kWord == 21 && n3w::CoreNotifier3CapabilitiesCapHead056::kWord == 0x38 &&
              evo::c987d::CoreNotifier3CapabilitiesCapHead380::kWord == 0x50 && evo::c987d::CoreNotifier3CapabilitiesCapSor021::kLvdsClkMax.shift == 24 &&
              n3w::CoreNotifier3Capabilities4::kWord == 4 && n3w::CoreNotifier3CapabilitiesCapSor020::kDpInterlace.shift == 26);

constexpr bool bit(uint32_t word, uint32_t b) { return (word >> b & 1u) != 0; }

}  // namespace

NvEvoStatus nv_evo_core_init_methods(const NvEvoChip& chip, const NvEvoCoreInitParams& p, NvEvoMethodList& out) {
  const NvEvoHeadLayout l = chip.head_layout;
  if (l == NvEvoHeadLayout::None || chip.family == NvEvoFamily::Nv04 || chip.family == NvEvoFamily::None) [[unlikely]] {
    return NvEvoStatus::Unsupported;
  }
  NvEvoStatus s = NvEvoStatus::Ok;
  const auto add = [&](uint32_t offset, uint32_t data) {
    if (s == NvEvoStatus::Ok) s = out.add(offset, data);
  };
  if (chip.family != NvEvoFamily::NvDisplay) {
    add(e5::SetContextDmaNotifier::offset(), p.notifier.ctxdma);
    return s;
  }
  const bool gb202 = l == NvEvoHeadLayout::Lca7d;
  if (gb202) {
    using A = na::SetSurfaceAddressLoNotifier;
    if ((p.notifier.offset & 0xfu) != 0 || p.notifier.target > surface_target::kPciCoherent || (p.head_mask >> 8) != 0) [[unlikely]] {
      return NvEvoStatus::BadArgument;
    }
    add(na::SetSurfaceAddressHiNotifier::offset(), static_cast<uint32_t>(p.notifier.offset >> 32));
    add(A::offset(), A::kAddressLo.place(static_cast<uint32_t>(p.notifier.offset >> 4)) | A::kTarget.place(p.notifier.target) | A::kEnable.place(A::kEnableEnable));
  } else {
    add(n3::SetContextDmaNotifier::offset(), p.notifier.ctxdma);
  }
  using F = n3::WindowSetWindowFormatUsageBounds;
  const uint32_t rgb = F::kRgbPacked1bpp.place(1) | F::kRgbPacked2bpp.place(1) | F::kRgbPacked4bpp.place(1) | F::kRgbPacked8bpp.place(1);
  const uint32_t formats = l == NvEvoHeadLayout::Lc37d ? rgb | F::kYuvPacked422.place(1) : rgb;
  uint32_t usage = 0;
  if (l == NvEvoHeadLayout::Lc37d) {
    using U = n3::WindowSetWindowUsageBounds;
    usage = U::kMaxPixelsFetchedPerLine.place(0x7fff) | U::kInputLut.place(U::kInputLutUsage1025) | U::kInputScalerTaps.place(U::kInputScalerTapsTaps2) |
            U::kUpscalingAllowed.place(U::kUpscalingAllowedFalse);
  } else {
    using U = n5::WindowSetWindowUsageBounds;
    usage = U::kMaxPixelsFetchedPerLine.place(0x7fff) | U::kIlutAllowed.place(U::kIlutAllowedTrue) | U::kInputScalerTaps.place(U::kInputScalerTapsTaps2) |
            U::kUpscalingAllowed.place(U::kUpscalingAllowedFalse);
  }
  for (uint32_t mask = p.window_mask; mask != 0; mask &= mask - 1) {
    const uint32_t n = static_cast<uint32_t>(__builtin_ctz(mask));
    add(F::offset(n), formats);
    add(n3::WindowSetWindowRotatedFormatUsageBounds::offset(n), 0);
    add(n3::WindowSetWindowUsageBounds::offset(n), usage);
    if (gb202) add(na::WindowSetPhysical::offset(n), uint32_t{1} << n);
  }
  if (gb202) {
    const NvEvoHeadUsage head_usage{4, true, true};   // cursor 256x256, OLUT, (2-tap output scaler), upscaling
    for (uint32_t mask = p.head_mask; mask != 0 && s == NvEvoStatus::Ok; mask &= mask - 1) {
      const uint32_t h = static_cast<uint32_t>(__builtin_ctz(mask));
      s = nv_evo_head_usage_bounds(chip, h, head_usage, out);
      add(na::HeadSetTileMask::offset(h), uint32_t{1} << h);
      add(na::TileSetTileSize::offset(h), 0);
    }
  }
  return s;
}

NvEvoStatus nv_evo_core_init(const NvEvoChip& chip, const NvEvoCoreInitParams& params, NvEvoPushBuffer& core) {
  NvEvoMethodList list;
  if (const NvEvoStatus s = nv_evo_core_init_methods(chip, params, list); s != NvEvoStatus::Ok) [[unlikely]] return s;
  if (const NvEvoStatus s = list.submit(core); s != NvEvoStatus::Ok) [[unlikely]] return s;
  return core.kick();
}

NvEvoStatus nv_evo_parse_caps(const NvEvoChip& chip, ArrayView<const uint32_t> n, NvEvoCaps& out) {
  const CapsLayout layout = caps_layout(chip);
  if (layout == CapsLayout::None) [[unlikely]] return NvEvoStatus::Unsupported;
  if (n.size() < nv_evo_core_notifier_words(chip)) [[unlikely]] return NvEvoStatus::BadArgument;
  out = NvEvoCaps{};
  const uint32_t caps = n[nv_evo_caps_done_word(chip)];
  out.vm_usable4iso = bit(caps, 1);   // VM_USABLE4ISO and NVM_USABLE4ISO: bits 1 and 2 of CAPABILITIES_1 and CAPABILITIES_4
  out.nvm_usable4iso = bit(caps, 2);
  if (layout == CapsLayout::N1 || layout == CapsLayout::N2) {
    // NOTIFIER_1: SOR i at word 8 + i (two SORs), head h usable at word 13 + 4h bit 0. NOTIFIER_2: SOR i at word 17 + 2i (eight).
    const bool n2 = layout == CapsLayout::N2;
    out.sors = n2 ? 8u : 2u;
    for (uint32_t i = 0; i < out.sors; ++i) {
      const uint32_t w = n[n2 ? 17u + 2u * i : 8u + i];
      NvEvoSorCaps& c = out.sor[i];
      c.lvds18 = bit(w, 0), c.lvds24 = bit(w, 1), c.dual_lvds18 = bit(w, 2), c.dual_lvds24 = bit(w, 3);
      c.tmds_a = bit(w, 4), c.tmds_b = bit(w, 5), c.dual_tmds = bit(w, 7);
      c.dp_a = n2 && bit(w, 10), c.dp_b = n2 && bit(w, 11);
    }
    if (!n2) {
      for (uint32_t h = 0; h < 2; ++h) out.head_mask |= (n[13u + 4u * h] & 1u) << h;
    }
    return NvEvoStatus::Ok;
  }
  // NOTIFIER_3: SOR i at words 20 + 2i (formats) and 21 + 2i (clocks: DP 7:0, TMDS 23:16, LVDS 31:24 from 957d; 907d to 947d give one
  // TMDS/LVDS maximum in 23:16); head h PCLK_MAX at word 0x38 + 8h.
  const bool split_lvds = chip.classes.core >= 0x957d;
  out.sors = 8;
  for (uint32_t i = 0; i < out.sors; ++i) {
    const uint32_t w = n[20u + 2u * i], clk = n[21u + 2u * i];
    NvEvoSorCaps& c = out.sor[i];
    c.lvds18 = bit(w, 0), c.lvds24 = bit(w, 1), c.dual_lvds18 = bit(w, 2), c.dual_lvds24 = bit(w, 3);
    c.tmds_a = bit(w, 8), c.tmds_b = bit(w, 9), c.dual_tmds = bit(w, 11);
    c.dp_a = bit(w, 24), c.dp_b = bit(w, 25), c.dp_interlace = bit(w, 26);
    c.dp_clk_max = static_cast<uint8_t>(clk & 0xffu);
    c.tmds_clk_max = static_cast<uint8_t>(clk >> 16 & 0xffu);
    c.lvds_clk_max = static_cast<uint8_t>(split_lvds ? clk >> 24 : clk >> 16 & 0xffu);
  }
  for (uint32_t h = 0; h < 4; ++h) out.head_clk_max[h] = static_cast<uint8_t>(n[0x38u + 8u * h] & 0xffu);
  return NvEvoStatus::Ok;
}

NvEvoStatus nv_evo_read_caps(const NvEvoChip& chip, NvEvoPushBuffer& core, ArrayView<uint32_t> notifier, driver::ITimeSource& time, NvEvoCaps& out) {
  if (caps_layout(chip) == CapsLayout::None) [[unlikely]] return NvEvoStatus::Unsupported;
  if (notifier.size() < nv_evo_core_notifier_words(chip)) [[unlikely]] return NvEvoStatus::BadArgument;
  const uint32_t done = nv_evo_caps_done_word(chip);
  notifier[done] = 0;
  using N = e5::SetNotifierControl;
  const uint32_t control = N::kMode.place(N::kModeWrite) | N::kOffset.place(sync::kCoreNotifier >> 2);
  NvEvoMethodList list;
  NvEvoStatus s = list.add(N::offset(), control | N::kNotify.place(N::kNotifyEnable));
  if (s == NvEvoStatus::Ok) s = list.add(e5::GetCapabilities::offset(), 0);
  if (s == NvEvoStatus::Ok) s = list.add(N::offset(), control | N::kNotify.place(N::kNotifyDisable));
  if (s == NvEvoStatus::Ok) s = list.submit(core);
  if (s == NvEvoStatus::Ok) s = core.kick();
  if (s != NvEvoStatus::Ok) [[unlikely]] return s;
  if (!nv_evo_poll_word(notifier, done, 1u, 1u, time, kNvEvoCapsTimeoutUs)) [[unlikely]] return NvEvoStatus::Timeout;
  return nv_evo_parse_caps(chip, notifier, out);
}

NvEvoStatus nv_evo_read_caps_nvd(const NvEvoChip& chip, driver::IRegisterSpace& bar0, NvEvoCaps& out) {
  if (chip.family != NvEvoFamily::NvDisplay) [[unlikely]] return NvEvoStatus::Unsupported;
  namespace c = caps::cc373;
  constexpr uint32_t kArea = 0x640000;
  const uint32_t sys = static_cast<uint32_t>(bar0.read(kArea + c::SysCap::offset(), 4));
  if (sys == 0xffffffffu) [[unlikely]] return NvEvoStatus::DeviceLost;
  out = NvEvoCaps{};
  out.head_mask = sys & 0xffu;
  out.sor_mask = sys >> 8 & 0xffu;
  out.window_mask = static_cast<uint32_t>(bar0.read(kArea + c::SysCapb::offset(), 4));
  out.sors = NvEvoCaps::kSors;
  for (uint32_t m = out.sor_mask; m != 0; m &= m - 1) {
    const uint32_t i = static_cast<uint32_t>(__builtin_ctz(m));
    const uint32_t w = static_cast<uint32_t>(bar0.read(kArea + c::SorCap::offset(i), 4));
    const uint32_t clk = static_cast<uint32_t>(bar0.read(kArea + c::SorClkCap::offset(i), 4));
    NvEvoSorCaps& s = out.sor[i];
    s.lvds18 = bit(w, c::SorCap::kSingleLvds18.shift), s.lvds24 = bit(w, c::SorCap::kSingleLvds24.shift);
    s.dual_lvds18 = bit(w, c::SorCap::kDualLvds18.shift), s.dual_lvds24 = bit(w, c::SorCap::kDualLvds24.shift);
    s.tmds_a = bit(w, c::SorCap::kSingleTmdsA.shift), s.tmds_b = bit(w, c::SorCap::kSingleTmdsB.shift), s.dual_tmds = bit(w, c::SorCap::kDualTmds.shift);
    s.dp_a = bit(w, c::SorCap::kDpA.shift), s.dp_b = bit(w, c::SorCap::kDpB.shift), s.dp_interlace = bit(w, c::SorCap::kDpInterlace.shift);
    s.dp_8lane = bit(w, c::SorCap::kDp8Lanes.shift);
    s.dp_clk_max = static_cast<uint8_t>(c::SorClkCap::kDpMax.take(clk));
    s.tmds_clk_max = static_cast<uint8_t>(c::SorClkCap::kTmdsMax.take(clk));
    s.lvds_clk_max = static_cast<uint8_t>(c::SorClkCap::kLvdsMax.take(clk));
  }
  for (uint32_t m = out.head_mask; m != 0; m &= m - 1) {
    const uint32_t h = static_cast<uint32_t>(__builtin_ctz(m));
    out.head_clk_max[h] = static_cast<uint8_t>(c::HeadClkCap::kPclkMax.take(static_cast<uint32_t>(bar0.read(kArea + c::HeadClkCap::offset(h), 4))));
  }
  return NvEvoStatus::Ok;
}

}  // namespace hardware::nv_evo
