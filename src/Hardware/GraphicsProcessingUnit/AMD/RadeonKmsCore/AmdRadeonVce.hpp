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

// The VCE encoder block of Aruba, Southern and Sea Islands (docs/Hardware/AMD/RadeonKmsCore.md 13.2, with the details of
// docs/Hardware/AMD/VideoCodecs.Legacy.md part 1): the firmware buffer, the VCE 1.0 signature block and its placement, the 1.0 and 2.0
// resume with the signature check, the start sequence with the bounded firmware wait, the two rings with their commands and the END
// ring test, the medium-grain clock gating, and the idle timer both video engines use for their clocks.
//
// The family unit owns the pinned VRAM buffer, the rings and the clocks; this unit decides every register value and order. The VCE block
// lies at 0x20000, inside the register aperture (direct accesses).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonRegisterAccess.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonRing.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonSubmit.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_radeon {

// 1.0: Aruba, Tahiti, Pitcairn, Verde. 2.0: Sea Islands.
enum class VceVersion : uint8_t { None, V1_0, V2_0 };
VceVersion vce_version(const AmdRadeonChip& chip);

namespace vce {
inline constexpr uint64_t kFirmwareBytes = 256 * 1024, kStackBytes = 64 * 1024;
inline constexpr uint64_t kData10Bytes = 7808ull * (16 + 1), kData20Bytes = 23552ull * 16;
inline constexpr uint64_t kFirmwareOffset10 = 256;   // VCE 1.0: the code starts 256 bytes into the buffer
inline constexpr uint32_t kWindowMask = 0x7fffffff;
// The VCE 1.0 signature block.
inline constexpr uint64_t kSignatureBlockBytes = 332;
inline constexpr uint32_t kMaxSignatures = 8;
inline constexpr uint64_t kSignatureEntryBytes = 40;
inline constexpr uint64_t kNonceOffset = 192;        // 256 - 64
inline constexpr uint64_t kHeaderPadBytes = 44;
// Start.
inline constexpr uint32_t kStatusBusy = 1u << 0, kStatusLoaded = 1u << 1;
inline constexpr uint32_t kStartAttempts = 10, kStatusPolls = 100;
inline constexpr uint64_t kPollUs = 10'000, kResetUs = 100'000;
// Firmware signature check (1.0).
inline constexpr uint32_t kFwChecks = 10;
// Sessions and clocks.
inline constexpr uint32_t kSessions = 16;
inline constexpr uint32_t kEncodeEvclk = 53300, kEncodeEcclk = 40000;
inline constexpr uint64_t kIdleUs = 1'000'000;
inline constexpr uint64_t kRingTestUs = 100'000;
inline constexpr uint32_t kIbTestWords = 1024;
inline constexpr uint64_t kIbTimeoutUs = 1'000'000;
}  // namespace vce

enum class VceEngineStatus : uint8_t {
  Ok,
  Unsupported,        // no VCE on this chip
  BadBuffer,          // no buffer, too small, misaligned or above 40 bits
  BadFirmware,        // the file is too short, its signature block is malformed, or the code does not fit the window
  NoSignature,        // VCE 1.0: no entry for this chip in the signature block
  SignatureTimedOut,  // VCE 1.0: FW_REG_STATUS never reported done, or stayed busy
  SignatureRejected,  // VCE 1.0: done without pass
  BadRing,
  NotResponding,      // the firmware did not report loaded after ten attempts
  RingTestFailed,
  NoRoom,
  TimedOut,           // an IB did not complete in 1 s
  Failed,             // an IB could not be scheduled
};
const char* vce_status_name(VceEngineStatus status);

// The chip id of the VCE 1.0 signature entry (Tahiti, Verde, Pitcairn, Aruba). False elsewhere.
[[nodiscard]] bool vce_signature_chip_id(Family family, uint32_t* id);
// The data size of the third window.
uint64_t vce_data_bytes(VceVersion version);
// The buffer the windows need, page aligned: 1.0 256 + 256 KiB + 64 KiB + data, 2.0 256 KiB + 64 KiB + data (0: no VCE).
uint64_t vce_buffer_bytes(VceVersion version);
// 13.2 "VCE 1.0 firmware image": finds the chip's signature entry in `file` and builds the buffer contents in `buffer` (which must be
// cleared before: only the placed bytes are written). `*key_select` gets the entry's key selector.
[[nodiscard]] VceEngineStatus vce1_place_firmware(Family family, ConstByteView file, ByteView buffer, uint32_t* key_select);

// The two VCE rings' pointers (ring 1 VCE_RB_RPTR/WPTR, ring 2 the *2 registers).
class AmdRadeonVceRingHardware final : public IAmdRadeonRingHardware {
 public:
  AmdRadeonVceRingHardware(AmdRadeonRegisterAccess& access, bool second) : access_(access), second_(second) {}
  uint32_t read_rptr() override;
  void write_wptr(uint32_t wptr) override;

