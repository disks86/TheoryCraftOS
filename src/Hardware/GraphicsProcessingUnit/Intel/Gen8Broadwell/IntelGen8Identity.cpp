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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Identity.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Registers.hpp"

namespace hardware::intel_gen8 {
namespace {

using intel_mem::EngineClass;
using F = Gen8FormFactor;
using G = Gen8Gt;

// 5.1 (bases, GDRST bits, banks and shifts, CHV wells), 14.1 (master bits), 5.2 (TLB control registers).
constexpr Gen8EngineInfo kEngines[kGen8EngineCount] = {
    {"rcs", EngineClass::Render, 0, 0x02000, 1u << 1, 0, 0, 1u << 0, Gen8ForcewakeDomain::Render, reg::kGen8Rtcr},
    {"vcs0", EngineClass::Video, 0, 0x12000, 1u << 2, 1, 0, 1u << 2, Gen8ForcewakeDomain::Media, reg::kGen8M1tcr},
    {"vcs1", EngineClass::Video, 1, 0x1c000, 1u << 7, 1, 16, 1u << 3, Gen8ForcewakeDomain::None, reg::kGen8M2tcr},
    {"bcs", EngineClass::Copy, 0, 0x22000, 1u << 3, 0, 16, 1u << 1, Gen8ForcewakeDomain::Render, reg::kGen8Btcr},
    {"vecs", EngineClass::VideoEnhance, 0, 0x1a000, 1u << 4, 3, 0, 1u << 6, Gen8ForcewakeDomain::Media, reg::kGen8Vtcr},
};

// 1.1: the low nibble is the form factor, bits 5:4 the GT level. 1.2: the four Cherryview IDs.
constexpr Gen8DeviceInfo kDevices[] = {
    {0x1602, Gen8Platform::Broadwell, G::Gt1, F::HaloOrUlt, 1, 1, 2, 6, false, "Intel HD Graphics (Broadwell GT1)"},
    {0x1606, Gen8Platform::Broadwell, G::Gt1, F::Ult, 1, 1, 2, 6, false, "Intel HD Graphics (Broadwell GT1)"},
    {0x160a, Gen8Platform::Broadwell, G::Gt1, F::Server, 1, 1, 2, 6, false, "Intel HD Graphics (Broadwell GT1)"},
    {0x160b, Gen8Platform::Broadwell, G::Gt1, F::UltIris, 1, 1, 2, 6, false, "Intel HD Graphics (Broadwell GT1)"},
    {0x160d, Gen8Platform::Broadwell, G::Gt1, F::Workstation, 1, 1, 2, 6, false, "Intel HD Graphics (Broadwell GT1)"},
    {0x160e, Gen8Platform::Broadwell, G::Gt1, F::Ulx, 1, 1, 2, 6, false, "Intel HD Graphics (Broadwell GT1)"},
    {0x1612, Gen8Platform::Broadwell, G::Gt2, F::HaloOrUlt, 2, 1, 3, 8, false, "Intel HD Graphics 5600"},
    {0x1616, Gen8Platform::Broadwell, G::Gt2, F::Ult, 2, 1, 3, 8, false, "Intel HD Graphics 5500"},
    {0x161a, Gen8Platform::Broadwell, G::Gt2, F::Server, 2, 1, 3, 8, false, "Intel HD Graphics P5700"},
    {0x161b, Gen8Platform::Broadwell, G::Gt2, F::UltIris, 2, 1, 3, 8, false, "Intel HD Graphics (Broadwell GT2)"},
    {0x161d, Gen8Platform::Broadwell, G::Gt2, F::Workstation, 2, 1, 3, 8, false, "Intel HD Graphics (Broadwell GT2)"},
    {0x161e, Gen8Platform::Broadwell, G::Gt2, F::Ulx, 2, 1, 3, 8, false, "Intel HD Graphics 5300"},
    {0x1622, Gen8Platform::Broadwell, G::Gt3, F::HaloOrUlt, 3, 2, 3, 8, true, "Intel Iris Pro Graphics 6200"},
    {0x1626, Gen8Platform::Broadwell, G::Gt3, F::Ult, 3, 2, 3, 8, true, "Intel HD Graphics 6000"},
    {0x162a, Gen8Platform::Broadwell, G::Gt3, F::Server, 3, 2, 3, 8, true, "Intel Iris Pro Graphics P6300"},
    {0x162b, Gen8Platform::Broadwell, G::Gt3, F::UltIris, 3, 2, 3, 8, true, "Intel Iris Graphics 6100"},
    {0x162d, Gen8Platform::Broadwell, G::Gt3, F::Workstation, 3, 2, 3, 8, true, "Intel Iris Graphics (Broadwell GT3)"},
    {0x162e, Gen8Platform::Broadwell, G::Gt3, F::Ulx, 3, 2, 3, 8, true, "Intel Iris Graphics (Broadwell GT3)"},
    {0x1632, Gen8Platform::Broadwell, G::Reserved, F::HaloOrUlt, 3, 2, 3, 8, false, "Intel Broadwell graphics (reserved ID)"},
    {0x1636, Gen8Platform::Broadwell, G::Reserved, F::Ult, 3, 2, 3, 8, false, "Intel Broadwell graphics (reserved ID)"},
    {0x163a, Gen8Platform::Broadwell, G::Reserved, F::Server, 3, 2, 3, 8, false, "Intel Broadwell graphics (reserved ID)"},
    {0x163b, Gen8Platform::Broadwell, G::Reserved, F::UltIris, 3, 2, 3, 8, false, "Intel Broadwell graphics (reserved ID)"},
    {0x163d, Gen8Platform::Broadwell, G::Reserved, F::Workstation, 3, 2, 3, 8, false, "Intel Broadwell graphics (reserved ID)"},
    {0x163e, Gen8Platform::Broadwell, G::Reserved, F::Ulx, 3, 2, 3, 8, false, "Intel Broadwell graphics (reserved ID)"},
    {0x22b0, Gen8Platform::Cherryview, G::Cherryview, F::SoC, 1, 1, 2, 8, false, "Intel HD Graphics (Cherry Trail / Braswell)"},
    {0x22b1, Gen8Platform::Cherryview, G::Cherryview, F::SoC, 1, 1, 2, 8, false, "Intel HD Graphics (Cherry Trail / Braswell)"},
    {0x22b2, Gen8Platform::Cherryview, G::Cherryview, F::SoC, 1, 1, 2, 8, false, "Intel HD Graphics (Cherry Trail / Braswell)"},
    {0x22b3, Gen8Platform::Cherryview, G::Cherryview, F::SoC, 1, 1, 2, 8, false, "Intel HD Graphics (Cherry Trail / Braswell)"},
};
constexpr uint32_t kDeviceCount = sizeof(kDevices) / sizeof(kDevices[0]);
static_assert(kDeviceCount == 28, "1.1 lists 24 Broadwell IDs and 1.2 four Cherryview IDs");

}  // namespace

const Gen8EngineInfo& gen8_engine_info(Gen8Engine engine) {
  const uint32_t index = static_cast<uint32_t>(engine);
  return kEngines[index < kGen8EngineCount ? index : 0];
}

const char* gen8_engine_name(Gen8Engine engine) {
  return static_cast<uint32_t>(engine) < kGen8EngineCount ? kEngines[static_cast<uint32_t>(engine)].name : "unknown";
}

const Gen8DeviceInfo* gen8_find_device(uint16_t device_id) {
  for (const Gen8DeviceInfo& d : kDevices)
    if (d.device_id == device_id) return &d;
  return nullptr;
}

uint32_t gen8_device_count() { return kDeviceCount; }

const Gen8DeviceInfo& gen8_device_at(uint32_t index) { return kDevices[index < kDeviceCount ? index : 0]; }

const char* gen8_form_factor_name(Gen8FormFactor form) {
  switch (form) {
    case F::HaloOrUlt: return "halo/ULT";
    case F::Ult: return "ULT";
    case F::Server: return "server";
    case F::UltIris: return "ULT (Iris)";
    case F::Workstation: return "workstation";
    case F::Ulx: return "ULX";
    case F::SoC: return "SoC";
  }
  return "unknown";
}

Gen8EngineMask gen8_engines(const Gen8DeviceInfo& device) {
  Gen8EngineMask mask = engine_bit(Gen8Engine::Rcs) | engine_bit(Gen8Engine::Vcs0) | engine_bit(Gen8Engine::Bcs) | engine_bit(Gen8Engine::Vecs);
  if (device.has_vcs1) mask |= engine_bit(Gen8Engine::Vcs1);
  return mask;
}

bool gen8_has_engine(const Gen8DeviceInfo& device, Gen8Engine engine) {
  return static_cast<uint32_t>(engine) < kGen8EngineCount && (gen8_engines(device) & engine_bit(engine)) != 0;
}

Gen8Features gen8_features(const Gen8DeviceInfo& device) {
  const bool chv = device.platform == Gen8Platform::Cherryview;
  Gen8Features f{};
  f.ppgtt_levels = chv ? 3 : 4;
  f.ppgtt_address_bits = chv ? 32 : 48;
  f.has_llc = !chv;
  f.ggtt_coherent = !chv;
  f.dma_address_bits = 39;
  f.forcewake_domains = chv ? 2 : 1;
  f.forcewake_thread_status = !chv;
  f.frequency_through_punit = chv;
  f.display_vlv_iir = chv;
  f.eu_threads = 7;
  f.timestamp_hz = 12'500'000;
  f.mesa_platform_id = chv ? 13 : 11;
  f.read_only_pages = true;
  f.engine_reset = true;
  return f;
}

Gen8Limits gen8_limits(const Gen8DeviceInfo& device) {
  Gen8Limits l{};
  l.push_constant_bytes = 32u << 10;
  l.max_threads_per_psd = 64;
  if (device.platform == Gen8Platform::Cherryview) {
    l.l3_banks = 2;
    l.max_vs_threads = l.max_hs_threads = l.max_ds_threads = l.max_gs_threads = 80;
    l.max_ps_threads = 128;
    l.max_cs_threads_per_subslice = 42;
    const uint32_t min[4] = {34, 1, 34, 2}, max[4] = {640, 80, 384, 256};
    for (uint32_t i = 0; i < 4; ++i) {
      l.min_urb_entries[i] = min[i];
      l.max_urb_entries[i] = max[i];
    }
    return l;
  }
  // Broadwell: the reserved IDs are treated as GT3, as the kernel does (1.1).
  const bool gt1 = device.gt == G::Gt1;
  const bool gt2 = device.gt == G::Gt2;
  l.l3_banks = gt1 ? 2 : (gt2 ? 4 : 8);
  l.max_vs_threads = l.max_hs_threads = l.max_ds_threads = l.max_gs_threads = 504;
  l.max_ps_threads = 384;
  l.max_cs_threads_per_subslice = gt1 ? 42 : 56;
  const uint32_t min[4] = {64, 0, 34, 8};
  const uint32_t max[4] = {2560, 504, 1536, gt1 ? 690u : 960u};
  for (uint32_t i = 0; i < 4; ++i) {
    l.min_urb_entries[i] = min[i];
    l.max_urb_entries[i] = max[i];
  }
  return l;
}

intel_mem::IntelMemDevice gen8_mem_device(const Gen8DeviceInfo& device, uint8_t revision, bool edram) {
  const intel_mem::Platform platform =
      device.platform == Gen8Platform::Cherryview ? intel_mem::Platform::Cherryview : intel_mem::Platform::Broadwell;
  intel_mem::IntelMemDevice d = intel_mem::make_device(platform, revision);
  d.has_edram = edram && device.platform == Gen8Platform::Broadwell;
  d.mobile = device.platform == Gen8Platform::Cherryview || device.form_factor == F::Ult || device.form_factor == F::UltIris ||
             device.form_factor == F::Ulx;
  return d;
}

Gen8EngineClasses gen8_engine_classes(Gen8EngineMask engines) {
  Gen8EngineClasses c{};
  for (uint32_t i = 0; i < kGen8EngineCount; ++i) {
    if ((engines & (1u << i)) == 0) continue;
    const Gen8EngineInfo& e = kEngines[i];
    const uint16_t bit = static_cast<uint16_t>(1u << e.instance);
    switch (e.engine_class) {
      case EngineClass::Render: c.render |= bit; break;
      case EngineClass::Video: c.video |= bit; break;
      case EngineClass::VideoEnhance: c.video_enhance |= bit; break;
      case EngineClass::Copy: c.copy |= bit; break;
      default: break;
    }
  }
  return c;
}

}  // namespace hardware::intel_gen8
