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
#include "Allocators/IAllocator.hpp"
#include "Hardware/Bus/Pci/IPciBus.hpp"
#include "Hardware/Bus/Ps2/I8042Controller.hpp"
#include "Hardware/Bus/Usb/IUsbBus.hpp"
#include "Hardware/Bus/Usb/UsbPortWatcher.hpp"
#include "Hardware/InputSource.hpp"
#include "Hardware/Keyboard/CompositeKeyboard.hpp"
#include "Hardware/Keyboard/Ps2/Ps2Keyboard.hpp"
#include "Hardware/Keyboard/Usb/UsbHidConsumer.hpp"
#include "Hardware/Keyboard/Usb/UsbHidKeyboard.hpp"
#include "Hardware/Mouse/CompositeMouse.hpp"
#include "Hardware/Mouse/Ps2/Ps2Mouse.hpp"
#include "Hardware/Mouse/Usb/UsbHidMouse.hpp"
#include "Hardware/Touch/CompositeTouch.hpp"
#include "Kernel/Thread.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/StringView.hpp"
#include "Utility/UniquePointer.hpp"
#include "uefi.hpp"

namespace hardware {

class VmmDev;
class VirtioTouch;

// Finds every keyboard and mouse the machine has - PS/2, USB HID (behind xHCI
// root ports) and virtio-input - brings them up and merges them into one
// keyboard and one mouse. Devices that need memory get it from the allocator.
//
// USB keyboards and mice come and go while the machine runs: poll() (or the
// service thread, start_service()) takes up those plugged in after start-up and
// lets go of those pulled out - their keys and buttons are released first - on
// controllers that report hot-plug (xHCI). The merged keyboard() and mouse()
// stay valid throughout and may be polled from other threads meanwhile.
//
// The firmware also polls PS/2 devices from its timer interrupt; once
// initialize() has run, call ICentralProcessingUnit::disable_interrupts() so the
// firmware does not steal bytes from the PS/2 controller.
class SystemInput {
 public:
  SystemInput(IPciBus& pci, IUsbBus& usb, allocators::IAllocator& allocator, efi::SystemTable* st)
      : pci_(pci), usb_(usb), allocator_(allocator), st_(st), owned_(allocator), watcher_(&usb) {}
  ~SystemInput() { stop_service(); }
  SystemInput(const SystemInput&) = delete;
  SystemInput& operator=(const SystemInput&) = delete;

  // Told when a USB keyboard or mouse was added or removed ("USB HID keyboard: added"), from the thread that polls. May be null.
  using Notifier = void (*)(void* context, StringView text);
  void set_notifier(Notifier notifier, void* context) { notifier_ = notifier; notifier_context_ = context; }

  // Devices another driver takes over (game controllers, whose HID reports would otherwise look like a mouse's): asked for every USB device before
  // its HID interfaces are tried, it says true for the ones to leave alone. Called from the thread that polls. Call before initialize(); may be null.
  using UsbFilter = bool (*)(void* context, IUsbHostController& host, uint32_t port);
  void set_usb_filter(UsbFilter filter, void* context) { usb_filter_ = filter; usb_filter_context_ = context; }
  // One interface of a device that is shared with another driver (Valve's controllers: the firmware's keyboard and mouse are ours, the controller
  // interface is the game controllers'): true for the interfaces to leave alone. May be null.
  using UsbInterfaceFilter = bool (*)(void* context, IUsbHostController& host, uint32_t port, uint8_t interface_number);
  void set_usb_interface_filter(UsbInterfaceFilter filter, void* context) { usb_interface_filter_ = filter; usb_interface_filter_context_ = context; }

  // The VirtualBox guest device, if there is one: its host-sent pointer position replaces the PS/2 mouse's movement. Call before initialize().
  void set_vmmdev(VmmDev* vmm) { vmm_ = vmm; }

  void initialize();
  // Stops every device and frees what initialize() allocated.
  void shutdown();

