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

#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonUvd.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonRegisters.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::amd_radeon {

namespace {

namespace r = reg::r600d;
constexpr uint64_t kMs = 1000;

constexpr uint64_t page_align(uint64_t bytes) { return (bytes + uvd::kGpuPage - 1) & ~(uvd::kGpuPage - 1); }

bool is_power_of_two(uint64_t value) { return value != 0 && (value & (value - 1)) == 0; }

uint32_t log2_of(uint64_t power_of_two) { return static_cast<uint32_t>(__builtin_ctzll(power_of_two)); }

// One type-0 register write into the ring (the caller allocated the room).
void ring_write(AmdRadeonRing& ring, uint32_t reg, uint32_t value) {
  ring.write(uvd_packet::write_header(reg));
  ring.write(value);
}

}  // namespace

UvdVersion uvd_version(const AmdRadeonChip& chip) {
  if (!chip.has_uvd()) return UvdVersion::None;
  if (chip.before(Family::RV730)) return UvdVersion::V1_0;   // RV610 to RS880 and RV770 (R600 itself has none)
  if (chip.before(Family::Palm)) return UvdVersion::V2_2;    // RV730, RV710, RV740, Cedar to Hemlock
  if (chip.before(Family::Bonaire)) return UvdVersion::V3_1; // Palm, Sumo, Northern Islands, Aruba, Southern Islands
  return UvdVersion::V4_2;
}

const char* uvd_version_name(UvdVersion version) {
  switch (version) {
    case UvdVersion::None: return "none";
    case UvdVersion::V1_0: return "1.0";
    case UvdVersion::V2_2: return "2.2";
    case UvdVersion::V3_1: return "3.1";
    case UvdVersion::V4_2: return "4.2";
  }
  return "?";
}

const char* uvd_status_name(UvdStatus status) {
  switch (status) {
    case UvdStatus::Ok: return "ok";
    case UvdStatus::Unsupported: return "unsupported";
    case UvdStatus::BadBuffer: return "bad firmware buffer";
    case UvdStatus::BadFirmware: return "bad firmware";
    case UvdStatus::BadRing: return "bad ring";
    case UvdStatus::NotResponding: return "VCPU not responding";
    case UvdStatus::ClockFailed: return "clocks failed";
    case UvdStatus::RingTestFailed: return "ring test failed";
    case UvdStatus::NoRoom: return "no room";
    case UvdStatus::TimedOut: return "timed out";
    case UvdStatus::Failed: return "failed";
    case UvdStatus::Busy: return "streams active";
    case UvdStatus::SmuFailed: return "SMU failed";
  }
  return "?";
}

bool uvd_firmware_buffer_bytes(uint64_t firmware_bytes, uint32_t sessions, uint64_t* out) {
  if (sessions == 0 || sessions > uvd::kMaxSessions) [[unlikely]] return false;
  if (firmware_bytes > (1ull << 32)) [[unlikely]] return false;   // (no UVD image comes near this; keeps the sum from wrapping)
  *out = page_align(firmware_bytes + 8) + uvd::kStackBytes + uvd::kHeapBytes + uvd::kSessionBytes * sessions;
  return true;
}

bool uvd_chip_id(Family family, uint32_t* id) {
  switch (family) {
    case Family::RV710: *id = 0x01000005; return true;
    case Family::RV730: *id = 0x01000006; return true;
    case Family::RV740: *id = 0x01000007; return true;
    case Family::Cypress:
    case Family::Hemlock: *id = 0x01000008; return true;
    case Family::Juniper: *id = 0x01000009; return true;
    case Family::Redwood: *id = 0x0100000a; return true;
    case Family::Cedar: *id = 0x0100000b; return true;
    case Family::Sumo:
    case Family::Sumo2: *id = 0x0100000c; return true;
    case Family::Palm: *id = 0x0100000e; return true;
    case Family::Cayman: *id = 0x0100000f; return true;
    case Family::Barts: *id = 0x01000010; return true;
    case Family::Turks: *id = 0x01000011; return true;
    case Family::Caicos: *id = 0x01000012; return true;
    case Family::Tahiti: *id = 0x01000014; return true;
    case Family::Verde: *id = 0x01000015; return true;
    case Family::Pitcairn:
    case Family::Oland: *id = 0x01000016; return true;
    case Family::Aruba: *id = 0x01000017; return true;
    default: return false;
  }
}

