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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xInfoDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreUapiTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwSmuTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xClock.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xInfo.hpp"

namespace hardware::amd_navi3x {
namespace {

using amd_core::AmdInfoFirmware;
using amd_core::InfoFirmware;
using amd_core::InfoSensor;
using amd_fw::swsmu::Backend;
using amd_fw::swsmu::Table;
namespace gc = reg::gc;
namespace d = amd_core::uapi::drm;
constexpr int kEinval = amd_core::info_err::kEinval;

constexpr uint32_t kind(InfoFirmware which) { return static_cast<uint32_t>(which); }

bool metrics_backend(Backend b) { return b == Backend::Smu13_0_0 || b == Backend::Smu13_0_7; }

// A NUL-terminated string in a fixed buffer, without the NUL.
template <uint64_t N>
ConstByteView text_view(const char (&text)[N]) {
  uint64_t n = 0;
  while (n < N && text[n] != '\0') ++n;
  return ConstByteView(reinterpret_cast<const uint8_t*>(text), n);   // char and uint8_t share size and alignment
}

uint32_t discovery_word(const amd_core::IpVersion& v) {
  return uint32_t{v.major} << 16 | uint32_t{v.minor} << 8 | v.revision;
}

[[nodiscard]] bool read_u32(ConstByteView table, const amd_fw::SmuField& field, uint32_t* out) {
  int64_t v = 0;
  if (!amd_fw::read_field(table, field, &v) || v < 0 || v > int64_t{0xFFFFFFFF}) [[unlikely]] return false;
  *out = static_cast<uint32_t>(v);
  return true;
}

// x * scale, refused when it does not fit 32 bits (a metrics field is at most 16 bits wide here, so this is only a guard).
[[nodiscard]] bool scaled(uint32_t x, uint32_t scale, uint32_t* out) {
  const uint64_t v = uint64_t{x} * scale;
  if (v > 0xFFFFFFFFull) [[unlikely]] return false;
  *out = static_cast<uint32_t>(v);
  return true;
}

}  // namespace

// --- FW_VERSION ---------------------------------------------------------------------------------------------------------------------------

void InfoFirmwareTable::fill(const FirmwareVersionInputs& in) {
  for (AmdInfoFirmware& e : entries_) e = AmdInfoFirmware{};
  auto set = [&](InfoFirmware which, uint32_t version, uint32_t feature) { entries_[kind(which)] = AmdInfoFirmware{version, feature}; };
  sdma_instances_ = in.sdma_instances;
  if (in.gc) {
    const Gc11Firmware& g = *in.gc;
    if (g.cp == CpArchitecture::kRs64) {
      set(InfoFirmware::kPfp, g.pfp.header.ucode_version, g.pfp.feature_version);
      set(InfoFirmware::kMe, g.me.header.ucode_version, g.me.feature_version);
      set(InfoFirmware::kMec1, g.mec.header.ucode_version, g.mec.feature_version);
    } else {
      set(InfoFirmware::kPfp, g.pfp_f32.header.ucode_version, g.pfp_f32.feature_version);
      set(InfoFirmware::kMe, g.me_f32.header.ucode_version, g.me_f32.feature_version);
      set(InfoFirmware::kMec1, g.mec_f32.header.ucode_version, g.mec_f32.feature_version);
    }
    set(InfoFirmware::kRlc, g.rlc.header.ucode_version, g.rlc.feature_version);
    set(InfoFirmware::kRlcSrlc, g.rlc.restore_list_cntl.version, g.rlc.restore_list_cntl.feature_version);
    set(InfoFirmware::kRlcSrlg, g.rlc.restore_list_gpm.version, g.rlc.restore_list_gpm.feature_version);
    set(InfoFirmware::kRlcSrls, g.rlc.restore_list_srm.version, g.rlc.restore_list_srm.feature_version);
    set(InfoFirmware::kRlcp, g.rlc.rlcp.version, g.rlc.rlcp.feature_version);
    set(InfoFirmware::kRlcv, g.rlc.rlcv.version, g.rlc.rlcv.feature_version);
    if (g.has_imu) set(InfoFirmware::kImu, g.imu.header.ucode_version, 0);
    set(InfoFirmware::kSdma, g.sdma.header.ucode_version, g.sdma.feature_version);
  }
  if (in.sos) {
    const amd_fw::PspContainer& c = *in.sos;
    const uint32_t sos_desc = c.image(amd_fw::PspImage::Sos).version;
    set(InfoFirmware::kSos, in.sos_version != 0 ? in.sos_version : c.header.ucode_version, sos_desc);
    const uint32_t toc = c.image(amd_fw::PspImage::Toc).version;
    set(InfoFirmware::kToc, toc, toc);
  }
  if (in.ta) {
    const amd_fw::TaContainer& t = *in.ta;
    auto ta = [&](InfoFirmware which, amd_fw::TaImage image) {
      const uint32_t v = t.image(image).present() ? t.image(image).version : 0;
      set(which, v, v);
    };
    ta(InfoFirmware::kAsd, amd_fw::TaImage::Asd);
    ta(InfoFirmware::kTaXgmi, amd_fw::TaImage::Xgmi);
    ta(InfoFirmware::kTaRas, amd_fw::TaImage::Ras);
    ta(InfoFirmware::kTaHdcp, amd_fw::TaImage::Hdcp);
    ta(InfoFirmware::kTaDtm, amd_fw::TaImage::Dtm);
    ta(InfoFirmware::kTaRap, amd_fw::TaImage::Rap);
    ta(InfoFirmware::kTaSecureDisplay, amd_fw::TaImage::SecureDisplay);
  }
  set(InfoFirmware::kSmc, in.smu_version, 0);
  set(InfoFirmware::kMes, in.mes_word, 0);
  set(InfoFirmware::kMesKiq, in.mes_kiq_word, 0);
}

AmdInfoFirmware InfoFirmwareTable::get(InfoFirmware which, uint32_t index) const {
  const uint32_t k = kind(which);
  if (k >= kInfoFirmwareKinds) [[unlikely]] return {};
  if (which == InfoFirmware::kSdma && index >= sdma_instances_) return {};
  if (which == InfoFirmware::kMec1 && index != 0) return {};
  return entries_[k];
}

// --- SENSOR -------------------------------------------------------------------------------------------------------------------------------

uint32_t dpm_max_mhz(const DpmClockTable* table) {
  if (!table || table->count == 0 || table->count > kMaxDpmLevels) return 0;
  return table->mhz[table->count - 1];
}

uint32_t dpm_min_mhz(const DpmClockTable* table) {
  if (!table || table->count == 0 || table->count > kMaxDpmLevels) return 0;
  return table->mhz[0];
}

bool pstate_clocks(Backend backend, ConstByteView pptable, const DpmClockTable* gfx, const DpmClockTable* uclk, PstateClocks* out) {
  if (!metrics_backend(backend)) [[unlikely]] return false;
  amd_fw::SmuField base_field, game_field;
  if (!amd_fw::swsmu_table_field(backend, Table::Pptable, "SkuTable.DriverReportedClocks.BaseClockAc", &base_field) ||
      !amd_fw::swsmu_table_field(backend, Table::Pptable, "SkuTable.DriverReportedClocks.GameClockAc", &game_field)) [[unlikely]] {
    return false;
  }
  uint32_t base = 0, game = 0;
  if (!read_u32(pptable, base_field, &base) || !read_u32(pptable, game_field, &game)) [[unlikely]] return false;
  const uint32_t gfx_max = dpm_max_mhz(gfx), uclk_max = dpm_max_mhz(uclk);
  PstateClocks p;
  p.gfx_peak = game != 0 && game < gfx_max ? game : gfx_max;
  p.gfx_standard = base != 0 && base < gfx_max ? base : gfx_max;
  p.uclk_peak = uclk_max;
  p.uclk_standard = uclk_max;
  *out = p;
  return true;
}

bool SensorReader::init(Backend backend) {
  ready_ = false;
  if (!metrics_backend(backend)) return false;
  // CurrClock[PPCLK_UCLK = 2], AvgVoltage[SVI_PLANE_GFX = 0] (FirmwarePspSmu.TablesSmu13.md, 13.0.0 and 13.0.7 enumerations).
  const char* const paths[kSlots] = {
      "SmuMetrics.AverageGfxclkFrequencyPostDs", "SmuMetrics.AverageGfxclkFrequencyPreDs", "SmuMetrics.AverageGfxActivity",
      "SmuMetrics.CurrClock[2]",                 "SmuMetrics.AverageSocketPower",          "SmuMetrics.AvgVoltage[0]",
  };
  for (uint32_t i = 0; i < kSlots; ++i) {
    if (!amd_fw::swsmu_table_field(backend, Table::SmuMetrics, StringView(paths[i]), &fields_[i])) [[unlikely]] return false;
  }
  ready_ = true;
  return true;
}

bool SensorReader::from_metrics(InfoSensor sensor) {
  return sensor != InfoSensor::kStablePstateSclk && sensor != InfoSensor::kStablePstateMclk && sensor != InfoSensor::kPeakPstateSclk &&
         sensor != InfoSensor::kPeakPstateMclk;
}

int SensorReader::read(ConstByteView metrics, InfoSensor sensor, const PstateClocks& pstates, uint32_t* value) const {
  if (!ready_) [[unlikely]] return kEinval;
  uint32_t v = 0;
  switch (sensor) {
    case InfoSensor::kGfxSclk: {
      uint32_t activity = 0, clock = 0;
      if (!read_u32(metrics, fields_[kGfxActivity], &activity)) [[unlikely]] return kEinval;
      const Slot which = activity <= kGfxBusyThresholdPercent ? kGfxPostDs : kGfxPreDs;
      if (!read_u32(metrics, fields_[which], &clock) || !scaled(clock, 100, &v)) [[unlikely]] return kEinval;
      break;
    }
    case InfoSensor::kGfxMclk: {
      uint32_t clock = 0;
      if (!read_u32(metrics, fields_[kUclk], &clock) || !scaled(clock, 100, &v)) [[unlikely]] return kEinval;
      break;
    }
    case InfoSensor::kGpuLoad:
      if (!read_u32(metrics, fields_[kGfxActivity], &v)) [[unlikely]] return kEinval;
      break;
    case InfoSensor::kGpuAvgPower: {
      uint32_t watts = 0;
      if (!read_u32(metrics, fields_[kSocketPower], &watts) || !scaled(watts, 1000, &v)) [[unlikely]] return kEinval;
      break;
    }
    case InfoSensor::kVddgfx:
      if (!read_u32(metrics, fields_[kVddgfx], &v)) [[unlikely]] return kEinval;
      break;
    case InfoSensor::kStablePstateSclk: v = pstates.gfx_standard * 100; break;
    case InfoSensor::kStablePstateMclk: v = pstates.uclk_standard * 100; break;
    case InfoSensor::kPeakPstateSclk: v = pstates.gfx_peak * 100; break;
    case InfoSensor::kPeakPstateMclk: v = pstates.uclk_peak * 100; break;
    case InfoSensor::kGpuTemp:
    case InfoSensor::kGpuInputPower:
    case InfoSensor::kVddnb:
    default:
      return kEinval;
  }
  *value = v;
  return 0;
}

// --- common DEV_INFO fields ---------------------------------------------------------------------------------------------------------------

uint32_t vram_type_code(amd_atom::AtomMemoryKind kind) {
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
    case K::Unknown:
    default: return d::kAmdgpuVramTypeUnknown;
  }
}

