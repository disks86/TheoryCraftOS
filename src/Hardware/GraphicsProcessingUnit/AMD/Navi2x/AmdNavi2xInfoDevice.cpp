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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xInfoDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreUapiTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwThermal.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xRegisters.hpp"
#include "Utility/FixedString.hpp"
#include "Utility/StringView.hpp"

namespace hardware::amd_navi2x {

namespace d = amd_core::uapi::drm;
using amd_core::InfoFirmware;
using amd_core::InfoSensor;

namespace {

constexpr int kEinval = amd_core::info_err::kEinval;

// The ATOM strings are NUL-terminated char arrays; the INFO answer takes their bytes up to the terminator. char and uint8_t have the same
// size and alignment, and the view lives as long as the image the facts point at (attach's contract).
template <uint64_t N>
ConstByteView text_view(const char (&text)[N]) {
  uint64_t n = 0;
  while (n < N && text[n] != '\0') ++n;
  return ConstByteView(reinterpret_cast<const uint8_t*>(text), n);
}

// a * b with the 32-bit range checked.
[[nodiscard]] bool scaled(uint32_t value, uint32_t factor, uint32_t* out) {
  uint32_t r = 0;
  if (__builtin_mul_overflow(value, factor, &r)) [[unlikely]] return false;
  *out = r;
  return true;
}

[[nodiscard]] bool read_u32(ConstByteView table, const amd_fw::SmuField& field, uint32_t* out) {
  int64_t v = 0;
  if (!amd_fw::read_field(table, field, &v) || v < 0 || v > 0xFFFFFFFFll) [[unlikely]] return false;
  *out = static_cast<uint32_t>(v);
  return true;
}

}  // namespace

// --- InfoMmrList

bool InfoMmrList::build(const Navi2xIdentity& id) {
  namespace g = reg::gc;
  count_ = 0;
  gb_addr_config_ = 0;
  uint32_t sdma0 = 0, sdma1 = 0;
  if (!sdma_register_word(id, 0, reg::sdma::kSdma0StatusReg.index, &sdma0)) [[unlikely]] return false;
  const bool second = sdma_register_word(id, 1, reg::sdma::kSdma0StatusReg.index, &sdma1);
  const reg::Reg gc_regs[] = {
      g::kGrbmStatus,     g::kGrbmStatus2,       g::kGrbmStatusSe0,      g::kGrbmStatusSe1,  g::kGrbmStatusSe2,
      g::kGrbmStatusSe3,  g::kCpStat,            g::kCpStalledStat1,     g::kCpStalledStat2, g::kCpStalledStat3,
      g::kCpCpfBusyStat,  g::kCpCpfStalledStat1, g::kCpCpfStatus,        g::kCpCpcBusyStat,  g::kCpCpcStalledStat1,
      g::kCpCpcStatus,    g::kGbAddrConfig,
  };
  for (const reg::Reg& r : gc_regs) words_[count_++] = id.gc_bases.segment[r.segment] + r.index;
  gb_addr_config_ = id.gc_bases.segment[g::kGbAddrConfig.segment] + g::kGbAddrConfig.index;
  words_[count_++] = sdma0;
  if (second) words_[count_++] = sdma1;
  return true;
}

bool InfoMmrList::allowed(uint32_t dword) const {
  bool hit = false;
  for (uint32_t i = 0; i < count_; ++i) hit |= words_[i] == dword;
  return hit;
}

// --- InfoFirmwareTable

void InfoFirmwareTable::set(InfoFirmware which, uint32_t version, uint32_t feature) {
  const uint32_t i = static_cast<uint32_t>(which);
  if (i >= kInfoFirmwareKinds) [[unlikely]] return;
  entries_[i] = amd_core::AmdInfoFirmware{version, feature};
}

void InfoFirmwareTable::set_cp(const CpFirmwareVersions& cp) {
  constexpr InfoFirmware kCpImages[] = {InfoFirmware::kMe, InfoFirmware::kPfp, InfoFirmware::kMec1, InfoFirmware::kMec2};
  for (InfoFirmware which : kCpImages) {
    const Optional<amd_core::AmdInfoFirmware> f = info_cp_firmware(cp, which);
    if (f.has_value()) set(which, f->version, f->feature);
  }
}

void InfoFirmwareTable::set_sdma(uint32_t version, uint32_t feature, uint32_t instances) {
  set(InfoFirmware::kSdma, version, feature);
  sdma_instances_ = instances;
}

amd_core::AmdInfoFirmware InfoFirmwareTable::get(InfoFirmware which, uint32_t index) const {
  const uint32_t i = static_cast<uint32_t>(which);
  if (i >= kInfoFirmwareKinds) [[unlikely]] return {};
  if (which == InfoFirmware::kSdma && index >= sdma_instances_) return {};
  return entries_[i];
}

// --- SENSOR

bool info_pstate_clocks(IpVersion mp1, const DpmClockTable& gfx, const DpmClockTable& uclk, InfoPstateClocks* out) {
  InfoPstateClocks p;
  // The APU back ends (Van Gogh, Yellow Carp class, 13.0.5) keep no pstate table: the reference answers 0 for all four (status file).
  amd_fw::swsmu::Backend backend = amd_fw::swsmu::Backend::Count;
  if (navi2x_smu_backend(mp1, &backend) && backend != amd_fw::swsmu::Backend::SiennaCichlid) {
    *out = p;
    return true;
  }
  if (mp1.major != 11 || mp1.minor != 0) [[unlikely]] return false;
  switch (mp1.revision) {
    case 7:
    case 11: p.gfx_standard = 1825; p.uclk_standard = 1000; break;
    case 12: p.gfx_standard = 1950; p.uclk_standard = 676; break;
    case 13: p.gfx_standard = 2200; p.uclk_standard = 1000; break;
    default: return false;
  }
  p.gfx_peak = gfx.valid ? gfx.max_mhz() : 0;
  p.uclk_peak = uclk.valid ? uclk.max_mhz() : 0;
  *out = p;
  return true;
}

bool InfoSensorReader::resolve(Slot slot, const char* path) {
  amd_fw::SmuField field;
  const StringView header(header_);
  const bool found = header.empty() ? amd_fw::swsmu_table_field(backend_, amd_fw::swsmu::Table::SmuMetrics, StringView(path), &field)
                                    : amd_fw::swsmu_layout_field(header, StringView(layout_name_), StringView(path), &field);
  if (!found) [[unlikely]] return false;
  // Every reading is an unsigned field of at most 32 bits.
  const bool is_unsigned = field.kind == amd_fw::SmuFieldKind::U8 || field.kind == amd_fw::SmuFieldKind::U16 ||
                           field.kind == amd_fw::SmuFieldKind::U32;
  if (!is_unsigned) [[unlikely]] return false;
  fields_[slot] = field;
  present_ = static_cast<uint16_t>(present_ | (1u << slot));
  return true;
}

bool InfoSensorReader::init(amd_fw::swsmu::Backend backend, amd_fw::MetricsLayout layout) {
  using amd_fw::MetricsLayout;
  using amd_fw::swsmu::Backend;
  ready_ = false;
  present_ = 0;
  for (amd_fw::SmuField& f : fields_) f = amd_fw::SmuField{};
  backend_ = backend;
  layout_ = MetricsLayout::None;
  header_ = "";
  layout_name_ = "";
  // One field path per slot (null: the layout does not report it).
  const char* paths[kSlots] = {};
  if (backend == Backend::SiennaCichlid) {
    const char* prefix = nullptr;
    switch (layout) {
      case MetricsLayout::SiennaV1: prefix = "SmuMetrics."; break;
      case MetricsLayout::SiennaV2: prefix = "SmuMetrics_V2."; break;
      case MetricsLayout::SiennaV3: prefix = "SmuMetrics_V3."; break;
      default: return false;
    }
    // CurrClock[PPCLK_UCLK]: PPCLK_e of smu11_driver_if_sienna_cichlid.h has UCLK = 2 (FirmwarePspSmu.TablesSmu9to12.md).
    const char* const names[kSlots] = {"AverageGfxclkFrequencyPostDs", "AverageGfxclkFrequencyPreDs", "AverageGfxActivity",
                                       "CurrClock[2]", "AverageSocketPower", nullptr, "TemperatureEdge", nullptr, nullptr};
    FixedString<96> full[kSlots];
    for (uint32_t i = 0; i < kSlots; ++i) {
      if (!names[i]) continue;
      if (!full[i].assign(StringView(prefix)) || !full[i].append(StringView(names[i]))) [[unlikely]] return false;
    }
    activity_divisor_ = 1;
    power_factor_ = 1000;
    centidegrees_ = false;
    deep_sleep_rule_ = true;
    for (uint32_t i = 0; i < kSlots; ++i) {
      if (names[i] && !resolve(static_cast<Slot>(i), full[i].c_str())) [[unlikely]] return false;
    }
  } else {
    activity_divisor_ = 100;
    power_factor_ = 1;
    centidegrees_ = true;
    deep_sleep_rule_ = false;
    if (backend == Backend::Vangogh && layout == MetricsLayout::VangoghLegacy) {
      header_ = "smu11_driver_if_vangogh.h";
      layout_name_ = "SmuMetrics_legacy_t";
      const char* const names[kSlots] = {"GfxclkFrequency", nullptr, "GfxActivity", "MemclkFrequency", "CurrentSocketPower", nullptr,
                                         "GfxTemperature", "Voltage[2]", "Voltage[1]"};
      for (uint32_t i = 0; i < kSlots; ++i) paths[i] = names[i];
    } else if (backend == Backend::Vangogh && layout == MetricsLayout::Vangogh) {
      const char* const names[kSlots] = {"Current.GfxclkFrequency", nullptr, "Current.GfxActivity", "Current.MemclkFrequency",
                                         "Average.CurrentSocketPower", "Current.CurrentSocketPower", "Current.GfxTemperature",
                                         "Current.Voltage[2]", "Current.Voltage[1]"};
      for (uint32_t i = 0; i < kSlots; ++i) paths[i] = names[i];
      activity_divisor_ = 1;   // the current table reports whole percent
    } else if ((backend == Backend::YellowCarp || backend == Backend::Smu13_0_5) && layout == MetricsLayout::Single) {
      const char* const names[kSlots] = {"GfxclkFrequency", nullptr, "GfxActivity", "MemclkFrequency", nullptr, "CurrentSocketPower",
                                         "GfxTemperature", "Voltage[0]", "Voltage[1]"};
      for (uint32_t i = 0; i < kSlots; ++i) paths[i] = names[i];
    } else {
      return false;
    }
    for (uint32_t i = 0; i < kSlots; ++i) {
      if (paths[i] && !resolve(static_cast<Slot>(i), paths[i])) [[unlikely]] return false;
    }
  }
  layout_ = layout;
  ready_ = true;
  return true;
}

bool InfoSensorReader::is_pstate(InfoSensor sensor) {
  switch (sensor) {
    case InfoSensor::kStablePstateSclk:
    case InfoSensor::kStablePstateMclk:
    case InfoSensor::kPeakPstateSclk:
    case InfoSensor::kPeakPstateMclk:
      return true;
    default:
      return false;
  }
}

bool InfoSensorReader::reports(InfoSensor sensor) const {
  if (!ready_) return false;
  Slot slot = kSlots;
  switch (sensor) {
    case InfoSensor::kGfxSclk: slot = kGfxClk; break;
    case InfoSensor::kGfxMclk: slot = kUclk; break;
    case InfoSensor::kGpuTemp: slot = kEdge; break;
    case InfoSensor::kGpuLoad: slot = kGfxActivity; break;
    case InfoSensor::kGpuAvgPower: slot = kAvgPower; break;
    case InfoSensor::kGpuInputPower: slot = kInputPower; break;
    case InfoSensor::kVddgfx: slot = kVddgfx; break;
    case InfoSensor::kVddnb: slot = kVddnb; break;
    default: return false;
  }
  return (present_ >> slot) & 1u;
}

int InfoSensorReader::read_slot(ConstByteView metrics, Slot slot, uint32_t* value) const {
  if (((present_ >> slot) & 1u) == 0) [[unlikely]] return kEinval;
  return read_u32(metrics, fields_[slot], value) ? 0 : kEinval;
}

int InfoSensorReader::read(ConstByteView metrics, InfoSensor sensor, const InfoPstateClocks& pstates, uint32_t* value) const {
  if (!is_pstate(sensor) && !ready_) [[unlikely]] return kEinval;
  uint32_t v = 0;
  switch (sensor) {
    case InfoSensor::kGfxSclk: {
      Slot which = kGfxClk;
      if (deep_sleep_rule_) {
        uint32_t activity = 0;
        if (read_slot(metrics, kGfxActivity, &activity) != 0) [[unlikely]] return kEinval;
        which = activity <= kInfoGfxBusyThresholdPercent ? kGfxClk : kGfxPreDs;
      }
      uint32_t clock = 0;
      if (read_slot(metrics, which, &clock) != 0 || !scaled(clock, 100, &v)) [[unlikely]] return kEinval;
      break;
    }
    case InfoSensor::kGfxMclk: {
      uint32_t clock = 0;
      if (read_slot(metrics, kUclk, &clock) != 0 || !scaled(clock, 100, &v)) [[unlikely]] return kEinval;
      break;
    }
    case InfoSensor::kGpuTemp: {
      uint32_t t = 0;
      if (read_slot(metrics, kEdge, &t) != 0) [[unlikely]] return kEinval;
      // Hundredths of a degree are cut to whole degrees first, as the reference does.
      if (centidegrees_) t /= 100;
      if (!scaled(t, 1000, &v)) [[unlikely]] return kEinval;
      break;
    }
    case InfoSensor::kGpuLoad:
      if (read_slot(metrics, kGfxActivity, &v) != 0) [[unlikely]] return kEinval;
      v /= activity_divisor_;
      break;
    case InfoSensor::kGpuAvgPower:
    case InfoSensor::kGpuInputPower: {
      uint32_t power = 0;
      const Slot slot = sensor == InfoSensor::kGpuAvgPower ? kAvgPower : kInputPower;
      if (read_slot(metrics, slot, &power) != 0 || !scaled(power, power_factor_, &v)) [[unlikely]] return kEinval;
      break;
    }
    case InfoSensor::kVddgfx:
      if (read_slot(metrics, kVddgfx, &v) != 0) [[unlikely]] return kEinval;
      break;
    case InfoSensor::kVddnb:
      if (read_slot(metrics, kVddnb, &v) != 0) [[unlikely]] return kEinval;
      break;
    case InfoSensor::kStablePstateSclk:
      if (!scaled(pstates.gfx_standard, 100, &v)) [[unlikely]] return kEinval;
      break;
    case InfoSensor::kStablePstateMclk:
      if (!scaled(pstates.uclk_standard, 100, &v)) [[unlikely]] return kEinval;
      break;
    case InfoSensor::kPeakPstateSclk:
      if (!scaled(pstates.gfx_peak, 100, &v)) [[unlikely]] return kEinval;
      break;
    case InfoSensor::kPeakPstateMclk:
      if (!scaled(pstates.uclk_peak, 100, &v)) [[unlikely]] return kEinval;
      break;
    default:
      return kEinval;
  }
  *value = v;
  return 0;
}

// --- the facts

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
    case K::Unknown:
    default: return d::kAmdgpuVramTypeUnknown;
  }
}

