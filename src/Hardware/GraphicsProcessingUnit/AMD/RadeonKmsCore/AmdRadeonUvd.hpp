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

// The UVD decoder block of R600 to Sea Islands (docs/Hardware/AMD/RadeonKmsCore.md 13.1): the four generations, the firmware buffer
// and its three VCPU cache windows, the chip ids, the start and stop sequences with the bounded VCPU wait, the chip fixes after
// bring-up, the ring (type-0 register writes only) with its test, init, IB, fence and semaphore packets, the kernel's own create and
// destroy messages and the IB test, the UPLL divider search and control handshake, and the UVD clock gating.
//
// The family unit owns the memory (the pinned VRAM firmware buffer, the ring) and the clocks (IAmdRadeonUvdClocks: its UPLL sequence or
// its DPM); this unit decides every register value and order. All register accesses go through AmdRadeonRegisterAccess (the UVD block
// lies below 0x10000, so they are direct). Clocks are in units of 10 kHz.
//
// Locking: start/stop/resume are bring-up calls of one thread (the family's init, resume or reset path). The kernel message page is
// shared by every sender: send_message() holds a mutex from writing the message until the IB that reads it has completed.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonRegisterAccess.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonRing.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonSubmit.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_radeon {

// 13.1: 1.0 (RV6xx, RS780/RS880, RV770), 2.2 (RV710/RV730/RV740, Evergreen), 3.1 (Palm/Sumo, Northern Islands, Aruba, Southern
// Islands), 4.2 (Sea Islands). None: the chip has no UVD.
enum class UvdVersion : uint8_t { None, V1_0, V2_2, V3_1, V4_2 };
UvdVersion uvd_version(const AmdRadeonChip& chip);
const char* uvd_version_name(UvdVersion version);

namespace uvd {
inline constexpr uint64_t kGpuPage = 4096;
inline constexpr uint64_t kStackBytes = 200 * 1024;
inline constexpr uint64_t kHeapBytes = 256 * 1024;
inline constexpr uint64_t kSessionBytes = 50 * 1024;
inline constexpr uint32_t kMaxSessions = 30;
inline constexpr uint64_t kSegmentShift = 28;   // the VCPU addresses a 256 MiB segment
inline constexpr uint64_t kMaxAddress = (1ull << 40) - 1;
// UVD_SOFT_RESET bits (R600R700.md 13.1 gives all eight positions; the Registers companion four of them).
inline constexpr uint32_t kResetRbc = 1u << 0, kResetLbsi = 1u << 1, kResetLmi = 1u << 2, kResetVcpu = 1u << 3, kResetCsm = 1u << 5,
                          kResetCxw = 1u << 6, kResetTap = 1u << 7, kResetLmiUmc = 1u << 13;
inline constexpr uint32_t kResetAll = kResetLmi | kResetVcpu | kResetLbsi | kResetRbc | kResetCsm | kResetCxw | kResetTap | kResetLmiUmc;
// The system soft-reset register (0xe60 on every family of this unit) and its UVD bit.
inline constexpr uint32_t kSrbmSoftReset = 0x0e60, kSrbmSoftResetUvd = 1u << 18;
// Memory-controller registers of the RV610/RV630/RV620 fix (R600R700.md 13.1).
inline constexpr uint32_t kMcConfig = 0x2000, kRsDqRdRetConf = 0x2348;
inline constexpr uint32_t kGpScratch4 = 0xf4e0;          // Sea Islands: the session limit of new firmware
inline constexpr uint32_t kCgcCtrl = 0xf4b0;             // dynamic clock mode
inline constexpr uint32_t kCgcDcm = 1u << 0, kCgcDtMask = 0xfu << 2, kCgcClkOdMask = 0x1fu << 6, kCgcHardwareBits = 0x7ffff800;
inline constexpr uint32_t kCtxCgcMemCtrl = 0xc0, kCtxCgcCtrl2 = 0xc1;   // UVD context registers
inline constexpr uint32_t kCtrl2DynOrEn = 1u << 0, kCtrl2DynRrEn = 1u << 1, kCtrl2GDivId7 = 7u << 2;
inline constexpr uint32_t kSmcCgCgttLocal0 = 0xc0030000u + 0x400, kSmcCgCgttLocal1 = 0xc0030000u + 0x401;
inline constexpr uint32_t kLmiCtrlValue = 0x40 | 1u << 8 | 1u << 9 | 1u << 13 | 1u << 20 | 1u << 21;
inline constexpr uint32_t kLmiCtrl2Stall = 1u << 8, kRbArbStall = 1u << 3;
inline constexpr uint32_t kMastintMaster = 1u << 1, kMastintVcpu = 1u << 2;
inline constexpr uint32_t kVcpuClockEnable = 1u << 9, kVcpuWriteCleanFix = 1u << 4;
inline constexpr uint32_t kStatusVcpuRunning = 1u << 1;
inline constexpr uint32_t kRbHeld = 0x11010101, kRbCntlMask = 0x11f1f, kRbNoFetch = 1u << 8;
inline constexpr uint32_t kMuxA0 = 0x40c2040, kMuxB0 = 0x40c2040, kMux = 0x88;
// Clocks (10 kHz): while decoding, and during bring-up.
inline constexpr uint32_t kDecodeVclk = 53300, kDecodeDclk = 40000;
inline constexpr uint32_t kInitClockBeforeRv740 = 10000;
// The VCPU wait of the start sequence.
inline constexpr uint32_t kStartAttempts = 10, kStatusPolls = 100;
inline constexpr uint64_t kStatusPollUs = 10'000;
// The UPLL control handshake.
inline constexpr uint32_t kUpllCtlReq = 1u << 3, kUpllCtlAck = 1u << 30, kUpllCtlAck2 = 1u << 31;
inline constexpr uint32_t kUpllPolls = 100;
inline constexpr uint64_t kUpllPollUs = 10'000;
// Kernel messages (13.1).
inline constexpr uint32_t kMessageBytes = 0xde4, kMessageCreate = 0, kMessageDecode = 1, kMessageDestroy = 2;
inline constexpr uint32_t kMessageIbWords = 16;
inline constexpr uint64_t kMessageTimeoutUs = 1'000'000;
}  // namespace uvd

