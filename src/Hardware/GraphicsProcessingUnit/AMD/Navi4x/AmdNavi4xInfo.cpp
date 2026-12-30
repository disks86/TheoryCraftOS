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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xInfo.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreUapiTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomFirmwareInfo.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomMasterTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xDebug.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xMqd.hpp"

namespace hardware::amd_navi4x {

namespace {

namespace d = amd_core::uapi::drm;
using amd_core::InfoBlock;
using amd_core::InfoFirmware;
using amd_core::InfoSensor;
using amd_fw::SmuStatus;

constexpr uint32_t codec_pixels(uint32_t width, uint32_t height) { return width * height; }

// 13.1 (decode: H.264 level 5.2, HEVC level 6.2 as 186, VP9, AV1, JPEG; encode: H.264, HEVC, AV1).
constexpr amd_core::AmdInfoVideoCodec kDecode[] = {
    {d::kAmdgpuInfoVideoCapsCodecIdxMpeg4Avc, 4096, 4096, codec_pixels(4096, 4096), 52},
    {d::kAmdgpuInfoVideoCapsCodecIdxHevc, 8192, 4352, codec_pixels(8192, 4352), 186},
    {d::kAmdgpuInfoVideoCapsCodecIdxVp9, 8192, 4352, codec_pixels(8192, 4352), 0},
    {d::kAmdgpuInfoVideoCapsCodecIdxAv1, 8192, 4352, codec_pixels(8192, 4352), 0},
    {d::kAmdgpuInfoVideoCapsCodecIdxJpeg, 16384, 16384, codec_pixels(16384, 16384), 0},
};
constexpr amd_core::AmdInfoVideoCodec kEncode[] = {
    {d::kAmdgpuInfoVideoCapsCodecIdxMpeg4Avc, 4096, 4096, codec_pixels(4096, 4096), 0},
    {d::kAmdgpuInfoVideoCapsCodecIdxHevc, 8192, 4352, codec_pixels(8192, 4352), 0},
    {d::kAmdgpuInfoVideoCapsCodecIdxAv1, 8192, 4352, codec_pixels(8192, 4352), 0},
};

constexpr uint32_t discovery_word(const IpVersion& v) { return uint32_t{v.major} << 16 | uint32_t{v.minor} << 8 | uint32_t{v.revision}; }

// A NUL-terminated AtomStrings field as the bytes before its NUL (the core copies up to the uapi field size and zero-fills the rest).
template <uint64_t N>
ConstByteView text_view(const char (&field)[N]) {
  uint64_t length = 0;
  while (length < N && field[length] != 0) ++length;
  // char and uint8_t have the same size and alignment, and the field outlives the view (it is the image's, kept by the device).
  return ConstByteView(reinterpret_cast<const uint8_t*>(field), length);
}

amd_core::AmdInfoFirmware both(uint32_t version, uint32_t feature) { return amd_core::AmdInfoFirmware{version, feature}; }

}  // namespace

ArrayView<const amd_core::AmdInfoVideoCodec> video_decode_codecs() { return ArrayView<const amd_core::AmdInfoVideoCodec>(kDecode); }
ArrayView<const amd_core::AmdInfoVideoCodec> video_encode_codecs() { return ArrayView<const amd_core::AmdInfoVideoCodec>(kEncode); }

amd_core::AmdInfoGfxShadow gfx_shadow_info() {
  amd_core::AmdInfoGfxShadow s;
  s.shadow_size = kUserShadowBytes;
  s.shadow_alignment = kUserBufferAlignment;
  s.csa_size = kUserFwWorkAreaBytes;
  s.csa_alignment = kUserBufferAlignment;
  s.eop_size = kUserEopBytes;
  s.eop_alignment = kUserBufferAlignment;
  return s;
}

amd_core::AmdInfoSdmaCsa sdma_csa_info() { return amd_core::AmdInfoSdmaCsa{kSdmaCsaBytes, kSdmaCsaAlignment}; }

uint32_t info_vram_type(amd_atom::AtomMemoryKind kind) {
  using K = amd_atom::AtomMemoryKind;
  switch (kind) {
    case K::Ddr2: return d::kAmdgpuVramTypeDdr2;
    case K::Ddr3: return d::kAmdgpuVramTypeDdr3;
    case K::Ddr4: return d::kAmdgpuVramTypeDdr4;
    case K::Lpddr4: return d::kAmdgpuVramTypeLpddr4;
    case K::Ddr5: return d::kAmdgpuVramTypeDdr5;
    case K::Lpddr5: return d::kAmdgpuVramTypeLpddr5;
    case K::Gddr5: return d::kAmdgpuVramTypeGddr5;
    case K::Gddr6: return d::kAmdgpuVramTypeGddr6;
    case K::Hbm2:
    case K::Hbm2e:
    case K::Hbm3: return d::kAmdgpuVramTypeHbm;
    case K::Hbm3e: return d::kAmdgpuVramTypeHbm3e;
    case K::Unknown: break;
  }
  return d::kAmdgpuVramTypeUnknown;
}

VbiosInfoFacts read_vbios_info_facts(const amd_atom::AmdAtomImage& image, uint32_t bios_scratch4) {
  VbiosInfoFacts f;
  // AtomBios.md 15.1: on Navi 10 and later the counter clock is gfx_info's timer reference; smu_info's core reference otherwise.
  uint32_t clock = 0;
  if (amd_atom::gpu_timer_reference_clock(image, &clock) == amd_atom::AtomError::None ||
      amd_atom::core_reference_clock(image, &clock) == amd_atom::AtomError::None) {
    f.xclk_10khz = clock;
  }
  amd_atom::AtomFirmwareInfo info;
  if (amd_atom::read_firmware_info(image, &info) == amd_atom::AtomError::None && info.boot_values_present) {
    f.boot_sclk_10khz = info.boot_sclk_10khz;
    f.boot_mclk_10khz = info.boot_mclk_10khz;
  }
  // GC 12 boards describe their memory in umc_info 4.0 (AtomBios.md 9.2).
  amd_atom::AtomMemoryInfo memory;
  if (amd_atom::memory_from_umc_info(image, bios_scratch4, &memory) == amd_atom::AtomError::None) {
    f.vram_type = info_vram_type(amd_atom::memory_kind(memory));
    f.vram_bit_width = memory.width_bits;
  }
  return f;
}

amd_core::AmdInfoBlock info_block(const IpVersion& gc, const IpVersion& sdma, uint32_t sdma_engines, const IpVersion& vcn,
                                  uint32_t vcn_instances, bool engines_running, InfoBlock which) {
  amd_core::AmdInfoBlock b;
  switch (which) {
    case InfoBlock::kGfx:
      b.present = true;
      b.valid = engines_running;
      b.major = gc.major;
      b.minor = gc.minor;
      b.discovery = discovery_word(gc);
      b.instances = 1;
      break;
    case InfoBlock::kSdma:
      b.present = sdma_engines != 0;
      b.valid = b.present && engines_running;
      b.major = sdma.major;
      b.minor = sdma.minor;
      b.discovery = discovery_word(sdma);
      b.instances = sdma_engines;
      break;
    case InfoBlock::kVcn:
    case InfoBlock::kJpeg:
      // VCN 5.0.0 and its JPEG 5.0.0 (one decode ring per instance): the kernel brings them up (H6a, AmdNavi4xVideo) but no user
      // command submission reaches their rings yet (H6b): present, not valid, so HW_IP_INFO answers zeros and HW_IP_COUNT refuses them.
      b.present = vcn_instances != 0 && vcn.major != 0;
      b.valid = false;
      b.major = vcn.major;
      b.minor = vcn.minor;
      b.discovery = discovery_word(vcn);
      b.instances = b.present ? vcn_instances : 0;
      b.rings_per_instance = which == InfoBlock::kJpeg && b.present ? 1 : 0;
      break;
    case InfoBlock::kUvd:
    case InfoBlock::kVce:
    case InfoBlock::kVpe:
      break;   // not on a Navi 4x (VPE is an APU block)
  }
  return b;
}

// --- AmdNavi4xInfo ------------------------------------------------------------------------------------------------------------------------

namespace {
bool running(const AmdNavi4xDevice& device, const UniquePointer<AmdNavi4xEngines>& engines) {
  return device.started() && engines && engines->running() && !engines->suspended();
}
}  // namespace

bool AmdNavi4xInfo::accel_working() {
  kernel::ScopedMutex guard(device_.lifecycle_);
  return running(device_, device_.engines_);
}

// The CRTCs are the display unit's (DCN 4.0.1, checklist H6); this device creates no DRM CRTC object.
Optional<uint32_t> AmdNavi4xInfo::crtc_index(uint32_t) { return {}; }

amd_core::AmdInfoBlock AmdNavi4xInfo::block(InfoBlock which) {
  kernel::ScopedMutex guard(device_.lifecycle_);
  const DeviceFacts& f = device_.facts_;
  return info_block(f.gc, f.sdma, f.sdma_engines, f.vcn, f.vcn_instances, running(device_, device_.engines_), which);
}

uint32_t AmdNavi4xInfo::user_rings(uint32_t hw_ip) {
  kernel::ScopedMutex guard(device_.lifecycle_);
  if (!running(device_, device_.engines_)) return 0;
  const AmdNavi4xEngines& e = *device_.engines_;
  // Every kernel ring the bring-up kept passed its ring and IB tests (10.7); the bring-up fails otherwise.
  if (hw_ip == d::kAmdgpuHwIpGfx) return e.gfx_ring() ? 1 : 0;
  if (hw_ip == d::kAmdgpuHwIpCompute) return e.compute_rings();
  if (hw_ip == d::kAmdgpuHwIpDma) return (e.sdma_ring(0) ? 1u : 0u) + (e.sdma_ring(1) ? 1u : 0u);
  return 0;   // VCN / JPEG rings are the VideoCodecs unit's (H6)
}

// User queues (section 17: ioctls 0x16-0x18) are not offered by this unit: no slots.
uint32_t AmdNavi4xInfo::userq_slots(uint32_t) { return 0; }

int AmdNavi4xInfo::runtime_resume() {
  kernel::ScopedMutex guard(device_.lifecycle_);
  // No runtime power management: the device is awake whenever its engines run.
  if (device_.engines_ && device_.engines_->suspended()) [[unlikely]] return info_errno::kEbusy;
  if (!running(device_, device_.engines_)) [[unlikely]] return info_errno::kEnodev;
  return 0;
}

uint64_t AmdNavi4xInfo::gpu_clock_counter() {
  kernel::ScopedMutex guard(device_.lifecycle_);
  if (!device_.mmio_) [[unlikely]] return 0;
  return read_gpu_clock(*device_.mmio_);
}

amd_core::AmdInfoFirmware AmdNavi4xInfo::firmware(InfoFirmware which, uint32_t index) {
  kernel::ScopedMutex guard(device_.lifecycle_);
  const AmdNavi4xEngines* e = device_.engines_ ? device_.engines_.get() : nullptr;
  if (!e) return {};
  const AmdNavi4xEngines::FirmwareVersions& v = e->firmware_versions();
  const AmdNavi4xPsp* psp = e->psp();
  const PspVersions none;
  const PspVersions& p = psp ? psp->versions() : none;
  auto ta = [&](amd_fw::TaImage image) {
    const uint32_t version = p.ta[static_cast<uint32_t>(image)];
    return both(version, version);
  };
  switch (which) {
    case InfoFirmware::kMe: return both(v.me, v.me_feature);
    case InfoFirmware::kPfp: return both(v.pfp, v.pfp_feature);
    case InfoFirmware::kRlc: return both(v.rlc, v.rlc_feature);
    case InfoFirmware::kRlcSrlc: return both(v.rlc_srlc, v.rlc_srlc_feature);
    case InfoFirmware::kRlcSrlg: return both(v.rlc_srlg, v.rlc_srlg_feature);
    case InfoFirmware::kRlcSrls: return both(v.rlc_srls, v.rlc_srls_feature);
    case InfoFirmware::kMec1: return both(v.mec, v.mec_feature);
    case InfoFirmware::kSdma: return index < device_.facts_.sdma_engines ? both(v.sdma, v.sdma_feature) : amd_core::AmdInfoFirmware{};
    case InfoFirmware::kImu: return both(v.imu, 0);
    case InfoFirmware::kMes: return both(e->mes() ? e->mes()->version_word(kMesPipeScheduler) : 0, 0);
    case InfoFirmware::kMesKiq: return both(e->mes() ? e->mes()->version_word(kMesPipeKiq) : 0, 0);
    case InfoFirmware::kSmc: return both(e->smu() ? e->smu()->firmware_version() : 0, 0);
    // The VCN microcode version of the running video engines (H6a); 0 while video is off.
    case InfoFirmware::kVcn: return both(e->video() ? e->video()->firmware_version() : 0, 0);
    case InfoFirmware::kSos: return both(p.sos, p.sos_feature);
    case InfoFirmware::kToc: return both(p.toc, p.toc_feature);
    case InfoFirmware::kAsd: return ta(amd_fw::TaImage::Asd);
    case InfoFirmware::kTaXgmi: return ta(amd_fw::TaImage::Xgmi);
    case InfoFirmware::kTaRas: return ta(amd_fw::TaImage::Ras);
    case InfoFirmware::kTaHdcp: return ta(amd_fw::TaImage::Hdcp);
    case InfoFirmware::kTaDtm: return ta(amd_fw::TaImage::Dtm);
    case InfoFirmware::kTaRap: return ta(amd_fw::TaImage::Rap);
    case InfoFirmware::kTaSecureDisplay: return ta(amd_fw::TaImage::SecureDisplay);
    // GC 12 has no second MEC image, no CE, no MC microcode, no RLCP/RLCV (RLC v2.3/v2.4), no MP5, UVD or VCE; CAP is a virtual
    // function's; DMCUB is the display unit's (H6c); VPE is an APU block.
    case InfoFirmware::kMec2:
    case InfoFirmware::kCe:
    case InfoFirmware::kGmc:
    case InfoFirmware::kRlcp:
    case InfoFirmware::kRlcv:
    case InfoFirmware::kMp5:
    case InfoFirmware::kUvd:
    case InfoFirmware::kVce:
    case InfoFirmware::kCap:
    case InfoFirmware::kDmcu:
    case InfoFirmware::kDmcub:
    case InfoFirmware::kVpe:
      break;
  }
  return {};
}

amd_core::AmdInfoCounters AmdNavi4xInfo::counters() {
  kernel::ScopedMutex guard(device_.lifecycle_);
  // Kernel buffers are pinned: nothing moves or is evicted, and the CPU never faults on video memory.
  amd_core::AmdInfoCounters c;
  c.vram_lost = device_.facts_.vram_lost;
  return c;
}

amd_core::AmdInfoMemory AmdNavi4xInfo::memory() {
  kernel::ScopedMutex guard(device_.lifecycle_);
  amd_core::AmdInfoMemory m;
  m.real_vram = device_.facts_.vram_bytes;
  m.vram_manager_used = true;
  AmdNavi4xEngines* e = device_.engines_ ? device_.engines_.get() : nullptr;
  if (!e || !e->running()) {
    // Identification only: nothing placed yet; the CPU reaches the aperture's mapped part.
    m.visible_vram = device_.facts_.aperture_bytes < m.real_vram ? device_.facts_.aperture_bytes : m.real_vram;
    return m;
  }
  const MemoryPlan& plan = e->memory().plan();
  m.visible_vram = plan.visible_bytes;
  const AmdNavi4xVram::Usage used = e->memory().vram().usage();
  m.vram_pinned = used.pinned;
  m.visible_pinned = used.visible_pinned;
  m.vram_usage = used.pinned;
  m.visible_vram_usage = used.visible_pinned;
  m.gtt_size = plan.mc.gart_bytes;
  const uint64_t gart_bytes = e->memory().gart().pages_in_use() * kGpuPageBytes;
  m.gart_pinned = gart_bytes;
  m.gtt_usage = gart_bytes;
  return m;
}

void AmdNavi4xInfo::device_state(amd_core::AmdInfoDeviceState& out) {
  kernel::ScopedMutex guard(device_.lifecycle_);
  AmdNavi4xEngines* e = device_.engines_ ? device_.engines_.get() : nullptr;
  const bool live = running(device_, device_.engines_);
  if (live) {
    device_.device_state(out, e->topology());
  } else {
    device_.device_state(out);
  }
  if (device_.vbios_ && device_.vbios_->valid() && device_.mmio_) {
    const uint32_t scratch4 = device_.mmio_->read_word(device_.vbios_->scratch_base() + 4);
    const VbiosInfoFacts v = read_vbios_info_facts(device_.vbios_->image(), scratch4);
    out.xclk_10khz = v.xclk_10khz;
    out.default_sclk = v.boot_sclk_10khz;
    out.default_mclk = v.boot_mclk_10khz;
    out.vram_type = v.vram_type;
    out.vram_bit_width = v.vram_bit_width;
  }
  AmdNavi4xSmu* smu = live ? e->smu() : nullptr;
  const DpmClockTable* gfx = smu ? smu->dpm_table(amd_fw::swsmu::Clock::Gfxclk) : nullptr;
  const DpmClockTable* uclk = smu ? smu->dpm_table(amd_fw::swsmu::Clock::Uclk) : nullptr;
  out.dpm_enabled = gfx != nullptr && uclk != nullptr;
  if (out.dpm_enabled) {
    // MHz to 10 kHz; the levels are 16-bit MHz values in the SMU's answer, so the product fits.
    out.dpm_sclk_min = gfx->mhz[0] * 100;
    out.dpm_sclk_max = gfx->mhz[gfx->count - 1] * 100;
    out.dpm_mclk_min = uclk->mhz[0] * 100;
    out.dpm_mclk_max = uclk->mhz[uclk->count - 1] * 100;
  }
  if (live && device_.mmio_) {
    // TA_CNTL2 is a graphics-core register: GFXOFF held off around the read (15.2); a refused hold reports the mode as off.
    GfxOffHold hold(&e->gfxoff());
    if (hold.ok()) out.trunc_coord = reg::kTaCntl2_TruncateCoordMode.take(device_.mmio_->read(reg::kTaCntl2)) != 0;
  }
  out.sriov_vf = amd_core::sriov_is_vf(device_.facts_.virtualization);   // 15.9 (RCC_IOV_FUNC_IDENTIFIER)
  out.passthrough = amd_core::sriov_passthrough(device_.facts_.virtualization);
  out.pa_sc_tile_steering_override = 0;
}

// DEV_INFO asks only while kernel rings shadow their registers, which GC 12 kernel rings do not; UQ_FW_AREAS always gets the sizes.
Optional<amd_core::AmdInfoGfxShadow> AmdNavi4xInfo::gfx_shadow(bool required) {
  if (required) return {};
  return gfx_shadow_info();
}

ConstByteView AmdNavi4xInfo::vbios() {
  kernel::ScopedMutex guard(device_.lifecycle_);
  if (!device_.vbios_ || !device_.vbios_->valid()) return ConstByteView();
  return device_.vbios_->bytes();
}

Optional<amd_core::AmdInfoVbiosAtom> AmdNavi4xInfo::vbios_atom() {
  kernel::ScopedMutex guard(device_.lifecycle_);
  if (!device_.vbios_ || !device_.vbios_->valid()) return {};
  const amd_atom::AmdAtomImage& image = device_.vbios_->image();
  const amd_atom::AtomStrings& strings = image.strings();
  amd_core::AmdInfoVbiosAtom atom;
  atom.name = text_view(strings.name);
  atom.part_number = text_view(strings.part_number);
  atom.version_string = text_view(strings.version);
  atom.date = text_view(strings.date);
  atom.version = image.firmware_revision();
  return atom;
}

bool AmdNavi4xInfo::dpm_enabled() {
  kernel::ScopedMutex guard(device_.lifecycle_);
  return running(device_, device_.engines_) && device_.engines_->smu() != nullptr;
}

int AmdNavi4xInfo::read_sensor(InfoSensor sensor, uint32_t* value) {
  kernel::ScopedMutex guard(device_.lifecycle_);
  AmdNavi4xSmu* smu = running(device_, device_.engines_) ? device_.engines_->smu() : nullptr;
  if (!smu) [[unlikely]] return amd_core::info_err::kEnoent;
  uint32_t v = 0;
  SmuStatus status = SmuStatus::NotSupported;
  uint32_t scale = 1;
  switch (sensor) {
    case InfoSensor::kGfxSclk:
      status = smu->metric(SmuMetric::kGfxclkMhz, &v);
      scale = 100;   // MHz to 10 kHz
      break;
    case InfoSensor::kGfxMclk:
      status = smu->metric(SmuMetric::kUclkMhz, &v);
      scale = 100;
      break;
    case InfoSensor::kGpuTemp: status = smu->sensor(amd_fw::MetricsSensor::EdgeTemperature, &v); break;
    case InfoSensor::kGpuLoad: status = smu->metric(SmuMetric::kGfxActivity, &v); break;
    case InfoSensor::kGpuAvgPower: status = smu->metric(SmuMetric::kSocketPowerMw, &v); break;
    case InfoSensor::kVddgfx: status = smu->metric(SmuMetric::kVddgfxMv, &v); break;
    case InfoSensor::kStablePstateSclk:
    case InfoSensor::kStablePstateMclk:
    case InfoSensor::kPeakPstateSclk:
    case InfoSensor::kPeakPstateMclk: {
      PstateClocks p;
      status = smu->pstate_clocks(&p);
      v = sensor == InfoSensor::kStablePstateSclk   ? p.gfx_standard_mhz
          : sensor == InfoSensor::kStablePstateMclk ? p.uclk_standard_mhz
          : sensor == InfoSensor::kPeakPstateSclk   ? p.gfx_peak_mhz
                                                    : p.uclk_peak_mhz;
      scale = 100;
      break;
    }
    case InfoSensor::kGpuInputPower:   // the 14.0.2 metrics table has no input power
    case InfoSensor::kVddnb:           // nor a north-bridge rail
      return info_errno::kEopnotsupp;
  }
  if (status != SmuStatus::Ok) [[unlikely]] return status == SmuStatus::NotSupported ? info_errno::kEopnotsupp : amd_core::info_err::kEinval;
  *value = v * scale;   // clocks are 16-bit MHz (or the 32-bit CurrClock word, which the SMU fills with MHz): no wrap below 42 GHz
  return 0;
}

Optional<uint64_t> AmdNavi4xInfo::ras_features() {
  kernel::ScopedMutex guard(device_.lifecycle_);
  AmdNavi4xEngines* e = running(device_, device_.engines_) ? device_.engines_.get() : nullptr;
  if (!e || !e->umc()) return {};
  // 15.8: the blocks the unit services are the enabled blocks; the running features are the blocks whose RAS TA features are on (the
  // same blocks when no RAS TA runs: the driver's own counters are then the only feature).
  uint64_t blocks = d::kAmdgpuInfoRasEnabledUmc;
  if (e->athub_fatal().enabled()) blocks |= d::kAmdgpuInfoRasEnabledDf;
  static_assert(kRasFeatureUmc == d::kAmdgpuInfoRasEnabledUmc && kRasFeatureDf == d::kAmdgpuInfoRasEnabledDf, "TA features as INFO bits");
  const AmdNavi4xPsp* psp = e->psp();
  const uint64_t features = psp && psp->ras_ta() ? uint64_t{psp->ras_features()} : blocks;
  return blocks << 32 | features;
}

Optional<ArrayView<const amd_core::AmdInfoVideoCodec>> AmdNavi4xInfo::video_codecs(bool encode) {
  return encode ? video_encode_codecs() : video_decode_codecs();
}

bool AmdNavi4xInfo::Mmr::read(uint32_t se, uint32_t sh, uint32_t dword_offset, uint32_t* value) {
  kernel::ScopedMutex guard(device_.lifecycle_);
  if (!device_.engines_ || !device_.engines_->running() || !device_.mmio_) [[unlikely]] return false;
  // 15.2: a direct read of graphics-core registers keeps the core on.
  GfxOffHold hold(&device_.engines_->gfxoff());
  if (!hold.ok()) [[unlikely]] return false;
  AmdNavi4xUserRegisters registers(*device_.mmio_, device_.engines_->gfx_index());
  return registers.read(se, sh, dword_offset, value);
}

}  // namespace hardware::amd_navi4x
