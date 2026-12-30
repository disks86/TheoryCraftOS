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

// The user-space side of the render node, run inside the kernel by the unit's own 3D device (Agx.md 7.3, 9.2, 17, 18 item 2): what Mesa
// does through the DRM file, done here through an AgxFile and its ioctls, so that the device takes exactly the path a Linux program's
// driver takes (every argument block checked by the same decoders).
//
// open() (7.3): GET_PARAMS, the address plan of 9.2 (agx_address_plan), VM_CREATE with the plan's kernel range, the zero page (read-only)
// and the scratch page (read-write) bound at their fixed addresses, QUEUE_CREATE with usc_exec_base at the USC heap, and the binary
// syncobj every submit signals.
//
// Memory (9.2): allocate() makes a VM-private GEM object (WRITEBACK: the CPU view is cached, the kernel and the GPU are coherent on these
// SoCs) and binds it read-write (or read-only) at an address from the general heap or the 4 GiB USC heap, with an unmapped guard page after
// it (the USC heap's first page is never used: offset 0 means "no program"). release() unbinds it and closes the handle; the VM lets the pages go once nothing maps them. The CPU reaches an object through its
// 16 KiB pages (agx_gem_write / agx_gem_read / agx_gem_fill), as a process would through the mmap offset.
//
// submit() (17.4): SUBMIT of one command buffer with the client's syncobj as the only out-sync, then a wait for the fence it got; the result
// is the first error a command reported (14.4). The syncobj is reset before each submit.
//
// Not thread-safe: one caller at a time (the 3D device is serialized by ScheduledDevice, contract 4.3).
#pragma once
#include <stdint.h>
#include "AgxChip.hpp"
#include "AgxDevice.hpp"
#include "Utility/RangeAllocator.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::agx {

namespace client {
inline constexpr uint64_t kZeroPage = 0x100000000ull;      // 9.2: read-only zero page
inline constexpr uint64_t kScratchPage = 0x100004000ull;   // read-write scratch page
inline constexpr uint64_t kPrintfBuffer = 1ull << 36;      // reserved (precompiled programs' printf buffer), never bound here
inline constexpr uint64_t kUscHeapBytes = 1ull << 32;
inline constexpr uint64_t kKernelRangeMin = 32ull << 30;   // the kernel range is max(vm_kernel_min_size, 32 GiB)
inline constexpr uint64_t kGuardBytes = uapi::kPageBytes;  // the unmapped page after each buffer
inline constexpr uint64_t kSubmitTimeoutUs = 10000000;     // a submit waits this long for its commands
inline constexpr uint32_t kGeneralAllocations = 4096;      // buffers live at once in the general heap
inline constexpr uint32_t kUscAllocations = 1024;          // and in the USC heap
}  // namespace client

// Mesa's address space (9.2) for a VM window [vm_start, vm_end).
struct AgxAddressPlan {
  uint64_t zero_page = client::kZeroPage, scratch_page = client::kScratchPage, printf_buffer = client::kPrintfBuffer;
  uint64_t usc_base = 0, usc_bytes = client::kUscHeapBytes;   // usc_exec_base
  uint64_t user_start = 0, user_bytes = 0;                    // the general heap
  uint64_t sparse_ro_offset = 0;                              // the read-only mirror of a heap address sets this bit
  uint64_t kernel_start = 0, kernel_end = 0;
};
// Invalid when the window cannot hold the fixed pages, the USC heap, a general heap and the kernel range (the reference's window can).
[[nodiscard]] Status agx_address_plan(uint64_t vm_start, uint64_t vm_end, uint64_t kernel_min_size, AgxAddressPlan* out);

// drm_asahi_params_global from the bytes GET_PARAMS wrote (17.2): Invalid when shorter than 592 bytes.
[[nodiscard]] Status agx_decode_params_global(ConstByteView bytes, AgxParamsGlobal* out);

