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

// The SDMA 5.2 engines of GC 10.3 (docs/Hardware/AMD/Navi2x.md 10.3, 5.2, 4.1; the stop, reset and preemption steps of Navi1x.md 10.8,
// which 10.3 keeps): the start of up to four instances (soft-reset pulse, un-halt, context switching with the phase quanta, the eleven
// ring steps with LLC_NOALLOC in SDMA0_UTCL1_PAGE), the kernel ring's submission (write-pointer slot and the 64-bit doorbell, the Van
// Gogh write-pointer workaround with its GFXOFF hold), the ring test, the stop and the per-instance reset, preemption, and the SDMA queue
// MQD of Navi2x.Packets.md 3.2.
//
// The firmware is loaded by the PSP (8; the direct path of Navi1x.md 10.8 is item C10 of the status file). The NBIO doorbell range of an
// instance and the GFXOFF vote are the platform's (ISdmaPlatform): the NBIO classes of the unit and, for GFXOFF, the SMU path (D2).
//
// One mutex per instance serializes its submissions, its idle check and its reset; start() and stop() are called with no submission in
// flight (bring-up, suspend).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xGfx.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xIdentify.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xSdmaWriter.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/CacheLine.hpp"

namespace hardware::amd_navi2x {

inline constexpr uint32_t kSdmaMaxInstances = 4;
// 4.1: the 64-bit doorbell numbers of the SDMA instances; the 32-bit slot index is twice the number.
inline constexpr uint32_t kSdmaDoorbellNumbers[kSdmaMaxInstances] = {0x100, 0x10A, 0x114, 0x11E};
constexpr uint32_t sdma_doorbell_slot(uint32_t instance) { return kSdmaDoorbellNumbers[instance & 3] * 2; }
inline constexpr uint32_t kSdmaDoorbellRangeSize = 20;    // Navi1x.md 10.8: BIF_SDMAn_DOORBELL_RANGE SIZE
inline constexpr uint32_t kSdmaPhaseQuantumDefault = 32;  // Navi1x.md 10.8: VALUE 32, UNIT 0
inline constexpr uint32_t kSdmaUtcl1PageKeepMask = 0x00FF0FFF;   // 10.3 step 10
inline constexpr uint32_t kSdmaRingTestOld = 0xCAFEDEAD, kSdmaRingTestNew = 0xDEADBEEF;
inline constexpr uint32_t kSdmaRingMinWords = 64;          // 256 bytes: RB_BASE holds the address >> 8
inline constexpr uint32_t kSdmaRingMaxWords = 1u << 24;
inline constexpr uint32_t kSdmaStatus1IdleMask = 0x3FF;    // Navi1x.md 10.8: the frozen fallback check
inline constexpr uint32_t kSdmaMqdRptrWritebackTimer = 6;  // 10.3 SDMA MQD

enum class SdmaStatus : uint8_t {
  kOk,
  kBadArgument,   // a ring, slot or instance the hardware cannot take
  kNoInstance,    // the chip has no such instance
  kDeviceLost,    // a register read all-ones
  kTimeout,       // the ring test, freeze or preemption did not complete within 100 ms
  kRingFull,      // the submission does not fit the free part of the ring
  kWriterFailed,  // a packet of the submission was refused
  kPlatform,      // the platform refused the NBIO doorbell range
  kNotRunning,    // the instance was not started
};
const char* sdma_status_name(SdmaStatus status);

// The memory of one instance's kernel ring. The CPU views and the GPU addresses describe the same memory.
struct SdmaRingMemory {
  ArrayView<uint32_t> ring;        // a power of two of 64 to 2^24 words
  uint64_t ring_gpu = 0;           // 256-byte aligned
  ArrayView<uint32_t> rptr_slot;   // 2 words: the 64-bit read pointer in bytes (written back by the engine)
  uint64_t rptr_gpu = 0;           // 4-byte aligned
  ArrayView<uint32_t> wptr_slot;   // 2 words: the 64-bit write pointer in bytes (polled by the F32)
  uint64_t wptr_gpu = 0;           // 4-byte aligned
};

// What belongs to other blocks: the NBIO doorbell range of an instance (7.2), and on Van Gogh the GFXOFF vote (10.3; the SMU's).
class ISdmaPlatform {
 public:
  [[nodiscard]] virtual bool set_sdma_doorbell_range(uint32_t instance, uint32_t slot, uint32_t size) = 0;
  // allow = false: keep the graphics core out of GFXOFF until a matching allow.
  virtual void set_gfxoff_allowed(bool allow) = 0;

