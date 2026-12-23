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

#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoVpe.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoVcn.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::amd_video {

namespace {

constexpr IpVersion v(uint8_t a, uint8_t b, uint8_t c) { return IpVersion{a, b, c}; }
constexpr uint32_t A = kVpeAbsent;

// 4.1, in the struct's field order.
constexpr VpeRegisterMap kMap61{0x001, 0x002, 0x003, 0x012, A,     A,     0x014, 0x016, 0x02A, 0x037, 0x040, 0x042,
                                0x052, 0x056, 0x080, 0x082, 0x083, 0x084, 0x085, 0x086, 0x087, 0x088, 0x089, 0x08B,
                                0x08F, 0x090, 0x0AC, 0x0BD, 0x24C, 0x24D, 0x2A4, 0x2A5, 0x2FA, 0x2FB, 0x2FC};
// 6.1.1: the 6.1.0 header with five kernel constants; no VPEC_CNTL2; the checksum and status registers are never touched there.
constexpr VpeRegisterMap kMap611{0x001, 0x002, 0x003, 0x012, 0x013, 0x014, 0x016, A,     0x02C, 0x04C, A,     A,
                                 A,     A,     0x080, 0x082, 0x083, 0x084, 0x085, 0x086, 0x087, 0x088, 0x089, 0x08B,
                                 0x08F, 0x090, 0x0AC, 0x0BD, 0x24C, 0x24D, 0x2A4, 0x2A5, 0x2FA, 0x2FB, 0x2FC};
constexpr VpeRegisterMap kMap20{0x001, 0x002, 0x003, 0x0B8, 0x012, 0x013, 0x016, 0x01A, 0x032, 0x052, 0x05C, 0x05E,
                                0x06E, 0x072, 0x0C0, 0x0C2, 0x0C3, 0x0C4, 0x0C5, 0x0C6, 0x0C7, 0x0C8, 0x0C9, 0x0CB,
                                0x0CF, 0x0D0, 0x0EC, 0x103, 0x28C, 0x28D, 0x2E4, 0x2E5, 0x33A, 0x33B, 0x33C};
constexpr VpeRegisterMap kMap30{0x001, 0x002, 0x003, 0x0B8, A,     A,     0x016, 0x01A, 0x033, 0x054, 0x05E, 0x060,
                                0x070, 0x074, 0x0C0, 0x0C2, 0x0C3, 0x0C4, 0x0C5, 0x0C6, 0x0C7, 0x0C8, 0x0C9, 0x0CB,
                                0x0CF, 0x0D0, 0x0EC, 0x103, 0x28C, 0x28D, 0x2E4, 0x2E5, 0x33A, 0x33B, 0x33C};

constexpr uint32_t kRbSizeMax = 31;
constexpr uint32_t kDpmRequestInterval = 24000, kDpmThreshold = 1'200'000;
constexpr uint32_t kSocLevels[4] = {0, 3, 5, 7};
constexpr uint32_t kSyncInterval = 4, kWaitInterval = 10, kPollRetries = 0xFFF;

bool lo_hi(DwordWriter& w, uint64_t address) {
  w.put(static_cast<uint32_t>(address));
  w.put(static_cast<uint32_t>(address >> 32));
  return w.ok();
}

}  // namespace

VpeModel vpe_model(IpVersion version) {
  if (version == v(6, 1, 0) || version == v(6, 1, 3)) return VpeModel::Vpe61;
  if (version == v(6, 1, 1)) return VpeModel::Vpe611;
  if (version == v(2, 0, 0) || version == v(2, 2, 0)) return VpeModel::Vpe20;
  if (version == v(3, 0, 0) || version == v(3, 0, 1)) return VpeModel::Vpe30;
  return VpeModel::None;
}

uint32_t vpe_instances(VpeModel model) {
  if (model == VpeModel::None) return 0;
  return model == VpeModel::Vpe611 ? 2 : 1;
}

VpeLevel vpe_level(IpVersion version) {
  if (version == v(6, 1, 0) || version == v(6, 1, 3)) return VpeLevel::Vpe10;
  if (version == v(6, 1, 1) || version == v(6, 1, 2)) return VpeLevel::Vpe11;
  if (version == v(2, 0, 0)) return VpeLevel::Vpe20;
  if (version == v(2, 2, 0)) return VpeLevel::Vpe22;
  return VpeLevel::None;
}

VpeCaps vpe_caps(VpeLevel level) {
  VpeCaps caps;
  const bool v2 = level == VpeLevel::Vpe20 || level == VpeLevel::Vpe22;
  caps.rotation = caps.vertical_flip = caps.global_alpha = caps.luma_key = caps.sharpening = v2;
  caps.yuv_outputs = caps.packed_inputs = v2;
  caps.horizontal_flip = level != VpeLevel::None;
  return caps;
}

bool vpe_register_map(VpeModel model, VpeRegisterMap* out) {
  switch (model) {
    case VpeModel::Vpe61: *out = kMap61; return true;
    case VpeModel::Vpe611: *out = kMap611; return true;
    case VpeModel::Vpe20: *out = kMap20; return true;
    case VpeModel::Vpe30: *out = kMap30; return true;
    case VpeModel::None: break;
  }
  return false;
}