void fill_common_state(const CommonStateInputs& in, amd_core::AmdInfoDeviceState* out) {
  out->xclk_10khz = in.xclk_khz / 10;
  out->dpm_enabled = in.dpm;
  // DPM levels are in MHz; DEV_INFO takes 10 kHz units.
  out->dpm_sclk_max = in.dpm ? dpm_max_mhz(in.gfx) * 100 : 0;
  out->dpm_sclk_min = in.dpm ? dpm_min_mhz(in.gfx) * 100 : 0;
  out->dpm_mclk_max = in.dpm ? dpm_max_mhz(in.uclk) * 100 : 0;
  out->dpm_mclk_min = in.dpm ? dpm_min_mhz(in.uclk) * 100 : 0;
  out->default_sclk = in.boot_sclk_10khz;
  out->default_mclk = in.boot_mclk_10khz;
  out->max_pfn = kVmMaxPfn;
  out->va_bits = kVmVaBits;
  out->fragment_size = kVmFragmentLog2;
  out->cpu_page_size = 4096;
  out->ce_ram_size = 0;
  out->gs_vgt_table_depth = 0;
  out->gs_prim_buffer_depth = 0;
  out->max_gs_threads = 0;
  out->vram_type = vram_type_code(in.memory);
  out->vram_bit_width = in.memory_width_bits;
  out->pcie_gen_mask = in.pcie_gen_mask;
  out->pcie_mlw_mask = in.pcie_mlw_mask;
}

