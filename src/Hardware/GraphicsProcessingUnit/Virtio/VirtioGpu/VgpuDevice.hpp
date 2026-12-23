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

// One virtio-gpu device over its transport (docs/Hardware/Virtual/VirtioGpu.md section 7): the bring-up sequence, the capability sets, the
// display information and EDID of every scanout, display-change events (section 14), and teardown.
//
// Threads: the interrupt routine (on_interrupt) only reads and acknowledges the cause and signals the completion work. The completion work
// (DeferredWork; pumped from every wait loop where there is no thread) reaps the queues and handles display-change events. Calls from other
// threads are allowed once start() has returned true; the display records are guarded by display_lock_ (taken after no other lock).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/Driver/InterruptLines.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuControl.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuIds.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuMessages.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuTransport.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::virtio_gpu {

// Feature bits (device-specific bits 0-5, transport bits 28-33) as one 64-bit word.
namespace feature {
inline constexpr uint64_t kVirgl = 1ull << 0, kEdid = 1ull << 1, kResourceUuid = 1ull << 2, kResourceBlob = 1ull << 3, kContextInit = 1ull << 4,
                          kBlobAlignment = 1ull << 5;
inline constexpr uint64_t kRingIndirectDesc = 1ull << 28, kRingEventIdx = 1ull << 29, kVersion1 = 1ull << 32, kAccessPlatform = 1ull << 33;
}  // namespace feature

struct VgpuScanout {
  bool enabled = false;        // GET_DISPLAY_INFO `enabled`: connected
  uint32_t x = 0, y = 0, width = 0, height = 0;   // the host's preferred placement and size
  uint32_t flags = 0;
  uint32_t edid_bytes = 0;     // valid bytes of `edid` (min(size, 1024))
  uint8_t edid[1024] = {};
};

struct VgpuCapsetInfo {
  uint32_t id = 0, max_version = 0, max_size = 0;
};

class VgpuDevice {
 public:
  enum class Step : uint8_t {
    None, Reset, NoVersion1, FeaturesRefused, Queues, Interrupts, DisplayInfo, Stopped, Suspended,
  };
  static constexpr uint32_t kMaxScanouts = 16;
  static constexpr uint32_t kMaxCapsets = 64;
  static constexpr uint32_t kBootWidth = 1024, kBootHeight = 768;   // section 7 step 9: scanout 0 before the first display information
  static constexpr uint64_t kProbeTimeoutUs = 5'000'000;              // section 6: display info and each capset info

  struct Settings {
    allocators::IAllocator* allocator = nullptr;
    driver::ITimeSource* time = nullptr;
    driver::IInterruptLines* interrupts = nullptr;   // may be null: polling
    bool has_line = false;                           // a wired interrupt line (virtio-mmio node, PCI INTx routed by the platform)
    uint32_t line = 0;
    bool level = true, active_high = true;
    // PCI: the function's MSI-X table (may be null: no message interrupts). Used only with `interrupts` and on the PCI transport.
    IVgpuMessageTarget* messages = nullptr;
  };
  // How completions and display changes reach the unit (section 14).
  enum class InterruptMode : uint8_t {
    Polling,          // nothing attached: the wait loops read the cause themselves
    Line,             // a wired line (virtio-mmio, PCI INTx): the cause is read from InterruptStatus / the ISR byte
    MsixPerQueue,     // MSI-X: entry 0 configuration, entry 1 the control queue, entry 2 the cursor queue
    MsixSharedQueue,  // MSI-X: entry 0 configuration, entry 1 both queues (a table or line supply too small for three)
  };
  static const char* interrupt_mode_name(InterruptMode mode);

  VgpuDevice(VgpuTransport& transport, const Settings& config) : transport_(transport), config_(config) {}
  ~VgpuDevice() { stop(); }
  VgpuDevice(const VgpuDevice&) = delete;
  VgpuDevice& operator=(const VgpuDevice&) = delete;

  // Section 7 steps 2-12. False: the device is reset again, interrupts detached, nothing kept; failed_step() says where it stopped.
  [[nodiscard]] bool start();
  // Teardown (section 7): completion work finished, device reset, queues and buffers given back.
  void stop();
  bool running() const { return __atomic_load_n(&running_, __ATOMIC_ACQUIRE); }
  // Section 15: suspend waits up to kDrainTimeoutUs for each queue to empty (false, and the device keeps running, if one does not), then
  // finishes the completion work, resets the device and frees the queues. resume() brings it up again as start() does (the transport is
  // negotiated anew, as after any reset) and fails, leaving the device reset, if that does not succeed.
  static constexpr uint64_t kDrainTimeoutUs = 5'000'000;
  [[nodiscard]] bool suspend();
  [[nodiscard]] bool resume();
  bool suspended() const { return suspended_; }
  Step failed_step() const { return failed_; }
  static const char* step_name(Step step);

