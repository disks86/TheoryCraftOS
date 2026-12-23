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

// What the Adreno GMU unit needs from the Qualcomm secure world (TrustZone, reached through SCM calls) and from the GPU's own memory manager
// (docs/Hardware/Qualcomm/AdrenoGmu.md sections 7.5, 8.2, 8.6 and 15.9). Both are implemented outside this unit: the SCM transport and the
// peripheral-authentication (PAS) loader of MDT/MBN images by a Qualcomm SoC support unit, the GPU buffers by the family unit that owns the GPU's
// address space (integration requests in docs/Hardware/Status/Qualcomm/AdrenoGmu.md). Tests use tests/FakeAdrenoGmuSecureWorld.hpp.
#pragma once
#include <stdint.h>
#include "Utility/ArrayView.hpp"
#include "Utility/StringView.hpp"

namespace hardware::adreno_gmu {

enum class SecureStatus : uint8_t {
  Ok,
  NotReady,       // the service is not up yet: try again later (probe deferral)
  NotSupported,   // the secure world does not offer this (the platform has no zap shader, no GPU init-registers service)
  TooLarge,       // the image does not fit the reserved region
  NoImage,        // the named image (or one of its segments) does not exist
  Failed,         // any other error the secure world returned
};
const char* secure_status_name(SecureStatus status);

// The GPU's peripheral-authentication id (section 8.6).
inline constexpr uint32_t kGpuPasId = 13;

class IAdrenoGmuSecureWorld {
 public:
  // False when there is no secure world at all (no SCM conduit): the "no zap shader" and "no secure init" paths are then taken.
  virtual bool present() const = 0;
  // The PAS service is up (section 8.6 step 2).
  virtual SecureStatus pas_ready() = 0;
  // Section 8.6 steps 4-6: finds `name` (directly when `direct`, otherwise through the loader fallbacks of section 8.1; the split `.b00`...
  // segments next to the `.mdt`), checks the total load size against the reserved `memory-region` of the zap-shader node, loads the segments into
  // it for PAS `pas_id`, and asks the secure world to authenticate and start it.
  virtual SecureStatus load_and_start(uint32_t pas_id, StringView name, bool direct) = 0;
  // SCM service 0x28 command 0x01 (section 15.9): the GPU init-registers request with the given request bits.
  virtual SecureStatus gpu_init_registers(uint32_t request) = 0;
  // From the 6XX_GEN1 family on (section 8.6): set the GPU SMMU aperture for context bank `bank`. Only logged on failure.
  virtual SecureStatus set_gpu_aperture(uint32_t bank) = 0;

 protected:
  IAdrenoGmuSecureWorld() = default;
  ~IAdrenoGmuSecureWorld() = default;
};

// A GPU buffer mapped read-only for the GPU and write-combined for the host (section 8.2): the SQE and AQE images live in one.
struct GpuBuffer {
  ByteView host;            // the host view, `bytes` long
  uint64_t gpu_address = 0;
};
class IAdrenoGmuGpuMemory {
 public:
  // A buffer of `bytes` the GPU may only read. False when the GPU address space or memory is exhausted.
  [[nodiscard]] virtual bool allocate_read_only(uint64_t bytes, GpuBuffer* out) = 0;
  // A buffer of `bytes` the GPU may read and write, host view write-combined. `privileged`: only the CP's privileged accesses reach it (the
  // power-up list of section 9.3); otherwise ordinary GPU memory (the crash-dumper buffer of section 9.4). False when exhausted.
  [[nodiscard]] virtual bool allocate_writable(uint64_t bytes, bool privileged, GpuBuffer* out) = 0;
  virtual void release(const GpuBuffer& buffer) = 0;

 protected:
  IAdrenoGmuGpuMemory() = default;
  ~IAdrenoGmuGpuMemory() = default;
};

}  // namespace hardware::adreno_gmu
