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

// A PCI Express hierarchy for the amdgpu core's PCI configuration tests (AmdgpuCore.md 4.1, 4.3, 15.3): functions with a 4 KiB
// configuration space each, written through per-dword write masks and write-one-to-clear masks, memory BARs that size themselves as the
// specification says (the bits below the size read as zero), capability lists, and the Resizable BAR capability whose size field changes
// the BAR's size.
//
// Assumptions of this model (from the PCI and PCI Express base specifications, not from the driver):
//   - Configuration reads of an absent or dead function return all-ones; writes to it are dropped.
//   - The command register's bits 0, 1, 2, 6, 8 and 10 are writable; the status half is write-one-to-clear for bits 24, 27-31.
//   - A memory BAR keeps bits 3:0 (type, prefetchable) read-only and the bits below its size read as zero.
//   - The Resizable BAR control's size field (bits 13:8) is writable only with a size the capability register offers; other values are
//     dropped. The BAR's size follows the field at once.
//   - DEVCTL2 bits 6 (AtomicOp requester) and 7 (egress blocking) are writable only when DEVCAP2 has the matching capability
//     (`requester_capable` stands for the function's ability to request AtomicOps, which DEVCAP2 does not advertise).
//   - `reset()` puts a function's configuration space back to its power-on values (what MODE1 does to the GPU's).
#pragma once
#include <stdint.h>
#include <string.h>
#include <string>
#include <vector>
#include "Hardware/Bus/Pci/IPciBus.hpp"

namespace amdcoretest {

class FakeAmdCorePci : public hardware::IPciBus {
 public:
  struct Function {
    hardware::PciAddress address{};
    uint32_t space[1024] = {};
    uint32_t write_mask[1024] = {};
    uint32_t clear_mask[1024] = {};
    uint32_t power_on[1024] = {};
    uint64_t bar_size[6] = {};
    bool dead = false;
    bool refuse_rebar = false;   // the size field ignores every write (a function that does not resize)
    uint16_t rebar = 0;          // offset of the Resizable BAR capability
    uint16_t last_cap = 0;       // the last standard capability (to chain the next one)
    uint16_t last_ext = 0;
  };
  struct Write {
    hardware::PciAddress address;
    uint16_t offset;
    uint32_t value;
  };

  std::vector<Function*> functions;
  mutable std::vector<Write> writes;
  mutable uint64_t reads = 0;

  ~FakeAmdCorePci() {
    for (Function* f : functions) delete f;
  }

  Function& add(uint8_t bus, uint8_t device, uint8_t function, uint16_t vendor, uint16_t id, uint8_t header_type, uint8_t cls = 0x03) {
    Function* f = new Function();
    f->address = {bus, device, function};
    f->space[0] = uint32_t(vendor) | (uint32_t(id) << 16);
    f->space[2] = uint32_t(cls) << 24;
    f->space[3] = uint32_t(header_type) << 16;
    f->write_mask[1] = 0x0547u;
    f->clear_mask[1] = 0xF9000000u;
    f->write_mask[3] = 0x4000FFFFu;      // cache line, latency, BIST start
    f->write_mask[15] = 0x000000FFu;     // interrupt line
    if (header_type == 1) {
      f->write_mask[6] = 0x00FFFFFFu;    // bus numbers
      f->write_mask[8] = 0xFFF0FFF0u;    // memory window
      f->write_mask[9] = 0xFFF0FFF0u;    // prefetchable window
      f->write_mask[10] = f->write_mask[11] = 0xFFFFFFFFu;
    }
    functions.push_back(f);
    return *f;
  }
  void bridge(Function& f, uint8_t secondary, uint8_t subordinate) {
    f.space[6] = uint32_t(f.address.bus) | (uint32_t(secondary) << 8) | (uint32_t(subordinate) << 16);
  }
  // A 64-bit prefetchable window [base, limit] (1 MiB granularity).
  void prefetch_window(Function& f, uint64_t base, uint64_t limit) {
    f.space[9] = 1u | uint32_t((base >> 16) & 0xFFF0u) | (uint32_t((limit >> 20) & 0xFFFu) << 20) | 0x10000u;
    f.space[10] = uint32_t(base >> 32);
    f.space[11] = uint32_t(limit >> 32);
  }
  void memory_window(Function& f, uint32_t base, uint32_t limit) {
    f.space[8] = ((base >> 16) & 0xFFF0u) | (((limit >> 20) & 0xFFFu) << 20);
  }
  void window_closed(Function& f) {
    f.space[9] = 0x0000FFF1u;
    f.space[10] = 0xFFFFFFFFu;
    f.space[11] = 0;
    f.space[8] = 0x0000FFF0u;
  }

