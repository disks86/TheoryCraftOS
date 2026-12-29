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

// A cross-domain host (capset 5) for tests/FakeVgpuDevice.hpp, written from docs/Hardware/Virtual/VirtioGpu.HostProtocols.md section 1
// ("Operation" steps 3-9 as the host sees them) with the offsets typed from the document's tables, not taken from the unit's generated
// header. It attaches to the device model's assumption-16 hooks and walks every SUBMIT_3D of a capset-5 context as one command:
//  - the header: cmd_size must equal the stream (a short command or a cmd_size beyond the buffer fails the submission, step 9) and ring_idx
//    must name the SUBMIT_3D's own ring (FLAG_INFO_RING_IDX);
//  - INIT (36, 20 or 16 bytes): the query ring and (with a channel) the channel ring must be blobs attached to the context, the channel type
//    one the host has a socket for (`channels`, a bit per type); anything else is refused. Commands before INIT are refused.
//  - GET_IMAGE_REQUIREMENTS: on ring 0; the host writes the 64-byte answer at offset 0 of the query ring (`answer` if the test set one,
//    else one derived from the request with the next host item ID) and registers the item as an allocation of the context;
//  - SEND: at most 28 identifiers; VIRTGPU_BLOB must be attached to the context, VIRTIO_FS_BLOB imported and not yet used (consumed),
//    READ_PIPE must equal the host's next read-pipe ID (a counter from 0x80000000, incremented before use); other types are refused;
//  - POLL: on ring 1; the next queued message (queue()) is written at offset 0 of the channel ring;
//  - WRITE and the sentinel, event, virtio-fs and socket-UUID commands are recorded with their fields.
// Refused submissions are answered ERR_UNSPEC (refuse_this_submit) and listed in refusals(); things the guest must never do (a cmd_size that
// does not match, a wrong ring) are in violations().
#pragma once
#include <stdint.h>
#include <string.h>
#include <string>
#include <vector>
#include "FakeVgpuDevice.hpp"

namespace drivertest {

class FakeVgpuCrossDomainHost {
 public:
  struct Command {
    uint32_t cmd = 0, ring = 0, ctx = 0;
    std::vector<uint8_t> bytes;
  };
  // --- configuration
  uint32_t channels = (1u << 1) | (1u << 0x11);   // Wayland and X11
  std::vector<uint8_t> answer;                     // GET_IMAGE_REQUIREMENTS answer to write instead of the derived one
  bool refuse_next = false;                        // refuse the next command whatever it is

  explicit FakeVgpuCrossDomainHost(FakeVgpuDevice& device) : device_(device) {
    device.on_submit = [this](uint32_t ctx, uint32_t capset, const FakeVgpuDevice::Submit& s, std::vector<uint64_t>& allocations) {
      if (capset == 5) submit(ctx, s, allocations);
    };
  }
  ~FakeVgpuCrossDomainHost() { device_.on_submit = nullptr; }

  // A message the host will write into the channel ring at the next POLL (the bytes as the host writes them).
  void queue(std::vector<uint8_t> message) { messages_.push_back(std::move(message)); }
  static std::vector<uint8_t> receive(std::vector<uint32_t> ids, std::vector<uint32_t> types, std::vector<uint32_t> sizes,
                                      const std::vector<uint8_t>& data) {
    std::vector<uint8_t> m(352 + data.size(), 0);
    m[0] = 5;
    put16(m, 2, static_cast<uint16_t>(m.size()));
    put32(m, 0x08, static_cast<uint32_t>(ids.size()));
    put32(m, 0x0c, static_cast<uint32_t>(data.size()));
    for (size_t i = 0; i < ids.size(); ++i) {
      put32(m, 0x10 + 4 * i, ids[i]);
      put32(m, 0x80 + 4 * i, types[i]);
      put32(m, 0xf0 + 4 * i, sizes[i]);
    }
    if (!data.empty()) memcpy(&m[352], data.data(), data.size());
    return m;
  }
  static std::vector<uint8_t> read(uint32_t id, bool hang_up, const std::vector<uint8_t>& data) {
    std::vector<uint8_t> m(24 + data.size(), 0);
    m[0] = 6;
    put16(m, 2, static_cast<uint16_t>(m.size()));
    put32(m, 0x08, id);
    put32(m, 0x0c, hang_up ? 1 : 0);
    put32(m, 0x10, static_cast<uint32_t>(data.size()));
    if (!data.empty()) memcpy(&m[24], data.data(), data.size());
    return m;
  }

