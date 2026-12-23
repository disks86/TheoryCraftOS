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
// The SDMA engines of a GFX8 chip (docs/Hardware/AMD/VolcanicIslandsPolaris.md 13.1, 13.2, 7.5, 7.8 "SDMA 2.4", 14.2 sources 224 and
// 247, 15.6): the kernel ("GFX") ring of each engine, its memory, submission with the 16-dword padding, the three ways the write pointer
// is published (doorbell; the SDMA0_GFX_RB_WPTR register on Topaz; the polled shadow under SR-IOV), fences with the trap interrupt, the
// ring and IB tests; and the engine control: golden tables, ring programming in the SDMA 3 and SDMA 2.4 forms, un-halt, context switching
// with the phase quantum, stop, trap enable, soft reset and the busy bits.
//
// Threads: a ring's submissions are serialized by its mutex (a submission waiting for room keeps it and may sleep: never call from an
// interrupt routine); fence reads are lock-free. The engine control (start, stop, reset) runs in one thread at a time, while no submission
// is in progress.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisAccess.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisGartBuffer.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisIh.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisSdmaPackets.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::amd_polaris {

inline constexpr uint32_t kSdmaMaxEngines = 2;
inline constexpr uint32_t kSdmaEngineStride = 0x200;           // SDMA1 registers = SDMA0 dword index + 0x200 (13.1)
inline constexpr uint64_t kSdmaRingBytes = 256 * 1024;         // the unit's choice: the document gives no size (status file)
inline constexpr uint64_t kSdmaRingMinBytes = 4096, kSdmaRingMaxBytes = 1u << 20;
inline constexpr uint32_t kSdmaDefaultPhaseQuantum = 32;       // sdma_phase_quantum, in 1K clocks (13.2 step 4)
inline constexpr uint32_t kSdmaResetDelayUs = 50;              // 13.2 soft reset
inline constexpr uint32_t kSdmaStagingDwords = 1024;           // the largest submission one call may build

// SDMA0 register `sdma0_index` of `engine`.
inline constexpr uint32_t sdma_register(uint32_t engine, uint32_t sdma0_index) { return sdma0_index + engine * kSdmaEngineStride; }
// The engine's doorbell slot: 0x1E0, 0x1E1.
inline constexpr uint32_t sdma_doorbell(uint32_t engine) { return engine == 0 ? reg::kDoorbellSdmaEngine0 : reg::kDoorbellSdmaEngine1; }
// 13.2 step 4: the SDMA0_PHASE0/1_QUANTUM value for `quantum` (1K clocks): VALUE halved, rounding up, and UNIT incremented until VALUE fits
// its 16 bits; 0 for 0 (no time slice). A quantum that needs a UNIT above 15 takes VALUE 0xFFFF and UNIT 15 (status file).
uint32_t sdma_phase_quantum(uint32_t quantum);
// SRBM_SOFT_RESET bit of an engine: SOFT_RESET_SDMA, SOFT_RESET_SDMA1.
uint32_t sdma_soft_reset_bit(uint32_t engine);
// SRBM_STATUS2 busy bit of an engine: SDMA_BUSY, SDMA1_BUSY.
uint32_t sdma_busy_bit(uint32_t engine);

// How the write pointer reaches the engine.
enum class SdmaPublish : uint8_t {
  Doorbell,   // SDMA 3: a 32-bit write of the byte offset to the engine's doorbell
  Register,   // Topaz SDMA 2.4: SDMA0_GFX_RB_WPTR = byte offset
  Polled,     // SR-IOV: the byte offset in the write-pointer shadow, which the engine polls
};
SdmaPublish sdma_publish_mode(const ChipInfo& info, bool sriov);

enum class SdmaStatus : uint8_t {
  Done,
  BadArgument,     // a ring that is not a power of two in range, an unaligned address, a short write-back page, no doorbell BAR
  NotRunning,      // the ring was not started (or was stopped or reset)
  RingFull,        // the engine did not free room within usec_timeout
  TooLong,         // the commands (with padding and fence) do not fit the staging area or the ring
  BuildFailed,     // the caller's builder returned false or overran the writer
  Timeout,         // a test or a fence wait ran out
  WrongValue,      // the test slot holds something else after the fence signalled
};
const char* sdma_status_name(SdmaStatus status);

// The write-back page of a ring (one 4 KiB page): the read pointer the engine writes back, the write-pointer shadow it polls under SR-IOV,
// the fence the ring's FENCE packets write, and the slot the ring and IB tests write.
inline constexpr uint64_t kSdmaWbRptr = 0, kSdmaWbWptr = 8, kSdmaWbFence = 16, kSdmaWbTest = 24, kSdmaWbBytes = 32;