// CPU access to an object through its pages. Range for bytes outside the object.
[[nodiscard]] Status agx_gem_write(const AgxGemObject& gem, uint64_t offset, ConstByteView in);
[[nodiscard]] Status agx_gem_read(const AgxGemObject& gem, uint64_t offset, ByteView out);
[[nodiscard]] Status agx_gem_fill(const AgxGemObject& gem, uint64_t offset, uint64_t bytes, uint8_t value);

enum class AgxHeapKind : uint8_t { General, Usc };

// One bound buffer object.
struct AgxClientBuffer {
  uint32_t handle = 0;                 // 0: none
  SharedPointer<AgxGemObject> gem;
  uint64_t gpu = 0;
  uint64_t bytes = 0;                  // what was asked for
  uint64_t mapped = 0;                 // the bound range (whole pages)
  AgxHeapKind heap = AgxHeapKind::General;
  bool valid() const { return handle != 0; }
  [[nodiscard]] Status write(uint64_t offset, ConstByteView in) const { return gem ? agx_gem_write(*gem, offset, in) : Status::Invalid; }
  [[nodiscard]] Status read(uint64_t offset, ByteView out) const { return gem ? agx_gem_read(*gem, offset, out) : Status::Invalid; }
};

class AgxClient {
 public:
  AgxClient(allocators::IAllocator& allocator, AgxDevice& device);
  ~AgxClient() { close(); }
  AgxClient(const AgxClient&) = delete;
  AgxClient& operator=(const AgxClient&) = delete;

  // 7.3. Any failure leaves the client closed with nothing allocated: the ioctl's status (NoDevice once the firmware crashed).
  [[nodiscard]] Status open(uint32_t priority = uapi::kPriorityMedium);
  // Releases the pages, the queue, the VM and the file. Buffers still allocated are freed with the VM.
  void close();
  bool opened() const { return queue_id_ != 0; }

  const AgxParamsGlobal& params() const { return params_; }
  const AgxAddressPlan& plan() const { return plan_; }
  ChipClass chip_class() const { return agx::chip_class(params_.gpu_generation, params_.num_clusters_total); }
  uint32_t vm_id() const { return vm_id_; }
  uint32_t queue_id() const { return queue_id_; }
  AgxFile* file() { return file_.get(); }

  // A buffer of `bytes` (rounded to pages) in `heap`, GPU-writable unless `read_only`. OutOfMemory when the heap or the object table is
  // full; any ioctl failure. Nothing stays allocated on failure.
  [[nodiscard]] Status allocate(uint64_t bytes, AgxHeapKind heap, bool read_only, AgxClientBuffer* out);
  // Unbinds and closes the buffer (no-op for an empty one) and empties it.
  void release(AgxClientBuffer& buffer);
  // The 32-bit USC offset of `gpu` from usc_exec_base (false outside the USC heap).
  [[nodiscard]] bool usc_offset(uint64_t gpu, uint32_t* out) const;

  // Runs a command buffer (10.2) and waits up to `timeout_us`: the first error of its commands, the SUBMIT ioctl's refusal, or TimedOut
  // (the work may still complete later: the syncobj is replaced so a late signal cannot be mistaken for the next submit's).
  [[nodiscard]] Status submit(ConstByteView cmdbuf, uint64_t timeout_us = client::kSubmitTimeoutUs);
  uint64_t submits() const { return submits_; }
  uint32_t live_buffers() const { return general_.allocation_count() + usc_.allocation_count(); }

 private:
  [[nodiscard]] Status ioctl(uint32_t number, ByteView block);
  [[nodiscard]] Status bind(uint32_t handle, uint64_t offset, uint64_t range, uint64_t address, uint32_t flags);
  [[nodiscard]] Status make_sync();

  allocators::IAllocator& allocator_;
  AgxDevice& device_;
  UniquePointer<AgxFile> file_;
  AgxParamsGlobal params_;
  AgxAddressPlan plan_;
  uint32_t vm_id_ = 0, queue_id_ = 0, sync_ = 0;
  AgxClientBuffer zero_, scratch_;
  RangeAllocator<client::kGeneralAllocations> general_;
  RangeAllocator<client::kUscAllocations> usc_;
  uint64_t submits_ = 0;
};

}  // namespace hardware::agx