  void bar(Function& f, uint32_t index, uint64_t base, uint64_t size, bool wide, bool prefetchable) {
    f.bar_size[index] = size;
    f.space[4 + index] = uint32_t(base & ~0xFull) | (wide ? 0x4u : 0) | (prefetchable ? 0x8u : 0);
    f.write_mask[4 + index] = uint32_t(~(size - 1)) & ~0xFu;
    if (wide) {
      f.space[5 + index] = uint32_t(base >> 32);
      f.write_mask[5 + index] = size > (1ull << 32) ? uint32_t(~((size - 1) >> 32)) : 0xFFFFFFFFu;
    }
  }

  uint16_t capability(Function& f, uint16_t offset, uint8_t id) {
    if (f.last_cap == 0) {
      f.space[0x34 / 4] = offset;
      f.space[1] |= 1u << 20;   // capability list
    } else {
      f.space[f.last_cap / 4] |= uint32_t(offset) << 8;
    }
    f.space[offset / 4] = id;
    f.last_cap = offset;
    return offset;
  }
  // A PCI Express capability: version, device/port type, DEVCAP2, DEVCTL2's initial value; `requester_capable` lets DEVCTL2 bit 6 be set.
  uint16_t pcie(Function& f, uint16_t offset, uint8_t type, uint8_t version, uint32_t devcap2, uint32_t devctl2 = 0,
                bool requester_capable = true) {
    capability(f, offset, 0x10);
    f.space[offset / 4] |= (uint32_t(version) << 16) | (uint32_t(type) << 20);
    uint32_t i = offset / 4;
    f.write_mask[i + 2] = 0x0000FFFFu;          // DEVCTL
    f.clear_mask[i + 2] = 0x000F0000u;          // DEVSTA errors
    f.write_mask[i + 4] = 0x0000FFFBu;          // LNKCTL
    f.clear_mask[i + 4] = 0xC0000000u;
    f.write_mask[i + 6] = 0x0000FFFFu;          // SLTCTL
    f.clear_mask[i + 6] = 0x011F0000u;
    f.clear_mask[i + 8] = 0x00010000u;          // RTSTA PME status
    if (version >= 2) {
      f.space[i + 9] = devcap2;
      f.space[i + 10] = devctl2;
      f.write_mask[i + 10] = 0x0000FF3Fu | (requester_capable ? 0x40u : 0) | ((devcap2 & 0x40u) ? 0x80u : 0);
      f.write_mask[i + 12] = 0x0000FFFFu;       // LNKCTL2
    }
    return offset;
  }
  uint16_t pm(Function& f, uint16_t offset) {
    capability(f, offset, 0x01);
    f.write_mask[offset / 4 + 1] = 0x00000103u;   // power state, PME enable
    f.clear_mask[offset / 4 + 1] = 0x00008000u;   // PME status
    return offset;
  }
  uint16_t extended(Function& f, uint16_t offset, uint16_t id) {
    if (f.last_ext != 0) {
      f.space[f.last_ext / 4] |= uint32_t(offset) << 20;
    }
    f.space[offset / 4] = uint32_t(id) | (1u << 16);
    f.last_ext = offset;
    return offset;
  }
  // A Resizable BAR capability for BAR 0 with the sizes in `sizes` (bit n: 1 MiB << n) and the current size index.
  uint16_t rebar(Function& f, uint16_t offset, uint64_t sizes, uint32_t current, uint32_t entries = 1) {
    extended(f, offset, 0x15);
    f.rebar = offset;
    for (uint32_t k = 0; k < entries; ++k) {
      uint32_t i = offset / 4 + 1 + 2 * k;
      f.space[i] = k == 0 ? uint32_t((sizes & 0x0FFFFFFFull) << 4) : 0x10u;
      f.space[i + 1] = (k == 0 ? 0u : k + 1) | ((k == 0 ? current : 0) << 8) | (k == 0 ? (entries << 5) : 0) |
                       (k == 0 ? uint32_t((sizes >> 28) & 0xFFFFu) << 16 : 0);
    }
    f.bar_size[0] = 1ull << (20 + current);
    resize_bar(f, 0);
    return offset;
  }

  void freeze() {
    for (Function* f : functions) memcpy(f->power_on, f->space, sizeof(f->space));
  }
  void reset(Function& f) {
    memcpy(f.space, f.power_on, sizeof(f.space));
    if (f.rebar) f.bar_size[0] = 1ull << (20 + ((f.space[f.rebar / 4 + 2] >> 8) & 0x3F));
    resize_bar(f, 0);
  }