bool vpe_firmware_name(IpVersion version, SigningVariant signing, FirmwareName* out) {
  constexpr IpVersion kNamed[] = {v(6, 1, 0), v(6, 1, 1), v(6, 1, 3), v(2, 0, 0), v(2, 2, 0), v(3, 0, 0), v(3, 0, 1)};
  bool known = false;
  for (const IpVersion& candidate : kNamed) known |= candidate == version;
  if (!known || signing == SigningVariant::Both) [[unlikely]] return false;
  out->clear();
  bool ok = out->append("amdgpu/vpe_") && out->append_uint(version.major) && out->push_back('_') && out->append_uint(version.minor) &&
            out->push_back('_') && out->append_uint(version.revision);
  if (signing == SigningVariant::PreProduction) ok = ok && out->append("_p");
  if (signing == SigningVariant::AlternateKey) ok = ok && out->append("_l");
  return ok && out->append(".bin");
}

FirmwareError parse_vpe_firmware(ConstByteView file, VpeFirmware* out) {
  VpeFirmware f;
  const FirmwareError error = parse_firmware_header(file, &f.header);
  if (error != FirmwareError::None) [[unlikely]] return error;
  if (f.header.header_version_major != 1 || f.header.header_size_bytes < 0x40) [[unlikely]] return FirmwareError::HeaderSize;
  ByteReader reader(file);
  if (!reader.skip(0x20)) [[unlikely]] return FirmwareError::Truncated;
  f.feature_version = reader.le32();
  const uint32_t ctx_size = reader.le32();
  f.ctx_jt_offset = reader.le32();
  f.ctx_jt_size = reader.le32();
  const uint32_t ctl_offset = reader.le32();
  const uint32_t ctl_size = reader.le32();
  f.ctl_jt_offset = reader.le32();
  f.ctl_jt_size = reader.le32();
  if (!reader.ok()) [[unlikely]] return FirmwareError::Truncated;
  if (!driver::firmware_slice(file, f.header.ucode_array_offset_bytes, ctx_size, &f.ctx) ||
      !driver::firmware_slice(file, ctl_offset, ctl_size, &f.ctl)) [[unlikely]] {
    return FirmwareError::UcodeOutside;
  }
  if (ctx_size == 0 || ctl_size == 0 || (ctx_size & 3) != 0 || (ctl_size & 3) != 0) [[unlikely]] return FirmwareError::BadTable;
  *out = f;
  return FirmwareError::None;
}

uint32_t vpe_smu_power_message(VpeSmu smu, bool up) {
  if (smu == VpeSmu::V15_0_0) return up ? 0x1C : 0x1D;
  return up ? 0x31 : 0x32;
}

uint32_t vpe_ring_bytes(uint32_t submissions) {
  if (submissions == 0) [[unlikely]] return 0;
  const uint64_t want = uint64_t{1024} * 4 * submissions;
  uint64_t size = 1;
  while (size < want) size <<= 1;   // want < 2^45: at most 45 steps
  return size > UINT32_MAX ? 0 : static_cast<uint32_t>(size);
}

uint32_t vpe_pratio(uint32_t numerator, uint32_t denominator) {
  if (denominator == 0) [[unlikely]] return 0;
  const uint64_t ratio = (uint64_t{numerator} * 256 + denominator / 2) / denominator;
  return (ratio >> 8) > 1 ? 0 : static_cast<uint32_t>(ratio);
}

bool vpe_dpm_settings(ArrayView<const uint32_t> socclk, ArrayView<const uint32_t> vpeclk, VpeDpmSettings* out) {
  if (socclk.size() != vpeclk.size() || socclk.size() == 0 || socclk.size() > 64) [[unlikely]] return false;
  uint32_t usable = 0;
  for (uint32_t i = 0; i < vpeclk.size(); ++i) usable = vpeclk[i] != 0 ? i + 1 : usable;
  VpeDpmSettings s;
  bool zero = usable == 0;
  for (uint32_t k = 0; k < 4 && usable != 0; ++k) {
    const uint32_t i = kSocLevels[k] < usable ? kSocLevels[k] : usable - 1;
    s.levels[k] = socclk[i] < vpeclk[i] ? socclk[i] : vpeclk[i];
    zero |= s.levels[k] == 0;
  }
  if (!zero) {
    s.pratio = vpe_pratio(s.levels[3], s.levels[2]) | (vpe_pratio(s.levels[2], s.levels[1]) << 9) |
               (vpe_pratio(s.levels[1], s.levels[0]) << 18);
    s.enabled = true;
  }
  *out = s;
  return true;
}

const char* vpe_status_name(VpeStatus status) {
  switch (status) {
    case VpeStatus::Ok: return "ok";
    case VpeStatus::BadConfig: return "bad configuration";
    case VpeStatus::Busy: return "busy";
    case VpeStatus::PspRefused: return "PSP refused";
    case VpeStatus::SmuRefused: return "SMU refused";
    case VpeStatus::Timeout: return "timeout";
    case VpeStatus::RegisterFault: return "register fault";
    case VpeStatus::DpmDisabled: return "DPM disabled";
  }
  return "?";
}

// --- AmdVideoVpe

VpeStatus AmdVideoVpe::check(const VpeConfig& c) const {
  const VpeModel model = vpe_model(c.version);
  if (model == VpeModel::None || count_ != vpe_instances(model)) [[unlikely]] return VpeStatus::BadConfig;
  for (uint32_t i = 0; i < count_; ++i) {
    if (regs_[i] == nullptr) [[unlikely]] return VpeStatus::BadConfig;
  }
  uint32_t order = 0;
  for (uint32_t b = c.ring_bytes; b > 1; b >>= 1) ++order;
  const bool pow2 = c.ring_bytes != 0 && (c.ring_bytes & (c.ring_bytes - 1)) == 0;
  if (!pow2 || c.ring_bytes < 1024 || order - 2 > kRbSizeMax || (c.ring & 0xFF) != 0 || (c.rptr_writeback & 3) != 0) [[unlikely]] {
    return VpeStatus::BadConfig;
  }
  return VpeStatus::Ok;
}

