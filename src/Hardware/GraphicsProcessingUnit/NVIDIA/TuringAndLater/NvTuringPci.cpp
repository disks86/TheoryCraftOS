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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringPci.hpp"

namespace hardware::nv_turing {

namespace {

constexpr uint32_t kAllOnes = 0xffffffffu;
constexpr uint32_t kBarIo = 1u << 0;
constexpr uint32_t kBarTypeMask = 3u << 1, kBarType64 = 2u << 1;
constexpr uint32_t kBarPrefetchable = 1u << 3;
constexpr uint32_t kBarAddressMask = ~0xfu;
constexpr uint32_t kMaxStandardCaps = 48;
constexpr uint32_t kMaxExtendedCaps = (4096 - 256) / 4;
constexpr uint64_t kMsiBase = 0xfee00000u;
constexpr uint64_t kMsiMaxDestination = 0xff;
constexpr uint32_t kRebarMaxEntries = 6;
constexpr uint16_t kHeaderDwords = 16;

uint32_t read_dword(NvTuringPciConfig& config, uint16_t offset) { return config.read32(offset); }

// Saved type 0 header, written back in the order of PciFunctionPower's restore: BARs, cache line / latency, interrupt line first, the
// command register (decoding, bus mastering) last, so the function decodes its BARs only once they are all there.
struct SavedHeader {
  uint32_t dwords[kHeaderDwords] = {};
};
SavedHeader save_header(NvTuringPciConfig& config) {
  SavedHeader saved;
  for (uint16_t i = 0; i < kHeaderDwords; ++i) saved.dwords[i] = read_dword(config, static_cast<uint16_t>(i * 4));
  return saved;
}
void restore_header(NvTuringPciConfig& config, const SavedHeader& saved) {
  static constexpr uint16_t kRestored[] = {0x0c, 0x10, 0x14, 0x18, 0x1c, 0x20, 0x24, 0x30, 0x3c};
  for (uint16_t offset : kRestored) config.write32(offset, saved.dwords[offset / 4]);
  config.write16(kNvTuringPciCommand, static_cast<uint16_t>(saved.dwords[1]));
}

}  // namespace

// ---- configuration space ----

bool NvTuringPciConfig::clears_on_one(uint64_t half_offset) const {
  if (half_offset == 0x06) return true;                                    // status
  return express_ != 0 && half_offset == uint64_t{express_} + 0x0a;        // PCI Express Device Status
}

uint64_t NvTuringPciConfig::read(uint64_t offset, uint8_t bytes) {
  if (bus_ == nullptr || offset >= 4096 || bytes == 0 || bytes > 4 || (offset & (bytes - 1)) != 0) [[unlikely]] {
    return bytes >= 4 ? (bytes == 4 ? 0xffffffffu : ~uint64_t{0}) : ((uint64_t{1} << (8 * bytes)) - 1);
  }
  const uint32_t dword = bus_->read32(address_, static_cast<uint16_t>(offset & ~uint64_t{3}));
  const uint32_t shift = static_cast<uint32_t>(offset & 3) * 8;
  const uint64_t mask = bytes >= 4 ? 0xffffffffu : ((uint64_t{1} << (8 * bytes)) - 1);
  return (dword >> shift) & mask;
}

void NvTuringPciConfig::write(uint64_t offset, uint8_t bytes, uint64_t value) {
  if (bus_ == nullptr || offset >= 4096 || bytes == 0 || bytes > 4 || (offset & (bytes - 1)) != 0) [[unlikely]] return;
  const uint16_t base = static_cast<uint16_t>(offset & ~uint64_t{3});
  if (bytes == 4) {
    bus_->write32(address_, base, static_cast<uint32_t>(value));
    return;
  }
  uint32_t dword = bus_->read32(address_, base);
  // The other half of the dword, when it holds write-one-to-clear bits, is written as zeros so the write does not clear them.
  for (uint64_t half = base; half < uint64_t{base} + 4; half += 2) {
    if ((half & ~uint64_t{1}) != (offset & ~uint64_t{1}) && clears_on_one(half)) dword &= ~(0xffffu << ((half - base) * 8));
  }
  const uint32_t shift = static_cast<uint32_t>(offset & 3) * 8;
  const uint32_t mask = static_cast<uint32_t>(((uint64_t{1} << (8 * bytes)) - 1) << shift);
  dword = (dword & ~mask) | ((static_cast<uint32_t>(value) << shift) & mask);
  bus_->write32(address_, base, dword);
}

const char* nv_turing_pci_status_name(NvTuringPciStatus status) {
  switch (status) {
    case NvTuringPciStatus::Ok: return "ok";
    case NvTuringPciStatus::NoDevice: return "pci: the function does not answer";
    case NvTuringPciStatus::NotNvidia: return "pci: not an NVIDIA function";
    case NvTuringPciStatus::BadBar0: return "pci: BAR0 is not 16 MiB of 32-bit memory";
    case NvTuringPciStatus::BadBar1: return "pci: no BAR1";
    case NvTuringPciStatus::BadBar2: return "pci: no BAR2";
    case NvTuringPciStatus::BadResizableBar: return "pci: the Resizable BAR capability disagrees with the BARs";
    case NvTuringPciStatus::NoExpress: return "pci: no PCI Express capability";
    case NvTuringPciStatus::NoFlr: return "pci: no function level reset";
    case NvTuringPciStatus::ResetTimeout: return "pci: the function did not come back from its reset";
  }
  return "pci: unknown status";
}

// ---- BARs ----

bool nv_turing_pci_read_bar(NvTuringPciConfig& config, uint8_t index, NvTuringPciBar* out) {
  if (index > 5) [[unlikely]] return false;
  const uint16_t offset = nv_turing_pci_bar_offset(index);
  const uint32_t low = read_dword(config, offset);
  if (low == kAllOnes || (low & kBarIo) != 0) [[unlikely]] return false;
  const bool wide = (low & kBarTypeMask) == kBarType64;
  if (wide && index > 4) [[unlikely]] return false;
  const uint32_t high = wide ? read_dword(config, static_cast<uint16_t>(offset + 4)) : 0;

  // Decoding off while the BAR holds all-ones, so the function never answers at the probe address.
  const uint16_t command = config.read16(kNvTuringPciCommand);
  config.write16(kNvTuringPciCommand, static_cast<uint16_t>(command & ~kNvTuringPciCommandMemory));
  config.write32(offset, kAllOnes);
  const uint32_t size_low = read_dword(config, offset);
  uint32_t size_high = 0xffffffffu;
  if (wide) {
    config.write32(static_cast<uint16_t>(offset + 4), kAllOnes);
    size_high = read_dword(config, static_cast<uint16_t>(offset + 4));
    config.write32(static_cast<uint16_t>(offset + 4), high);
  }
  config.write32(offset, low);
  config.write16(kNvTuringPciCommand, command);

  const uint64_t mask = (uint64_t{size_high} << 32) | (size_low & kBarAddressMask);
  if ((size_low & kBarAddressMask) == 0 && (!wide || size_high == 0)) [[unlikely]] return false;   // not implemented
  const uint64_t span = (~mask) + 1;
  if (span == 0 || (span & (span - 1)) != 0) [[unlikely]] return false;   // not a power of two: a malformed BAR
  out->index = index;
  out->wide = wide;
  out->prefetchable = (low & kBarPrefetchable) != 0;
  out->base = (uint64_t{high} << 32) | (low & kBarAddressMask);
  out->bytes = span;
  return true;
}

uint16_t nv_turing_pci_find_capability(NvTuringPciConfig& config, uint8_t id) {
  if ((config.read16(0x06) & kNvTuringPciStatusCapabilities) == 0) return 0;
  uint16_t pointer = config.read8(kNvTuringPciCapabilityPointer) & 0xfc;
  for (uint32_t step = 0; step < kMaxStandardCaps && pointer >= 0x40; ++step) {
    const uint32_t header = read_dword(config, pointer);
    if (header == kAllOnes) [[unlikely]] return 0;
    if ((header & 0xff) == id) return pointer;
    pointer = static_cast<uint16_t>((header >> 8) & 0xfc);
  }
  return 0;
}

uint16_t nv_turing_pci_find_extended(NvTuringPciConfig& config, uint16_t id) {
  uint16_t pointer = kNvTuringPciExtendedStart;
  for (uint32_t step = 0; step < kMaxExtendedCaps; ++step) {
    const uint32_t header = read_dword(config, pointer);
    if (header == 0 || header == kAllOnes) return 0;
    if ((header & 0xffff) == id) return pointer;
    const uint16_t next = static_cast<uint16_t>((header >> 20) & 0xffc);
    if (next < kNvTuringPciExtendedStart || next <= pointer) return 0;   // the list only moves forward
    pointer = next;
  }
  return 0;
}

uint64_t NvTuringResizableBar::largest_bytes() const {
  if (supported == 0) return 0;
  return uint64_t{1} << (63 - __builtin_clzll(supported) + 20);
}

namespace {

// Resizable BAR (PCIe 7.8.6): control at +8 + 8i (bits 2:0 BAR index, 7:5 number of entries in entry 0, 13:8 current size as
// log2(bytes) - 20), capability at +4 + 8i (bits 31:4: size 2^(n + 20) offered for bit n + 4).
NvTuringPciStatus read_resizable(NvTuringPciConfig& config, NvTuringPciBars* bars) {
  const uint16_t cap = nv_turing_pci_find_extended(config, kNvTuringPciExtResizableBar);
  if (cap == 0) return NvTuringPciStatus::Ok;
  if (cap > 4096 - 8 - 8 * kRebarMaxEntries) [[unlikely]] return NvTuringPciStatus::BadResizableBar;
  const uint32_t entries = (read_dword(config, static_cast<uint16_t>(cap + 8)) >> 5) & 7;
  if (entries == 0 || entries > kRebarMaxEntries) [[unlikely]] return NvTuringPciStatus::BadResizableBar;
  for (uint32_t i = 0; i < entries; ++i) {
    const uint32_t capability = read_dword(config, static_cast<uint16_t>(cap + 4 + 8 * i));
    const uint32_t control = read_dword(config, static_cast<uint16_t>(cap + 8 + 8 * i));
    const uint8_t index = control & 7;
    const uint32_t current = (control >> 8) & 0x3f;
    const uint64_t supported = capability >> 4;
    if (current > 43 || (supported & (uint64_t{1} << current)) == 0) [[unlikely]] return NvTuringPciStatus::BadResizableBar;
    NvTuringResizableBar* entry = nullptr;
    const NvTuringPciBar* bar = nullptr;
    if (index == bars->bar1.index) {
      entry = &bars->resizable1;
      bar = &bars->bar1;
    } else if (index == bars->bar2.index) {
      entry = &bars->resizable2;
      bar = &bars->bar2;
    }
    if (entry == nullptr) continue;   // a BAR this unit does not use
    if (entry->present) [[unlikely]] return NvTuringPciStatus::BadResizableBar;   // two entries for one BAR
    entry->present = true;
    entry->current_bytes = uint64_t{1} << (current + 20);
    entry->supported = supported;
    if (entry->current_bytes != bar->bytes) [[unlikely]] return NvTuringPciStatus::BadResizableBar;
  }
  return NvTuringPciStatus::Ok;
}

// The first memory BAR at or after `index`: true with `*out` filled, false when none is left.
bool next_memory_bar(NvTuringPciConfig& config, uint8_t index, NvTuringPciBar* out) {
  for (uint8_t i = index; i < 6; ++i) {
    const uint32_t low = read_dword(config, nv_turing_pci_bar_offset(i));
    if ((low & kBarIo) != 0) continue;
    if (!nv_turing_pci_read_bar(config, i, out)) continue;   // unimplemented: try the next slot
    return true;
  }
  return false;
}

}  // namespace

NvTuringPciStatus nv_turing_pci_find_bars(NvTuringPciConfig& config, NvTuringPciBars* out) {
  *out = NvTuringPciBars{};
  const uint32_t id = read_dword(config, 0x00);
  if (id == kAllOnes) [[unlikely]] return NvTuringPciStatus::NoDevice;
  if ((id & 0xffff) != kNvTuringVendor) [[unlikely]] return NvTuringPciStatus::NotNvidia;
  NvTuringPciBar bar0;
  if (!nv_turing_pci_read_bar(config, 0, &bar0) || bar0.wide || bar0.base == 0 || bar0.bytes < kNvTuringBar0Bytes) [[unlikely]]
    return NvTuringPciStatus::BadBar0;
  NvTuringPciBar bar1;
  if (!next_memory_bar(config, 1, &bar1) || bar1.base == 0) [[unlikely]] return NvTuringPciStatus::BadBar1;
  NvTuringPciBar bar2;
  const uint8_t after1 = static_cast<uint8_t>(bar1.index + (bar1.wide ? 2 : 1));
  if (!next_memory_bar(config, after1, &bar2) || bar2.base == 0) [[unlikely]] return NvTuringPciStatus::BadBar2;
  out->bar0 = bar0;
  out->bar1 = bar1;
  out->bar2 = bar2;
  return read_resizable(config, out);
}

bool nv_turing_pci_enable(NvTuringPciConfig& config, uint16_t* previous) {
  const uint16_t command = config.read16(kNvTuringPciCommand);
  if (command == 0xffff) [[unlikely]] return false;
  *previous = command;
  const uint16_t wanted = command | kNvTuringPciCommandMemory | kNvTuringPciCommandBusMaster;
  config.write16(kNvTuringPciCommand, wanted);
  if ((config.read16(kNvTuringPciCommand) & wanted) != wanted) [[unlikely]] {
    config.write16(kNvTuringPciCommand, command);
    return false;
  }
  return true;
}

void nv_turing_pci_restore(NvTuringPciConfig& config, uint16_t previous) {
  constexpr uint16_t kBits = kNvTuringPciCommandMemory | kNvTuringPciCommandBusMaster;
  const uint16_t now = config.read16(kNvTuringPciCommand);
  if (now == 0xffff) [[unlikely]] return;
  config.write16(kNvTuringPciCommand, static_cast<uint16_t>((now & ~kBits) | (previous & kBits)));
}

// ---- 15: function level reset ----

NvTuringPciStatus nv_turing_pci_function_reset(NvTuringPciConfig& config, driver::ITimeSource& time) {
  const uint16_t express = nv_turing_pci_find_capability(config, kNvTuringPciCapExpress);
  if (express == 0 || express > 4096 - 12) [[unlikely]] return NvTuringPciStatus::NoExpress;
  config.set_express_capability(express);
  const uint32_t capabilities = read_dword(config, static_cast<uint16_t>(express + 4));
  if (capabilities == kAllOnes || (capabilities & kNvTuringPcieDevCapFlr) == 0) [[unlikely]] return NvTuringPciStatus::NoFlr;

  const SavedHeader saved = save_header(config);
  const uint16_t status = static_cast<uint16_t>(express + 0x0a);
  // Outstanding transactions are given 100 ms; the reset discards whatever is still pending after that.
  (void)driver::IRegisterSpace::poll(time, kNvTuringFlrPendingUs, kNvTuringFlrPollUs,
                                     [&] { return (config.read16(status) & kNvTuringPcieDevStaPending) == 0; });
  const uint16_t control = static_cast<uint16_t>(express + 0x08);
  config.write16(control, static_cast<uint16_t>(config.read16(control) | kNvTuringPcieDevCtlFlr));
  time.delay_us(kNvTuringFlrWaitUs);
  const bool back = driver::IRegisterSpace::poll(time, kNvTuringFlrReadyUs, kNvTuringFlrPollUs, [&] {
    const uint32_t id = read_dword(config, 0x00);
    return id != kAllOnes && (id & 0xffff) == kNvTuringVendor;
  });
  if (!back) [[unlikely]] return NvTuringPciStatus::ResetTimeout;
  restore_header(config, saved);
  return NvTuringPciStatus::Ok;
}

// ---- MSI ----

bool nv_turing_msi_address(uint64_t apic_id, uint64_t* address) {
#if defined(__x86_64__) || defined(__i386__)
  if (apic_id > kMsiMaxDestination) [[unlikely]] return false;
  *address = kMsiBase | (apic_id << 12);
  return true;
#else
  (void)apic_id;
  (void)address;
  (void)kMsiBase;
  (void)kMsiMaxDestination;
  return false;
#endif
}

bool NvTuringPciMsi::program_message(uint32_t vector) {
  uint64_t address = 0;
  if (vector > 0xff || !nv_turing_msi_address(destination_, &address)) [[unlikely]] return false;
  return msi_.enable(function_, address, static_cast<uint16_t>(vector));
}

}  // namespace hardware::nv_turing