// --- the device ---------------------------------------------------------------------------------------------------------------------------

bool AmdNavi3xInfoDevice::attach(const InfoDeviceFacts& facts, IInfoDeviceHost& host) {
  kernel::ScopedMutex guard(lock_);
  if (!host.gc() || host.metrics_bytes() > kMaxMetricsBytes) [[unlikely]] return false;
  facts_ = facts;
  host_ = &host;
  gfxoff_disallowed_ = false;
  // No metrics without an SMU back end this reader knows; the pstate sensors then come from facts.pstates alone.
  (void)sensors_.init(facts.smu_backend);
  return true;
}

void AmdNavi3xInfoDevice::detach() {
  kernel::ScopedMutex guard(lock_);
  // An answer between runtime_resume() and runtime_put() reads one consistent device: let it finish first.
  detaching_ = true;
  while (users_ != 0) (void)drained_.wait(lock_);
  detaching_ = false;
  if (host_ && gfxoff_disallowed_) (void)host_->set_gfxoff(true);
  host_ = nullptr;
  facts_ = InfoDeviceFacts{};
  sensors_ = SensorReader{};
  gfxoff_disallowed_ = false;
}

bool AmdNavi3xInfoDevice::attached() const {
  kernel::ScopedMutex guard(lock_);
  return host_ != nullptr;
}