InfoStatus build_info_facts(const InfoFactsInput& in, InfoDeviceFacts* out) {
  if (!in.id || !in.id->info || !in.gc || !in.topology) [[unlikely]] return InfoStatus::kBadInput;
  const Navi2xIdentity& id = *in.id;
  const ChipInfo& chip = *id.info;
  InfoDeviceFacts f;
  InfoChipInput chip_input;
  chip_input.device_id = in.device_id;
  chip_input.pci_revision = in.pci_revision;
  chip_input.strap_revision = in.strap_revision;
  chip_input.max_cu_per_sa = in.gc->max_cu_per_sa;
  chip_input.num_tcc = in.gc->num_gl2c;
  chip_input.wave_size = in.gc->wave_size;
  const InfoStatus status = info_device_state(chip, *in.topology, chip_input, f.state);
  if (status != InfoStatus::kOk) [[unlikely]] return status;

  // The VM of 9.1 and the CPU's pages.
  f.state.va_bits = kInfoVmVaBits;
  f.state.max_pfn = kInfoVmMaxPfn;
  f.state.fragment_size = kInfoVmFragmentLog2;
  f.state.cpu_page_size = 4096;
  // The PCI Express masks of the device's link (AmdNavi2xPcieLink).
  f.state.pcie_gen_mask = in.pcie_gen_mask;
  f.state.pcie_mlw_mask = in.pcie_mlw_mask;
  // The clocks: the DPM range while the SMU runs it (MHz to 10 kHz), the video BIOS's boot clocks otherwise.
  const bool dpm = in.gfx_dpm && in.uclk_dpm && in.gfx_dpm->valid;
  f.state.dpm_enabled = dpm;
  if (dpm) {
    f.state.dpm_sclk_min = in.gfx_dpm->min_mhz() * 100;
    f.state.dpm_sclk_max = in.gfx_dpm->max_mhz() * 100;
    f.state.dpm_mclk_min = in.uclk_dpm->valid ? in.uclk_dpm->min_mhz() * 100 : 0;
    f.state.dpm_mclk_max = in.uclk_dpm->valid ? in.uclk_dpm->max_mhz() * 100 : 0;
  } else if (in.firmware_info && in.firmware_info->boot_values_present) {
    f.state.default_sclk = in.firmware_info->boot_sclk_10khz;
    f.state.default_mclk = in.firmware_info->boot_mclk_10khz;
  }
  // The memory (AtomBios.md 9.2): vram_info on the discrete chips, integrated_info on the APUs.
  if (in.atom && in.atom->is_open()) {
    amd_atom::AtomMemoryInfo memory;
    const amd_atom::AtomError e = chip.apu ? amd_atom::memory_from_integrated_info(*in.atom, &memory)
                                           : amd_atom::memory_from_vram_info(*in.atom, in.bios_scratch4, &memory);
    if (e == amd_atom::AtomError::None) {
      f.state.vram_type = info_vram_type(amd_atom::memory_kind(memory));
      f.state.vram_bit_width = memory.width_bits;
    }
    f.vbios = in.atom->bytes();
    f.atom = in.atom;
  }

  // The blocks; JPEG 3.x is the VCN's companion and carries its version (13).
  f.gfx = info_gfx_block(id.gc, in.gfx_ready);
  f.sdma = info_sdma_block(chip, id.sdma, in.sdma_ready);
  f.vcn = info_vcn_block(id.vcn, id.vcn_instances, in.vcn_ready);
  // JPEG lives on instance 0 only, and not when that instance is harvested.
  const bool jpeg_instance = (id.vcn_present_mask & 1u) != 0;
  f.jpeg = info_jpeg_block(id.chip, id.vcn, jpeg_instance ? 1u : 0u, in.vcn_ready);
  f.gb_addr_config = in.topology->gb_addr_config;
  if (f.vcn.present && !video_caps(id.vcn, (id.vcn_harvest_mask & 1u) != 0, &f.video)) [[unlikely]] return InfoStatus::kBadInput;

  f.firmware.set_cp(in.cp);
  f.firmware.set_sdma(in.sdma_firmware, 0, f.sdma.instances);
  f.firmware.set(InfoFirmware::kSmc, in.smc_version, 0);
  f.firmware.set(InfoFirmware::kVcn, in.vcn_firmware, 0);
  if (in.files) {
    // The files the PSP read: every entry they give (the RLC parts, sOS / TOC / ASD / CAP, the TAs, DMCUB, CE, and the feature versions
    // of PFP, MEC and SDMA), except SMC, which reports the running PMFW's GetSmuVersion as the reference does.
    for (uint32_t i = 0; i < kPspFileFirmwareKinds; ++i) {
      const InfoFirmware which = static_cast<InfoFirmware>(i);
      const amd_core::AmdInfoFirmware* e = in.files->find(which);
      if (e == nullptr || which == InfoFirmware::kSmc) continue;
      if (which == InfoFirmware::kSdma) {
        f.firmware.set_sdma(e->version, e->feature, f.sdma.instances);
      } else {
        f.firmware.set(which, e->version, e->feature);
      }
    }
  }

  f.sensors = dpm;
  if (!navi2x_smu_backend(id.mp1, &f.smu_backend)) f.smu_backend = amd_fw::swsmu::Backend::Count;   // no SMU back end: no metrics
  if (dpm) f.pstates_known = info_pstate_clocks(id.mp1, *in.gfx_dpm, *in.uclk_dpm, &f.pstates);
  *out = f;
  return InfoStatus::kOk;
}