bool uvd_cache_windows(UvdVersion version, uint64_t buffer_address, const UvdFirmware& firmware, UvdCacheWindows* out) {
  if (version == UvdVersion::None || firmware.image.empty() || buffer_address > uvd::kMaxAddress) [[unlikely]] return false;
  if (firmware.max_sessions == 0 || firmware.max_sessions > uvd::kMaxSessions || firmware.image.size() > (1ull << 32)) [[unlikely]] return false;
  const uint64_t image = firmware.image.size();
  uint64_t offset0 = buffer_address >> 3, size0 = page_align(image + 4) >> 3;
  UvdCacheWindows w;
  switch (version) {
    case UvdVersion::V1_0:
      offset0 = (buffer_address >> 3) + 16;
      size0 = page_align(image) >> 3;
      w.registers = reg::r600d::kUvdVcpuCacheOffset0;
      break;
    case UvdVersion::V2_2:
    case UvdVersion::V3_1: w.registers = reg::rv770d::kUvdVcpuCacheOffset0; break;   // radeon's choice on Southern Islands too (13.1)
    case UvdVersion::V4_2:
      if (firmware.new_format) offset0 = (buffer_address + kUvdCacheStart) >> 3;
      w.registers = reg::r600d::kUvdVcpuCacheOffset0;   // the cikd.h range (the same offsets)
      break;
    case UvdVersion::None: return false;
  }
  const uint64_t offset1 = offset0 + size0, size1 = uvd::kHeapBytes >> 3;
  const uint64_t offset2 = offset1 + size1, size2 = (uvd::kStackBytes + uvd::kSessionBytes * firmware.max_sessions) >> 3;
  // The registers are 32 bits: the VCPU takes the offset inside its 256 MiB segment from the low bits and the segment from
  // UVD_LMI_ADDR_EXT, so the low 32 bits of the 8-byte address are what the hardware is given.
  w.offset[0] = static_cast<uint32_t>(offset0), w.size[0] = static_cast<uint32_t>(size0);
  w.offset[1] = static_cast<uint32_t>(offset1), w.size[1] = static_cast<uint32_t>(size1);
  w.offset[2] = static_cast<uint32_t>(offset2), w.size[2] = static_cast<uint32_t>(size2);
  const uint32_t segment = static_cast<uint32_t>((buffer_address >> uvd::kSegmentShift) & 0xf);
  w.lmi_addr_ext = segment << 12 | segment;
  w.lmi_ext40 = static_cast<uint32_t>((buffer_address >> 32) & 0xff) | 0x9u << 16 | 1u << 31;
  *out = w;
  return true;
}

// --- Ring parts.

uint32_t AmdRadeonUvdRingHardware::read_rptr() { return access_.read(r::kUvdRbcRbRptr); }
void AmdRadeonUvdRingHardware::write_wptr(uint32_t wptr) { access_.write(r::kUvdRbcRbWptr, wptr); }

bool AmdRadeonUvdPackets::emit_semaphore(AmdRadeonRing& ring, RingIndex, uint64_t address, bool wait) {
  if (!semaphores() || ring.remaining() < uvd_packet::kSemaphoreWords) [[unlikely]] return false;
  uint32_t command = wait ? 1u : 0u;
  if (version_ >= UvdVersion::V3_1) command |= 0x80;
  ring_write(ring, r::kUvdSemaAddrLow, static_cast<uint32_t>((address >> 3) & 0xfffff));
  ring_write(ring, r::kUvdSemaAddrHigh, static_cast<uint32_t>((address >> 23) & 0xfffff));
  ring_write(ring, r::kUvdSemaCmd, command);
  return true;
}

void AmdRadeonUvdPackets::emit_vm_flush(AmdRadeonRing&, RingIndex, uint32_t, uint64_t) {
  __atomic_add_fetch(&refused_vm_flushes_, 1, __ATOMIC_RELAXED);
}

void AmdRadeonUvdPackets::emit_ib(AmdRadeonRing& ring, RingIndex, const IbCall& call) {
  ring_write(ring, r::kUvdRbcIbBase, static_cast<uint32_t>(call.address));
  ring_write(ring, r::kUvdRbcIbSize, call.words);
}

