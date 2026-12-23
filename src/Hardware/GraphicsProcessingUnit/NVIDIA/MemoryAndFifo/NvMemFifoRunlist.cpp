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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoRunlist.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoBits.hpp"

namespace hardware::nv_memfifo {

namespace {

using A = NvMemFifoAperture;
using G = NvMemFifoGeneration;
using W = NvMemFifoWait;

constexpr uint64_t kTimeoutUs = 2'000'000;
constexpr uint64_t kIntervalUs = 10;

constexpr uint32_t kNv50RunlistCount = 0x0032ec;
constexpr uint32_t kNv50RunlistAddress = 0x0032f4;
constexpr uint32_t kRunlistBase = 0x002270;
constexpr uint32_t kRunlistSubmit = 0x002274;
constexpr uint32_t kGf100RunlistStatus = 0x00227c;
constexpr uint32_t kGk104RunlistStatus = 0x002284;   // + 8r
constexpr uint32_t kTu102Runlist = 0x002b00;         // + 0x10r: +0 base low, +4 base high, +8 submit, +0xc status

constexpr uint64_t kBit40 = uint64_t{1} << 40;

bool has_runlists(const NvMemFifoChip& chip) { return chip.known() && chip.runlist_entry_bytes != 0; }

// GV100+: every channel entry belongs to a TSG (a channel entry where a TSG header is expected raises BAD_TSG code 5, 5.9).
bool tsg_only(const NvMemFifoChip& chip) { return chip.at_least(G::Volta); }

uint32_t max_tsg_channels(const NvMemFifoChip& chip) { return chip.at_least(G::Volta) ? 128 : 63; }

bool timeslice_ok(const NvMemFifoTimeslice& t) { return t.timeout != 0 && t.scale <= 0xf; }

}  // namespace

bool nvmf_runlist_entry(const NvMemFifoChip& chip, const NvMemFifoRunlistItem& item, ByteView entry) {
  if (!has_runlists(chip) || entry.size() < chip.runlist_entry_bytes) [[unlikely]] return false;
  if (item.tsg) {
    if (!chip.tsg || !timeslice_ok(item.timeslice) || item.id > 0xfff || item.tsg_channels == 0 ||
        item.tsg_channels > max_tsg_channels(chip)) [[unlikely]]
      return false;
    if (chip.at_least(G::Volta)) {
      const uint32_t w0 = (uint32_t{item.timeslice.timeout} << 24) | (uint32_t{item.timeslice.scale} << 16) | 1u;
      return nvmf_store32(entry, 0, w0) && nvmf_store32(entry, 4, item.tsg_channels) && nvmf_store32(entry, 8, item.id) &&
             nvmf_store32(entry, 12, 0);
    }
    const uint32_t w0 = (item.tsg_channels << 26) | (uint32_t{item.timeslice.timeout} << 18) | (uint32_t{item.timeslice.scale} << 14) |
                        0x2000u | item.id;
    return nvmf_store32(entry, 0, w0) && nvmf_store32(entry, 4, 0);
  }

  if (item.runqueue != 0 && (!chip.runqueue_selector || item.runqueue > 1)) [[unlikely]] return false;
  const bool needs_instance = chip.generation >= G::Maxwell;
  if (needs_instance && ((item.instance & 0xfff) != 0 || item.instance >= (uint64_t{1} << 44))) [[unlikely]] return false;
  switch (chip.generation) {
    case G::Nv50:
    case G::G84:
      if (item.id > 0x7f) [[unlikely]] return false;
      return nvmf_store32(entry, 0, item.id);
    case G::Fermi:
      if (item.id > 0x7f) [[unlikely]] return false;
      return nvmf_store32(entry, 0, item.id) && nvmf_store32(entry, 4, 4);
    case G::Kepler:
      if (item.id > 0xfff) [[unlikely]] return false;
      return nvmf_store32(entry, 0, item.id) && nvmf_store32(entry, 4, 0);
    case G::Maxwell:
    case G::Pascal:
      if (item.id > 0xfff) [[unlikely]] return false;
      return nvmf_store32(entry, 0, item.id | (uint32_t{item.runqueue} << 14)) &&
             nvmf_store32(entry, 4, static_cast<uint32_t>(item.instance >> 12));
    default:
      // GV100+: 16 bytes; USERD 512-byte aligned, instance 4 KiB aligned (the channel id sits in its low bits).
      if (item.id > 0xfff || (item.userd & 0x1ff) != 0) [[unlikely]] return false;
      return nvmf_store32(entry, 0, static_cast<uint32_t>(item.userd) | (uint32_t{item.runqueue} << 1)) &&
             nvmf_store32(entry, 4, static_cast<uint32_t>(item.userd >> 32)) &&
             nvmf_store32(entry, 8, static_cast<uint32_t>(item.instance) | item.id) &&
             nvmf_store32(entry, 12, static_cast<uint32_t>(item.instance >> 32));
  }
}

Optional<uint32_t> nvmf_runlist_write(const NvMemFifoChip& chip, ArrayView<const NvMemFifoRunlistItem> items, ByteView buffer) {
  if (!has_runlists(chip)) [[unlikely]] return {};
  const uint32_t size = chip.runlist_entry_bytes;
  if (items.size() > buffer.size() / size) [[unlikely]] return {};
  // Check the TSG grouping before writing anything.
  uint32_t owed = 0;   // channel entries the open TSG still needs
  for (const NvMemFifoRunlistItem& item : items) {
    if (item.tsg) {
      if (owed != 0) [[unlikely]] return {};
      owed = item.tsg_channels;
      if (owed == 0) [[unlikely]] return {};
    } else if (owed != 0) {
      --owed;
    } else if (tsg_only(chip)) [[unlikely]] {
      return {};
    }
  }
  if (owed != 0) [[unlikely]] return {};
  uint64_t at = 0;
  for (const NvMemFifoRunlistItem& item : items) {
    if (!nvmf_runlist_entry(chip, item, buffer.subview(at))) [[unlikely]] return {};
    at += size;
  }
  return static_cast<uint32_t>(items.size());
}

NvMemFifoWait nvmf_runlist_submit(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time,
                                  const NvMemFifoRunlistTarget& target, uint32_t count) {
  if (!has_runlists(chip) || chip.gsp_only) [[unlikely]] return W::Unsupported;
  if ((target.address & 0xfff) != 0 || target.address >= kBit40) [[unlikely]] return W::BadArgument;
  uint32_t code = 0;
  switch (target.aperture) {
    case A::Vram: code = 0; break;
    case A::SystemNonCoherent: code = 3; break;
    default: return W::BadArgument;   // 7.10: VRAM or non-coherent system memory only
  }
  const uint32_t low = static_cast<uint32_t>(target.address);
  const uint32_t high = static_cast<uint32_t>(target.address >> 32);
  switch (chip.generation) {
    case G::Nv50:
    case G::G84:
      if (code != 0 || count > 0xff) [[unlikely]] return W::BadArgument;
      bar0.write32(kNv50RunlistAddress, static_cast<uint32_t>(target.address >> 12));
      bar0.write32(kNv50RunlistCount, count);
      return bar0.poll32(kNv50RunlistCount, 1u << 8, 0, time, kTimeoutUs, kIntervalUs) ? W::Ok : W::Timeout;
    case G::Fermi:
      if (count > 0xfffff) [[unlikely]] return W::BadArgument;
      bar0.write32(kRunlistBase, (code << 28) | static_cast<uint32_t>(target.address >> 12));
      bar0.write32(kRunlistSubmit, 0x01f00000u | count);
      return bar0.poll32(kGf100RunlistStatus, 1u << 20, 0, time, kTimeoutUs, kIntervalUs) ? W::Ok : W::Timeout;
    case G::Kepler:
    case G::Maxwell:
    case G::Pascal:
    case G::Volta:
      if (count > 0xfffff || target.runlist > 0xf) [[unlikely]] return W::BadArgument;
      bar0.write32(kRunlistBase, (code << 28) | static_cast<uint32_t>(target.address >> 12));
      bar0.write32(kRunlistSubmit, (target.runlist << 20) | count);
      return bar0.poll32(kGk104RunlistStatus + 8 * target.runlist, 1u << 20, 0, time, kTimeoutUs, kIntervalUs) ? W::Ok : W::Timeout;
    case G::Turing: {
      if (count > 0xffff || target.runlist > 10) [[unlikely]] return W::BadArgument;
      const uint32_t r = kTu102Runlist + 0x10 * target.runlist;
      bar0.write32(r + 0x0, low | code);
      bar0.write32(r + 0x4, high & 0xff);
      bar0.write32(r + 0x8, count);
      return bar0.poll32(r + 0xc, 1u << 15, 0, time, kTimeoutUs, kIntervalUs) ? W::Ok : W::Timeout;
    }
    default: {
      // GA100+: the runlist block of PTOP.
      if (count > 0xffff || target.block == 0 || (target.block & 0x3ff) != 0) [[unlikely]] return W::BadArgument;
      bar0.write32(target.block + 0x080, low | code);
      bar0.write32(target.block + 0x084, high & 0xff);
      bar0.write32(target.block + 0x088, count);
      return bar0.poll32(target.block + 0x08c, 1u << 15, 0, time, kTimeoutUs, kIntervalUs) ? W::Ok : W::Timeout;
    }
  }
}

NvMemFifoWait NvMemFifoRunlist::commit(driver::IRegisterSpace& bar0, driver::ITimeSource& time, ArrayView<const NvMemFifoRunlistItem> items) {
  const uint32_t next = current_ ^ 1;
  const Optional<uint32_t> count = nvmf_runlist_write(chip_, items, buffers_[next].view);
  if (!count.has_value()) [[unlikely]] return W::BadArgument;
  NvMemFifoRunlistTarget target;
  target.aperture = buffers_[next].aperture;
  target.address = buffers_[next].address;
  target.runlist = runlist_;
  target.block = block_;
  const NvMemFifoWait wait = nvmf_runlist_submit(chip_, bar0, time, target, count.value());
  if (wait == W::Ok || wait == W::Timeout) {
    current_ = next;
    count_ = count.value();
  }
  return wait;
}

}  // namespace hardware::nv_memfifo
