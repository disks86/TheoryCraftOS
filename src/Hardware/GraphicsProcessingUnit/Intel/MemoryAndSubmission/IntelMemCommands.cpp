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

#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommands.hpp"

namespace hardware::intel_mem {

namespace {

constexpr uint32_t lo32(uint64_t v) { return static_cast<uint32_t>(v); }
constexpr uint32_t hi32(uint64_t v) { return static_cast<uint32_t>(v >> 32); }
constexpr uint64_t k4G = uint64_t{1} << 32;
// GFX_OP_PIPE_CONTROL(len) of the Commands companion without its length: (0x3 << 29) | (0x3 << 27) | (0x2 << 24).
constexpr uint32_t kPipeControlHeader = (0x3u << 29) | (0x3u << 27) | (0x2u << 24);

// Writes a command whose room was checked: the writer cannot fail half way.
template <uint64_t N>
MemStatus put(IntelMemCommandWriter& w, const uint32_t (&dwords)[N]) {
  if (!w.room(N)) [[unlikely]] {
    w.fail();
    return MemStatus::NoSpace;
  }
  return w.emit(ArrayView<const uint32_t>(dwords)) ? MemStatus::Ok : MemStatus::NoSpace;
}

}  // namespace

MemStatus IntelMemCommands::noop(IntelMemCommandWriter& w, uint32_t count) const {
  if (!w.room(count)) [[unlikely]] {
    w.fail();
    return MemStatus::NoSpace;
  }
  for (uint32_t i = 0; i < count; ++i)
    if (!w.emit(cmd::kMiNoop)) [[unlikely]] return MemStatus::NoSpace;
  return MemStatus::Ok;
}

MemStatus IntelMemCommands::user_interrupt(IntelMemCommandWriter& w) const { return put(w, {cmd::kMiUserInterrupt}); }

MemStatus IntelMemCommands::arb_on_off(IntelMemCommandWriter& w, bool enable) const {
  return put(w, {cmd::kMiArbOnOff | (enable ? cmd::kMiArbEnable : cmd::kMiArbDisable)});
}

MemStatus IntelMemCommands::arb_check(IntelMemCommandWriter& w) const { return put(w, {cmd::kMiArbCheck}); }

MemStatus IntelMemCommands::arb_check_pre_parser(IntelMemCommandWriter& w, bool disable) const {
  if (version_ < 1200) [[unlikely]] return MemStatus::Unsupported;
  return put(w, {cmd::kMiArbCheck | kArbCheckPreParserMask | (disable ? 1u : 0u)});
}

MemStatus IntelMemCommands::batch_buffer_end(IntelMemCommandWriter& w) const { return put(w, {cmd::kMiBatchBufferEnd}); }

MemStatus IntelMemCommands::suspend_flush(IntelMemCommandWriter& w, bool enable) const {
  return put(w, {cmd::kMiSuspendFlush | (enable ? cmd::kMiSuspendFlushEn : 0u)});
}

MemStatus IntelMemCommands::mi_flush(IntelMemCommandWriter& w, uint32_t flags) const {
  if (version_ >= 600) [[unlikely]] return MemStatus::Unsupported;
  if ((flags & ~0x3Fu) != 0) [[unlikely]] return MemStatus::BadArgument;   // MI_FLUSH flag bits 5:0 (Commands companion)
  return put(w, {cmd::kMiFlush | flags});
}

MemStatus IntelMemCommands::batch_buffer_start(IntelMemCommandWriter& w, uint64_t address, BatchMode mode, bool second_level) const {
  const bool user = mode == BatchMode::User;
  if ((address & 3) != 0) [[unlikely]] return MemStatus::BadArgument;
  if (version_ >= 800) {
    if ((address >> 57) != 0) [[unlikely]] return MemStatus::BadArgument;   // beyond the largest (5-level) address space
    const uint32_t header = cmd::kMiBatchBufferStartGen8 | (user ? cmd::kMiBatchPpgttHsw : 0u) | (second_level ? (1u << 22) : 0u);
    return put(w, {header, lo32(address), hi32(address)});
  }
  if (second_level) [[unlikely]] return MemStatus::Unsupported;
  if (address >= k4G) [[unlikely]] return MemStatus::BadArgument;
  uint32_t header = cmd::kMiBatchBufferStart;
  uint32_t dword1 = lo32(address);
  if (version_ < 400) {
    header |= cmd::kMiBatchGtt;
    dword1 |= user ? cmd::kMiBatchNonSecure : 0u;   // gen 2 and 3: bit 0 of the address dword
  } else if (version_ < 600) {
    header |= cmd::kMiBatchGtt | (user ? cmd::kMiBatchNonSecureI965 : 0u);
  } else if (version_ == 750) {
    header |= user ? (cmd::kMiBatchPpgttHsw | cmd::kMiBatchNonSecureHsw) : 0u;
  } else {
    header |= user ? cmd::kMiBatchNonSecureI965 : 0u;
  }
  return put(w, {header, dword1});
}

MemStatus IntelMemCommands::store_dword_index(IntelMemCommandWriter& w, uint32_t offset, uint32_t value) const {
  if ((offset & 3) != 0 || offset >= 4096) [[unlikely]] return MemStatus::BadArgument;
  return put(w, {cmd::kMiStoreDwordIndex, offset, value});
}

MemStatus IntelMemCommands::store_dword(IntelMemCommandWriter& w, uint64_t address, uint32_t value, bool ggtt) const {
  if ((address & 3) != 0) [[unlikely]] return MemStatus::BadArgument;
  const uint32_t space = ggtt ? cmd::kMiUseGgtt : 0u;
  if (version_ >= 800) return put(w, {cmd::kMiStoreDwordImmGen4 | space, lo32(address), hi32(address), value});
  if (address >= k4G) [[unlikely]] return MemStatus::BadArgument;
  if (version_ >= 400) return put(w, {cmd::kMiStoreDwordImmGen4 | space, 0u, lo32(address), value});
  return put(w, {cmd::kMiStoreDwordImm | (ggtt ? cmd::kMiMemVirtual : 0u), lo32(address), value});
}

MemStatus IntelMemCommands::store_qword(IntelMemCommandWriter& w, uint64_t address, uint64_t value, bool ggtt) const {
  if (version_ < 800) [[unlikely]] return MemStatus::Unsupported;
  if ((address & 7) != 0) [[unlikely]] return MemStatus::BadArgument;
  return put(w, {cmd::kMiStoreQwordImmGen8 | (ggtt ? cmd::kMiUseGgtt : 0u), lo32(address), hi32(address), lo32(value), hi32(value)});
}

MemStatus IntelMemCommands::load_register_imm(IntelMemCommandWriter& w, ArrayView<const RegisterWrite> writes, bool engine_relative, bool posted) const {
  if (writes.empty() || writes.size() > cmd::kMiLoadRegisterImmMaxRegs) [[unlikely]] return MemStatus::BadArgument;
  if (engine_relative && version_ < 1100) [[unlikely]] return MemStatus::Unsupported;
  for (const RegisterWrite& r : writes)
    if ((r.offset & 3) != 0) [[unlikely]] return MemStatus::BadArgument;
  const uint64_t dwords = 1 + 2 * writes.size();
  if (!w.room(dwords)) [[unlikely]] {
    w.fail();
    return MemStatus::NoSpace;
  }
  const uint32_t header = cmd::kXeMiLoadRegisterImm | static_cast<uint32_t>(2 * writes.size() - 1) | (engine_relative ? cmd::kMiLriLrmCsMmio : 0u) |
                          (posted ? cmd::kMiLriForcePosted : 0u);
  bool ok = w.emit(header);
  for (const RegisterWrite& r : writes) {
    ok = ok && w.emit(r.offset);
    ok = ok && w.emit(r.value);
  }
  return ok ? MemStatus::Ok : MemStatus::NoSpace;
}

namespace {

MemStatus register_memory(IntelMemCommandWriter& w, uint16_t version, uint32_t opcode_old, uint32_t opcode_gen8, uint32_t offset, uint64_t address,
                          RegisterCommandFlags flags) {
  if ((offset & 3) != 0 || (address & 3) != 0) [[unlikely]] return MemStatus::BadArgument;
  if (flags.engine_relative && version < 1100) [[unlikely]] return MemStatus::Unsupported;
  const uint32_t bits = (flags.ggtt ? cmd::kMiSrmLrmGlobalGtt : 0u) | (flags.engine_relative ? cmd::kMiLriLrmCsMmio : 0u);
  if (version >= 800) return put(w, {opcode_gen8 | bits, offset, lo32(address), hi32(address)});
  if (address >= k4G) [[unlikely]] return MemStatus::BadArgument;
  return put(w, {opcode_old | bits, offset, lo32(address)});
}

}  // namespace

MemStatus IntelMemCommands::store_register_mem(IntelMemCommandWriter& w, uint32_t offset, uint64_t address, RegisterCommandFlags flags) const {
  return register_memory(w, version_, cmd::kMiStoreRegisterMem, cmd::kMiStoreRegisterMemGen8, offset, address, flags);
}

MemStatus IntelMemCommands::load_register_mem(IntelMemCommandWriter& w, uint32_t offset, uint64_t address, RegisterCommandFlags flags) const {
  return register_memory(w, version_, cmd::kMiLoadRegisterMem, cmd::kMiLoadRegisterMemGen8, offset, address, flags);
}

MemStatus IntelMemCommands::load_register_reg(IntelMemCommandWriter& w, uint32_t source, uint32_t destination, bool source_relative,
                                              bool destination_relative) const {
  if ((source & 3) != 0 || (destination & 3) != 0) [[unlikely]] return MemStatus::BadArgument;
  if ((source_relative || destination_relative) && version_ < 1100) [[unlikely]] return MemStatus::Unsupported;
  const uint32_t header = cmd::kMiLoadRegisterReg | (source_relative ? cmd::kMiLrrSourceCsMmio : 0u) | (destination_relative ? cmd::kXeMiLrrDstCsMmio : 0u);
  return put(w, {header, source, destination});
}

MemStatus IntelMemCommands::flush_dw(IntelMemCommandWriter& w, uint32_t flags, PostSync post, uint64_t address, uint64_t value, bool ggtt) const {
  if (version_ < 600) [[unlikely]] return MemStatus::Unsupported;
  // Header flag bits only: the length (bits 5:0) and the post-sync operation are the encoder's.
  if ((flags & (0x3Fu | cmd::kMiFlushDwOpMask)) != 0 || (flags >> 23) != 0) [[unlikely]] return MemStatus::BadArgument;
  if (post != PostSync::None && (address & 7) != 0) [[unlikely]] return MemStatus::BadArgument;
  if (post == PostSync::Qword && version_ < 800) [[unlikely]] return MemStatus::Unsupported;
  const uint32_t op = post == PostSync::None ? 0u : cmd::kMiFlushDwOpStoredw;
  const uint32_t space = (post != PostSync::None && ggtt && (flags & cmd::kMiFlushDwStoreIndex) == 0) ? cmd::kMiFlushDwUseGtt : 0u;
  if (version_ < 800) {
    if (address >= k4G) [[unlikely]] return MemStatus::BadArgument;
    return put(w, {cmd::kMiFlushDw | flags | op, lo32(address) | space, lo32(value)});
  }
  if (post == PostSync::Qword)
    return put(w, {(cmd::kMiFlushDw + 2) | flags | op, lo32(address) | space, hi32(address), lo32(value), hi32(value)});
  return put(w, {(cmd::kMiFlushDw + 1) | flags | op, lo32(address) | space, hi32(address), lo32(value)});
}

MemStatus IntelMemCommands::pipe_control(IntelMemCommandWriter& w, uint32_t flags, uint64_t address, uint64_t value, bool ggtt, uint32_t header_flags) const {
  if (version_ < 600) [[unlikely]] return MemStatus::Unsupported;
  const bool post_sync = (flags & cmd::kPipeControlPostSyncOpMask) != 0;
  if (post_sync && (address & 7) != 0) [[unlikely]] return MemStatus::BadArgument;
  if (header_flags != 0 && (version_ < 1250 || (header_flags & ~0x1E00u) != 0)) [[unlikely]] return MemStatus::BadArgument;
  if (version_ < 800) {
    if (address >= k4G) [[unlikely]] return MemStatus::BadArgument;
    uint32_t dword1 = flags, dword2 = lo32(address);
    if (post_sync && ggtt) {
      if (version_ < 700) dword2 |= cmd::kPipeControlGlobalGtt;   // gen 6: bit 2 of the address dword
      else dword1 |= cmd::kPipeControlGlobalGttIvb;
    }
    return put(w, {kPipeControlHeader | (5 - 2), dword1, dword2, lo32(value), hi32(value)});
  }
  const uint32_t dword1 = flags | (post_sync && ggtt ? cmd::kPipeControlGlobalGttIvb : 0u);
  return put(w, {kPipeControlHeader | (6 - 2) | header_flags, dword1, lo32(address), hi32(address), lo32(value), hi32(value)});
}

MemStatus IntelMemCommands::semaphore_mbox(IntelMemCommandWriter& w, uint32_t select, uint32_t data, uint32_t general_register) const {
  if (version_ < 600 || version_ >= 800) [[unlikely]] return MemStatus::Unsupported;
  if (select > 3 || general_register > 0x3F) [[unlikely]] return MemStatus::BadArgument;
  if (select == 3 && version_ != 750 && version_ != 600) [[unlikely]] return MemStatus::Unsupported;   // general registers: Sandy Bridge PRM, Haswell
  if (select != 3 && general_register != 0) [[unlikely]] return MemStatus::BadArgument;
  const uint32_t header = cmd::kMiSemaphoreMbox | kMboxCompare | kMboxRegister | (select << 16) | (general_register << 8);
  return put(w, {header, data, 0u});
}

MemStatus IntelMemCommands::semaphore_wait(IntelMemCommandWriter& w, uint64_t address, uint32_t data, SemaphoreCompare compare, bool poll,
                                           bool ggtt) const {
  if (version_ < 800) [[unlikely]] return MemStatus::Unsupported;
  if ((address & 3) != 0 || static_cast<uint32_t>(compare) > 5) [[unlikely]] return MemStatus::BadArgument;
  const uint32_t bits = (ggtt ? cmd::kMiSemaphoreGlobalGtt : 0u) | (poll ? cmd::kMiSemaphorePoll : 0u) | (static_cast<uint32_t>(compare) << 12);
  if (version_ >= 1200) return put(w, {cmd::kMiSemaphoreWaitToken | bits, data, lo32(address), hi32(address), 0u});
  return put(w, {cmd::kMiSemaphoreWait | bits, data, lo32(address), hi32(address)});
}

MemStatus IntelMemCommands::set_context(IntelMemCommandWriter& w, uint64_t image, uint32_t flags) const {
  if (version_ < 400 || version_ >= 800) [[unlikely]] return MemStatus::Unsupported;
  if ((image & 0xFFF) != 0 || image >= k4G || (flags & ~0xFu) != 0) [[unlikely]] return MemStatus::BadArgument;
  return put(w, {cmd::kMiSetContext, lo32(image) | kSetContextGgtt | flags});
}

}  // namespace hardware::intel_mem
