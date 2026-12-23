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

// The command-buffer engine of a VMware SVGA device (SVGA_CAP_COMMAND_BUFFERS; Svga.md 3, 5.2, 7.1 steps 15 and 17, 7.2 step 3, 10.3, 16).
//
// A buffer is a 64-byte SVGACBHeader and a command area. The header's bus address goes to SVGA_REG_COMMAND_HIGH, then SVGA_REG_COMMAND_LOW with the
// context number in bits 5..0 (0, 1 with SVGA_CAP_HP_CMD_QUEUE, or the synchronous device context 0x3F); the LOW write submits. The device completes
// the buffers of one context in order and writes the status into the header.
//
// Memory:
//   - kSlots slots of 1024 bytes in one device-reachable block: the header, then up to 960 bytes of commands inline (Linux's small buffers). Slot 0 is
//     the device context's. A 1024-byte slot aligned to 1024 never crosses a page, as device-context buffers must not.
//   - the pool (enable_pool(), 7.1 step 17): 1 MiB of device memory from which larger command areas are taken; until it exists only inline buffers
//     are used (15, "until step 17 only such small buffers are used"). When 1 MiB of contiguous memory cannot be had and the device has SVGA_CAP_DX
//     and MOBs, the pool is a MOB instead (Linux's fallback): 16 separately allocated chunks of 64 KiB, one MOB over their 256 pages, and buffers in it
//     carry SVGA_CB_FLAG_MOB with ptr = {mobid, mobOffset}. A buffer never crosses a chunk (the chunks are not contiguous for the CPU), so buffers are
//     at most 64 KiB there. release_pool() (7.2 step 2) drains, destroys the MOB and frees the chunks once a fence behind the destroy passed; it must
//     run before VmwSvgaMobs::take_down().
//   Headers and commands are cleaned to memory after the CPU wrote them and the header invalidated before its status is read (the device is not
//   known to see the CPU's caches on arm64, Svga.md 19; on x86 the operations are harmless).
//
// submit() validates the stream (check_stream: every command must be one the unit knows, none above SVGA_CB_MAX_COMMAND_SIZE), splits it at command
// boundaries into buffers of at most 512 KiB (4 MiB with SVGA_CAP2_CB_MAX_SIZE_4MB, Svga.md 5.3; never more than the pool), and queues them. At most 31
// buffers are in flight per context, so QUEUE_FULL is not expected; if the device answers it anyway the buffer is kept and sent again after a
// completion. Buffers that cannot be sent yet wait in the context's pending list, which keeps submission order.
//
// process() (the thread half of COMMAND_BUFFER and ERROR, and every wait) scans each context's in-flight list from the oldest and stops at the first
// buffer still NONE: COMPLETED frees it; PARTIAL_COMPLETE is trimmed to what did not run and sent again; PREEMPTED goes back to the pending list;
// CB_HEADER_ERROR and unknown values free it (its commands are lost: the drop hook is told, so that a new fence is emitted); COMMAND_ERROR starts the
// recovery of 10.3: the failing command is skipped exactly (its size from VmwSvgaCommandStream), PREEMPT {0, 0} on the device context brings the
// queued buffers back, the trimmed buffer goes first and the preempted ones after it in their order, and START_STOP_CONTEXT {1, 0} restarts.
//
// Interrupts: ERROR stays enabled while the engine runs; COMMAND_BUFFER while buffers are in flight. Every wait goes through VmwSvgaIrq::wait_until, so
// the engine also works by polling.
//
// Lock order: the engine lock, then the interrupt layer's mask lock, then the register file's lock. The drop hook is called with no lock held.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaEnums.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaFences.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaIdentify.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaIrq.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaMobs.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaRegisterFile.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/RangeAllocator.hpp"

namespace hardware::vmw_svga {

enum class CbStatus : uint8_t {
  Ok,
  NotStarted,       // start() has not run or failed, or stop() ran
  NoMemory,
  BadStream,        // the commands do not pass check_stream()
  BadContext,       // context 1 without SVGA_CAP_HP_CMD_QUEUE, or not 0/1
  TimedOut,         // no room for the buffer within the wait limit, or a drain did not finish
  DeviceRefused,    // the device answered SUBMISSION_ERROR, or a device-context command did not complete
};
const char* cb_status_name(CbStatus status);

// Told when a buffer was dropped with its commands (10.3 step 6: a fence in them may be lost).
class IVmwSvgaCbDropHook {
 public:
  virtual void buffer_dropped() = 0;