enum class UvdStatus : uint8_t {
  Ok,
  Unsupported,     // the chip has no UVD (or no such step for this generation)
  BadBuffer,       // no firmware buffer, too small, misaligned or above 40 bits
  BadFirmware,     // the firmware image is empty or larger than the buffer allows
  BadRing,         // the ring is not a power of two of at least 16 words, or its address is above 40 bits
  NotResponding,   // the VCPU did not report running after ten attempts
  ClockFailed,     // the family could not set the UVD clocks
  RingTestFailed,
  NoRoom,          // the ring or the IB pool had no room
  TimedOut,        // a message IB did not complete in 1 s
  Failed,          // a message IB could not be scheduled
  Busy,            // power gating refused: decode streams are active
  SmuFailed,       // the SMU did not accept a message
};
const char* uvd_status_name(UvdStatus status);

// --- Firmware buffer and cache windows (13.1).
// page_align(firmware + 8) + stack + heap + sessions * 50 KiB. False on overflow or a session count of 0 or above 30.
[[nodiscard]] bool uvd_firmware_buffer_bytes(uint64_t firmware_bytes, uint32_t sessions, uint64_t* out);
// The UVD_VCPU_CHIP_ID of a 2.2 or 3.1 family. False for any other family.
[[nodiscard]] bool uvd_chip_id(Family family, uint32_t* id);
struct UvdCacheWindows {
  uint32_t registers = 0;                  // UVD_VCPU_CACHE_OFFSET0 of the range this generation programs (SIZE2 is + 0x14)
  uint32_t offset[3] = {}, size[3] = {};   // units of 8 bytes; the offsets are the low 32 bits of the 8-byte address
  uint32_t lmi_addr_ext = 0, lmi_ext40 = 0;
};
[[nodiscard]] bool uvd_cache_windows(UvdVersion version, uint64_t buffer_address, const UvdFirmware& firmware, UvdCacheWindows* out);

// --- Ring packets (13.1): a write to register R is the type-0 header R >> 2 (count 0) and the value.
namespace uvd_packet {
constexpr uint32_t write_header(uint32_t reg) { return (reg >> 2) & 0xffff; }
inline constexpr uint32_t kNop = (0xeffc >> 2);   // the ring's no-op word: a write to UVD_NO_OP
inline constexpr uint32_t kRingTestWords = 2, kInitWords = 10, kIbWords = 4, kFence10Words = 12, kFenceWords = 14, kSemaphoreWords = 6;
}  // namespace uvd_packet

// The UVD ring's pointers: UVD_RBC_RB_RPTR and UVD_RBC_RB_WPTR.
class AmdRadeonUvdRingHardware final : public IAmdRadeonRingHardware {
 public:
  explicit AmdRadeonUvdRingHardware(AmdRadeonRegisterAccess& access) : access_(access) {}
  uint32_t read_rptr() override;
  void write_wptr(uint32_t wptr) override;

 private:
  AmdRadeonRegisterAccess& access_;
};