void AmdRadeonUvdPackets::emit_fence(AmdRadeonRing& ring, RingIndex, uint64_t seq) {
  const uint32_t sequence = static_cast<uint32_t>(seq);
  if (version_ == UvdVersion::V1_0) {
    ring_write(ring, r::kUvdGpcomVcpuData0, static_cast<uint32_t>(fence_address_));
    ring_write(ring, r::kUvdGpcomVcpuData1, sequence);
  } else {
    ring_write(ring, r::kUvdContextId, sequence);
    ring_write(ring, r::kUvdGpcomVcpuData0, static_cast<uint32_t>(fence_address_));
    ring_write(ring, r::kUvdGpcomVcpuData1, static_cast<uint32_t>((fence_address_ >> 32) & 0xff));
  }
  ring_write(ring, r::kUvdGpcomVcpuCmd, 0);
  ring_write(ring, r::kUvdGpcomVcpuData0, 0);
  ring_write(ring, r::kUvdGpcomVcpuData1, 0);
  ring_write(ring, r::kUvdGpcomVcpuCmd, 2);   // trap: the UVD interrupt
}

uint32_t AmdRadeonUvdScratch::read_scratch() { return access_.read(r::kUvdContextId); }
void AmdRadeonUvdScratch::write_scratch(uint32_t value) { access_.write(r::kUvdContextId, value); }
void AmdRadeonUvdScratch::emit_scratch_write(AmdRadeonRing& ring, uint32_t value) { ring_write(ring, r::kUvdContextId, value); }

// --- The block.

AmdRadeonUvd::AmdRadeonUvd(AmdRadeonRegisterAccess& access, const UvdFirmware& firmware)
    : access_(access), firmware_(firmware), version_(uvd_version(access.chip())) {}

uint64_t AmdRadeonUvd::buffer_bytes() const {
  uint64_t bytes = 0;
  if (!uvd_firmware_buffer_bytes(firmware_.image.size(), firmware_.max_sessions, &bytes)) [[unlikely]] return 0;
  return bytes;
}

UvdStatus AmdRadeonUvd::set_buffer(ByteView cpu, uint64_t gpu_address) {
  if (version_ == UvdVersion::None) [[unlikely]] return UvdStatus::Unsupported;
  const uint64_t needed = buffer_bytes();
  if (needed == 0 || firmware_.image.empty()) [[unlikely]] return UvdStatus::BadFirmware;
  if (cpu.size() < needed || (gpu_address & (uvd::kGpuPage - 1)) != 0 || gpu_address > uvd::kMaxAddress ||
      cpu.size() > uvd::kMaxAddress - gpu_address) [[unlikely]] {
    return UvdStatus::BadBuffer;
  }
  // The whole buffer in one 256 MiB segment: the message page at its end is addressed with the firmware's segment bits.
  if ((gpu_address >> uvd::kSegmentShift) != ((gpu_address + cpu.size() - 1) >> uvd::kSegmentShift)) [[unlikely]] return UvdStatus::BadBuffer;
  buffer_ = cpu;
  buffer_address_ = gpu_address;
  return UvdStatus::Ok;
}

uint32_t AmdRadeonUvd::cache_register_base() const {
  return version_ == UvdVersion::V2_2 || version_ == UvdVersion::V3_1 ? reg::rv770d::kUvdVcpuCacheOffset0 : r::kUvdVcpuCacheOffset0;
}

UvdStatus AmdRadeonUvd::resume() {
  if (version_ == UvdVersion::None) [[unlikely]] return UvdStatus::Unsupported;
  if (buffer_.empty()) [[unlikely]] return UvdStatus::BadBuffer;
  UvdCacheWindows w;
  if (!uvd_cache_windows(version_, buffer_address_, firmware_, &w)) [[unlikely]] return UvdStatus::BadFirmware;
  uint32_t chip_id = 0;
  const bool needs_chip_id = version_ == UvdVersion::V2_2 || version_ == UvdVersion::V3_1;
  if (needs_chip_id && !uvd_chip_id(access_.chip().family(), &chip_id)) [[unlikely]] return UvdStatus::Unsupported;
  const uint64_t image = firmware_.image.size();
  if (!buffer_.first(image).copy_from(firmware_.image)) [[unlikely]] return UvdStatus::BadBuffer;
  buffer_.subview(image).fill(0);

  const uint32_t base = w.registers;
  for (uint32_t i = 0; i < 3; ++i) {
    access_.write(base + 8 * i, w.offset[i]);
    access_.write(base + 8 * i + 4, w.size[i]);
  }
  access_.write(r::kUvdLmiAddrExt, w.lmi_addr_ext);
  access_.write(r::kUvdLmiExt40Addr, w.lmi_ext40);
  switch (version_) {
    case UvdVersion::V1_0: {
      ByteReader in(buffer_);
      access_.write(r::kUvdFwStart, in.le32());
      break;
    }
    case UvdVersion::V2_2:
    case UvdVersion::V3_1: access_.write(reg::rv770d::kUvdVcpuChipId, chip_id); break;
    case UvdVersion::V4_2:
      if (firmware_.new_format) access_.write(uvd::kGpScratch4, firmware_.max_sessions);
      break;
    case UvdVersion::None: break;
  }
  return UvdStatus::Ok;
}