// --- AmdNavi2xInfoDevice

InfoAttachStatus AmdNavi2xInfoDevice::attach(const Navi2xIdentity& id, const InfoDeviceFacts& facts, IInfoDeviceHost& host) {
  kernel::ScopedMutex guard(lock_);
  if (host_) [[unlikely]] return InfoAttachStatus::kAlreadyAttached;
  if (facts.video.decode.size() > kInfoMaxVideoCodecs || facts.video.encode.size() > kInfoMaxVideoCodecs) [[unlikely]] {
    return InfoAttachStatus::kTooManyCodecs;
  }
  InfoMmrList list;
  if (!list.build(id)) [[unlikely]] return InfoAttachStatus::kNoSdma;
  // The lists fit by the check above, so the conversion cannot refuse.
  const Optional<uint32_t> decode = info_video_codecs(facts.video.decode, ArrayView<amd_core::AmdInfoVideoCodec>(decode_, kInfoMaxVideoCodecs));
  const Optional<uint32_t> encode = info_video_codecs(facts.video.encode, ArrayView<amd_core::AmdInfoVideoCodec>(encode_, kInfoMaxVideoCodecs));
  if (!decode.has_value() || !encode.has_value()) [[unlikely]] return InfoAttachStatus::kTooManyCodecs;
  decode_count_ = *decode;
  encode_count_ = *encode;
  mmr_list_ = list;
  facts_ = facts;
  sensors_ = InfoSensorReader{};
  gfxoff_held_ = false;
  host_ = &host;
  return InfoAttachStatus::kOk;
}