struct SdmaRingConfig {
  ByteView ring;                  // CPU view (a power of two, kSdmaRingMinBytes..kSdmaRingMaxBytes)
  uint64_t ring_address = 0;      // its GPU address (256-byte aligned, 40 bits)
  ByteView writeback;             // CPU view of the write-back page (at least kSdmaWbBytes)
  uint64_t writeback_address = 0; // its GPU address (8-byte aligned)
};
[[nodiscard]] bool sdma_ring_config_valid(const SdmaRingConfig& config);

// The ring and its write-back page in one block mapped into the GART (10.1: VMID 0).
class AmdPolarisSdmaRingMemory {
 public:
  [[nodiscard]] VmResult allocate(allocators::IAllocator& allocator, AmdPolarisGart& gart, uint64_t ring_bytes = kSdmaRingBytes);
  void release() {
    buffer_.release();
    config_ = SdmaRingConfig{};
  }
  const SdmaRingConfig& config() const { return config_; }

 private:
  AmdPolarisGartBuffer buffer_;
  SdmaRingConfig config_;
};

// The kernel ring of one engine.
class AmdPolarisSdmaRing {
 public:
  AmdPolarisSdmaRing(AmdPolarisAccess& access, driver::IRegisterSpace* doorbells, uint32_t engine)
      : access_(access), doorbells_(doorbells), engine_(engine) {}
  AmdPolarisSdmaRing(const AmdPolarisSdmaRing&) = delete;
  AmdPolarisSdmaRing& operator=(const AmdPolarisSdmaRing&) = delete;

  uint32_t engine() const { return engine_; }
  bool running() const { return __atomic_load_n(&running_, __ATOMIC_ACQUIRE); }
  const SdmaConfig& packets() const { return packets_; }
  const SdmaRingConfig& config() const { return config_; }
  SdmaPublish publish_mode() const { return publish_; }

  // The engine control's part: the memory, the packet configuration and the publish mode, pointers at 0 (13.2 step 2.5). Not running yet.
  void attach(const SdmaRingConfig& config, const SdmaConfig& packets, SdmaPublish publish);
  void set_running(bool running) { __atomic_store_n(&running_, running, __ATOMIC_RELEASE); }

  // One submission: `build(writer, position)` writes packets into a staging writer (position: the ring dword index its first word lands
  // on), then, with `fence` set, a FENCE of the next sequence and a TRAP; then NOP padding to 16 dwords; then the words are copied into
  // the ring and the write pointer published. Waits up to usec_timeout for room. `sequence` receives the fence's sequence. Nothing reaches
  // the ring unless everything fits.
  template <class Build>
  [[nodiscard]] SdmaStatus submit(Build&& build, bool fence = false, uint32_t* sequence = nullptr) {
    kernel::ScopedMutex guard(mutex_);
    if (!running()) [[unlikely]] return SdmaStatus::NotRunning;
    AmdPolarisCommandWriter writer(ArrayView<uint32_t>(staging_, kSdmaStagingDwords));
    if (!build(writer, uint64_t{wptr_}) || !writer.ok()) [[unlikely]] return SdmaStatus::BuildFailed;
    return finish_locked(writer, fence, sequence);
  }

  // The read pointer (dword index) from the write-back slot, the driver's write pointer, and the room between them.
  uint32_t read_pointer() const;
  uint32_t write_pointer() const { return __atomic_load_n(&wptr_, __ATOMIC_ACQUIRE); }
  uint32_t free_dwords() const;
  // What the engine holds as write pointer: SDMA0_GFX_RB_WPTR >> 2 (7.8: read back from the register on Topaz), or the shadow under SR-IOV.
  uint32_t hardware_write_pointer();

  // Fences: the last sequence emitted, the value the engine wrote, and the waits (usec_timeout by default).
  uint32_t last_sequence() const { return __atomic_load_n(&sequence_, __ATOMIC_ACQUIRE); }
  uint32_t fence_value() const;
  bool fence_signaled(uint32_t sequence) const { return static_cast<int32_t>(fence_value() - sequence) >= 0; }
  [[nodiscard]] bool wait_fence(uint32_t sequence, uint64_t timeout_us = kUsecTimeout);
  // Source 224 for this engine: the fence value is taken and the trap counted.
  void on_trap();
  uint64_t traps() const { return __atomic_load_n(&traps_, __ATOMIC_RELAXED); }
  uint32_t signaled_at_last_trap() const { return __atomic_load_n(&trap_value_, __ATOMIC_ACQUIRE); }

  // 13.2 step 5: the test slot = 0xCAFEDEAD, WRITE LINEAR of 0xDEADBEEF to it, poll up to usec_timeout.
  [[nodiscard]] SdmaStatus ring_test();
  // 10.8 with SDMA packets: an IB (`ib`, 32-byte aligned GPU address `ib_address`, at least 8 dwords) holding WRITE LINEAR of 0xDEADBEEF to
  // the test slot preset to 0xCAFEDEAD, padded to 8 dwords; run from the ring with VMID 0 and a fence; wait for the fence, compare.
  [[nodiscard]] SdmaStatus ib_test(ByteView ib, uint64_t ib_address, uint64_t timeout_us = kUsecTimeout);