  const std::vector<Command>& commands() const { return commands_; }
  const std::vector<std::string>& violations() const { return violations_; }
  const std::vector<std::string>& refusals() const { return refusals_; }
  bool initialized() const { return initialized_; }
  uint32_t query_ring() const { return query_; }
  uint32_t channel_ring() const { return channel_ring_; }
  uint32_t channel_type() const { return channel_type_; }
  uint32_t init_bytes() const { return init_bytes_; }
  uint32_t last_item() const { return items_; }
  uint32_t read_pipes() const { return read_pipes_; }
  size_t queued() const { return messages_.size(); }
  uint32_t count(uint32_t cmd) const {
    uint32_t n = 0;
    for (const Command& c : commands_) n += c.cmd == cmd;
    return n;
  }
  static uint32_t rd32(const std::vector<uint8_t>& b, size_t at) {
    uint32_t v = 0;
    memcpy(&v, &b[at], 4);
    return v;
  }
  static uint64_t rd64(const std::vector<uint8_t>& b, size_t at) {
    uint64_t v = 0;
    memcpy(&v, &b[at], 8);
    return v;
  }

 private:
  static void put16(std::vector<uint8_t>& b, size_t at, uint16_t v) { memcpy(&b[at], &v, 2); }
  static void put32(std::vector<uint8_t>& b, size_t at, uint32_t v) { memcpy(&b[at], &v, 4); }
  static void put64(std::vector<uint8_t>& b, size_t at, uint64_t v) { memcpy(&b[at], &v, 8); }

  void refuse(const std::string& why) {
    refusals_.push_back(why);
    device_.refuse_this_submit = true;
  }
  bool blob_of(uint32_t ctx, uint32_t id) {
    const FakeVgpuDevice::Resource* r = device_.resource_locked(id);
    return r && r->blob && device_.attached_locked(ctx, id);
  }

