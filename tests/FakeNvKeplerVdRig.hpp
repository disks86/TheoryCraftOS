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

// The board of the VP5 decode tests (NvKeplerVideoDecodeTest, NvKeplerVideoSessionsTest): the board model of NvKeplerDeviceAuxTest with
// its three video falcons running NVIDIA's (stand-in) firmware, a GPU that runs the decode core's three channels on FakeNvKeplerHost
// while the driver waits (the BAR1 pages of the core's VRAM synced both ways), and FakeNvKeplerVp standing in for the firmware.
#pragma once
#include <stdio.h>
#include <string.h>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeNvKeplerCheck.hpp"
#include "FakeNvKeplerFalcon.hpp"
#include "FakeNvKeplerFecs.hpp"
#include "FakeNvKeplerHost.hpp"
#include "FakeNvKeplerPtop.hpp"
#include "FakeNvKeplerVp.hpp"
#include "FakeNvKeplerVram.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerVideoDecode.hpp"

namespace nvkvd {

using namespace hardware::nv_kepler;
using drivertest::DmaArena;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;
using hardware::driver::MemoryFirmwareSource;
using nvktest::FakeNvKeplerFalcon;
using nvktest::FakeNvKeplerFecs;
using nvktest::FakeNvKeplerHost;
using nvktest::FakeNvKeplerVp;
using nvktest::FakeNvKeplerVram;

constexpr uint64_t kMiB = 0x100000;
constexpr uint64_t kRangeStart = 32 * kMiB, kRangeBytes = 64 * kMiB;

inline std::vector<uint8_t> image(uint32_t bytes, uint8_t seed) {
  std::vector<uint8_t> out(bytes);
  for (uint32_t i = 0; i < bytes; ++i) out[i] = static_cast<uint8_t>(i * 5 + seed);
  return out;
}

inline std::vector<uint8_t> read_file(const char* path) {
  std::vector<uint8_t> bytes;
  FILE* f = fopen(path, "rb");
  if (!f) return bytes;
  uint8_t chunk[4096];
  size_t n;
  while ((n = fread(chunk, 1, sizeof chunk, f)) > 0) bytes.insert(bytes.end(), chunk, chunk + n);
  fclose(f);
  return bytes;
}

struct Board {
  explicit Board(uint16_t chipset, bool video_firmware = true)
      : chip(nvktest::chip(chipset)), bar0("bar0", nvktest::kBar0Bytes), vram(bar0, 128 * kMiB, 64 * kMiB), fecs(bar0, vram, chip.mc_unk260),
        msvld(bar0, 0x084000, 0x4000, 0x1000, 4, 0, 0), mspdec(bar0, 0x085000, 0x4000, 0x1000, 4, 0, 0),
        msppp(bar0, 0x086000, 0x4000, 0x1000, 4, 0, 0), code(image(0x800, 1)), data(image(0x200, 2)), video_code(image(0x400, 3)),
        video_data(image(0x100, 4)) {
    bar0.poke(0x000000, (uint32_t{chipset} << 20) | 0xa1);
    bar0.poke(0x101000, 0x00400000);
    bar0.poke(0x02240c, 0x2);
    bar0.define(0x6013d4).width(1);
    bar0.define(0x6013d5).width(1);
    bar0.poke(0x000200, 0x0000110f);
    bar0.poke(0x100c80, 0x00ff8000u);
    bar0.define(0x000204).read_only(~uint64_t{0x7});
    nvktest::write_ptop(bar0, nvktest::kepler_board());
    bar0.poke(0x022438, 2);
    bar0.poke(0x02243c, 2);
    bar0.poke(0x022554, 0);
    bar0.poke(0x11020c, 64);
    bar0.poke(0x11120c, 64);
    bar0.poke(0x17e8dc, 0x20000000);
    const bool two = chip.ppc_per_gpc == 2;
    bar0.poke(0x409604, (2u << 16) | 2u);
    for (uint32_t g = 0; g < 2; ++g) {
      bar0.poke(0x500000 + g * 0x8000 + 0x2608, 2);
      bar0.poke(0x500000 + g * 0x8000 + 0x0c30, two ? 0x1 : 0x3);
      if (two) bar0.poke(0x500000 + g * 0x8000 + 0x0c34, 0x2);
    }
    bar0.define(0x404170).on_write([this](uint64_t v) { bar0.poke(0x404170, v & ~uint64_t{0x10}); });
    bar0.poke(0x021100 + 0x1a8, 1);
    bar0.poke(0x020400, 47);
    vram.bar2_bytes = 16 * kMiB;
    prefixed = std::string("nouveau/") + chip.firmware_prefix + "_fuc409c";
    const std::string nv = std::string("nouveau/") + chip.firmware_prefix;
    names = {nv + "_fuc084c", nv + "_fuc084d", nv + "_fuc085c", nv + "_fuc085d", nv + "_fuc086c", nv + "_fuc086d"};
    images.push_back({::StringView(prefixed.c_str()), ConstByteView(code.data(), code.size())});
    images.push_back({"nouveau/fuc409d", ConstByteView(data.data(), data.size())});
    images.push_back({"nouveau/fuc41ac", ConstByteView(code.data(), code.size())});
    images.push_back({"nouveau/fuc41ad", ConstByteView(data.data(), data.size())});
    if (video_firmware) {
      for (uint32_t i = 0; i < names.size(); ++i) {
        const std::vector<uint8_t>& v = (i & 1) ? video_data : video_code;
        images.push_back({::StringView(names[i].c_str()), ConstByteView(v.data(), v.size())});
      }
    }
  }
  NvKeplerDeviceConfig config(hardware::driver::IFirmwareSource* source) {
    NvKeplerDeviceConfig c;
    c.allocator = &arena;
    c.bar0 = &bar0;
    c.time = &time;
    c.windows = &vram;
    c.firmware = source;
    c.bar1_bytes = 64 * kMiB;
    c.bar2_bytes = 16 * kMiB;
    c.pci_device = 0x1180;
    return c;
  }
  DmaArena arena;
  NvKeplerChip chip;
  RegisterModel bar0;
  FakeDriverTime time;
  FakeNvKeplerVram vram;
  FakeNvKeplerFecs fecs;
  FakeNvKeplerFalcon msvld, mspdec, msppp;
  std::vector<uint8_t> code, data, video_code, video_data;
  std::string prefixed;
  std::vector<std::string> names;
  std::vector<MemoryFirmwareSource::Image> images;
};

// The GPU: runs the core's channels during the driver's waits (every 10 us of fake time).
class Gpu {
 public:
  Gpu(Board& board, NvKeplerDevice& device) : b_(board), dev_(device), alive_(std::make_shared<bool>(true)) { schedule(); }
  ~Gpu() { *alive_ = false; }
  Gpu(const Gpu&) = delete;
  Gpu& operator=(const Gpu&) = delete;