VpeStatus AmdVideoVpe::finish() const {
  for (uint32_t i = 0; i < count_; ++i) {
    if (regs_[i]->fault()) [[unlikely]] return VpeStatus::RegisterFault;
  }
  return VpeStatus::Ok;
}

void AmdVideoVpe::update(uint32_t instance, uint32_t dword, uint32_t mask, uint32_t value) {
  (void)regs_[instance]->update(r(dword), mask, value);
}

VpeStatus AmdVideoVpe::direct_load(VpeModel model, const VpeFirmware& firmware) {
  using namespace vpe_bits;
  VpeRegisterMap m;
  if (!vpe_register_map(model, &m)) [[unlikely]] return VpeStatus::BadConfig;
  const bool v2 = model == VpeModel::Vpe20 || model == VpeModel::Vpe30;
  const uint32_t loaded = v2 ? 1 : count_;
  if (v2) {                                                                               // 1: the "clean" check
    AmdVideoRegisters& regs = *regs_[0];
    update(0, m.f32_cntl, kF32Halt | kF32Th1Reset | kF32Th0ChecksumClr | kF32Th1ChecksumClr,
           kF32Halt | kF32Th1Reset | kF32Th0ChecksumClr | kF32Th1ChecksumClr);
    const uint32_t f32 = regs.read(r(m.f32_cntl));
    if (regs.fault()) [[unlikely]] return VpeStatus::RegisterFault;
    if ((f32 & kF32Halt) == 0) [[unlikely]] return VpeStatus::Busy;
    update(0, m.f32_cntl, kF32Th0ChecksumClr | kF32Th1ChecksumClr, 0);
    const uint32_t dirty = regs.read(r(m.ucode_checksum)) | regs.read(r(m.ucode1_checksum)) |
                           (regs.read(r(m.status2)) & kInstrPtrMask) | (regs.read(r(m.status6)) & kInstrPtrMask);
    if (regs.fault()) [[unlikely]] return VpeStatus::RegisterFault;
    if (dirty != 0) [[unlikely]] return VpeStatus::Busy;
    update(0, m.pg_cntl, kPgEn, 0);
  } else {
    for (uint32_t i = 0; i < count_; ++i) update(i, m.f32_cntl, kF32Halt | kF32Th1Reset, kF32Halt | kF32Th1Reset);
  }
  for (uint32_t i = 0; i < loaded; ++i) {                                                 // 2
    const ConstByteView images[2] = {firmware.ctx, firmware.ctl};
    const uint32_t starts[2] = {0, kVpeThread1UcodeOffset};
    for (uint32_t t = 0; t < 2; ++t) {
      regs_[i]->write(r(m.ucode_addr), starts[t]);
      ByteReader reader(images[t]);
      while (reader.remaining() >= 4) regs_[i]->write(r(m.ucode_data), reader.le32());
    }
  }
  if (v2) update(0, m.pg_cntl, kPgEn, kPgEn);                                            // 3
  for (uint32_t i = 0; i < loaded; ++i) update(i, m.f32_cntl, kF32Halt | kF32Th1Reset, 0);   // 4
  return finish();
}

VpeStatus AmdVideoVpe::psp_load(const VpeRegisterMap& m) {
  uint64_t offset = 0;
  if (!regs_[0]->byte_offset(r(m.f32_cntl), &offset)) [[unlikely]] return VpeStatus::RegisterFault;
  const uint32_t command[2] = {static_cast<uint32_t>(offset / 4),
                               vpe_bits::kF32ResetValue & ~(vpe_bits::kF32Halt | vpe_bits::kF32Th1Reset)};
  if (!platform_.psp_ip_firmware_load(kPspFwTypeVpe, ArrayView<const uint32_t>(command, 2))) [[unlikely]] return VpeStatus::PspRefused;
  return VpeStatus::Ok;
}

VpeStatus AmdVideoVpe::load_microcode(const VpeConfig& c, const VpeFirmware& firmware, ArrayView<const uint32_t> socclk,
                                      ArrayView<const uint32_t> vpeclk) {
  const VpeStatus valid = check(c);
  if (valid != VpeStatus::Ok) [[unlikely]] return valid;
  const VpeModel model = vpe_model(c.version);
  VpeRegisterMap m;
  if (!vpe_register_map(model, &m)) [[unlikely]] return VpeStatus::BadConfig;
  for (uint32_t i = 0; i < count_; ++i) regs_[i]->clear_fault();
  VpeStatus status = c.psp_load ? psp_load(m) : direct_load(model, firmware);
  if (status != VpeStatus::Ok) [[unlikely]] return status;
  const bool v2 = model == VpeModel::Vpe20 || model == VpeModel::Vpe30;
  const uint32_t umsch = v2 ? 1 : count_;
  for (uint32_t i = 0; i < umsch; ++i) update(i, m.cntl, vpe_bits::kCntlUmschIntEnable, 0);
  if (v2) update(0, m.cntl2, vpe_bits::kCntl2IbFifoWatermarkMask, 1u << vpe_bits::kCntl2IbFifoWatermarkShift);
  if (model == VpeModel::Vpe611) {
    status = set_collaborate(c, true);
    if (status != VpeStatus::Ok) [[unlikely]] return status;
  }
  if (c.dpm) {
    status = configure_dpm(c, socclk, vpeclk);
    if (status == VpeStatus::RegisterFault) [[unlikely]] return status;   // a refused DPM set-up is only a warning in the driver
  }
  return finish();
}