void AmdNavi2xInfoDevice::clear_locked() {
  host_ = nullptr;
  facts_ = InfoDeviceFacts{};
  mmr_list_ = InfoMmrList{};
  sensors_ = InfoSensorReader{};
  decode_count_ = encode_count_ = 0;
}

void AmdNavi2xInfoDevice::detach() {
  kernel::ScopedMutex guard(lock_);
  // An answer between runtime_resume() and runtime_put() reads one consistent device: let it finish first.
  detaching_ = true;
  while (users_ != 0) (void)drained_.wait(lock_);
  detaching_ = false;
  if (host_ && gfxoff_held_) (void)host_->hold_gfxoff(false);
  gfxoff_held_ = false;
  clear_locked();
}

bool AmdNavi2xInfoDevice::attached() const {
  kernel::ScopedMutex guard(lock_);
  return host_ != nullptr;
}

bool AmdNavi2xInfoDevice::accel_working() { return attached(); }

amd_core::AmdInfoBlock AmdNavi2xInfoDevice::block(amd_core::InfoBlock which) {
  kernel::ScopedMutex guard(lock_);
  amd_core::AmdInfoBlock b;
  switch (which) {
    case amd_core::InfoBlock::kGfx: b = facts_.gfx; break;
    case amd_core::InfoBlock::kSdma: b = facts_.sdma; break;
    case amd_core::InfoBlock::kVcn: b = facts_.vcn; break;
    case amd_core::InfoBlock::kJpeg: b = facts_.jpeg; break;
    default: break;   // no UVD, VCE or VPE on GC 10.3
  }
  b.valid = b.valid && host_ != nullptr;
  return b;
}