 protected:
  constexpr ISdmaPlatform() = default;
  ~ISdmaPlatform() = default;
};

struct SdmaStartConfig {
  bool virtual_function = false;
  // Phase quanta (Navi1x.md 10.8): a quantum in thousands of clocks, 0 leaves the phase registers alone.
  uint32_t phase_quantum = kSdmaPhaseQuantumDefault;
};

// The VALUE / UNIT pair of a phase quantum (Navi1x.md 10.8): VALUE = quantum, halved with UNIT incremented until it fits 16 bits;
// a request beyond the largest UNIT gives the largest pair.
uint32_t sdma_phase_quantum_value(uint32_t quantum);

// Navi2x.Packets.md 3.2 and 10.3: the SDMA queue MQD of a user-mode or KFD queue.
struct SdmaMqdInput {
  uint64_t ring_gpu = 0;       // 256-byte aligned
  uint32_t ring_bytes = 0;     // a power of two, 256 bytes to 2^26
  uint64_t rptr_gpu = 0;       // 4-byte aligned
  uint64_t wptr_poll_gpu = 0;  // 4-byte aligned
  uint32_t doorbell_slot = 0;  // 32-bit slot index
  uint32_t engine = 0;         // SDMA instance
  uint32_t queue = 0;          // queue of the instance
};
[[nodiscard]] bool build_sdma_mqd(const SdmaMqdInput& input, ArrayView<uint32_t> mqd);

class AmdNavi2xSdma {
 public:
  // `doorbells` is BAR 2 (64-bit doorbell writes at slot * 4); it may be null only when no submission is made.
  AmdNavi2xSdma(AmdNavi2xGfx& gfx, const Navi2xIdentity& id, ISdmaPlatform& platform, driver::IRegisterSpace* doorbells)
      : gfx_(gfx), id_(id), platform_(platform), doorbells_(doorbells) {}
  AmdNavi2xSdma(const AmdNavi2xSdma&) = delete;
  AmdNavi2xSdma& operator=(const AmdNavi2xSdma&) = delete;

  uint32_t instances() const { return id_.sdma_instances < kSdmaMaxInstances ? id_.sdma_instances : kSdmaMaxInstances; }
  // 10.3: SDMA 5.2.1 (Van Gogh) needs the direct write-pointer write and the GFXOFF hold.
  bool van_gogh_workaround() const { return id_.sdma.major == 5 && id_.sdma.minor == 2 && id_.sdma.revision == 1; }
  // The dword index of an SDMA register (segment 0 offset) for an instance.
  [[nodiscard]] bool word(uint32_t instance, const reg::Reg& r, uint32_t* out) const;

  // 10.3 start of every instance, one ring each (`rings` has one entry per instance). Every ring is checked before the first write.
  [[nodiscard]] SdmaStatus start(ArrayView<const SdmaRingMemory> rings, const SdmaStartConfig& config);
  // Navi1x.md 10.8 stop of every running instance: rings and IBs off, F32 halted, context switching off.
  void stop();
  bool running(uint32_t instance) const { return instance < kSdmaMaxInstances && state_[instance].running; }

