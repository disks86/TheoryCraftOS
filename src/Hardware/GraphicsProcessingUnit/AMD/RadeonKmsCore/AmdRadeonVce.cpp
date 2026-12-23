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

#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonVce.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonRegisters.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::amd_radeon {

namespace {

namespace s = reg::sid;
namespace c = reg::cikd;
constexpr uint64_t kMs = 1000;
constexpr uint64_t kPage = 4096;
constexpr uint64_t kMaxAddress = (1ull << 40) - 1;
constexpr uint32_t kCmdNoOp = 0, kCmdEnd = 1, kCmdIb = 2, kCmdFence = 3, kCmdTrap = 4, kCmdSemaphore = 6;
static_assert(kCmdNoOp == s::kVceCmdNoOp && kCmdEnd == s::kVceCmdEnd && kCmdIb == s::kVceCmdIb && kCmdFence == s::kVceCmdFence &&
              kCmdTrap == s::kVceCmdTrap && kCmdSemaphore == s::kVceCmdSemaphore);

constexpr uint64_t page_align(uint64_t bytes) { return (bytes + kPage - 1) & ~(kPage - 1); }

// The memory-interface and clock-gating registers that moved between 1.0 and 2.0.
struct VceRegisters {
  uint32_t uenc_clock_gating, uenc_reg_clock_gating, lmi_ctrl2, lmi_ctrl, lmi_vm_ctrl, lmi_swap_cntl, lmi_swap_cntl1, lmi_cache_ctrl;
};
constexpr VceRegisters kV10 = {s::kVceUencClockGating, s::kVceUencRegClockGating, s::kVceLmiCtrl2, s::kVceLmiCtrl,
                               s::kVceLmiVmCtrl, s::kVceLmiSwapCntl, s::kVceLmiSwapCntl1, s::kVceLmiCacheCtrl};
constexpr VceRegisters kV20 = {c::kVceUencClockGating, c::kVceUencRegClockGating, c::kVceLmiCtrl2, c::kVceLmiCtrl,
                               c::kVceLmiVmCtrl, c::kVceLmiSwapCntl, c::kVceLmiSwapCntl1, c::kVceLmiCacheCtrl};

}  // namespace

VceVersion vce_version(const AmdRadeonChip& chip) {
  if (!chip.has_vce()) return VceVersion::None;
  return chip.at_least(Family::Bonaire) ? VceVersion::V2_0 : VceVersion::V1_0;
}

const char* vce_status_name(VceEngineStatus status) {
  switch (status) {
    case VceEngineStatus::Ok: return "ok";
    case VceEngineStatus::Unsupported: return "unsupported";
    case VceEngineStatus::BadBuffer: return "bad buffer";
    case VceEngineStatus::BadFirmware: return "bad firmware";
    case VceEngineStatus::NoSignature: return "no signature for this chip";
    case VceEngineStatus::SignatureTimedOut: return "signature check timed out";
    case VceEngineStatus::SignatureRejected: return "signature rejected";
    case VceEngineStatus::BadRing: return "bad ring";
    case VceEngineStatus::NotResponding: return "firmware not responding";
    case VceEngineStatus::RingTestFailed: return "ring test failed";
    case VceEngineStatus::NoRoom: return "no room";
    case VceEngineStatus::TimedOut: return "timed out";
    case VceEngineStatus::Failed: return "failed";
  }
  return "?";
}

bool vce_signature_chip_id(Family family, uint32_t* id) {
  switch (family) {
    case Family::Tahiti: *id = 0x01000014; return true;
    case Family::Verde: *id = 0x01000015; return true;
    case Family::Pitcairn: *id = 0x01000016; return true;
    case Family::Aruba: *id = 0x01000017; return true;
    default: return false;
  }
}

uint64_t vce_data_bytes(VceVersion version) {
  switch (version) {
    case VceVersion::V1_0: return vce::kData10Bytes;
    case VceVersion::V2_0: return vce::kData20Bytes;
    case VceVersion::None: return 0;
  }
  return 0;
}