bool AmdRadeonUvd::wait_vcpu() {
  driver::ITimeSource& time = access_.time();
  for (uint32_t attempt = 0; attempt < uvd::kStartAttempts; ++attempt) {
    for (uint32_t poll = 0; poll < uvd::kStatusPolls; ++poll) {
      if ((access_.read(r::kUvdStatus) & uvd::kStatusVcpuRunning) != 0) return true;
      time.delay_us(uvd::kStatusPollUs);
    }
    // Not up: pulse the VCPU reset and try again.
    (void)access_.update(r::kUvdSoftReset, uvd::kResetVcpu, uvd::kResetVcpu);
    time.delay_us(10 * kMs);
    (void)access_.update(r::kUvdSoftReset, uvd::kResetVcpu, 0);
    time.delay_us(10 * kMs);
  }
  return false;
}

UvdStatus AmdRadeonUvd::start(uint64_t ring_address, uint32_t ring_bytes, uint32_t* wptr) {
  if (version_ == UvdVersion::None) [[unlikely]] return UvdStatus::Unsupported;
  if (!is_power_of_two(ring_bytes) || ring_bytes < 64 || (ring_address & 3) != 0 || ring_address > uvd::kMaxAddress ||
      ring_bytes > uvd::kMaxAddress - ring_address) [[unlikely]] {
    return UvdStatus::BadRing;
  }
  AmdRadeonRegisterAccess& a = access_;
  driver::ITimeSource& time = a.time();
  // 1: ungate, master interrupt off, stall the memory interface and the ring arbiter.
  a.write(r::kUvdCgcGate, 0);
  (void)a.update(r::kUvdMastintEn, uvd::kMastintMaster, 0);
  (void)a.update(r::kUvdLmiCtrl2, uvd::kLmiCtrl2Stall, uvd::kLmiCtrl2Stall);
  (void)a.update(r::kUvdRbArbCtrl, uvd::kRbArbStall, uvd::kRbArbStall);
  time.delay_us(1 * kMs);
  // 2, 3: every block of UVD in reset, then UVD out of the system reset.
  a.write(r::kUvdSoftReset, uvd::kResetAll);
  time.delay_us(5 * kMs);
  (void)a.update(uvd::kSrbmSoftReset, uvd::kSrbmSoftResetUvd, 0);
  time.delay_us(5 * kMs);
  // 4 to 6: memory interface, byte swapping, motion-compensation muxes.
  a.write(r::kUvdLmiCtrl, uvd::kLmiCtrlValue);
#if __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
  a.write(r::kUvdLmiSwapCntl, 0xa);
#else
  a.write(r::kUvdLmiSwapCntl, 0);
#endif
  a.write(r::kUvdMpSwapCntl, 0);
  a.write(r::kUvdMpcSetMuxa0, uvd::kMuxA0);
  a.write(r::kUvdMpcSetMuxa1, 0);
  a.write(r::kUvdMpcSetMuxb0, uvd::kMuxB0);
  a.write(r::kUvdMpcSetMuxb1, 0);
  a.write(r::kUvdMpcSetAlu, 0);
  a.write(r::kUvdMpcSetMux, uvd::kMux);
  // 7, 8: everything but the VCPU out of reset, VCPU clock on, end the stall, VCPU out of reset.
  a.write(r::kUvdSoftReset, uvd::kResetVcpu);
  time.delay_us(5 * kMs);
  a.write(r::kUvdVcpuCntl, uvd::kVcpuClockEnable);
  (void)a.update(r::kUvdLmiCtrl2, uvd::kLmiCtrl2Stall, 0);
  (void)a.update(r::kUvdRbArbCtrl, uvd::kRbArbStall, 0);
  a.write(r::kUvdSoftReset, 0);
  time.delay_us(10 * kMs);
  // 9.
  if (!wait_vcpu()) [[unlikely]] {
    stop();
    return UvdStatus::NotResponding;
  }
  // 10: interrupts.
  (void)a.update(r::kUvdMastintEn, uvd::kMastintMaster | uvd::kMastintVcpu, uvd::kMastintMaster | uvd::kMastintVcpu);
  // 11: the ring, held while it is set up, then released.
  a.write(r::kUvdRbcRbCntl, uvd::kRbHeld);
  a.write(r::kUvdRbcRbWptrCntl, 0);
  a.write(r::kUvdLmiExt40Addr, static_cast<uint32_t>((ring_address >> 32) & 0xff) | 0x7u << 16 | 1u << 31);
  a.write(r::kUvdRbcRbRptr, 0);
  const uint32_t pointer = a.read(r::kUvdRbcRbRptr);
  a.write(r::kUvdRbcRbWptr, pointer);
  a.write(r::kUvdRbcRbBase, static_cast<uint32_t>(ring_address));
  (void)a.update(r::kUvdRbcRbCntl, uvd::kRbCntlMask, 1u << 8 | log2_of(ring_bytes));
  *wptr = pointer;
  return UvdStatus::Ok;
}

