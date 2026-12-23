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

// The MHI host controller of the card (docs/Hardware/Qualcomm/CloudAi100.md 5.1, 6, 7.2-7.6, 7.9, 8.1, 8.2, 10.1, 16.1): the context arrays, the
// event and command rings and the transfer rings in host memory, power-up, READY and M0, event processing, the channel commands, transfers and
// doorbells, the SoC reset and the recovery of a card left in SBL.
//
// Threads and locks. Three locks, always taken in this order and never held while calling out:
//   command_mutex_  one command in flight on the command ring (start, stop, reset a channel);
//   event_mutex_    one event-ring pass at a time (process_events): the device's events are consumed in order;
//   ring_mutex_     the rings, the contexts and the doorbells (queue, post_receive, the ring bookkeeping inside an event pass).
// process_events() collects what completed under ring_mutex_ and calls the listener after releasing it (still inside event_mutex_), so a listener may
// queue transfers and post receive buffers. A listener must not call process_events() or anything that waits for a command (start/stop/reset): that
// would wait for its own event pass. It records what happened and returns; the device object acts on it from its own thread.
//
// Waiting. Everything that waits (register polls, command completions, the M0 transition) runs the event pass itself between delays of the time
// source, so the controller works the same with an interrupt thread that also runs process_events() and with no interrupt at all (polling).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/QcomAicFamily.hpp"
#include "Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/QcomAicMhiFormat.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/List.hpp"

namespace hardware::qcom_aic {

enum class MhiStatus : uint8_t {
  Ok,
  LinkDown,           // a register read all-ones (6.1)
  Timeout,
  BadOffset,          // CHDBOFF, ERDBOFF, BHIOFF or BHIEOFF outside the register space (5.1)
  WrongEnvironment,   // power-up in an execution environment that does not allow it (7.3)
  NoMemory,
  DeviceError,        // the device reported a pointer outside its ring, or an element that was not pending (8.2)
  CommandFailed,      // a command completed with a code other than SUCCESS
  RingFull,
  BadChannel,         // a channel the family does not have, in the wrong direction, or not started
  BadArgument,
  NotReady,           // the structures are not initialized, or the device is not in M0
};
const char* mhi_status_name(MhiStatus status);

// What the protocols above the controller hear. Called from inside the event pass (see the file comment for what a listener may do).
class IMhiListener {
 public:
  virtual void on_execution_environment(reg::ExecEnv ee) = 0;
  virtual void on_mhi_state(uint8_t state) = 0;   // a reg::MhiState value, or another value the device reported
  // One transfer element of `channel` completed: `cookie` as it was queued, `bytes` moved (for a receive buffer: the bytes received), `code` the event's
  // completion code (EOT, OVERFLOW, ...).
  virtual void on_transfer(uint32_t channel, uint64_t cookie, uint32_t bytes, CompletionCode code) = 0;

 protected:
  constexpr IMhiListener() = default;
  ~IMhiListener() = default;
};

class QcomAicMhi {
 public:
  static constexpr uint32_t kEventRingElements = 32;
  static constexpr uint32_t kCommandRingElements = 128;
  static constexpr uint32_t kMaxChannelElements = 128;
  static constexpr uint64_t kCommandPollUs = 1'000;
  static constexpr uint64_t kWindowLimit = 0xffff'ffff'ffff'fffeull;   // 4.3: all ones of the physical-address type, minus one

  struct Buffer {
    uint64_t bus = 0;      // the buffer's bus address
    uint32_t bytes = 0;    // 1 to 0xffff
    uint64_t cookie = 0;   // handed back in on_transfer
  };

  QcomAicMhi(driver::IRegisterSpace& registers, driver::ITimeSource& time, allocators::IAllocator& allocator, const FamilyConfig& config);
  QcomAicMhi(const QcomAicMhi&) = delete;
  QcomAicMhi& operator=(const QcomAicMhi&) = delete;
  ~QcomAicMhi() { release(); }

  void set_listener(IMhiListener* listener) { listener_ = listener; }