// The packets the scheduler emits on the UVD ring. `fence_address` is the GPU address of the ring's fence slot (write-back page).
class AmdRadeonUvdPackets final : public IAmdRadeonCpPackets {
 public:
  AmdRadeonUvdPackets(UvdVersion version, uint64_t fence_address) : version_(version), fence_address_(fence_address) {}
  // 2.2 and later; UVD 1.0 has none (the scheduler then waits on the CPU).
  bool semaphores() const override { return version_ >= UvdVersion::V2_2; }
  [[nodiscard]] bool emit_semaphore(AmdRadeonRing& ring, RingIndex index, uint64_t address, bool wait) override;
  // UVD has no VM: the CS path never gives a UVD submission a VM (10.5), so a call here is a caller's bug. Nothing is written and the
  // call is counted in refused_vm_flushes().
  void emit_vm_flush(AmdRadeonRing& ring, RingIndex index, uint32_t vm_id, uint64_t directory_address) override;
  void emit_ib(AmdRadeonRing& ring, RingIndex index, const IbCall& call) override;
  void emit_fence(AmdRadeonRing& ring, RingIndex index, uint64_t seq) override;
  uint32_t refused_vm_flushes() const { return __atomic_load_n(&refused_vm_flushes_, __ATOMIC_RELAXED); }

 private:
  UvdVersion version_;
  uint64_t fence_address_;
  uint32_t refused_vm_flushes_ = 0;
};

// The ring test register (UVD_CONTEXT_ID) for run_ring_test(). The IB form is not offered: UVD IBs carry stream commands only, and the
// UVD IB test is AmdRadeonUvd::ib_test (ib_scratch_write returns 0).
class AmdRadeonUvdScratch final : public IAmdRadeonScratchTest {
 public:
  explicit AmdRadeonUvdScratch(AmdRadeonRegisterAccess& access) : access_(access) {}
  uint32_t read_scratch() override;
  void write_scratch(uint32_t value) override;
  uint32_t scratch_write_words() const override { return uvd_packet::kRingTestWords; }
  void emit_scratch_write(AmdRadeonRing& ring, uint32_t value) override;
  uint32_t ib_scratch_write(ArrayView<uint32_t>, uint32_t) override { return 0; }

 private:
  AmdRadeonRegisterAccess& access_;
};

// The family's UVD clocks: VCLK and DCLK in 10 kHz (both 0: off, the UPLL asleep), through its UPLL sequence or DPM.
class IAmdRadeonUvdClocks {
 public:
  [[nodiscard]] virtual bool set_uvd_clocks(uint32_t vclk, uint32_t dclk) = 0;

 protected:
  IAmdRadeonUvdClocks() = default;
  ~IAmdRadeonUvdClocks() = default;
};

class AmdRadeonUvd {
 public:
  // `firmware` from select_uvd_firmware(); its image must stay valid while this object lives.
  AmdRadeonUvd(AmdRadeonRegisterAccess& access, const UvdFirmware& firmware);
  AmdRadeonUvd(const AmdRadeonUvd&) = delete;
  AmdRadeonUvd& operator=(const AmdRadeonUvd&) = delete;

  UvdVersion version() const { return version_; }
  uint32_t sessions() const { return firmware_.max_sessions; }
  // The firmware buffer size this firmware needs (0 if it cannot be computed).
  uint64_t buffer_bytes() const;
  // The pinned VRAM firmware buffer: the CPU's view and its GPU address (4 KiB aligned, at most 40 bits). BadBuffer: too small,
  // misaligned or out of range.
  [[nodiscard]] UvdStatus set_buffer(ByteView cpu, uint64_t gpu_address);
  uint64_t buffer_address() const { return buffer_address_; }
  // The last GPU page of the firmware buffer, where the kernel's messages are built.
  uint64_t message_address() const { return buffer_address_ + buffer_.size() - uvd::kGpuPage; }

  // Resume step (at start and at every resume): the firmware copied to the start of the buffer and the rest cleared, then the cache
  // windows, UVD_LMI_ADDR_EXT, UVD_LMI_EXT40_ADDR, and UVD_FW_START (1.0), UVD_VCPU_CHIP_ID (2.2, 3.1) or UVD_GP_SCRATCH4 (4.2 with a
  // new-format file).
  [[nodiscard]] UvdStatus resume();
  // Start sequence steps 1 to 11 for a ring of `ring_bytes` at `ring_address`. `*wptr` is the write pointer the chip reads back.
  // NotResponding: the VCPU did not come up (the block is left stalled with the VCPU in reset, as stop() leaves it).
  [[nodiscard]] UvdStatus start(uint64_t ring_address, uint32_t ring_bytes, uint32_t* wptr);
  void stop();
  // After a successful bring-up: the RV610/RV630/RV620 memory-controller fix and the write-clean bit of those three, RV670 and RV635.
  void apply_chip_fixes();
  // The three UVD_UDEC_*TILING_CONFIG copies of the graphics tiling configuration (RV770 and later). False before RV770.
  [[nodiscard]] bool mirror_tiling(uint32_t tiling_config, uint32_t db_tiling_config, uint32_t dbw_tiling_config);