uint64_t vce_buffer_bytes(VceVersion version) {
  if (version == VceVersion::None) return 0;
  const uint64_t windows = vce::kFirmwareBytes + vce::kStackBytes + vce_data_bytes(version);
  return page_align(version == VceVersion::V1_0 ? vce::kFirmwareOffset10 + windows : windows);
}

VceEngineStatus vce1_place_firmware(Family family, ConstByteView file, ByteView buffer, uint32_t* key_select) {
  uint32_t chip_id = 0;
  if (!vce_signature_chip_id(family, &chip_id)) [[unlikely]] return VceEngineStatus::Unsupported;
  if (file.size() < vce::kSignatureBlockBytes) [[unlikely]] return VceEngineStatus::BadFirmware;
  ByteReader in(file);
  (void)in.le32();   // offset: not used
  const uint32_t length = in.le32();
  const uint32_t count = in.le32();
  if (count > vce::kMaxSignatures) [[unlikely]] return VceEngineStatus::BadFirmware;
  uint32_t nonce[4] = {}, signature[4] = {};
  bool found = false;
  for (uint32_t i = 0; i < count && !found; ++i) {
    const uint32_t entry_chip = in.le32();
    const uint32_t key = in.le32();
    uint32_t entry_nonce[4], entry_signature[4];
    for (uint32_t& word : entry_nonce) word = in.le32();
    for (uint32_t& word : entry_signature) word = in.le32();
    if (entry_chip != chip_id) continue;
    for (uint32_t w = 0; w < 4; ++w) nonce[w] = entry_nonce[w], signature[w] = entry_signature[w];
    *key_select = key;
    found = true;
  }
  if (!in.ok()) [[unlikely]] return VceEngineStatus::BadFirmware;
  if (!found) [[unlikely]] return VceEngineStatus::NoSignature;
  const ConstByteView code = file.subview(vce::kSignatureBlockBytes);
  // The code and the signature after `length` code bytes must lie inside the 256 KiB firmware window and the buffer.
  if (code.size() > vce::kFirmwareBytes || uint64_t{length} + 16 > vce::kFirmwareBytes) [[unlikely]] return VceEngineStatus::BadFirmware;
  const uint64_t signature_at = vce::kNonceOffset + length + 64;
  if (buffer.size() < vce::kFirmwareOffset10 + vce::kFirmwareBytes) [[unlikely]] return VceEngineStatus::BadBuffer;
  ByteWriter header(buffer.subview(vce::kNonceOffset, vce::kFirmwareOffset10 - vce::kNonceOffset));
  for (const uint32_t word : nonce) header.le32(word);
  header.le32(length + 64);
  header.zeros(vce::kHeaderPadBytes);
  if (!header.ok() || !buffer.subview(vce::kFirmwareOffset10, code.size()).copy_from(code)) [[unlikely]] return VceEngineStatus::BadBuffer;
  ByteWriter tail(buffer.subview(signature_at, 16));
  for (const uint32_t word : signature) tail.le32(word);
  return tail.ok() ? VceEngineStatus::Ok : VceEngineStatus::BadBuffer;
}

// --- Rings.

uint32_t AmdRadeonVceRingHardware::read_rptr() { return access_.read(second_ ? s::kVceRbRptr2 : s::kVceRbRptr); }
void AmdRadeonVceRingHardware::write_wptr(uint32_t wptr) { access_.write(second_ ? s::kVceRbWptr2 : s::kVceRbWptr, wptr); }

bool AmdRadeonVcePackets::emit_semaphore(AmdRadeonRing& ring, RingIndex, uint64_t address, bool wait) {
  if (ring.remaining() < (wait ? 4u : 5u)) [[unlikely]] return false;
  ring.write(kCmdSemaphore);
  ring.write(static_cast<uint32_t>((address >> 3) & 0xfffff));
  ring.write(static_cast<uint32_t>((address >> 23) & 0xfffff));
  ring.write(0x01003000u | (wait ? 1u : 0u));
  if (!wait) ring.write(kCmdEnd);
  return true;
}

