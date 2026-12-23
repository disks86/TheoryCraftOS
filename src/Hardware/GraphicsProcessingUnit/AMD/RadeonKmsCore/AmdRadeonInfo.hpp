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

// The Radeon INFO request (docs/Hardware/AMD/RadeonKmsCore.md section 17, Uapi companion): every request number, which families
// answer it, the inputs read from the caller's value pointer (CRTC_FROM_ID, WANT_HYPERZ, WANT_CMASK, RING_WORKING, READ_REG), the
// width of each answer (32 bits, 64 bits, or the 32- and 16-word tile arrays), the exclusive Hyper-Z and CMASK grants, and the
// per-family READ_REG whitelist.
//
// The values are the family unit's: the configuration it read at start (AmdRadeonInfoFacts) and the live state (IAmdRadeonInfoState).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonCs.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonFamily.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::amd_radeon {

namespace info {
inline constexpr uint32_t kDeviceId = 0x00, kNumGbPipes = 0x01, kNumZPipes = 0x02, kAccelWorking = 0x03, kCrtcFromId = 0x04,
                          kAccelWorking2 = 0x05, kTilingConfig = 0x06, kWantHyperz = 0x07, kWantCmask = 0x08, kClockCrystalFreq = 0x09,
                          kNumBackends = 0x0a, kNumTilePipes = 0x0b, kFusionGartWorking = 0x0c, kBackendMap = 0x0d, kVaStart = 0x0e,
                          kIbVmMaxSize = 0x0f, kMaxPipes = 0x10, kTimestamp = 0x11, kMaxSe = 0x12, kMaxShPerSe = 0x13,
                          kFastfbWorking = 0x14, kRingWorking = 0x15, kSiTileModeArray = 0x16, kSiCpDmaCompute = 0x17,
                          kCikMacrotileModeArray = 0x18, kSiBackendEnabledMask = 0x19, kMaxSclk = 0x1a, kVceFwVersion = 0x1b,
                          kVceFbVersion = 0x1c, kNumBytesMoved = 0x1d, kVramUsage = 0x1e, kGttUsage = 0x1f, kActiveCuCount = 0x20,
                          kCurrentGpuTemp = 0x21, kCurrentGpuSclk = 0x22, kCurrentGpuMclk = 0x23, kReadReg = 0x24,
                          kVaUnmapWorking = 0x25, kGpuResetCounter = 0x26;
}  // namespace info

// 17: whether READ_REG may read `offset` on this chip (the per-family whitelist; nothing before R600).
bool read_reg_allowed(const AmdRadeonChip& chip, uint32_t offset);

// What the family read from the chip at start (the "config" of each generation).
struct AmdRadeonInfoFacts {
  uint32_t num_gb_pipes = 0, num_z_pipes = 0;          // R300 to R500
  uint32_t tile_config = 0;                            // R600 and later
  uint32_t max_backends = 0;                           // R600 to Evergreen
  uint32_t max_backends_per_se = 0, max_shader_engines = 0;   // Cayman and later
  uint32_t evergreen_num_ses = 1;                      // Cedar to Caicos
  uint32_t max_tile_pipes = 0, backend_map = 0;
  uint32_t max_pipes = 0;                              // pipes per SIMD before Tahiti, compute units per shader array from Tahiti
  uint32_t max_sh_per_se = 0;                          // Tahiti and later
  uint32_t active_cus = 1;                             // active SIMDs before Tahiti, compute units from Tahiti
  uint32_t backend_enable_mask = 0;                    // Tahiti and later
  uint32_t tile_mode_array[32] = {};                   // Tahiti and later
  uint32_t macrotile_mode_array[16] = {};              // Bonaire and later
  uint32_t reference_clock_10khz = 0;                  // the crystal (or the GPU's xclk) in units of 10 kHz
  uint32_t max_sclk_10khz = 0;                         // the DPM maximum on AC, or the default engine clock
  uint32_t vce_fw_version = 0, vce_fb_version = 0;
  bool new_firmware = false;                           // Hawaii with the new-format firmware (ACCEL_WORKING2 answers 3)
  bool fastfb_working = false;
};

// The live answers.
class IAmdRadeonInfoState {
 public:
  virtual bool accel_working() = 0;
  virtual uint64_t gpu_clock_counter() = 0;
  virtual uint64_t bytes_moved() = 0;
  virtual uint64_t vram_usage() = 0;
  virtual uint64_t gtt_usage() = 0;
  // Millidegrees Celsius; false when the chip has no sensor (the answer is 0 then).
  virtual bool temperature(int32_t* millicelsius) = 0;
  virtual uint32_t current_sclk_10khz() = 0;
  virtual uint32_t current_mclk_10khz() = 0;
  virtual uint32_t reset_counter() = 0;
  virtual bool ring_ready(RingIndex ring) = 0;
  // The hardware CRTC index of the KMS CRTC object `object_id`; false if no CRTC has that id.
  virtual bool crtc_from_object(uint32_t object_id, uint32_t* index) = 0;
  virtual uint32_t read_register(uint32_t offset) = 0;

 protected:
  IAmdRadeonInfoState() = default;
  ~IAmdRadeonInfoState() = default;
};

class AmdRadeonInfo {
 public:
  AmdRadeonInfo(const AmdRadeonChip& chip, const AmdRadeonInfoFacts& facts, IAmdRadeonInfoState& state)
      : chip_(chip), facts_(facts), state_(state) {}

  // One INFO ioctl: `info` is the 16-byte drm_radeon_info (request, pad, value pointer); inputs are read from and the answer written
  // to the value pointer through `memory`. `client` identifies the open file (for the Hyper-Z and CMASK grants; never 0).
  [[nodiscard]] CsError query(ConstByteView info, IAmdRadeonUserMemory& memory, uint64_t client);
  // The client closed the device: its grants are released.
  void forget_client(uint64_t client);
  uint64_t hyperz_owner() const;
  uint64_t cmask_owner() const;

 private:
  [[nodiscard]] CsError grant(uint64_t* owner, uint32_t* value, uint64_t client);

  AmdRadeonChip chip_;
  AmdRadeonInfoFacts facts_;
  IAmdRadeonInfoState& state_;
  mutable kernel::Mutex lock_;
  uint64_t hyperz_owner_ = 0, cmask_owner_ = 0;
};

// GEM_VA (17, 9.3): the 24-byte drm_radeon_gem_va checked before the buffer is looked up. On any refusal the caller writes
// `operation` = RADEON_VA_RESULT_ERROR (1) back. NoVm: VM is not enabled (-ENOTTY); Invalid: a non-zero VM id, an address in the
// reserved 8 MiB, VALID or SYSTEM among the flags, or an operation other than MAP (1) and UNMAP (2), or a truncated request (-EINVAL).
// The page flags the mapping then gets are recomputed from the placement (vm_entry_flags); only READABLE, WRITEABLE and SNOOPED of
// the request count.
enum class GemVaStatus : uint8_t { Ok, NoVm, Invalid };
struct GemVaRequest {
  uint32_t handle = 0, operation = 0, vm_id = 0, flags = 0;
  uint64_t offset = 0;
};
[[nodiscard]] GemVaStatus gem_va_check(ConstByteView request, bool vm_enabled, GemVaRequest* out);
int gem_va_errno(GemVaStatus status);   // 0, -25, -22
// The 24 bytes with `operation` replaced by `result` (RADEON_VA_RESULT_OK 0, ERROR 1, VA_EXIST 2), for the copy back to the caller.
[[nodiscard]] bool gem_va_with_result(ConstByteView request, uint32_t result, ByteView out);

}  // namespace hardware::amd_radeon
