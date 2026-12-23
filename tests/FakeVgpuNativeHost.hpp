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

// A DRM native-context host for tests/FakeVgpuDevice.hpp, written from docs/Hardware/Virtual/VirtioGpu.md section 10 ("DRM native
// contexts": guest steps 3-7 as the host sees them, and the host checks 1-7) and the shared structures of VirtioGpu.NativeContext.md, not
// from the unit's code. It attaches to the device model's assumption-16 hooks:
//  - the control page: the first HOST3D blob of a capset-6 context with blob_id 0; refused unless its flags are exactly MAPPABLE and it holds
//    the driver's shared structure; a second one is refused. On creation the host writes seqno 0 and rsp_mem_offset = the shared structure's
//    size (virglrenderer's choice; the document only says the area starts there).
//  - SUBMIT_3D streams of the context are walked request by request (checks 1-3: length, alignment of len and rsp_off, cmd below the
//    driver's count). Each request is copied, padded with zeros to the host's structure (check 4) and handed to `handler`; a response is
//    built in host memory and copied into [rsp_mem_offset + rsp_off, + len) after the handler succeeded and only up to the len the guest
//    pre-wrote (check 5); then seqno is stored (check 6). A failed check or handler stops the walk (the requests after it are not executed).
//  - a "new BO" request (msm/amdgpu/i915/asahi GEM_NEW, i915 GEM_CREATE(_EXT)) registers its blob_id as an allocation of the context, so
//    that the following CREATE_BLOB with that blob_id is accepted.
// Everything the guest does that the protocol forbids (a seqno that does not rise by one per request, a response len that was not
// pre-written, ...) is recorded in violations(); what the host would merely refuse is in refusals().
#pragma once
#include <stdint.h>
#include <string.h>
#include <functional>
#include <string>
#include <vector>
#include "FakeVgpuDevice.hpp"

namespace drivertest {

class FakeVgpuNativeHost {
 public:
  struct Driver {
    uint32_t context_type;
    uint32_t alignment;       // host check 2
    uint32_t commands;        // cmd < commands
    uint32_t shmem_size;      // the driver's shared structure
    int32_t async_error;      // offset of async_error, -1 if none
    std::vector<uint32_t> fixed_sizes;   // the host's structure size per cmd (index cmd; 0: no handler)
  };
  // The four drivers of the device transport, from the companion's tables.
  static Driver msm() {
    return {1, 4, 12, 16, 8, {0, 16, 20, 40, 32, 24, 24, 36, 32, 28, 24, 24}};
  }
  static Driver amdgpu() {
    return {2, 8, 11, 88, 8, {0, 48, 56, 64, 32, 40, 24, 24, 24, 32, 56}};
  }
  static Driver i915() {
    return {3, 4, 12, 16, -1, {0, 24, 24, 32, 32, 40, 24, 48, 24, 24, 0, 0}};
  }
  static Driver asahi() {
    return {4, 4, 8, 16, 8, {0, 16, 20, 40, 48, 28, 32, 56}};
  }

  struct Request {
    uint32_t cmd = 0, len = 0, seqno = 0, rsp_off = 0;
    uint32_t ring = 0;            // the SUBMIT_3D's ring (FLAG_INFO_RING_IDX), 0 otherwise
    uint64_t fence_flags = 0;     // the SUBMIT_3D header flags
    std::vector<uint8_t> bytes;   // padded to the host's structure size (check 4)
  };
  explicit FakeVgpuNativeHost(FakeVgpuDevice& device, Driver driver) : device_(device), driver_(driver) {
    device.on_submit = [this](uint32_t ctx, uint32_t capset, const FakeVgpuDevice::Submit& s, std::vector<uint64_t>& allocations) {
      submit(ctx, capset, s, allocations);
    };
    device.on_blob_created = [this](uint32_t ctx, uint32_t id, const FakeVgpuDevice::Resource& blob) { return blob_created(ctx, id, blob); };
  }
  ~FakeVgpuNativeHost() {
    device_.on_submit = nullptr;
    device_.on_blob_created = nullptr;
  }