  uint64_t offered_features() const { return offered_; }
  uint64_t features() const { return accepted_; }
  bool has(uint64_t bit) const { return (accepted_ & bit) != 0; }
  uint32_t blob_alignment() const { return blob_alignment_; }   // 0 when BLOB_ALIGNMENT is not negotiated
  bool host_visible(VgpuSharedMemory* out) const {
    if (!has_window_) return false;
    *out = window_;
    return true;
  }

  // Capsets (section 7 step 11): the ones the device reported, or none when one entry was invalid.
  uint32_t capset_count() const { return capset_count_; }
  bool capset(uint32_t index, VgpuCapsetInfo* out) const;
  uint64_t capset_mask() const { return capset_mask_; }

  // Display (sections 7, 12, 14).
  uint32_t scanout_count() const { return scanout_count_; }
  // A copy of scanout `index`'s record; false for an index beyond the scanouts.
  bool scanout(uint32_t index, VgpuScanout* out);
  // Asks the device again: GET_EDID for every scanout (EDID negotiated), then GET_DISPLAY_INFO. False when the display information did not
  // come (the records keep their previous contents).
  [[nodiscard]] bool refresh_display();
  // Counts the display changes seen (events and refreshes): the upper layer compares it to notice a hotplug.
  uint32_t display_generation() const { return __atomic_load_n(&display_generation_, __ATOMIC_ACQUIRE); }

  VgpuControl& control() { return control_; }
  // The device's IDs (section 9): resource IDs never reused across every user of the device, context IDs reused after destruction.
  VgpuIdSource& resource_ids() { return resource_ids_; }
  VgpuContextIds& context_ids() { return context_ids_; }
  VgpuTransport& transport() { return transport_; }
  driver::ITimeSource& time() { return *config_.time; }
  bool interrupts_attached() const { return irq_attached_; }
  InterruptMode interrupt_mode() const { return mode_; }
  bool threaded() const { return work_.threaded(); }
  uint32_t config_events() const { return __atomic_load_n(&config_events_, __ATOMIC_RELAXED); }

  // The interrupt routine (public for the polling path and the tests).
  static bool on_interrupt(void* self);
  // The MSI-X routines: a message is never shared, so each only records its cause and signals the work.
  static bool on_config_message(void* self);
  static bool on_queue_message(void* self);
  // Runs pending completion work in the caller (where there is no thread).
  void poll();

 private:
  static void on_work(void* self);
  // One attempt at steps 2-6 (and the interrupts); `messages` false: no MSI-X even where the function has it.
  [[nodiscard]] bool bring_up(bool messages);
  // MSI-X (section 4, 14): lines allocated (once, kept for later starts), table programmed, configuration vector set and read back, routines
  // attached. Fills the two queue vectors; false (nothing left on) when MSI-X cannot be used.
  [[nodiscard]] bool setup_messages(uint16_t* control_vector, uint16_t* cursor_vector);
  void detach_interrupts();
  static void on_idle(void* self);
  void handle_config_change();
  [[nodiscard]] bool read_capsets();
  [[nodiscard]] bool read_display_info();
  void read_edids();
  void fail(Step step);

  VgpuTransport& transport_;
  Settings config_;
  VgpuControl control_;
  VgpuIdSource resource_ids_;
  VgpuContextIds context_ids_;
  driver::DeferredWork work_;
  bool irq_attached_ = false;
  InterruptMode mode_ = InterruptMode::Polling;
  driver::IInterruptLines::MessageLine message_lines_[VgpuPciMessages::kMaxMessages];
  uint32_t message_line_count_ = 0;     // allocated (the interface cannot give them back: kept for every later start)
  bool running_ = false;
  bool suspended_ = false;
  Step failed_ = Step::None;
  uint64_t offered_ = 0, accepted_ = 0;
  uint32_t blob_alignment_ = 0;
  VgpuSharedMemory window_;
  bool has_window_ = false;
  uint32_t capset_count_ = 0;
  uint64_t capset_mask_ = 0;
  VgpuCapsetInfo capsets_[kMaxCapsets];
  uint32_t scanout_count_ = 0;
  VgpuScanout scanouts_[kMaxScanouts];
  kernel::Mutex display_lock_;
  kernel::Mutex config_lock_;             // one display-change handler at a time
  uint32_t pending_causes_ = 0;           // set by the interrupt routine, taken by the work (atomic)
  uint32_t display_generation_ = 0;
  uint32_t config_events_ = 0;
  uint32_t in_work_ = 0;                  // the completion work is running in this or another thread (atomic): wait loops do not pump it again
};

// The unit's registration (VgpuRegistration.cpp; named by Driver.unit): PCI 1af4:1050 and devicetree "virtio,mmio".
void register_virtio_gpu(driver::DriverRegistry& registry);

}  // namespace hardware::virtio_gpu