void AmdRadeonVcePackets::emit_vm_flush(AmdRadeonRing&, RingIndex, uint32_t, uint64_t) {
  __atomic_add_fetch(&refused_vm_flushes_, 1, __ATOMIC_RELAXED);
}

void AmdRadeonVcePackets::emit_ib(AmdRadeonRing& ring, RingIndex, const IbCall& call) {
  ring.write(kCmdIb);
  ring.write(static_cast<uint32_t>(call.address));
  ring.write(static_cast<uint32_t>(call.address >> 32));
  ring.write(call.words);
}

void AmdRadeonVcePackets::emit_fence(AmdRadeonRing& ring, RingIndex, uint64_t seq) {
  ring.write(kCmdFence);
  ring.write(static_cast<uint32_t>(fence_address_));
  ring.write(static_cast<uint32_t>(fence_address_ >> 32));
  ring.write(static_cast<uint32_t>(seq));
  ring.write(kCmdTrap);
  ring.write(kCmdEnd);
}

RingTestStatus vce_ring_test(AmdRadeonRing& ring, IAmdRadeonRingHardware& hardware, driver::ITimeSource& time) {
  const uint32_t before = hardware.read_rptr();
  if (ring.try_allocate(16) != RingStatus::Ok) [[unlikely]] return RingTestStatus::NoRoom;
  ring.write(kCmdEnd);
  ring.commit(false);
  const bool moved = driver::IRegisterSpace::poll(time, vce::kRingTestUs, 1, [&]() { return hardware.read_rptr() != before; });
  return moved ? RingTestStatus::Passed : RingTestStatus::TimedOut;
}

// --- The block.

AmdRadeonVce::AmdRadeonVce(AmdRadeonRegisterAccess& access, ConstByteView file)
    : access_(access), file_(file), version_(vce_version(access.chip())) {}

VceEngineStatus AmdRadeonVce::set_buffer(ByteView cpu, uint64_t gpu_address) {
  if (version_ == VceVersion::None) [[unlikely]] return VceEngineStatus::Unsupported;
  if (cpu.size() < vce_buffer_bytes(version_) || (gpu_address & (kPage - 1)) != 0 || gpu_address > kMaxAddress ||
      cpu.size() > kMaxAddress - gpu_address) [[unlikely]] {
    return VceEngineStatus::BadBuffer;
  }
  buffer_ = cpu;
  buffer_address_ = gpu_address;
  return VceEngineStatus::Ok;
}

VceEngineStatus AmdRadeonVce::resume() {
  if (version_ == VceVersion::None) [[unlikely]] return VceEngineStatus::Unsupported;
  if (buffer_.empty()) [[unlikely]] return VceEngineStatus::BadBuffer;
  if (file_.empty()) [[unlikely]] return VceEngineStatus::BadFirmware;
  if (version_ == VceVersion::V2_0 && file_.size() > vce::kFirmwareBytes) [[unlikely]] return VceEngineStatus::BadFirmware;
  buffer_.fill(0);
  if (version_ == VceVersion::V1_0) {
    uint32_t key = 0;
    const VceEngineStatus placed = vce1_place_firmware(access_.chip().family(), file_, buffer_, &key);
    if (placed != VceEngineStatus::Ok) [[unlikely]] return placed;
    key_select_ = key;
    return resume_10();
  }
  if (!buffer_.first(file_.size()).copy_from(file_)) [[unlikely]] return VceEngineStatus::BadBuffer;
  resume_20();
  return VceEngineStatus::Ok;
}