  NvKeplerVdCore* core = nullptr;
  FakeNvKeplerVp vp;
  bool hang = false;
  std::vector<uint32_t> classes;   // bound on subchannel 2, per channel as first seen

  int errors() const {
    int n = 0;
    for (const auto& h : hosts_) n += h.second->errors;
    return n;
  }
  FakeNvKeplerHost* host(const NvKeplerChannel* channel) {
    const auto it = hosts_.find(channel != nullptr ? channel->instance().address : 0);
    return it == hosts_.end() ? nullptr : it->second.get();
  }
  void forget_hosts() { hosts_.clear(); }

 private:
  void schedule() {
    std::shared_ptr<bool> alive = alive_;
    b_.time.at(10, [this, alive] {
      if (!*alive) return;
      step();
      schedule();
    });
  }
  std::vector<std::pair<uint64_t, uint64_t>> bar1_pages() const {
    std::vector<std::pair<uint64_t, uint64_t>> out;
    const uint32_t binding = static_cast<uint32_t>(b_.bar0.peek(0x001704));
    if ((binding & 0x80000000u) == 0) return out;
    const uint64_t pd = b_.vram.directory_of_block((uint64_t{binding} & 0x0fffffff) << 12);
    const uint64_t lo = core->vram_start(), hi = core->vram_end();
    for (uint64_t offset = 0; offset < b_.vram.bar1().size(); offset += 0x1000) {
      const std::optional<nvktest::KeplerPte> pte = b_.vram.translate(pd, offset);
      if (pte && pte->aperture == 0 && pte->physical >= lo && pte->physical < hi) out.emplace_back(offset, pte->physical);
    }
    return out;
  }
  void step() {
    if (core == nullptr || hang || !dev_.running() || dev_.fifo() == nullptr) return;
    const NvKeplerVpStage stages[3] = {NvKeplerVpStage::Bsp, NvKeplerVpStage::Vp, NvKeplerVpStage::Ppp};
    bool pending = false;
    for (const NvKeplerVpStage s : stages) {
      const NvKeplerChannel* ch = core->channel(s);
      if (ch == nullptr || !ch->live()) continue;
      const uint64_t userd = dev_.fifo()->userd_bar1() + uint64_t{ch->id()} * 0x200;
      pending = pending || b_.vram.bar1_read32(userd + 0x88) != b_.vram.bar1_read32(userd + 0x8c);
    }
    if (!pending) return;
    const auto pages = bar1_pages();
    uint8_t* bar1 = b_.vram.bar1().data();
    uint8_t* vram = b_.vram.data();
    std::vector<uint8_t> before(pages.size() * 0x1000);
    for (size_t i = 0; i < pages.size(); ++i) {
      memcpy(vram + pages[i].second, bar1 + pages[i].first, 0x1000);
      memcpy(before.data() + i * 0x1000, vram + pages[i].second, 0x1000);
    }
    // Every channel until none moves (an acquire waits for another channel's release).
    for (int round = 0; round < 4; ++round) {
      bool moved = false;
      for (const NvKeplerVpStage s : stages) {
        const NvKeplerChannel* ch = core->channel(s);
        if (ch == nullptr || !ch->live()) continue;
        const uint64_t userd = dev_.fifo()->userd_bar1() + uint64_t{ch->id()} * 0x200;
        if (b_.vram.bar1_read32(userd + 0x88) == b_.vram.bar1_read32(userd + 0x8c)) continue;
        auto& slot = hosts_[ch->instance().address];
        if (!slot) {
          slot = std::make_unique<FakeNvKeplerHost>(b_.vram, ch->instance().address, userd);
          slot->other_class = [this](FakeNvKeplerHost& h, uint32_t cls, uint32_t method, uint32_t data) {
            return vp.method(h, cls, method, data);
          };
        }
        const uint32_t seen = static_cast<uint32_t>(slot->methods.size());
        moved = slot->run() > 0 || moved;
        if (seen == 0) classes.push_back(slot->bound_class(2));
      }
      if (!moved) break;
    }
    for (size_t i = 0; i < pages.size(); ++i) {
      for (uint32_t k = 0; k < 0x1000; ++k) {
        const uint8_t now = vram[pages[i].second + k];
        if (now != before[i * 0x1000 + k]) bar1[pages[i].first + k] = now;
      }
    }
  }
  Board& b_;
  NvKeplerDevice& dev_;
  std::shared_ptr<bool> alive_;
  std::map<uint64_t, std::unique_ptr<FakeNvKeplerHost>> hosts_;
};

inline NvKeplerVdConfig vd_config() {
  NvKeplerVdConfig c;
  c.vram_start = kRangeStart;
  c.vram_bytes = kRangeBytes;
  return c;
}

struct Rig {
  explicit Rig(bool video_firmware = true)
      : board(0xe4, video_firmware), source(ArrayView<const MemoryFirmwareSource::Image>(board.images.data(), board.images.size())),
        heap_before(board.arena.live_heap_allocations()), device(board.config(&source)), gpu(board, device) {}
  bool start() {
    if (device.start() != NvKeplerStatus::Ok) {
      printf("device: %s\n", device.status());
      return false;
    }
    core = SharedPointer<NvKeplerVdCore>::make(board.arena, board.arena, board.time, nullptr);
    if (!core) return false;
    gpu.core = core.get();
    after_device = board.arena.live_heap_allocations();
    return true;
  }
  Board board;
  MemoryFirmwareSource source;
  uint64_t heap_before, after_device = 0;
  NvKeplerDevice device;
  Gpu gpu;
  SharedPointer<NvKeplerVdCore> core;
};

}  // namespace nvkvd