VpeStatus AmdVideoVpe::set_collaborate(const VpeConfig& c, bool enable) {
  using namespace vpe_bits;
  const VpeStatus valid = check(c);
  if (valid != VpeStatus::Ok) [[unlikely]] return valid;
  VpeRegisterMap m;
  if (!vpe_register_map(vpe_model(c.version), &m) || m.collaborate_cntl == kVpeAbsent || count_ < 2) [[unlikely]] {
    return VpeStatus::BadConfig;
  }
  const uint32_t cfg_mask = kCfgMasterIdMask | kCfgMasterEn | kCfgSlave0IdMask | kCfgSlave0En;
  const uint32_t cfg = enable ? (0u | kCfgMasterEn | (1u << kCfgSlave0IdShift) | kCfgSlave0En) : 0u;
  for (uint32_t i = 0; i < count_; ++i) {
    update(i, m.collaborate_cntl, kCollaborateModeEn, enable ? kCollaborateModeEn : 0);
    // Disabling clears the two enables and keeps the ids.
    update(i, m.collaborate_cfg, enable ? cfg_mask : (kCfgMasterEn | kCfgSlave0En), cfg);
  }
  return finish();
}

VpeStatus AmdVideoVpe::configure_dpm(const VpeConfig& c, ArrayView<const uint32_t> socclk, ArrayView<const uint32_t> vpeclk) {
  const VpeStatus valid = check(c);
  if (valid != VpeStatus::Ok) [[unlikely]] return valid;
  VpeRegisterMap m;
  if (!vpe_register_map(vpe_model(c.version), &m)) [[unlikely]] return VpeStatus::BadConfig;
  AmdVideoRegisters& regs = *regs_[0];
  update(0, m.pub_dummy2, 1, 1);                                                          // 1
  VpeDpmSettings s;
  if (!vpe_dpm_settings(socclk, vpeclk, &s) || !s.enabled) {                             // 2 to 4
    update(0, m.pub_dummy2, 1, 0);
    return regs.fault() ? VpeStatus::RegisterFault : VpeStatus::DpmDisabled;
  }
  regs.write(r(m.q6_dummy4), s.pratio);                                                   // 6
  regs.write(r(m.q5_dummy3), kDpmRequestInterval);                                        // 7
  regs.write(r(m.q5_dummy4), kDpmThreshold);
  regs.write(r(m.q7_dummy2), kDpmThreshold);
  regs.write(r(m.q7_dummy3), kDpmThreshold);
  return finish();
}

VpeStatus AmdVideoVpe::start_ring(const VpeConfig& c) {
  using namespace vpe_bits;
  const VpeStatus valid = check(c);
  if (valid != VpeStatus::Ok) [[unlikely]] return valid;
  VpeRegisterMap m;
  if (!vpe_register_map(vpe_model(c.version), &m)) [[unlikely]] return VpeStatus::BadConfig;
  uint32_t order = 0;
  for (uint32_t b = c.ring_bytes / 4; b > 1; b >>= 1) ++order;
  for (uint32_t i = 0; i < count_; ++i) {
    AmdVideoRegisters& regs = *regs_[i];
    regs.clear_fault();
    update(i, m.rb_cntl, kRbSizeMask | kRbPriv | kRbVmidMask, (order << kRbSizeShift) | kRbPriv);   // 1
    regs.write(r(m.rb_rptr), 0);                                                                     // 2
    regs.write(r(m.rb_rptr_hi), 0);
    regs.write(r(m.rb_wptr), 0);
    regs.write(r(m.rb_wptr_hi), 0);
    regs.write(r(m.rb_rptr_addr_lo), static_cast<uint32_t>(c.rptr_writeback) & ~3u);                 // 3
    regs.write(r(m.rb_rptr_addr_hi), static_cast<uint32_t>(c.rptr_writeback >> 32));
    regs.write(r(m.rb_base), static_cast<uint32_t>(c.ring >> 8));                                    // 4
    regs.write(r(m.rb_base_hi), static_cast<uint32_t>(c.ring >> 40));
    regs.write(r(m.minor_ptr_update), kMinorPtrUpdateEnable);                                        // 5
    regs.write(r(m.rb_wptr), 0);
    regs.write(r(m.rb_wptr_hi), 0);
    regs.write(r(m.minor_ptr_update), 0);
    const uint32_t index = kVpeDoorbellIndex + 4 * i;                                                // 6
    update(i, m.doorbell_offset, kDoorbellOffsetMask, index << 2);
    update(i, m.doorbell, kDoorbellEnable, c.use_doorbell ? kDoorbellEnable : 0);
    platform_.set_doorbell_range(i, index, c.use_doorbell ? kVpeDoorbellRangeSize : 0);
    update(i, m.rb_cntl, kRptrWritebackEnable | kRbEnable, kRptrWritebackEnable | kRbEnable);       // 7
    update(i, m.ib_cntl, kIbEnable, kIbEnable);                                                      // 8
  }
  return finish();
}

