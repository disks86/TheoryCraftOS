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

// The TTRX_3485 workaround of a Mali Valhall JM GPU (docs/Hardware/Arm/MaliValhallJm.md section 8 and 16): the parser of Arm's workaround blob
// `valhall-1691526.wa`, the private context its payloads are mapped into at their fixed addresses, and the dummy-job sequence that replaces the
// plain SHADER_PWRON write on G77 r0p0/r0p1, G57 r0p0, G78 r0p0 and G68 r1p0.
//
//   MaliValhallJmDummyJob workaround(allocator, registers, time, mmu);
//   if (workaround.load(image.view(), js_present) != BlobError::None) ...  // refuse the GPU (kbase treats the blob as mandatory)
//   gpu_control.set_shader_power(&workaround);                            // power_on() now runs the sequence
//
// The blob is untrusted input: every offset, and each payload's offset plus size, must lie inside the file; the descriptors are followed at most
// kMaxBlobPayloads times (a loop ends there). The kbase mapping flags of a payload are kept but not interpreted (the document does not describe
// them): each payload is mapped readable, writable and executable.
//
// Calls (shaders_on, gpu_was_reset) come from MaliValhallJmGpuControl::power_on()/soft_reset(), which the device serializes; the job manager must
// have nothing on the hardware then (it never has after a reset, and the device powers the cores on only from there).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmGpuControl.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmMmu.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/StringView.hpp"

namespace hardware::mali_valhall_jm {

inline constexpr StringView kWorkaroundFirmwareName = "valhall-1691526.wa";
inline constexpr uint16_t kBlobSignature = 0x4157;   // "WA"
inline constexpr uint16_t kBlobVersion = 2;
inline constexpr uint64_t kBlobSerialize = 1u << 0, kBlobWaitPowerup = 1u << 1, kBlobLogicalShaderPower = 1u << 2;
inline constexpr uint64_t kBlobKnownFlags = kBlobSerialize | kBlobWaitPowerup | kBlobLogicalShaderPower;
inline constexpr uint32_t kBlobHeaderBytes = 8, kBlobInfoBytes = 24, kBlobDescriptorBytes = 24;
inline constexpr uint32_t kMaxBlobPayloads = 32;
// The sequence's timeouts (section 8): SHADER_READY after the power-on and the power-off, the job's completion (100 tries of 10 us).
inline constexpr uint64_t kDummyPollUs = 10, kDummyPowerTimeoutUs = 10'000;
inline constexpr uint32_t kDummyJobTries = 100;
inline constexpr uint32_t kJsConfigDisableDescriptorWriteBack = 1u << 15;

enum class BlobError : uint8_t {
  None,
  Truncated,         // the header, the info block or a descriptor does not lie inside the file
  BadSignature,
  BadVersion,
  BadFlags,          // a flag bit other than SERIALIZE, WAIT_POWERUP, LOGICAL_SHADER_POWER
  BadPayload,        // a payload outside the file, empty, or at an address that is not page aligned
  TooManyPayloads,   // more than kMaxBlobPayloads descriptors (or a loop)
  BadSlot,           // the job slot is not present
  OutOfMemory,
  MapFailed,         // a payload's fixed address cannot be mapped (overlap, outside the VA space)
};
const char* blob_error_name(BlobError error);

struct BlobPayload {
  uint64_t gpu_address = 0;
  uint32_t bytes = 0;
  uint32_t map_flags = 0;      // kbase memory flags (kept, not interpreted)
  ConstByteView data;          // inside the image given to the parser
};

struct DummyJobBlob {
  uint64_t chain = 0;          // GPU address of the first job
  uint32_t slot = 0;
  uint64_t flags = 0;
  BlobPayload payloads[kMaxBlobPayloads];
  uint32_t payload_count = 0;
};

// The blob format of section 8 (all little-endian, offsets from the start of the file).
[[nodiscard]] BlobError parse_dummy_job_blob(ConstByteView image, DummyJobBlob& out);

enum class DummyJobResult : uint8_t {
  Ok,
  PowerTimeout,      // WAIT_POWERUP: SHADER_READY did not show the cores
  SlotBusy,          // JS_COMMAND_NEXT of the blob's slot was not 0
  NoAddressSpace,    // the blob's context got no address space
  JobTimeout,        // neither the done nor the failed bit within 100 tries
  JobFailed,         // the failed bit
  PowerOffTimeout,   // LOGICAL_SHADER_POWER: the cores did not power off again
};
const char* dummy_job_result_name(DummyJobResult result);

class MaliValhallJmDummyJob final : public IShaderPowerOn {
 public:
  MaliValhallJmDummyJob(allocators::IAllocator& allocator, driver::IRegisterSpace& registers, driver::ITimeSource& time, MaliValhallJmMmu& mmu);
  MaliValhallJmDummyJob(const MaliValhallJmDummyJob&) = delete;
  MaliValhallJmDummyJob& operator=(const MaliValhallJmDummyJob&) = delete;

  // Parses the blob, checks its slot against JS_PRESENT, creates the private context and maps a copy of every payload at its address. Afterwards
  // the image is no longer needed. Nothing is kept on a failure.
  [[nodiscard]] BlobError load(ConstByteView image, uint32_t js_present);
  bool loaded() const { return loaded_; }
  uint64_t flags() const { return blob_flags_; }
  uint32_t slot() const { return slot_; }

  // Steps 1 to 5 of section 8 for `cores`.
  [[nodiscard]] DummyJobResult run(uint64_t cores);
  DummyJobResult last_result() const { return last_result_; }
  uint32_t runs() const { return runs_; }

  // IShaderPowerOn (step 6): without LOGICAL_SHADER_POWER the sequence replaces every SHADER_PWRON write; with it, the sequence runs once on all
  // present cores after each reset and the power-ons are plain writes. A blob that was not loaded leaves a plain write.
  bool shaders_on(uint64_t cores) override;
  void gpu_was_reset() override { ran_since_reset_ = false; }
  // SHADER_PRESENT: the cores the LOGICAL_SHADER_POWER run covers.
  void set_shader_present(uint64_t shader_present) { shader_present_ = shader_present; }

 private:
  void write_mask64(uint32_t offset, uint64_t value);
  [[nodiscard]] bool poll_mask64(uint32_t offset, uint64_t mask, uint64_t expected);

  allocators::IAllocator& allocator_;
  driver::IRegisterSpace& registers_;
  driver::ITimeSource& time_;
  MaliValhallJmMmu& mmu_;
  MaliValhallJmVm vm_;
  List<driver::DmaBuffer> memory_;
  uint64_t chain_ = 0, blob_flags_ = 0, shader_present_ = 0;
  uint32_t slot_ = 0;
  uint32_t runs_ = 0;
  DummyJobResult last_result_ = DummyJobResult::Ok;
  bool loaded_ = false;
  bool ran_since_reset_ = false;
};

}  // namespace hardware::mali_valhall_jm
