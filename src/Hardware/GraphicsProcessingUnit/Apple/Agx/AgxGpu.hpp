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

// The GPU firmware's side of the device: the kernel bring-up of Agx.md 7.2 (steps 2 and 4 to 16), the dispatch of everything the coprocessor
// sends afterwards (6.3, 10.9, 14.1), device-control messages, and the orderly stop of 15.3.
//
// start() takes resources the binding (AgxBinding.hpp) located and the owner mapped: the `asc` and `sgx` windows, the `handoff`, `ttbs` and
// `pagetables` regions, the calibration blobs, the power configuration and the mailbox interrupt. It then
//   2.  sets CPU_CONTROL.RUN;
//   4.  initialises the handoff (waiting for the firmware's magic), builds the firmware address space, installs context 0;
//   5.  reads and checks the identity, and compares the HwDataA/HwDataB it builds with the bootloader's blobs (first mismatch kept);
//   6, 7. the kernel heaps (in the address space) and the 128 event-stamp slots;
//   8 to 10. InitData, the channels, the I/O windows (AgxInitData);
//   11. the RTKit instance over the mailbox;
//   12. queues Initialize on device control;
//   13. the RTKit boot handshake, polled (see below);
//   14. starts endpoints 0x20 and 0x21, then the mailbox interrupt path;
//   15. sends INIT with the InitData address;
//   16. rings DEVCTRL, then KICKFW;
// and attaches the firmware cache flush (9.1.4) to the address space. Any failure undoes everything (stop()).
//
// The handshake is polled with the interrupt path not yet started: AgxRtkit's wait loops read the mailbox themselves, and a line that never
// fires could not be told from a silent coprocessor there. The path starts once the coprocessor runs, which 7.2 allows (step 11 only has to
// precede the first message that needs an answer).
//
// Dispatch: the mailbox's thread half (or service() when the platform has no thread or no interrupt) runs the RTKit layer, which hands the
// GPU endpoints' messages back here. A receive doorbell (0x42 << 48 on 0x20) drains the firmware log, kernel trace, statistics and event
// rings, in that order; events go to the listener, log lines to the listener's log.
//
// Thread-safe: RTKit calls are serialized by one mutex (never held while the rings are drained or the listener runs); device-control
// messages by another (send, doorbell and the consumption wait as one step); the rings have one reader at a time.
#pragma once
#include <stdint.h>
#include "AgxCacheFlush.hpp"
#include "AgxChannel.hpp"
#include "AgxEvent.hpp"
#include "AgxFirmwareSpace.hpp"
#include "AgxIdentity.hpp"
#include "AgxInitData.hpp"
#include "AgxMailbox.hpp"
#include "AgxMessages.hpp"
#include "AgxPower.hpp"
#include "AgxRtkit.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/InterruptLines.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/Optional.hpp"

namespace hardware::agx {

enum class AgxLogSource : uint8_t { Firmware, Syslog, Driver };

// What the device reports. Called from the dispatcher (a thread); the calls must not call back into the AgxGpu's start(), stop() or send()
// (crashed() and syslog lines arrive with the RTKit layer's mutex held), and should only record or hand work on.
class IAgxGpuListener {
 public:
  // An event-ring message (10.9), in ring order. Malformed and unknown ones are counted, not delivered.
  virtual void event(const AgxEventMessage& message) = 0;
  // One log line: the firmware log (with its level), the coprocessor's syslog (level Info, `context` its context field) or the driver.
  virtual void log(AgxLogSource source, AgxLogLevel level, StringView context, StringView text) = 0;
  // The coprocessor crashed (14.3); `crash_log` is its crash-log buffer (empty without one). Called once.
  virtual void crashed(ConstByteView crash_log) = 0;

 protected:
  constexpr IAgxGpuListener() = default;
  ~IAgxGpuListener() = default;
};

struct AgxGpuResources {
  Soc soc = Soc::T8103;
  FirmwareLayout layout;
  driver::IRegisterSpace* asc = nullptr;   // the ASC control block and mailbox (7.2 step 2)
  driver::IRegisterSpace* sgx = nullptr;   // the GPU registers (identity, faults)
  ByteView handoff, ttbs, pagetables;      // the three UAT regions, mapped
  uint64_t ttbs_bus = 0, pagetables_bus = 0;
  ConstByteView hw_cal_a, hw_cal_b;        // the bootloader's HwDataA and HwDataB (cut to `debug,*-size`), empty when absent
  const AgxPowerConfig* power = nullptr;
  driver::IInterruptLines* lines = nullptr;
  const driver::PlatformInterrupt* recv_not_empty = nullptr;
  uint32_t fault_control = kDefaultFaultControl;
  IAgxGpuListener* listener = nullptr;
};

class AgxGpu final : private IAgxRtkitHost, public IAgxFirmwareSender {
 public:
  static constexpr uint32_t kPriorities = AgxInitData::kPriorities, kPipeTypes = AgxInitData::kPipeTypes;
  static constexpr uint64_t kNoMismatch = ~uint64_t{0};