bool AmdNavi3xInfoDevice::accel_working() { return attached(); }

amd_core::AmdInfoBlock AmdNavi3xInfoDevice::block(amd_core::InfoBlock which) {
  kernel::ScopedMutex guard(lock_);
  amd_core::AmdInfoBlock b;
  auto from = [&](const amd_core::IpVersion& v, uint32_t major, uint32_t minor, uint32_t instances, bool valid) {
    if (v.major == 0) return;
    b.present = true;
    b.valid = valid;
    b.major = major;
    b.minor = minor;
    b.discovery = discovery_word(v);
    b.instances = instances;
  };
  const bool running = host_ != nullptr;
  switch (which) {
    case amd_core::InfoBlock::kGfx: from(facts_.gc, 11, 0, 1, running); break;
    case amd_core::InfoBlock::kSdma: from(facts_.sdma, 6, 0, facts_.sdma_instances, running); break;
    case amd_core::InfoBlock::kVcn: from(facts_.vcn, facts_.vcn.major, facts_.vcn.minor, facts_.vcn_instances, false); break;
    case amd_core::InfoBlock::kJpeg:
      from(facts_.jpeg, facts_.jpeg.major, facts_.jpeg.minor, facts_.jpeg_instances, false);
      b.rings_per_instance = b.present ? facts_.jpeg_rings_per_instance : 0;
      break;
    case amd_core::InfoBlock::kVpe: from(facts_.vpe, facts_.vpe.major, facts_.vpe.minor, facts_.vpe_instances, false); break;
    case amd_core::InfoBlock::kUvd:
    case amd_core::InfoBlock::kVce:
    default: break;
  }
  return b;
}

