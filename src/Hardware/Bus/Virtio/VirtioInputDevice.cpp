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

#include "Hardware/Bus/Virtio/VirtioInputDevice.hpp"
#include "console.hpp"

namespace hardware {

namespace {
// virtio_input_config (device-specific configuration space).
constexpr uint32_t kCfgSelect = 0, kCfgSubselect = 1, kCfgSize = 2, kCfgData = 8;
constexpr uint8_t kCfgEvBits = 0x11;   // bitmap of supported codes for event type `subselect`
constexpr uint8_t kCfgAbsInfo = 0x12;  // virtio_input_absinfo for axis `subselect`

constexpr uint16_t kKeyA = 30;
constexpr uint16_t kRelX = 0, kAbsX = 0, kAbsY = 1, kAbsMtPositionX = 0x35, kAbsMtPositionY = 0x36;
}  // namespace

uint8_t VirtioInputDevice::query(uint8_t select, uint8_t subselect, ByteView data) const {
  transport_.write_config8(kCfgSelect, select);
  transport_.write_config8(kCfgSubselect, subselect);
  const uint64_t size = transport_.read_config8(kCfgSize) < data.size() ? transport_.read_config8(kCfgSize) : data.size();
  for (uint64_t i = 0; i < size; ++i) data[i] = transport_.read_config8(kCfgData + static_cast<uint32_t>(i));
  return static_cast<uint8_t>(size);
}

bool VirtioInputDevice::supports(uint8_t type, uint16_t code) const {
  uint8_t bits[128];
  const uint8_t size = query(kCfgEvBits, type, ByteView(bits));
  return code / 8 < size && (bits[code / 8] & (1u << (code % 8)));
}

VirtioInputKind VirtioInputDevice::classify() const {
  if (supports(kEvAbs, kAbsMtPositionX) && supports(kEvAbs, kAbsMtPositionY)) return VirtioInputKind::Touch;
  if (supports(kEvAbs, kAbsX) && supports(kEvAbs, kAbsY)) return VirtioInputKind::Tablet;
  if (supports(kEvRel, kRelX)) return VirtioInputKind::Mouse;
  if (supports(kEvKey, kKeyA)) return VirtioInputKind::Keyboard;
  return VirtioInputKind::Unknown;
}

bool VirtioInputDevice::initialize() {
  if (!transport_.initialize()) [[unlikely]] {
    transport_.shutdown();
    return false;
  }
  kind_ = classify();
  if (kind_ == VirtioInputKind::Unknown) {
    transport_.shutdown();
    return false;
  }
  if (kind_ == VirtioInputKind::Tablet || kind_ == VirtioInputKind::Touch) {
    for (uint8_t axis = 0; axis < 2; ++axis) {
      uint8_t info[20];  // struct { u32 min, max, fuzz, flat, res; }
      const uint8_t code = static_cast<uint8_t>(kind_ == VirtioInputKind::Touch ? kAbsMtPositionX + axis : axis);
      if (query(kCfgAbsInfo, code, ByteView(info)) >= 8)
        abs_max_[axis] = info[4] | (info[5] << 8) | (info[6] << 16) | (uint32_t{info[7]} << 24);
    }
  }

  // Queue 0 carries events to us; fill it with empty buffers for the device to write.
  if (!transport_.setup_queue(0, &events_)) [[unlikely]] {
    transport_.shutdown();
    return false;
  }
  // Queue 1 (the status queue) carries a keyboard's LED state to the device, where it has LEDs. Without it the keyboard works, unlit.
  if (kind_ == VirtioInputKind::Keyboard) {
    for (uint16_t code = kLedNumLock; code <= kLedScrollLock; ++code)
      if (supports(kEvLed, code)) led_codes_ = static_cast<uint8_t>(led_codes_ | (1u << code));
    if (led_codes_ && transport_.queue_count() >= 2 && transport_.setup_queue(1, &status_queue_) && !status_.init(&status_queue_, allocator_)) [[unlikely]] {
      shutdown();
      return false;
    }
  }
  const uint16_t count = events_.size() < kEventBuffers ? events_.size() : kEventBuffers;
  buffers_ = allocate_dma_view<VirtioInputEvent>(allocator_, count, 64);
  if (buffers_.empty()) {
    shutdown();
    return false;
  }
  for (uint16_t i = 0; i < count; ++i) events_.post(i, &buffers_[i], sizeof(VirtioInputEvent));

  if (!transport_.start()) [[unlikely]] {
    shutdown();
    return false;
  }
  started_ = true;
  transport_.notify(0);
  return true;
}

uint32_t VirtioInputDevice::absolute_max(uint8_t axis) const { return axis < 2 ? abs_max_[axis] : 0; }

bool VirtioInputDevice::next_event(VirtioInputEvent* out) {
  if (!started_ || !out) return false;
  uint16_t id;
  uint32_t length;
  if (!events_.take_used(&id, &length)) return false;
  if (!buffers_.in_range(id)) return false;  // an id that is not one of our buffers: the device is confused
  const volatile VirtioInputEvent& e = buffers_[id];
  *out = {e.type, e.code, e.value};
  events_.post(id, &buffers_[id], sizeof(VirtioInputEvent));  // recycle the buffer
  transport_.notify(0);
  return true;
}

bool VirtioInputDevice::set_leds(bool num_lock, bool caps_lock, bool scroll_lock) {
  if (!started_ || !has_leds()) return false;
  // One EV_LED event per LED the device has (as Linux's virtio_input sends them: no SYN_REPORT after them, which QEMU would not know).
  VirtioInputEvent events[3];
  uint32_t count = 0;
  const bool lit[3] = {num_lock, caps_lock, scroll_lock};
  for (uint16_t code = kLedNumLock; code <= kLedScrollLock; ++code)
    if (led_codes_ & (1u << code)) events[count++] = {kEvLed, code, lit[code] ? 1u : 0u};
  if (!status_.post(ArrayView<const VirtioInputEvent>(events, count))) [[unlikely]] return false;
  transport_.notify(1);
  // One line on the debug console per change of the locks (they are rare), saying whether the device has used the events yet (QEMU does
  // so before the notification returns): the way a test run sees the LEDs reach the device.
  char line[] = "virtio-input: LEDs num 0 caps 0 scroll 0, taken by the device: ";
  line[sizeof "virtio-input: LEDs num " - 1] = num_lock ? '1' : '0';
  line[sizeof "virtio-input: LEDs num 0 caps " - 1] = caps_lock ? '1' : '0';
  line[sizeof "virtio-input: LEDs num 0 caps 0 scroll " - 1] = scroll_lock ? '1' : '0';
  console::debug_puts(StringView(line, sizeof line - 1));
  console::debug_puts(status_.in_flight() == 0 ? "yes\n" : "no\n");
  return true;
}

void VirtioInputDevice::shutdown() {
  started_ = false;
  transport_.shutdown();  // resets the device first: it must stop writing to our queue (and reading the status queue)
  events_.release(allocator_);
  release_view(allocator_, buffers_);
  status_.release(allocator_);
  status_queue_.release(allocator_);
  led_codes_ = 0;
}

// --- the status queue

bool VirtioInputStatusQueue::init(Virtqueue* queue, allocators::IAllocator& allocator) {
  const uint16_t count = queue->size() < kBuffers ? queue->size() : kBuffers;
  buffers_ = allocate_dma_view<VirtioInputEvent>(allocator, count, 64);
  if (buffers_.empty()) [[unlikely]] return false;
  queue_ = queue;
  busy_ = 0;
  return true;
}

void VirtioInputStatusQueue::release(allocators::IAllocator& allocator) {
  release_view(allocator, buffers_);
  queue_ = nullptr;
  busy_ = 0;
}

void VirtioInputStatusQueue::reclaim() {
  uint16_t id;
  uint32_t length;
  while (queue_->take_used(&id, &length))
    if (id < buffers_.size()) busy_ &= ~(1u << id);   // (an id that is not one of ours is passed over)
}

uint32_t VirtioInputStatusQueue::in_flight() {
  if (!queue_) return 0;
  reclaim();
  return static_cast<uint32_t>(__builtin_popcount(busy_));
}

bool VirtioInputStatusQueue::post(ArrayView<const VirtioInputEvent> events) {
  if (!queue_) [[unlikely]] return false;
  reclaim();
  const uint32_t all = (1u << buffers_.size()) - 1;
  if (static_cast<uint32_t>(__builtin_popcount(all & ~busy_)) < events.size()) [[unlikely]] return false;
  for (const VirtioInputEvent& e : events) {
    const uint16_t id = static_cast<uint16_t>(__builtin_ctz(all & ~busy_));
    busy_ |= 1u << id;
    buffers_[id] = e;
    queue_->post(id, &buffers_[id], sizeof(VirtioInputEvent), false);   // (the device reads it)
  }
  return true;
}

}  // namespace hardware