void AmdRadeonUvd::stop() {
  if (version_ == UvdVersion::None) [[unlikely]] return;
  AmdRadeonRegisterAccess& a = access_;
  a.write(r::kUvdRbcRbCntl, uvd::kRbHeld);
  (void)a.update(r::kUvdLmiCtrl2, uvd::kLmiCtrl2Stall, uvd::kLmiCtrl2Stall);
  (void)a.update(r::kUvdRbArbCtrl, uvd::kRbArbStall, uvd::kRbArbStall);
  a.time().delay_us(1 * kMs);
  a.write(r::kUvdSoftReset, uvd::kResetVcpu);
  a.time().delay_us(5 * kMs);
  a.write(r::kUvdVcpuCntl, 0);
  (void)a.update(r::kUvdLmiCtrl2, uvd::kLmiCtrl2Stall, 0);
  (void)a.update(r::kUvdRbArbCtrl, uvd::kRbArbStall, 0);
}

void AmdRadeonUvd::apply_chip_fixes() {
  const AmdRadeonChip& chip = access_.chip();
  const bool granularity = chip.is(Family::RV610) || chip.is(Family::RV630) || chip.is(Family::RV620);
  if (granularity) {
    access_.write(uvd::kMcConfig, 0);
    access_.write(uvd::kMcConfig, 0x10);
    access_.write(uvd::kRsDqRdRetConf, 0x3f);
    access_.write(uvd::kMcConfig, 0x1f);
  }
  if (granularity || chip.is(Family::RV670) || chip.is(Family::RV635)) {
    (void)access_.update(r::kUvdVcpuCntl, uvd::kVcpuWriteCleanFix, uvd::kVcpuWriteCleanFix);
  }
}

bool AmdRadeonUvd::mirror_tiling(uint32_t tiling_config, uint32_t db_tiling_config, uint32_t dbw_tiling_config) {
  if (access_.chip().before(Family::RV770) || version_ == UvdVersion::None) [[unlikely]] return false;
  access_.write(reg::rv770d::kUvdUdecTilingConfig, tiling_config);
  access_.write(reg::rv770d::kUvdUdecDbTilingConfig, db_tiling_config);
  access_.write(reg::rv770d::kUvdUdecDbwTilingConfig, dbw_tiling_config);
  return true;
}

UvdStatus AmdRadeonUvd::emit_init(AmdRadeonRing& ring) {
  if (ring.try_allocate(uvd_packet::kInitWords) != RingStatus::Ok) [[unlikely]] return UvdStatus::NoRoom;
  ring_write(ring, r::kUvdSemaWaitFaultTimeoutCntl, 0xfffff);
  ring_write(ring, r::kUvdSemaWaitIncompleteTimeoutCntl, 0xfffff);
  ring_write(ring, r::kUvdSemaSignalIncompleteTimeoutCntl, 0xfffff);
  ring_write(ring, r::kUvdSemaTimeoutStatus, 0x8);
  ring_write(ring, r::kUvdSemaCntl, 3);
  ring.commit(false);
  return UvdStatus::Ok;
}

