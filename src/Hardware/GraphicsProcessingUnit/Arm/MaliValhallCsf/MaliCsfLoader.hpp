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

// The Mali CSF firmware in GPU memory (docs/Hardware/Arm/MaliValhallCsf.md 8.3): one buffer per IFACE section, mapped into the MCU VM at the
// section's VA with the attributes of its flags, the file data copied to its start and the rest zeroed for ZERO sections, cleaned to memory before
// the MCU runs; the copy of the file kept for the life of the device, so that a slow reset can reload every section (8.3 step 4); and the host's
// view of the sections (SHARED ones by rule, the others because RAM is mapped 1:1), through which the CONFIG and TRACE_BUFFER variables and the
// core-dump save area are reached (8.2).
//
//   MaliCsfFirmwareLoader firmware(allocator);
//   FirmwareError error;
//   if (firmware.load(file, mcu_vm, &error) != Status::Ok) ...     // the VM must not be active yet (no AS0)
//   ByteView shared = firmware.shared_view();                       // the interface section at 0x04000000 (8.5)
//   ...
//   if (firmware.reload() != Status::Ok) ...                        // slow reset, MCU stopped
//   (void)firmware.unload(mcu_vm);                                  // AS0 disabled first
//
// Word overrides: a value the host puts into the firmware's memory (a CONFIG value, a trace-buffer description, 8.2) is written at once and again
// after every reload, which would otherwise put the image's value back.
//
// PROT sections (protected memory, 10.11) are not loaded: this OS has no protected-memory allocator (an open gap of the unit), so the MCU VM has
// nothing at their VAs, as with panthor.
//
// Not synchronized: the owner (the device's start, reset and configuration paths) serializes it. The views stay valid until unload().
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfMmu.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfStatus.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware::mali_csf {

class MaliCsfFirmwareLoader {
 public:
  static constexpr uint32_t kMaxOverrides = 64;

  explicit MaliCsfFirmwareLoader(allocators::IAllocator& allocator) : allocator_(allocator), file_(allocator) {}
  // (unmap first with unload(); the buffers go back to the allocator here)
  ~MaliCsfFirmwareLoader() = default;
  MaliCsfFirmwareLoader(const MaliCsfFirmwareLoader&) = delete;
  MaliCsfFirmwareLoader& operator=(const MaliCsfFirmwareLoader&) = delete;

  // 8.3 steps 1..3: copies `file`, parses it (8.2), and loads every non-empty section that is not PROT into `vm` (an MCU VM that is not active on an
  // AS). BadFirmware with `*error` set when the image breaks a rule of 8.2; OutOfMemory; InvalidArgument for a VM that is not an initialised MCU VM,
  // or Busy for one that is active or a loader that holds an image already. On failure nothing stays allocated or mapped.
  [[nodiscard]] Status load(ConstByteView file, MaliCsfVm& vm, FirmwareError* error);
  // 8.3 step 4 (slow reset, the MCU stopped): every loaded section, read-only ones included, copied again from the kept file data (zero fill for
  // ZERO), the overrides written again, cleaned. InvalidArgument when nothing is loaded.
  [[nodiscard]] Status reload();
  // Takes every section out of `vm` and frees it. Busy while `vm` is active on an AS (the MCU might still run).
  [[nodiscard]] Status unload(MaliCsfVm& vm);
  bool loaded() const { return loaded_count_ != 0; }

  const FirmwareImage& image() const { return image_; }
  uint32_t loaded_sections() const { return loaded_count_; }
  uint32_t skipped_protected() const { return skipped_protected_; }
  uint32_t reloads() const { return reloads_; }

  // The host's view of [va, va + length) of a loaded section; empty when no loaded section holds all of it.
  ByteView host_view(uint32_t va, uint32_t length) const;
  // The interface section (SHARED, MCU VA 0x04000000; 8.3 step 3).
  ByteView shared_view() const;
  // The bus address of the buffer behind the loaded section at `va` (for an uncached host mapping of the interface section); 0 when there is none.
  uint64_t bus_address(uint32_t va) const;

  // A 32-bit word of the firmware's memory, read after dropping the CPU's copy of its line (the MCU may have written it). False when no loaded
  // section holds it or it is not 4-byte aligned.
  [[nodiscard]] bool read_word(uint32_t va, uint32_t* out) const;
  // Writes the word and cleans its line (the MCU sees it); not kept over a reload.
  [[nodiscard]] bool write_word(uint32_t va, uint32_t value);
  // Writes the word now and after every reload. InvalidArgument for a word no loaded section holds; OutOfMemory when the override table is full.
  [[nodiscard]] Status set_override(uint32_t va, uint32_t value);
  uint32_t override_count() const { return override_count_; }

 private:
  struct Loaded {
    uint32_t section = 0;      // index into image_.sections
    driver::DmaBuffer buffer;
    bool mapped = false;
  };
  void fill(Loaded& loaded, bool first);
  void apply_overrides(const Loaded& loaded);
  const Loaded* loaded_at(uint32_t va, uint32_t length) const;
  void release_all(MaliCsfVm* vm);

  allocators::IAllocator& allocator_;
  ByteBuffer file_;
  FirmwareImage image_;
  Loaded loaded_[FirmwareImage::kMaxSections];
  uint32_t loaded_count_ = 0, skipped_protected_ = 0, reloads_ = 0;
  struct Override {
    uint32_t va = 0, value = 0;
  };
  Override overrides_[kMaxOverrides];
  uint32_t override_count_ = 0;
};

}  // namespace hardware::mali_csf