VpeStatus AmdVideoVpe::stop(const VpeConfig& c) {
  const VpeStatus valid = check(c);
  if (valid != VpeStatus::Ok) [[unlikely]] return valid;
  VpeRegisterMap m;
  if (!vpe_register_map(vpe_model(c.version), &m)) [[unlikely]] return VpeStatus::BadConfig;
  for (uint32_t i = 0; i < count_; ++i) {
    regs_[i]->clear_fault();
    update(i, m.queue_reset_req, vpe_bits::kQueue0Reset, vpe_bits::kQueue0Reset);
    if (!wait_soc15(*regs_[i], time_, r(m.queue_reset_req), vpe_bits::kQueue0Reset, 0)) [[unlikely]] {
      return regs_[i]->fault() ? VpeStatus::RegisterFault : VpeStatus::Timeout;
    }
  }
  return finish();
}

VpeStatus AmdVideoVpe::enable_trap(const VpeConfig& c, bool enable) {
  const VpeStatus valid = check(c);
  if (valid != VpeStatus::Ok) [[unlikely]] return valid;
  VpeRegisterMap m;
  if (!vpe_register_map(vpe_model(c.version), &m)) [[unlikely]] return VpeStatus::BadConfig;
  regs_[0]->clear_fault();
  update(0, m.cntl, vpe_bits::kCntlTrapEnable, enable ? vpe_bits::kCntlTrapEnable : 0);
  return finish();
}

VpeStatus AmdVideoVpe::set_wptr(const VpeConfig& c, uint64_t wptr_dwords) {
  const VpeStatus valid = check(c);
  if (valid != VpeStatus::Ok) [[unlikely]] return valid;
  if (wptr_dwords > (UINT64_MAX >> 2)) [[unlikely]] return VpeStatus::BadConfig;
  const uint64_t bytes = wptr_dwords << 2;
  if (c.use_doorbell) {
    for (uint32_t i = 0; i < count_; ++i) platform_.doorbell64(kVpeDoorbellIndex + 4 * i, bytes);
    return VpeStatus::Ok;
  }
  VpeRegisterMap m;
  if (!vpe_register_map(vpe_model(c.version), &m)) [[unlikely]] return VpeStatus::BadConfig;
  for (uint32_t i = 0; i < count_; ++i) {
    regs_[i]->write(r(m.rb_wptr), static_cast<uint32_t>(bytes));
    regs_[i]->write(r(m.rb_wptr_hi), static_cast<uint32_t>(bytes >> 32));
  }
  return finish();
}

uint64_t AmdVideoVpe::rptr_dwords(const VpeConfig& c) {
  VpeRegisterMap m;
  if (check(c) != VpeStatus::Ok || !vpe_register_map(vpe_model(c.version), &m)) [[unlikely]] return 0;
  const uint64_t low = regs_[0]->read(r(m.rb_rptr));
  return (low | (uint64_t{regs_[0]->read(r(m.rb_rptr_hi))} << 32)) >> 2;
}

VpeStatus AmdVideoVpe::ungate(const VpeConfig& c) {
  if (check(c) != VpeStatus::Ok) [[unlikely]] return VpeStatus::BadConfig;
  if (c.dpm && !platform_.smu_message(vpe_smu_power_message(c.smu, true), 0)) [[unlikely]] return VpeStatus::SmuRefused;
  return VpeStatus::Ok;
}

VpeStatus AmdVideoVpe::gate(const VpeConfig& c) {
  if (check(c) != VpeStatus::Ok) [[unlikely]] return VpeStatus::BadConfig;
  if (c.dpm && !platform_.smu_message(vpe_smu_power_message(c.smu, false), 0)) [[unlikely]] return VpeStatus::SmuRefused;
  return VpeStatus::Ok;
}

VpeStatus AmdVideoVpe::notify_new_context(const VpeConfig& c) {
  const VpeStatus valid = check(c);
  if (valid != VpeStatus::Ok) [[unlikely]] return valid;
  VpeRegisterMap m;
  if (!vpe_register_map(vpe_model(c.version), &m)) [[unlikely]] return VpeStatus::BadConfig;
  regs_[0]->clear_fault();
  const uint32_t value = regs_[0]->read(r(m.q6_dummy3));
  regs_[0]->write(r(m.q6_dummy3), value ^ 1u);
  return finish();
}

uint32_t AmdVideoVpe::requested_dpm_level(const VpeConfig& c) {
  VpeRegisterMap m;
  if (check(c) != VpeStatus::Ok || !vpe_register_map(vpe_model(c.version), &m)) [[unlikely]] return 0;
  return regs_[0]->read(r(m.q7_dummy1));
}

VpeStatus AmdVideoVpe::preempt(const VpeConfig& c, const volatile uint32_t* fence, uint32_t sequence, uint32_t timeout_us) {
  const VpeStatus valid = check(c);
  if (valid != VpeStatus::Ok) [[unlikely]] return valid;
  if (fence == nullptr) [[unlikely]] return VpeStatus::BadConfig;
  VpeRegisterMap m;
  if (!vpe_register_map(vpe_model(c.version), &m)) [[unlikely]] return VpeStatus::BadConfig;
  regs_[0]->clear_fault();
  regs_[0]->write(r(m.preempt), 1);
  bool reached = false;
  for (uint32_t waited = 0; !reached; ++waited) {
    reached = *fence == sequence;
    if (reached || waited >= timeout_us) break;
    time_.delay_us(1);
  }
  regs_[0]->write(r(m.preempt), 0);
  if (regs_[0]->fault()) [[unlikely]] return VpeStatus::RegisterFault;
  return reached ? VpeStatus::Ok : VpeStatus::Timeout;
}

// --- VpeIdlePolicy