  AgxGpu(allocators::IAllocator& allocator, driver::ITimeSource& time, IAgxTlb& tlb) : allocator_(allocator), time_(time), tlb_(tlb) {}
  ~AgxGpu() { (void)stop(); }
  AgxGpu(const AgxGpu&) = delete;
  AgxGpu& operator=(const AgxGpu&) = delete;

  // The bring-up above. On failure nothing stays mapped or allocated (the coprocessor itself cannot be reset: 15.3) and `failure` names the
  // step. Invalid for missing resources; the status of the step otherwise.
  [[nodiscard]] Status start(const AgxGpuResources& resources, const char** failure);
  // The stop sequence of 15.3 (when the coprocessor still runs), then everything taken down: the cache flush detached, the interrupt path
  // stopped, the structures freed, the address space cleared (the firmware can no longer reach any of the freed memory). Returns the status
  // of the RTKit stop sequence (Ok when there was nothing to stop).
  Status stop();
  bool running() const { return started_ && !has_crashed(); }
  bool has_crashed() const { return __atomic_load_n(&crashed_, __ATOMIC_ACQUIRE); }

  // A wait loop's step: runs the dispatcher here when no thread or interrupt does it, and checks that an attached interrupt arrives.
  void service();

  // IAgxFirmwareSender: a message on a GPU endpoint (0x20, 0x21). NoDevice once crashed or before the coprocessor runs.
  [[nodiscard]] Status send(uint8_t endpoint, uint64_t payload) override;
  [[nodiscard]] Status ring_doorbell(uint32_t number) { return send(fwmsg::kEndpointDoorbell, fwmsg::doorbell(number)); }

  // A device-control message (built by `encoder()`), its doorbell and the wait for the firmware to take it (1000 ms, 7.2).
  [[nodiscard]] Status device_control(ConstByteView message);
  const AgxDeviceControl& encoder() const { return *device_control_encoder_; }
  // 10.10: when the private or GPU read-only heap has freed past its limits, the object-cache flush (DestroyContext with a null context) and
  // then the reuse of that memory. Ok when nothing was wanted.
  [[nodiscard]] Status flush_object_cache_if_wanted();

  // 10.10, lazy context destruction: a destroyed queue's GpuContextData (from the Shared heap) waits in a list; before the next kernel
  // allocation the driver sends DestroyContext for each (the context bytes as they are now, its address), waits for each, and only then frees
  // it. reap_contexts() does that; on a failure the rest stay listed (and allocated) for the next attempt. before_kernel_allocation() reaps,
  // then flushes the object cache when wanted.
  [[nodiscard]] Status retire_context(const AgxAllocation& context);
  [[nodiscard]] Status reap_contexts();
  [[nodiscard]] Status before_kernel_allocation();
  uint64_t retired_contexts() const;

  // What later layers use.
  const GpuIdentity& identity() const { return identity_; }
  const ChipConfig& chip() const { return *chip_; }
  FirmwareLayout layout() const { return layout_; }
  AgxFirmwareSpace& space() { return *space_; }
  bool has_space() const { return space_.has_value(); }
  AgxInitData& init_data() { return *init_data_; }
  AgxEventSlots& event_slots() { return *event_slots_; }
  AgxHandoff& handoff() { return *handoff_; }
  AgxTtbs& ttbs() { return *ttbs_; }
  AgxTxChannel& pipe(uint32_t priority, uint32_t pipe_type) { return *pipes_[priority % kPriorities][pipe_type % kPipeTypes]; }
  const AgxRtkit& rtkit() const { return *rtkit_; }
  // 14.2: the fault registers of the `sgx` block start() was given (an empty fault before start()).
  GpuFault read_fault() const { return sgx_ != nullptr ? agx::read_fault(*sgx_, identity_.g14x) : GpuFault(); }
  // The firmware cache flush of 9.1.4 (nullptr before start()), for the user VMs.
  IAgxCacheFlush* cache_flush() { return cache_flush_.has_value() ? &*cache_flush_ : nullptr; }
  driver::ITimeSource& time() { return time_; }
  IAgxTlb& tlb() { return tlb_; }
  uint32_t fault_control() const { return fault_control_; }
  // The offset of the first byte where the built HwDataA (0) or HwDataB (1) differs from the bootloader's blob, kNoMismatch when they agree
  // over the blob's length (or there is no blob).
  uint64_t calibration_mismatch(uint32_t which) const { return which < 2 ? mismatch_[which] : kNoMismatch; }