 private:
  [[nodiscard]] SdmaStatus finish_locked(AmdPolarisCommandWriter& writer, bool fence, uint32_t* sequence);
  [[nodiscard]] bool wait_room_locked(uint32_t needed);
  void copy_into_ring_locked(ArrayView<const uint32_t> words);
  void publish_locked();

  AmdPolarisAccess& access_;
  driver::IRegisterSpace* doorbells_;
  uint32_t engine_;
  SdmaRingConfig config_;
  SdmaConfig packets_;
  SdmaPublish publish_ = SdmaPublish::Doorbell;
  uint32_t mask_ = 0;          // ring dwords - 1
  uint32_t wptr_ = 0;          // dword index of the next word
  uint32_t sequence_ = 0;      // last fence sequence emitted
  bool running_ = false;
  uint64_t traps_ = 0;
  uint32_t trap_value_ = 0;
  kernel::Mutex mutex_;
  uint32_t staging_[kSdmaStagingDwords] = {};
};

struct SdmaOptions {
  bool sriov = false;                                // 13.5 virtual function (Tonga, Fiji)
  uint32_t phase_quantum = kSdmaDefaultPhaseQuantum; // 0: no time slice
  uint32_t feature_version[kSdmaMaxEngines] = {};    // sdma v1 ucode_feature_version of each engine's image (burst NOP at 20)
};

class AmdPolarisSdma {
 public:
  // `doorbells`: the doorbell BAR (may be null only on Topaz or under SR-IOV).
  AmdPolarisSdma(AmdPolarisAccess& access, driver::IRegisterSpace* doorbells);
  AmdPolarisSdma(const AmdPolarisSdma&) = delete;
  AmdPolarisSdma& operator=(const AmdPolarisSdma&) = delete;

  uint32_t engines() const { return access_.info().sdma_engines; }
  AmdPolarisSdmaRing& ring(uint32_t engine) { return engine == 0 ? ring0_ : ring1_; }
  bool sdma24() const { return access_.info().sdma.major < 3; }

  // 13.2 step 1 (and the SDMA 2.4 tables on Topaz).
  void apply_golden();
  // SDMA0_F32_CNTL.HALT of one engine.
  void halt(uint32_t engine, bool halted);
  // 13.2 step 2 for one engine (halted), in the SDMA 3 form or the 7.8 SDMA 2.4 form. BadArgument (nothing written) for a bad
  // configuration, an engine the chip lacks, or a doorbell publish without a doorbell BAR.
  [[nodiscard]] SdmaStatus program(uint32_t engine, const SdmaRingConfig& config, const SdmaOptions& options);
  // 13.2 step 4 (SDMA 3 only): AUTO_CTXSW_ENABLE, ATC_L1_ENABLE, and the phase quanta when options.phase_quantum is not 0.
  void enable_context_switch(const SdmaOptions& options);
  // The whole of 13.2 (7.8 on Topaz): golden tables, stop, program every engine, un-halt, context switching, a ring test per engine.
  // `rings` holds one configuration per engine. On a failure every engine is stopped again.
  [[nodiscard]] SdmaStatus start(ArrayView<const SdmaRingConfig> rings, const SdmaOptions& options);
  // 13.2 "Stop": RB_ENABLE and IB_ENABLE cleared, then HALT, on each engine; the rings stop taking submissions.
  void stop();
  // 13.2: SDMA0_CNTL.TRAP_ENABLE on each engine.
  void set_trap_interrupt(bool enable);
  // 13.2 soft reset of the engines in `engine_mask` (bit n = engine n): halt, set the reset bits, read back, 50 us, clear, read back,
  // 50 us. The rings of those engines stop; start() brings them back.
  void soft_reset(uint32_t engine_mask);
  // SRBM_STATUS2.SDMA_BUSY / SDMA1_BUSY.
  bool busy(uint32_t engine);
  // 15.6: an engine is not idle when SDMAn_STATUS_REG.IDLE is clear or its busy bit is set.
  bool idle(uint32_t engine);

  // Sources 224 (trap: the ring of ring ID bits 1:0 takes its fence) and 247 (privileged register write: counted).
  [[nodiscard]] bool attach_interrupts(AmdPolarisIhSources& sources);
  void detach_interrupts(AmdPolarisIhSources& sources);
  void handle(const IhEntry& entry);
  uint64_t illegal_register_writes() const { return __atomic_load_n(&illegal_writes_, __ATOMIC_RELAXED); }

 private:
  static void on_interrupt(void* context, const IhEntry& entry) { static_cast<AmdPolarisSdma*>(context)->handle(entry); }

  AmdPolarisAccess& access_;
  driver::IRegisterSpace* doorbells_;
  AmdPolarisSdmaRing ring0_, ring1_;
  IhHandler handler_{&AmdPolarisSdma::on_interrupt, this};
  uint64_t illegal_writes_ = 0;
};

}  // namespace hardware::amd_polaris