VpePowerAction VpeIdlePolicy::begin_use() {
  armed_ = false;
  if (running_) return VpePowerAction::None;
  running_ = true;
  return VpePowerAction::UngateAndNotify;
}

void VpeIdlePolicy::end_use(uint64_t now_us) {
  armed_ = true;
  deadline_ = now_us + kVpeIdleTimeoutUs;
}

VpePowerAction VpeIdlePolicy::timer(uint64_t now_us, uint32_t outstanding_fences, bool hold_for_dpm_level) {
  if (!armed_ || now_us < deadline_) return VpePowerAction::None;
  if (outstanding_fences != 0 || hold_for_dpm_level) {
    deadline_ = now_us + kVpeIdleTimeoutUs;
    return VpePowerAction::None;
  }
  armed_ = false;
  running_ = false;
  return VpePowerAction::Gate;
}

// --- 10.2

bool vpe_nop(DwordWriter& w, uint32_t count) {
  if (count == 0 || count > 0x4000) [[unlikely]] return false;
  w.put(vpe_header(vpe_op::kNop, 0) | ((count - 1) << 16));
  for (uint32_t i = 1; i < count; ++i) w.put(vpe_header(vpe_op::kNop, 0));
  return w.ok();
}

bool vpe_pad(DwordWriter& w, uint64_t ring_position) {
  const uint32_t pad = static_cast<uint32_t>((16 - (ring_position & 15)) & 15);
  return pad == 0 ? w.ok() : vpe_nop(w, pad);
}

bool vpe_indirect(DwordWriter& w, uint32_t vmid, uint64_t ib, uint32_t length_dwords, uint64_t csa) {
  if (vmid > 15 || (ib & 0x1F) != 0 || length_dwords == 0) [[unlikely]] return false;
  w.put(vpe_header(vpe_op::kIndirect, 0) | (vmid << 16));
  lo_hi(w, ib);
  w.put(length_dwords);
  return lo_hi(w, csa);
}

bool vpe_fence(DwordWriter& w, uint64_t address, uint32_t value) {
  if ((address & 3) != 0) [[unlikely]] return false;
  w.put(vpe_header(vpe_op::kFence, 0));
  lo_hi(w, address);
  w.put(value);
  return w.ok();
}

void vpe_trap(DwordWriter& w) {
  w.put(vpe_header(vpe_op::kTrap, 0));
  w.put(0);
}

void vpe_collab_sync(DwordWriter& w, uint32_t index) {
  w.put(vpe_header(vpe_op::kCollabSync, 0));
  w.put(index);
}

bool vpe_pred_exe(DwordWriter& w, uint32_t device_select, uint32_t count) {
  if (device_select > 0xFFFF || count > 0x1FFF) [[unlikely]] return false;
  w.put(vpe_header(vpe_op::kPredExe, 0) | (device_select << 16));
  w.put(count & 0x1FFF);
  return w.ok();
}

bool vpe_poll_regmem(DwordWriter& w, const VpePoll& p) {
  if (p.interval > 0xFFFF || p.retries > 0xFFF) [[unlikely]] return false;
  if (p.memory ? (p.address & 3) != 0 : p.address > 0x3FFFFFFF) [[unlikely]] return false;
  w.put(vpe_header(vpe_op::kPollRegmem, 0) | (3u << 28) | (p.memory ? 1u << 31 : 0u));
  if (p.memory) {
    lo_hi(w, p.address);
  } else {
    w.put(static_cast<uint32_t>(p.address) << 2);
    w.put(0);
  }
  w.put(p.reference);
  w.put(p.mask);
  w.put(p.interval | (p.retries << 16));
  return w.ok();
}

bool vpe_reg_write(DwordWriter& w, uint32_t reg_dword, uint32_t value) {
  if (reg_dword > 0x3FFFFFFF) [[unlikely]] return false;
  w.put(vpe_header(vpe_op::kRegWrite, 0));
  w.put(reg_dword << 2);
  w.put(value);
  return w.ok();
}

bool vpe_cond_exe(DwordWriter& w, uint64_t address, uint64_t* count_index) {
  if ((address & 3) != 0) [[unlikely]] return false;
  w.put(vpe_header(vpe_op::kCondExe, 0));
  lo_hi(w, address);
  w.put(1);
  *count_index = w.position();
  w.put(0);
  return w.ok();
}

bool vpe_emit_fence(DwordWriter& w, bool collaborate, uint64_t address, uint64_t sequence, bool sequence64, bool trap) {
  if (!vpe_fence(w, address, static_cast<uint32_t>(sequence))) [[unlikely]] return false;
  if (sequence64 && !vpe_fence(w, address + 4, static_cast<uint32_t>(sequence >> 32))) [[unlikely]] return false;
  if (trap) vpe_trap(w);
  if (collaborate) vpe_collab_sync(w, kVpeKernelSyncIndex);
  return w.ok();
}

bool vpe_emit_reg_write(DwordWriter& w, bool collaborate, uint32_t reg_dword, uint32_t value) {
  if (collaborate && !vpe_pred_exe(w, 0, 3)) [[unlikely]] return false;
  return vpe_reg_write(w, reg_dword, value);
}

bool vpe_emit_reg_wait(DwordWriter& w, bool collaborate, uint32_t reg_dword, uint32_t reference, uint32_t mask) {
  if (collaborate && !vpe_pred_exe(w, 0, 6)) [[unlikely]] return false;
  VpePoll p;
  p.address = reg_dword;
  p.reference = reference;
  p.mask = mask;
  p.interval = kWaitInterval;
  p.retries = kPollRetries;
  return vpe_poll_regmem(w, p);
}