  void submit(uint32_t ctx, const FakeVgpuDevice::Submit& s, std::vector<uint64_t>& allocations) {
    const std::vector<uint8_t>& b = s.stream;
    if (b.size() < 8) {
      violations_.push_back("command shorter than its header");
      return refuse("short");
    }
    Command c{b[0], b[1], ctx, b};
    commands_.push_back(c);
    const uint32_t cmd_size = uint32_t{b[2]} | (uint32_t{b[3]} << 8);
    if (cmd_size != b.size()) violations_.push_back("cmd_size " + std::to_string(cmd_size) + " for a " + std::to_string(b.size()) + "-byte stream");
    if (!(s.flags & 2) || s.ring != b[1]) violations_.push_back("ring_idx does not name the SUBMIT_3D's ring");
    if (rd32(b, 4) != 0) violations_.push_back("header pad not zero");
    if (cmd_size > b.size()) return refuse("cmd_size beyond the buffer");
    if (refuse_next) {
      refuse_next = false;
      return refuse("told to");
    }
    if (c.cmd != 1 && !initialized_) return refuse("command before INIT");
    switch (c.cmd) {
      case 1: {   // INIT
        if (b.size() != 36 && b.size() != 20 && b.size() != 16) return refuse("INIT size");
        const uint32_t query = rd32(b, 8);
        const uint32_t channel_ring = b.size() == 16 ? query : rd32(b, 12);
        const uint32_t type = b.size() == 16 ? rd32(b, 12) : rd32(b, 16);
        if (!blob_of(ctx, query)) return refuse("query ring not a resource of the context");
        if (type != 0 && !blob_of(ctx, channel_ring)) return refuse("channel ring not a resource of the context");
        if (type != 0 && type != 0xffffffffu && (type >= 32 || !(channels & (1u << type)))) return refuse("no socket for the channel");
        initialized_ = true;
        query_ = query;
        channel_ring_ = channel_ring;
        channel_type_ = type;
        init_bytes_ = static_cast<uint32_t>(b.size());
        return;
      }
      case 2: {   // GET_IMAGE_REQUIREMENTS
        if (b.size() != 24) return refuse("GET_IMAGE_REQUIREMENTS size");
        if (s.ring != 0) violations_.push_back("GET_IMAGE_REQUIREMENTS not on ring 0");
        std::vector<uint8_t> a = answer;
        if (a.empty()) {
          a.assign(64, 0);
          const uint32_t width = rd32(b, 8), height = rd32(b, 12);
          put32(a, 0x00, width * 4);
          put64(a, 0x20, 0);
          put64(a, 0x28, uint64_t{width} * 4 * height);
          put32(a, 0x30, ++items_);
          put32(a, 0x34, 1);   // CACHED
          put32(a, 0x38, 0xffffffffu);
          put32(a, 0x3c, 0xffffffffu);
        }
        allocations.push_back(rd32(a, 0x30));
        if (!device_.write_blob_locked(query_, 0, a.data(), a.size())) violations_.push_back("query ring cannot hold the answer");
        return;
      }
      case 3:   // POLL
        if (b.size() != 8) return refuse("POLL size");
        if (s.ring != 1) violations_.push_back("POLL not on ring 1");
        if (channel_type_ == 0) return refuse("POLL without a channel");
        if (!messages_.empty()) {
          if (!device_.write_blob_locked(channel_ring_, 0, messages_.front().data(), messages_.front().size()))
            violations_.push_back("channel ring cannot hold the message");
          messages_.erase(messages_.begin());
        }
        return;
      case 4: {   // SEND
        if (b.size() < 352) return refuse("SEND size");
        const uint32_t n = rd32(b, 8), bytes = rd32(b, 12);
        if (n > 28 || bytes != b.size() - 352) return refuse("SEND counts");
        uint32_t pipes = read_pipes_;
        std::vector<uint32_t> used;
        for (uint32_t i = 0; i < n; ++i) {
          const uint32_t id = rd32(b, 0x10 + 4 * i), type = rd32(b, 0x80 + 4 * i);
          if (type == 1) {
            if (!blob_of(ctx, id)) return refuse("SEND names a blob not of the context");
          } else if (type == 3) {
            if (id != ++pipes) return refuse("read pipe ID not predicted");
          } else if (type == 6) {
            bool found = false;
            for (uint32_t f : fs_) found |= f == id;
            if (!found) return refuse("virtio-fs item not imported");
            used.push_back(id);
          } else {
            return refuse("SEND identifier type");
          }
        }
        read_pipes_ = pipes;
        for (uint32_t id : used)
          for (size_t k = 0; k < fs_.size(); ++k)
            if (fs_[k] == id) {
              fs_.erase(fs_.begin() + k);
              break;
            }
        return;
      }
      case 7:   // WRITE
        if (b.size() < 24 || rd32(b, 16) != b.size() - 24 || rd32(b, 12) > 1) return refuse("WRITE layout");
        return;
      case 8:
      case 12:
        if (b.size() != 32) return refuse("32-byte command size");
        if (c.cmd == 12) fs_.push_back(rd32(b, 0x18));
        return;
      case 9:
      case 10:
      case 11:
        if (b.size() != 16) return refuse("16-byte command size");
        return;
      case 13:
        if (b.size() != 32) return refuse("ASSIGN_SOCKET_UUID size");
        return;
    }
    refuse("unknown command");
  }

  FakeVgpuDevice& device_;
  bool initialized_ = false;
  uint32_t query_ = 0, channel_ring_ = 0, channel_type_ = 0, init_bytes_ = 0;
  uint32_t items_ = 1;
  uint32_t read_pipes_ = 0x80000000u;
  std::vector<uint32_t> fs_;
  std::vector<std::vector<uint8_t>> messages_;
  std::vector<Command> commands_;
  std::vector<std::string> violations_;
  std::vector<std::string> refusals_;
};

}  // namespace drivertest
