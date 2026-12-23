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

// The kernel-to-user interfaces of 17 at the level both of them share: reading and writing the fields of an argument structure
// (the generated layouts of AmdCoreUapiTables.hpp) in the bytes copied from user memory, the ioctl request code and how a request is
// matched to the kernel's table and its argument buffer sized (render node 17.1 and /dev/kfd 17.2), and the render-node rules of 17.1
// that do not need a device: the interface version, the tiling-flag macros, the device-info flags and the INFO READ_MMR_REG request.
// Errors are the negative Linux errno values the ioctls return.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreUapiTables.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_core {

namespace uapi_err {
inline constexpr int kEperm = -1, kEnoent = -2, kEsrch = -3, kEbadf = -9, kEnomem = -12, kEacces = -13, kEfault = -14,
                     kEbusy = -16, kEexist = -17, kEnodev = -19, kEinval = -22, kEnotty = -25, kEnospc = -28,
                     kEopnotsupp = -95, kEaddrinuse = -98, kEtime = -62, kEagain = -11, kEalready = -114;
// ENOTSUPP: the kernel-internal 524 (not EOPNOTSUPP) that CREATE_QUEUE returns for an unknown queue type (17.2.4).
inline constexpr int kEnotsupp = -524;
}  // namespace uapi_err

// --- fields --------------------------------------------------------------------------------------------------------------------------
// Element `index` of an integer field (1, 2, 4 or 8 bytes, little-endian; a signed field is sign-extended). Empty when the field is
// not an integer, the index is past its count, or the bytes are too short.
[[nodiscard]] Optional<uint64_t> uapi_get(ConstByteView bytes, const uapi::UapiField& field, uint32_t index = 0);
// Writes element `index` (the low bytes of `value`). False in the same cases.
[[nodiscard]] bool uapi_put(ByteView bytes, const uapi::UapiField& field, uint64_t value, uint32_t index = 0);
// The bytes of a nested structure or array member (empty view when they do not fit).
ConstByteView uapi_bytes(ConstByteView bytes, const uapi::UapiField& field);

// --- ioctl requests ------------------------------------------------------------------------------------------------------------------
// The Linux encoding: dir << 30 | size << 16 | type << 8 | nr.
struct IoctlCode {
  uint32_t direction = 0, size = 0, type = 0, nr = 0;
};
constexpr IoctlCode ioctl_decode(uint32_t request) {
  return IoctlCode{request >> 30, (request >> 16) & 0x3FFF, (request >> 8) & 0xFF, request & 0xFF};
}
constexpr uint32_t ioctl_encode(uint32_t direction, uint32_t size, uint32_t type, uint32_t nr) {
  return direction << 30 | (size & 0x3FFF) << 16 | (type & 0xFF) << 8 | (nr & 0xFF);
}

// How one call is carried out: which table entry, how many bytes are copied in from the caller (`in_bytes`) and back to it
// (`out_bytes`), and the size of the kernel's zero-filled argument buffer (`kernel_bytes`). The kernel's own definition of the
// ioctl decides the direction, never the caller's; the caller's size decides how much is copied. A caller with an older, smaller
// structure gets the new fields as zeros; a larger one has the excess ignored.
struct IoctlPlan {
  const uapi::UapiIoctl* ioctl = nullptr;
  uint32_t in_bytes = 0, out_bytes = 0, kernel_bytes = 0;
};
// /dev/kfd (17.2): numbers from AMDKFD_COMMAND_START to before AMDKFD_COMMAND_END, anything else ENOTTY. A direction the kernel's
// definition has copies the caller's whole size that way; the buffer is the larger of the two sizes.
[[nodiscard]] int kfd_ioctl_plan(uint32_t request, IoctlPlan& out);
// The render node: a type other than 'd' is ENOTTY; a number outside the driver range (DRM_COMMAND_BASE to before
// DRM_COMMAND_END) is a DRM core ioctl, not the driver's (kDrmCoreIoctl); a driver number with no amdgpu ioctl is EINVAL. Data is
// copied in (out) only when both the caller's and the kernel's codes have that direction; the buffer is the largest of the in, out
// and kernel sizes.
inline constexpr int kDrmCoreIoctl = 1;
inline constexpr uint32_t kDrmCommandEnd = 0xA0;
[[nodiscard]] int drm_ioctl_plan(uint32_t request, IoctlPlan& out);
// The argument buffer of a plan: the caller's first in_bytes, the rest of kernel_bytes zero. kEfault when `user` is shorter than
// in_bytes; kEinval when `kernel` is smaller than kernel_bytes.
[[nodiscard]] int ioctl_prepare_argument(const IoctlPlan& plan, ConstByteView user, ByteView kernel);
// What goes back to the caller after the call: the first out_bytes of the kernel buffer (empty when nothing is copied out).
ConstByteView ioctl_result_bytes(const IoctlPlan& plan, ConstByteView kernel);