uint32_t AmdNavi2xInfoDevice::user_rings(uint32_t hw_ip) {
  kernel::ScopedMutex guard(lock_);
  return host_ ? host_->ready_rings(hw_ip) : 0;
}

int AmdNavi2xInfoDevice::runtime_resume() {
  kernel::ScopedMutex guard(lock_);
  if (!host_ || detaching_) [[unlikely]] return kEnodev;
  ++users_;
  return 0;
}

void AmdNavi2xInfoDevice::runtime_put() {
  kernel::ScopedMutex guard(lock_);
  if (users_ == 0) [[unlikely]] return;
  if (--users_ == 0 && detaching_) drained_.notify_all();
}

uint64_t AmdNavi2xInfoDevice::gpu_clock_counter() {
  kernel::ScopedMutex guard(lock_);
  if (!host_) [[unlikely]] return 0;
  const Optional<uint64_t> t = host_->timestamp();
  return t.has_value() ? *t : 0;
}

amd_core::AmdInfoFirmware AmdNavi2xInfoDevice::firmware(InfoFirmware which, uint32_t index) {
  kernel::ScopedMutex guard(lock_);
  return facts_.firmware.get(which, index);
}

amd_core::AmdInfoCounters AmdNavi2xInfoDevice::counters() {
  kernel::ScopedMutex guard(lock_);
  amd_core::AmdInfoCounters c;
  c.vram_lost = host_ ? host_->vram_lost() : 0;
  return c;
}

