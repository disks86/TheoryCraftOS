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

// The host and a copy engine of a Kepler GPU, as far as a test needs them to run a channel (docs/Hardware/Nvidia/NVE0Kepler.md 10.2,
// 10.6, 10.7, 10.8, 13.1 and NVE0Kepler.MethodsOther.md), written from the document and not from the unit's code: run() reads GP_PUT
// from the channel's USERD (BAR1 buffer of FakeNvKeplerVram), finds the ring through RAMFC GP_BASE in the instance block and the channel
// VM through the block's page directory, fetches each GPFIFO entry and its push segment through that VM, decodes the method headers of
// 10.7, keeps the class bound to each subchannel, runs the host semaphores (SEMAPHOREA-D release with the 16-byte or 4-byte report,
// ACQUIRE / ACQ_GEQ / ACQ_AND checked and stalling when unmet), NON_STALL_INTERRUPT and SET_REFERENCE, and on a 0xa0b5 subchannel the
// pitch-to-pitch copy of LAUNCH_DMA with its semaphore release; on a KEPLER_COMPUTE_A/B subchannel (11.7) SEND_SIGNALING_PCAS_B with
// SCHEDULE reads the 256-byte QMD at SEND_PCAS_A << 8 through the VM and records it in `qmds` (the work itself is not run), and
// WAIT_FOR_IDLE is counted in `serializes`. Then it writes GP_GET.
//
// Assumptions of this model: only pitch layouts are copied (a block-linear launch is counted in `unsupported` and copies nothing);
// remapping is not modelled (counted the same way); the 16-byte report's time is `timestamp`. A method on an unbound subchannel or of
// an unknown class is counted in `errors`.
#pragma once
#include <stdint.h>
#include <map>
#include <optional>
#include <vector>
#include "FakeNvKeplerVram.hpp"

namespace nvktest {

class FakeNvKeplerHost {
 public:
  FakeNvKeplerHost(FakeNvKeplerVram& vram, uint64_t instance, uint64_t userd_bar1) : vram_(vram), instance_(instance), userd_(userd_bar1) {}

  uint64_t timestamp = 0x0000001234567890ull;
  int errors = 0;
  int unsupported = 0;
  int non_stall = 0;
  int launches = 0;
  int serializes = 0;
  std::vector<std::vector<uint32_t>> qmds;                // every QMD a compute launch scheduled, as read at the launch
  bool stalled = false;
  std::vector<std::pair<uint32_t, uint32_t>> methods;   // (subchannel << 16 | method, data), every method seen

  // Processes every entry between GP_GET and GP_PUT (stops early at an unmet acquire). Returns the entries completed.
  int run() {
    stalled = false;
    const uint32_t gp_lo = vram_.read32(instance_ + 0x48), gp_hi = vram_.read32(instance_ + 0x4c);
    const uint64_t ring = gp_lo | (uint64_t{gp_hi & 0xff} << 32);
    const uint32_t entries = 1u << ((gp_hi >> 16) & 0x1f);
    pd_ = vram_.directory_of_block(instance_);
    uint32_t get = vram_.bar1_read32(userd_ + 0x88);
    const uint32_t put = vram_.bar1_read32(userd_ + 0x8c);
    int done = 0;
    while (get != put && !stalled) {
      const uint32_t w0 = read_va(ring + uint64_t{get} * 8), w1 = read_va(ring + uint64_t{get} * 8 + 4);
      const uint64_t address = (w0 & ~3u) | (uint64_t{w1 & 0xff} << 32);
      const uint32_t length = (w1 >> 10) & 0x1fffff;
      if (length != 0) segment(address, length);
      if (stalled) break;
      get = (get + 1) & (entries - 1);
      ++done;
    }
    vram_.bar1_write32(userd_ + 0x88, get);
    return done;
  }

  uint32_t read_va(uint64_t va) {
    const std::optional<KeplerPte> p = vram_.translate(pd_, va);
    if (!p || p->aperture != 0) {
      ++errors;
      return 0;
    }
    return vram_.read32(p->physical);
  }
  void write_va(uint64_t va, uint32_t value) {
    const std::optional<KeplerPte> p = vram_.translate(pd_, va);
    if (!p || p->aperture != 0 || p->read_only) {
      ++errors;
      return;
    }
    vram_.write32(p->physical, value);
  }
  uint8_t read_byte(uint64_t va) {
    const std::optional<KeplerPte> p = vram_.translate(pd_, va);
    if (!p || p->aperture != 0) {
      ++errors;
      return 0;
    }
    return vram_.data()[p->physical];
  }
  void write_byte(uint64_t va, uint8_t value) {
    const std::optional<KeplerPte> p = vram_.translate(pd_, va);
    if (!p || p->aperture != 0 || p->read_only) {
      ++errors;
      return;
    }
    vram_.data()[p->physical] = value;
  }

 private:
  void segment(uint64_t address, uint32_t words) {
    uint32_t i = 0;
    while (i < words && !stalled) {
      const uint32_t h = read_va(address + uint64_t{i} * 4);
      ++i;
      const uint32_t type = h >> 29, subc = (h >> 13) & 7, method = (h & 0xfff) << 2, count = (h >> 16) & 0x1fff;
      switch (type) {
        case 1:   // increasing
        case 3:   // non-increasing
        case 5:   // increment once
          for (uint32_t k = 0; k < count && i < words; ++k, ++i) {
            const uint32_t step = type == 1 ? k : (type == 5 ? (k == 0 ? 0 : 1) : 0);
            call(subc, method + 4 * step, read_va(address + uint64_t{i} * 4));
          }
          break;
        case 4:   // immediate
          call(subc, method, count);
          break;
        case 0:
          if (((h >> 16) & 3) == 0) ++errors;   // 1/2/3: subdevice masks, nothing to do with one GPU
          break;
        default:
          ++errors;
          break;
      }
    }
  }

