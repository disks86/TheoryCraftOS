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

// Host tests only: builds flattened device tree blobs, so a test can describe the system-on-chip its driver is for.
//
//   drivertest::FdtBuilder tree;
//   tree.begin_node("");                                   // the root
//   tree.prop_u32("#address-cells", 2).prop_u32("#size-cells", 2);
//   tree.begin_node("npu@fdab0000");
//   tree.prop_strings("compatible", {"rockchip,rk3588-rknn-core"});
//   tree.prop_cells("reg", {0, 0xFDAB0000, 0, 0x1000});
//   tree.end_node();
//   tree.end_node();
//   std::vector<uint8_t> blob = tree.finish();
#pragma once
#include <stdint.h>
#include <initializer_list>
#include <string>
#include <vector>

namespace drivertest {

class FdtBuilder {
 public:
  static constexpr uint32_t kBeginNode = 1, kEndNode = 2, kProp = 3, kNop = 4, kEnd = 9;

  FdtBuilder& begin_node(const std::string& name) {
    put32(structure_, kBeginNode);
    structure_.insert(structure_.end(), name.begin(), name.end());
    structure_.push_back(0);
    pad(structure_);
    return *this;
  }
  FdtBuilder& end_node() {
    put32(structure_, kEndNode);
    return *this;
  }
  FdtBuilder& nop() {
    put32(structure_, kNop);
    return *this;
  }
  FdtBuilder& prop_raw(const std::string& name, const std::vector<uint8_t>& value) {
    put32(structure_, kProp);
    put32(structure_, static_cast<uint32_t>(value.size()));
    put32(structure_, string_offset(name));
    structure_.insert(structure_.end(), value.begin(), value.end());
    pad(structure_);
    return *this;
  }
  FdtBuilder& prop_empty(const std::string& name) { return prop_raw(name, {}); }
  FdtBuilder& prop_cells(const std::string& name, const std::vector<uint32_t>& cells) {
    std::vector<uint8_t> value;
    for (const uint32_t cell : cells) put32(value, cell);
    return prop_raw(name, value);
  }
  FdtBuilder& prop_u32(const std::string& name, uint32_t value) { return prop_cells(name, {value}); }
  FdtBuilder& prop_u64(const std::string& name, uint64_t value) { return prop_cells(name, {static_cast<uint32_t>(value >> 32), static_cast<uint32_t>(value)}); }
  // A reference to another node: its phandle in one cell.
  FdtBuilder& prop_phandle(const std::string& name, uint32_t phandle) { return prop_u32(name, phandle); }
  FdtBuilder& prop_string(const std::string& name, const std::string& text) { return prop_strings(name, {text}); }
  FdtBuilder& prop_strings(const std::string& name, const std::vector<std::string>& texts) {
    std::vector<uint8_t> value;
    for (const std::string& text : texts) {
      value.insert(value.end(), text.begin(), text.end());
      value.push_back(0);
    }
    return prop_raw(name, value);
  }
  // An entry of the memory reservation block.
  FdtBuilder& reserve(uint64_t address, uint64_t bytes) {
    reservations_.push_back({address, bytes});
    return *this;
  }

  // The blob: header, reservation block, structure block (the end token added), strings block. Version 16 leaves the structure size out of the header.
  std::vector<uint8_t> finish(uint32_t version = 17) const {
    std::vector<uint8_t> structure = structure_;
    put32(structure, kEnd);
    std::vector<uint8_t> reserve;
    for (const auto& r : reservations_) {
      put64(reserve, r.first);
      put64(reserve, r.second);
    }
    put64(reserve, 0);
    put64(reserve, 0);
    const uint32_t header = 40, reserve_at = header, structure_at = reserve_at + static_cast<uint32_t>(reserve.size());
    const uint32_t strings_at = structure_at + static_cast<uint32_t>(structure.size());
    const uint32_t total = strings_at + static_cast<uint32_t>(strings_.size());
    std::vector<uint8_t> blob;
    put32(blob, 0xD00DFEED);
    put32(blob, total);
    put32(blob, structure_at);
    put32(blob, strings_at);
    put32(blob, reserve_at);
    put32(blob, version);
    put32(blob, 16);                                             // last compatible version
    put32(blob, 0);                                              // boot CPU
    put32(blob, static_cast<uint32_t>(strings_.size()));
    put32(blob, version >= 17 ? static_cast<uint32_t>(structure.size()) : 0);
    blob.insert(blob.end(), reserve.begin(), reserve.end());
    blob.insert(blob.end(), structure.begin(), structure.end());
    blob.insert(blob.end(), strings_.begin(), strings_.end());
    return blob;
  }

  static void put32(std::vector<uint8_t>& out, uint32_t value) {
    for (int shift = 24; shift >= 0; shift -= 8) out.push_back(static_cast<uint8_t>(value >> shift));
  }
  static void put64(std::vector<uint8_t>& out, uint64_t value) {
    put32(out, static_cast<uint32_t>(value >> 32));
    put32(out, static_cast<uint32_t>(value));
  }
  // Overwrites a big-endian word of a finished blob (the header's fields are at 0, 4, 8... in the order finish() writes them).
  static void patch32(std::vector<uint8_t>& blob, uint64_t offset, uint32_t value) {
    for (int i = 0; i < 4; ++i) blob.at(offset + i) = static_cast<uint8_t>(value >> (24 - 8 * i));
  }

 private:
  static void pad(std::vector<uint8_t>& out) {
    while (out.size() % 4 != 0) out.push_back(0);
  }
  uint32_t string_offset(const std::string& name) {
    // (names are shared, as the device tree compiler does)
    for (uint64_t at = 0; at < strings_.size();) {
      const std::string have(reinterpret_cast<const char*>(strings_.data()) + at);
      if (have == name) return static_cast<uint32_t>(at);
      at += have.size() + 1;
    }
    const uint32_t offset = static_cast<uint32_t>(strings_.size());
    strings_.insert(strings_.end(), name.begin(), name.end());
    strings_.push_back(0);
    return offset;
  }

  std::vector<uint8_t> structure_, strings_;
  std::vector<std::pair<uint64_t, uint64_t>> reservations_;
};

}  // namespace drivertest