amd_core::AmdInfoMemory AmdNavi2xInfoDevice::memory() {
  kernel::ScopedMutex guard(lock_);
  return host_ ? host_->memory() : amd_core::AmdInfoMemory{};
}

amd_core::AmdInfoGds AmdNavi2xInfoDevice::gds() {
  kernel::ScopedMutex guard(lock_);
  if (!facts_.gfx.present) return {};
  return amd_core::AmdInfoGds{kInfoGdsBytes, kInfoGwsEntries, kInfoOaEntries};
}

void AmdNavi2xInfoDevice::mmr_begin() {
  mmr_lock_.lock();
  kernel::ScopedMutex guard(lock_);
  // The GC registers read back zeros or garbage while GFXOFF has the graphics core powered off: hold it off around the reads.
  gfxoff_held_ = host_ && host_->hold_gfxoff(true);
}

void AmdNavi2xInfoDevice::mmr_end() {
  {
    kernel::ScopedMutex guard(lock_);
    if (host_ && gfxoff_held_) (void)host_->hold_gfxoff(false);
    gfxoff_held_ = false;
  }
  mmr_lock_.unlock();
}

bool AmdNavi2xInfoDevice::Mmr::read(uint32_t, uint32_t, uint32_t dword_offset, uint32_t* value) {
  // No register of this SoC's list is read per shader engine or array: the selection of the request is not applied.
  return owner_.read_register(dword_offset, value);
}