  // Counters for the log.
  struct Counters {
    uint64_t rx_doorbells = 0, events = 0, unknown_events = 0, malformed_events = 0;
    uint64_t log_lines = 0, log_skipped = 0, kernel_traces = 0, statistics = 0, corrupt_rings = 0, unknown_messages = 0;
    uint64_t last_power = 0;   // the last power statistic (1/8192 mW)
  };
  Counters counters() const;

  // The dispatcher (DeferredWork routine).
  static void dispatch(void* context);

 private:
  struct RtkitMapping {
    driver::DmaBuffer memory;
    uint64_t va = 0;
    uint8_t endpoint = 0;
  };
  static constexpr uint32_t kRtkitMappings = 4;

  // IAgxRtkitHost (inside the RTKit mutex).
  Status allocate_buffer(uint8_t endpoint, uint64_t bytes, RtkitBuffer* out) override;
  void free_buffer(uint8_t endpoint, const RtkitBuffer& buffer) override;
  void application_message(uint8_t endpoint, uint64_t payload) override;
  void syslog_line(StringView context, StringView text) override;
  void crashed(ConstByteView crash_log) override;

  [[nodiscard]] Status bring_up(const AgxGpuResources& resources, const char** failure);
  [[nodiscard]] Status destroy_context(const AgxAllocation& context);
  [[nodiscard]] Status create_channels();
  void compare_calibration(const AgxGpuResources& resources);
  void drain_rings();
  void drain_firmware_log();
  void teardown();
  void log(AgxLogLevel level, StringView text);
  template <class T>
  void count(T& counter) {
    __atomic_fetch_add(&counter, 1, __ATOMIC_RELAXED);
  }

  allocators::IAllocator& allocator_;
  driver::ITimeSource& time_;
  IAgxTlb& tlb_;
  IAgxGpuListener* listener_ = nullptr;
  driver::IRegisterSpace* sgx_ = nullptr;
  uint32_t fault_control_ = kDefaultFaultControl;
  const ChipConfig* chip_ = nullptr;
  FirmwareLayout layout_;
  GpuIdentity identity_;
  bool started_ = false;
  bool crashed_ = false;
  bool crash_reported_ = false;
  bool rx_pending_ = false;

  kernel::Mutex rtkit_lock_, device_control_lock_, rx_lock_;
  Optional<AgxMailbox> mailbox_;
  Optional<AgxMailboxInterrupts> interrupts_;
  Optional<AgxRtkit> rtkit_;
  Optional<AgxHandoff> handoff_;
  Optional<AgxTtbs> ttbs_;
  Optional<AgxFirmwareSpace> space_;
  Optional<AgxInitData> init_data_;
  AgxAllocation shared_stamps_, firmware_stamps_;
  Optional<AgxEventSlots> event_slots_;
  Optional<AgxDeviceControl> device_control_encoder_;
  Optional<AgxTxChannel> device_control_, fwctl_;
  Optional<AgxTxChannel> pipes_[kPriorities][kPipeTypes];
  Optional<AgxRxChannel> event_, ktrace_, stats_;
  Optional<AgxRxChannel> firmware_log_[channel::kFirmwareLogSubrings];
  Optional<AgxCacheFlush> cache_flush_;
  mutable kernel::Mutex retire_lock_;
  kernel::Mutex reap_lock_;
  static constexpr uint32_t kRetiredContexts = 64;   // more waiting than this: the next one is destroyed at once
  AgxAllocation retired_[kRetiredContexts];
  uint32_t retired_count_ = 0;
  RtkitMapping rtkit_mappings_[kRtkitMappings];
  uint64_t mismatch_[2] = {kNoMismatch, kNoMismatch};
  Counters counters_;
};

}  // namespace hardware::agx