uint32_t AmdNavi3xInfoDevice::user_rings(uint32_t hw_ip) {
  kernel::ScopedMutex guard(lock_);
  const bool kernel_engine = hw_ip == d::kAmdgpuHwIpGfx || hw_ip == d::kAmdgpuHwIpCompute || hw_ip == d::kAmdgpuHwIpDma;
  return host_ && kernel_engine ? host_->ready_rings(hw_ip) : 0;
}

int AmdNavi3xInfoDevice::runtime_resume() {
  kernel::ScopedMutex guard(lock_);
  if (!host_ || detaching_) [[unlikely]] return kEnodev;
  ++users_;
  return 0;
}

void AmdNavi3xInfoDevice::runtime_put() {
  kernel::ScopedMutex guard(lock_);
  if (users_ == 0) [[unlikely]] return;
  if (--users_ == 0 && detaching_) drained_.notify_all();
}

uint64_t AmdNavi3xInfoDevice::gpu_clock_counter() {
  kernel::ScopedMutex guard(lock_);
  if (!host_) [[unlikely]] return 0;
  const Optional<uint64_t> t = host_->timestamp();
  return t.has_value() ? *t : 0;
}

AmdInfoFirmware AmdNavi3xInfoDevice::firmware(InfoFirmware which, uint32_t index) {
  kernel::ScopedMutex guard(lock_);
  return facts_.firmware.get(which, index);
}

amd_core::AmdInfoCounters AmdNavi3xInfoDevice::counters() {
  kernel::ScopedMutex guard(lock_);
  amd_core::AmdInfoCounters c;
  c.vram_lost = host_ ? host_->vram_lost() : 0;
  return c;
}

amd_core::AmdInfoMemory AmdNavi3xInfoDevice::memory() {
  kernel::ScopedMutex guard(lock_);
  return host_ ? host_->memory() : amd_core::AmdInfoMemory{};
}

amd_core::AmdInfoGds AmdNavi3xInfoDevice::gds() {
  kernel::ScopedMutex guard(lock_);
  if (facts_.gc.major == 0) return {};
  return amd_core::AmdInfoGds{kGdsBytes, kGwsEntries, kOaEntries};
}

void AmdNavi3xInfoDevice::mmr_begin() {
  mmr_lock_.lock();
  kernel::ScopedMutex guard(lock_);
  // GFXOFF is held off around the reads; where the MP1 version does not drive GFXOFF by messages there is nothing to hold.
  gfxoff_disallowed_ = host_ && host_->set_gfxoff(false) == amd_fw::SmuStatus::Ok;
}

void AmdNavi3xInfoDevice::mmr_end() {
  {
    kernel::ScopedMutex guard(lock_);
    if (host_ && gfxoff_disallowed_) (void)host_->set_gfxoff(true);
    gfxoff_disallowed_ = false;
  }
  mmr_lock_.unlock();
}

bool AmdNavi3xInfoDevice::Mmr::read(uint32_t se, uint32_t sh, uint32_t dword_offset, uint32_t* value) {
  return owner_.read_register(se, sh, dword_offset, value);
}

