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

// What the unit's kernel-to-user handlers (docs/Hardware/Intel/MemoryAndSubmission.md section 17, the IoctlSemantics companion) share.
//
// Boundary: the DRM layer (a request in the status file; it is not in the tree yet) owns the file descriptors and copies the ioctl's own
// argument structure in and out (the size the request code names). The handlers of this unit take that structure as a reference and
// reach every pointer inside it (arrays, extension chains, results) through IIntelMemUserMemory, the process's user memory. Results are
// what the Linux ioctl returns: 0 (or a non-negative count) on success, a negated errno on failure.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUapiI915.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_mem {

// The Linux errno values the handlers return (negated). These are the asm-generic numbers, the same on x86-64, AArch64, RISC-V and
// LoongArch.
namespace err {
inline constexpr int32_t kPerm = 1, kNoEnt = 2, kIntr = 4, kIo = 5, kNxio = 6, kTooBig = 7, kNoExec = 8, kAgain = 11, kNoMem = 12,
                         kAccess = 13, kFault = 14, kBusy = 16, kExist = 17, kNoDev = 19, kInval = 22, kNoSpc = 28, kDeadlock = 35,
                         kTime = 62, kOpNotSupp = 95, kNoBufs = 105, kCanceled = 125;
// ERESTARTSYS: a wait was interrupted by a signal. Kernel-internal: the DRM layer restarts the call or turns it into EINTR.
inline constexpr int32_t kRestartSys = 512;
}  // namespace err

// The process's memory as the handler sees it. Both calls copy the whole range or report failure (an unmapped page, a read-only page
// for write, an address outside the user half): the copy_from_user / copy_to_user of the DRM layer.
class IIntelMemUserMemory {
 public:
  [[nodiscard]] virtual bool read(uint64_t address, ByteView out) = 0;
  [[nodiscard]] virtual bool write(uint64_t address, ConstByteView in) = 0;

 protected:
  ~IIntelMemUserMemory() = default;
};

// One uAPI structure (a generated, naturally aligned mirror of the C structure: every member is a plain integer, so its bytes are the
// ABI) from or to user memory.
template <class T>
[[nodiscard]] bool user_read(IIntelMemUserMemory& user, uint64_t address, T* out) {
  return user.read(address, bytes_of(*out));
}
template <class T>
[[nodiscard]] bool user_write(IIntelMemUserMemory& user, uint64_t address, const T& value) {
  return user.write(address, bytes_of(value));
}

// What the calling process may do (the Linux capabilities the ioctls test).
struct IntelMemCaller {
  bool sys_admin = false;   // CAP_SYS_ADMIN
  bool sys_nice = false;    // CAP_SYS_NICE
  bool perfmon = false;     // perfmon_capable(): CAP_PERFMON or CAP_SYS_ADMIN
  bool drm_master = false;  // the DRM master of the device
};

// i915 extension chains (IoctlSemantics 1.1): every *_EXT ioctl walks a list of i915_user_extension headers. At most 512 links
// (E2BIG for more); a link that cannot be read EFAULT; flags or any reserved word non-zero EINVAL; a `next` pointer whose header would
// run past the end of the address space EFAULT. `handle(name, address, header)` is called for each link and returns 0 or a negated
// errno (EINVAL for a name the ioctl does not know); its error ends the walk. A pointer of 0 ends the chain.
inline constexpr uint32_t kI915MaxExtensions = 512;

template <class Handler>
[[nodiscard]] int32_t walk_i915_extensions(IIntelMemUserMemory& user, uint64_t first, Handler&& handle) {
  uint64_t address = first;
  for (uint32_t links = 0; address != 0; ++links) {
    if (links == kI915MaxExtensions) [[unlikely]] return -err::kTooBig;
    if (address > ~uint64_t{0} - sizeof(uapi_i915::I915UserExtension)) [[unlikely]] return -err::kFault;
    uapi_i915::I915UserExtension ext{};
    if (!user_read(user, address, &ext)) [[unlikely]] return -err::kFault;
    if ((ext.flags | ext.rsvd[0] | ext.rsvd[1] | ext.rsvd[2] | ext.rsvd[3]) != 0) [[unlikely]] return -err::kInval;
    const int32_t result = handle(ext.name, address, ext);
    if (result != 0) [[unlikely]] return result;
    address = ext.next_extension;
  }
  return 0;
}

}  // namespace hardware::intel_mem