  IKeyboard& keyboard() { return keyboards_; }
  IMouse& mouse() { return mice_; }
  // The touchscreens (virtio-multitouch here; other drivers add theirs): their contacts. Each is a mouse as well until pointer emulation is turned off.
  CompositeTouch& touches() { return touches_; }

  // Another driver's keyboards and mice (see InputSource.hpp): registered once, then served by poll() and detached by shutdown(). The source must outlive this object or be removed.
  static constexpr uint32_t kMaxSources = 8;
  bool add_source(IInputDeviceSource* source);
  bool remove_source(IInputDeviceSource* source);   // detaches its devices first
  uint32_t source_count() const;

  // Hot-plug: takes up the USB keyboards and mice plugged in since the last call and drops those that were pulled out; returns how many
  // came or went. Call from one thread.
  uint32_t poll();
  // Runs poll() every 250 ms on a thread of its own ("input-hotplug").
  bool start_service();
  void stop_service();
  CompositeKeyboard& keyboards() { return keyboards_; }  // to list the individual devices
  CompositeMouse& mice() { return mice_; }

 private:
  template <class T, class... Args>
  T* make(Args&&... args);  // allocates and constructs a device; null if out of memory/slots
  void release_last();

  void find_ps2();
  void find_usb();
  uint32_t take_up(IUsbHostController& host, uint32_t port);   // the HID interfaces of the device on a port
  uint32_t drop_removed();                                      // devices whose port moved on
  void notify(const char* name, const char* what);
  static void service_main(void* self);
  void find_virtio();
  void find_virtualbox();
  void find_vmware();

  class Sink final : public IInputSink {
   public:
    explicit Sink(SystemInput& owner) : owner_(owner) {}
    bool add_keyboard(IKeyboard* k) override { return owner_.keyboards_.add(k); }
    bool remove_keyboard(IKeyboard* k) override { return owner_.keyboards_.remove(k); }
    bool add_mouse(IMouse* m) override { return owner_.mice_.add(m); }
    bool remove_mouse(IMouse* m) override { return owner_.mice_.remove(m); }
    void notify(StringView text) override { if (owner_.notifier_) owner_.notifier_(owner_.notifier_context_, text); }

   private:
    SystemInput& owner_;
  };

  VmmDev* vmm_ = nullptr;
  IPciBus& pci_;
  IUsbBus& usb_;
  allocators::IAllocator& allocator_;
  efi::SystemTable* st_;

  I8042Controller i8042_;
  Ps2Keyboard ps2_keyboard_{i8042_};
  Ps2Mouse ps2_mouse_{i8042_};

  CompositeKeyboard keyboards_;
  CompositeMouse mice_;
  CompositeTouch touches_;
  static constexpr uint32_t kMaxVirtioTouch = 4;
  VirtioTouch* virtio_touch_[kMaxVirtioTouch] = {};      // (owned by owned_: taken out of touches_ and mice_ before they go)
  List<UniquePointer<IHardware>> owned_;  // the allocator-backed devices, freed with the list
  UsbPortWatcher watcher_;
  UsbHidKeyboard* usb_keyboards_[CompositeKeyboard::kMaxKeyboards] = {};   // the USB devices among them, to find those that left
  UsbHidConsumer* usb_consumers_[CompositeKeyboard::kMaxKeyboards] = {};
  UsbHidMouse* usb_mice_[CompositeMouse::kMaxMice] = {};
  IInputDeviceSource* sources_[kMaxSources] = {};
  Notifier notifier_ = nullptr;
  void* notifier_context_ = nullptr;
  UsbFilter usb_filter_ = nullptr;
  void* usb_filter_context_ = nullptr;
  UsbInterfaceFilter usb_interface_filter_ = nullptr;
  void* usb_interface_filter_context_ = nullptr;
  kernel::Thread* service_ = nullptr;
  bool stop_ = false;
};

}  // namespace hardware