  // A submission: `emit(writer)` writes packets at the write pointer (kernel cache policy); then the ring is padded to 16 words and
  // committed. Nothing is committed when the writer failed or the ring has no room.
  template <class Emit>
  [[nodiscard]] SdmaStatus submit(uint32_t instance, Emit&& emit) {
    if (instance >= kSdmaMaxInstances || !state_[instance].running || doorbells_ == nullptr) [[unlikely]] return SdmaStatus::kNotRunning;
    kernel::ScopedMutex guard(state_[instance].lock);
    const SdmaRingMemory& m = state_[instance].memory;
    AmdNavi2xSdmaWriter writer(m.ring, words_of(state_[instance].wptr_bytes), free_words(instance), SdmaCachePolicy::kernel());
    emit(writer);
    writer.pad_ring();
    if (!writer.ok()) [[unlikely]] return SdmaStatus::kWriterFailed;
    return commit_locked(instance, writer.written());
  }
  // The engine's read pointer (bytes, from the write-back slot) and the committed write pointer.
  uint64_t read_pointer(uint32_t instance) const;
  uint64_t write_pointer(uint32_t instance) const { return instance < kSdmaMaxInstances ? state_[instance].wptr_bytes : 0; }
  // Called when the instance's trap came (fence interrupt): on Van Gogh, when the ring is idle, the GFXOFF hold is given back.
  void on_trap(uint32_t instance);
  // Navi1x.md 14.4: SDMA0_CNTL.TRAP_ENABLE of the instance (the fence interrupt, source 224). False for an instance the chip lacks.
  [[nodiscard]] bool set_trap_interrupt(uint32_t instance, bool enable);
  bool gfxoff_held(uint32_t instance) const { return instance < kSdmaMaxInstances && state_[instance].gfxoff_held; }

  // 10.3 step 5: writes 0xCAFEDEAD to `slot`, submits a WRITE of 0xDEADBEEF to `slot_gpu`, polls (1 us, 100 ms).
  [[nodiscard]] SdmaStatus ring_test(uint32_t instance, ArrayView<uint32_t> slot, uint64_t slot_gpu);
  // Navi1x.md 10.8 preemption: a trailing fence of `sequence` to the slot, SDMA0_GFX_PREEMPT = 1, poll the slot, PREEMPT = 0.
  [[nodiscard]] SdmaStatus preempt(uint32_t instance, ArrayView<uint32_t> fence_slot, uint64_t fence_gpu, uint32_t sequence);
  // Navi1x.md 10.8 reset of one instance: ring off, freeze (FROZEN or the STATUS1 fallback), halt, UTC L1 off, soft-reset pulse, unfreeze,
  // and the start again with the read and write pointers both at the current write pointer (the ring resumes empty; the caller
  // re-submits what had not completed).
  [[nodiscard]] SdmaStatus reset_instance(uint32_t instance, const SdmaStartConfig& config);

 private:
  // Each instance is submitted to from its own thread: its state gets its own line.
  struct alignas(kCacheLineBytes) InstanceState {
    kernel::Mutex lock;
    SdmaRingMemory memory;
    uint64_t wptr_bytes = 0;
    bool running = false;
    bool gfxoff_held = false;
  };

  static uint32_t words_of(uint64_t bytes) { return static_cast<uint32_t>(bytes >> 2); }
  uint32_t free_words(uint32_t instance) const;
  [[nodiscard]] SdmaStatus commit_locked(uint32_t instance, uint32_t words);
  [[nodiscard]] static bool ring_valid(const SdmaRingMemory& m);
  void pulse_soft_reset(uint32_t instance);
  uint32_t read(uint32_t instance, const reg::Reg& r);
  void write(uint32_t instance, const reg::Reg& r, uint32_t value);
  void update(uint32_t instance, const reg::Reg& r, const reg::Field& f, uint32_t value);
  [[nodiscard]] SdmaStatus start_ring(uint32_t instance, const SdmaRingMemory& m, uint64_t pointer_bytes, const SdmaStartConfig& config);
  [[nodiscard]] bool poll_slot(ArrayView<uint32_t> slot, uint32_t expected);

  AmdNavi2xGfx& gfx_;
  const Navi2xIdentity& id_;
  ISdmaPlatform& platform_;
  driver::IRegisterSpace* doorbells_;
  InstanceState state_[kSdmaMaxInstances];
};

}  // namespace hardware::amd_navi2x