bool AmdNavi3xInfoDevice::read_register(uint32_t se, uint32_t sh, uint32_t dword_offset, uint32_t* value) {
  kernel::ScopedMutex guard(lock_);
  AmdNavi3xGc* g = host_ ? host_->gc() : nullptr;
  if (!g) [[unlikely]] return false;
  const Optional<reg::Reg> r = user_readable_reg(*g, dword_offset);
  if (!r.has_value()) [[unlikely]] return false;
  if (uint64_t{dword_offset} * 4 + 4 > g->mmio().length()) [[unlikely]] return false;
  // GB_ADDR_CONFIG is the value GC init read (the reference answers its cached copy).
  if (dword_offset == reg::gc_dword(g->at<gc::GbAddrConfig>()) && facts_.gb_addr_config != 0) {
    *value = facts_.gb_addr_config;
    return true;
  }
  const bool indexed = se != amd_core::kReadMmrBroadcast || sh != amd_core::kReadMmrBroadcast;
  if (indexed) {
    using I = gc::GrbmGfxIndex;
    uint32_t select = I::kInstanceBroadcastWrites.place(1);
    select |= se == amd_core::kReadMmrBroadcast ? I::kSeBroadcastWrites.place(1) : I::kSeIndex.place(se);
    select |= sh == amd_core::kReadMmrBroadcast ? I::kSaBroadcastWrites.place(1) : I::kSaIndex.place(sh);
    g->write<I>(select);
  }
  *value = g->read(*r);
  if (indexed) g->select_broadcast();
  return true;
}

void AmdNavi3xInfoDevice::device_state(amd_core::AmdInfoDeviceState& out) {
  kernel::ScopedMutex guard(lock_);
  out = facts_.state;
}

Optional<amd_core::AmdInfoGfxShadow> AmdNavi3xInfoDevice::gfx_shadow(bool) {
  kernel::ScopedMutex guard(lock_);
  // 16.4 / 17.1: user gfx queues always carry the shadow and the CSA, so DEV_INFO reports the sizes as UQ_FW_AREAS does (status file).
  if (facts_.gc.major == 0) return {};
  return gfx_shadow_info();
}

Optional<amd_core::AmdInfoSdmaCsa> AmdNavi3xInfoDevice::sdma_csa() {
  kernel::ScopedMutex guard(lock_);
  if (facts_.sdma.major == 0) return {};
  return sdma_csa_info();
}

ConstByteView AmdNavi3xInfoDevice::vbios() {
  kernel::ScopedMutex guard(lock_);
  return facts_.vbios;
}

Optional<amd_core::AmdInfoVbiosAtom> AmdNavi3xInfoDevice::vbios_atom() {
  kernel::ScopedMutex guard(lock_);
  if (!facts_.atom || !facts_.atom->is_open()) return {};
  const amd_atom::AtomStrings& s = facts_.atom->strings();
  amd_core::AmdInfoVbiosAtom atom;
  atom.name = text_view(s.name);
  atom.part_number = text_view(s.part_number);
  atom.version_string = text_view(s.version);
  atom.date = text_view(s.date);
  atom.version = facts_.atom->firmware_revision();
  return atom;
}

bool AmdNavi3xInfoDevice::dpm_enabled() {
  kernel::ScopedMutex guard(lock_);
  return host_ != nullptr && facts_.state.dpm_enabled;
}

int AmdNavi3xInfoDevice::read_sensor(InfoSensor sensor, uint32_t* value) {
  kernel::ScopedMutex guard(lock_);
  if (!host_ || !facts_.state.dpm_enabled || !sensors_.ready()) [[unlikely]] return kEinval;
  ConstByteView metrics;
  if (SensorReader::from_metrics(sensor)) {
    const uint32_t bytes = host_->metrics_bytes();
    if (bytes == 0 || bytes > kMaxMetricsBytes) [[unlikely]] return kEinval;
    const ByteView copy = ByteView(metrics_).first(bytes);
    if (host_->read_metrics(copy) != amd_fw::SmuStatus::Ok) [[unlikely]] return kEinval;
    metrics = copy;
  }
  return sensors_.read(metrics, sensor, facts_.pstates, value);
}

}  // namespace hardware::amd_navi3x
