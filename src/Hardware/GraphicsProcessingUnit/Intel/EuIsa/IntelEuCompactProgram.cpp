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

// Compaction of a whole kernel (docs/Hardware/Intel/ExecutionUnitIsa.md 11.13 steps 6 and 7, section 10; checklist item I4).
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuCompaction.hpp"

namespace hardware::intel_eu {

namespace {

constexpr uint32_t kNoTarget = ~0u;

// Instructions whose distances count from the next native instruction or that return to it: never compacted.
bool stays_native(Mnemonic m) {
  return m == Mnemonic::Jmpi || m == Mnemonic::Call || m == Mnemonic::Calla || m == Mnemonic::Ret || m == Mnemonic::Brd ||
         m == Mnemonic::Brc;
}

// An ordinary instruction writing ip (Gen4/5 single program flow): its distance is an operand this pass cannot see.
bool arithmetic_on_ip(const Instruction& inst) {
  return inst.dst.file == RegFile::Arf && !inst.dst.indirect && (inst.dst.nr & 0xF0u) == arf::kIp && !is_branch(inst.op) &&
         inst.op != Mnemonic::Jmpi;
}

uint64_t compacted_filler(Generation g, Mnemonic m) {
  const Optional<uint8_t> op = opcode_of(g, m);
  return (op.has_value() ? uint64_t(op.value()) : 0u) | (uint64_t(1) << 29);
}

// Target instruction index of a byte distance in the uncompacted program; kNoTarget for 0 (no offset), false when it points between
// instructions or outside the program (the end itself is allowed).
bool target_of(uint32_t at, int32_t bytes, uint32_t count, uint32_t& target) {
  target = kNoTarget;
  if (bytes == 0) return true;
  if (bytes % int32_t(kNativeBytes) != 0) return false;
  const int64_t t = int64_t(at) + bytes / int32_t(kNativeBytes);
  if (t < 0 || t > int64_t(count)) return false;
  target = static_cast<uint32_t>(t);
  return true;
}

}  // namespace

const char* compact_program_status_name(CompactProgramStatus status) {
  switch (status) {
    case CompactProgramStatus::Ok: return "ok";
    case CompactProgramStatus::EncodeFailed: return "encode failed";
    case CompactProgramStatus::BadBranchTarget: return "bad branch target";
    case CompactProgramStatus::OffsetTooFar: return "offset too far";
    case CompactProgramStatus::OutOfMemory: return "out of memory";
    case CompactProgramStatus::BadOptions: return "bad options";
  }
  return "?";
}

CompactProgramStatus compact_program(const DeviceTraits& device, ArrayView<const Instruction> program, CompactedProgram& out,
                                     const CompactProgramOptions& options) {
  out.qwords.clear();
  out.offsets.clear();
  out.compacted.clear();
  out.padding_instructions = 0;
  out.failed_index = 0;
  const Generation g = device.generation;
  const uint32_t n = static_cast<uint32_t>(program.size());
  if (program.size() >= UINT32_MAX / kNativeBytes) [[unlikely]]
    return CompactProgramStatus::OutOfMemory;
  allocators::IAllocator& allocator = out.allocator;
  List<uint32_t> jip_target(allocator), uip_target(allocator), position(allocator);
  List<uint64_t> word(allocator);
  if (!jip_target.resize(n) || !uip_target.resize(n) || !position.resize(uint64_t(n) + 1) || !word.resize(n) || !out.compacted.resize(n) ||
      !out.offsets.resize(n)) [[unlikely]]
    return CompactProgramStatus::OutOfMemory;

  bool any_ip_arithmetic = false;
  for (uint32_t i = 0; i < n; ++i) {
    const Instruction& inst = program[i];
    any_ip_arithmetic |= arithmetic_on_ip(inst);
    if (!target_of(i, inst.jip, n, jip_target[i]) || !target_of(i, inst.uip, n, uip_target[i])) [[unlikely]] {
      out.failed_index = i;
      return CompactProgramStatus::BadBranchTarget;
    }
  }
  const bool compacting = options.compact && compaction_supported(g) && !any_ip_arithmetic;
  if (options.keep_native.size() != 0 && options.keep_native.size() != program.size()) [[unlikely]]
    return CompactProgramStatus::BadOptions;

  // Instructions whose compaction does not depend on positions are decided once; branches are rechecked as the layout moves.
  for (uint32_t i = 0; i < n; ++i) {
    const Instruction& inst = program[i];
    out.compacted[i] = 0;
    if (!compacting || stays_native(inst.op) || (options.keep_native.size() && options.keep_native[i])) continue;
    if (jip_target[i] == kNoTarget && uip_target[i] == kNoTarget) {
      uint64_t c;
      if (compact_instruction(device, inst, c) == CompactStatus::Ok) {
        word[i] = c;
        out.compacted[i] = 1;
      }
    } else {
      out.compacted[i] = 1;   // tentatively; checked below with real offsets
    }
  }

  // Lay out, patch branch offsets, and drop compaction where it no longer holds, until nothing changes (each round only turns
  // instructions native, so this ends).
  for (uint32_t round = 0; round <= n + 1; ++round) {
    uint32_t pos = 0;
    for (uint32_t i = 0; i < n; ++i) {
      if (g == Generation::G45 && !out.compacted[i] && (pos % kNativeBytes) != 0) pos += kCompactedBytes;   // NENOP
      position[i] = pos;
      pos += out.compacted[i] ? kCompactedBytes : kNativeBytes;
    }
    position[n] = pos;
    bool changed = false;
    if (options.native_within_line) {
      // A native instruction 8 bytes before a line boundary: the nearest compacted instruction before it becomes native (there is one:
      // an odd 8-byte position needs an odd number of compacted instructions before it).
      for (uint32_t i = 0; i < n && !changed; ++i) {
        if (out.compacted[i] || (position[i] % 64u) != 56u) continue;
        for (uint32_t k = i; k-- > 0;) {
          if (out.compacted[k]) {
            out.compacted[k] = 0;
            changed = true;
            break;
          }
        }
      }
      if (changed) continue;
    }
    for (uint32_t i = 0; i < n; ++i) {
      if (jip_target[i] == kNoTarget && uip_target[i] == kNoTarget) continue;
      Instruction inst = program[i];
      if (jip_target[i] != kNoTarget) inst.jip = static_cast<int32_t>(position[jip_target[i]]) - static_cast<int32_t>(position[i]);
      if (uip_target[i] != kNoTarget) inst.uip = static_cast<int32_t>(position[uip_target[i]]) - static_cast<int32_t>(position[i]);
      Word128 native;
      const EncodeStatus e = encode(device, inst, native);
      if (e == EncodeStatus::BadBranchOffset) {
        // The distance is not a whole number of the generation's units (G45 counts 16-byte instructions) or is too far: make the
        // branch and its targets native, which keeps them on 16-byte boundaries.
        bool moved = false;
        const uint32_t touched[3] = {i, jip_target[i], uip_target[i]};
        for (uint32_t t : touched) {
          if (t < n && out.compacted[t]) {
            out.compacted[t] = 0;
            moved = true;
          }
        }
        // A branch whose instructions are all native already is too far only if the layout it was measured with is current: an earlier
        // branch of this round may have turned one of them native after the positions were taken, and the next round measures again.
        if (!moved && changed) continue;
        if (!moved) {
          out.failed_index = i;
          return CompactProgramStatus::OffsetTooFar;
        }
        changed = true;
        continue;
      }
      if (e != EncodeStatus::Ok) [[unlikely]] {
        out.failed_index = i;
        return CompactProgramStatus::EncodeFailed;
      }
      if (out.compacted[i]) {
        uint64_t c;
        if (compact_instruction(device, inst, c) == CompactStatus::Ok) {
          word[i] = c;
        } else {
          out.compacted[i] = 0;
          changed = true;
        }
      }
    }
    if (!changed) break;
  }

  // Emit.
  const uint64_t nenop = compacted_filler(g, Mnemonic::Nenop), nop = compacted_filler(g, Mnemonic::Nop);
  uint32_t pos = 0;
  for (uint32_t i = 0; i < n; ++i) {
    if (pos != position[i]) {
      if (!out.qwords.push_back(nenop)) [[unlikely]]
        return CompactProgramStatus::OutOfMemory;
      ++out.padding_instructions;
      pos += kCompactedBytes;
    }
    out.offsets[i] = pos;
    if (out.compacted[i]) {
      if (!out.qwords.push_back(word[i])) [[unlikely]]
        return CompactProgramStatus::OutOfMemory;
      pos += kCompactedBytes;
      continue;
    }
    Instruction inst = program[i];
    if (jip_target[i] != kNoTarget) inst.jip = static_cast<int32_t>(position[jip_target[i]]) - static_cast<int32_t>(position[i]);
    if (uip_target[i] != kNoTarget) inst.uip = static_cast<int32_t>(position[uip_target[i]]) - static_cast<int32_t>(position[i]);
    Word128 native;
    if (encode(device, inst, native) != EncodeStatus::Ok) [[unlikely]] {
      out.failed_index = i;
      return CompactProgramStatus::EncodeFailed;
    }
    if (!out.qwords.push_back(native.qw[0]) || !out.qwords.push_back(native.qw[1])) [[unlikely]]
      return CompactProgramStatus::OutOfMemory;
    pos += kNativeBytes;
  }
  if ((pos % kNativeBytes) != 0) {
    if (!out.qwords.push_back(nop)) [[unlikely]]
      return CompactProgramStatus::OutOfMemory;
    ++out.padding_instructions;
  }
  return CompactProgramStatus::Ok;
}

}  // namespace hardware::intel_eu
