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

// A gfxstream address-space-graphics host (capset 3) for tests/FakeVgpuDevice.hpp, written from docs/Hardware/Virtual/VirtioGpu.HostProtocols.md
// section 2 with the offsets typed from the document (not from the unit's generated header). Its consumer runs when the guest rings the
// doorbell (the real host polls; the model only works on a ping, which is what a guest whose host went idle must rely on):
//  - CONTEXT_CREATE {0x1001, resource}: the resource must be a blob of the context holding the three ring pages and the data buffer; the
//    host writes buffer_size and flush_interval into the to_host configuration (words 0 and 1 at 0x884).
//  - CONTEXT_PING {0x1002, resource}: every descriptor of the to_host ring is taken (offset a multiple of flush_interval, size at most
//    flush_interval, inside the buffer), its bytes appended to received(); with transfer_mode 3 the to_host_large_xfer ring is drained the
//    same way (never more than transfer_size); then queued replies are written into the from_host_large_xfer ring as far as they fit.
//    read_pos and host_consumed_pos are updated with the bytes taken.
// Knobs: `state` (the host state word written after each ping), `consume` (false: the host takes nothing), `in_error`.
#pragma once
#include <stdint.h>
#include <string.h>
#include <string>
#include <vector>
#include "FakeVgpuDevice.hpp"

namespace drivertest {

class FakeVgpuGfxstreamHost {
 public:
  uint32_t buffer_size = 65536, flush_interval = 16384;
  uint32_t state = 0;          // NEED_NOTIFY
  bool consume = true;
  bool in_error = false;

  explicit FakeVgpuGfxstreamHost(FakeVgpuDevice& device) : device_(device) {
    device.on_submit = [this](uint32_t ctx, uint32_t capset, const FakeVgpuDevice::Submit& s, std::vector<uint64_t>&) {
      if (capset == 3) submit(ctx, s);
    };
  }
  ~FakeVgpuGfxstreamHost() { device_.on_submit = nullptr; }

  // A reply, written once the host has consumed something after this call.
  void reply(std::vector<uint8_t> bytes) {
    pending_.insert(pending_.end(), bytes.begin(), bytes.end());
    armed_ = false;
  }
  const std::vector<uint8_t>& received() const { return received_; }
  void clear_received() { received_.clear(); }
  const std::vector<std::string>& violations() const { return violations_; }
  uint32_t creates() const { return creates_; }
  uint32_t pings() const { return pings_; }
  uint32_t descriptors() const { return descriptors_; }
  uint32_t large_bytes() const { return large_bytes_; }
  uint32_t resource() const { return resource_; }

 private:
  static uint32_t rd(const uint8_t* p) {
    uint32_t v;
    memcpy(&v, p, 4);
    return v;
  }
  static void wr(uint8_t* p, uint32_t v) { memcpy(p, &v, 4); }

  void submit(uint32_t ctx, const FakeVgpuDevice::Submit& s) {
    if (s.stream.size() != 8) {
      violations_.push_back("gfxstream command of " + std::to_string(s.stream.size()) + " bytes");
      return;
    }
    if ((s.flags & 2) == 0 || s.ring != 0) violations_.push_back("gfxstream command not on ring 0");
    const uint32_t op = rd(&s.stream[0]), res = rd(&s.stream[4]);
    uint64_t size = 0;
    uint8_t* m = device_.blob_storage_locked(res, &size);
    if (!m || !device_.attached_locked(ctx, res)) {
      violations_.push_back("gfxstream command names resource " + std::to_string(res) + ", not a host blob of the context");
      return;
    }
    if (op == 0x1001) {
      ++creates_;
      resource_ = res;
      if (size < 0x3000ull + buffer_size) violations_.push_back("blob smaller than the rings and the data buffer");
      wr(m + 0x884, buffer_size);
      wr(m + 0x888, flush_interval);
      wr(m + 0x884 + 0x18, in_error ? 1 : 0);
      return;
    }
    if (op != 0x1002) {
      violations_.push_back("unknown gfxstream opcode");
      return;
    }
    if (res != resource_) violations_.push_back("ping for another resource");
    ++pings_;
    uint8_t* data = m + 0x3000;
    if (consume) {
      const uint32_t consumed_before = consumed_;
      // to_host: descriptors.
      uint32_t w = rd(m + 0x08), r = rd(m + 0x40);
      while (r != w) {
        const uint32_t offset = rd(m + 0x80 + (r & 2047)), n = rd(m + 0x80 + (r & 2047) + 4);
        if (offset % flush_interval != 0 || n == 0 || n > flush_interval || offset + n > buffer_size) {
          violations_.push_back("bad descriptor");
        } else {
          received_.insert(received_.end(), data + offset, data + offset + n);
          consumed_ += n;
        }
        ++descriptors_;
        r += 8;
      }
      wr(m + 0x40, r);
      // to_host_large_xfer.
      const uint32_t lw = rd(m + 0x1008), lr = rd(m + 0x1040);
      const uint32_t used = (lw - lr) & (buffer_size - 1);
      if (used != 0) {
        if (rd(m + 0x884 + 0x10) != 3) violations_.push_back("large-transfer data outside transfer_mode 3");
        for (uint32_t i = 0; i < used; ++i) received_.push_back(data[(lr + i) & (buffer_size - 1)]);
        large_bytes_ += used;
        consumed_ += used;
        if (used > rd(m + 0x884 + 0x14)) violations_.push_back("more than transfer_size");
        wr(m + 0x1040, lr + used);
      }
      wr(m + 0x884 + 0x08, consumed_);
      // from_host_large_xfer: replies, once the host has taken something after the reply was queued (a host answers commands).
      armed_ |= consumed_ != consumed_before && !pending_.empty();
      if (!armed_) {
        wr(m + 0x880, state);
        wr(m + 0x884 + 0x18, in_error ? 1 : 0);
        return;
      }
      uint32_t fw = rd(m + 0x2008);
      const uint32_t fr = rd(m + 0x2040);
      uint32_t room = (fr - fw - 1) & (buffer_size - 1);
      size_t k = 0;
      for (; k < pending_.size() && room != 0; ++k, --room) data[(fw++) & (buffer_size - 1)] = pending_[k];
      pending_.erase(pending_.begin(), pending_.begin() + k);
      armed_ = !pending_.empty();
      wr(m + 0x2008, fw);
    }
    wr(m + 0x880, state);
    wr(m + 0x884 + 0x18, in_error ? 1 : 0);
  }

  FakeVgpuDevice& device_;
  std::vector<uint8_t> received_, pending_;
  bool armed_ = false;
  std::vector<std::string> violations_;
  uint32_t creates_ = 0, pings_ = 0, descriptors_ = 0, large_bytes_ = 0, consumed_ = 0, resource_ = 0;
};

}  // namespace drivertest
