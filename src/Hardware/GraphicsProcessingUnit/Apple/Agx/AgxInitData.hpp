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

// The InitData tree the GPU firmware receives at start (Agx.md 7.2 steps 8 to 10, 8.4, 8.5; Agx.Firmware.md 10 and 12).
//
// build() allocates every structure from its kernel heap (8.4), writes the values of Agx.Firmware.md section 12 (AgxInitValues.hpp) and
// the structures 8.4 describes as driver steps (the shared tables, the performance states, power zones, leakage coefficients, T81xx
// data, the UAT geometry), creates the channel rings of 10.9 and writes their descriptors into RuntimePointers and FwStatus (step 9),
// maps the firmware's I/O windows and the SRAM and records them in HwDataB (step 10), and maps the buffer-manager control page (step 8).
// Every layout access goes through the generated tables; a value that does not fit its field, or a field missing in the selected
// combination, fails the build with Invalid instead of writing elsewhere.
//
// Everything stays allocated and mapped until release(), which may run only once the firmware can no longer use it (8.2).
// Not thread-safe: the device builds it once at probe.
#pragma once
#include <stdint.h>
#include "AgxChip.hpp"
#include "AgxFirmwareSpace.hpp"
#include "AgxFirmwareStruct.hpp"
#include "AgxIdentity.hpp"
#include "AgxPower.hpp"

namespace hardware::agx {

// Globals fault_control (Agx.md 14.2): the macOS value the reference driver's module parameter defaults to.
inline constexpr uint32_t kDefaultFaultControl = 0xb;

// The firmware's numbering of the GPU core types (HwDataB gpu_core_id); 0 for a name outside it. See the status file: the document names
// the cores but not their numbers.
uint32_t gpu_core_code(const char* core);

struct AgxInitInputs {
  const ChipConfig* chip = nullptr;
  GpuIdentity identity;
  FirmwareLayout layout;
  AgxPowerConfig power;
  uint64_t ttb_base = 0;        // the `ttbs` region's address (HwDataB uat_ttb_base)
  uint32_t fault_control = kDefaultFaultControl;
};

// One ring of 10.9: its state structure(s) and its messages.
struct AgxChannelMemory {
  AgxAllocation state, ring;
  AgxKernelHeap state_heap = AgxKernelHeap::Shared, ring_heap = AgxKernelHeap::Shared;
  uint32_t message_bytes = 0, count = 0;
};

class AgxInitData {
 public:
  static constexpr uint32_t kPriorities = 4, kPipeTypes = 3;   // vertex, fragment, compute
  enum class Ring : uint8_t { DeviceControl, FwCtl, Event, FirmwareLog, KernelTrace, Statistics, Count };

  explicit AgxInitData(AgxFirmwareSpace& space) : space_(space) {}
  ~AgxInitData() { release(); }
  AgxInitData(const AgxInitData&) = delete;
  AgxInitData& operator=(const AgxInitData&) = delete;

  // Builds the whole tree in `space` (initialized, not yet in use by the firmware). Invalid for inputs the layout cannot hold (see the
  // header comment) or a chip/layout pair that select_firmware_layout() would not give; OutOfMemory leaves nothing allocated or mapped.
  [[nodiscard]] Status build(const AgxInitInputs& inputs);
  // Frees every structure. Only once the firmware stopped (8.2); the I/O windows stay mapped until the address space shuts down.
  void release();
  bool built() const { return built_; }

  fw::Combination combination() const { return combination_; }
  uint64_t initdata_gpu() const { return objects_[kInitDataObject].gpu; }
  // The firmware structures, for the parts that use them later (halt flags, pending submissions, statistics).
  AgxFwView initdata();
  AgxFwView runtime_pointers();
  AgxFwView globals();
  AgxFwView fw_status();
  AgxFwView hwdata_a();
  AgxFwView hwdata_b();
  uint64_t object_gpu(uint32_t object) const { return object < kObjectCount ? objects_[object].gpu : 0; }

  const AgxChannelMemory& pipe(uint32_t priority, uint32_t pipe_type) const { return pipes_[priority % kPriorities][pipe_type % kPipeTypes]; }
  const AgxChannelMemory& ring(Ring which) const { return rings_[static_cast<uint32_t>(which)]; }
  const AgxAllocation& firmware_log_payload() const { return fwlog_payload_; }
  // The I/O windows of step 10, in table order: slot, firmware address (with the sub-page offset), total bytes.
  struct IoWindow {
    uint32_t slot = 0;
    uint64_t va = 0, bytes = 0;
  };
  uint32_t io_window_count() const { return io_window_count_; }
  const IoWindow& io_window(uint32_t i) const { return io_windows_[i < kMaxIoWindows ? i : 0]; }
  uint64_t sram_va() const { return sram_va_; }

  // Object indices beyond init::Object (the structures that are not a value of another one).
  static constexpr uint32_t kInitDataObject = 14, kObjectCount = 15;
  static constexpr uint32_t kMaxIoWindows = 32;

 private:
  struct Object {
    uint64_t gpu = 0;
    ByteView cpu;
    AgxKernelHeap heap = AgxKernelHeap::Private;
  };
  [[nodiscard]] Status allocate(AgxKernelHeap heap, uint64_t bytes, Object* out);
  [[nodiscard]] Status allocate_channel(AgxKernelHeap state_heap, uint64_t state_bytes, AgxKernelHeap ring_heap, uint32_t message_bytes, uint32_t count,
                                        AgxChannelMemory* out);
  [[nodiscard]] Status allocate_all(const AgxInitInputs& inputs);
  [[nodiscard]] Status write_all(const AgxInitInputs& inputs);
  [[nodiscard]] Status map_io(const AgxInitInputs& inputs, AgxFwView& hwdata_b);
  AgxFwView view(uint32_t object, const fw::Layout& layout);
  void free_one(AgxKernelHeap heap, AgxAllocation& allocation);

  AgxFirmwareSpace& space_;
  fw::Combination combination_ = fw::Combination::G13_V12_3;
  bool built_ = false;
  Object objects_[kObjectCount];
  AgxChannelMemory pipes_[kPriorities][kPipeTypes];
  AgxChannelMemory rings_[static_cast<uint32_t>(Ring::Count)];
  AgxAllocation fwlog_payload_;
  IoWindow io_windows_[kMaxIoWindows];
  uint32_t io_window_count_ = 0;
  uint64_t sram_va_ = 0;
  bool buffer_manager_mapped_ = false;
};

}  // namespace hardware::agx