 protected:
  constexpr IVmwSvgaCbDropHook() = default;
  ~IVmwSvgaCbDropHook() = default;
};

inline constexpr uint32_t kNoDxContext = 0xFFFFFFFFu;

class VmwSvgaCommandBuffers final : public IVmwSvgaCommandSink {
 public:
  static constexpr uint32_t kSlotBytes = 1024;
  static constexpr uint32_t kHeaderBytes = 64;
  static constexpr uint32_t kInlineBytes = kSlotBytes - kHeaderBytes;   // 960
  static constexpr uint32_t kMaxInFlight = 31;                          // one below SVGA_CB_MAX_QUEUED_PER_CONTEXT
  static constexpr uint32_t kContexts = 2;
  static constexpr uint32_t kSlots = kContexts * (kMaxInFlight + 1) + 2;
  static constexpr uint32_t kDeviceSlot = 0;
  static constexpr uint64_t kPoolBytes = 1u << 20;                      // 256 pages (7.1 step 17)
  static constexpr uint32_t kDefaultMaxBytes = 512 * 1024;              // SVGA_CB_MAX_SIZE without SVGA_CAP2_CB_MAX_SIZE_4MB
  static constexpr uint32_t kMobPoolChunks = 16;
  static constexpr uint32_t kMobChunkBytes = 64 * 1024;                 // 16 x 64 KiB = the 1 MiB of 7.1 step 17
  static constexpr uint64_t kRoomTimeoutUs = 10'000'000;
  static constexpr uint64_t kDrainTimeoutUs = 10'000'000;               // Svga.md 15

  // Every wait goes through `irq` (and its time source).
  VmwSvgaCommandBuffers(VmwSvgaRegisterFile& registers, allocators::IAllocator& allocator, VmwSvgaIrq& irq)
      : registers_(registers), allocator_(allocator), irq_(irq) {}
  ~VmwSvgaCommandBuffers() { release_memory(); }
  VmwSvgaCommandBuffers(const VmwSvgaCommandBuffers&) = delete;
  VmwSvgaCommandBuffers& operator=(const VmwSvgaCommandBuffers&) = delete;

  // 7.1 step 15: the slots, SVGA_IRQFLAG_ERROR enabled, START_STOP_CONTEXT {1, 0} on the device context. On failure nothing stays enabled or allocated
  // (Linux then runs without command buffers).
  [[nodiscard]] CbStatus start(const VmwSvgaDeviceInfo& info);
  // 7.1 step 17: the 1 MiB pool; with `mobs` (started, OTables set) the MOB pool when contiguous memory runs out on a DX device with MOBs. NoMemory:
  // the engine keeps working with inline buffers only. Call it from one thread (the bring-up); with `mobs` this engine's lock is not held while the
  // MOB is defined (its command goes through this engine).
  [[nodiscard]] CbStatus enable_pool(VmwSvgaMobs* mobs = nullptr);
  // 7.2 step 2: waits for every buffer, then gives the pool back (the MOB pool: DESTROY_GB_MOB, a fence, then the chunks). Inline buffers keep
  // working. TimedOut: buffers did not complete, or the destroy's fence did not pass (the chunks are then kept until this object goes).
  [[nodiscard]] CbStatus release_pool();
  // 7.2 step 3: waits for the buffers in flight (up to 10 s), START_STOP_CONTEXT {0, 0}, ERROR off, memory released. Buffers that did not complete
  // are dropped (the drop hook is told). Returns whether everything had completed.
  bool stop();
  bool running() const { return running_; }
  bool has_pool() const;
  bool pool_is_mob() const;
  uint32_t pool_mob_id() const;
  bool high_priority() const { return high_priority_; }
  uint32_t max_buffer_bytes() const { return max_buffer_bytes_; }

  void set_drop_hook(IVmwSvgaCbDropHook* hook) { drop_hook_ = hook; }

  // Queues `commands` on `context` (0, or 1 with SVGA_CAP_HP_CMD_QUEUE). `dx_context`: the DX context the commands run in (SVGA_CB_FLAG_DX_CONTEXT),
  // or kNoDxContext.
  [[nodiscard]] CbStatus submit(uint32_t context, ConstByteView commands, uint32_t dx_context = kNoDxContext);
  // IVmwSvgaCommandSink: context 0, no DX context.
  [[nodiscard]] bool submit_commands(ConstByteView commands) override { return submit(0, commands) == CbStatus::Ok; }

  // Device-context commands (10.3), synchronous: Ok when the buffer completed.
  [[nodiscard]] CbStatus start_stop_context(bool enable);
  [[nodiscard]] CbStatus preempt(bool ignore_id_zero);
  [[nodiscard]] CbStatus start_queue(uint32_t context);
  [[nodiscard]] CbStatus async_stop_queue(uint32_t context);
  [[nodiscard]] CbStatus empty_context_queue(uint32_t context);

  // The completion scan and error recovery. Safe from any thread (the thread half, waits).
  void process();
  // Waits until nothing is in flight or pending.
  [[nodiscard]] bool drain(uint64_t timeout_us = kDrainTimeoutUs);

  uint32_t in_flight(uint32_t context) const;
  uint32_t pending(uint32_t context) const;
  struct Statistics {
    uint64_t submitted = 0, completed = 0, command_errors = 0, header_errors = 0, preempted = 0, dropped = 0, queue_full = 0, partial = 0;
  };
  Statistics statistics() const;

