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

#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwGc9Load.hpp"

namespace hardware::amd_fw {

const char* gc9_status_name(Gc9Status status) {
  switch (status) {
    case Gc9Status::Ok: return "ok";
    case Gc9Status::Timeout: return "timeout";
    case Gc9Status::BadFirmware: return "bad firmware";
    case Gc9Status::NoMemory: return "no memory";
    case Gc9Status::NoRegisters: return "no GC registers";
    case Gc9Status::HookFailed: return "power-gating set-up failed";
  }
  return "unknown";
}

namespace {

constexpr uint64_t kIcBaseAlignment = 4096;

// A little-endian dword of a payload whose size was checked to be whole dwords.
uint32_t dword_at(ConstByteView bytes, uint64_t index) {
  const uint64_t at = index * 4;
  return uint32_t{bytes[at]} | (uint32_t{bytes[at + 1]} << 8) | (uint32_t{bytes[at + 2]} << 16) | (uint32_t{bytes[at + 3]} << 24);
}

// The common header and its payload, which must be whole dwords.
[[nodiscard]] bool payload_of(ConstByteView file, CommonHeader* header, ConstByteView* payload) {
  if (parse_common(file, header, payload) != HeaderError::None) [[unlikely]] return false;
  return payload->size() % 4 == 0;
}

}  // namespace

AmdFwGc9Load::AmdFwGc9Load(IAmdFwDevice& device, driver::ITimeSource& time, IGc9RlcHooks& hooks, bool apu, uint64_t polls)
    : device_(device), time_(time), hooks_(hooks), apu_(apu), polls_(polls) {}

AmdFwGc9Load::~AmdFwGc9Load() {
  if (mec_image_.valid()) device_.release(mec_image_);
}

bool AmdFwGc9Load::reg(gc9::GcRegister r, uint64_t* offset) const {
  uint32_t base = 0;
  if (!device_.segment_base(Ip::Gc, 0, r.segment, &base)) [[unlikely]] return false;
  *offset = 4 * (uint64_t{base} + r.offset);
  return true;
}

Gc9Status AmdFwGc9Load::write(gc9::GcRegister r, uint32_t value) {
  uint64_t offset = 0;
  if (!reg(r, &offset)) [[unlikely]] return Gc9Status::NoRegisters;
  device_.registers().write32(offset, value);
  return Gc9Status::Ok;
}

Gc9Status AmdFwGc9Load::read(gc9::GcRegister r, uint32_t* value) {
  uint64_t offset = 0;
  if (!reg(r, &offset)) [[unlikely]] return Gc9Status::NoRegisters;
  *value = device_.registers().read32(offset);
  return Gc9Status::Ok;
}

Gc9Status AmdFwGc9Load::port_load(gc9::GcRegister addr, gc9::GcRegister data, uint32_t start, ConstByteView dwords, uint32_t version) {
  uint64_t addr_offset = 0, data_offset = 0;
  if (!reg(addr, &addr_offset) || !reg(data, &data_offset)) [[unlikely]] return Gc9Status::NoRegisters;
  driver::IRegisterSpace& regs = device_.registers();
  regs.write32(addr_offset, start);
  const uint64_t count = dwords.size() / 4;
  for (uint64_t i = 0; i < count; ++i) regs.write32(data_offset, dword_at(dwords, i));
  regs.write32(addr_offset, version);
  return Gc9Status::Ok;
}

// ------------------------------------------------------------------------------------------------------------------------------------------ RLC

Gc9Status AmdFwGc9Load::rlc_stop() {
  uint32_t cntl = 0;
  Gc9Status status = read(gc9::kRlcCntl, &cntl);
  if (status != Gc9Status::Ok) [[unlikely]] return status;
  status = write(gc9::kRlcCntl, cntl & ~gc9bits::kRlcEnableF32);
  if (status != Gc9Status::Ok) [[unlikely]] return status;
  hooks_.set_gui_idle_interrupt(false);
  return hooks_.wait_serdes_idle() ? Gc9Status::Ok : Gc9Status::Timeout;
}

Gc9Status AmdFwGc9Load::rlc_start() {
  uint32_t cntl = 0;
  Gc9Status status = read(gc9::kRlcCntl, &cntl);
  if (status != Gc9Status::Ok) [[unlikely]] return status;
  status = write(gc9::kRlcCntl, cntl | gc9bits::kRlcEnableF32);
  if (status != Gc9Status::Ok) [[unlikely]] return status;
  time_.delay_us(kSettleUs);
  if (!apu_) {
    hooks_.set_gui_idle_interrupt(true);
    time_.delay_us(kSettleUs);
  }
  return Gc9Status::Ok;
}

Gc9Status AmdFwGc9Load::rlc_reset() {
  uint32_t value = 0;
  Gc9Status status = read(gc9::kGrbmSoftReset, &value);
  if (status != Gc9Status::Ok) [[unlikely]] return status;
  status = write(gc9::kGrbmSoftReset, value | gc9bits::kSoftResetRlc);
  if (status != Gc9Status::Ok) [[unlikely]] return status;
  time_.delay_us(kSettleUs);
  status = write(gc9::kGrbmSoftReset, value & ~gc9bits::kSoftResetRlc);
  if (status != Gc9Status::Ok) [[unlikely]] return status;
  time_.delay_us(kSettleUs);
  return Gc9Status::Ok;
}

Gc9Status AmdFwGc9Load::rlc_load(ConstByteView rlc_file) {
  CommonHeader header;
  ConstByteView payload;
  if (!payload_of(rlc_file, &header, &payload)) [[unlikely]] return Gc9Status::BadFirmware;
  return port_load(gc9::kRlcGpmUcodeAddr, gc9::kRlcGpmUcodeData, gc9bits::kRlcUcodeStart, payload, header.ucode_version);
}

Gc9Status AmdFwGc9Load::rlc_resume(ConstByteView rlc_file, bool direct_load) {
  // Check the image before the RLC is touched, so a bad file leaves the running RLC alone.
  if (direct_load) {
    CommonHeader header;
    ConstByteView payload;
    if (!payload_of(rlc_file, &header, &payload)) [[unlikely]] return Gc9Status::BadFirmware;
  }
  Gc9Status status = rlc_stop();
  if (status != Gc9Status::Ok) [[unlikely]] return status;
  status = write(gc9::kRlcCgcgCglsCtrl, 0);
  if (status != Gc9Status::Ok) [[unlikely]] return status;
  if (!hooks_.init_power_gating()) [[unlikely]] return Gc9Status::HookFailed;
  if (direct_load) {
    status = rlc_load(rlc_file);
    if (status != Gc9Status::Ok) [[unlikely]] return status;
  }
  return rlc_start();
}

// ------------------------------------------------------------------------------------------------------------------------------------------ CP

Gc9Status AmdFwGc9Load::cp_gfx_halt(bool halt) {
  const Gc9Status status = write(gc9::kCpMeCntl, halt ? gc9bits::kMeHaltAll : 0);
  if (status != Gc9Status::Ok) [[unlikely]] return status;
  time_.delay_us(kSettleUs);
  return Gc9Status::Ok;
}

Gc9Status AmdFwGc9Load::cp_gfx_load(ConstByteView pfp_file, ConstByteView ce_file, ConstByteView me_file) {
  CommonHeader pfp, ce, me;
  ConstByteView pfp_payload, ce_payload, me_payload;
  // All three images are checked before the CP is halted.
  if (!payload_of(pfp_file, &pfp, &pfp_payload) || !payload_of(ce_file, &ce, &ce_payload) || !payload_of(me_file, &me, &me_payload))
      [[unlikely]] {
    return Gc9Status::BadFirmware;
  }
  Gc9Status status = cp_gfx_halt(true);
  if (status != Gc9Status::Ok) [[unlikely]] return status;
  status = port_load(gc9::kCpPfpUcodeAddr, gc9::kCpPfpUcodeData, 0, pfp_payload, pfp.ucode_version);
  if (status != Gc9Status::Ok) [[unlikely]] return status;
  status = port_load(gc9::kCpCeUcodeAddr, gc9::kCpCeUcodeData, 0, ce_payload, ce.ucode_version);
  if (status != Gc9Status::Ok) [[unlikely]] return status;
  return port_load(gc9::kCpMeRamWaddr, gc9::kCpMeRamData, 0, me_payload, me.ucode_version);
}

Gc9Status AmdFwGc9Load::cp_compute_halt(bool halt) {
  const Gc9Status status = write(gc9::kCpMecCntl, halt ? gc9bits::kMecHaltAll : 0);
  if (status != Gc9Status::Ok) [[unlikely]] return status;
  time_.delay_us(kSettleUs);
  return Gc9Status::Ok;
}

Gc9Status AmdFwGc9Load::cp_compute_load(ConstByteView mec_file) {
  GfxV1 mec;
  if (parse_gfx_v1(mec_file, &mec) != HeaderError::None || mec.payload.empty() || mec.payload.size() % 4 != 0) [[unlikely]] {
    return Gc9Status::BadFirmware;
  }
  uint64_t ic_lo = 0, ic_hi = 0, ic_cntl = 0, jt_addr = 0, jt_data = 0;
  if (!reg(gc9::kCpCpcIcBaseLo, &ic_lo) || !reg(gc9::kCpCpcIcBaseHi, &ic_hi) || !reg(gc9::kCpCpcIcBaseCntl, &ic_cntl) ||
      !reg(gc9::kCpMecMe1UcodeAddr, &jt_addr) || !reg(gc9::kCpMecMe1UcodeData, &jt_data)) [[unlikely]] {
    return Gc9Status::NoRegisters;
  }
  Gc9Status status = cp_compute_halt(true);
  if (status != Gc9Status::Ok) [[unlikely]] return status;

  // The instruction cache reads the image from GPU memory.
  if (mec_image_.valid()) device_.release(mec_image_);
  const uint64_t bytes = (mec.payload.size() + kIcBaseAlignment - 1) & ~(kIcBaseAlignment - 1);
  if (!device_.allocate(bytes, kIcBaseAlignment, Placement::VramOrGtt, &mec_image_)) [[unlikely]] return Gc9Status::NoMemory;
  ByteView target;
  if (!mec_image_.cpu.try_subview(0, mec.payload.size(), &target) || !target.copy_from(mec.payload)) [[unlikely]] {
    device_.release(mec_image_);
    return Gc9Status::NoMemory;
  }
  device_.hdp_flush();

  driver::IRegisterSpace& regs = device_.registers();
  regs.write32(ic_cntl, (regs.read32(ic_cntl) & ~(gc9bits::kIcBaseVmidMask | gc9bits::kIcBaseCachePolicy)));   // VMID 0, CACHE_POLICY 0
  regs.write32(ic_lo, static_cast<uint32_t>(mec_image_.gpu_address) & 0xFFFFF000u);
  regs.write32(ic_hi, static_cast<uint32_t>(mec_image_.gpu_address >> 32));
  // The ME1 jump table; MEC2 runs the same image and gets no load of its own.
  return port_load(gc9::kCpMecMe1UcodeAddr, gc9::kCpMecMe1UcodeData, mec.jt_offset, mec.jump_table, mec.header.ucode_version);
}

Gc9Status AmdFwGc9Load::unhalt() {
  const Gc9Status status = cp_gfx_halt(false);
  if (status != Gc9Status::Ok) [[unlikely]] return status;
  return cp_compute_halt(false);
}

// ------------------------------------------------------------------------------------------------------------------------------------------ safe mode

Gc9Status AmdFwGc9Load::enter_safe_mode(bool clock_gating) {
  if (in_safe_mode_ || !clock_gating) return Gc9Status::Ok;
  uint32_t cntl = 0;
  Gc9Status status = read(gc9::kRlcCntl, &cntl);
  if (status != Gc9Status::Ok) [[unlikely]] return status;
  if ((cntl & gc9bits::kRlcEnableF32) == 0) return Gc9Status::Ok;   // the RLC is not running: nothing to ask
  uint64_t offset = 0;
  if (!reg(gc9::kRlcSafeMode, &offset)) [[unlikely]] return Gc9Status::NoRegisters;
  driver::IRegisterSpace& regs = device_.registers();
  regs.write32(offset, gc9bits::kSafeModeCmd | (1u << gc9bits::kSafeModeMessageShift));
  const bool taken = regs.poll32(offset, gc9bits::kSafeModeCmd, 0, time_, polls_, 1);
  if (!taken) [[unlikely]] return Gc9Status::Timeout;
  in_safe_mode_ = true;
  return Gc9Status::Ok;
}

Gc9Status AmdFwGc9Load::exit_safe_mode() {
  if (!in_safe_mode_) return Gc9Status::Ok;
  const Gc9Status status = write(gc9::kRlcSafeMode, gc9bits::kSafeModeCmd);
  if (status != Gc9Status::Ok) [[unlikely]] return status;
  in_safe_mode_ = false;
  return Gc9Status::Ok;
}

}  // namespace hardware::amd_fw