// --- render node (17.1) --------------------------------------------------------------------------------------------------------------
inline constexpr uint32_t kRenderNodeVersionMajor = 3, kRenderNodeVersionMinor = 65;

// AMDGPU_TILING_SET / AMDGPU_TILING_GET with a field's shift and mask (AMDGPU_TILING_<field>_SHIFT / _MASK).
constexpr uint64_t tiling_set(uint64_t shift, uint64_t mask, uint64_t value) { return (value & mask) << shift; }
constexpr uint64_t tiling_get(uint64_t tiling, uint64_t shift, uint64_t mask) { return (tiling >> shift) & mask; }

// The device-info flags (`ids_flags` of drm_amdgpu_info_device).
enum class VirtualizationMode : uint8_t { kPf, kVf, kPassthrough };
struct DeviceInfoFlags {
  bool fusion = false;                    // APU
  bool preemption = false;
  bool tmz = false;
  bool conformant_trunc_coord = false;
  bool gang_submit = false;
  VirtualizationMode mode = VirtualizationMode::kPf;
};
uint64_t device_info_ids_flags(const DeviceInfoFlags& flags);

// Entity slots of a context per IP type (an IB's `ring` must be below it; CS, INFO HW_IP_INFO's available rings): GFX 1, COMPUTE 4,
// DMA 2, the others 1; 0 for a number that is no IP type.
uint32_t cs_entities_per_ip(uint32_t hw_ip);
// The IBs one job of an IP type may have (CS; INFO MAX_IBS): GFX 192 (at least 192 for old RADV), COMPUTE 125, VCN_JPEG 16, others 49.
uint32_t cs_max_ibs(uint32_t hw_ip);

// INFO READ_MMR_REG: up to 128 consecutive registers from the per-SoC allow list, optionally on one shader engine (bits 7:0 of
// `instance`) and array (bits 15:8); a field with every bit set broadcasts. The SE must be below 4 and the array below 2 otherwise.
inline constexpr uint32_t kReadMmrMaxCount = 128;
inline constexpr uint32_t kGfxMaxShaderEngines = 4, kGfxMaxArraysPerEngine = 2;
inline constexpr uint32_t kReadMmrBroadcast = 0xFFFFFFFFu;
struct ReadMmrRequest {
  uint32_t dword_offset = 0, count = 0;
  uint32_t se = kReadMmrBroadcast, sh = kReadMmrBroadcast;   // kReadMmrBroadcast: all
};
// Decodes and checks the request part of drm_amdgpu_info (query AMDGPU_INFO_READ_MMR_REG). 0 or kEinval.
[[nodiscard]] int read_mmr_decode(ConstByteView info, ReadMmrRequest& out);
// The register read of one allowed offset; false when the offset is not on the allow list.
class IReadMmrSource {
 public:
  [[nodiscard]] virtual bool read(uint32_t se, uint32_t sh, uint32_t dword_offset, uint32_t* value) = 0;

 protected:
  constexpr IReadMmrSource() = default;
  ~IReadMmrSource() = default;
};
// Reads the registers into `out` (count words, little-endian) and returns the bytes to copy to the caller: min(return_size,
// count * 4). kEfault when an offset is not allowed (the reads stop there), kEinval when `out` is too small.
[[nodiscard]] int read_mmr_run(const ReadMmrRequest& request, IReadMmrSource& source, uint32_t return_size, ByteView out,
                               uint32_t* copy_bytes);

}  // namespace hardware::amd_core