UvdStatus AmdRadeonUvd::bring_up(AmdRadeonRing& ring, uint64_t ring_address, IAmdRadeonUvdClocks& clocks) {
  if (version_ == UvdVersion::None) [[unlikely]] return UvdStatus::Unsupported;
  if (!ring.ready()) [[unlikely]] return UvdStatus::BadRing;
  UvdStatus status = resume();
  if (status != UvdStatus::Ok) [[unlikely]] return status;
  const bool early = access_.chip().before(Family::RV740);
  const uint32_t vclk = early ? uvd::kInitClockBeforeRv740 : uvd::kDecodeVclk;
  const uint32_t dclk = early ? uvd::kInitClockBeforeRv740 : uvd::kDecodeDclk;
  if (!clocks.set_uvd_clocks(vclk, dclk)) [[unlikely]] {
    (void)clocks.set_uvd_clocks(0, 0);
    return UvdStatus::ClockFailed;
  }
  uint32_t wptr = 0;
  status = start(ring_address, ring.size_words() * 4, &wptr);
  if (status == UvdStatus::Ok && !ring.restart_at(wptr)) [[unlikely]] {
    stop();
    status = UvdStatus::BadRing;
  }
  if (status == UvdStatus::Ok) {
    AmdRadeonUvdScratch scratch(access_);
    const RingTestStatus test = run_ring_test(ring, scratch, access_.time());
    if (test != RingTestStatus::Passed) [[unlikely]] status = test == RingTestStatus::NoRoom ? UvdStatus::NoRoom : UvdStatus::RingTestFailed;
    if (status == UvdStatus::Ok) status = emit_init(ring);
    if (status != UvdStatus::Ok) [[unlikely]] stop();
  }
  // The clocks go off again whatever happened; the first decode raises them.
  if (!clocks.set_uvd_clocks(0, 0) && status == UvdStatus::Ok) [[unlikely]] {
    stop();
    status = UvdStatus::ClockFailed;
  }
  if (status == UvdStatus::Ok) apply_chip_fixes();
  return status;
}

bool AmdRadeonUvd::write_message(uint32_t type, uint32_t handle) {
  if (buffer_.size() < uvd::kGpuPage || (type != uvd::kMessageCreate && type != uvd::kMessageDestroy)) [[unlikely]] return false;
  ByteView page = buffer_.last(uvd::kGpuPage);
  page.fill(0);
  ByteWriter out(page);
  out.le32(uvd::kMessageBytes);
  out.le32(type);
  out.le32(handle);
  if (type == uvd::kMessageCreate) {
    out.zeros(4 * 4);       // words 3 to 6
    out.le32(0x780);        // word 7: 1920
    out.le32(0x440);        // word 8: 1088
    out.zeros(4);           // word 9
    out.le32(0x01b37000);   // word 10
  }
  return out.ok();
}

uint32_t AmdRadeonUvd::write_message_ib(ArrayView<uint32_t> ib, uint64_t message_address) {
  if (ib.size() < uvd::kMessageIbWords) [[unlikely]] return 0;
  ib[0] = uvd_packet::write_header(r::kUvdGpcomVcpuData0);
  ib[1] = static_cast<uint32_t>(message_address);
  ib[2] = uvd_packet::write_header(r::kUvdGpcomVcpuData1);
  ib[3] = static_cast<uint32_t>(message_address >> 32);
  ib[4] = uvd_packet::write_header(r::kUvdGpcomVcpuCmd);
  ib[5] = 0;
  for (uint32_t i = 6; i < uvd::kMessageIbWords; i += 2) {
    ib[i] = uvd_packet::write_header(r::kUvdNoOp);
    ib[i + 1] = 0;
  }
  return uvd::kMessageIbWords;
}

UvdStatus AmdRadeonUvd::send_message(AmdRadeonScheduler& scheduler, AmdRadeonIbPool& pool, uint32_t type, uint32_t handle) {
  if (version_ == UvdVersion::None) [[unlikely]] return UvdStatus::Unsupported;
  kernel::ScopedMutex guard(message_lock_);   // the page stays ours until the VCPU has read it
  if (!write_message(type, handle)) [[unlikely]] return UvdStatus::BadBuffer;
  PoolAllocation piece;
  const PoolStatus allocated = pool.allocate(uvd::kMessageIbWords * 4, ib_pool::kAlignment, &piece);
  if (allocated != PoolStatus::Ok) [[unlikely]] return allocated == PoolStatus::Full ? UvdStatus::NoRoom : UvdStatus::Failed;
  const uint32_t words = write_message_ib(piece.words, message_address());
  if (words == 0) [[unlikely]] {
    pool.release(piece, RingFence{});
    return UvdStatus::Failed;
  }
  IbSubmission submission;
  submission.ring = RingIndex::Uvd;
  submission.address = piece.gpu_address;
  submission.words = words;
  AmdRadeonSync sync;
  RingFence fence;
  const ScheduleStatus scheduled = scheduler.schedule(submission, sync, &fence);
  if (scheduled != ScheduleStatus::Ok) [[unlikely]] {
    pool.release(piece, RingFence{});
    return scheduled == ScheduleStatus::NoRoom ? UvdStatus::NoRoom : UvdStatus::Failed;
  }
  const ScheduleStatus waited = scheduler.wait(fence, uvd::kMessageTimeoutUs);
  pool.release(piece, fence);
  if (waited == ScheduleStatus::TimedOut) [[unlikely]] return UvdStatus::TimedOut;
  if (waited != ScheduleStatus::Ok) [[unlikely]] return UvdStatus::Failed;
  return UvdStatus::Ok;
}