  // The request's response (its bytes after the 4-byte len, which the host fills in); return false to fail the request.
  std::function<bool(const Request&, std::vector<uint8_t>* response)> handler;
  // Response sizes the host builds per cmd (0: none); the default handler writes ret 0 and zeros.
  std::vector<uint32_t> response_sizes;
  uint32_t rsp_mem_offset_override = 0;    // write this instead of the shared structure size
  bool refuse_shmem = false;

  // Host-side view (device lock not held: call between guest operations only).
  std::vector<Request> processed() const { return processed_; }
  std::vector<std::string> violations() const { return violations_; }
  std::vector<std::string> refusals() const { return refusals_; }
  uint32_t shmem_resource() const { return shmem_id_; }
  uint32_t seqno() const { return seqno_; }
  uint32_t submits_seen() const { return submits_; }
  std::vector<uint32_t> stream_sizes() const { return stream_sizes_; }
  // Writes a shared field (the async_error counter, statistics), as the host does at any time.
  void poke32(uint32_t offset, uint32_t value) {
    uint64_t size = 0;
    uint8_t* page = device_.blob_storage_locked(shmem_id_, &size);   // (the tests call this while the device is idle)
    if (page && offset + 4 <= size) memcpy(page + offset, &value, 4);
  }

 private:
  static uint32_t u32(const uint8_t* p) {
    uint32_t v;
    memcpy(&v, p, 4);
    return v;
  }
  static uint64_t u64(const uint8_t* p) {
    uint64_t v;
    memcpy(&v, p, 8);
    return v;
  }
  bool blob_created(uint32_t ctx, uint32_t id, const FakeVgpuDevice::Resource& blob) {
    if (ctx != ctx_ && ctx_ != 0) return true;
    if (blob.blob_mem != 2 || blob.blob_id != 0) return true;   // a BO
    // Check 7.
    if (refuse_shmem || shmem_id_ != 0 || blob.blob_flags != 1 || blob.blob_size < driver_.shmem_size || blob.blob_size > 0xFFFFFFFFull) {
      refusals_.push_back("control page refused (check 7)");
      return false;
    }
    shmem_id_ = id;
    ctx_ = ctx;
    uint64_t size = 0;
    uint8_t* page = device_.blob_storage_locked(id, &size);
    const uint32_t offset = rsp_mem_offset_override ? rsp_mem_offset_override : driver_.shmem_size;
    memset(page, 0, size);
    memcpy(page + 4, &offset, 4);
    rsp_mem_offset_ = offset;
    shmem_size_ = size;
    return true;
  }
  void store_seqno(uint32_t seqno) {
    uint64_t size = 0;
    uint8_t* page = device_.blob_storage_locked(shmem_id_, &size);
    if (page) memcpy(page, &seqno, 4);
  }
  // The blob_id a "new BO" request names (0 for other requests).
  uint64_t new_bo_blob_id(const Request& r) const {
    switch (driver_.context_type) {
      case 1: return r.cmd == 3 ? u32(&r.bytes[0x24]) : 0;
      case 2: return r.cmd == 2 ? u64(&r.bytes[0x10]) : 0;
      case 3: return (r.cmd == 4 || r.cmd == 5) ? u32(&r.bytes[0x18]) : 0;
      case 4: return r.cmd == 4 ? u32(&r.bytes[0x1c]) : 0;
    }
    return 0;
  }
  void submit(uint32_t ctx, uint32_t capset, const FakeVgpuDevice::Submit& s, std::vector<uint64_t>& allocations) {
    if (capset != 6) return;
    if (ctx_ == 0) ctx_ = ctx;
    if (ctx != ctx_) return;
    ++submits_;
    stream_sizes_.push_back(static_cast<uint32_t>(s.stream.size()));
    const std::vector<uint8_t>& b = s.stream;
    size_t at = 0;
    while (b.size() - at >= 16) {
      Request r;
      r.cmd = u32(&b[at]);
      r.len = u32(&b[at + 4]);
      r.seqno = u32(&b[at + 8]);
      r.rsp_off = u32(&b[at + 12]);
      r.ring = s.ring;
      r.fence_flags = s.flags;
      // Checks 1-3.
      if (r.len < 16 || r.len > b.size() - at || (r.len & (driver_.alignment - 1)) != 0) {
        refusals_.push_back("bad len " + std::to_string(r.len));
        return;
      }
      if (r.rsp_off & (driver_.alignment - 1)) {
        refusals_.push_back("bad rsp_off");
        return;
      }
      if (r.cmd == 0 || r.cmd >= driver_.commands || driver_.fixed_sizes[r.cmd] == 0) {
        refusals_.push_back("bad cmd " + std::to_string(r.cmd));
        return;
      }
      // The guest's numbering: one counter for every request, including the ones carried by CREATE_BLOB and submissions.
      if (r.seqno != last_guest_seqno_ + 1) violations_.push_back("seqno " + std::to_string(r.seqno) + " after " + std::to_string(last_guest_seqno_));
      last_guest_seqno_ = r.seqno;
      // Check 4: a copy padded with zeros to the host's structure.
      r.bytes.assign(b.begin() + at, b.begin() + at + r.len);
      if (r.bytes.size() < driver_.fixed_sizes[r.cmd]) r.bytes.resize(driver_.fixed_sizes[r.cmd], 0);
      at += r.len;
      if (!execute(r, allocations)) return;
      processed_.push_back(r);
    }
    if (at != b.size()) refusals_.push_back("trailing bytes");
  }
  bool execute(const Request& r, std::vector<uint64_t>& allocations) {
    const uint32_t rsp_size = r.cmd < response_sizes.size() ? response_sizes[r.cmd] : 0;
    std::vector<uint8_t> response(rsp_size > 4 ? rsp_size - 4 : 0, 0);
    if (handler && !handler(r, &response)) {
      refusals_.push_back("handler failed cmd " + std::to_string(r.cmd));
      return false;
    }
    if (const uint64_t blob_id = new_bo_blob_id(r)) allocations.push_back(blob_id);
    if (rsp_size != 0) {
      if (shmem_id_ == 0) {
        refusals_.push_back("response without a control page");
        return false;
      }
      // Check 5.
      const uint64_t area = shmem_size_ - rsp_mem_offset_;
      const uint32_t len = 4 + static_cast<uint32_t>(response.size());
      if (r.rsp_off > area || len > area - r.rsp_off) {
        refusals_.push_back("response outside the area");
        return false;
      }
      uint64_t size = 0;
      uint8_t* page = device_.blob_storage_locked(shmem_id_, &size);
      uint8_t* slot = page + rsp_mem_offset_ + r.rsp_off;
      const uint32_t prewritten = u32(slot);
      const uint32_t rounded = (len + 7u) & ~7u;
      if (prewritten != rounded && prewritten != len) violations_.push_back("response len not pre-written: " + std::to_string(prewritten));
      const uint32_t copy = len < prewritten ? len : prewritten;
      std::vector<uint8_t> full(4 + response.size());
      memcpy(full.data(), &len, 4);
      if (!response.empty()) memcpy(full.data() + 4, response.data(), response.size());
      memcpy(slot, full.data(), copy);
    }
    seqno_ = r.seqno;   // check 6
    store_seqno(r.seqno);
    return true;
  }

  FakeVgpuDevice& device_;
  Driver driver_;
  uint32_t ctx_ = 0;
  uint32_t shmem_id_ = 0;
  uint32_t rsp_mem_offset_ = 0;
  uint64_t shmem_size_ = 0;
  uint32_t seqno_ = 0;
  uint32_t last_guest_seqno_ = 0;
  uint32_t submits_ = 0;
  std::vector<uint32_t> stream_sizes_;
  std::vector<Request> processed_;
  std::vector<std::string> violations_;
  std::vector<std::string> refusals_;
};

}  // namespace drivertest
