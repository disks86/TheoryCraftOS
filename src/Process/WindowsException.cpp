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
#include "Process/WindowsException.hpp"
#include "Process/Process.hpp"
#include "Utility/ByteStream.hpp"
#if defined(__x86_64__)
#include <cpuid.h>
#endif

namespace process {

namespace {

constexpr uint64_t kUserLimit = 0x0000800000000000ull;      // addresses at or above are not canonical user addresses
constexpr uint64_t kFlagsUser = 0x0DD5;                      // CF PF AF ZF SF TF DF OF: what a program may set (TF: single-stepping for a debugger)
constexpr uint32_t kMxcsrUsable = 0xFFBF;

uint32_t mxcsr_of(const uint8_t* fpu) { return uint32_t(fpu[24]) | uint32_t(fpu[25]) << 8 | uint32_t(fpu[26]) << 16 | uint32_t(fpu[27]) << 24; }

constexpr uint32_t kStatusSuccess = 0, kStatusInvalidParameter = 0xC000000Du, kStatusNotSupported = 0xC00000BBu, kStatusBufferOverflow = 0x80000005u;

// ---- The extended state (XSAVE) in a CONTEXT: CONTEXT_EX and XSTATE ------------------------------------------------------------------------------------------
// A CONTEXT with CONTEXT_XSTATE is followed by a CONTEXT_EX: the chunks All, Legacy and XState, each a 32-bit offset from the CONTEXT_EX and a 32-bit length. The
// XState chunk is an XSAVE area without its legacy part: the 64-byte header (Mask = XSTATE_BV, CompactionMask = XCOMP_BV, then six reserved quadwords) and the
// components, at their offsets less 512.
constexpr uint64_t kXStateExtendedMask = 0xE4;      // the components an X86Context holds: AVX, and the three of AVX-512
constexpr uint32_t kContextExBytes = 0x20;          // CONTEXT_EX of x64 (three chunks and eight bytes of padding)

XStateLayout g_xstate_layout;
bool g_xstate_probed = false;

void probe_xstate(XStateLayout* out) {
#if defined(__x86_64__)
  uint32_t a = 0, b = 0, c = 0, d = 0;
  __cpuid(0, a, b, c, d);
  if (a < 0xD) return;
  __cpuid(1, a, b, c, d);
  if (!((c >> 27) & 1) || !((c >> 28) & 1)) return;      // no OSXSAVE (the kernel did not turn XSAVE on), or no AVX
  uint32_t low = 0, high = 0;
  __asm__ volatile("xgetbv" : "=a"(low), "=d"(high) : "c"(0));
  const uint64_t enabled = (uint64_t{high} << 32 | low) & (kXStateExtendedMask | 3);
  if ((enabled & 7) != 7) return;
  XStateLayout layout;
  layout.enabled = enabled;
  __cpuid_count(0xD, 1, a, b, c, d);
  layout.optimized = a & 1;
  layout.compaction = (a >> 1) & 1;
  layout.offset[0] = 0; layout.size[0] = 160;      // x87: the FXSAVE image up to the XMM registers
  layout.offset[1] = 160; layout.size[1] = 256;    // SSE: XMM0..15
  uint32_t end = kXStateLegacyBytes + kXStateHeaderBytes;
  for (uint32_t i = 2; i < 64; ++i) {
    if (!(enabled & (uint64_t{1} << i))) continue;
    __cpuid_count(0xD, i, a, b, c, d);
    layout.size[i] = a;
    layout.offset[i] = b;
    if ((c >> 1) & 1) layout.aligned |= uint64_t{1} << i;
    end = end > a + b ? end : a + b;
  }
  layout.standard_bytes = end;
  layout.compacted_bytes = kXStateLegacyBytes + xstate_bytes(layout, kXStateCompacted | enabled, enabled);
  // (the X86Context keeps each component in an array of the size the architecture fixes: a processor that says otherwise gets no extended state in CONTEXTs)
  X86Context probe;
  for (uint32_t i = 2; i < 8; ++i) {
    if ((enabled >> i) & 1 && xstate_component(probe, i).size() != layout.size[i]) [[unlikely]] return;
  }
  *out = layout;
#else
  (void)out;
#endif
}

// The CONTEXT_EX at `at` and the XSTATE it points to: where the XSTATE is and how long the caller says it is, and its header (which must be there).
struct XStateChunk {
  uint64_t at = 0;
  uint32_t length = 0;
  uint64_t mask = 0, compaction = 0;
};
uint32_t read_xstate_chunk(Process& process, uint64_t context_ex_at, XStateChunk* out) {
  uint8_t chunks[24];
  if (!process.read_user(context_ex_at, ByteView(chunks))) [[unlikely]] return kStatusAccessViolation;
  ByteReader r{ConstByteView(chunks)};
  r.skip(16);      // All, Legacy
  const int32_t offset = int32_t(r.le32());
  out->length = r.le32();
  out->at = context_ex_at + uint64_t(int64_t(offset));
  if (out->length < kXStateHeaderBytes) [[unlikely]] return kStatusInvalidParameter;
  uint8_t header[16];
  if (!process.read_user(out->at, ByteView(header))) [[unlikely]] return kStatusAccessViolation;
  ByteReader h{ConstByteView(header)};
  out->mask = h.le64();
  out->compaction = h.le64();
  return kStatusSuccess;
}

// GetThreadContext's half: the components the caller's XSTATE asks for (its CompactionMask where CONTEXTs are compacted, else its Mask) go into it, with a header that
// says which of them are in use; components in their initial state are not written. STATUS_BUFFER_OVERFLOW (header written) if they do not fit.
uint32_t store_xstate(Process& process, uint64_t context_ex_at, const X86Context& at) {
  const XStateLayout& layout = xstate_layout();
  const uint64_t extended = layout.enabled & ~uint64_t{3};
  if (!extended) [[unlikely]] return kStatusNotSupported;
  XStateChunk chunk;
  if (const uint32_t status = read_xstate_chunk(process, context_ex_at, &chunk)) [[unlikely]] return status;
  const uint32_t largest = xstate_bytes(layout, layout.compaction ? kXStateCompacted | extended : 0, extended);
  if (chunk.length > largest) [[unlikely]] return kStatusInvalidParameter;
  const uint64_t wanted = (layout.compaction ? chunk.compaction : chunk.mask) & extended;
  const uint64_t in_use = at.xstate_in_use & at.xstate_present & wanted;
  const uint64_t compaction = layout.compaction ? kXStateCompacted | wanted : 0;
  uint8_t header[kXStateHeaderBytes] = {};
  ByteWriter w{ByteView(header)};
  w.le64(in_use);
  w.le64(compaction);
  if (!process.write_user(chunk.at, ConstByteView(header))) [[unlikely]] return kStatusAccessViolation;
  if (chunk.length < xstate_bytes(layout, compaction, in_use)) return kStatusBufferOverflow;
  for (uint64_t left = in_use; left; left &= left - 1) {
    const uint32_t feature = uint32_t(__builtin_ctzll(left));
    if (!process.write_user(chunk.at + xstate_offset(layout, compaction, feature) - kXStateLegacyBytes, xstate_component(at, feature))) [[unlikely]]
      return kStatusAccessViolation;
  }
  return kStatusSuccess;
}

// SetThreadContext's and NtContinue's half: the components the XSTATE describes (those of its CompactionMask when it is compacted, all of them in the standard
// layout) are taken from it - those its Mask has from their bytes, the others in their initial state; components it does not describe stay as they are.
uint32_t apply_xstate(Process& process, uint64_t context_ex_at, X86Context* context) {
  const XStateLayout& layout = xstate_layout();
  const uint64_t extended = layout.enabled & ~uint64_t{3};
  if (!extended) [[unlikely]] return kStatusNotSupported;
  XStateChunk chunk;
  if (const uint32_t status = read_xstate_chunk(process, context_ex_at, &chunk)) [[unlikely]] return status;
  const uint64_t compaction = (chunk.compaction & kXStateCompacted) ? chunk.compaction : 0;
  const uint64_t described = compaction ? compaction & extended : extended;
  const uint64_t in_use = chunk.mask & described;
  if (chunk.length < xstate_bytes(layout, compaction, in_use)) [[unlikely]] return kStatusInvalidParameter;
  X86Context updated = *context;      // (nothing changes unless all of it can be read)
  for (uint64_t left = described; left; left &= left - 1) {
    const uint32_t feature = uint32_t(__builtin_ctzll(left));
    const ByteView registers = xstate_component(updated, feature);
    if (!(in_use >> feature & 1)) {
      registers.fill(0);
    } else if (!process.read_user(chunk.at + xstate_offset(layout, compaction, feature) - kXStateLegacyBytes, registers)) [[unlikely]] {
      return kStatusAccessViolation;
    }
  }
  updated.xstate_present |= described;
  updated.xstate_in_use = (updated.xstate_in_use & ~described) | in_use;
  *context = updated;
  return kStatusSuccess;
}

// ---- A 32-bit program (i386): its CONTEXT is 0x2CC bytes, its EXCEPTION_RECORD 0x50 ----------------------------------------------------------------------------------
// CONTEXT of i386: ContextFlags 0, Dr0..Dr7 at 4, FloatSave (the FSAVE layout, 112 bytes) at 0x1C, SegGs/Fs/Es/Ds at 0x8C, Edi Esi Ebx Edx Ecx Eax at 0x9C,
// Ebp Eip SegCs EFlags Esp SegSs at 0xB4, ExtendedRegisters (the FXSAVE image) at 0xCC.
constexpr uint32_t kFloatSaveAt = 0x1C, kSegmentsAt = 0x8C, kIntegerAt = 0x9C, kControlAt = 0xB4, kExtendedAt = 0xCC;
constexpr uint64_t kUserLimit32 = 0x80000000ull;
constexpr uint32_t kIntegerOrder32[6] = {X86Context::kRdi, X86Context::kRsi, X86Context::kRbx, X86Context::kRdx, X86Context::kRcx, X86Context::kRax};      // Edi Esi Ebx Edx Ecx Eax
// The selectors a Windows thread runs with (Kernel/UserEntry.hpp), the same as on Windows: 32-bit code 0x23, 64-bit code 0x33, data and stack 0x2B (DS, ES, SS, and GS),
// and FS the 32-bit TEB segment 0x53 in both 32-bit and 64-bit programs.
constexpr uint16_t kUserCode32 = 0x23, kUserCode64 = 0x33, kUserData = 0x2B, kUserTeb = 0x53;

// The x87 state of an FXSAVE image in the older FSAVE layout (FLOATING_SAVE_AREA), which a 32-bit CONTEXT also carries.
void write_float_save(ByteWriter& w, ConstByteView image) {
  ByteReader r(image);
  const uint16_t control = r.le16(), status = r.le16();
  const uint8_t present = r.u8();      // one bit per physical register: in use
  r.skip(1);
  const uint16_t opcode = r.le16();      // (the last x87 instruction's opcode, FOP)
  const uint32_t error_offset = r.le32();
  const uint16_t error_selector = r.le16();
  r.skip(2);
  const uint32_t data_offset = r.le32();
  const uint16_t data_selector = r.le16();
  // The full tag word: two bits per physical register (valid, zero, special, empty), worked out from the register's value.
  const uint32_t top = (status >> 11) & 7;
  uint16_t tags = 0;
  for (uint32_t physical = 0; physical < 8; ++physical) {
    uint32_t tag = 3;
    if (present & (1u << physical)) {
      const ConstByteView value = image.subview(32 + 16 * ((physical - top) & 7), 10);
      const uint32_t exponent = (uint32_t(value[9]) << 8 | value[8]) & 0x7FFF;
      bool zero_mantissa = true;
      for (uint32_t i = 0; i < 8; ++i) zero_mantissa = zero_mantissa && value[i] == 0;
      if (exponent == 0x7FFF || (exponent == 0 && !zero_mantissa) || (exponent != 0 && !(value[7] & 0x80))) tag = 2;
      else if (exponent == 0 && zero_mantissa) tag = 1;
      else tag = 0;
    }
    tags = uint16_t(tags | tag << (2 * physical));
  }
  // (as 64-bit Windows converts an FXSAVE image for a WoW64 thread: the 16-bit words with the upper halves zero, and FOP in the upper half of the error selector)
  w.le32(control);
  w.le32(status);
  w.le32(tags);
  w.le32(error_offset);
  w.le32(error_selector | uint32_t{opcode} << 16);
  w.le32(data_offset);
  w.le32(data_selector);
  for (uint32_t i = 0; i < 8; ++i) w.bytes(image.subview(32 + 16 * i, 10));
  w.le32(0);      // Cr0NpxState
}

// The other way: the x87 part of an FXSAVE image from a FLOATING_SAVE_AREA (the SSE registers are not in one, and stay).
void read_float_save(ConstByteView area, ByteView fpu) {
  ByteReader r(area);
  const uint32_t control = r.le32(), status = r.le32(), tags = r.le32(), error_offset = r.le32(), error_selector = r.le32(), data_offset = r.le32(),
                 data_selector = r.le32();
  const ConstByteView registers = r.take(80);
  if (!r.ok()) return;
  uint8_t present = 0;
  for (uint32_t physical = 0; physical < 8; ++physical)
    if (((tags >> (2 * physical)) & 3) != 3) present = uint8_t(present | 1u << physical);
  uint8_t head[24] = {};
  ByteWriter w{ByteView(head)};
  w.le16(uint16_t(control));
  w.le16(uint16_t(status));
  w.u8(present);
  w.u8(0);
  w.le16(uint16_t((error_selector >> 16) & 0x7FF));      // FOP (11 bits), which the upper half of the error selector carries
  w.le32(error_offset);
  w.le16(uint16_t(error_selector));
  w.le16(0);
  w.le32(data_offset);
  w.le16(uint16_t(data_selector));
  w.le16(0);
  fpu.first(sizeof(head)).copy_from(ConstByteView(head));
  for (uint32_t i = 0; i < 8; ++i) {
    const ByteView slot = fpu.subview(32 + 16 * i, 16);
    slot.fill(0);
    slot.first(10).copy_from(registers.subview(10 * i, 10));
  }
}

void write_context32(ByteWriter& w, const X86Context& at, uint32_t flags) {
  w.le32(flags);
  for (uint64_t value : at.dr) w.le32(uint32_t(value));      // Dr0..Dr3, Dr6, Dr7
  write_float_save(w, ConstByteView(at.fpu, sizeof(at.fpu)));
  w.le32(kUserData); w.le32(kUserTeb); w.le32(kUserData); w.le32(kUserData);      // gs, fs, es, ds
  for (uint32_t index : kIntegerOrder32) w.le32(uint32_t(at.gpr[index]));
  w.le32(uint32_t(at.gpr[X86Context::kRbp]));
  w.le32(uint32_t(at.rip));
  w.le32(kUserCode32);
  w.le32(uint32_t(at.rflags));
  w.le32(uint32_t(at.gpr[X86Context::kRsp]));
  w.le32(kUserData);
  w.bytes(ConstByteView(at.fpu, sizeof(at.fpu)));
}

// The extended state a thread's exception CONTEXT carries: every component enabled, laid out as the processor lays it out; `*length` gets the XSTATE's size. False
// for a context without it (an emulated thread's).
bool exception_xstate(const X86Context& at, uint64_t* compaction, uint32_t* length) {
  const XStateLayout& layout = xstate_layout();
  const uint64_t extended = layout.enabled & ~uint64_t{3};
  if (!extended || (at.xstate_present & extended) != extended) return false;
  *compaction = layout.compaction ? kXStateCompacted | extended : 0;
  *length = xstate_bytes(layout, *compaction, extended);
  return true;
}
// That XSTATE: the header (the components in use, and the layout), then the components, `length` bytes in all.
void write_exception_xstate(ByteWriter& w, const X86Context& at, uint64_t compaction, uint32_t length) {
  const XStateLayout& layout = xstate_layout();
  const uint64_t in_use = at.xstate_in_use & layout.enabled & ~uint64_t{3};
  const uint64_t header_at = w.position();
  w.le64(in_use);
  w.le64(compaction);
  w.zeros(length - 16);
  for (uint64_t left = in_use; left; left &= left - 1) {
    const uint32_t feature = uint32_t(__builtin_ctzll(left));
    w.patch_bytes(header_at + xstate_offset(layout, compaction, feature) - kXStateLegacyBytes, xstate_component(at, feature));
  }
}
constexpr uint32_t kXStateRoom = 2688 - kXStateLegacyBytes;      // (the most an XSTATE of AVX and AVX-512 takes: the standard layout)

bool dispatch_exception32(Process& process, const X86Context& at, const ExceptionInfo& info, uint64_t dispatcher, X86Context* entry) {
  // On the stack, from the new stack pointer up: the two arguments (record, context) as a call leaves them without its return address - which is what
  // KiUserExceptionDispatcher of a 32-bit ntdll finds - then the record, then the CONTEXT, its CONTEXT_EX and, 64-byte aligned, the XSTATE with the thread's
  // extended registers.
  constexpr uint64_t kArguments = 8, kContextExBytes32 = 0x20;
  uint64_t compaction = 0;
  uint32_t xstate_length = 0;
  const bool with_xstate = exception_xstate(at, &compaction, &xstate_length);
  if (xstate_length > kXStateRoom) [[unlikely]] return false;
  const uint64_t end = (at.gpr[X86Context::kRsp] & 0xFFFFFFFFull) & ~uint64_t{3};
  const uint64_t room = kArguments + kExceptionRecordBytes32 + kContextBytes32 + kContextExBytes32 + 64 + 16 + xstate_length;
  if (end < room + 4096 || end >= kUserLimit32) [[unlikely]] return false;
  const uint64_t xstate_at = (end - xstate_length) & ~uint64_t{63};
  const uint64_t frame_at = (xstate_at - kContextExBytes32 - kContextBytes32 - kExceptionRecordBytes32 - kArguments) & ~uint64_t{15};
  const uint64_t record_at = frame_at + kArguments, context_at = record_at + kExceptionRecordBytes32, context_ex_at = context_at + kContextBytes32;
  const uint64_t total = (with_xstate ? xstate_at + xstate_length : context_ex_at + kContextExBytes32) - frame_at;
  uint8_t buffer[kArguments + kExceptionRecordBytes32 + kContextBytes32 + kContextExBytes32 + 64 + 16 + kXStateRoom];
  if (total > sizeof(buffer)) [[unlikely]] return false;
  const ByteView frame = ByteView(buffer).first(total);
  ByteWriter w{frame};
  w.le32(uint32_t(record_at));
  w.le32(uint32_t(context_at));
  w.le32(info.code);
  w.le32(info.flags);
  w.le32(0);      // ExceptionRecord
  w.le32(uint32_t(info.address));
  w.le32(info.count);
  for (uint64_t value : info.information) w.le32(uint32_t(value));
  // (a breakpoint's CONTEXT is already at the INT3: dispatch_exception backed it up a byte)
  write_context32(w, at, kContextI386 | kContextControl | kContextInteger | kContextSegments | kContextFloatingPoint | kContextExtendedRegisters |
                                (with_xstate ? kContextXState : 0) | (at.debug_present ? kContextDebugRegisters : 0));
  // CONTEXT_EX: All, Legacy and XState, offsets from the CONTEXT_EX (without an XSTATE: an offset just past it and no length, as Windows leaves it)
  w.le32(uint32_t(-int32_t(kContextBytes32)));
  w.le32(with_xstate ? uint32_t(xstate_at + xstate_length - context_at) : uint32_t(kContextBytes32 + kContextExBytes32));
  w.le32(uint32_t(-int32_t(kContextBytes32)));
  w.le32(kContextBytes32);
  w.le32(with_xstate ? uint32_t(xstate_at - context_ex_at) : uint32_t(kContextExBytes32 + 1));
  w.le32(xstate_length);
  w.zeros(kContextExBytes32 - 24);
  if (with_xstate) {
    w.zeros(xstate_at - context_ex_at - kContextExBytes32);
    write_exception_xstate(w, at, compaction, xstate_length);
  }
  if (!w.ok() || w.position() != total) [[unlikely]] return false;
  if (!process.write_user(frame_at, frame)) [[unlikely]] return false;
  *entry = at;
  entry->gpr[X86Context::kRsp] = frame_at;
  entry->rip = dispatcher;
  entry->rflags = 0x202;
  return true;
}

// What a caller that set CONTEXT_EXCEPTION_REQUEST is told about the thread: that the answer says so (CONTEXT_EXCEPTION_REPORTING), and whether the thread is inside a
// system service. (CONTEXT_EXCEPTION_ACTIVE, a thread stopped while the kernel delivers an exception to it, is never reported: the kernel keeps no such state.)
uint32_t reported_flags(uint32_t flags, const ContextView& view) {
  if (!(flags & kContextExceptionRequest)) return flags;
  flags = (flags & ~(kContextExceptionActive | kContextServiceActive)) | kContextExceptionReporting;
  return view.in_exception ? flags | kContextExceptionActive : view.in_service ? flags | kContextServiceActive : flags;
}

uint32_t store_context32(Process& process, uint64_t address, const X86Context& at, const ContextView& view) {
  uint8_t buffer[kContextBytes32], full[kContextBytes32];
  if (!process.read_user(address, ByteView(buffer))) [[unlikely]] return kStatusAccessViolation;
  const uint32_t flags = ByteReader{ConstByteView(buffer)}.le32();
  if ((flags & kContextI386) != kContextI386) [[unlikely]] return kStatusAccessViolation;
  const uint32_t reported = reported_flags(flags, view);
  for (uint32_t i = 0; i < 4; ++i) buffer[i] = uint8_t(reported >> (8 * i));
  ByteWriter w{ByteView(full)};
  write_context32(w, at, flags);
  if (!w.ok()) [[unlikely]] return kStatusAccessViolation;
  const ByteView out(buffer);
  const ConstByteView in(full);
  auto copy = [&](uint32_t offset, uint32_t bytes) { out.subview(offset, bytes).copy_from(in.subview(offset, bytes)); };
  if (flags & kContextControl) copy(kControlAt, 24);
  if (flags & kContextSegments) copy(kSegmentsAt, 16);
  if (flags & kContextInteger) copy(kIntegerAt, 24);
  if (flags & kContextFloatingPoint) copy(kFloatSaveAt, 112);
  if (flags & kContextExtendedRegisters) copy(kExtendedAt, 512);
  if (flags & kContextDebugRegisters) copy(4, 24);
  if (!process.write_user(address, ConstByteView(buffer))) [[unlikely]] return kStatusAccessViolation;
  return (flags & kContextXState) ? store_xstate(process, address + kContextBytes32, at) : kStatusSuccess;      // (the CONTEXT_EX follows the CONTEXT)
}

uint32_t apply_context32(Process& process, uint64_t address, X86Context* out) {
  uint8_t buffer[kContextBytes32];
  if (!process.read_user(address, ByteView(buffer))) [[unlikely]] return kStatusAccessViolation;
  const ConstByteView in(buffer);
  ByteReader r(in);
  const uint32_t flags = r.le32();
  if ((flags & kContextI386) != kContextI386) [[unlikely]] return kStatusAccessViolation;
  X86Context updated = *out;      // (the registers change only if all of the CONTEXT can be used)
  X86Context* context = &updated;
  if (flags & kContextXState) {
    const uint32_t status = apply_xstate(process, address + kContextBytes32, context);
    if (status != kStatusSuccess && status != kStatusNotSupported) [[unlikely]] return status;      // (no extended state on this machine: nothing of it to set)
  }
  if (flags & kContextControl) {
    ByteReader c(in.subview(kControlAt, 24));
    const uint32_t ebp = c.le32(), eip = c.le32();
    c.skip(4);
    const uint32_t eflags = c.le32(), esp = c.le32();
    if (eip >= kUserLimit32 || esp >= kUserLimit32) [[unlikely]] return kStatusAccessViolation;
    context->gpr[X86Context::kRbp] = ebp;
    context->rip = eip;
    context->gpr[X86Context::kRsp] = esp;
    context->rflags = (uint64_t{eflags} & kFlagsUser) | 0x202;
  }
  if (flags & kContextInteger) {
    ByteReader g(in.subview(kIntegerAt, 24));
    for (uint32_t index : kIntegerOrder32) context->gpr[index] = g.le32();
  }
  if (flags & kContextExtendedRegisters) {      // the whole FXSAVE image
    ByteView(context->fpu).copy_from(in.subview(kExtendedAt, 512));
    const uint32_t safe = mxcsr_of(context->fpu) & kMxcsrUsable;
    for (uint32_t i = 0; i < 4; ++i) context->fpu[24 + i] = uint8_t(safe >> (8 * i));
  } else if (flags & kContextFloatingPoint) {
    read_float_save(in.subview(kFloatSaveAt, 112), ByteView(context->fpu));
  }
  if (flags & kContextDebugRegisters) {
    ByteReader d(in.subview(4, 24));
    for (uint64_t& value : context->dr) value = d.le32();
    context->debug_present = true;
  }
  *out = updated;
  return kStatusSuccess;
}

}  // namespace

ByteView xstate_component(X86Context& context, uint32_t feature) {
  switch (feature) {
    case 2: return ByteView(context.ymm_high);
    case 5: return ByteView(context.opmask);
    case 6: return ByteView(context.zmm_high);
    case 7: return ByteView(context.zmm_upper);
    default: return ByteView();
  }
}
ConstByteView xstate_component(const X86Context& context, uint32_t feature) {
  switch (feature) {
    case 2: return ConstByteView(context.ymm_high);
    case 5: return ConstByteView(context.opmask);
    case 6: return ConstByteView(context.zmm_high);
    case 7: return ConstByteView(context.zmm_upper);
    default: return ConstByteView();
  }
}

const XStateLayout& xstate_layout() {
  // (probed once: CPUID leaves the virtual machine on every use. Two threads that probe at once write the same values.)
  if (!__atomic_load_n(&g_xstate_probed, __ATOMIC_ACQUIRE)) {
    probe_xstate(&g_xstate_layout);
    __atomic_store_n(&g_xstate_probed, true, __ATOMIC_RELEASE);
  }
  return g_xstate_layout;
}

uint32_t xstate_offset(const XStateLayout& layout, uint64_t compaction_mask, uint32_t feature) {
  if (feature >= 64) [[unlikely]] return 0;
  if (!(compaction_mask & kXStateCompacted) || feature < 2) return layout.offset[feature];
  uint32_t offset = kXStateLegacyBytes + kXStateHeaderBytes;
  for (uint64_t left = compaction_mask & ~kXStateCompacted & ~uint64_t{3} & ((uint64_t{1} << feature) - 1); left; left &= left - 1) {
    const uint32_t i = uint32_t(__builtin_ctzll(left));
    if (layout.aligned >> i & 1) offset = (offset + 63) & ~63u;
    offset += layout.size[i];
  }
  if (layout.aligned >> feature & 1) offset = (offset + 63) & ~63u;
  return offset;
}

uint32_t xstate_bytes(const XStateLayout& layout, uint64_t compaction_mask, uint64_t mask) {
  mask &= ~uint64_t{3} & ~kXStateCompacted;
  if (!mask) return kXStateHeaderBytes;
  const uint32_t last = 63 - uint32_t(__builtin_clzll(mask));
  return xstate_offset(layout, compaction_mask, last) + layout.size[last] - kXStateLegacyBytes;
}

void write_xstate_configuration(const XStateLayout& layout, ByteView out) {
  out.fill(0);
  if (!(layout.enabled & 4) || out.size() < kXStateConfigurationBytes) return;      // (no AVX: no extended state at all, as Windows says it)
  const uint32_t size = layout.compaction ? layout.compacted_bytes : layout.standard_bytes;
  ByteWriter w{out};
  w.le64(layout.enabled);      // EnabledFeatures
  w.le64(layout.enabled);      // EnabledVolatileFeatures
  w.le32(size);                // Size
  w.le32(uint32_t(layout.optimized) | uint32_t(layout.compaction) << 1);      // ControlFlags: OptimizedSave, CompactionEnabled
  for (uint32_t i = 0; i < 64; ++i) {      // Features: offset (in the standard layout) and size
    const bool on = layout.enabled >> i & 1;
    w.le32(on ? layout.offset[i] : 0);
    w.le32(on ? layout.size[i] : 0);
  }
  w.le64(0);                   // EnabledSupervisorFeatures
  w.le64(layout.aligned);      // AlignedFeatures
  w.le32(size);                // AllFeatureSize
  for (uint32_t i = 0; i < 64; ++i) w.le32(layout.enabled >> i & 1 ? layout.size[i] : 0);      // AllFeatures
  w.le32(0);                   // (padding)
  w.le64(0);                   // EnabledUserVisibleSupervisorFeatures
  w.le64(0);                   // ExtendedFeatureDisableFeatures
  w.le32(size);                // AllNonLargeFeatureSize
  w.le32(0);                   // Spare
}

// What a general-protection fault with no error code at `code` is (Wine's is_privileged_instr): STATUS_PRIVILEGED_INSTRUCTION for an instruction only the kernel may
// run (I/O, HLT, CLI/STI, moves to and from control and debug registers, ...), STATUS_ILLEGAL_INSTRUCTION for one of 15 prefixes or more (longer than an instruction
// may be), 0 for anything else (an access violation).
uint32_t privileged_instruction(ConstByteView code, bool code32) {
  uint32_t prefixes = 0;
  for (size_t i = 0; i < code.size(); ++i) {
    const uint8_t op = code[i];
    const bool rex = !code32 && (op & 0xF0) == 0x40;      // (INC and DEC in 32-bit code)
    switch (op) {
      case 0x26: case 0x2E: case 0x36: case 0x3E: case 0x64: case 0x65: case 0x66: case 0x67: case 0xF0: case 0xF2: case 0xF3:      // segment, size, LOCK, REP
        if (++prefixes >= 15) return 0xC000001Du;
        continue;
      case 0x0F: {      // two-byte opcodes: CLTS, INVD, WBINVD, MOV to and from CRn and DRn
        if (i + 1 >= code.size()) return 0;
        const uint8_t second = code[i + 1];
        return second == 0x06 || second == 0x08 || second == 0x09 || (second >= 0x20 && second <= 0x23) ? 0xC0000096u : 0;
      }
      case 0x6C: case 0x6D: case 0x6E: case 0x6F: case 0xCD: case 0xE4: case 0xE5: case 0xE6: case 0xE7: case 0xEC: case 0xED: case 0xEE: case 0xEF:
      case 0xF4: case 0xFA: case 0xFB:
        return 0xC0000096u;      // INS, OUTS, INT n, IN, OUT, HLT, CLI, STI
      default:
        if (rex) {
          if (++prefixes >= 15) return 0xC000001Du;
          continue;
        }
        return 0;
    }
  }
  return 0;
}

bool fault_to_exception(uint64_t vector, uint64_t error, uint64_t cr2, X86Context* at, ExceptionInfo* out, ConstByteView code, bool code32) {
  *out = ExceptionInfo();
  out->address = at->rip;
  switch (vector & 0xFF) {
    case 0: out->code = 0xC0000094u; return true;      // STATUS_INTEGER_DIVIDE_BY_ZERO
    case 1: out->code = 0x80000004u; at->rflags &= ~uint64_t{0x100}; return true;      // STATUS_SINGLE_STEP (the trap flag is clear in what the debugger sees)
    case 3:
      out->code = 0x80000003u;      // STATUS_BREAKPOINT: reported at the INT3, the context is after it (as on Windows)
      out->address = at->rip - 1;
      out->count = 1;
      return true;
    case 4: out->code = 0xC0000095u; return true;      // STATUS_INTEGER_OVERFLOW
    case 5: out->code = 0xC000008Cu; return true;      // STATUS_ARRAY_BOUNDS_EXCEEDED
    case 6: case 7: out->code = 0xC000001Du; return true;      // STATUS_ILLEGAL_INSTRUCTION
    case 13:
      if ((error & 7) == 2) {      // an INT n whose gate the program may not use (the error code is the vector's IDT entry): a few of them are Windows' own
        switch (error >> 3) {
          case 0x29:      // __fastfail: the code in RCX; nothing may handle it
            out->code = 0xC0000409u;      // STATUS_STACK_BUFFER_OVERRUN
            out->flags = 1;               // EXCEPTION_NONCONTINUABLE
            out->count = 1;
            out->information[0] = code32 ? at->gpr[X86Context::kRcx] & 0xFFFFFFFFu : at->gpr[X86Context::kRcx];
            return true;
          case 0x2C:      // an assertion (int 2c), at the INT
            out->code = 0xC0000420u;      // STATUS_ASSERTION_FAILURE
            return true;
          case 0x2D:      // a debug service (its number in EAX): a breakpoint after the INT 2D and the byte after it, as Windows reports it (ntdll's dispatcher shows the
                          // handlers the context a byte before, as for an INT3)
            out->code = 0x80000003u;      // STATUS_BREAKPOINT
            at->rip += 3;
            out->address = at->rip;
            out->count = 1;
            out->information[0] = code32 ? at->gpr[X86Context::kRax] & 0xFFFFFFFFu : at->gpr[X86Context::kRax];
            return true;
          default: break;
        }
      } else if (error == 0) {
        if (const uint32_t status = privileged_instruction(code, code32)) {
          out->code = status;
          return true;
        }
      }
      out->code = kStatusAccessViolation;      // anything else that is not allowed (a selector, a non-canonical address, IRET to nowhere, ...): a read of address -1
      out->count = 2;
      out->information[0] = 0;
      out->information[1] = code32 ? 0xFFFFFFFFull : ~uint64_t{0};
      return true;
    case 14:
      out->code = kStatusAccessViolation;
      out->count = 2;
      out->information[0] = (error & 0x10) ? 8 : (error & 0x2) ? 1 : 0;      // execute, write, read
      out->information[1] = cr2;
      return true;
    case 16: out->code = 0xC0000090u; return true;      // STATUS_FLOAT_INVALID_OPERATION
    case 17: out->code = 0x80000002u; return true;      // STATUS_DATATYPE_MISALIGNMENT
    case 19: {
      const uint32_t mxcsr = mxcsr_of(at->fpu);
      if (mxcsr & 4) out->code = 0xC000008Eu;             // divide by zero
      else if (mxcsr & 1) out->code = 0xC0000090u;        // invalid operation
      else if (mxcsr & 8) out->code = 0xC0000091u;        // overflow
      else if (mxcsr & 0x10) out->code = 0xC0000093u;     // underflow
      else if (mxcsr & 2) out->code = 0xC000008Du;        // denormal operand
      else out->code = 0xC000008Fu;                       // inexact
      out->count = 2;      // as Windows reports it: 0, and the MXCSR
      out->information[0] = 0;
      out->information[1] = mxcsr;
      return true;
    }
    default: return false;
  }
}

// An x64 CONTEXT (kContextBytes) of `at` with the ContextFlags `flags` (the registers are all written whatever the flags say).
void write_context64(ByteWriter& w, const X86Context& at, uint32_t flags) {
  w.zeros(0x30);      // P1Home..P6Home
  w.le32(flags);
  w.le32(mxcsr_of(at.fpu));
  w.le16(kUserCode64); w.le16(kUserData); w.le16(kUserData); w.le16(kUserTeb); w.le16(kUserData); w.le16(kUserData);      // cs, ds, es, fs, gs, ss
  w.le32(uint32_t(at.rflags));
  for (uint64_t value : at.dr) w.le64(value);      // Dr0..Dr3, Dr6, Dr7
  for (uint64_t value : at.gpr) w.le64(value);
  w.le64(at.rip);
  w.bytes(ConstByteView(at.fpu, sizeof(at.fpu)));
  w.zeros(26 * 16 + 6 * 8);      // VectorRegister, VectorControl, DebugControl, LastBranch/LastException
}

bool dispatch_exception(Process& process, const X86Context& at_fault, const ExceptionInfo& info, uint64_t dispatcher, X86Context* entry) {
  if (dispatcher == 0 || info.count > 15) [[unlikely]] return false;
  // A breakpoint's CONTEXT is a byte back from where the thread would go on - at an INT3 - as Windows' KiDispatchException leaves it for the program (an INT 2D
  // goes on 3 bytes after it: its CONTEXT is 2 after it). A handler that goes on steps over it.
  X86Context at = at_fault;
  if (info.code == 0x80000003u) at.rip -= 1;
  if (process.arch() == UserArch::X86_32) return dispatch_exception32(process, at, info, dispatcher, entry);
  // What KiUserExceptionDispatcher finds at its stack pointer, as on Windows (and its unwind information says): the CONTEXT, 64-byte aligned; its CONTEXT_EX at 0x4D0;
  // the EXCEPTION_RECORD at 0x4F0; the machine frame the processor would have pushed at 0x590 (UWOP_PUSH_MACHFRAME: how the unwinder gets from the handlers' frames
  // back to the code that faulted); and at 0x5C0 the XSTATE with the thread's extended registers (all the components enabled, compacted where the processor compacts).
  constexpr uint64_t kContextExAt = 0x4D0, kRecordAt = 0x4F0, kFrameAt = 0x590, kXStateAt = 0x5C0;
  uint64_t compaction = 0;
  uint32_t xstate_length = 0;
  const bool with_xstate = exception_xstate(at, &compaction, &xstate_length);      // (an emulated thread's context has none)
  if (xstate_length > kXStateRoom) [[unlikely]] return false;
  const uint64_t total = kXStateAt + xstate_length;
  const uint64_t top = at.gpr[X86Context::kRsp];
  if (top < total + 4096 + 64 || top >= kUserLimit) [[unlikely]] return false;
  const uint64_t context_at = (top - total) & ~uint64_t{63};
  uint8_t buffer[kXStateAt + kXStateRoom];
  const ByteView frame = ByteView(buffer).first(total);
  ByteWriter w{frame};
  write_context64(w, at, kContextAmd64 | kContextControl | kContextInteger | kContextSegments | kContextFloatingPoint | (with_xstate ? kContextXState : 0) |
                             (at.debug_present ? kContextDebugRegisters : 0));
  // CONTEXT_EX: the chunks All, Legacy and XState, offsets from the CONTEXT_EX (without an XSTATE: an offset just past it and no length, as Windows leaves it)
  w.le32(uint32_t(-int32_t(kContextBytes)));
  w.le32(with_xstate ? uint32_t(kXStateAt + xstate_length) : uint32_t(kContextBytes + 0x18));
  w.le32(uint32_t(-int32_t(kContextBytes)));
  w.le32(kContextBytes);
  w.le32(with_xstate ? uint32_t(kXStateAt - kContextExAt) : uint32_t(kContextExBytes + 1));
  w.le32(xstate_length);
  w.zeros(kRecordAt - kContextExAt - 24);
  // EXCEPTION_RECORD
  w.le32(info.code);
  w.le32(info.flags);
  w.le64(0);      // ExceptionRecord
  w.le64(info.address);
  w.le32(info.count);
  w.le32(0);
  for (uint64_t value : info.information) w.le64(value);
  w.zeros(kFrameAt - kRecordAt - kExceptionRecordBytes);
  // the machine frame: rip, cs, rflags, rsp, ss
  w.le64(at.rip);
  w.le64(kUserCode64);
  w.le64(at.rflags);
  w.le64(at.gpr[X86Context::kRsp]);
  w.le64(kUserData);
  w.zeros(kXStateAt - kFrameAt - 40);
  // XSTATE: the header (which components are in use, and the layout), then the components
  if (with_xstate) write_exception_xstate(w, at, compaction, xstate_length);
  if (!w.ok() || w.position() != total) [[unlikely]] return false;
  if (!process.write_user(context_at, frame)) [[unlikely]] return false;
  *entry = at;
  entry->gpr[X86Context::kRcx] = context_at + kRecordAt;
  entry->gpr[X86Context::kRdx] = context_at;
  entry->gpr[X86Context::kRsp] = context_at;
  entry->rip = dispatcher;
  entry->rflags = 0x202;
  return true;
}

namespace {
constexpr uint32_t kApcSpecial = 1, kApcCallbackDataContext = 0x10000;
constexpr uint32_t kContinueResume = 1, kContinueTestAlert = 1, kContinueDeliverApc = 2;      // KCONTINUE_RESUME, KCONTINUE_FLAG_TEST_ALERT, KCONTINUE_FLAG_DELIVER_APC

bool dispatch_user_apc32(Process& process, const X86Context& at, const UserApc& apc, uint64_t dispatcher, X86Context* entry) {
  constexpr uint64_t kContextAt = 0x14, kContextExAt = 0x2E0, kDataAt = 0x2F8, kTotal = 0x308;
  static_assert(kContextAt + kContextBytes32 == kContextExAt && kContextExAt + 0x18 == kDataAt && kDataAt + 16 == kTotal, "the 32-bit APC frame");
  const uint64_t top = (at.gpr[X86Context::kRsp] & 0xFFFFFFFFull) & ~uint64_t{3};
  if (top < kTotal + 4096 || top >= kUserLimit32) [[unlikely]] return false;
  const uint64_t frame_at = (top - kTotal) & ~uint64_t{15};
  const bool special = (apc.flags & kApcSpecial) != 0;
  uint8_t buffer[kTotal];
  ByteWriter w{ByteView(buffer)};
  w.le32(uint32_t(apc.routine));
  w.le32(uint32_t(apc.a1));
  w.le32(uint32_t((apc.flags & kApcCallbackDataContext) ? frame_at + kDataAt : apc.a2));
  w.le32(uint32_t(apc.a3));
  w.le32(special ? 0 : 1);      // NtContinue's TestAlert: after a special APC only the special ones left are delivered, after a normal one any that waits
  write_context32(w, at, kContextI386 | kContextControl | kContextInteger | kContextSegments | kContextFloatingPoint | kContextExtendedRegisters);
  // CONTEXT_EX: All (the CONTEXT and the CONTEXT_EX), Legacy (the CONTEXT), XState (none: an offset just past the CONTEXT_EX and no length)
  w.le32(uint32_t(-int32_t(kContextBytes32)));
  w.le32(kContextBytes32 + 0x18);
  w.le32(uint32_t(-int32_t(kContextBytes32)));
  w.le32(kContextBytes32);
  w.le32(0x18);
  w.le32(0);
  // APC_CALLBACK_DATA: Parameter, ContextRecord, Reserved0, Reserved1
  w.le32(uint32_t(apc.a2));
  w.le32(uint32_t(frame_at + kContextAt));
  w.le32(0);
  w.le32(0);
  if (!w.ok() || w.position() != kTotal) [[unlikely]] return false;
  if (!process.write_user(frame_at, ConstByteView(buffer))) [[unlikely]] return false;
  *entry = at;
  entry->gpr[X86Context::kRsp] = frame_at;
  entry->rip = dispatcher;
  entry->rflags = 0x202;
  return true;
}
}  // namespace

bool dispatch_user_apc(Process& process, const X86Context& at, const UserApc& apc, uint64_t dispatcher, X86Context* entry) {
  if (dispatcher == 0) [[unlikely]] return false;
  if (process.arch() == UserArch::X86_32) return dispatch_user_apc32(process, at, apc, dispatcher, entry);
  constexpr uint64_t kContextExAt = 0x4D0, kContinueAt = 0x4F0, kDataAt = 0x510, kFrameAt = 0x530, kTotal = 0x560;
  static_assert(kContextExAt == kContextBytes, "the CONTEXT_EX follows the CONTEXT");
  const uint64_t top = at.gpr[X86Context::kRsp];
  if (top < kTotal + 4096 + 64 || top >= kUserLimit) [[unlikely]] return false;
  const uint64_t frame_at = (top - kTotal) & ~uint64_t{63};
  const bool special = (apc.flags & kApcSpecial) != 0;
  alignas(8) uint8_t buffer[kTotal];
  ByteWriter w{ByteView(buffer)};
  write_context64(w, at, kContextAmd64 | kContextControl | kContextInteger | kContextSegments | kContextFloatingPoint);
  // P1Home..P4Home: the three arguments and the routine
  const uint64_t home[4] = {apc.a1, (apc.flags & kApcCallbackDataContext) ? frame_at + kDataAt : apc.a2, apc.a3, apc.routine};
  for (uint32_t i = 0; i < 4; ++i) {
    uint8_t value[8];
    for (uint32_t b = 0; b < 8; ++b) value[b] = uint8_t(home[i] >> (8 * b));
    w.patch_bytes(8 * i, ConstByteView(value));
  }
  // CONTEXT_EX: All, Legacy, XState (none), then its padding
  w.le32(uint32_t(-int32_t(kContextBytes)));
  w.le32(kContextBytes + 0x20);
  w.le32(uint32_t(-int32_t(kContextBytes)));
  w.le32(kContextBytes);
  w.le32(0x20);
  w.le32(0);
  w.zeros(kContinueAt - kContextExAt - 24);
  // KCONTINUE_ARGUMENT: ContinueType, ContinueFlags, Reserved[2]; then 8 bytes of alignment
  w.le32(kContinueResume);
  w.le32(special ? kContinueDeliverApc : kContinueTestAlert | kContinueDeliverApc);
  w.zeros(kDataAt - kContinueAt - 8);
  // APC_CALLBACK_DATA: Parameter, ContextRecord, Reserved0, Reserved1
  w.le64(apc.a2);
  w.le64(frame_at);
  w.le64(0);
  w.le64(0);
  // the machine frame of the code the APC interrupted (UWOP_PUSH_MACHFRAME in KiUserApcDispatcher's unwind information): rip, cs, rflags, rsp, ss
  w.le64(at.rip);
  w.le64(kUserCode64);
  w.le64(at.rflags);
  w.le64(at.gpr[X86Context::kRsp]);
  w.le64(kUserData);
  w.zeros(kTotal - kFrameAt - 40);
  if (!w.ok() || w.position() != kTotal) [[unlikely]] return false;
  if (!process.write_user(frame_at, ConstByteView(buffer))) [[unlikely]] return false;
  *entry = at;
  entry->gpr[X86Context::kRsp] = frame_at;
  entry->rip = dispatcher;
  entry->rflags = 0x202;
  return true;
}

bool store_context(Process& process, uint64_t address, const X86Context& at) {
  const bool narrow = process.arch() == UserArch::X86_32;
  return store_context(process, address, at, ContextView{narrow, narrow, false});
}

bool store_context(Process& process, uint64_t address, const X86Context& at, const ContextView& view) {
  return store_context_status(process, address, at, view) == kStatusSuccess;
}

uint32_t store_context_status(Process& process, uint64_t address, const X86Context& at, const ContextView& view) {
  if (view.layout32) return store_context32(process, address, at, view);
  uint8_t buffer[kContextBytes];
  if (!process.read_user(address, ByteView(buffer))) [[unlikely]] return kStatusAccessViolation;
  uint32_t flags = uint32_t(buffer[0x30]) | uint32_t(buffer[0x31]) << 8 | uint32_t(buffer[0x32]) << 16 | uint32_t(buffer[0x33]) << 24;
  if ((flags & kContextAmd64) != kContextAmd64) [[unlikely]] return kStatusAccessViolation;
  auto put = [&](uint32_t offset, uint64_t value, uint32_t bytes) { for (uint32_t i = 0; i < bytes; ++i) buffer[offset + i] = uint8_t(value >> (8 * i)); };
  put(0x30, reported_flags(flags, view), 4);
  // The selectors the thread runs with: those of 64-bit code, or for a thread of a 32-bit program the ones its WOW64_CONTEXT shows (it is in 32-bit code whenever it
  // is in user mode: its system calls go straight to the kernel, there is no 64-bit half in user mode).
  const uint16_t code = view.thread32 ? kUserCode32 : kUserCode64;
  if (flags & kContextControl) {
    put(0x38, code, 2);         // cs
    put(0x42, kUserData, 2);    // ss
    put(0x44, at.rflags, 4);
    put(0x98, at.gpr[X86Context::kRsp], 8);
    put(0xF8, at.rip, 8);
  }
  if (flags & kContextSegments) { put(0x3A, kUserData, 2); put(0x3C, kUserData, 2); put(0x3E, kUserTeb, 2); put(0x40, kUserData, 2); }      // ds, es, fs, gs
  if (flags & kContextInteger) {
    for (uint32_t i = 0; i < 16; ++i) if (i != X86Context::kRsp) put(0x78 + 8 * i, at.gpr[i], 8);
  }
  if (flags & kContextFloatingPoint) {
    for (uint32_t i = 0; i < 512; ++i) buffer[0x100 + i] = at.fpu[i];
    put(0x34, mxcsr_of(at.fpu), 4);
  }
  if (flags & kContextDebugRegisters) {
    for (uint32_t i = 0; i < 6; ++i) put(0x48 + 8 * i, at.dr[i], 8);      // Dr0..Dr3, Dr6, Dr7
  }
  if (!process.write_user(address, ConstByteView(buffer))) [[unlikely]] return kStatusAccessViolation;
  return (flags & kContextXState) ? store_xstate(process, address + kContextBytes, at) : kStatusSuccess;      // (the CONTEXT_EX follows the CONTEXT)
}

bool apply_context(Process& process, uint64_t address, X86Context* context) {
  const bool narrow = process.arch() == UserArch::X86_32;
  return apply_context(process, address, context, ContextView{narrow, narrow, false});
}

bool apply_context(Process& process, uint64_t address, X86Context* context, const ContextView& view) {
  return apply_context_status(process, address, context, view) == kStatusSuccess;
}

uint32_t apply_context_status(Process& process, uint64_t address, X86Context* out, const ContextView& view) {
  if (view.layout32) return apply_context32(process, address, out);
  uint8_t buffer[kContextBytes];
  if (!process.read_user(address, ByteView(buffer))) [[unlikely]] return kStatusAccessViolation;
  ByteReader r{ConstByteView(buffer)};
  r.take(0x30);
  const uint32_t flags = r.le32();
  const uint32_t mxcsr = r.le32();
  r.take(12);      // segments
  const uint32_t eflags = r.le32();
  uint64_t dr[6];
  for (uint64_t& value : dr) value = r.le64();      // Dr0..Dr3, Dr6, Dr7
  uint64_t gpr[16], rip;
  for (uint64_t& value : gpr) value = r.le64();
  rip = r.le64();
  ConstByteView fpu = r.take(512);
  if (!r.ok() || (flags & kContextAmd64) != kContextAmd64) [[unlikely]] return kStatusAccessViolation;
  X86Context updated = *out;      // (the registers change only if all of the CONTEXT can be used)
  X86Context* context = &updated;
  if (flags & kContextXState) {
    const uint32_t status = apply_xstate(process, address + kContextBytes, context);
    if (status != kStatusSuccess && status != kStatusNotSupported) [[unlikely]] return status;      // (no extended state on this machine: nothing of it to set)
  }
  if (flags & kContextControl) {
    const uint64_t limit = view.thread32 ? kUserLimit32 : kUserLimit;      // (32-bit code cannot be at or use a stack above 2 GiB)
    if (rip >= limit || gpr[X86Context::kRsp] >= limit) [[unlikely]] return kStatusAccessViolation;
    context->rip = rip;
    context->gpr[X86Context::kRsp] = gpr[X86Context::kRsp];
    context->rflags = (uint64_t{eflags} & kFlagsUser) | 0x202;
  }
  if (flags & kContextInteger) {
    for (uint32_t i = 0; i < 16; ++i) if (i != X86Context::kRsp) context->gpr[i] = gpr[i];
  }
  if (flags & kContextFloatingPoint) {
    for (uint32_t i = 0; i < 512; ++i) context->fpu[i] = fpu[i];
    const uint32_t safe = (mxcsr == 0 ? mxcsr_of(context->fpu) : mxcsr) & kMxcsrUsable;
    for (uint32_t i = 0; i < 4; ++i) context->fpu[24 + i] = uint8_t(safe >> (8 * i));
  }
  if (flags & kContextDebugRegisters) {
    for (uint32_t i = 0; i < 6; ++i) context->dr[i] = dr[i];
    context->debug_present = true;
  }
  *out = updated;
  return kStatusSuccess;
}

namespace {
// The thread enters KiUserExceptionDispatcher with `info` raised at `at` (dispatch_exception's frame on its stack); `*entry_at` gets the CONTEXT it goes on from.
uint32_t enter_exception_dispatcher(Process& process, const X86Context& at, const ExceptionInfo& info, uint64_t* entry_at);
}  // namespace

uint32_t raise_exception_first_chance(Process& process, uint64_t record_at, uint64_t context_at, const X86Context& current, uint64_t* entry_at) {
  const bool narrow = process.arch() == UserArch::X86_32;
  X86Context at = current;      // (the parts of the registers the CONTEXT's flags leave out are the thread's own)
  if (const uint32_t status = apply_context_status(process, context_at, &at, ContextView{narrow, narrow, false})) [[unlikely]] return status;
  // The EXCEPTION_RECORD: ExceptionCode, ExceptionFlags, ExceptionRecord, ExceptionAddress, NumberParameters, ExceptionInformation[15] (pointers and the
  // information words are 4 bytes in a 32-bit program, 8 with the padding after NumberParameters in a 64-bit one)
  uint8_t raw[kExceptionRecordBytes];
  const uint32_t record_bytes = narrow ? kExceptionRecordBytes32 : kExceptionRecordBytes;
  if (!process.read_user(record_at, ByteView(raw).first(record_bytes))) [[unlikely]] return kStatusAccessViolation;
  ByteReader r{ConstByteView(raw).first(record_bytes)};
  ExceptionInfo info;
  info.code = r.le32();
  info.flags = r.le32();
  if (narrow) {
    r.le32();      // ExceptionRecord (not carried: the record a handler sees is this one)
    info.address = r.le32();
    info.count = r.le32();
    for (uint64_t& value : info.information) value = r.le32();
  } else {
    r.le64();
    info.address = r.le64();
    info.count = r.le32();
    r.le32();
    for (uint64_t& value : info.information) value = r.le64();
  }
  if (!r.ok()) [[unlikely]] return kStatusAccessViolation;
  if (info.count > 15) [[unlikely]] return kStatusInvalidParameter;      // (more than EXCEPTION_MAXIMUM_PARAMETERS)
  return enter_exception_dispatcher(process, at, info, entry_at);
}

uint32_t raise_service_exception(Process& process, const X86Context& current, const ExceptionInfo& info, uint32_t result, uint64_t* entry_at) {
  X86Context at = current;
  at.gpr[X86Context::kRax] = result;      // (what the service returns if the exception is continued: the CONTEXT goes on at its return address)
  ExceptionInfo raised = info;
  raised.address = at.rip;
  return enter_exception_dispatcher(process, at, raised, entry_at);
}

namespace {
// The registers `entry` as a CONTEXT below its own stack pointer (16 bytes clear of it), which the end of the service loads as NtContinue's would: the thread enters
// one of ntdll's dispatchers with them. `floating_point`: the CONTEXT carries the x87 and SSE state too (else the thread keeps the one it has). False if the stack
// cannot take it.
bool write_entry_context(Process& process, const X86Context& entry, bool floating_point, uint64_t* address) {
  const bool narrow = process.arch() == UserArch::X86_32;
  const uint32_t bytes = narrow ? kContextBytes32 : kContextBytes;
  const uint64_t below = entry.gpr[X86Context::kRsp];
  if (below < bytes + 64) [[unlikely]] return false;
  const uint64_t at = (below - bytes - 16) & ~uint64_t{15};
  uint8_t buffer[kContextBytes];
  ByteWriter w{ByteView(buffer).first(bytes)};
  if (narrow) {
    write_context32(w, entry, kContextI386 | kContextControl | kContextInteger | kContextSegments | (floating_point ? kContextFloatingPoint | kContextExtendedRegisters : 0));
  } else {
    write_context64(w, entry, kContextAmd64 | kContextControl | kContextInteger | kContextSegments | (floating_point ? kContextFloatingPoint : 0));
  }
  if (!w.ok() || w.position() != bytes) [[unlikely]] return false;
  if (!process.write_user(at, ConstByteView(buffer).first(bytes))) [[unlikely]] return false;
  *address = at;
  return true;
}

uint32_t enter_exception_dispatcher(Process& process, const X86Context& at, const ExceptionInfo& info, uint64_t* entry_at) {
  X86Context entry;
  if (!dispatch_exception(process, at, info, process.exception_dispatcher(), &entry)) [[unlikely]] return kStatusAccessViolation;      // (no stack left for it)
  // The registers the thread enters KiUserExceptionDispatcher with, as a CONTEXT below the frame, which the end of this call loads (as NtContinue's).
  return write_entry_context(process, entry, true, entry_at) ? kStatusSuccess : kStatusAccessViolation;
}
}  // namespace

bool enter_user_callback(Process& process, const X86Context& at, uint32_t api, ConstByteView input, uint64_t* entry_at) {
  const uint64_t dispatcher = process.callback_dispatcher();
  if (dispatcher == 0 || input.size() > kMaxUserCallbackInput) [[unlikely]] return false;
  const uint64_t length = input.size();
  X86Context entry = at;
  if (process.arch() == UserArch::X86_32) {
    // [return address][ApiNumber][InputBuffer][Length][0][0][the stack pointer of the service] then the input, which ends at most 15 bytes below that stack
    // pointer; the frame is placed so that the stack pointer is 12 bytes past a 16-byte boundary, as at the start of a function called with an aligned stack.
    constexpr uint64_t kHeader = 28;
    const uint64_t top = at.gpr[X86Context::kRsp] & 0xFFFFFFFFull;
    if (top >= kUserLimit32 || top < length + kHeader + 8 + 4096) [[unlikely]] return false;
    const uint64_t input_at = ((top - length - 8) & ~uint64_t{15}) + 8;
    const uint64_t frame_at = input_at - kHeader;
    uint8_t header[kHeader];
    ByteWriter w{ByteView(header)};
    w.le32(uint32_t(at.rip));      // (where the service was called from, in win32u.dll, as WoW64 leaves it)
    w.le32(api);
    w.le32(uint32_t(input_at));
    w.le32(uint32_t(length));
    w.le32(0);
    w.le32(0);
    w.le32(uint32_t(top));
    if (!w.ok() || w.position() != kHeader) [[unlikely]] return false;
    if (length != 0 && !process.write_user(input_at, input)) [[unlikely]] return false;
    if (!process.write_user(frame_at, ConstByteView(header))) [[unlikely]] return false;
    entry.gpr[X86Context::kRsp] = frame_at;
  } else {
    // KiUserCallbackDispatcher's frame, as on Windows: home space for four arguments, InputBuffer at 0x20, Length at 0x28, ApiNumber at 0x2C, then the machine frame
    // of the service's caller (UWOP_PUSH_MACHFRAME in its unwind information: rip, cs, rflags, rsp, ss) at 0x30, and the input right after it at 0x58. The frame is
    // 16-byte aligned and the input ends at most 16 bytes below the service's stack pointer.
    constexpr uint64_t kFrame = 0x58, kMachineFrameAt = 0x30;
    const uint64_t top = at.gpr[X86Context::kRsp];
    if (top >= kUserLimit || top < length + kFrame + 16 + 4096) [[unlikely]] return false;
    const uint64_t frame_at = (top - length - kFrame) & ~uint64_t{15};
    const uint64_t input_at = frame_at + kFrame;
    uint8_t frame[kFrame];
    ByteWriter w{ByteView(frame)};
    w.zeros(0x20);
    w.le64(input_at);
    w.le32(uint32_t(length));
    w.le32(api);
    static_assert(0x20 + 8 + 4 + 4 == kMachineFrameAt, "the machine frame follows ApiNumber");
    w.le64(at.rip);
    w.le64(kUserCode64);
    w.le64(at.rflags);
    w.le64(top);
    w.le64(kUserData);
    w.zeros(kFrame - kMachineFrameAt - 40);
    if (!w.ok() || w.position() != kFrame) [[unlikely]] return false;
    if (length != 0 && !process.write_user(input_at, input)) [[unlikely]] return false;
    if (!process.write_user(frame_at, ConstByteView(frame))) [[unlikely]] return false;
    entry.gpr[X86Context::kRsp] = frame_at;
    entry.gpr[X86Context::kRcx] = input_at;      // (Windows enters with the arguments in their registers as well)
    entry.gpr[X86Context::kRdx] = length;
    entry.gpr[X86Context::kR8] = api;
  }
  // The nonvolatile registers start at zero, as on Windows, and RBP keeps its value; the instruction pointer is the dispatcher's, the flags only IF. The x87 and SSE
  // state (MXCSR) stays what the service's caller had.
  entry.gpr[X86Context::kRax] = 0;
  entry.gpr[X86Context::kRbx] = 0;
  entry.gpr[X86Context::kRsi] = 0;
  entry.gpr[X86Context::kRdi] = 0;
  for (uint32_t r = X86Context::kR12; r <= X86Context::kR15; ++r) entry.gpr[r] = 0;
  entry.rip = dispatcher;
  entry.rflags = 0x202;
  return write_entry_context(process, entry, false, entry_at);
}

bool write_wow64_cpu_area(Process& process, uint64_t address, const X86Context& context) {
  static_assert(4 + kContextBytes32 + 8 == kWow64CpuAreaBytes, "WOW64_CPURESERVED, the i386 CONTEXT (4-aligned), the pointer to the extended context (8-aligned: 0x2D0)");
  uint8_t area[kWow64CpuAreaBytes];
  ByteWriter w{ByteView(area)};
  w.le16(0);           // Flags
  w.le16(0x014C);      // Machine: IMAGE_FILE_MACHINE_I386
  write_context32(w, context, kContextI386 | kContextControl | kContextInteger | kContextSegments | kContextFloatingPoint | 0x10 | kContextExtendedRegisters);      // (0x10: debug registers)
  w.zeros(8);      // ContextEx: no extended (AVX) state is kept
  if (!w.ok() || w.position() != sizeof(area)) [[unlikely]] return false;
  return process.write_user(address, ConstByteView(area));
}

}  // namespace process