UvdStatus AmdRadeonUvd::ib_test(AmdRadeonScheduler& scheduler, AmdRadeonIbPool& pool, IAmdRadeonUvdClocks& clocks) {
  if (version_ == UvdVersion::None) [[unlikely]] return UvdStatus::Unsupported;
  if (!clocks.set_uvd_clocks(uvd::kDecodeVclk, uvd::kDecodeDclk)) [[unlikely]] {
    (void)clocks.set_uvd_clocks(0, 0);
    return UvdStatus::ClockFailed;
  }
  UvdStatus status = send_message(scheduler, pool, uvd::kMessageCreate, 1);
  if (status == UvdStatus::Ok) status = send_message(scheduler, pool, uvd::kMessageDestroy, 1);
  if (!clocks.set_uvd_clocks(0, 0) && status == UvdStatus::Ok) [[unlikely]] status = UvdStatus::ClockFailed;
  return status;
}

// --- UPLL.

bool upll_parameters(const AmdRadeonChip& chip, uint32_t spll_reference, UpllParameters* out) {
  UpllParameters p;
  if (chip.before(Family::RV610) || chip.at_least(Family::Bonaire)) [[unlikely]] return false;
  if (chip.before(Family::RV770)) {   // R6xx with RS780/RS880
    p.vco_min = 50000, p.vco_max = 160000;
    p.reference_divider = spll_reference == 10000 ? 34 : 4;
    p.fb_factor = p.reference_divider + 1;
    p.fb_mask = 0xfff;
    p.pd_min = 2, p.pd_max = 30;
  } else if (chip.before(Family::Cedar)) {   // RV770, RV730, RV710, RV740
    p.vco_min = 50000, p.vco_max = 160000;
    p.fb_factor = 43663, p.fb_mask = 0x03fffffe;
    p.pd_min = 1, p.pd_max = 30;
    p.fb_bit0 = true;
  } else {   // Evergreen, Northern Islands, Southern Islands
    p.vco_min = 125000, p.vco_max = 250000;
    p.fb_factor = 16384, p.fb_mask = 0x03ffffff;
    p.pd_min = 0, p.pd_max = 128, p.pd_even = 5;
  }
  *out = p;
  return true;
}

namespace {
uint32_t upll_post_divider(uint32_t vco, uint32_t target, const UpllParameters& p) {
  uint32_t divider = vco / target;
  divider = divider < p.pd_min ? p.pd_min : divider;
  divider = divider == 0 ? 1 : divider;   // (cannot happen: vco >= target; keeps the division below defined)
  divider += vco / divider > target;
  divider += divider > p.pd_even && (divider & 1) != 0;
  return divider;
}
}  // namespace

bool upll_dividers(uint32_t vclk, uint32_t dclk, uint32_t reference, const UpllParameters& p, UpllDividers* out) {
  if (vclk == 0 || dclk == 0 || reference == 0 || p.fb_factor == 0) [[unlikely]] return false;
  uint32_t vco = p.vco_min;
  vco = vco < vclk ? vclk : vco;
  vco = vco < dclk ? dclk : vco;
  uint64_t best = ~uint64_t{0};
  UpllDividers found;
  for (; vco <= p.vco_max; vco += 100) {
    uint64_t feedback = uint64_t{vco} * p.fb_factor / reference;
    if (feedback > p.fb_mask) break;   // larger VCOs only make it larger
    feedback &= p.fb_mask;
    const uint32_t vclk_div = upll_post_divider(vco, vclk, p);
    if (vclk_div > p.pd_max) break;
    const uint32_t dclk_div = upll_post_divider(vco, dclk, p);
    if (dclk_div > p.pd_max) break;
    const uint64_t score = uint64_t{vclk - vco / vclk_div} + (dclk - vco / dclk_div);
    if (score < best) {
      best = score;
      found.feedback = static_cast<uint32_t>(feedback);
      found.vclk_divider = vclk_div;
      found.dclk_divider = dclk_div;
      if (score == 0) break;
    }
  }
  if (best == ~uint64_t{0}) [[unlikely]] return false;
  if (p.fb_bit0) found.feedback |= 1;
  *out = found;
  return true;
}

