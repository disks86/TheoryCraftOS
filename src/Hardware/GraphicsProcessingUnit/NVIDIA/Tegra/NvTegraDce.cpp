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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraDce.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraGpuMemory.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::nv_tegra {

namespace {

// Polling while a reply is expected: short steps first (a firmware answer is usually quick), then 1 ms.
constexpr uint32_t kQuickPolls = 64;
constexpr uint64_t kQuickPollUs = 20, kSlowPollUs = 1000;
// The pause after resetting the admin channel (5.5 step 4: 10-50 µs).
constexpr uint64_t kChannelResetUs = 20;
// The admin messages this unit sends: the command word, padding to the 8-aligned argument union, then the arguments, zero-padded to this size (the
// document gives no message size; status file, open gaps).
constexpr uint32_t kAdminMessageBytes = 64;
constexpr uint32_t kAdminArgsOffset = 8;

class Poller {
 public:
  explicit Poller(driver::ITimeSource& time) : time_(time), start_(time.now_us()) {}
  // False once the 10 s of the protocol are over.
  bool next() {
    if (time_.now_us() - start_ >= dce::kWaitUs) return false;
    time_.delay_us(polls_++ < kQuickPolls ? kQuickPollUs : kSlowPollUs);
    return true;
  }

 private:
  driver::ITimeSource& time_;
  uint64_t start_;
  uint32_t polls_ = 0;
};

uint32_t le32_at(ConstByteView bytes, uint64_t offset) {
  ByteReader reader(bytes.subview(offset, 4));
  return reader.le32();
}

void put32(ByteView bytes, uint64_t offset, uint32_t value) {
  for (uint32_t i = 0; i < 4; ++i) bytes[offset + i] = static_cast<uint8_t>(value >> (8 * i));
}
void put64(ByteView bytes, uint64_t offset, uint64_t value) {
  put32(bytes, offset, static_cast<uint32_t>(value));
  put32(bytes, offset + 4, static_cast<uint32_t>(value >> 32));
}

}  // namespace

const char* dce_error_name(NvTegraDce::Error error) {
  static constexpr const char* kNames[] = {"none",        "bad configuration", "out of memory", "boot timed out", "firmware aborted",
                                           "mailbox busy", "boot command refused", "timed out",   "channel corrupt", "admin command failed",
                                           "RPC failed",   "bad reply",          "too large",     "not running"};
  const uint32_t index = static_cast<uint32_t>(error);
  return index < sizeof(kNames) / sizeof(kNames[0]) ? kNames[index] : "unknown";
}

NvTegraDce::Error NvTegraDce::fail(const char* step, Error error) {
  failed_step_ = step;
  release();
  return error;
}

bool NvTegraDce::map(const driver::DmaBuffer& buffer) {
  if (!config_.iommu) return true;
  return config_.iommu->map(buffer.bus(), buffer.bus(), buffer.size());
}
void NvTegraDce::unmap(const driver::DmaBuffer& buffer) {
  if (config_.iommu && buffer.valid()) config_.iommu->unmap(buffer.bus(), buffer.size());
}

NvTegraDce::Error NvTegraDce::start(const Config& config) {
  if (running()) return Error::None;
  if (!config.registers || !config.time || !config.allocator) [[unlikely]] return Error::BadConfig;
  const NvTegraDceLayout& layout = dce_layout(config.soc);
  if (config.registers->length() < layout.bytes_needed()) [[unlikely]] return Error::BadConfig;
  config_ = config;
  layout_ = layout;
  failed_step_ = nullptr;
  boot_version_ = admin_version_ = firmware_frame_bytes_ = boot_error_ = admin_error_ = rpc_result_ = 0;
  word_head_ = word_count_ = 0;
  for (uint32_t& d : doorbells_) d = 0;
  ready_ = false;
  __atomic_store_n(&aborted_, false, __ATOMIC_RELEASE);
  __atomic_store_n(&sc7_entered_, false, __ATOMIC_RELEASE);
  driver::IRegisterSpace& r = *config_.registers;

  // Receiving (5.3): each "from" mailbox's full interrupt, and its bit in IE(1).
  for (uint32_t mailbox : dce::kReceiveMailboxes) r.write32(layout_.sm_full_ie(mailbox), 1);
  r.write32(layout_.ie(dce::kCpuInterrupt), r.read32(layout_.ie(dce::kCpuInterrupt)) | dce::kReceiveMask);
  if (config_.interrupts && config_.has_line) {
    attached_ = config_.interrupts->attach(config_.line, config_.level, config_.active_high, &interrupt_routine, this, "nv-tegra-dce");
    if (attached_) (void)work_.start("nv-tegra-dce", &deferred, this);   // (no thread: poll() pumps it)
  }

  // 5.5 step 1: boot complete, or ask for the READY interrupt.
  if ((r.read32(layout_.ss_state(0)) & dce::boot::kComplete) == 0) {
    r.write32(layout_.ss_set(0), dce::boot::kRequestInterrupt);
    Poller poller(*config_.time);
    for (;;) {
      service();
      if (aborted()) [[unlikely]] return fail("DCE boot", Error::Aborted);
      bool ready = false;
      {
        kernel::ScopedMutex hold(mailbox_lock_);
        ready = ready_;
      }
      if (ready) break;
      if (!poller.next()) [[unlikely]] return fail("DCE boot", Error::BootTimeout);
    }
  }

  // Step 2: one buffer for every queue.
  if (!queue_.allocate(*config_.allocator, dce::queue_buffer_bytes(), 4096)) [[unlikely]] return fail("DCE queue buffer", Error::NoMemory);
  if (!map(queue_)) [[unlikely]] return fail("DCE queue mapping", Error::NoMemory);
  queue_mapped_ = true;
  uint64_t offset = 0;
  for (uint32_t i = 0; i < 3; ++i) {
    const dce::Channel& c = dce::kChannels[i];
    const uint64_t bytes = ivc::queue_bytes(c.frame_bytes, c.frames);
    // Receive queue at the channel's offset, transmit queue after it (5.8).
    if (!channels_[i].initialize(queue_.view().subview(offset, bytes), queue_.view().subview(offset + bytes, bytes), c.frame_bytes, c.frames)) [[unlikely]] {
      return fail("DCE queue layout", Error::BadConfig);
    }
    offset += 2 * bytes;
  }
  const uint64_t admin_rx = queue_.bus(), admin_tx = queue_.bus() + ivc::queue_bytes(dce::kChannels[0].frame_bytes, dce::kChannels[0].frames);

  // Step 3: the boot commands, each with its reply.
  Error e = boot_command(dce::kVersion, 0, 0, &boot_version_);
  if (e == Error::None) e = boot_command(dce::kSetSid, config_.stream_id, 0, nullptr);
  if (e == Error::None) e = boot_address(dce::kSetAstLength, dce::queue_buffer_bytes(), 0);
  if (e == Error::None) e = boot_address(dce::kSetAstIova, queue_.bus(), 0);
  if (e == Error::None) e = boot_address(dce::kSetAddr, admin_tx, 0);                 // the DCE's read queue: the CPU's transmit queue
  if (e == Error::None) e = boot_address(dce::kSetAddr, admin_rx, dce::kBootWrite);   // its write queue: the CPU's receive queue
  if (e == Error::None) e = boot_command(dce::kGetFsize, 0, 0, &firmware_frame_bytes_);
  if (e == Error::None) e = boot_command(dce::kSetNframes, dce::kChannels[0].frames, 0, nullptr);
  if (e == Error::None) e = boot_command(dce::kSetFsize, dce::kChannels[0].frame_bytes, 0, nullptr);
  if (e == Error::None) e = boot_command(dce::kChannelInit, 0, 0, nullptr);
  if (e == Error::None) e = boot_command(dce::kLock, 0, 0, nullptr);
  if (e != Error::None) [[unlikely]] return fail("DCE boot commands", e);

  // Step 4: the admin channel.
  if ((e = establish(dce::kAdmin)) != Error::None) [[unlikely]] return fail("DCE admin channel", e);

  // Step 5: the admin sequence.
  uint8_t results[4] = {};
  if ((e = admin(dce::kAdminVersion, ConstByteView(), ByteView(results))) != Error::None) [[unlikely]] return fail("DCE admin version", e);
  admin_version_ = le32_at(ConstByteView(results), 0);
  for (uint32_t i = dce::kRm; i <= dce::kNotify; ++i) {
    const dce::Channel& c = dce::kChannels[i];
    const uint64_t bytes = ivc::queue_bytes(c.frame_bytes, c.frames);
    uint64_t base = queue_.bus();
    for (uint32_t k = 0; k < i; ++k) base += 2 * ivc::queue_bytes(dce::kChannels[k].frame_bytes, dce::kChannels[k].frames);
    uint8_t args[32] = {};
    put32(ByteView(args), 0, c.ipc_type);
    put64(ByteView(args), 8, base + bytes);   // read IOVA: the CPU's transmit queue
    put64(ByteView(args), 16, base);          // write IOVA: its receive queue
    put32(ByteView(args), 24, c.frame_bytes);
    put32(ByteView(args), 28, c.frames);
    if ((e = admin(dce::kAdminIpcCreate, ConstByteView(args), ByteView())) != Error::None) [[unlikely]] return fail("DCE IPC_CREATE", e);
    if ((e = establish(i)) != Error::None) [[unlikely]] return fail(i == dce::kRm ? "DCE RM channel" : "DCE notify channel", e);
  }
  if (!log_.allocate(*config_.allocator, dce::kLogBufferBytes, 4096)) [[unlikely]] return fail("DCE log buffer", Error::NoMemory);
  if (!map(log_)) [[unlikely]] return fail("DCE log mapping", Error::NoMemory);
  log_mapped_ = true;
  {
    uint8_t args[32] = {};
    put32(ByteView(args), 0, dce::kLogSetIova | dce::kLogSetLevel);
    put64(ByteView(args), 8, log_.bus());
    put32(ByteView(args), 16, dce::kLogBufferBytes);
    put32(ByteView(args), 20, dce::kLogLevelDefault);
    put32(ByteView(args), 24, config_.stream_id);
    if ((e = admin(dce::kAdminSetLogging, ConstByteView(args), ByteView())) != Error::None) [[unlikely]] return fail("DCE SET_LOGGING", e);
  }
  if ((e = admin(dce::kAdminRmBootstrap, ConstByteView(), ByteView())) != Error::None) [[unlikely]] return fail("DCE RM_BOOTSTRAP", e);
  set_running(true);
  return Error::None;
}

void NvTegraDce::release() {
  set_running(false);
  if (config_.registers) {
    driver::IRegisterSpace& r = *config_.registers;
    r.write32(layout_.ie(dce::kCpuInterrupt), r.read32(layout_.ie(dce::kCpuInterrupt)) & ~dce::kReceiveMask);
    for (uint32_t mailbox : dce::kReceiveMailboxes) r.write32(layout_.sm_full_ie(mailbox), 0);
  }
  if (attached_) {
    config_.interrupts->detach(config_.line, &interrupt_routine, this);
    attached_ = false;
  }
  work_.stop();
  for (NvTegraIvc& c : channels_) c.clear();
  if (log_mapped_) unmap(log_);
  if (queue_mapped_) unmap(queue_);
  log_mapped_ = queue_mapped_ = false;
  log_.release();
  queue_.release();
}

void NvTegraDce::stop() {
  if (!running() && !queue_.valid() && !attached_) return;
  release();
}

// --- Mailboxes.

bool NvTegraDce::interrupt_routine(void* context) {
  NvTegraDce& self = *static_cast<NvTegraDce*>(context);
  driver::IRegisterSpace& r = *self.config_.registers;
  const uint32_t enables = r.read32(self.layout_.ie(dce::kCpuInterrupt));
  const uint32_t pending = r.read32(self.layout_.interrupt_status) & enables & dce::kReceiveMask;
  if (pending == 0) return false;
  // Disarm; the deferred work reads the mailboxes and arms again.
  r.write32(self.layout_.ie(dce::kCpuInterrupt), enables & ~dce::kReceiveMask);
  self.work_.signal();
  return true;
}

void NvTegraDce::deferred(void* context) {
  NvTegraDce& self = *static_cast<NvTegraDce*>(context);
  self.service();
  self.deliver_events();
}

void NvTegraDce::poll() {
  (void)work_.pump();
  service();
  deliver_events();
}

void NvTegraDce::service() {
  if (!config_.registers) return;
  driver::IRegisterSpace& r = *config_.registers;
  kernel::ScopedMutex hold(mailbox_lock_);
  const uint32_t pending = r.read32(layout_.interrupt_status) & dce::kReceiveMask;
  for (uint32_t mailbox : dce::kReceiveMailboxes) {
    if ((pending & (1u << (mailbox + dce::kFullInterruptShift))) == 0) continue;
    const uint32_t word = r.read32(layout_.sm(mailbox));
    r.write32(layout_.sm(mailbox), 0);   // releases it
    record(mailbox, word);
  }
  // Armed again (the routine may have disarmed it).
  const uint32_t enables = r.read32(layout_.ie(dce::kCpuInterrupt));
  if ((enables & dce::kReceiveMask) != dce::kReceiveMask) r.write32(layout_.ie(dce::kCpuInterrupt), enables | dce::kReceiveMask);
}

void NvTegraDce::record(uint32_t mailbox, uint32_t word) {
  if (mailbox != dce::kMailboxInterrupt) {
    const uint32_t channel = mailbox == dce::kMailboxFromAdmin ? dce::kAdmin : mailbox == dce::kMailboxFromRm ? dce::kRm : dce::kNotify;
    ++doorbells_[channel];
    if (channel == dce::kNotify) work_.signal();
    return;
  }
  if (dce::word_type(word) == dce::kTypeInterrupt) {
    const uint32_t status = dce::word_status(word);
    if (status & dce::kIrqReady) ready_ = true;
    if (status & dce::kIrqLogOverflow) __atomic_add_fetch(&log_overflows_, 1, __ATOMIC_RELAXED);
    if (status & dce::kIrqSc7Entered) __atomic_store_n(&sc7_entered_, true, __ATOMIC_RELEASE);
    if (status & (dce::kIrqAbort | dce::kIrqCrashLog)) [[unlikely]] __atomic_store_n(&aborted_, true, __ATOMIC_RELEASE);
    return;
  }
  if (word_count_ == kWordQueue) [[unlikely]] {   // nobody is waiting for that many replies: the oldest is dropped
    word_head_ = (word_head_ + 1) % kWordQueue;
    --word_count_;
    __atomic_add_fetch(&stray_replies_, 1, __ATOMIC_RELAXED);
  }
  words_[(word_head_ + word_count_) % kWordQueue] = word;
  ++word_count_;
}

NvTegraDce::Error NvTegraDce::wait_word(uint32_t type, uint32_t* word) {
  Poller poller(*config_.time);
  for (;;) {
    service();
    {
      kernel::ScopedMutex hold(mailbox_lock_);
      while (word_count_ != 0) {
        const uint32_t next = words_[word_head_];
        word_head_ = (word_head_ + 1) % kWordQueue;
        --word_count_;
        if (dce::word_type(next) == type) {
          *word = next;
          return Error::None;
        }
        __atomic_add_fetch(&stray_replies_, 1, __ATOMIC_RELAXED);
      }
    }
    if (aborted()) [[unlikely]] return Error::Aborted;
    if (!poller.next()) [[unlikely]] return Error::Timeout;
  }
}

NvTegraDce::Error NvTegraDce::send_mailbox(uint32_t mailbox, uint32_t value) {
  driver::IRegisterSpace& r = *config_.registers;
  // The previous word must have been taken (5.3).
  Poller poller(*config_.time);
  while (r.read32(layout_.sm(mailbox)) & dce::kMailboxFull) {
    service();
    if (aborted()) [[unlikely]] return Error::Aborted;
    if (!poller.next()) [[unlikely]] return Error::MailboxBusy;
  }
  r.write32(layout_.sm(mailbox), value | dce::kMailboxFull);
  return Error::None;
}

NvTegraDce::Error NvTegraDce::boot_command(uint32_t command, uint32_t parameter, uint32_t flags, uint32_t* reply) {
  Error e = send_mailbox(dce::kMailboxBoot, dce::boot_command(command, parameter, flags));
  if (e != Error::None) [[unlikely]] return e;
  uint32_t word = 0;
  if ((e = wait_word(dce::kTypeBootReply, &word)) != Error::None) [[unlikely]] return e;
  const uint32_t status = dce::word_status(word);
  if (status & dce::kBootReplyError) [[unlikely]] {
    boot_error_ = status & 0xFF;
    return Error::BootCommand;
  }
  if (reply) *reply = status;
  return Error::None;
}

// A value of more than 20 bits: the high part (bits above 20, HILO = 1) first, then the low 20 bits (5.4).
NvTegraDce::Error NvTegraDce::boot_address(uint32_t command, uint64_t address, uint32_t flags) {
  Error e = boot_command(command, static_cast<uint32_t>(address >> 20), flags | dce::kBootHigh, nullptr);
  if (e != Error::None) [[unlikely]] return e;
  return boot_command(command, static_cast<uint32_t>(address), flags, nullptr);
}

bool NvTegraDce::take_doorbell(uint32_t channel) {
  kernel::ScopedMutex hold(mailbox_lock_);
  if (doorbells_[channel] == 0) return false;
  doorbells_[channel] = 0;
  return true;
}

NvTegraDce::Error NvTegraDce::establish(uint32_t channel) {
  NvTegraIvc& ivc = channels_[channel];
  const uint32_t to = dce::kChannels[channel].to_mailbox;
  ivc.reset();
  Error e = send_mailbox(to, 0);
  if (e != Error::None) [[unlikely]] return e;
  config_.time->delay_us(kChannelResetUs);
  Poller poller(*config_.time);
  for (;;) {
    service();
    (void)take_doorbell(channel);
    if (ivc.notified() && (e = send_mailbox(to, 0)) != Error::None) [[unlikely]] return e;
    if (ivc.established()) return Error::None;
    if (aborted()) [[unlikely]] return Error::Aborted;
    if (!poller.next()) [[unlikely]] return Error::Timeout;
  }
}

NvTegraDce::Error NvTegraDce::admin(uint32_t command, ConstByteView args, ByteView results) {
  if (args.size() > kAdminMessageBytes - kAdminArgsOffset) [[unlikely]] return Error::TooLarge;
  kernel::ScopedMutex hold(rpc_lock_);
  NvTegraIvc& ivc = channels_[dce::kAdmin];
  const ByteView message(admin_buffer_, kAdminMessageBytes);
  message.fill(0);
  put32(message, 0, command);
  (void)message.subview(kAdminArgsOffset).copy_from(args);
  NvTegraIvc::Result written = ivc.write(ConstByteView(message));
  if (written != NvTegraIvc::Result::Ok) [[unlikely]] return written == NvTegraIvc::Result::Corrupt || written == NvTegraIvc::Result::NotEstablished ? Error::Channel : Error::Timeout;
  Error e = send_mailbox(dce::kMailboxToAdmin, 0);
  if (e != Error::None) [[unlikely]] return e;
  const ByteView reply(admin_buffer_, sizeof(admin_buffer_));
  Poller poller(*config_.time);
  for (;;) {
    service();
    (void)take_doorbell(dce::kAdmin);
    if (ivc.notified()) [[unlikely]] return Error::Channel;   // the firmware reset the channel
    uint32_t length = 0;
    const NvTegraIvc::Result got = ivc.read(reply, &length);
    if (got == NvTegraIvc::Result::Ok) {
      if ((e = send_mailbox(dce::kMailboxToAdmin, 0)) != Error::None) [[unlikely]] return e;   // a frame was freed
      if (length < kAdminArgsOffset + results.size() || length < 4) [[unlikely]] return Error::BadReply;
      admin_error_ = le32_at(ConstByteView(reply), 0);
      if (admin_error_ != 0) [[unlikely]] return Error::Admin;
      (void)results.copy_from(ConstByteView(reply.subview(kAdminArgsOffset, results.size())));
      return Error::None;
    }
    if (got != NvTegraIvc::Result::WouldBlock) [[unlikely]] return got == NvTegraIvc::Result::TooLarge ? Error::BadReply : Error::Channel;
    if (aborted()) [[unlikely]] return Error::Aborted;
    if (!poller.next()) [[unlikely]] return Error::Timeout;
  }
}

// --- RPCs (6.1).

NvTegraDce::Error NvTegraDce::rpc(uint32_t function, ByteView payload, uint32_t request_bytes, uint32_t* reply_bytes) {
  *reply_bytes = 0;
  if (!running()) [[unlikely]] return Error::NotRunning;
  if (request_bytes > dce::kMaxRpcBytes - dce::kRpcHeaderBytes || request_bytes > payload.size()) [[unlikely]] return Error::TooLarge;
  NvTegraIvc& ivc = channels_[dce::kRm];
  if (!ivc.established()) [[unlikely]] {   // the firmware reset the channel: the handshake is finished first
    Poller poller(*config_.time);
    for (;;) {
      service();
      (void)take_doorbell(dce::kRm);
      if (ivc.notified() && send_mailbox(dce::kMailboxToRm, 0) != Error::None) [[unlikely]] return Error::Channel;
      if (ivc.established()) break;
      if (aborted()) [[unlikely]] return Error::Aborted;
      if (!poller.next()) [[unlikely]] return Error::Channel;
    }
  }
  const ByteView message(rpc_buffer_, sizeof(rpc_buffer_));
  const uint32_t sequence = ++sequence_;
  put32(message, 0x00, dce::kRpcHeaderVersion);
  put32(message, 0x04, dce::kRpcSignature);
  put32(message, 0x08, dce::kRpcHeaderBytes + request_bytes);
  put32(message, 0x0C, function);
  put32(message, 0x10, 0xFFFFFFFF);   // rpc_result: set by the receiver
  put32(message, 0x14, 0xFFFFFFFF);   // rpc_result_private
  put32(message, 0x18, sequence);
  put32(message, 0x1C, 0);
  (void)message.subview(dce::kRpcHeaderBytes).copy_from(ConstByteView(payload.first(request_bytes)));
  // The RM channel has one frame: wait until the previous message was taken.
  Poller poller(*config_.time);
  for (;;) {
    const NvTegraIvc::Result written = ivc.write(ConstByteView(message.first(dce::kRpcHeaderBytes + request_bytes)));
    if (written == NvTegraIvc::Result::Ok) break;
    if (written != NvTegraIvc::Result::WouldBlock) [[unlikely]] return Error::Channel;
    service();
    (void)take_doorbell(dce::kRm);
    if (aborted()) [[unlikely]] return Error::Aborted;
    if (!poller.next()) [[unlikely]] return Error::Timeout;
  }
  Error e = send_mailbox(dce::kMailboxToRm, 0);
  if (e != Error::None) [[unlikely]] return e;
  Poller reply_poller(*config_.time);
  for (;;) {
    service();
    (void)take_doorbell(dce::kRm);
    if (ivc.notified()) [[unlikely]] {   // the firmware reset the channel under this call: answered, and the call is lost
      (void)send_mailbox(dce::kMailboxToRm, 0);
      return Error::Channel;
    }
    uint32_t length = 0;
    const NvTegraIvc::Result got = ivc.read(message, &length);
    if (got == NvTegraIvc::Result::Ok) {
      if ((e = send_mailbox(dce::kMailboxToRm, 0)) != Error::None) [[unlikely]] return e;
      const ConstByteView reply(message.first(length));
      if (length < dce::kRpcHeaderBytes || le32_at(reply, 0x04) != dce::kRpcSignature || le32_at(reply, 0x0C) != function ||
          le32_at(reply, 0x18) != sequence) [[unlikely]] {
        __atomic_add_fetch(&stray_replies_, 1, __ATOMIC_RELAXED);
        continue;   // not the reply to this call
      }
      const uint32_t rpc_length = le32_at(reply, 0x08);
      if (rpc_length < dce::kRpcHeaderBytes || rpc_length > length) [[unlikely]] return Error::BadReply;
      rpc_result_ = le32_at(reply, 0x10);
      if (rpc_result_ != 0) [[unlikely]] return Error::Rpc;
      const uint32_t bytes = rpc_length - dce::kRpcHeaderBytes;
      if (bytes > payload.size()) [[unlikely]] return Error::BadReply;
      (void)payload.copy_from(reply.subview(dce::kRpcHeaderBytes, bytes));
      *reply_bytes = bytes;
      return Error::None;
    }
    if (got != NvTegraIvc::Result::WouldBlock) [[unlikely]] return Error::Channel;
    if (aborted()) [[unlikely]] return Error::Aborted;
    if (!reply_poller.next()) [[unlikely]] return Error::Timeout;
  }
}

NvTegraDce::Error NvTegraDce::rm_init(bool init, bool from_resume, const NvTegraDceClockLimits& limits, uint32_t* internal_client) {
  kernel::ScopedMutex hold(rpc_lock_);
  uint8_t storage[dce::kRpcDceRmInitBytes] = {};
  const ByteView payload(storage);
  payload[0] = init ? 1 : 0;
  put32(payload, 8, init ? limits.disppll_khz : 0);   // (OpenRM sends the limits only on init)
  put32(payload, 12, init ? limits.sppll0_clkouta_khz : 0);
  put32(payload, 16, init ? limits.hub_sppll0_clkoutb_khz : 0);
  payload[20] = from_resume ? 1 : 0;
  uint32_t got = 0;
  const Error e = rpc(dce::kRpcDceRmInit, payload, dce::kRpcDceRmInitBytes, &got);
  if (e != Error::None) [[unlikely]] return e;
  if (got < dce::kRpcDceRmInitBytes) [[unlikely]] return Error::BadReply;
  if (internal_client) *internal_client = le32_at(ConstByteView(payload), 4);
  return Error::None;
}

NvTegraDce::Error NvTegraDce::rm_alloc(uint32_t client, uint32_t parent, uint32_t object, uint32_t class_id, ByteView params, uint32_t* status) {
  *status = 0;
  if (params.size() > dce::kMaxRpcBytes - dce::kRpcHeaderBytes - dce::kRpcAllocHeaderBytes) [[unlikely]] return Error::TooLarge;
  kernel::ScopedMutex hold(rpc_lock_);
  const ByteView payload(payload_buffer_, sizeof(payload_buffer_));
  payload.fill(0);
  const uint32_t size = static_cast<uint32_t>(params.size());
  put32(payload, 0x00, client);
  put32(payload, 0x04, parent);
  put32(payload, 0x08, object);
  put32(payload, 0x0C, class_id);
  put32(payload, 0x10, 0);
  put32(payload, 0x14, size);
  put32(payload, 0x18, 0);
  (void)payload.subview(dce::kRpcAllocHeaderBytes).copy_from(ConstByteView(params));
  uint32_t got = 0;
  const Error e = rpc(dce::kRpcRmAlloc, payload, dce::kRpcAllocHeaderBytes + size, &got);
  if (e != Error::None) [[unlikely]] return e;
  if (got < dce::kRpcAllocHeaderBytes + size) [[unlikely]] return Error::BadReply;
  *status = le32_at(ConstByteView(payload), 0x10);
  (void)params.copy_from(ConstByteView(payload.subview(dce::kRpcAllocHeaderBytes, size)));
  return Error::None;
}

NvTegraDce::Error NvTegraDce::rm_control(uint32_t client, uint32_t object, uint32_t command, ByteView params, uint32_t* status) {
  *status = 0;
  if (params.size() > dce::kMaxRpcBytes - dce::kRpcHeaderBytes - dce::kRpcControlHeaderBytes) [[unlikely]] return Error::TooLarge;
  kernel::ScopedMutex hold(rpc_lock_);
  const ByteView payload(payload_buffer_, sizeof(payload_buffer_));
  payload.fill(0);
  const uint32_t size = static_cast<uint32_t>(params.size());
  put32(payload, 0x00, client);
  put32(payload, 0x04, object);
  put32(payload, 0x08, command);
  put32(payload, 0x0C, 0);
  put32(payload, 0x10, size);
  put32(payload, 0x14, 0);
  (void)payload.subview(dce::kRpcControlHeaderBytes).copy_from(ConstByteView(params));
  uint32_t got = 0;
  const Error e = rpc(dce::kRpcRmControl, payload, dce::kRpcControlHeaderBytes + size, &got);
  if (e != Error::None) [[unlikely]] return e;
  if (got < dce::kRpcControlHeaderBytes + size) [[unlikely]] return Error::BadReply;
  *status = le32_at(ConstByteView(payload), 0x0C);
  (void)params.copy_from(ConstByteView(payload.subview(dce::kRpcControlHeaderBytes, size)));
  return Error::None;
}

NvTegraDce::Error NvTegraDce::rm_free(uint32_t client, uint32_t parent, uint32_t object, uint32_t* status) {
  *status = 0;
  kernel::ScopedMutex hold(rpc_lock_);
  uint8_t storage[dce::kRpcFreeBytes] = {};
  const ByteView payload(storage);
  put32(payload, 0x0, client);
  put32(payload, 0x4, parent);
  put32(payload, 0x8, object);
  uint32_t got = 0;
  const Error e = rpc(dce::kRpcFree, payload, dce::kRpcFreeBytes, &got);
  if (e != Error::None) [[unlikely]] return e;
  if (got < dce::kRpcFreeBytes) [[unlikely]] return Error::BadReply;
  *status = le32_at(ConstByteView(payload), 0xC);
  return Error::None;
}

// --- Events (6.3).

void NvTegraDce::deliver_events() {
  if (!running()) return;
  kernel::ScopedMutex hold(notify_lock_);
  NvTegraIvc& ivc = channels_[dce::kNotify];
  (void)take_doorbell(dce::kNotify);
  if (ivc.notified()) (void)send_mailbox(dce::kMailboxToNotify, 0);   // (a reset by the firmware: answered, events resume when established)
  const ByteView message(event_buffer_, sizeof(event_buffer_));
  for (;;) {
    uint32_t length = 0;
    const NvTegraIvc::Result got = ivc.read(message, &length);
    if (got != NvTegraIvc::Result::Ok) {
      if (got == NvTegraIvc::Result::Corrupt || got == NvTegraIvc::Result::TooLarge) [[unlikely]] {
        ivc.reset();   // nothing more can be read from it: start the handshake again
        (void)send_mailbox(dce::kMailboxToNotify, 0);
      }
      return;
    }
    (void)send_mailbox(dce::kMailboxToNotify, 0);   // a frame was freed
    const ConstByteView event(message.first(length));
    if (length < dce::kRpcHeaderBytes || le32_at(event, 0x04) != dce::kRpcSignature) [[unlikely]] {
      __atomic_add_fetch(&unknown_events_, 1, __ATOMIC_RELAXED);
      continue;
    }
    const uint32_t rpc_length = le32_at(event, 0x08);
    if (rpc_length < dce::kRpcHeaderBytes || rpc_length > length) [[unlikely]] {
      __atomic_add_fetch(&unknown_events_, 1, __ATOMIC_RELAXED);
      continue;
    }
    const ConstByteView p = event.subview(dce::kRpcHeaderBytes, rpc_length - dce::kRpcHeaderBytes);
    INvTegraDceEvents* sink = config_.events;
    switch (le32_at(event, 0x0C)) {
      case dce::kEventPostEvent: {
        // rpc_post_event_v17_00: hClient, hEvent, notifyIndex, data (0x0-0xC), info16 (u16 at 0x10), status (0x14), eventDataSize (0x18),
        // bNotifyList (0x1C), eventData (0x1D).
        if (p.size() < 0x1D) [[unlikely]] break;
        NvTegraDcePostEvent e;
        e.client = le32_at(p, 0x0);
        e.event = le32_at(p, 0x4);
        e.notify_index = le32_at(p, 0x8);
        e.data = le32_at(p, 0xC);
        e.info16 = static_cast<uint16_t>(p[0x10] | p[0x11] << 8);
        e.status = le32_at(p, 0x14);
        const uint32_t data_bytes = le32_at(p, 0x18);
        e.notify_list = p[0x1C] != 0;
        if (data_bytes > p.size() - 0x1D) [[unlikely]] break;
        if (sink) sink->post_event(e, p.subview(0x1D, data_bytes));
        continue;
      }
      case dce::kEventRgLineIntr:
        if (p.size() < 8) [[unlikely]] break;
        if (sink) sink->rg_line_interrupt(le32_at(p, 0), le32_at(p, 4));
        continue;
      case dce::kEventDisplayModeset:
        // rpc_display_modeset_v01_00: bModesetStart (u8), minRequiredIsoBandwidthKBPS (0x4), minRequiredFloorBandwidthKBPS (0x8).
        if (p.size() < 12) [[unlikely]] break;
        if (sink) sink->display_modeset(p[0] != 0, le32_at(p, 4), le32_at(p, 8));
        continue;
      default:
        break;
    }
    __atomic_add_fetch(&unknown_events_, 1, __ATOMIC_RELAXED);
  }
}

}  // namespace hardware::nv_tegra