bool AmdNavi2xInfoDevice::read_register(uint32_t dword_offset, uint32_t* value) {
  kernel::ScopedMutex guard(lock_);
  *value = 0;
  if (!host_ || !mmr_list_.allowed(dword_offset)) [[unlikely]] return false;
  // GB_ADDR_CONFIG is the value GC init read (the reference answers its copy).
  if (dword_offset == mmr_list_.gb_addr_config_word()) {
    *value = facts_.gb_addr_config;
    return true;
  }
  *value = host_->read_register(dword_offset);
  return true;
}

void AmdNavi2xInfoDevice::device_state(amd_core::AmdInfoDeviceState& out) {
  kernel::ScopedMutex guard(lock_);
  out = facts_.state;
}

ConstByteView AmdNavi2xInfoDevice::vbios() {
  kernel::ScopedMutex guard(lock_);
  return facts_.vbios;
}

Optional<amd_core::AmdInfoVbiosAtom> AmdNavi2xInfoDevice::vbios_atom() {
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

bool AmdNavi2xInfoDevice::dpm_enabled() {
  kernel::ScopedMutex guard(lock_);
  return host_ != nullptr && facts_.state.dpm_enabled;
}

int AmdNavi2xInfoDevice::read_sensor(InfoSensor sensor, uint32_t* value) {
  kernel::ScopedMutex guard(lock_);
  if (!host_ || !facts_.sensors) [[unlikely]] return kEinval;
  if (InfoSensorReader::is_pstate(sensor)) {
    if (!facts_.pstates_known) [[unlikely]] return kEinval;
    return sensors_.read(ConstByteView(), sensor, facts_.pstates, value);
  }
  if (sensor == InfoSensor::kVddgfx && InfoSensorReader::vddgfx_from_svi(facts_.smu_backend)) {
    const Optional<uint32_t> telemetry = host_->svi_telemetry();
    if (!telemetry.has_value()) [[unlikely]] return kEinval;
    *value = amd_fw::vddgfx_millivolts(*telemetry);
    return 0;
  }
  uint32_t bytes = 0;
  amd_fw::MetricsLayout layout = amd_fw::MetricsLayout::None;
  const ByteView copy(metrics_, sizeof(metrics_));
  if (host_->read_metrics(copy, &bytes, &layout) != amd_fw::SmuStatus::Ok || bytes > sizeof(metrics_)) [[unlikely]] return kEinval;
  // The layout is chosen once per SMU start; the fields are resolved again only when it changes.
  if (!sensors_.ready() || sensors_.layout() != layout || sensors_.backend() != facts_.smu_backend) {
    if (!sensors_.init(facts_.smu_backend, layout)) [[unlikely]] return kEinval;
  }
  return sensors_.read(ConstByteView(copy.first(bytes)), sensor, facts_.pstates, value);
}

Optional<ArrayView<const amd_core::AmdInfoVideoCodec>> AmdNavi2xInfoDevice::video_codecs(bool encode) {
  kernel::ScopedMutex guard(lock_);
  // A chip without VCN has no codec table (EINVAL), as the reference answers for a SoC whose query fails.
  if (!facts_.vcn.present) return {};
  return encode ? ArrayView<const amd_core::AmdInfoVideoCodec>(encode_, encode_count_)
                : ArrayView<const amd_core::AmdInfoVideoCodec>(decode_, decode_count_);
}

}  // namespace hardware::amd_navi2x