  void call(uint32_t subc, uint32_t method, uint32_t data) {
    methods.emplace_back((subc << 16) | method, data);
    if (method == 0x0000) {
      bound_[subc] = data & 0xffff;
      return;
    }
    if (method < 0x0100) {
      host(subc, method, data);
      return;
    }
    const auto cls = bound_.find(subc);
    if (cls != bound_.end() && (cls->second == 0xa0c0 || cls->second == 0xa1c0)) {
      compute(method, data);
      return;
    }
    if (cls == bound_.end() || cls->second != 0xa0b5) {
      ++errors;
      return;
    }
    copy_state_[method] = data;
    if (method == 0x0300) launch(data);
  }

  void host(uint32_t subc, uint32_t method, uint32_t data) {
    (void)subc;
    switch (method) {
      case 0x10: sem_[0] = data; return;
      case 0x14: sem_[1] = data; return;
      case 0x18: sem_[2] = data; return;
      case 0x1c: semaphore(data); return;
      case 0x20: ++non_stall; return;
      case 0x50: vram_.bar1_write32(userd_ + 0x48, data); return;
      default: return;
    }
  }

  void semaphore(uint32_t d) {
    const uint64_t va = (uint64_t{sem_[0] & 0xff} << 32) | (sem_[1] & ~3u);
    const uint32_t payload = sem_[2];
    switch (d & 0xf) {
      case 2:   // RELEASE: bit 24 set = 4-byte payload only
        write_va(va, payload);
        if (((d >> 24) & 1) == 0) {
          write_va(va + 4, 0);
          write_va(va + 8, static_cast<uint32_t>(timestamp));
          write_va(va + 12, static_cast<uint32_t>(timestamp >> 32));
        }
        return;
      case 1: stalled = read_va(va) != payload; return;
      case 4: stalled = static_cast<int32_t>(read_va(va) - payload) < 0; return;
      case 8: stalled = (read_va(va) & payload) == 0; return;
      default: ++errors; return;
    }
  }

  void compute(uint32_t method, uint32_t data) {
    compute_state_[method] = data;
    if (method == 0x0110) ++serializes;
    if (method == 0x02bc && (data & 2) != 0) {
      const auto it = compute_state_.find(0x02b4);
      const uint64_t qmd = it == compute_state_.end() ? 0 : uint64_t{it->second} << 8;
      std::vector<uint32_t> words(64, 0);
      for (uint32_t i = 0; i < 64; ++i) words[i] = read_va(qmd + uint64_t{i} * 4);
      qmds.push_back(words);
    }
  }

  uint32_t state(uint32_t method) const {
    const auto it = copy_state_.find(method);
    return it == copy_state_.end() ? 0 : it->second;
  }

  void launch(uint32_t l) {
    ++launches;
    const bool src_pitch = (l >> 7) & 1, dst_pitch = (l >> 8) & 1, multi = (l >> 9) & 1, remap = (l >> 10) & 1;
    const bool src_phys = (l >> 12) & 1, dst_phys = (l >> 13) & 1;
    if (!src_pitch || !dst_pitch || remap || src_phys || dst_phys) {
      ++unsupported;
    } else if ((l & 3) != 0) {
      const uint64_t in = (uint64_t{state(0x400) & 0xff} << 32) | state(0x404);
      const uint64_t out = (uint64_t{state(0x408) & 0xff} << 32) | state(0x40c);
      const uint32_t pitch_in = state(0x410), pitch_out = state(0x414), length = state(0x418);
      const uint32_t lines = multi ? state(0x41c) : 1;
      for (uint32_t y = 0; y < lines; ++y) {
        for (uint32_t x = 0; x < length; ++x) write_byte(out + uint64_t{y} * pitch_out + x, read_byte(in + uint64_t{y} * pitch_in + x));
      }
    }
    const uint32_t sem_type = (l >> 3) & 3;
    const uint64_t sva = (uint64_t{state(0x240) & 0xff} << 32) | state(0x244);
    const uint32_t payload = state(0x248);
    if (sem_type == 1) {
      uint32_t value = payload;
      if ((l >> 19) & 1) {
        const uint32_t old = read_va(sva);
        if (((l >> 14) & 0xf) == 5) value = old + payload;   // IADD; the other reductions are not modelled
        else ++unsupported;
      }
      write_va(sva, value);
    } else if (sem_type == 2) {
      write_va(sva, payload);
      write_va(sva + 4, 0);
      write_va(sva + 8, static_cast<uint32_t>(timestamp));
      write_va(sva + 12, static_cast<uint32_t>(timestamp >> 32));
    } else if (sem_type == 3) {
      ++errors;
    }
  }

  FakeNvKeplerVram& vram_;
  uint64_t instance_;
  uint64_t userd_;
  uint64_t pd_ = 0;
  std::map<uint32_t, uint32_t> bound_;
  std::map<uint32_t, uint32_t> copy_state_;
  std::map<uint32_t, uint32_t> compute_state_;
  uint32_t sem_[3] = {0, 0, 0};
};

}  // namespace nvktest
