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

#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuProtocol.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuTransportRegisters.hpp"

namespace hardware::virtio_gpu {

using namespace wire;

namespace {
// The device features the unit accepts when offered (section 7 step 3). VIRGL only on a little-endian build: the 3D streams go to the host
// unconverted and are native-endian there (sections 5, 16).
constexpr uint64_t kWanted = feature::kVersion1 | feature::kAccessPlatform | feature::kEdid | feature::kResourceUuid | feature::kResourceBlob |
                             feature::kContextInit | feature::kBlobAlignment
#if __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
                             | feature::kVirgl
#endif
    ;
constexpr uint32_t kMaxCapsetId = 63;
}  // namespace

const char* VgpuDevice::step_name(Step step) {
  switch (step) {
    case Step::None: return "running";
    case Step::Reset: return "device did not reset";
    case Step::NoVersion1: return "device lacks VIRTIO_F_VERSION_1";
    case Step::FeaturesRefused: return "device refused the features (FEATURES_OK)";
    case Step::Queues: return "virtqueue setup failed";
    case Step::Interrupts: return "interrupt setup failed";
    case Step::DisplayInfo: return "no display information within 5 s";
    case Step::Stopped: return "stopped";
    case Step::Suspended: return "suspended";
  }
  return "?";
}

const char* VgpuDevice::interrupt_mode_name(InterruptMode mode) {
  switch (mode) {
    case InterruptMode::Polling: return "polling";
    case InterruptMode::Line: return "interrupt line";
    case InterruptMode::MsixPerQueue: return "MSI-X, a vector per queue";
    case InterruptMode::MsixSharedQueue: return "MSI-X, one vector for both queues";
  }
  return "?";
}

void VgpuDevice::detach_interrupts() {
  if (!irq_attached_) return;
  driver::IInterruptLines& lines = *config_.interrupts;
  switch (mode_) {
    case InterruptMode::Line: lines.detach(config_.line, &on_interrupt, this); break;
    case InterruptMode::MsixPerQueue: lines.detach(message_lines_[2].number, &on_queue_message, this); [[fallthrough]];
    case InterruptMode::MsixSharedQueue:
      lines.detach(message_lines_[1].number, &on_queue_message, this);
      lines.detach(message_lines_[0].number, &on_config_message, this);
      break;
    case InterruptMode::Polling: break;
  }
  irq_attached_ = false;
}

// After the device was reset (it then uses no vector any more): the function's MSI-X table off again.
static void clear_messages_after_reset(VgpuDevice::InterruptMode& mode, IVgpuMessageTarget* messages) {
  if ((mode == VgpuDevice::InterruptMode::MsixPerQueue || mode == VgpuDevice::InterruptMode::MsixSharedQueue) && messages) messages->clear_messages();
  mode = VgpuDevice::InterruptMode::Polling;
}

void VgpuDevice::fail(Step step) {
  failed_ = step;
  detach_interrupts();
  work_.stop();
  (void)transport_.reset(*config_.time);   // the device forgets our memory before it goes back
  clear_messages_after_reset(mode_, config_.messages);
  control_.stop();
  capset_count_ = 0;
  capset_mask_ = 0;
  has_window_ = false;
}

bool VgpuDevice::setup_messages(uint16_t* control_vector, uint16_t* cursor_vector) {
  const uint32_t slots = config_.messages->message_slots();
  const uint32_t wanted = slots >= 3 ? 3 : slots >= 2 ? 2 : 0;
  if (wanted == 0) return false;   // no MSI-X capability, or a table of one entry: the ISR is read instead
  while (message_line_count_ < wanted) {
    const Optional<driver::IInterruptLines::MessageLine> line = config_.interrupts->allocate_message_line();
    if (!line.has_value()) break;   // none left (an ordinary outcome: fewer vectors, or none)
    message_lines_[message_line_count_++] = line.value();
  }
  if (message_line_count_ < 2) return false;
  const uint32_t used = message_line_count_ < wanted ? message_line_count_ : wanted;
  uint32_t vectors[VgpuPciMessages::kMaxMessages] = {};
  for (uint32_t i = 0; i < used; ++i) vectors[i] = message_lines_[i].vector;
  if (!config_.messages->program_messages(ArrayView<const uint32_t>(vectors, used))) [[unlikely]] return false;
  driver::IInterruptLines& lines = *config_.interrupts;
  // Messages are edge-triggered and never shared.
  const bool config_ok = lines.attach(message_lines_[0].number, false, true, &on_config_message, this, "virtio-gpu config");
  const bool control_ok = config_ok && lines.attach(message_lines_[1].number, false, true, &on_queue_message, this, "virtio-gpu control");
  const bool cursor_ok = control_ok && (used < 3 || lines.attach(message_lines_[2].number, false, true, &on_queue_message, this, "virtio-gpu cursor"));
  if (!cursor_ok) [[unlikely]] {
    if (control_ok) lines.detach(message_lines_[1].number, &on_queue_message, this);
    if (config_ok) lines.detach(message_lines_[0].number, &on_config_message, this);
    config_.messages->clear_messages();
    return false;
  }
  mode_ = used == 3 ? InterruptMode::MsixPerQueue : InterruptMode::MsixSharedQueue;
  irq_attached_ = true;
  // Section 4: the vector is the table entry; the device answers kNoMsixVector when it cannot use it.
  if (!transport_.set_config_vector(0)) [[unlikely]] {
    detach_interrupts();
    config_.messages->clear_messages();
    mode_ = InterruptMode::Polling;
    return false;
  }
  *control_vector = 1;
  *cursor_vector = used == 3 ? 2 : 1;
  return true;
}

bool VgpuDevice::bring_up(bool messages) {
  failed_ = Step::None;
  // Step 2: reset, then ACKNOWLEDGE and DRIVER.
  if (!transport_.reset(*config_.time)) [[unlikely]] {
    failed_ = Step::Reset;
    return false;
  }
  transport_.write_status(kStatusAcknowledge);
  transport_.write_status(kStatusAcknowledge | kStatusDriver);
  // Step 3: features.
  offered_ = transport_.device_features();
  if ((offered_ & feature::kVersion1) == 0) [[unlikely]] {
    fail(Step::NoVersion1);
    return false;
  }
  accepted_ = offered_ & kWanted;
  transport_.write_driver_features(accepted_);
  transport_.write_status(kStatusAcknowledge | kStatusDriver | kStatusFeaturesOk);
  if ((transport_.status() & kStatusFeaturesOk) == 0) [[unlikely]] {
    fail(Step::FeaturesRefused);
    return false;
  }
  // Step 4: the host-visible window, whatever was negotiated.
  has_window_ = transport_.shared_memory(static_cast<uint8_t>(kShmIdHostVisible), &window_);
  // Step 5.
  blob_alignment_ = 0;
  if (has(feature::kBlobAlignment)) {
    uint32_t value = 0;
    if (transport_.read_config(Config::kBlobAlignment, ArrayView<uint32_t>(&value, 1))) blob_alignment_ = value;
  }
  // Step 6: interrupts (the MSI-X vectors are part of the queue setup), queues, the completion work.
  uint16_t control_vector = kNoMsixVector, cursor_vector = kNoMsixVector;
  mode_ = InterruptMode::Polling;
  if (messages) (void)setup_messages(&control_vector, &cursor_vector);   // false: INTx / polling below
  if (!control_.start(*config_.allocator, transport_, *config_.time, &on_idle, this, control_vector, cursor_vector)) [[unlikely]] {
    fail(Step::Queues);
    return false;
  }
  (void)work_.start("virtio-gpu", &on_work, this);   // false: pumped from the wait loops
  if (mode_ == InterruptMode::Polling && config_.has_line && config_.interrupts) {
    irq_attached_ = config_.interrupts->attach(config_.line, config_.level, config_.active_high, &on_interrupt, this, "virtio-gpu");
    if (irq_attached_) mode_ = InterruptMode::Line;
  }
  return true;
}

bool VgpuDevice::start() {
  if (!config_.allocator || !config_.time) [[unlikely]] return false;
  const bool messages = config_.messages && config_.interrupts && transport_.kind() == VgpuTransport::Kind::Pci;
  if (!bring_up(messages)) {
    // A queue refused its MSI-X vector (the device answered kNoMsixVector): once more with the ISR (section 4, 14).
    if (!messages || failed_ != Step::Queues) return false;
    if (!bring_up(false)) [[unlikely]] return false;
  }
  // Steps 7 and 8.
  uint32_t counts[2] = {};
  if (!transport_.read_config(Config::kNumScanouts, ArrayView<uint32_t>(counts, 2))) counts[0] = counts[1] = 0;
  scanout_count_ = counts[0] > kMaxScanouts ? kMaxScanouts : counts[0];
  if (scanout_count_ == 0) accepted_ &= ~feature::kEdid;   // no display: EDID is treated as not negotiated
  const uint32_t capsets_reported = counts[1];
  // Step 9.
  {
    kernel::ScopedMutex guard(display_lock_);
    for (VgpuScanout& s : scanouts_) s = VgpuScanout();
    if (scanout_count_ > 0) {
      scanouts_[0].enabled = true;
      scanouts_[0].width = kBootWidth;
      scanouts_[0].height = kBootHeight;
    }
  }
  // Step 10.
  transport_.write_status(kStatusAcknowledge | kStatusDriver | kStatusFeaturesOk | kStatusDriverOk);
  __atomic_store_n(&running_, true, __ATOMIC_RELEASE);
  // Step 11.
  capset_count_ = 0;
  capset_mask_ = 0;
  if (capsets_reported > 0) {
    capset_count_ = capsets_reported > kMaxCapsets ? kMaxCapsets : capsets_reported;
    if (!read_capsets()) {   // an invalid entry or a timeout: behave as if there were none (section 16)
      capset_count_ = 0;
      capset_mask_ = 0;
    }
  }
  // Step 12.
  if (scanout_count_ > 0) {
    if (has(feature::kEdid)) read_edids();
    if (!read_display_info()) [[unlikely]] {
      __atomic_store_n(&running_, false, __ATOMIC_RELEASE);
      fail(Step::DisplayInfo);
      return false;
    }
  }
  return true;
}

void VgpuDevice::stop() {
  const bool was_running = __atomic_exchange_n(&running_, false, __ATOMIC_ACQ_REL);
  if (!was_running && !control_.running()) return;   // never started, or already stopped
  detach_interrupts();
  work_.stop();   // pending completion work finished first
  (void)transport_.reset(*config_.time);
  clear_messages_after_reset(mode_, config_.messages);
  control_.stop();   // the device holds none of the buffers any more
  failed_ = Step::Stopped;
}

bool VgpuDevice::suspend() {
  if (!running()) [[unlikely]] return false;
  // Each queue empty within 5 s (the engine drains both queues within the one bound).
  if (!control_.drain(kDrainTimeoutUs)) [[unlikely]] return false;
  __atomic_store_n(&running_, false, __ATOMIC_RELEASE);
  detach_interrupts();
  work_.stop();
  (void)transport_.reset(*config_.time);
  clear_messages_after_reset(mode_, config_.messages);
  control_.stop();
  suspended_ = true;
  failed_ = Step::Suspended;
  return true;
}

bool VgpuDevice::resume() {
  if (!suspended_) [[unlikely]] return running();
  suspended_ = false;
  return start();
}

bool VgpuDevice::capset(uint32_t index, VgpuCapsetInfo* out) const {
  if (index >= capset_count_) return false;
  *out = capsets_[index];
  return true;
}

bool VgpuDevice::read_capsets() {
  for (uint32_t i = 0; i < capset_count_; ++i) {
    VgpuCommandBuffer<GetCapsetInfo::kBytes> command(kCmdGetCapsetInfo);
    command.out().le32(i);
    command.out().le32(0);
    VgpuRequest request;
    request.command = command.view();
    request.response_bytes = RespCapsetInfo::kBytes;
    request.expect = kRespOkCapsetInfo;
    request.timeout_us = kProbeTimeoutUs;
    uint8_t response[RespCapsetInfo::kBytes] = {};
    const VgpuResult result = control_.execute(request, ByteView(response, sizeof(response)));
    if (result.status != VgpuStatus::Ok) [[unlikely]] return false;
    ByteReader in(ConstByteView(response, sizeof(response)));
    (void)in.skip(RespCapsetInfo::kCapsetId);
    VgpuCapsetInfo info;
    info.id = in.le32();
    info.max_version = in.le32();
    info.max_size = in.le32();
    if (!in.ok() || info.id == 0 || info.id > kMaxCapsetId) [[unlikely]] return false;
    capsets_[i] = info;
    capset_mask_ |= 1ull << info.id;
  }
  return true;
}

void VgpuDevice::read_edids() {
  for (uint32_t s = 0; s < scanout_count_; ++s) {
    VgpuCommandBuffer<CmdGetEdid::kBytes> command(kCmdGetEdid);
    command.out().le32(s);
    command.out().le32(0);
    VgpuRequest request;
    request.command = command.view();
    request.response_bytes = RespEdid::kBytes;
    request.expect = kRespOkEdid;
    uint8_t response[RespEdid::kBytes];
    const VgpuResult result = control_.execute(request, ByteView(response, sizeof(response)));
    kernel::ScopedMutex guard(display_lock_);
    VgpuScanout& out = scanouts_[s];
    if (result.status != VgpuStatus::Ok) [[unlikely]] {
      out.edid_bytes = 0;
      continue;
    }
    ByteReader in(ConstByteView(response, sizeof(response)));
    (void)in.skip(RespEdid::kSize);
    const uint32_t size = in.le32();
    const uint32_t usable = size < RespEdid::kEdidBytes ? size : RespEdid::kEdidBytes;   // section 12: at most min(size, 1024)
    ByteView(out.edid, sizeof(out.edid)).fill(0);
    ByteView(out.edid, usable).copy_from(ConstByteView(response + RespEdid::kEdid, usable));
    out.edid_bytes = usable;
  }
}

bool VgpuDevice::read_display_info() {
  VgpuCommandBuffer<CtrlHdr::kBytes> command(kCmdGetDisplayInfo);
  VgpuRequest request;
  request.command = command.view();
  request.response_bytes = RespDisplayInfo::kBytes;
  request.expect = kRespOkDisplayInfo;
  request.timeout_us = kProbeTimeoutUs;
  uint8_t response[RespDisplayInfo::kBytes];
  const VgpuResult result = control_.execute(request, ByteView(response, sizeof(response)));
  if (result.status == VgpuStatus::Timeout || result.status == VgpuStatus::NotRunning || result.status == VgpuStatus::QueueFull) [[unlikely]]
    return false;
  // An error answer is logged by the engine; the records keep what they had (the Linux driver ignores such an answer too).
  if (result.status != VgpuStatus::Ok) [[unlikely]] return true;
  kernel::ScopedMutex guard(display_lock_);
  for (uint32_t s = 0; s < scanout_count_; ++s) {
    ByteReader in(ConstByteView(response, sizeof(response)).subview(RespDisplayInfo::kPmodes + s * RespDisplayInfo::kPmodesStride, RespDisplayInfo::kPmodesStride));
    VgpuScanout& out = scanouts_[s];
    out.x = in.le32();
    out.y = in.le32();
    out.width = in.le32();
    out.height = in.le32();
    out.enabled = in.le32() != 0;
    out.flags = in.le32();
  }
  __atomic_fetch_add(&display_generation_, 1u, __ATOMIC_ACQ_REL);
  return true;
}

bool VgpuDevice::refresh_display() {
  if (!running() || scanout_count_ == 0) [[unlikely]] return false;
  if (has(feature::kEdid)) read_edids();
  return read_display_info();
}

bool VgpuDevice::scanout(uint32_t index, VgpuScanout* out) {
  if (index >= scanout_count_) return false;
  kernel::ScopedMutex guard(display_lock_);
  *out = scanouts_[index];
  return true;
}

void VgpuDevice::handle_config_change() {
  if (!config_lock_.try_lock()) {   // another thread is handling one: it reads events_read after taking the lock, so nothing is lost
    __atomic_fetch_or(&pending_causes_, kInterruptConfig, __ATOMIC_ACQ_REL);
    return;
  }
  __atomic_fetch_add(&config_events_, 1u, __ATOMIC_RELAXED);
  uint32_t events = 0;
  if (transport_.read_config(Config::kEventsRead, ArrayView<uint32_t>(&events, 1)) && events != 0) {
    if ((events & kEventDisplay) != 0 && scanout_count_ > 0) {
      (void)refresh_display();   // (a failed refresh keeps the old records; the next event asks again)
      __atomic_fetch_add(&display_generation_, 1u, __ATOMIC_ACQ_REL);
    }
    transport_.write_config32(Config::kEventsClear, events);   // section 14: the handled bits, last
  }
  config_lock_.unlock();
}

bool VgpuDevice::on_interrupt(void* self) {
  VgpuDevice* device = static_cast<VgpuDevice*>(self);
  const uint32_t causes = device->transport_.take_interrupt_status();
  if (causes == 0) return false;   // not ours (the line may be shared)
  __atomic_fetch_or(&device->pending_causes_, causes, __ATOMIC_ACQ_REL);
  device->work_.signal();
  return true;
}

bool VgpuDevice::on_config_message(void* self) {
  VgpuDevice* device = static_cast<VgpuDevice*>(self);
  __atomic_fetch_or(&device->pending_causes_, kInterruptConfig, __ATOMIC_ACQ_REL);
  device->work_.signal();
  return true;
}

bool VgpuDevice::on_queue_message(void* self) {
  VgpuDevice* device = static_cast<VgpuDevice*>(self);
  __atomic_fetch_or(&device->pending_causes_, kInterruptQueue, __ATOMIC_ACQ_REL);
  device->work_.signal();
  return true;
}

void VgpuDevice::on_work(void* self) {
  VgpuDevice* device = static_cast<VgpuDevice*>(self);
  if (__atomic_exchange_n(&device->in_work_, 1u, __ATOMIC_ACQ_REL) != 0) {
    device->work_.signal();   // running elsewhere: run once more after it
    return;
  }
  const uint32_t causes = __atomic_exchange_n(&device->pending_causes_, 0u, __ATOMIC_ACQ_REL);
  device->control_.reap();
  if ((causes & kInterruptConfig) != 0 && device->running()) device->handle_config_change();
  __atomic_store_n(&device->in_work_, 0u, __ATOMIC_RELEASE);
}

void VgpuDevice::on_idle(void* self) {
  VgpuDevice* device = static_cast<VgpuDevice*>(self);
  if (!device->irq_attached_) (void)on_interrupt(device);   // nobody raises the line: look at the cause ourselves
  if (__atomic_load_n(&device->in_work_, __ATOMIC_ACQUIRE) == 0) (void)device->work_.pump();
}

void VgpuDevice::poll() { on_idle(this); }

}  // namespace hardware::virtio_gpu