VceEngineStatus AmdRadeonVce::resume_10() {
  AmdRadeonRegisterAccess& a = access_;
  const VceRegisters& r = kV10;
  // 1: ungate.
  (void)a.update(s::kVceClockGatingA, s::kCgcDynClockMode, 0);
  (void)a.update(r.uenc_clock_gating, 0xff9ff000u, 0x1ff000u);
  (void)a.update(r.uenc_reg_clock_gating, 0x3f, 0x3f);
  a.write(s::kVceClockGatingB, 0);
  // 2: memory interface; 16 sessions.
  (void)a.update(s::kVceLmiFwPeriodicCtrl, 0x4, 0x4);
  a.write(r.lmi_ctrl, 0x00398000);
  (void)a.update(r.lmi_cache_ctrl, 0x1, 0);
  a.write(r.lmi_swap_cntl, 0);
  a.write(r.lmi_swap_cntl1, 0);
  a.write(r.lmi_vm_ctrl, 0);
  a.write(s::kVceVcpuScratch7, vce::kSessions);
  // 3: windows (absolute addresses).
  uint64_t address = buffer_address_ + vce::kFirmwareOffset10;
  a.write(s::kVceVcpuCacheOffset0, static_cast<uint32_t>(address) & vce::kWindowMask);
  a.write(s::kVceVcpuCacheSize0, static_cast<uint32_t>(vce::kFirmwareBytes));
  address += vce::kFirmwareBytes;
  a.write(s::kVceVcpuCacheOffset1, static_cast<uint32_t>(address) & vce::kWindowMask);
  a.write(s::kVceVcpuCacheSize1, static_cast<uint32_t>(vce::kStackBytes));
  address += vce::kStackBytes;
  a.write(s::kVceVcpuCacheOffset2, static_cast<uint32_t>(address) & vce::kWindowMask);
  a.write(s::kVceVcpuCacheSize2, static_cast<uint32_t>(vce::kData10Bytes));
  // 4, 5: the signature check.
  (void)a.update(r.lmi_ctrl2, 0x100, 0);
  a.write(s::kVceLmiFwStartKeysel, key_select_);
  driver::ITimeSource& time = a.time();
  uint32_t status = 0;
  bool done = false;
  for (uint32_t i = 0; i < vce::kFwChecks && !done; ++i) {
    time.delay_us(vce::kPollUs);
    status = a.read(s::kVceFwRegStatus);
    done = (status & s::kVceFwRegStatusDone) != 0;
  }
  if (!done) [[unlikely]] return VceEngineStatus::SignatureTimedOut;
  if ((status & s::kVceFwRegStatusPass) == 0) [[unlikely]] return VceEngineStatus::SignatureRejected;
  bool idle = false;
  for (uint32_t i = 0; i < vce::kFwChecks && !idle; ++i) {
    time.delay_us(vce::kPollUs);
    idle = (a.read(s::kVceFwRegStatus) & s::kVceFwRegStatusBusy) == 0;
  }
  if (!idle) [[unlikely]] return VceEngineStatus::SignatureTimedOut;
  // 6: initial clock gating.
  (void)a.update(s::kVceClockGatingA, s::kCgcDynClockMode, s::kCgcDynClockMode);
  (void)a.update(s::kVceClockGatingB, 0x1e | 0xe100e1u, 0x1e);
  (void)a.update(r.uenc_clock_gating, 0xff9ff000u, 0);
  (void)a.update(r.uenc_reg_clock_gating, 0x3ff, 0);
  return VceEngineStatus::Ok;
}