  // Reads and checks BHIOFF (and BHIEOFF for a family that loads over BHIe, or when `rddm`) (5.1, 5.2, 5.3). Before power-up. With `rddm` the
  // BHIe receive registers are cleared as well (8.6 step 1).
  [[nodiscard]] MhiStatus map(bool rddm = false);
  // 8.6 step 4: MHICTRL.MHISTATE = SYS_ERR, which asks the device to fail into RDDM.
  void force_sys_err();
  uint32_t bhi_offset() const { return bhi_offset_; }
  uint32_t bhie_offset() const { return bhie_offset_; }

  // 7.2: the channel context array with the family's channels DISABLED, the event ring and its context, the command ring and its context.
  [[nodiscard]] MhiStatus initialize();
  // Frees every ring and context. The device must not use them any more (reset, or never started).
  void release();
  bool initialized() const { return channel_contexts_.valid(); }

  // 7.3 steps 1-3: INTVEC 0, the environment check, the SYS_ERR reset. `ee` is the environment found (also on WrongEnvironment, so that the caller can
  // tell the card-left-in-SBL case, 7.9). Step 4 (the MHI interrupt) belongs to the caller.
  [[nodiscard]] MhiStatus power_up(reg::ExecEnv* ee);
  // 7.5: READY, the MMIO programming, the event ring handed over, M0 and the doorbell round of the M0 state change.
  [[nodiscard]] MhiStatus enter_m0();
  // 15.3 steps 2-3 / 15.6: RESET set and polled clear, the channels dropped on the host side (every pending element completes with
  // CompletionCode::Invalid, so their protocols can close), INTVEC rewritten, READY awaited unless the card is in PBL, the
  // command and event rings emptied. The structures stay allocated for the next enter_m0().
  [[nodiscard]] MhiStatus power_down();

  // 8.2: one pass over the event ring. `processed` (optional) counts the events. DeviceError when the device reported a bad pointer (the element is
  // given back all the same); LinkDown is not detected here (the event ring is memory).
  MhiStatus process_events(uint32_t* processed = nullptr);

  // 7.6: start one channel (the ring of the element count of 8.1, the context, START and its completion). A pair is started uplink first.
  [[nodiscard]] MhiStatus start_channel(uint32_t channel);
  [[nodiscard]] MhiStatus start_pair(uint32_t uplink);
  [[nodiscard]] MhiStatus stop_channel(uint32_t channel);
  // RESET command, then the ring freed and the context set DISABLED again. Pending elements are completed with CompletionCode::Invalid.
  [[nodiscard]] MhiStatus reset_channel(uint32_t channel);
  bool channel_started(uint32_t channel) const;

  // 10.1: one message on a host-to-device channel as a chain of buffers (CHAIN on all but the last, IEOT on the last). RingFull (nothing queued) when
  // the ring has fewer free elements than buffers.
  [[nodiscard]] MhiStatus queue(uint32_t channel, ArrayView<const Buffer> buffers);
  // One receive buffer on a device-to-host channel (IEOT, BEI clear).
  [[nodiscard]] MhiStatus post_receive(uint32_t channel, const Buffer& buffer);
  uint32_t free_elements(uint32_t channel);

  // --- registers
  [[nodiscard]] MhiStatus read_register(uint32_t offset, uint32_t* value);   // LinkDown for all-ones (6.1)
  [[nodiscard]] MhiStatus read_exec_env(reg::ExecEnv* ee);
  [[nodiscard]] MhiStatus read_serial_number(uint32_t* serial);
  // The QTimer (5.1): high, low, high again, retried while the high word moves.
  [[nodiscard]] MhiStatus read_qtimer(uint64_t* ticks);
  // SOC_HW_VERSION is never read (16.1).
  static constexpr uint32_t soc_hw_version() { return kSocHwVersion; }
  // 6.3: SOC_RESET_REQ bit 0, then a read-back to push the write out. All MHI state is lost: the caller drops its own.
  void soc_reset();
  // 7.9 steps 1-2: SoC reset, then EXECENV every second until PBL, at most 25 s. The caller then runs power_up() again.
  [[nodiscard]] MhiStatus recover_from_sbl();
  // 7.9 step 2 alone, for a SoC reset requested elsewhere (RAS, SSR, the device object): EXECENV every second until PBL, at most 25 s.
  [[nodiscard]] MhiStatus wait_for_pbl();

