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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringBringUp.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspFsp.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspPrepare.hpp"

namespace hardware::nv_turing {

namespace {

using S = NvTuringBringUpStatus;
using K = NvTuringEngineKind;
namespace mf = nv_memfifo;

constexpr uint32_t kAllOnes = 0xffffffffu;
constexpr uint32_t kLocalMemoryRange = 0x100ce0;
constexpr uint32_t kUsableFbSizeMib = 0x1183a4;

S from_wait(mf::NvMemFifoWait wait) {
  switch (wait) {
    case mf::NvMemFifoWait::Ok: return S::Ok;
    case mf::NvMemFifoWait::Timeout: return S::Timeout;
    case mf::NvMemFifoWait::BadArgument: return S::BadArgument;
    case mf::NvMemFifoWait::Unsupported: return S::Unsupported;
    case mf::NvMemFifoWait::NoDevice: return S::Dead;
  }
  return S::Failed;
}

// The architectural instance limit of 13.1 for a kind; 0: no limit is checked.
uint8_t limit_of(const NvTuringChip& chip, K kind) {
  switch (kind) {
    case K::Copy: return chip.limits.copy;
    case K::Nvdec: return chip.limits.nvdec;
    case K::Nvenc: return chip.limits.nvenc;
    case K::Nvjpg: return chip.limits.nvjpg;
    case K::Ofa: return chip.limits.ofa;
    default: return 0;
  }
}

}  // namespace

const char* nv_turing_bring_up_status_name(NvTuringBringUpStatus status) {
  switch (status) {
    case S::Ok: return "ok";
    case S::Timeout: return "timeout";
    case S::Dead: return "device does not answer";
    case S::Unsupported: return "not on this chip";
    case S::BadArgument: return "bad argument";
    case S::Mismatch: return "engine table does not match the chip";
    case S::BadVram: return "no usable VRAM";
    case S::Failed: return "failed";
  }
  return "?";
}

Optional<mf::NvMemFifoChip> nv_turing_memfifo_chip(const NvTuringChip& chip) {
  mf::NvMemFifoChip out;
  if (!mf::nvmf_describe_chip(chip.chipset, &out)) [[unlikely]] return {};
  return out;
}

// ---- 7.1 ----

NvTuringBringUpStatus nv_turing_wait_firmware_boot(const NvTuringChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time) {
  const nv_gsp::NvGspChip* gsp = nv_gsp::nv_gsp_chip_by_id(chip.chipset);
  if (gsp == nullptr) [[unlikely]] return S::Unsupported;
  if (!chip.fsp_boot) {
    switch (nv_gsp::nv_gsp_wait_gfw_boot(*gsp, bar0, time)) {
      case nv_gsp::NvGspPrepareStatus::Ok: return S::Ok;
      case nv_gsp::NvGspPrepareStatus::Timeout: return S::Timeout;
      case nv_gsp::NvGspPrepareStatus::DeviceDead: return S::Dead;
      default: return S::Failed;
    }
  }
  nv_gsp::NvGspFsp fsp(bar0, time, *gsp);
  const nv_gsp::NvGspFspResult result = fsp.wait_secure_boot();
  switch (result.status) {
    case nv_gsp::NvGspFspStatus::Ok: return S::Ok;
    case nv_gsp::NvGspFspStatus::SecureBootTimeout: return S::Timeout;
    case nv_gsp::NvGspFspStatus::DeviceDead: return S::Dead;
    default: return S::Failed;
  }
}

// ---- 5.1, 7.2, 15 ----

NvTuringBringUpStatus nv_turing_pmc_enable_all(const NvTuringChip& chip, driver::IRegisterSpace& bar0) {
  if (!chip.non_gsp_path) [[unlikely]] return S::Unsupported;
  bar0.write32(kNvTuringPmcEnable, kAllOnes);
  if (chip.ampere_or_later()) bar0.write32(kNvTuringPmcDeviceEnable, kAllOnes);
  if (bar0.read32(kNvTuringPmcBoot0) == kAllOnes) [[unlikely]] return S::Dead;
  return S::Ok;
}

NvTuringBringUpStatus nv_turing_reset_engine(const NvTuringChip& chip, driver::IRegisterSpace& bar0, uint32_t reset_id) {
  if (!chip.non_gsp_path) [[unlikely]] return S::Unsupported;
  if (reset_id > 31) [[unlikely]] return S::BadArgument;
  const uint32_t reg = chip.ampere_or_later() ? kNvTuringPmcDeviceEnable : kNvTuringPmcEnable;
  const uint32_t bit = 1u << reset_id;
  const uint32_t before = bar0.read32(reg);
  if (before == kAllOnes && bar0.read32(kNvTuringPmcBoot0) == kAllOnes) [[unlikely]] return S::Dead;
  bar0.write32(reg, before & ~bit);
  (void)bar0.read32(reg);   // 5.1: two reads let the reset take effect before the bit is set again
  (void)bar0.read32(reg);
  bar0.write32(reg, (before & ~bit) | bit);
  (void)bar0.read32(reg);
  const uint32_t after = bar0.read32(reg);
  if (after == kAllOnes && bar0.read32(kNvTuringPmcBoot0) == kAllOnes) [[unlikely]] return S::Dead;
  return S::Ok;
}

// ---- 4.4 ----

const char* nv_turing_engine_kind_name(NvTuringEngineKind kind) {
  switch (kind) {
    case K::Graphics: return "GR";
    case K::Copy: return "CE";
    case K::Nvdec: return "NVDEC";
    case K::Nvenc: return "NVENC";
    case K::Nvjpg: return "NVJPG";
    case K::Ofa: return "OFA";
    case K::Sec2: return "SEC2";
    case K::Gsp: return "GSP";
    case K::Ioctrl: return "IOCTRL";
    case K::Fla: return "FLA";
    case K::Other: return "other";
  }
  return "?";
}

NvTuringEngineId nv_turing_engine_id(const NvTuringChip& chip, const mf::NvMemFifoEngine& engine) {
  NvTuringEngineId id;
  id.instance = engine.instance;
  if (!engine.has_type) return id;
  const uint32_t type = engine.type;
  const bool turing = chip.turing();
  switch (type) {
    case mf::kNvmfEngineGr: id.kind = K::Graphics; break;
    case mf::kNvmfEngineCe0:
    case mf::kNvmfEngineCe1:
    case mf::kNvmfEngineCe2:
      // The older numbering (4.4): only Turing's table uses it; the type is the instance.
      if (turing) {
        id.kind = K::Copy;
        id.instance = static_cast<uint8_t>(type - mf::kNvmfEngineCe0);
      }
      break;
    case mf::kNvmfEngineCe: id.kind = K::Copy; break;
    case mf::kNvmfEngineSec2: id.kind = K::Sec2; break;
    case mf::kNvmfEngineNvenc0: id.kind = K::Nvenc; break;
    case mf::kNvmfEngineNvenc1:
      if (turing) {
        id.kind = K::Nvenc;
        id.instance = 1;
      }
      break;
    case mf::kNvmfEngineNvdec: id.kind = K::Nvdec; break;
    case mf::kNvmfEngineIoctrl: id.kind = K::Ioctrl; break;
    case mf::kNvmfEngineGsp: id.kind = K::Gsp; break;
    case mf::kNvmfEngineNvjpg: id.kind = K::Nvjpg; break;
    case mf::kNvmfEngineOfa:
      if (!turing) id.kind = K::Ofa;
      break;
    case mf::kNvmfEngineFla:
      if (!turing) id.kind = K::Fla;
      break;
    default: break;
  }
  return id;
}

const mf::NvMemFifoEngine* NvTuringEngines::find(const NvTuringChip& chip, NvTuringEngineKind kind, uint8_t instance) const {
  for (uint32_t i = 0; i < topology.count; ++i) {
    const NvTuringEngineId id = nv_turing_engine_id(chip, topology.engines[i]);
    if (id.kind == kind && id.instance == instance) return &topology.engines[i];
  }
  return nullptr;
}

NvTuringBringUpStatus nv_turing_classify_engines(const NvTuringChip& chip, const mf::NvMemFifoTopology& topology, NvTuringEngines* out) {
  if (out == nullptr || topology.count > mf::kNvmfPtopMaxEngines) [[unlikely]] return S::BadArgument;
  *out = NvTuringEngines{};
  out->topology = topology;
  bool mismatch = false;
  for (uint32_t i = 0; i < topology.count; ++i) {
    const NvTuringEngineId id = nv_turing_engine_id(chip, topology.engines[i]);
    const uint8_t limit = limit_of(chip, id.kind);
    if (limit != 0 && id.instance >= limit) [[unlikely]] {
      mismatch = true;
      continue;
    }
    const uint32_t bit = id.instance < 32 ? (1u << id.instance) : 0u;
    switch (id.kind) {
      case K::Graphics: ++out->graphics; break;
      case K::Copy: out->copy_mask |= bit; break;
      case K::Nvdec: out->nvdec_mask = static_cast<uint8_t>(out->nvdec_mask | bit); break;
      case K::Nvenc: out->nvenc_mask = static_cast<uint8_t>(out->nvenc_mask | bit); break;
      case K::Nvjpg: out->nvjpg_mask = static_cast<uint8_t>(out->nvjpg_mask | bit); break;
      case K::Ofa: out->ofa_mask = static_cast<uint8_t>(out->ofa_mask | bit); break;
      case K::Sec2: out->sec2 = true; break;
      case K::Gsp: out->gsp = true; break;
      case K::Ioctrl: out->ioctrl = true; break;
      case K::Fla: out->fla = true; break;
      case K::Other: ++out->other; break;
    }
  }
  return mismatch ? S::Mismatch : S::Ok;
}

NvTuringBringUpStatus nv_turing_read_engines(const NvTuringChip& chip, driver::IRegisterSpace& bar0, NvTuringEngines* out) {
  if (out == nullptr) [[unlikely]] return S::BadArgument;
  const Optional<mf::NvMemFifoChip> memfifo = nv_turing_memfifo_chip(chip);
  if (!memfifo.has_value()) [[unlikely]] return S::Unsupported;
  mf::NvMemFifoTopology topology;
  if (!mf::nvmf_ptop_read(memfifo.value(), bar0, &topology)) [[unlikely]] {
    return bar0.read32(kNvTuringPmcBoot0) == kAllOnes ? S::Dead : S::Failed;
  }
  return nv_turing_classify_engines(chip, topology, out);
}

// ---- 4.3 ----

Optional<uint32_t> nv_turing_pramin_window(const NvTuringChip& chip, uint64_t address) {
  const NvTuringPlatform platform = nv_turing_platform(chip);
  const uint64_t base = address >> 16;
  if (base >> platform.pramin_base_bits) [[unlikely]] return {};
  // TARGET (bits 25:24, Turing to Ada) stays 0: video memory.
  return static_cast<uint32_t>(base);
}

// ---- 7.2, 5.5 ----

NvTuringBringUpStatus nv_turing_detect_vram(const NvTuringChip& chip, driver::IRegisterSpace& bar0, mf::NvMemFifoVram* out) {
  if (out == nullptr) [[unlikely]] return S::BadArgument;
  const Optional<mf::NvMemFifoChip> memfifo = nv_turing_memfifo_chip(chip);
  if (!memfifo.has_value()) [[unlikely]] return S::Unsupported;
  switch (mf::nvmf_detect_vram(memfifo.value(), bar0, mf::NvMemFifoVramInputs{}, out)) {
    case mf::NvMemFifoVramStatus::Ok: return S::Ok;
    case mf::NvMemFifoVramStatus::Dead: return S::Dead;
    case mf::NvMemFifoVramStatus::BadValue: return S::BadVram;
    default: return S::Failed;
  }
}

Optional<uint64_t> nv_turing_vram_bytes(const NvTuringChip& chip, driver::IRegisterSpace& bar0) {
  if (nv_turing_platform(chip).vram_from_usable_size) {
    const uint32_t mib = bar0.read32(kUsableFbSizeMib);
    if (mib == 0 || mib == kAllOnes) [[unlikely]] return {};
    return uint64_t{mib} << 20;
  }
  const uint32_t range = bar0.read32(kLocalMemoryRange);
  if (range == kAllOnes) [[unlikely]] return {};
  const uint32_t scale = range & 0xf;
  const uint64_t magnitude = (range >> 4) & 0x3f;
  uint64_t bytes = magnitude << (scale + 20);
  if (range & (1u << 30)) bytes = bytes / 16 * 15;   // ECC_MODE: 15/16 usable
  if (bytes == 0) [[unlikely]] return {};
  return bytes;
}

mf::NvMemFifoVpr nv_turing_vpr_state(const NvTuringChip& chip, driver::IRegisterSpace& bar0) {
  if (!chip.non_gsp_path) return mf::NvMemFifoVpr::GspOwned;
  const Optional<mf::NvMemFifoChip> memfifo = nv_turing_memfifo_chip(chip);
  if (!memfifo.has_value()) [[unlikely]] return mf::NvMemFifoVpr::NotPresent;
  return mf::nvmf_vpr_check(memfifo.value(), bar0);
}

uint64_t NvTuringFbSetup::debug_bytes() const {
  const uint64_t big = big_page_shift < 63 ? (uint64_t{1} << big_page_shift) : 0;
  return big > 0x1000 ? big : 0x1000;
}

NvTuringBringUpStatus nv_turing_fb_setup(const NvTuringChip& chip, driver::IRegisterSpace& bar0, const NvTuringFbSetup& setup) {
  if (!chip.non_gsp_path) [[unlikely]] return S::Unsupported;
  if ((setup.big_page_shift != 16 && setup.big_page_shift != 17) || (setup.flush_page & 0xfff) != 0 ||
      (setup.debug_write & 0xfff) != 0 || (setup.debug_read & 0xfff) != 0) [[unlikely]] {
    return S::BadArgument;
  }
  const Optional<mf::NvMemFifoChip> memfifo = nv_turing_memfifo_chip(chip);
  if (!memfifo.has_value()) [[unlikely]] return S::Unsupported;
  mf::NvMemFifoMmuSetup mmu;
  // Volta and later take the big page size from the instance block (5.5).
  mmu.big_page = mf::NvMemFifoBigPage::PerInstance;
  mmu.debug_write.aperture = mf::NvMemFifoAperture::Vram;
  mmu.debug_write.address = setup.debug_write;
  mmu.debug_read.aperture = mf::NvMemFifoAperture::Vram;
  mmu.debug_read.address = setup.debug_read;
  mmu.debug_bytes = setup.debug_bytes();
  // Check the buffer words before anything is written, so a refused set-up leaves the registers alone.
  if (!mf::nvmf_debug_buffer_word(mmu.debug_write).has_value() || !mf::nvmf_debug_buffer_word(mmu.debug_read).has_value() ||
      setup.flush_page >= (uint64_t{1} << 40)) [[unlikely]] {
    return S::BadArgument;
  }
  const S flush = from_wait(mf::nvmf_set_flush_page(memfifo.value(), bar0, setup.flush_page));
  if (flush != S::Ok) [[unlikely]] return flush;
  return from_wait(mf::nvmf_mmu_setup(memfifo.value(), bar0, mmu));
}

}  // namespace hardware::nv_turing
