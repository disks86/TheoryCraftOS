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

#pragma once
#include "Hardware/Bus/Virtio/VirtioPciDevice.hpp"
#include "Utility/AllocatedView.hpp"

namespace hardware {

// One virtio-input event, in Linux input-subsystem terms (virtio spec 5.8).
struct VirtioInputEvent {
  uint16_t type;   // 0 sync, 1 key/button, 2 relative axis, 3 absolute axis
  uint16_t code;
  uint32_t value;  // key: 0 up, 1 down, 2 repeat; axes: signed amount or position
};

enum class VirtioInputKind : uint8_t { Unknown, Keyboard, Mouse, Tablet, Touch };      // Touch: multitouch (ABS_MT_POSITION_X / Y), QEMU's virtio-multitouch

constexpr uint16_t kEvSyn = 0, kEvKey = 1, kEvRel = 2, kEvAbs = 3, kEvLed = 0x11;
constexpr uint16_t kLedNumLock = 0, kLedCapsLock = 1, kLedScrollLock = 2;   // EV_LED codes (LED_NUML, LED_CAPSL, LED_SCROLLL)

// The status queue of a virtio-input device (virtio 1.2 5.8.6.2: queue 1, events from the driver to the device, such as EV_LED to light a
// keyboard's LEDs): buffers of one event each, which the device reads, posted when there is something to say and taken back once the device
// has used them. Kept apart from the PCI transport so that a test can be the device (it reads the queue's rings, see tests/InputHotplugTest.cpp).
class VirtioInputStatusQueue {
 public:
  static constexpr uint16_t kBuffers = 16;   // events in flight

  // Allocates the event buffers for `queue` (already set up, at least kBuffers in size or as big as it is). False if memory ran out.
  [[nodiscard]] bool init(Virtqueue* queue, allocators::IAllocator& allocator);
  void release(allocators::IAllocator& allocator);
  bool ready() const { return queue_ != nullptr; }

  // Posts `events`, each in a buffer of its own, after taking back the buffers the device has used. False (nothing posted) if fewer buffers are
  // free than there are events: the device has not used the last ones yet. The caller notifies the device.
  [[nodiscard]] bool post(ArrayView<const VirtioInputEvent> events);
  // Buffers still with the device (taking back the used ones first).
  uint32_t in_flight();

 private:
  void reclaim();

  Virtqueue* queue_ = nullptr;
  ArrayView<VirtioInputEvent> buffers_;
  uint32_t busy_ = 0;   // bit i: buffer i is with the device
};

// A virtio-input device: asks the device what it can do, then receives its
// events through the event queue. Wrapped by VirtioKeyboard and VirtioMouse. A keyboard whose
// device has LEDs (EV_LED in its event bits) and a status queue gets them lit with set_leds().
class VirtioInputDevice final : public IHardware {
 public:
  static constexpr uint16_t kEventBuffers = 64;  // events in flight

  VirtioInputDevice(const IPciBus& pci, const PciDeviceInfo& device, allocators::IAllocator& allocator,
                    efi::SystemTable* st)
      : transport_(pci, device, allocator, st), allocator_(allocator) {}

  const char* name() const override { return "virtio input device"; }
  bool initialize() override;
  void shutdown() override;

  VirtioInputKind kind() const { return kind_; }
  // Largest value of an absolute axis (0 = X, 1 = Y: for a touch device its contacts' ABS_MT_POSITION_X / Y); 0 if unknown.
  uint32_t absolute_max(uint8_t axis) const;

  // The next event from the device, or false if none is waiting.
  bool next_event(VirtioInputEvent* out);

  // The device has LEDs that set_leds() can light (it reported EV_LED codes and has a status queue).
  bool has_leds() const { return status_.ready() && led_codes_ != 0; }
  // Sends the state of the Num Lock, Caps Lock and Scroll Lock LEDs (those the device has) as EV_LED events on the status queue. False if the
  // device has no LEDs or has not taken the last ones yet.
  [[nodiscard]] bool set_leds(bool num_lock, bool caps_lock, bool scroll_lock);

 private:
  // Reads one virtio_input_config entry into `data`; returns its size.
  // Reads a configuration record into `data` (as much as fits); returns the bytes read.
  uint8_t query(uint8_t select, uint8_t subselect, ByteView data) const;
  bool supports(uint8_t subselect, uint16_t code) const;
  VirtioInputKind classify() const;

  VirtioPciDevice transport_;
  allocators::IAllocator& allocator_;
  Virtqueue events_;
  ArrayView<VirtioInputEvent> buffers_;
  Virtqueue status_queue_;
  VirtioInputStatusQueue status_;
  uint8_t led_codes_ = 0;   // bit n: the device has EV_LED code n (of the three)
  VirtioInputKind kind_ = VirtioInputKind::Unknown;
  uint32_t abs_max_[2] = {};
  bool started_ = false;
};

}  // namespace hardware