  reg::ExecEnv exec_env() const { return static_cast<reg::ExecEnv>(__atomic_load_n(&ee_, __ATOMIC_ACQUIRE)); }
  uint8_t mhi_state() const { return __atomic_load_n(&state_, __ATOMIC_ACQUIRE); }
  uint32_t chdb_offset() const { return chdboff_; }
  uint32_t erdb_offset() const { return erdboff_; }
  const FamilyConfig& config() const { return config_; }
  driver::IRegisterSpace& registers() { return registers_; }
  driver::ITimeSource& time() { return time_; }
  // Events and transfers the device got wrong (bad pointers, completions of nothing); for the status tools.
  uint32_t device_errors() const { return __atomic_load_n(&device_errors_, __ATOMIC_RELAXED); }

  // Bus addresses of the structures, for tests and dumps.
  uint64_t channel_context_bus() const { return channel_contexts_.bus(); }
  uint64_t event_context_bus() const { return event_context_.bus(); }
  uint64_t command_context_bus() const { return command_context_.bus(); }

 private:
  struct Pending {
    uint64_t cookie = 0;
    uint32_t bytes = 0;
  };
  struct Channel {
    MhiRing ring;
    Optional<List<Pending>> pending;   // one entry per ring element, made when the channel starts
    bool started = false;
  };
  struct Completion {
    uint32_t channel;
    uint64_t cookie;
    uint32_t bytes;
    CompletionCode code;
  };
  static constexpr uint32_t kChannelSlots = 26;   // channels 0 to 25 (8.1)
  static constexpr uint32_t kMaxCompletions = kMaxChannelElements;   // what one TX_EVENT can complete

  Channel* channel_slot(uint32_t channel);
  const Channel* channel_slot(uint32_t channel) const;
  bool channel_known(uint32_t channel) const;
  uint16_t channel_elements(uint32_t channel) const;
  void ring_doorbell(uint32_t offset, uint64_t value);
  void write_pair(uint32_t low_offset, uint64_t value);
  void write_channel_context(uint32_t channel, const ContextFields& fields);
  void store_channel_wp(uint32_t channel, uint64_t wp);
  void reset_event_and_command_rings();
  [[nodiscard]] MhiStatus run_command(ElementType type, uint32_t channel);
  void m0_doorbell_round();
  // Inside the event pass, under ring_mutex_: what a TX_EVENT completes; returns how many completions it wrote into completions_ from `at`.
  uint32_t complete_transfers(const RingElement& event, uint32_t at);
  void drop_channel(uint32_t channel, Channel& slot);
  // The channel dropped on the host side: pending elements handed back as Invalid (outside ring_mutex_, inside event_mutex_). Nothing if it has no ring.
  void drop_locally(uint32_t channel);

  driver::IRegisterSpace& registers_;
  driver::ITimeSource& time_;
  allocators::IAllocator& allocator_;
  const FamilyConfig& config_;
  IMhiListener* listener_ = nullptr;

  driver::DmaBuffer channel_contexts_;   // kMaxChannels * 44 bytes
  driver::DmaBuffer event_context_;
  driver::DmaBuffer command_context_;
  MhiRing event_ring_;
  MhiRing command_ring_;
  Channel channels_[kChannelSlots];

  uint32_t bhi_offset_ = 0, bhie_offset_ = 0, chdboff_ = 0, erdboff_ = 0;
  bool doorbells_known_ = false;
  uint8_t ee_ = 0xff;
  uint8_t state_ = 0;
  uint32_t device_errors_ = 0;

  // The command in flight (written by run_command under command_mutex_, completed by the event pass).
  uint64_t command_pointer_ = 0;
  uint8_t command_code_ = 0;
  bool command_done_ = false;

  Completion completions_[kMaxCompletions];   // the event pass's scratch (under event_mutex_)

  kernel::Mutex command_mutex_;
  kernel::Mutex event_mutex_;
  kernel::Mutex ring_mutex_;
};

}  // namespace hardware::qcom_aic
