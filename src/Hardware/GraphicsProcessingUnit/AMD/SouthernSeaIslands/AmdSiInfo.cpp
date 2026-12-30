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

#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiInfo.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiDma.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiSmc.hpp"

namespace hardware::amd_si {

namespace g6 = reg::gfx6;
namespace g7 = reg::gfx7;
namespace d = amd_core::uapi::drm;
using amd_core::InfoBlock;
using amd_core::InfoFirmware;

uint32_t info_family(Chip chip) {
  const ChipInfo& info = chip_info(chip);
  if (!is_gfx7(info)) return d::kAmdgpuFamilySi;
  return info.apu ? d::kAmdgpuFamilyKv : d::kAmdgpuFamilyCi;
}

uint32_t info_vram_type(const ChipInfo& info, const MemoryInfo& memory) {
  if (info.apu) return d::kAmdgpuVramTypeUnknown;   // the memory type of an APU is in the VBIOS (D4b)
  if (memory.type == MemoryType::Gddr5) return d::kAmdgpuVramTypeGddr5;
  if (memory.type == MemoryType::Ddr3) return d::kAmdgpuVramTypeDdr3;
  return d::kAmdgpuVramTypeUnknown;
}

uint32_t info_vram_bit_width(Generation generation, uint32_t mc_shared_chmap, uint32_t mc_arb_ramcfg) {
  return channel_count(mc_shared_chmap) * channel_bits(generation, mc_arb_ramcfg);
}

void fill_info_state(const InfoFacts& facts, amd_core::AmdInfoDeviceState& out) {
  out = {};
  const ChipInfo& info = chip_info(facts.identity.chip);
  const Geometry& g = info.geometry;
  out.device_id = facts.identity.device;
  out.chip_rev = facts.internal_revision;
  out.external_rev = facts.external_revision;
  out.pci_rev = facts.identity.revision;
  out.family = info_family(info.chip);
  out.max_shader_engines = g.shader_engines;
  out.max_sh_per_se = g.shs_per_se;
  // 15.5: the clock the GPU counter runs at, in 10 kHz units (0 while the VBIOS reference clock is unknown and no fixed TCLK applies).
  out.xclk_10khz = timer_reference_khz(info.generation, info.apu, facts.reference_khz, facts.cg_clkpin_cntl, facts.cg_clkpin_cntl_2,
                                       facts.general_pwrmgt) / 10;
  out.dpm_enabled = false;
  out.default_sclk = facts.default_sclk_10khz;
  out.default_mclk = facts.default_mclk_10khz;
  out.backend_enable_mask = facts.gfx.rbs.enabled_mask;
  out.max_backends_per_se = g.rbs_per_se;
  out.max_hw_contexts = kHardwareContexts;
  out.apu = info.apu;
  out.max_pfn = facts.vm.pages;
  out.fragment_size = kVmFragmentLimit;
  out.cpu_page_size = 4096;
  out.cu_active_number = facts.gfx.active_cu_count;
  const uint32_t ses = g.shader_engines < kMaxShaderEngines ? g.shader_engines : kMaxShaderEngines;
  const uint32_t shs = g.shs_per_se < kMaxShPerSe ? g.shs_per_se : kMaxShPerSe;
  uint32_t ao_mask = 0;
  for (uint32_t se = 0; se < ses; ++se) {
    for (uint32_t sh = 0; sh < shs; ++sh) {
      const uint32_t active = facts.gfx.active_cus[se][sh];
      const uint32_t ao = always_on_cus(active);
      out.cu_bitmap[se * 4 + sh] = active;
      out.cu_ao_bitmap[se * 4 + sh] = ao;
      // The mask holds SEs 0 and 1 (bit SE * 16 + SH * 8), as the RLC register of 15.3 does.
      if (se < 2) ao_mask |= (ao & 0xFF) << (se * 16 + sh * 8);
    }
  }
  out.cu_ao_mask = ao_mask;
  out.ce_ram_size = is_gfx7(info) ? 0x8000 : 0;   // 10.6 gives the CE RAM size for GFX7 only (status file)
  out.vram_type = info_vram_type(info, facts.memory);
  out.vram_bit_width = info_vram_bit_width(info.generation, facts.mc_shared_chmap, facts.mc_arb_ramcfg);
  out.wave_front_size = 64;
  out.max_gprs = kShaderGprs;
  out.max_cu_per_sh = g.cus_per_sh;
  out.max_texture_channel_caches = g.texture_channel_caches;
  out.gs_vgt_table_depth = g.gs_vertex_table_depth;
}

amd_core::AmdInfoBlock info_block(const InfoFacts& facts, InfoBlock which) {
  const ChipInfo& info = chip_info(facts.identity.chip);
  amd_core::AmdInfoBlock b;
  switch (which) {
    case InfoBlock::kGfx:
      b.present = true;
      b.valid = facts.engines_running;
      b.major = is_gfx7(info) ? 7 : 6;
      b.instances = 1;
      break;
    case InfoBlock::kSdma:
      // GFX6: the DMA engine of 10.8; GFX7: SDMA (10.9). Two engines on every chip (5.6).
      b.present = true;
      b.valid = facts.engines_running;
      b.major = is_gfx7(info) ? 2 : 1;
      b.instances = kDmaEngineCount;
      break;
    case InfoBlock::kUvd:
      // Listed by the chip table; not valid until the engine runs (checklist I2).
      b.present = has_uvd(info);
      b.major = info.uvd_major;
      b.minor = info.uvd_minor;
      b.instances = b.present ? 1 : 0;
      break;
    case InfoBlock::kVce:
      b.present = has_vce(info);
      b.major = info.vce_major;
      b.minor = info.vce_minor;
      b.instances = b.present ? 1 : 0;
      break;
    default:   // VCN, JPEG and VPE came after these chips
      break;
  }
  return b;
}

uint32_t info_user_rings(const InfoFacts& facts, uint32_t hw_ip) {
  if (!facts.engines_running) return 0;
  if (hw_ip == d::kAmdgpuHwIpGfx) return facts.gfx_ring_ready ? 1 : 0;
  if (hw_ip == d::kAmdgpuHwIpCompute) return facts.compute_rings_ready;
  if (hw_ip == d::kAmdgpuHwIpDma) return facts.dma_rings_ready;
  return 0;   // UVD and VCE do not run yet (I2)
}

amd_core::AmdInfoFirmware info_firmware(const AmdSiFirmware* firmware, InfoFirmware which, uint32_t index) {
  amd_core::AmdInfoFirmware out;
  if (firmware == nullptr || !firmware->loaded()) return out;
  FirmwareKind kind;
  switch (which) {
    case InfoFirmware::kMe: kind = FirmwareKind::Me; break;
    case InfoFirmware::kPfp: kind = FirmwareKind::Pfp; break;
    case InfoFirmware::kCe: kind = FirmwareKind::Ce; break;
    case InfoFirmware::kRlc: kind = FirmwareKind::Rlc; break;
    case InfoFirmware::kMec1: kind = FirmwareKind::Mec; break;
    case InfoFirmware::kMec2: kind = FirmwareKind::Mec2; break;
    case InfoFirmware::kGmc: kind = FirmwareKind::Mc; break;
    case InfoFirmware::kSmc: kind = FirmwareKind::Smc; break;
    case InfoFirmware::kSdma:
      kind = FirmwareKind::Sdma;
      // Engine 1 runs its own image when there is one, else the shared one (7.10).
      if (index == 1 && firmware->image(FirmwareKind::Sdma1).present()) kind = FirmwareKind::Sdma1;
      break;
    default:
      return out;   // images these chips do not have (UVD / VCE are I2's)
  }
  const AmdSiFirmwareImage& image = firmware->image(kind);
  if (!image.present()) return out;
  out.version = image.ucode_version();
  out.feature = image.feature_version();
  return out;
}

namespace {

struct MmrRange {
  uint32_t byte_offset;
  uint16_t count;
  bool banked;
};

// The registers section 17 names for user space (and the status registers of 5.2), as byte offsets.
constexpr MmrRange kGfx6Mmr[] = {
    {g6::kGrbmStatus, 1, false},
    {g6::kGrbmStatus2, 1, false},
    {g6::kGrbmStatusSe0, 1, false},
    {g6::kGrbmStatusSe1, 1, false},
    {g6::kSrbmStatus, 1, false},
    {g6::kSrbmStatus2, 1, false},
    {g6::kDmaStatusReg, 1, false},
    {g6::kDmaStatusReg + kDmaEngineStride, 1, false},
    {g6::kMcArbRamcfg, 1, false},
    {g6::kGbAddrConfig, 1, false},
    {g6::kGbTileMode0, kTileModeCount, false},
    {g6::kCcRbBackendDisable, 1, true},
    {g6::kGcUserRbBackendDisable, 1, true},
    {g6::kPaScRasterConfig, 1, true},
};
constexpr MmrRange kGfx7Mmr[] = {
    {g7::kGrbmStatus, 1, false},
    {g7::kGrbmStatus2, 1, false},
    {g7::kGrbmStatusSe0, 1, false},
    {g7::kGrbmStatusSe1, 1, false},
    {g7::kGrbmStatusSe2, 1, false},
    {g7::kGrbmStatusSe3, 1, false},
    {g7::kSrbmStatus, 1, false},
    {g7::kSrbmStatus2, 1, false},
    {g7::kSdma0StatusReg, 1, false},
    {g7::kSdma0StatusReg + kDmaEngineStride, 1, false},
    {g7::kCpStat, 1, false},
    {g7::kCpStalledStat1, 1, false},
    {g7::kCpStalledStat2, 1, false},
    {g7::kCpStalledStat3, 1, false},
    {g7::kCpCpfBusyStat, 1, false},
    {g7::kCpCpfStalledStat1, 1, false},
    {g7::kCpCpfStatus, 1, false},
    {g7::kCpCpcStatus, 1, false},
    {g7::kCpCpcBusyStat, 1, false},
    {g7::kMcArbRamcfg, 1, false},
    {g7::kGbAddrConfig, 1, false},
    {g7::kGbTileMode0, kTileModeCount, false},
    {g7::kGbMacrotileMode0, kMacroTileModeCount, false},
    {g7::kCcRbBackendDisable, 1, true},
    {g7::kGcUserRbBackendDisable, 1, true},
    {g7::kPaScRasterConfig, 1, true},
};

}  // namespace

bool read_mmr_allowed(Generation generation, uint32_t dword, bool* banked) {
  const ArrayView<const MmrRange> list = generation == Generation::Gfx6 ? ArrayView<const MmrRange>(kGfx6Mmr) : ArrayView<const MmrRange>(kGfx7Mmr);
  for (const MmrRange& range : list) {
    const uint32_t first = range.byte_offset / 4;
    // Unsigned: below `first` wraps past `count`.
    if (dword - first < range.count) {
      *banked = range.banked;
      return true;
    }
  }
  return false;
}

void AmdSiInfo::set_facts(const InfoFacts& facts) {
  kernel::ScopedMutex lock(facts_mutex_);
  facts_ = facts;
}

InfoFacts AmdSiInfo::facts() {
  kernel::ScopedMutex lock(facts_mutex_);
  return facts_;
}

bool AmdSiInfo::accel_working() { return facts().engines_running; }

// The CRTCs are the DisplayCore unit's (checklist I1); until then no DRM CRTC object exists to name.
Optional<uint32_t> AmdSiInfo::crtc_index(uint32_t) { return {}; }

amd_core::AmdInfoBlock AmdSiInfo::block(InfoBlock which) { return info_block(facts(), which); }

uint32_t AmdSiInfo::user_rings(uint32_t hw_ip) { return info_user_rings(facts(), hw_ip); }

// GFX6 / GFX7 have no user-mode queues (MES came with GC 10+).
uint32_t AmdSiInfo::userq_slots(uint32_t) { return 0; }

uint64_t AmdSiInfo::gpu_clock_counter() {
  const bool gfx6 = access_.generation() == Generation::Gfx6;
  kernel::ScopedMutex lock(clock_mutex_);
  // Latch the counter, then read the two halves of the latched value.
  access_.write(gfx6 ? g6::kRlcCaptureGpuClockCount : g7::kRlcCaptureGpuClockCount, 1);
  const uint64_t low = access_.read(gfx6 ? g6::kRlcGpuClockCountLsb : g7::kRlcGpuClockCountLsb);
  const uint64_t high = access_.read(gfx6 ? g6::kRlcGpuClockCountMsb : g7::kRlcGpuClockCountMsb);
  return low | high << 32;
}

amd_core::AmdInfoFirmware AmdSiInfo::firmware(InfoFirmware which, uint32_t index) { return info_firmware(firmware_, which, index); }

amd_core::AmdInfoCounters AmdSiInfo::counters() {
  // Kernel buffers are pinned: nothing moves or is evicted, and the CPU never faults on video memory.
  amd_core::AmdInfoCounters c;
  c.vram_lost = facts().vram_lost;
  return c;
}

amd_core::AmdInfoMemory AmdSiInfo::memory() {
  const InfoFacts f = facts();
  amd_core::AmdInfoMemory m;
  m.real_vram = f.vram_bytes;
  m.visible_vram = f.visible_vram_bytes;
  m.vram_pinned = f.vram_pinned;
  m.visible_pinned = f.visible_pinned;
  m.gtt_size = f.gtt_bytes;
  m.gart_pinned = f.gtt_pinned;
  m.vram_manager_used = true;
  m.vram_usage = f.vram_pinned;
  m.visible_vram_usage = f.visible_pinned;
  m.gtt_usage = f.gtt_pinned;
  return m;
}

// No GDS, GWS or OA space is handed to user submissions (the document gives no partition sizes; status file).
amd_core::AmdInfoGds AmdSiInfo::gds() { return {}; }

void AmdSiInfo::device_state(amd_core::AmdInfoDeviceState& out) { fill_info_state(facts(), out); }

// CP graphics shadowing and the SDMA context save area came with GC 11 / SDMA 6.
Optional<amd_core::AmdInfoGfxShadow> AmdSiInfo::gfx_shadow(bool) { return {}; }
Optional<amd_core::AmdInfoSdmaCsa> AmdSiInfo::sdma_csa() { return {}; }

// The VCE clock states are the power manager's (checklist J5).
Optional<amd_core::AmdInfoVceClock> AmdSiInfo::vce_clock_state(uint32_t) { return {}; }

// No ATOM context until the VBIOS is read (checklist D4b).
void AmdSiInfo::set_vbios(ConstByteView image, const amd_atom::AtomStrings* strings, uint32_t firmware_revision) {
  kernel::ScopedMutex lock(facts_mutex_);
  vbios_image_ = image;
  vbios_strings_ = strings;
  vbios_revision_ = firmware_revision;
}

ConstByteView AmdSiInfo::vbios() {
  kernel::ScopedMutex lock(facts_mutex_);
  return vbios_image_;
}

namespace {
// A NUL-terminated field of AtomStrings as the bytes before its NUL (the core copies up to the uapi field size and zero-fills the rest).
template <uint64_t N>
ConstByteView text_view(const char (&field)[N]) {
  uint64_t length = 0;
  while (length < N && field[length] != 0) ++length;
  return ConstByteView(reinterpret_cast<const uint8_t*>(field), length);   // char and uint8_t share size and alignment
}
}  // namespace

// VBIOS INFO: the identification strings and the FirmwareInfo revision; absent (no ATOM context) without a VBIOS.
Optional<amd_core::AmdInfoVbiosAtom> AmdSiInfo::vbios_atom() {
  kernel::ScopedMutex lock(facts_mutex_);
  if (!vbios_strings_) return {};
  amd_core::AmdInfoVbiosAtom atom;
  atom.name = text_view(vbios_strings_->name);
  atom.part_number = text_view(vbios_strings_->part_number);
  atom.version_string = text_view(vbios_strings_->version);
  atom.date = text_view(vbios_strings_->date);
  atom.version = vbios_revision_;
  return atom;
}

// Only reached with dynamic power management on (J5); without it there is no sensor to read.
bool AmdSiInfo::dpm_enabled() {
  IAmdSiDpmSensors* sensors = __atomic_load_n(&sensors_, __ATOMIC_ACQUIRE);
  return sensors != nullptr && sensors->dpm_running();
}

// si_dpm_read_sensor (the reference drivers; status file, open-gap table): the current level's engine and memory clock and the temperature;
// every other sensor is not supported on these parts (EINVAL, as the INFO query reports an unsupported one).
int AmdSiInfo::read_sensor(amd_core::InfoSensor sensor, uint32_t* value) {
  IAmdSiDpmSensors* sensors = __atomic_load_n(&sensors_, __ATOMIC_ACQUIRE);
  if (sensors == nullptr) [[unlikely]] return amd_core::info_err::kEinval;
  switch (sensor) {
    case amd_core::InfoSensor::kGfxSclk:
    case amd_core::InfoSensor::kGfxMclk: {
      uint32_t sclk = 0, mclk = 0;
      if (!sensors->current_clocks(&sclk, &mclk)) [[unlikely]] return amd_core::info_err::kEinval;
      *value = sensor == amd_core::InfoSensor::kGfxSclk ? sclk : mclk;
      return 0;
    }
    case amd_core::InfoSensor::kGpuTemp: {
      int32_t milli = 0;
      if (!sensors->temperature(&milli)) [[unlikely]] return amd_core::info_err::kEinval;
      *value = static_cast<uint32_t>(milli < 0 ? 0 : milli);
      return 0;
    }
    default: return amd_core::info_err::kEinval;
  }
}

// GFX6 / GFX7 have no RAS block.
Optional<uint64_t> AmdSiInfo::ras_features() { return {}; }

// The codec table is the video engines' (checklist I2).
Optional<ArrayView<const amd_core::AmdInfoVideoCodec>> AmdSiInfo::video_codecs(bool) { return {}; }

bool AmdSiInfo::read(uint32_t se, uint32_t sh, uint32_t dword_offset, uint32_t* value) {
  bool banked = false;
  if (!read_mmr_allowed(access_.generation(), dword_offset, &banked)) [[unlikely]] return false;
  const uint32_t offset = dword_offset * 4;   // allowed offsets are below 0x40000 / 4
  if (!banked) {
    *value = access_.read(offset);
    return true;
  }
  // A dimension with every bit set broadcasts (the GRBM_GFX_INDEX broadcast bits of 6.3).
  AmdSiRegisterAccess::GrbmSelection selection(access_, se, sh);
  *value = access_.read(offset);
  return true;
}

}  // namespace hardware::amd_si