bool vpe_emit_pipeline_sync(DwordWriter& w, uint64_t fence_address, uint32_t sequence) {
  VpePoll p;
  p.memory = true;
  p.address = fence_address;
  p.reference = sequence;
  p.interval = kSyncInterval;
  p.retries = kPollRetries;
  return vpe_poll_regmem(w, p);
}

bool vpe_ring_test(DwordWriter& w, uint64_t slot) { return vpe_fence(w, slot, kVpeTestValue); }

bool vpe_test_ib(DwordWriter& w, uint64_t slot) { return vpe_fence(w, slot, kVpeTestValue) && vpe_nop(w, 4); }

// --- 10.3

bool vpe_count_down(VpeLevel level, uint32_t index, uint32_t segments, uint32_t pipes, uint32_t* out) {
  const bool v2 = level == VpeLevel::Vpe20 || level == VpeLevel::Vpe22;
  if (level == VpeLevel::None || segments == 0 || index >= segments || pipes == 0 || (!v2 && pipes != 1)) [[unlikely]] return false;
  const uint32_t value = (segments - index + pipes - 1) / pipes - 1;
  const uint32_t limit = level == VpeLevel::Vpe10 ? 0xF : level == VpeLevel::Vpe11 ? 0x1F : 0xFF;
  if (value > limit) [[unlikely]] return false;
  *out = value;
  return true;
}

bool vpe_desc(DwordWriter& w, VpeLevel level, uint32_t count_down, const VpeDescriptorRef& plane, ArrayView<const VpeDescriptorRef> configs) {
  const bool v2 = level == VpeLevel::Vpe20 || level == VpeLevel::Vpe22;
  if (level == VpeLevel::None || configs.size() == 0 || configs.size() > 256) [[unlikely]] return false;
  const uint32_t cd_limit = level == VpeLevel::Vpe10 ? 0xF : level == VpeLevel::Vpe11 ? 0x1F : 0xFF;
  if (count_down > cd_limit) [[unlikely]] return false;
  const uint64_t align = v2 ? 63 : 3;
  const uint8_t tmz_limit = v2 ? 0xF : 1;
  auto low = [&](const VpeDescriptorRef& d, bool config) -> uint32_t {
    const uint32_t reuse = config && d.reuse ? (v2 ? 1u << 5 : 1u << 1) : 0u;
    return static_cast<uint32_t>(d.address) | reuse | d.tmz;
  };
  if ((plane.address & align) != 0 || plane.tmz > tmz_limit || plane.reuse) [[unlikely]] return false;
  for (const VpeDescriptorRef& d : configs) {
    if ((d.address & align) != 0 || d.tmz > tmz_limit) [[unlikely]] return false;
  }
  w.put(vpe_header(vpe_op::kVpeDesc, 0) | (count_down << 16));
  w.put(low(plane, false));
  w.put(static_cast<uint32_t>(plane.address >> 32));
  w.put(static_cast<uint32_t>(configs.size() - 1));
  for (const VpeDescriptorRef& d : configs) {
    w.put(low(d, true));
    w.put(static_cast<uint32_t>(d.address >> 32));
  }
  return w.ok();
}

namespace {

bool plane_ok(const VpePlane& p, bool v2, bool first) {
  const uint32_t pitch_limit = v2 ? 0x10000 : 0x4000, xy_limit = v2 ? 0xFFFF : 0x3FFF, size_limit = v2 ? 0x4000 : 0x2000;
  const uint32_t first_limit = v2 ? 7 : 3;
  bool ok = (p.address & 0xFF) == 0 && p.pitch != 0 && p.pitch <= pitch_limit && p.x <= xy_limit && p.y <= xy_limit;
  ok &= p.width != 0 && p.height != 0 && p.width <= size_limit && p.height <= size_limit && p.element_size <= 3;
  ok &= p.swizzle <= 0x1F && p.rotation_or_mirror <= first_limit && p.tmz <= (v2 ? 0xF : 1);
  ok &= first || (p.swizzle == 0 && p.rotation_or_mirror == 0 && p.tmz == 0);   // only plane 0 carries them
  return ok;
}

void put_plane(DwordWriter& w, const VpePlane& p, bool v2, bool first) {
  // Plane 0's first dword: TMZ from bit 16 (one bit on 1.x, bits 19:16 on 2.0), swizzle 7:3, rotation / mirror / scan pattern below.
  if (first) w.put((uint32_t{p.tmz} << 16) | (p.swizzle << 3) | p.rotation_or_mirror);
  w.put(static_cast<uint32_t>(p.address));
  w.put(static_cast<uint32_t>(p.address >> 32));
  if (v2) {
    w.put((p.pitch - 1) | (p.element_size << 29));
    w.put(p.x | (p.y << 16));
    w.put((p.width - 1) | ((p.height - 1) << 16));
  } else {
    w.put(p.pitch - 1);
    w.put(p.x | (p.y << 16));
    w.put((p.width - 1) | (p.element_size << 13) | ((p.height - 1) << 16));
  }
}

}  // namespace

