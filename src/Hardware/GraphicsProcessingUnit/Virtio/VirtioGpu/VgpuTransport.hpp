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

// The two ways a virtio-gpu is reached (docs/Hardware/Virtual/VirtioGpu.md section 4): a virtio 1.x PCI function, whose structures are found
// through vendor capabilities and live in BAR windows, and a virtio-mmio window of 32-bit registers (Arm and RISC-V virtual machines). Both
// are written against driver::IRegisterSpace, so a test drives them with register models.
//
// VgpuTransport is what the rest of the unit sees: status, 64-bit features, queues, notification, the interrupt cause, the device
// configuration space and the shared-memory regions. reset() and read_config() are the sequences the document gives for both (write 0 and
// read it back; the generation counter around a multi-field read).
//
// Not synchronized: the device's bring-up and teardown own it, and the queue notification is serialized by the queue's owner.
#pragma once
#include <stdint.h>
#include "Hardware/Bus/Pci/IPciBus.hpp"
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::virtio_gpu {

struct VgpuSharedMemory {
  uint64_t base = 0;     // guest-physical address of the region
  uint64_t length = 0;   // bytes
};

class VgpuTransport {
 public:
  enum class Kind : uint8_t { Mmio, Pci };
  // How long reset() waits for the status to read back 0, and how often it looks (the document's Linux driver: 1 ms sleeps, no timeout; this
  // unit bounds the wait so that a dead device cannot hang the boot).
  static constexpr uint64_t kResetTimeoutUs = 1'000'000;
  static constexpr uint64_t kResetPollUs = 1'000;
  // How often read_config() retries when the generation keeps changing under it.
  static constexpr uint32_t kGenerationRetries = 16;

  virtual Kind kind() const = 0;
  virtual uint8_t status() = 0;
  virtual void write_status(uint8_t status) = 0;
  // All 64 feature bits the device offers, and the ones the driver accepts.
  virtual uint64_t device_features() = 0;
  virtual void write_driver_features(uint64_t features) = 0;
  // The largest size queue `index` may have; 0 when the device has no such queue.
  virtual uint16_t queue_max_size(uint16_t index) = 0;
  // Gives queue `index` its size, ring addresses and MSI-X vector (wire::kNoMsixVector: none; ignored on MMIO) and enables it. False when the
  // device refuses it (a queue that is already live, a vector the device does not take).
  [[nodiscard]] virtual bool enable_queue(uint16_t index, uint16_t size, uint64_t descriptors, uint64_t driver, uint64_t device, uint16_t vector) = 0;
  // Tells the device there are new buffers on queue `index`.
  virtual void notify(uint16_t index) = 0;
  // The pending interrupt causes (wire::kInterruptQueue, kInterruptConfig), acknowledged. Safe from the interrupt routine.
  virtual uint32_t take_interrupt_status() = 0;
  // The device-specific configuration space (section 5), 32-bit fields at byte offsets.
  virtual uint32_t read_config32(uint32_t offset) = 0;
  virtual void write_config32(uint32_t offset, uint32_t value) = 0;
  // Bytes of device configuration space the transport can reach.
  virtual uint32_t config_length() const = 0;
  virtual uint32_t config_generation() = 0;
  // Shared memory region `id`: false when the device has none (or, on PCI, when it is malformed or does not fit its BAR).
  [[nodiscard]] virtual bool shared_memory(uint8_t id, VgpuSharedMemory* out) = 0;
  // The MSI-X vector for configuration changes (PCI only; false where the device refuses it or the transport has none).
  [[nodiscard]] virtual bool set_config_vector(uint16_t vector) { return vector == 0xFFFF; }

  // Writes 0 to the status and waits until it reads back 0 (section 5, 16): false on a timeout or a dead device (all-ones).
  [[nodiscard]] bool reset(driver::ITimeSource& time);
  // Reads `out.size()` consecutive 32-bit configuration fields from `offset` so that all come from one generation (section 5,
  // config_generation). False if the fields lie outside the space or the generation never held still.
  [[nodiscard]] bool read_config(uint32_t offset, ArrayView<uint32_t> out);

 protected:
  VgpuTransport() = default;
  ~VgpuTransport() = default;
};

// virtio-mmio (section 4, "virtio-mmio"): one window of 32-bit registers. probe() checks the header and must succeed before anything else is
// used.
class VgpuMmioTransport final : public VgpuTransport {
 public:
  enum class Probe : uint8_t { Ok, BadMagic, LegacyVersion, BadVersion, NotGpu, Dead, TooSmall };
  static constexpr uint32_t kDeviceIdGpu = 16;

  explicit VgpuMmioTransport(driver::IRegisterSpace& window) : window_(window) {}
  [[nodiscard]] Probe probe();
  uint32_t version() const { return version_; }

  Kind kind() const override { return Kind::Mmio; }
  uint8_t status() override;
  void write_status(uint8_t status) override;
  uint64_t device_features() override;
  void write_driver_features(uint64_t features) override;
  uint16_t queue_max_size(uint16_t index) override;
  [[nodiscard]] bool enable_queue(uint16_t index, uint16_t size, uint64_t descriptors, uint64_t driver, uint64_t device, uint16_t vector) override;
  void notify(uint16_t index) override;
  uint32_t take_interrupt_status() override;
  uint32_t read_config32(uint32_t offset) override;
  void write_config32(uint32_t offset, uint32_t value) override;
  uint32_t config_length() const override;
  uint32_t config_generation() override;
  [[nodiscard]] bool shared_memory(uint8_t id, VgpuSharedMemory* out) override;

 private:
  driver::IRegisterSpace& window_;
  uint32_t version_ = 0;
};

// virtio 1.x PCI (section 4, "PCI"): the common configuration, notification area, ISR byte and device configuration, each in a BAR window
// named by a vendor capability, and the shared memory regions.
class VgpuPciTransport final : public VgpuTransport {
 public:
  enum class Open : uint8_t { Ok, NoCapabilities, MissingCommon, MissingNotify, MissingIsr, MissingDevice, BadCapability, OutsideBar, NotMapped };
  // The largest capability chain walked (a looping or overlong list is cut off there).
  static constexpr uint32_t kMaxCapabilities = 48;
  static constexpr uint32_t kMaxSharedRegions = 4;
  static constexpr uint16_t kMaxQueues = 4;   // virtio-gpu has two

  VgpuPciTransport(const driver::DriverServices& services, const PciDeviceInfo& device) : services_(services), function_(device) {}
  // Walks the capabilities and maps the four windows. Nothing of the device is touched but its configuration space (and the BAR sizing
  // probe, with memory decoding off for its duration).
  [[nodiscard]] Open open();

  Kind kind() const override { return Kind::Pci; }
  uint8_t status() override;
  void write_status(uint8_t status) override;
  uint64_t device_features() override;
  void write_driver_features(uint64_t features) override;
  uint16_t queue_max_size(uint16_t index) override;
  [[nodiscard]] bool enable_queue(uint16_t index, uint16_t size, uint64_t descriptors, uint64_t driver, uint64_t device, uint16_t vector) override;
  void notify(uint16_t index) override;
  uint32_t take_interrupt_status() override;
  uint32_t read_config32(uint32_t offset) override;
  void write_config32(uint32_t offset, uint32_t value) override;
  uint32_t config_length() const override { return device_cap_.length > 0xFFFF'FFFFu ? 0xFFFF'FFFFu : static_cast<uint32_t>(device_cap_.length); }
  uint32_t config_generation() override;
  [[nodiscard]] bool shared_memory(uint8_t id, VgpuSharedMemory* out) override;
  [[nodiscard]] bool set_config_vector(uint16_t vector) override;
  uint16_t num_queues();

  // The configuration-space byte at `offset` (dword reads; the bus has no narrower access).
  uint8_t config_byte(uint16_t offset) const;
  // Size of memory BAR `index` by the sizing probe; 0 for an I/O or absent BAR.
  uint64_t bar_size(uint8_t index) const;

 private:
  struct Capability {
    bool present = false;
    uint8_t bar = 0;
    uint8_t id = 0;
    uint64_t offset = 0, length = 0;
    uint16_t at = 0;   // its offset in configuration space
  };
  [[nodiscard]] bool map(const Capability& capability, driver::MmioRegisterSpace& storage, driver::IRegisterSpace** out);

  driver::DriverServices services_;
  PciDeviceInfo function_;
  Capability common_cap_, notify_cap_, isr_cap_, device_cap_;
  Capability shm_[kMaxSharedRegions];
  uint32_t shm_count_ = 0;
  uint32_t notify_multiplier_ = 0;
  uint64_t notify_offsets_[kMaxQueues] = {};
  bool notify_ready_[kMaxQueues] = {};
  driver::MmioRegisterSpace common_storage_, notify_storage_, isr_storage_, device_storage_;
  driver::IRegisterSpace* common_ = nullptr;
  driver::IRegisterSpace* notify_ = nullptr;
  driver::IRegisterSpace* isr_ = nullptr;
  driver::IRegisterSpace* device_ = nullptr;
};

}  // namespace hardware::virtio_gpu
