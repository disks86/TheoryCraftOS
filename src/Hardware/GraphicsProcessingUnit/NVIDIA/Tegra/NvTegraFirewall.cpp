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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraFirewall.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraOpcodes.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraSoc.hpp"

namespace hardware::nv_tegra {

namespace {

using Error = NvTegraFirewallError;

// gr2d address registers (11.1), as word offsets in the class.
constexpr uint32_t kGr2dAddressRegisters[] = {0x1a, 0x1b, 0x26, 0x2b, 0x2c, 0x2d, 0x31, 0x32, 0x47, 0x48, 0x49, 0x4a, 0x4b, 0x4c};

constexpr bool gr2d_address(uint32_t offset) {
  for (const uint32_t reg : kGr2dAddressRegisters) {
    if (reg == offset) return true;
  }
  return false;
}

// gr3d address registers (11.2).
constexpr bool gr3d_address(uint32_t offset) {
  if (offset >= 0x100 && offset < 0x120) return (offset & 1) == 0;            // IDX_ATTRIBUTE(n) = 0x100 + 2n, n = 0..15
  if (offset == 0x121 || offset == 0x415 || offset == 0x417 || offset == 0x419 || offset == 0x904 || offset == 0xe2a) return true;
  return (offset - 0x710u < 16) | (offset - 0xe00u < 16) | (offset - 0xe30u < 16) | (offset - 0xe50u < 16) | (offset - 0xe60u < 16);
}

bool class_allowed(const NvTegraClient& client, uint32_t class_id) {
  for (const uint32_t allowed : client.classes) {
    if (allowed == class_id) return true;
  }
  return false;
}

// Walks one gather and calls `data(index, class, offset)` for every data word, `imm(index, class, offset)` for every IMM. Returns the first error.
// `drm` selects the Tegra DRM firewall's opcode set.
template <class OnData, class OnImmediate>
NvTegraFirewallResult walk(ArrayView<const uint32_t> words, const NvTegraClient& client, bool drm, uint32_t* class_state, OnData&& data,
                           OnImmediate&& immediate) {
  uint32_t class_id = class_state ? *class_state : client.engine_class;
  // (the class a gather leaves selected, for the next gather of the job)
  struct Keep {
    uint32_t* state;
    uint32_t& value;
    ~Keep() {
      if (state) *state = value;
    }
  } keep{class_state, class_id};
  bool have_payload = false;
  uint32_t payload = 0;
  const uint64_t size = words.size();
  uint64_t i = 0;
  while (i < size) {
    const uint32_t word = words[i];
    const uint32_t index = static_cast<uint32_t>(i);
    ++i;
    const uint32_t offset = op::offset_of(word);
    // Each data word is visited with the register it goes to; a count past the end is Truncated before any is visited.
    auto run = [&](uint64_t count, auto&& register_of) -> NvTegraFirewallResult {
      if (count > size - i) [[unlikely]] return {Error::Truncated, index};
      for (uint64_t k = 0; k < count; ++k) {
        const NvTegraFirewallResult result = data(static_cast<uint32_t>(i + k), class_id, register_of(k));
        if (!result.ok()) [[unlikely]] return result;
      }
      i += count;
      return {};
    };
    // The k-th set bit of `bits`, as a register offset from `base`.
    auto masked = [&](uint32_t bits, uint32_t base) -> NvTegraFirewallResult {
      const uint32_t count = static_cast<uint32_t>(__builtin_popcount(bits));
      if (count > size - i) [[unlikely]] return {Error::Truncated, index};
      uint32_t remaining = bits;
      for (uint32_t k = 0; k < count; ++k) {
        const uint32_t bit = static_cast<uint32_t>(__builtin_ctz(remaining));
        remaining &= remaining - 1;
        const NvTegraFirewallResult result = data(static_cast<uint32_t>(i + k), class_id, base + bit);
        if (!result.ok()) [[unlikely]] return result;
      }
      i += count;
      return {};
    };
    NvTegraFirewallResult result;
    switch (op::opcode_of(word)) {
      case opcode::kSetClass:
        class_id = op::setclass_class(word);
        if (!class_allowed(client, class_id)) [[unlikely]] return {Error::BadClass, index};
        result = masked(op::setclass_mask(word), offset);
        break;
      case opcode::kIncr:
        result = run(op::count_of(word), [&](uint64_t k) { return offset + static_cast<uint32_t>(k); });
        break;
      case opcode::kNonIncr:
        result = run(op::count_of(word), [&](uint64_t) { return offset; });
        break;
      case opcode::kMask:
        result = masked(op::count_of(word), offset);
        break;
      case opcode::kImm:
        result = immediate(index, class_id, offset);
        break;
      case opcode::kExtend:
        if (drm) [[unlikely]] return {Error::BadOpcode, index};
        break;
      case opcode::kSetPayload:
        if (!drm) [[unlikely]] return {Error::BadOpcode, index};
        payload = op::count_of(word);
        have_payload = true;
        break;
      case opcode::kIncrWide:
      case opcode::kNonIncrWide: {
        if (!drm) [[unlikely]] return {Error::BadOpcode, index};
        if (!have_payload) [[unlikely]] return {Error::MissingPayload, index};
        const uint32_t wide = op::wide_offset(word);
        const bool increment = op::opcode_of(word) == opcode::kIncrWide;
        result = run(payload, [&](uint64_t k) { return increment ? wide + static_cast<uint32_t>(k) : wide; });
        break;
      }
      default:
        return {Error::BadOpcode, index};
    }
    if (!result.ok()) [[unlikely]] return result;
  }
  return {};
}

}  // namespace

const char* firewall_error_name(NvTegraFirewallError error) {
  static constexpr const char* kNames[] = {"none",           "bad opcode",        "bad class",       "truncated",         "address without relocation",
                                           "relocation not at an address", "relocation shift", "immediate address", "missing payload",
                                           "address outside the mappings", "relocation outside", "no gather",     "gather too large",  "gather overflow"};
  const uint32_t index = static_cast<uint32_t>(error);
  return index < sizeof(kNames) / sizeof(kNames[0]) ? kNames[index] : "?";
}

bool is_address_register(uint32_t class_id, uint32_t offset) {
  switch (class_id) {
    case host1x_class::kGr2d:
    case host1x_class::kGr2dSb: return gr2d_address(offset);
    case host1x_class::kGr3d: return gr3d_address(offset);
    case host1x_class::kHost1x: return offset == 0x2b;   // (5.3: probably a copy of the gr2d rule; costs only a relocation check)
    default: return false;
  }
}

bool relocation_target(const NvTegraMapping& buffer, uint64_t target_offset, uint64_t* address) {
  if (target_offset >= buffer.bytes) [[unlikely]] return false;
  uint64_t sum = 0;
  if (__builtin_add_overflow(buffer.iova, target_offset, &sum)) [[unlikely]] return false;
  *address = sum;
  return true;
}

NvTegraFirewallResult apply_relocations(ArrayView<uint32_t> words, ArrayView<const NvTegraRelocation> relocations) {
  // Checked first, so a bad one patches nothing.
  for (const NvTegraRelocation& relocation : relocations) {
    if (relocation.word >= words.size() || relocation.shift >= 64) [[unlikely]] return {Error::RelocationOutside, relocation.word};
  }
  for (const NvTegraRelocation& relocation : relocations) {
    const uint64_t address = relocation.address | (uint64_t{relocation.sector_layout} << 39);   // the sector-layout bit (9.2)
    words[relocation.word] = static_cast<uint32_t>(address >> relocation.shift);
  }
  return {};
}

NvTegraFirewallResult check_gather_sizes(ArrayView<const uint32_t> gather_words, uint64_t data_words) {
  if (gather_words.empty()) [[unlikely]] return {Error::NoGather, 0};
  uint64_t total = 0;
  for (uint64_t i = 0; i < gather_words.size(); ++i) {
    const uint32_t words = gather_words[i];
    if (words > kMaxGatherWords) [[unlikely]] return {Error::GatherTooLarge, static_cast<uint32_t>(i)};
    if (__builtin_add_overflow(total, uint64_t{words}, &total) || total > data_words) [[unlikely]] return {Error::GatherOverflow, static_cast<uint32_t>(i)};
  }
  if (total == 0) [[unlikely]] return {Error::NoGather, 0};
  return {};
}

NvTegraFirewallResult host1x_firewall(ArrayView<const uint32_t> words, const NvTegraClient& client, ArrayView<const NvTegraRelocationSite> sites) {
  uint64_t next = 0;
  auto on_data = [&](uint32_t index, uint32_t class_id, uint32_t offset) -> NvTegraFirewallResult {
    // A relocation before this word patched something that is not an address-register write.
    if (next < sites.size() && sites[next].word < index) [[unlikely]] return {Error::RelocationNotAtAddress, sites[next].word};
    if (!is_address_register(class_id, offset)) {
      if (next < sites.size() && sites[next].word == index) [[unlikely]] return {Error::RelocationNotAtAddress, index};
      return {};
    }
    if (next >= sites.size() || sites[next].word != index) [[unlikely]] return {Error::AddressWithoutRelocation, index};
    if (sites[next].shift != 0) [[unlikely]] return {Error::RelocationShift, index};
    ++next;
    return {};
  };
  // IMM carries its data in the opcode word, which no relocation can patch: refused on an address register.
  auto on_immediate = [&](uint32_t index, uint32_t class_id, uint32_t offset) -> NvTegraFirewallResult {
    if (is_address_register(class_id, offset)) [[unlikely]] return {Error::ImmediateAddress, index};
    if (next < sites.size() && sites[next].word <= index) [[unlikely]] return {Error::RelocationNotAtAddress, sites[next].word};
    return {};
  };
  const NvTegraFirewallResult result = walk(words, client, false, nullptr, on_data, on_immediate);
  if (!result.ok()) [[unlikely]] return result;
  if (next < sites.size()) [[unlikely]] return {Error::RelocationNotAtAddress, sites[next].word};   // every relocation is consumed
  return {};
}

NvTegraFirewallResult drm_firewall(ArrayView<const uint32_t> words, const NvTegraClient& client, ArrayView<const NvTegraMapping> mappings,
                                   uint32_t* class_state) {
  auto on_data = [&](uint32_t index, uint32_t class_id, uint32_t offset) -> NvTegraFirewallResult {
    if (!is_address_register(class_id, offset)) return {};
    const uint64_t value = words[index];
    for (const NvTegraMapping& mapping : mappings) {
      if (value >= mapping.iova && value - mapping.iova < mapping.bytes) return {};
    }
    return {Error::AddressOutsideMapping, index};
  };
  auto on_immediate = [&](uint32_t index, uint32_t class_id, uint32_t offset) -> NvTegraFirewallResult {
    if (is_address_register(class_id, offset)) [[unlikely]] return {Error::ImmediateAddress, index};
    return {};
  };
  return walk(words, client, true, class_state, on_data, on_immediate);
}

}  // namespace hardware::nv_tegra