bool vpe_plane_desc(DwordWriter& w, VpeLevel level, ArrayView<const VpePlane> sources, ArrayView<const VpePlane> destinations) {
  const bool v2 = level == VpeLevel::Vpe20 || level == VpeLevel::Vpe22;
  const uint32_t max_planes = v2 ? 3 : 2;
  if (level == VpeLevel::None || sources.size() == 0 || sources.size() > max_planes || destinations.size() == 0 ||
      destinations.size() > max_planes) [[unlikely]] {
    return false;
  }
  for (uint32_t i = 0; i < sources.size(); ++i) {
    if (!plane_ok(sources[i], v2, i == 0)) [[unlikely]] return false;
  }
  for (uint32_t i = 0; i < destinations.size(); ++i) {
    if (!plane_ok(destinations[i], v2, i == 0)) [[unlikely]] return false;
  }
  const uint32_t nps0 = static_cast<uint32_t>(sources.size() - 1), npd0 = static_cast<uint32_t>(destinations.size() - 1);
  // NPS1 and NPD1 (stream 1) are 0: one stream each; NPD1 is written as its own value, not as the macro's copy of NPD0.
  w.put(vpe_header(vpe_op::kPlaneCfg, 0) | (nps0 << 16) | (npd0 << 18));
  for (uint32_t i = 0; i < sources.size(); ++i) put_plane(w, sources[i], v2, i == 0);
  for (uint32_t i = 0; i < destinations.size(); ++i) put_plane(w, destinations[i], v2, i == 0);
  return w.ok();
}

VpeDirectConfig::VpeDirectConfig(DwordWriter& w) : w_(w) {
  header_ = w.position();
  w.put(vpe_header(vpe_op::kVpepCfg, 0));
  ok_ = w.ok();
}

bool VpeDirectConfig::packet(uint32_t reg_dword, bool increment, ArrayView<const uint32_t> data) {
  if (!ok_ || data.size() == 0 || data.size() > 0x1000 || reg_dword > 0x3FFFF) [[unlikely]] {
    ok_ = false;
    return false;
  }
  w_.put((increment ? 1u : 0u) | (reg_dword << 2) | (static_cast<uint32_t>(data.size() - 1) << 20));
  for (const uint32_t value : data) w_.put(value);
  ok_ = w_.ok() && (w_.position() - header_) * 4 <= kVpeDirectConfigMaxBytes;
  return ok_;
}

bool VpeDirectConfig::finish() {
  const uint64_t after = w_.position() - header_ - 1;
  if (!ok_ || after == 0 || after - 1 > 0xFFFF) [[unlikely]] return false;
  return w_.patch(header_, vpe_header(vpe_op::kVpepCfg, 0) | (static_cast<uint32_t>(after - 1) << 16));
}

bool vpe_indirect_config(DwordWriter& w, uint64_t array, uint32_t array_dwords, ArrayView<const VpeIndirectDestination> dests) {
  if (dests.size() == 0 || dests.size() > 16 || array_dwords == 0 || array_dwords > (1u << 19) || (array & 63) != 0) [[unlikely]] {
    return false;
  }
  for (const VpeIndirectDestination& d : dests) {
    if (d.index_reg > 0x3FFFFFFF || d.data_reg > 0x3FFFFFFF) [[unlikely]] return false;
  }
  w.put(vpe_header(vpe_op::kVpepCfg, 1) | (static_cast<uint32_t>(dests.size() - 1) << 28));
  w.put(array_dwords - 1);
  lo_hi(w, array);
  for (const VpeIndirectDestination& d : dests) {
    w.put(d.index_reg << 2);
    w.put(d.start_index);
    w.put(d.data_reg << 2);
  }
  return w.ok();
}

bool vpe_3dlut_config(DwordWriter& w, VpeLevel level, bool address_mode, bool pitch_mode, uint64_t address, uint32_t compression_mode,
                      uint8_t tmz, uint32_t size) {
  if ((level != VpeLevel::Vpe20 && level != VpeLevel::Vpe22) || compression_mode > 1 || tmz > 0xF || size == 0 ||
      (address & 63) != 0) [[unlikely]] {
    return false;
  }
  w.put(vpe_header(vpe_op::kVpepCfg, 2) | (address_mode ? 1u << 31 : 0u) | (pitch_mode ? 1u << 30 : 0u));
  w.put(static_cast<uint32_t>(address) | (compression_mode << 5) | tmz);
  w.put(static_cast<uint32_t>(address >> 32));
  w.put(size - 1);
  return w.ok();
}

void vpe_firmware_message(DwordWriter& w, uint16_t message) {
  w.put(vpe_header(vpe_op::kNop, 0) | (1u << 16));
  w.put(0xBEEF0000u | message);
}

bool vpe_set_predication(DwordWriter& w, bool polarity, uint64_t address, uint32_t governed_dwords) {
  if ((address & 7) != 0) [[unlikely]] return false;   // a 64-bit condition
  w.put(vpe_header(vpe_op::kCondExe, 1) | (polarity ? 1u << 31 : 0u));
  lo_hi(w, address);
  w.put(governed_dwords);
  return w.ok();
}

bool vpe_timestamp(DwordWriter& w, uint64_t address) {
  if ((address & 7) != 0) [[unlikely]] return false;
  w.put(vpe_header(vpe_op::kTimestamp, 2));
  return lo_hi(w, address);
}

bool vpe_query_resolve(DwordWriter& w, uint32_t dwords, uint64_t read_address, uint64_t write_address) {
  if (dwords == 0 || (read_address & 3) != 0 || (write_address & 3) != 0) [[unlikely]] return false;
  w.put(vpe_header(vpe_op::kQueryResolve, 0));
  w.put(dwords);
  lo_hi(w, read_address);
  return lo_hi(w, write_address);
}

}  // namespace hardware::amd_video