 private:
  enum class SlotState : uint8_t { Free, Pending, InFlight };
  struct Slot {
    uint64_t command_bus = 0;      // where the device reads the commands (moves forward when a failed command is skipped)
    uint64_t pool_offset = 0;      // the pool range to give back (pooled only)
    uint32_t length = 0;           // bytes of commands
    uint32_t pool_bytes = 0;       // 0: the commands are inline
    uint32_t dx_context = kNoDxContext;
    SlotState state = SlotState::Free;
    uint8_t context = 0;
    bool in_mob = false;           // the commands lie in the MOB pool (SVGA_CB_FLAG_MOB)
  };
  // A list of slot indices in order (in flight, or pending).
  struct SlotList {
    uint8_t items[kSlots] = {};
    uint32_t head = 0, count = 0;
    void clear() { head = count = 0; }
    uint8_t front() const { return items[head]; }
    uint8_t at(uint32_t i) const { return items[(head + i) % kSlots]; }
    void push_back(uint8_t s) { items[(head + count++) % kSlots] = s; }
    void push_front(uint8_t s) {
      head = (head + kSlots - 1) % kSlots;
      items[head] = s;
      ++count;
    }
    uint8_t pop_front() {
      const uint8_t s = items[head];
      head = (head + 1) % kSlots;
      --count;
      return s;
    }
  };
  enum class Try : uint8_t { Done, NoRoom, Failed };

  enum class PoolKind : uint8_t { None, Contiguous, Mob };
  static constexpr uint64_t kMobPoolBase = uint64_t{1} << 32;   // the MOB pool's addresses: chunk i at base + 2 i * chunk (the gaps are reserved)
  // The CPU view of `bytes` at pool address `at`.
  ByteView pool_view(uint64_t at, uint64_t bytes) const;
  uint32_t mob_offset(uint64_t at) const {
    const uint64_t rel = at - kMobPoolBase;
    return static_cast<uint32_t>((rel / (2 * uint64_t{kMobChunkBytes})) * kMobChunkBytes + rel % (2 * uint64_t{kMobChunkBytes}));
  }
  uint32_t chunk_limit_locked() const;
  ByteView header(uint32_t slot) const { return slots_.view().subview(uint64_t{slot} * kSlotBytes, kHeaderBytes); }
  ByteView inline_area(uint32_t slot) const { return slots_.view().subview(uint64_t{slot} * kSlotBytes + kHeaderBytes, kInlineBytes); }
  uint64_t header_bus(uint32_t slot) const { return slots_.bus() + uint64_t{slot} * kSlotBytes; }
  // The CPU view of a slot's commands as the device will read them now.
  ConstByteView commands_of(uint32_t slot) const;
  uint32_t read_status(uint32_t slot);
  void write_header(uint32_t slot, uint32_t flags, uint32_t dx_context);
  // Writes the header's address with `context` (the submission). Returns the status read right after.
  uint32_t ring(uint32_t slot, uint32_t context);

  [[nodiscard]] Try try_queue_locked(uint32_t context, ConstByteView chunk, uint32_t dx_context);
  // Sends what is pending on `context` while there is room. False if the device refused one (SUBMISSION_ERROR).
  void flush_pending_locked(uint32_t context);
  bool send_locked(uint32_t slot);
  void free_slot_locked(uint32_t slot);
  void track_flight_locked(int delta);
  [[nodiscard]] CbStatus device_command_locked(ArrayView<const uint32_t> words);
  // Both return whether a buffer was dropped with its commands.
  bool recover_locked(uint32_t context);
  bool scan_locked();
  void insert_resumed_locked(uint32_t context, uint8_t slot);
  void release_memory();

  VmwSvgaRegisterFile& registers_;
  allocators::IAllocator& allocator_;
  VmwSvgaIrq& irq_;
  IVmwSvgaCbDropHook* drop_hook_ = nullptr;
  mutable kernel::Mutex mutex_;
  driver::DmaBuffer slots_;
  driver::DmaBuffer pool_;
  driver::DmaBuffer mob_chunks_[kMobPoolChunks];
  VmwSvgaMobs* mobs_ = nullptr;
  VmwSvgaMob* pool_mob_ = nullptr;       // the MOB pool's MOB while it is defined
  uint32_t pool_mob_id_ = 0;
  PoolKind pool_kind_ = PoolKind::None;
  bool pool_open_ = false;               // pooled buffers are taken (false while release_pool() drains)
  bool pool_busy_ = false;               // enable_pool() / release_pool() at work outside the lock
  bool mob_pool_allowed_ = false;        // SVGA_CAP_DX and MOBs (7.1 step 17)
  RangeAllocator<kSlots * 2 + kMobPoolChunks> pool_space_;
  Slot slot_[kSlots];
  SlotList in_flight_[kContexts];
  SlotList pending_[kContexts];
  bool stopped_[kContexts] = {};     // ASYNC_STOP_QUEUE sent: nothing is sent to the queue until START_QUEUE
  uint32_t resume_[kContexts] = {};  // how many of the pending buffers at the front are resubmissions (they stay ahead of new ones)
  bool refused_ = false;
  bool running_ = false;
  bool high_priority_ = false;
  bool error_enabled_ = false;
  uint32_t flight_total_ = 0;
  uint32_t max_buffer_bytes_ = kDefaultMaxBytes;
  uint64_t next_id_ = 0;
  Statistics stats_;
};

}  // namespace hardware::vmw_svga