void AmdRadeonVce::resume_20() {
  AmdRadeonRegisterAccess& a = access_;
  const VceRegisters& r = kV20;
  (void)a.update(c::kVceClockGatingA, s::kCgcDynClockMode, 0);
  (void)a.update(r.uenc_clock_gating, 0xff9ff000u, 0x1ff000u);
  (void)a.update(r.uenc_reg_clock_gating, 0x3f, 0x3f);
  a.write(c::kVceClockGatingB, 0xf7);
  a.write(r.lmi_ctrl, 0x00398000);
  (void)a.update(r.lmi_cache_ctrl, 0x1, 0);
  a.write(r.lmi_swap_cntl, 0);
  a.write(r.lmi_swap_cntl1, 0);
  a.write(r.lmi_vm_ctrl, 0);
  a.write(c::kVceLmiVcpuCache40bitBar, static_cast<uint32_t>(buffer_address_ >> 8));
  // Offsets within the 40-bit base.
  uint64_t offset = buffer_address_ & 0xff;
  a.write(c::kVceVcpuCacheOffset0, static_cast<uint32_t>(offset) & vce::kWindowMask);
  a.write(c::kVceVcpuCacheSize0, static_cast<uint32_t>(vce::kFirmwareBytes));
  offset += vce::kFirmwareBytes;
  a.write(c::kVceVcpuCacheOffset1, static_cast<uint32_t>(offset) & vce::kWindowMask);
  a.write(c::kVceVcpuCacheSize1, static_cast<uint32_t>(vce::kStackBytes));
  offset += vce::kStackBytes;
  a.write(c::kVceVcpuCacheOffset2, static_cast<uint32_t>(offset) & vce::kWindowMask);
  a.write(c::kVceVcpuCacheSize2, static_cast<uint32_t>(vce::kData20Bytes) & vce::kWindowMask);
  (void)a.update(r.lmi_ctrl2, 0x100, 0);
  (void)a.update(c::kVceSysIntEn, c::kVceSysIntTrapInterruptEn, c::kVceSysIntTrapInterruptEn);
  // Clock-gating set-up: gate delay 0, off delay 4, wait awake; the encoder's on/off delays 0 and 4.
  (void)a.update(c::kVceClockGatingA, c::kCgcClkGateDlyTimerMask | c::kCgcClkGaterOffDlyTimerMask | c::kCgcUencWaitAwake,
                 c::cgc_clk_gate_dly_timer(0) | c::cgc_clk_gater_off_dly_timer(4) | c::kCgcUencWaitAwake);
  (void)a.update(r.uenc_clock_gating, c::kClockOnDelayMask | c::kClockOffDelayMask, c::clock_on_delay(0) | c::clock_off_delay(4));
  (void)a.update(c::kVceClockGatingB, 0x10 | 0x100000, 0x10);
}

void AmdRadeonVce::program_ring(const VceRingSetup& ring, bool second) {
  const uint32_t wptr = ring.ring->wptr();
  access_.write(second ? s::kVceRbRptr2 : s::kVceRbRptr, wptr);
  access_.write(second ? s::kVceRbWptr2 : s::kVceRbWptr, wptr);
  access_.write(second ? s::kVceRbBaseLo2 : s::kVceRbBaseLo, static_cast<uint32_t>(ring.address));
  access_.write(second ? s::kVceRbBaseHi2 : s::kVceRbBaseHi, static_cast<uint32_t>(ring.address >> 32));
  access_.write(second ? s::kVceRbSize2 : s::kVceRbSize, ring.ring->size_words());
}

bool AmdRadeonVce::wait_loaded() {
  driver::ITimeSource& time = access_.time();
  for (uint32_t attempt = 0; attempt < vce::kStartAttempts; ++attempt) {
    for (uint32_t poll = 0; poll < vce::kStatusPolls; ++poll) {
      if ((access_.read(s::kVceStatus) & vce::kStatusLoaded) != 0) return true;
      time.delay_us(vce::kPollUs);
    }
    (void)access_.update(s::kVceSoftReset, s::kVceEcpuSoftReset, s::kVceEcpuSoftReset);
    time.delay_us(10 * kMs);
    (void)access_.update(s::kVceSoftReset, s::kVceEcpuSoftReset, 0);
    time.delay_us(10 * kMs);
  }
  return false;
}

VceEngineStatus AmdRadeonVce::start(const VceRingSetup& ring1, const VceRingSetup& ring2) {
  if (version_ == VceVersion::None) [[unlikely]] return VceEngineStatus::Unsupported;
  const VceRingSetup* const setups[2] = {&ring1, &ring2};
  for (const VceRingSetup* setup : setups) {
    if (setup->ring == nullptr || !setup->ring->ready() || setup->address > kMaxAddress || (setup->address & 3) != 0) [[unlikely]] {
      return VceEngineStatus::BadRing;
    }
  }
  AmdRadeonRegisterAccess& a = access_;
  (void)a.update(s::kVceStatus, vce::kStatusBusy, vce::kStatusBusy);
  program_ring(ring1, false);
  program_ring(ring2, true);
  (void)a.update(s::kVceVcpuCntl, s::kVceClkEn, s::kVceClkEn);
  constexpr uint32_t kResets = s::kVceEcpuSoftReset | s::kVceFmeSoftReset;
  (void)a.update(s::kVceSoftReset, kResets, kResets);
  a.time().delay_us(vce::kResetUs);
  (void)a.update(s::kVceSoftReset, kResets, 0);
  const bool loaded = wait_loaded();
  (void)a.update(s::kVceStatus, vce::kStatusBusy, 0);
  if (!loaded) [[unlikely]] {
    (void)a.update(s::kVceVcpuCntl, s::kVceClkEn, 0);   // nothing left running
    return VceEngineStatus::NotResponding;
  }
  return VceEngineStatus::Ok;
}

