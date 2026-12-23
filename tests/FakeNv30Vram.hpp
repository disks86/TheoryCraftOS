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

// VRAM of an NV30/NV40 chip as BAR0 shows it (docs/Hardware/Nvidia/NV30NV40.md section 6): the PRAMIN window (BAR0 0x700000-0x7fffff,
// instance address = offset), the PEEPHOLE read/write port (0x001570 address, 0x001574 data) and an instance aperture (BAR2/BAR3) as a
// separate register space. All three reach one store of VRAM words.
//
// Assumptions of this model (written from the document, not from the driver):
//   - Instance address a lies at VRAM address vram - ((a / u) + 1) * u + a % u, u the chip's reversal unit (section 6); the model computes
//     this itself.
//   - RW_ADDR keeps bits 28:2; every RW_DATA access, read or write, advances it by 4. Only 32-bit accesses are modelled.
//   - The write port (0x001560/0x001564) and the hidden VRAM area are not modelled: the driver uses the read/write port.
//   - VRAM starts zeroed. A PRAMIN access beyond the instance area is still a VRAM access (the window is 1 MiB on every chip).
#pragma once
#include <stdint.h>
#include <map>
#include <mutex>
#include <vector>
#include "FakeNv30Check.hpp"

namespace nv30test {

class Nv30VramModel final : public Bar0Hook {
 public:
  Nv30VramModel(uint64_t vram_bytes, uint32_t reversal_unit) : vram_bytes_(vram_bytes), unit_(reversal_unit) {}

  uint64_t instance_to_vram(uint64_t a) const { return vram_bytes_ - ((a / unit_) + 1) * unit_ + a % unit_; }

  uint32_t vram(uint64_t address) const {
    std::lock_guard<std::mutex> guard(mutex_);
    const auto f = words_.find(address);
    return f == words_.end() ? 0 : f->second;
  }
  void set_vram(uint64_t address, uint32_t value) {
    std::lock_guard<std::mutex> guard(mutex_);
    words_[address] = value;
  }
  uint32_t instance(uint64_t a) const { return vram(instance_to_vram(a)); }
  void set_instance(uint64_t a, uint32_t value) { set_vram(instance_to_vram(a), value); }

  struct Access {
    uint64_t instance;   // instance address (PRAMIN, aperture) or VRAM address (PEEPHOLE)
    uint32_t value;
    bool write;
    char path;           // 'p' PRAMIN, 'a' aperture, 'e' PEEPHOLE
  };
  std::vector<Access> accesses() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return log_;
  }
  void clear_log() {
    std::lock_guard<std::mutex> guard(mutex_);
    log_.clear();
  }
  uint64_t count(char path, bool write) const {
    std::lock_guard<std::mutex> guard(mutex_);
    uint64_t n = 0;
    for (const Access& a : log_) n += a.path == path && a.write == write;
    return n;
  }
  // Writes to instance address `a` through PRAMIN, in order.
  std::vector<uint32_t> pramin_writes_to(uint64_t a) const {
    std::lock_guard<std::mutex> guard(mutex_);
    std::vector<uint32_t> out;
    for (const Access& x : log_) {
      if (x.path == 'p' && x.write && x.instance == a) out.push_back(x.value);
    }
    return out;
  }
  // Index in the log of the first PRAMIN write to `a`, or SIZE_MAX.
  size_t first_write_index(uint64_t a) const {
    std::lock_guard<std::mutex> guard(mutex_);
    for (size_t i = 0; i < log_.size(); ++i) {
      if (log_[i].write && log_[i].instance == a && log_[i].path == 'p') return i;
    }
    return SIZE_MAX;
  }
  // Index of the last PRAMIN write to `a`, or SIZE_MAX.
  size_t last_write_index(uint64_t a) const {
    std::lock_guard<std::mutex> guard(mutex_);
    size_t at = SIZE_MAX;
    for (size_t i = 0; i < log_.size(); ++i) {
      if (log_[i].write && log_[i].instance == a && log_[i].path == 'p') at = i;
    }
    return at;
  }

  bool hook_read(uint64_t offset, uint8_t bytes, uint64_t* value) override {
    if (bytes != 4) return false;
    std::lock_guard<std::mutex> guard(mutex_);
    if (offset >= 0x700000 && offset < 0x800000) {
      *value = load(instance_to_vram(offset - 0x700000));
      log_.push_back({offset - 0x700000, static_cast<uint32_t>(*value), false, 'p'});
      return true;
    }
    if (offset == 0x001570) {
      *value = rw_addr_;
      return true;
    }
    if (offset == 0x001574) {
      *value = load(rw_addr_);
      log_.push_back({rw_addr_, static_cast<uint32_t>(*value), false, 'e'});
      rw_addr_ = (rw_addr_ + 4) & 0x1ffffffcu;
      return true;
    }
    return false;
  }
  bool hook_write(uint64_t offset, uint8_t bytes, uint64_t value) override {
    if (bytes != 4) return false;
    std::lock_guard<std::mutex> guard(mutex_);
    if (offset >= 0x700000 && offset < 0x800000) {
      words_[instance_to_vram(offset - 0x700000)] = static_cast<uint32_t>(value);
      log_.push_back({offset - 0x700000, static_cast<uint32_t>(value), true, 'p'});
      return true;
    }
    if (offset == 0x001570) {
      rw_addr_ = static_cast<uint32_t>(value) & 0x1ffffffcu;
      return true;
    }
    if (offset == 0x001574) {
      words_[rw_addr_] = static_cast<uint32_t>(value);
      log_.push_back({rw_addr_, static_cast<uint32_t>(value), true, 'e'});
      rw_addr_ = (rw_addr_ + 4) & 0x1ffffffcu;
      return true;
    }
    return false;
  }

  // The instance aperture (BAR2/BAR3): offset = instance address.
  class Aperture final : public hardware::driver::IRegisterSpace {
   public:
    Aperture(Nv30VramModel& vram, uint64_t bytes) : vram_(vram), bytes_(bytes) {}
    uint64_t read(uint64_t offset, uint8_t bytes) override {
      if (bytes != 4 || offset + 4 > bytes_) return ~uint64_t{0};
      std::lock_guard<std::mutex> guard(vram_.mutex_);
      const uint32_t v = vram_.load(vram_.instance_to_vram(offset));
      vram_.log_.push_back({offset, v, false, 'a'});
      return v;
    }
    void write(uint64_t offset, uint8_t bytes, uint64_t value) override {
      if (bytes != 4 || offset + 4 > bytes_) return;
      std::lock_guard<std::mutex> guard(vram_.mutex_);
      vram_.words_[vram_.instance_to_vram(offset)] = static_cast<uint32_t>(value);
      vram_.log_.push_back({offset, static_cast<uint32_t>(value), true, 'a'});
    }
    uint64_t length() const override { return bytes_; }

   private:
    Nv30VramModel& vram_;
    uint64_t bytes_;
  };

 private:
  uint32_t load(uint64_t address) const {
    const auto f = words_.find(address);
    return f == words_.end() ? 0 : f->second;
  }
  mutable std::mutex mutex_;
  uint64_t vram_bytes_;
  uint32_t unit_;
  uint32_t rw_addr_ = 0;
  std::map<uint64_t, uint32_t> words_;
  std::vector<Access> log_;
};

}  // namespace nv30test
