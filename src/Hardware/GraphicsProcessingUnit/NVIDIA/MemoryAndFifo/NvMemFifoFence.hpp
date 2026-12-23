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

// Fences of every generation (docs/Hardware/Nvidia/MemoryAndFifo.md 10.8 and 10.9): a 32-bit sequence number per channel that the GPU
// writes when it reaches a point in the channel's command stream and the CPU reads back.
//
//   NV04/NV05   software method 0x0150 on subchannel 1, bound to the driver's software object (handle 0x006e); PFIFO's CACHE_ERROR
//               handler hands the method to NvMemFifoSoftwareFence, which keeps the value.
//   NV10-NV1x   SET_REFERENCE; read at USERD +0x48. No cross-channel wait.
//   NV17-NV50   SET_REFERENCE; read at USERD +0x48. Cross-channel waits through DMA-object semaphores on a shared 4 KiB buffer
//               (NvMemFifoSemaphoreSync).
//   G84-GT21x   SET_CONTEXT_DMA_SEMAPHORE (the VM DMA object), SEMAPHOREA-D RELEASE at the channel's fence slot, NON_STALL_INTERRUPT;
//               waits: SEMAPHOREA-D ACQ_GEQ.
//   GF100-GP10x SEMAPHOREA-D RELEASE with WFI (bit 20 = 0) and the 16-byte "long" release (payload, 0, PTIMER), NON_STALL_INTERRUPT;
//               waits: ACQ_GEQ with ACQUIRE_SWITCH.
//   GV100+      SEM_EXECUTE RELEASE with RELEASE_WFI (bit 20 = 1), 32-bit; MEM_OP membar; NON_STALL_INTERRUPT; waits: SEM_EXECUTE
//               ACQ_CIRC_GEQ with ACQUIRE_SWITCH_TSG (not on Blackwell, whose class keeps only ACQUIRE/RELEASE: refused).
//
// G84 and later keep the slots in one buffer of 16 bytes per channel, mapped into every channel's address space; channel c's slot is at
// 16 x (runlist channel base + c). The CPU reads it through an IRegisterSpace over the buffer (BAR1, or system memory). Sequence numbers
// wrap: a fence has passed when (int32_t)(current - sequence) >= 0. Not synchronized except NvMemFifoSoftwareFence: the channel's owner
// serializes emits.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoChannel.hpp"   // kNvmfUserdReference (USERD +0x48, REF_CNT)
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoMmu.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoPageFormat.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoPush.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::nv_memfifo {

inline constexpr uint32_t kNvmfFenceSoftwareSubchannel = 1;
inline constexpr uint32_t kNvmfFenceSoftwareHandle = 0x006e;    // the driver's software object; reported to userspace as class 0x506e
inline constexpr uint32_t kNvmfFenceSoftwareClass = 0x506e;
inline constexpr uint32_t kNvmfFenceSoftwareMethod = 0x0150;
inline constexpr uint32_t kNvmfFenceSlotBytes = 16;
inline constexpr uint32_t kNvmfFenceSlotTimestamp = 0x08;       // the long release's 64-bit PTIMER time
inline constexpr uint32_t kNvmfSemaphoreBufferBytes = 4096;     // NV17-NV50 cross-channel semaphore buffer

enum class NvMemFifoFenceEmit : uint8_t {
  None,             // unknown chip
  SoftwareMethod,   // NV04/NV05
  Reference,        // NV10-NV50
  Semaphore,        // G84-GT21x: SET_CONTEXT_DMA_SEMAPHORE + SEMAPHOREA-D
  LongSemaphore,    // GF100-GP10x: SEMAPHOREA-D, WFI, 16-byte release
  SemExecute,       // GV100+
};
enum class NvMemFifoFenceRead : uint8_t { None, SoftwareObject, Userd, Slot };
enum class NvMemFifoFenceSync : uint8_t {
  None,               // NV04-NV1x, and Blackwell (no circular compare in its class)
  DmaSemaphore,       // NV17-NV50: NvMemFifoSemaphoreSync
  SemaphoreGeq,       // G84-GT21x: ACQ_GEQ; GF100-GP10x: ACQ_GEQ | ACQUIRE_SWITCH
  SemExecuteCircGeq,  // GV100-GH100: ACQ_CIRC_GEQ | ACQUIRE_SWITCH_TSG
};

struct NvMemFifoFenceScheme {
  NvMemFifoFenceEmit emit = NvMemFifoFenceEmit::None;
  NvMemFifoFenceRead read = NvMemFifoFenceRead::None;
  NvMemFifoFenceSync sync = NvMemFifoFenceSync::None;
  bool non_stall_interrupt = false;   // the emit ends with NON_STALL_INTERRUPT (G84+)
  bool membar = false;                // the emit has a MEM_OP membar after the release (GV100+)
};
NvMemFifoFenceScheme nvmf_fence_scheme(const NvMemFifoChip& chip);

// Where the G84+ slot buffer lives: VRAM, or coherent system memory (uncached) on chips without VRAM.
NvMemFifoAperture nvmf_fence_buffer_aperture(const NvMemFifoChip& chip);
// 16 bytes x `total_channels`. Empty for zero channels.
[[nodiscard]] Optional<uint64_t> nvmf_fence_buffer_bytes(uint32_t total_channels);
// The byte offset of a channel's slot: 16 x (runlist channel base + channel). Empty when it lies past `total_channels`.
[[nodiscard]] Optional<uint64_t> nvmf_fence_slot_offset(uint32_t total_channels, uint32_t channel_base, uint32_t channel);

// Whether `current` (what the GPU last wrote) has reached `sequence`, with wrap-around.
constexpr bool nvmf_fence_passed(uint32_t current, uint32_t sequence) { return static_cast<int32_t>(current - sequence) >= 0; }

// What a channel needs for its fences.
struct NvMemFifoFenceChannel {
  uint32_t subchannel = 0;      // any subchannel for host methods (NV04/NV05: always kNvmfFenceSoftwareSubchannel)
  uint64_t slot_va = 0;         // G84+: the GPU virtual address of this channel's slot (4-byte aligned, below the class's limit)
  uint32_t vm_dma_handle = 0;   // G84-GT21x: the handle of the channel's VM DMA object (SET_CONTEXT_DMA_SEMAPHORE)
  bool system_membar = true;    // GV100+: SYS_MEMBAR (the CPU reads the slot through a BAR or from system memory) or MEMBAR
};

enum class NvMemFifoFenceResult : uint8_t { Ok, NoRoom, BadArgument, Unsupported };
const char* nvmf_fence_result_name(NvMemFifoFenceResult result);

// The words emitted once when the channel is created: NV04/NV05 bind the software object to subchannel 1 (SET_OBJECT 0x006e); the other
// generations need nothing (Ok, no words).
[[nodiscard]] NvMemFifoFenceResult nvmf_fence_channel_init(const NvMemFifoChip& chip, NvMemFifoPushWriter& push, const NvMemFifoFenceChannel& channel);
// Appends the fence that writes `sequence` (10.9). Either every word of it is appended, or none (NoRoom when the writer is too full; the
// writer is not marked failed then).
[[nodiscard]] NvMemFifoFenceResult nvmf_fence_emit(const NvMemFifoChip& chip, NvMemFifoPushWriter& push, const NvMemFifoFenceChannel& channel,
                                                   uint32_t sequence);
// Appends a wait (on the waiting channel's pushbuffer) until the fence slot at `other_slot_va` has reached `sequence`: G84 and later. The
// G84 form also sets the waiting channel's semaphore DMA object to `channel.vm_dma_handle`. Unsupported where the scheme has no such wait
// (NV17-NV50 use NvMemFifoSemaphoreSync; NV04-NV1x and Blackwell have none).
[[nodiscard]] NvMemFifoFenceResult nvmf_fence_sync(const NvMemFifoChip& chip, NvMemFifoPushWriter& push, const NvMemFifoFenceChannel& channel,
                                                   uint64_t other_slot_va, uint32_t sequence);

// NV04/NV05: the software object's sequence, written by PFIFO's CACHE_ERROR handler (interrupt context) and read by fence waiters, so
// its value is an atomic word.
class NvMemFifoSoftwareFence {
 public:
  // A method that reached CACHE_ERROR on a subchannel bound to the software object. True when it was the fence method (the value is
  // kept); false for any other method, which the caller treats as an illegal method.
  [[nodiscard]] bool method(uint32_t method, uint32_t data);
  uint32_t current() const { return __atomic_load_n(&value_, __ATOMIC_ACQUIRE); }
  void reset(uint32_t value) { __atomic_store_n(&value_, value, __ATOMIC_RELEASE); }

 private:
  uint32_t value_ = 0;
};

// Reads a channel's fence the way its scheme says. The spaces are not owned.
class NvMemFifoFenceReader {
 public:
  // NV04/NV05.
  static NvMemFifoFenceReader software(const NvMemFifoSoftwareFence& fence);
  // NV10-NV50: the channel's USERD (+0x48).
  static NvMemFifoFenceReader userd(driver::IRegisterSpace& userd);
  // G84+: the slot buffer and the channel's slot offset in it.
  static NvMemFifoFenceReader slot(driver::IRegisterSpace& buffer, uint64_t slot_offset);

  // When given, a value of all-ones is checked against PMC_BOOT_0 (BAR0 +0): a device that fell off the bus reads all-ones there too.
  void set_presence_check(driver::IRegisterSpace* bar0) { bar0_ = bar0; }

  // The current sequence; empty when the device is gone or the reader is not set up.
  [[nodiscard]] Optional<uint32_t> current() const;
  // GF100-GP10x long release: the PTIMER time written beside the payload. Empty for other readers.
  [[nodiscard]] Optional<uint64_t> timestamp() const;
  // Polls until `sequence` has passed: Ok, Timeout after `timeout_us`, NoDevice when the device reads as gone, BadArgument when not set up.
  // Sleeps between polls, so not in an interrupt handler or under a spin lock.
  [[nodiscard]] NvMemFifoWait wait(driver::ITimeSource& time, uint32_t sequence, uint64_t timeout_us) const;

 private:
  NvMemFifoFenceRead kind_ = NvMemFifoFenceRead::None;
  const NvMemFifoSoftwareFence* software_ = nullptr;
  driver::IRegisterSpace* space_ = nullptr;
  uint64_t offset_ = 0;
  driver::IRegisterSpace* bar0_ = nullptr;
};

// NV17-NV50 cross-channel waits (10.9): one 32-bit word in a shared 4 KiB VRAM buffer, reached by both channels through a DMA object
// (`dma_handle` in each channel's RAMHT) at `offset`. Each wait advances the word by 2: the channel waited on acquires v and releases
// v + 1 when it gets there; the waiting channel acquires v + 1 and releases v + 2. Every wait between any two channels goes through the
// same object, in the order the waits are made. Not synchronized: the owner serializes.
class NvMemFifoSemaphoreSync {
 public:
  // `word` is the CPU's view of the semaphore word (written 0 here). False for a chip without DMA-object semaphores, a misaligned or
  // out-of-range offset (12 bits before NV50, 16 bits on NV50), or a view shorter than 4 bytes.
  [[nodiscard]] bool initialize(const NvMemFifoChip& chip, ByteView word, uint32_t dma_handle, uint32_t offset);
  // Appends the two pairs. Both writers get their words or neither does (NoRoom); the value advances only on Ok.
  [[nodiscard]] NvMemFifoFenceResult sync(NvMemFifoPushWriter& waited_on, uint32_t waited_on_subchannel, NvMemFifoPushWriter& waiting,
                                          uint32_t waiting_subchannel);
  uint32_t value() const { return value_; }
  bool ready() const { return ready_; }

 private:
  NvMemFifoChip chip_;
  uint32_t dma_handle_ = 0;
  uint32_t offset_ = 0;
  uint32_t value_ = 0;
  bool ready_ = false;
};

}  // namespace hardware::nv_memfifo