bool upll_func_cntl_register(const AmdRadeonChip& chip, uint32_t* reg) {
  if (chip.at_least(Family::RV610) && chip.before(Family::RV770)) {
    *reg = reg::r600d::kCgUpllFuncCntl;
    return true;
  }
  if (chip.at_least(Family::RV770) && chip.before(Family::Aruba)) {
    *reg = reg::rv770d::kCgUpllFuncCntl;
    return true;
  }
  return false;
}

bool upll_control_request(AmdRadeonRegisterAccess& access, uint32_t func_cntl) {
  driver::ITimeSource& time = access.time();
  (void)access.update(func_cntl, uvd::kUpllCtlReq, 0);
  time.delay_us(10 * kMs);
  (void)access.update(func_cntl, uvd::kUpllCtlReq, uvd::kUpllCtlReq);
  constexpr uint32_t kBoth = uvd::kUpllCtlAck | uvd::kUpllCtlAck2;
  bool acknowledged = false;
  for (uint32_t i = 0; i < uvd::kUpllPolls; ++i) {
    if ((access.read(func_cntl) & kBoth) == kBoth) {
      acknowledged = true;
      break;
    }
    time.delay_us(uvd::kUpllPollUs);
  }
  (void)access.update(func_cntl, uvd::kUpllCtlReq, 0);
  return acknowledged;
}

// --- Clock gating.

void uvd_set_dcm(AmdRadeonRegisterAccess& access, bool software_control) {
  uint32_t ctrl = access.read(uvd::kCgcCtrl);
  ctrl &= ~(uvd::kCgcClkOdMask | uvd::kCgcDtMask);
  ctrl |= uvd::kCgcDcm | 1u << 2 | 4u << 6;   // DCM, CG_DT = 1, CLK_OD = 4
  uint32_t ctrl2 = 0;
  if (software_control) {
    ctrl &= ~uvd::kCgcHardwareBits;
    ctrl2 = uvd::kCtrl2DynOrEn | uvd::kCtrl2DynRrEn | uvd::kCtrl2GDivId7;
  } else {
    ctrl |= uvd::kCgcHardwareBits;
  }
  access.write(uvd::kCgcCtrl, ctrl);
  access.indexed_write(IndexSpace::UvdContext, uvd::kCtxCgcCtrl2, ctrl2);
}

UvdStatus uvd_clock_gating(AmdRadeonRegisterAccess& access, bool enable) {
  const AmdRadeonChip& chip = access.chip();
  if (!chip.has_uvd()) [[unlikely]] return UvdStatus::Unsupported;
  if (chip.at_least(Family::Cedar) && chip.before(Family::Tahiti)) {   // Evergreen, Northern Islands, Aruba: no gating
    access.write(r::kUvdCgcGate, 0);
    return UvdStatus::Ok;
  }
  if (chip.at_least(Family::Tahiti) && chip.before(Family::Bonaire)) {   // Tahiti, Pitcairn, Verde, Oland
    if (enable) {
      (void)access.indexed_update(IndexSpace::UvdContext, uvd::kCtxCgcMemCtrl, 0x3fff, 0x3fff);
      (void)access.update(uvd::kCgcCtrl, uvd::kCgcDcm, uvd::kCgcDcm);
      access.indexed_write(IndexSpace::Smc, uvd::kSmcCgCgttLocal0, 0);
      access.indexed_write(IndexSpace::Smc, uvd::kSmcCgCgttLocal1, 0);
    } else {
      (void)access.indexed_update(IndexSpace::UvdContext, uvd::kCtxCgcMemCtrl, 0x3fff, 0);
      (void)access.update(uvd::kCgcCtrl, uvd::kCgcDcm, 0);
      access.indexed_write(IndexSpace::Smc, uvd::kSmcCgCgttLocal0, 0xffffffffu);
      access.indexed_write(IndexSpace::Smc, uvd::kSmcCgCgttLocal1, 0xffffffffu);
    }
    return UvdStatus::Ok;
  }
  if (chip.at_least(Family::Bonaire)) {
    if (enable) {
      access.indexed_write(IndexSpace::UvdContext, uvd::kCtxCgcMemCtrl, 0xfff);
      (void)access.update(uvd::kCgcCtrl, uvd::kCgcDcm, uvd::kCgcDcm);
    } else {
      (void)access.indexed_update(IndexSpace::UvdContext, uvd::kCtxCgcMemCtrl, 0xfff, 0);
      (void)access.update(uvd::kCgcCtrl, uvd::kCgcDcm, 0);
    }
    return UvdStatus::Ok;
  }
  return UvdStatus::Unsupported;   // R6xx and RV7xx: the start sequence's UVD_CGC_GATE = 0 is all they have
}

}  // namespace hardware::amd_radeon