 private:
  AmdRadeonRegisterAccess& access_;
  bool second_;
};

// The ring commands the scheduler emits on a VCE ring. `fence_address`: the ring's fence slot.
class AmdRadeonVcePackets final : public IAmdRadeonCpPackets {
 public:
  explicit AmdRadeonVcePackets(uint64_t fence_address) : fence_address_(fence_address) {}
  bool semaphores() const override { return true; }
  [[nodiscard]] bool emit_semaphore(AmdRadeonRing& ring, RingIndex index, uint64_t address, bool wait) override;
  // VCE IBs run without a VM (the CS path refuses a VM submission on these rings): nothing written, counted.
  void emit_vm_flush(AmdRadeonRing& ring, RingIndex index, uint32_t vm_id, uint64_t directory_address) override;
  void emit_ib(AmdRadeonRing& ring, RingIndex index, const IbCall& call) override;
  void emit_fence(AmdRadeonRing& ring, RingIndex index, uint64_t seq) override;
  uint32_t refused_vm_flushes() const { return __atomic_load_n(&refused_vm_flushes_, __ATOMIC_RELAXED); }

 private:
  uint64_t fence_address_;
  uint32_t refused_vm_flushes_ = 0;
};

// The VCE ring test (10.6): one END command, then the read pointer must move within 100 ms (polled every microsecond).
[[nodiscard]] RingTestStatus vce_ring_test(AmdRadeonRing& ring, IAmdRadeonRingHardware& hardware, driver::ITimeSource& time);

struct VceRingSetup {
  AmdRadeonRing* ring = nullptr;   // initialised with the NO_OP command (0)
  uint64_t address = 0;
};

class AmdRadeonVce {
 public:
  // `file`: the firmware image (8.2); it must stay valid while this object lives.
  AmdRadeonVce(AmdRadeonRegisterAccess& access, ConstByteView file);
  AmdRadeonVce(const AmdRadeonVce&) = delete;
  AmdRadeonVce& operator=(const AmdRadeonVce&) = delete;

  VceVersion version() const { return version_; }
  // The pinned VRAM buffer (4 KiB aligned, at most 40 bits, at least vce_buffer_bytes()).
  [[nodiscard]] VceEngineStatus set_buffer(ByteView cpu, uint64_t gpu_address);
  uint64_t buffer_address() const { return buffer_address_; }
  uint32_t key_select() const { return key_select_; }

  // The resume of 13.2: the buffer cleared and the firmware placed (1.0) or copied (2.0), then the registers; 1.0 waits for the
  // signature check. On a failed check the block is left with its memory interface set up and the VCPU not started.
  [[nodiscard]] VceEngineStatus resume();
  // Start steps 1 to 5 (without the ring tests). On NotResponding the busy marker and the VCPU clock are cleared again.
  [[nodiscard]] VceEngineStatus start(const VceRingSetup& ring1, const VceRingSetup& ring2);
  // resume(), start(), the ring test of both rings.
  [[nodiscard]] VceEngineStatus bring_up(const VceRingSetup& ring1, IAmdRadeonRingHardware& hardware1, const VceRingSetup& ring2,
                                    IAmdRadeonRingHardware& hardware2);
  // Medium-grain clock gating on or off (VideoCodecs.Legacy 1.8).
  void set_mgcg(bool enable);

 private:
  [[nodiscard]] VceEngineStatus resume_10();
  void resume_20();
  [[nodiscard]] bool wait_loaded();
  void program_ring(const VceRingSetup& ring, bool second);

  AmdRadeonRegisterAccess& access_;
  ConstByteView file_;
  VceVersion version_;
  ByteView buffer_;
  uint64_t buffer_address_ = 0;
  uint32_t key_select_ = 0;
};

// The idle rule of both video engines (13.1, 13.2): a submission raises the clocks if they were off; once a second has passed without
// one and no fence of the engine is outstanding, they go off again. Times in microseconds. Thread-safe (one mutex).
class AmdRadeonVideoIdle {
 public:
  explicit AmdRadeonVideoIdle(uint64_t idle_us = vce::kIdleUs) : idle_us_(idle_us) {}
  // A submission at `now_us`. True: the clocks were off and the caller raises them now (53300/40000 or DPM's video state).
  [[nodiscard]] bool note_use(uint64_t now_us);
  // The idle timer at `now_us`. True: the caller switches the clocks off (0/0 or DPM idle) now.
  [[nodiscard]] bool idle_check(uint64_t now_us, bool fences_outstanding);
  bool active() const;

 private:
  mutable kernel::Mutex lock_;
  uint64_t idle_us_;
  uint64_t last_use_us_ = 0;
  bool active_ = false;
};

}  // namespace hardware::amd_radeon