  Function* find(hardware::PciAddress a) const {
    for (Function* f : functions)
      if (f->address.bus == a.bus && f->address.device == a.device && f->address.function == a.function) return f;
    return nullptr;
  }
  uint32_t peek(const Function& f, uint16_t offset) const { return f.space[offset / 4]; }
  size_t writes_to(const Function& f, uint16_t offset) const {
    size_t n = 0;
    for (const Write& w : writes) n += same(w.address, f.address) && w.offset == offset;
    return n;
  }
  static bool same(hardware::PciAddress a, hardware::PciAddress b) {
    return a.bus == b.bus && a.device == b.device && a.function == b.function;
  }

  // IPciBus.
  const char* name() const override { return "fake-amdcore-pci"; }
  bool initialize() override { return true; }
  void shutdown() override {}
  uint32_t device_count() const override { return uint32_t(functions.size()); }
  bool pci_device(uint32_t index, hardware::PciDeviceInfo* out) const override {
    if (index >= functions.size()) return false;
    const Function& f = *functions[index];
    out->address = f.address;
    out->vendor_id = uint16_t(f.space[0]);
    out->device_id = uint16_t(f.space[0] >> 16);
    out->class_code = uint8_t(f.space[2] >> 24);
    out->subclass = uint8_t(f.space[2] >> 16);
    out->prog_if = uint8_t(f.space[2] >> 8);
    return true;
  }
  uint32_t read32(hardware::PciAddress a, uint16_t offset) const override {
    ++reads;
    Function* f = find(a);
    if (!f || f->dead || offset >= 4096 || (offset & 3)) return 0xFFFFFFFFu;
    return f->space[offset / 4];
  }
  void write32(hardware::PciAddress a, uint16_t offset, uint32_t value) const override {
    writes.push_back({a, offset, value});
    Function* f = find(a);
    if (!f || f->dead || offset >= 4096 || (offset & 3)) return;
    uint32_t i = offset / 4;
    if (f->rebar && i == uint32_t(f->rebar / 4 + 2)) {
      uint32_t index = (value >> 8) & 0x3F;
      uint64_t sizes = uint64_t(f->space[i - 1] >> 4) | (uint64_t(f->space[i] >> 16) << 28);
      if (f->refuse_rebar || ((sizes >> index) & 1) == 0) return;
      f->space[i] = (f->space[i] & ~(0x3Fu << 8)) | (index << 8);
      f->bar_size[0] = 1ull << (20 + index);
      resize_bar(*f, 0);
      return;
    }
    uint32_t keep = f->space[i] & ~f->write_mask[i];
    uint32_t next = keep | (value & f->write_mask[i]);
    next &= ~(value & f->clear_mask[i]);
    next |= f->space[i] & f->clear_mask[i] & ~value;
    f->space[i] = next;
  }
  uint64_t memory_bar(hardware::PciAddress a, uint8_t index) const override {
    Function* f = find(a);
    if (!f || index > 5) return 0;
    uint32_t low = f->space[4 + index];
    if (low & 1) return 0;
    uint64_t base = low & ~0xFull;
    if (((low >> 1) & 3) == 2 && index < 5) base |= uint64_t(f->space[5 + index]) << 32;
    return base;
  }
  uint16_t find_capability(hardware::PciAddress a, uint8_t id) const override {
    Function* f = find(a);
    if (!f || f->dead || !(f->space[1] & (1u << 20))) return 0;
    uint16_t at = uint16_t(f->space[0x34 / 4] & 0xFC);
    for (int n = 0; at && n < 48; ++n) {
      uint32_t h = f->space[at / 4];
      if ((h & 0xFF) == id) return at;
      at = uint16_t((h >> 8) & 0xFC);
    }
    return 0;
  }

 private:
  static void resize_bar(Function& f, uint32_t index) {
    uint64_t size = f.bar_size[index];
    if (size == 0) return;
    f.write_mask[4 + index] = uint32_t(~(size - 1)) & ~0xFu;
    f.space[4 + index] &= f.write_mask[4 + index] | 0xFu;
    if (((f.space[4 + index] >> 1) & 3) == 2) {
      f.write_mask[5 + index] = size > (1ull << 32) ? uint32_t(~((size - 1) >> 32)) : 0xFFFFFFFFu;
      f.space[5 + index] &= f.write_mask[5 + index];
    }
  }
};

}  // namespace amdcoretest