VceEngineStatus AmdRadeonVce::bring_up(const VceRingSetup& ring1, IAmdRadeonRingHardware& hardware1, const VceRingSetup& ring2,
                                       IAmdRadeonRingHardware& hardware2) {
  VceEngineStatus status = resume();
  if (status != VceEngineStatus::Ok) [[unlikely]] return status;
  status = start(ring1, ring2);
  if (status != VceEngineStatus::Ok) [[unlikely]] return status;
  const RingTestStatus first = vce_ring_test(*ring1.ring, hardware1, access_.time());
  const RingTestStatus second = first == RingTestStatus::Passed ? vce_ring_test(*ring2.ring, hardware2, access_.time()) : first;
  if (second != RingTestStatus::Passed) [[unlikely]] {
    (void)access_.update(s::kVceVcpuCntl, s::kVceClkEn, 0);
    return second == RingTestStatus::NoRoom ? VceEngineStatus::NoRoom : VceEngineStatus::RingTestFailed;
  }
  return VceEngineStatus::Ok;
}

void AmdRadeonVce::set_mgcg(bool enable) {
  AmdRadeonRegisterAccess& a = access_;
  if (version_ == VceVersion::V1_0) {
    if (enable) {
      (void)a.update(s::kVceClockGatingA, s::kCgcDynClockMode, s::kCgcDynClockMode);
      (void)a.update(s::kVceUencClockGating, 0x1ff000u | 0xff800000u, 0xff800000u);
      (void)a.update(s::kVceUencRegClockGating, 0x3ff, 0);
    } else {
      (void)a.update(s::kVceClockGatingA, s::kCgcDynClockMode, 0);
      (void)a.update(s::kVceUencClockGating, 0x1ff000u | 0xff800000u, 0x1ff000u);
      (void)a.update(s::kVceUencRegClockGating, 0x3ff, 0x3ff);
    }
  } else if (version_ == VceVersion::V2_0) {
    if (enable) {
      (void)a.update(c::kVceClockGatingB, 0xe70000u | 0x1ff, 0xe70000u);
      (void)a.update(c::kVceUencClockGating, 0x3ff000u | 0xff000000u, 0x3ff000u);
      (void)a.update(c::kVceUencRegClockGating, 0x3f, 0x3f);
      a.write(c::kVceCgttClkOverride, 7);
    } else {
      (void)a.update(c::kVceClockGatingB, 0xe7 | 0xe70000u, 0xe7);
      (void)a.update(c::kVceUencClockGating, 0x1ff000u | 0xff800000u, 0x1ff000u);
      (void)a.update(c::kVceUencRegClockGating, 0x3ff, 0);
      a.write(c::kVceCgttClkOverride, 0);
    }
  }
}

// --- Idle timer.

bool AmdRadeonVideoIdle::note_use(uint64_t now_us) {
  kernel::ScopedMutex guard(lock_);
  last_use_us_ = now_us;
  const bool raise = !active_;
  active_ = true;
  return raise;
}

bool AmdRadeonVideoIdle::idle_check(uint64_t now_us, bool fences_outstanding) {
  kernel::ScopedMutex guard(lock_);
  if (!active_ || fences_outstanding || now_us - last_use_us_ < idle_us_) return false;
  active_ = false;
  return true;
}

bool AmdRadeonVideoIdle::active() const {
  kernel::ScopedMutex guard(lock_);
  return active_;
}

}  // namespace hardware::amd_radeon