  // The init packets (once after start).
  [[nodiscard]] UvdStatus emit_init(AmdRadeonRing& ring);
  // The bring-up order: clocks (10000/10000 before RV740, else 53300/40000), start, the ring pointer, ring test, init packets, clocks
  // off, chip fixes. `ring` was initialised over the ring memory with uvd_packet::kNop. On failure the block is stopped and the
  // clocks are off.
  [[nodiscard]] UvdStatus bring_up(AmdRadeonRing& ring, uint64_t ring_address, IAmdRadeonUvdClocks& clocks);

  // --- Kernel messages (13.1).
  // Writes a create (1920 x 1088) or destroy message for `handle` into the message page. False without a buffer.
  [[nodiscard]] bool write_message(uint32_t type, uint32_t handle);
  // The 16-word IB that hands the message at `message_address` to the VCPU. Returns the words written (0: `ib` too small).
  static uint32_t write_message_ib(ArrayView<uint32_t> ib, uint64_t message_address);
  // Builds the message, sends it in an IB on the UVD ring and waits up to 1 s for it.
  [[nodiscard]] UvdStatus send_message(AmdRadeonScheduler& scheduler, AmdRadeonIbPool& pool, uint32_t type, uint32_t handle);
  // IB test: clocks at the decode defaults, create and destroy of handle 1, clocks off again.
  [[nodiscard]] UvdStatus ib_test(AmdRadeonScheduler& scheduler, AmdRadeonIbPool& pool, IAmdRadeonUvdClocks& clocks);

 private:
  [[nodiscard]] bool wait_vcpu();
  uint32_t cache_register_base() const;

  AmdRadeonRegisterAccess& access_;
  UvdFirmware firmware_;
  UvdVersion version_;
  ByteView buffer_;
  uint64_t buffer_address_ = 0;
  kernel::Mutex message_lock_;
};

// --- UPLL (13.1).
struct UpllParameters {
  uint32_t vco_min = 0, vco_max = 0;   // 10 kHz
  uint32_t fb_factor = 0, fb_mask = 0;
  uint32_t pd_min = 0, pd_max = 0;
  uint32_t pd_even = 0xffffffffu;      // post dividers above this are made even
  uint32_t reference_divider = 0;      // R6xx: the divider in UPLL_REF_DIV; elsewhere 0 (not part of the search)
  bool fb_bit0 = false;                // RV770 class: bit 0 of the feedback divider is set after the search
};
// The parameters of the chip's class (R6xx with RS780/RS880, RV770 class, Evergreen to Southern Islands, also the SI VCE PLL).
// `spll_reference` is the SPLL reference frequency (R6xx: a 100 MHz reference selects divider 34). False for chips without UVD or
// Sea Islands (whose UVD clocks come from the ATOM divider table).
[[nodiscard]] bool upll_parameters(const AmdRadeonChip& chip, uint32_t spll_reference, UpllParameters* out);
struct UpllDividers {
  uint32_t feedback = 0, vclk_divider = 0, dclk_divider = 0;
};
// The divider search for VCLK and DCLK (both non-zero) from `reference`. False if nothing fits.
[[nodiscard]] bool upll_dividers(uint32_t vclk, uint32_t dclk, uint32_t reference, const UpllParameters& parameters, UpllDividers* out);
// CG_UPLL_FUNC_CNTL of the chip, as section 13.1 gives it: 0x7e0 on R6xx, 0x718 on RV770 up to Cayman. False elsewhere (Aruba and later
// put it elsewhere: the family document gives it, and the handshake below takes any offset).
[[nodiscard]] bool upll_func_cntl_register(const AmdRadeonChip& chip, uint32_t* reg);
// The control-request handshake after a divider change: clear bit 3, 10 ms, set bit 3, poll both acknowledges up to 100 x 10 ms, clear
// bit 3. False on time-out (bit 3 is still cleared).
[[nodiscard]] bool upll_control_request(AmdRadeonRegisterAccess& access, uint32_t func_cntl);

// --- Clock gating (13.1).
// Dynamic clock mode (Southern and Sea Islands): hardware control (the driver's choice) or software control.
void uvd_set_dcm(AmdRadeonRegisterAccess& access, bool software_control);
// Medium-grain gating: Southern Islands with UVD (through the SMC pair as well), Sea Islands; Evergreen and Northern Islands only
// ungate (UVD_CGC_GATE = 0, whatever `enable` says). Unsupported elsewhere.
[[nodiscard]] UvdStatus uvd_clock_gating(AmdRadeonRegisterAccess& access, bool enable);
// Southern Islands enables UVD gating before the other internal clock gating; Sea Islands after it.
inline bool uvd_gating_before_internal(const AmdRadeonChip& chip) { return chip.before(Family::Bonaire); }

}  // namespace hardware::amd_radeon
