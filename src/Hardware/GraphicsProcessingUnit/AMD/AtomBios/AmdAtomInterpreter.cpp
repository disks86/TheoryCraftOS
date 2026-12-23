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

#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomInterpreter.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomOpcodes.hpp"

namespace hardware::amd_atom {

namespace {
using namespace bytecode;
// WS special indices (8.5.3).
enum : uint32_t { kWsQuotient = 0x40, kWsRemainder, kWsDataBlock, kWsShift, kWsOrMask, kWsAndMask, kWsFbBase, kWsIoAttr, kWsRegBlock };
// IIO ops (8.6).
enum : uint8_t { kIioNop = 0, kIioStart, kIioRead, kIioWrite, kIioClear, kIioSet, kIioMoveIndex, kIioMoveAttr, kIioMoveData, kIioEnd };
constexpr uint32_t kMaxWsWords = 255;

constexpr uint32_t shl32(uint32_t v, uint32_t s) { return s >= 32 ? 0 : v << s; }
constexpr uint32_t shr32(uint32_t v, uint32_t s) { return s >= 32 ? 0 : v >> s; }
// A mask of `width` low bits, width 1 to 32 (IIO; width 0 gives no bits).
constexpr uint32_t low_bits(uint32_t width) { return width == 0 ? 0 : (width >= 32 ? 0xFFFFFFFFu : 0xFFFFFFFFu >> (32 - width)); }
constexpr uint32_t merge(uint32_t value, uint32_t saved, uint32_t align) {
  return ((value << kAlignShift[align]) & kAlignMask[align]) | (saved & ~kAlignMask[align]);
}
constexpr uint32_t reduce(uint32_t value, uint32_t align) { return (value & kAlignMask[align]) >> kAlignShift[align]; }

uint32_t load_le32(ConstByteView bytes, uint32_t at) {
  return bytes[at] | (uint32_t{bytes[at + 1]} << 8) | (uint32_t{bytes[at + 2]} << 16) | (uint32_t{bytes[at + 3]} << 24);
}
void store_le32(ByteView bytes, uint32_t at, uint32_t value) {
  bytes[at] = static_cast<uint8_t>(value);
  bytes[at + 1] = static_cast<uint8_t>(value >> 8);
  bytes[at + 2] = static_cast<uint8_t>(value >> 16);
  bytes[at + 3] = static_cast<uint8_t>(value >> 24);
}
}  // namespace

// One invocation of one command table (8.5.1: per-table state).
struct AmdAtomInterpreter::Frame {
  ArrayView<uint32_t> ps;
  ArrayView<uint32_t> ws;
  uint32_t ps_shift = 0;      // the table's PS size in dwords: where a called table's PS window starts
  uint32_t start = 0;         // table start: jump, switch and SET_DATA_BLOCK 255 targets are relative to it
  uint32_t instruction = 0;   // offset of the instruction being run (for the failure report)
  uint32_t depth = 0;
  uint32_t ws_base = 0;       // first workspace word of this frame in the arena
  uint8_t table = 0;
  uint8_t src_align = 0;      // the current instruction's source alignment (PCI-port access width)
  bool have_jump = false;
  uint32_t last_jump = 0;
  uint64_t last_jump_us = 0;
  bool done = false;
};

AmdAtomInterpreter::AmdAtomInterpreter(const AmdAtomImage& image, IAmdAtomHost& host, driver::ITimeSource& time, allocators::IAllocator& allocator)
    : image_(image), host_(host), time_(time), scratch_(allocator), workspace_(allocator) {}

AtomError AmdAtomInterpreter::initialize(const Config& config) {
  if (ready_ || !image_.is_open()) [[unlikely]] return AtomError::NotOpen;
  if (config.scratch_bytes == 0 || config.scratch_bytes > kMaxScratchBytes || config.loop_timeout_us == 0 || config.max_operations == 0)
      [[unlikely]]
    return AtomError::BadArgument;
  config_ = config;
  if (!scratch_.put_zeros(config.scratch_bytes)) [[unlikely]] return AtomError::OutOfMemory;
  if (!workspace_.put_zeros(uint64_t{kMaxDepth} * kMaxWsWords * 4)) [[unlikely]] {
    scratch_.clear();
    return AtomError::OutOfMemory;
  }
  ready_ = true;
  return AtomError::None;
}

AtomEvents AmdAtomInterpreter::events() {
  kernel::ScopedMutex lock(mutex_);
  return events_;
}

void AmdAtomInterpreter::fail(Frame& f, AtomError error) {
  if (failed()) return;   // the first cause is the one reported
  error_ = error;
  error_table_ = f.table;
  error_offset_ = f.instruction;
}

uint8_t AmdAtomInterpreter::fetch8(uint32_t* ip) {
  uint8_t v = 0;
  if (!image_.u8(*ip, &v)) [[unlikely]] {
    if (!failed()) error_ = AtomError::BadRead;
  }
  *ip += 1;
  return v;
}

uint16_t AmdAtomInterpreter::fetch16(uint32_t* ip) {
  uint16_t v = 0;
  if (!image_.u16(*ip, &v)) [[unlikely]] {
    if (!failed()) error_ = AtomError::BadRead;
  }
  *ip += 2;
  return v;
}

uint32_t AmdAtomInterpreter::fetch32(uint32_t* ip) {
  uint32_t v = 0;
  if (!image_.u32(*ip, &v)) [[unlikely]] {
    if (!failed()) error_ = AtomError::BadRead;
  }
  *ip += 4;
  return v;
}

// An immediate sized by an alignment: 4 bytes for [31:0], 2 for a word alignment, 1 for a byte alignment. Never masked or shifted.
uint32_t AmdAtomInterpreter::fetch_imm(uint32_t align, uint32_t* ip) {
  const uint8_t bytes = kAlignBytes[align];
  return bytes == 4 ? fetch32(ip) : (bytes == 2 ? fetch16(ip) : fetch8(ip));
}

uint32_t* AmdAtomInterpreter::ws_word(Frame& f, uint32_t idx) {
  uint32_t* word = f.ws.try_at(idx);
  if (!word) [[unlikely]] fail(f, AtomError::WsOutOfRange);
  return word;
}

// The byte offset of FB dword `idx` when the whole dword lies inside the scratch (fb_base is set by the image: 64-bit arithmetic).
bool AmdAtomInterpreter::fb_word(Frame& f, uint32_t idx, uint32_t* byte) {
  const uint64_t at = uint64_t{fb_base_} + uint64_t{idx} * 4;
  if (at + 4 > scratch_.size()) [[unlikely]] {
    fail(f, AtomError::FbOutOfRange);
    return false;
  }
  *byte = static_cast<uint32_t>(at);
  return true;
}

// 8.6: run an IIO program on the accumulator. Unknown ops, a run past the IndirectIOAccess table or a failed read give 0.
uint32_t AmdAtomInterpreter::run_iio(uint32_t program, uint32_t index, uint32_t data) {
  uint32_t temp = 0xCDCDCDCDu;
  uint32_t p = program;
  const uint32_t end = image_.iio_end();
  for (;;) {
    if (++operations_ > config_.max_operations) [[unlikely]] {
      if (!failed()) error_ = AtomError::TooManyOperations;
      return 0;
    }
    uint8_t op = 0, a = 0, b = 0, c = 0;
    uint16_t reg = 0;
    if (p >= end || !image_.u8(p, &op)) [[unlikely]] {
      ++events_.iio_bad_program;
      return 0;
    }
    switch (op) {
      case kIioNop:
        p += 1;
        break;
      case kIioRead:
        if (p + 3 > end || !image_.u16(p + 1, &reg)) [[unlikely]] {
          ++events_.iio_bad_program;
          return 0;
        }
        temp = host_.read_register(reg);
        p += 3;
        break;
      case kIioWrite:
        if (p + 3 > end || !image_.u16(p + 1, &reg)) [[unlikely]] {
          ++events_.iio_bad_program;
          return 0;
        }
        host_.write_register(reg, temp);
        p += 3;
        break;
      case kIioClear:
      case kIioSet:
        if (p + 3 > end || !image_.u8(p + 1, &a) || !image_.u8(p + 2, &b)) [[unlikely]] {
          ++events_.iio_bad_program;
          return 0;
        }
        if (a == 0 || a > 32) [[unlikely]] ++events_.iio_bad_program;   // width 0 is undefined (8.6): no bits are touched
        temp = op == kIioClear ? temp & ~shl32(low_bits(a), b) : temp | shl32(low_bits(a), b);
        p += 3;
        break;
      case kIioMoveIndex:
      case kIioMoveAttr:
      case kIioMoveData: {
        if (p + 4 > end || !image_.u8(p + 1, &a) || !image_.u8(p + 2, &b) || !image_.u8(p + 3, &c)) [[unlikely]] {
          ++events_.iio_bad_program;
          return 0;
        }
        if (a == 0 || a > 32) [[unlikely]] ++events_.iio_bad_program;
        const uint32_t source = op == kIioMoveIndex ? index : (op == kIioMoveAttr ? uint32_t{io_attr_} : data);
        const uint32_t mask = low_bits(a);
        temp = (temp & ~shl32(mask, c)) | shl32(shr32(source, b) & mask, c);
        p += 4;
        break;
      }
      case kIioEnd:
        return temp;
      default:   // START inside a body, or an op above END
        ++events_.iio_bad_program;
        return 0;
    }
  }
}

uint32_t AmdAtomInterpreter::read_reg(Frame& f, uint32_t index) {
  switch (io_mode_) {
    case IoMode::Mm:
      return host_.read_register(index);
    case IoMode::Iio: {
      const uint32_t program = image_.iio_program(static_cast<uint8_t>(iio_port_ & 0x7F));
      if (program == 0) [[unlikely]] {
        ++events_.iio_read_missing;
        return 0;
      }
      return run_iio(program, index, 0);
    }
    case IoMode::Pci: {
      ++events_.pci_accesses;
      uint32_t value = 0;
      const uint8_t bytes = kAlignBytes[f.src_align];
      if (!host_.read_config(index * 4, bytes, &value)) [[unlikely]] {
        ++events_.pci_unavailable;
        return 0;
      }
      return bytes == 4 ? value : value & ((1u << (bytes * 8)) - 1);
    }
    case IoMode::Sysio:
      ++events_.sysio_refused;
      return 0;
  }
  return 0;
}

void AmdAtomInterpreter::write_reg(Frame& f, uint32_t index, uint32_t value, bool clear) {
  switch (io_mode_) {
    case IoMode::Mm:
      // Index 0 is MM_INDEX on the chips that have it: the bytecode stores a dword index, the hardware wants a byte address (6.1). CLEAR of
      // index 0 clears the whole register, whatever the alignment, as AMD's parser does.
      if (index == 0) host_.write_register(0, clear ? 0 : value << 2);
      else host_.write_register(index, value);
      return;
    case IoMode::Iio: {
      const uint32_t program = image_.iio_program(static_cast<uint8_t>(0x80 | (iio_port_ & 0x7F)));
      if (program == 0) [[unlikely]] {
        ++events_.iio_write_missing;
        return;
      }
      (void)run_iio(program, index, value);
      return;
    }
    case IoMode::Pci: {
      // The low bytes of the merged value, with no shift for the alignment (6.1).
      ++events_.pci_accesses;
      const uint8_t bytes = kAlignBytes[f.src_align];
      const uint32_t low = bytes == 4 ? value : value & ((1u << (bytes * 8)) - 1);
      if (!host_.write_config(index * 4, bytes, low)) [[unlikely]] ++events_.pci_unavailable;
      return;
    }
    case IoMode::Sysio:
      ++events_.sysio_refused;
      return;
  }
}

// Reads an operand (8.5.3). `saved` gets the full 32-bit value; the result is reduced to the alignment. IMM is returned as it is.
uint32_t AmdAtomInterpreter::read_operand(Frame& f, uint32_t type, uint32_t align, uint32_t* ip, uint32_t* saved) {
  uint32_t value = 0;
  switch (type) {
    case kReg: {
      const uint32_t index = uint32_t{fetch16(ip)} + reg_block_;
      if (failed()) return 0;
      value = read_reg(f, index);
      break;
    }
    case kPs: {
      const uint8_t idx = fetch8(ip);
      if (failed()) return 0;
      uint32_t word = 0;
      if (!f.ps.try_get(idx, &word)) [[unlikely]] {
        fail(f, AtomError::PsOutOfRange);
        return 0;
      }
      value = word;
      break;
    }
    case kWs: {
      const uint8_t idx = fetch8(ip);
      if (failed()) return 0;
      switch (idx) {
        case kWsQuotient: value = divmul_[0]; break;
        case kWsRemainder: value = divmul_[1]; break;
        case kWsDataBlock: value = data_block_; break;
        case kWsShift: value = shift_; break;
        case kWsOrMask: value = shl32(1, shift_); break;
        case kWsAndMask: value = ~shl32(1, shift_); break;
        case kWsFbBase: value = fb_base_; break;
        case kWsIoAttr: value = io_attr_; break;
        case kWsRegBlock: value = reg_block_; break;
        default: {
          const uint32_t* word = ws_word(f, idx);
          if (!word) return 0;
          value = *word;
        }
      }
      break;
    }
    case kFb: {
      const uint8_t idx = fetch8(ip);
      uint32_t byte = 0;
      if (failed() || !fb_word(f, idx, &byte)) return 0;
      value = load_le32(scratch_.view(), byte);
      break;
    }
    case kId: {
      const uint16_t idx = fetch16(ip);
      if (failed()) return 0;
      if (!image_.u32(uint32_t{idx} + data_block_, &value)) [[unlikely]] {
        fail(f, AtomError::BadRead);
        return 0;
      }
      break;
    }
    case kImm:
      value = fetch_imm(align, ip);
      if (saved) *saved = value;
      return value;
    case kPll: {
      const uint8_t idx = fetch8(ip);
      if (failed()) return 0;
      ++events_.pll_accesses;
      if (!host_.read_pll(idx, &value)) {
        ++events_.pll_unavailable;
        value = 0;
      }
      break;
    }
    case kMc: {
      const uint8_t idx = fetch8(ip);
      if (failed()) return 0;
      ++events_.mc_accesses;
      if (!host_.read_mc(idx, &value)) {
        ++events_.mc_unavailable;
        value = 0;
      }
      break;
    }
  }
  if (saved) *saved = value;
  return reduce(value, align);
}

void AmdAtomInterpreter::skip_operand(uint32_t type, uint32_t* ip) { *ip += (type == kReg || type == kId) ? 2 : 1; }

// Writes a destination (8.5.3): the value is merged into `saved` (the destination's full value read at the start of the instruction).
void AmdAtomInterpreter::write_operand(Frame& f, uint32_t type, uint32_t align, uint32_t* ip, uint32_t value, uint32_t saved, bool clear) {
  const uint32_t merged = merge(value, saved, align);
  switch (type) {
    case kReg: {
      const uint32_t index = uint32_t{fetch16(ip)} + reg_block_;
      if (failed()) return;
      write_reg(f, index, merged, clear);
      return;
    }
    case kPs: {
      const uint8_t idx = fetch8(ip);
      if (failed()) return;
      uint32_t* word = f.ps.try_at(idx);
      if (!word) [[unlikely]] {
        fail(f, AtomError::PsOutOfRange);
        return;
      }
      *word = merged;
      return;
    }
    case kWs: {
      const uint8_t idx = fetch8(ip);
      if (failed()) return;
      switch (idx) {
        case kWsQuotient: divmul_[0] = merged; return;
        case kWsRemainder: divmul_[1] = merged; return;
        case kWsDataBlock: data_block_ = merged & 0xFFFF; return;
        case kWsShift: shift_ = static_cast<uint8_t>(merged); return;
        case kWsOrMask:
        case kWsAndMask: return;   // read-only
        case kWsFbBase: fb_base_ = merged; return;
        case kWsIoAttr: io_attr_ = static_cast<uint16_t>(merged); return;
        case kWsRegBlock: reg_block_ = merged & 0xFFFF; return;
        default: {
          uint32_t* word = ws_word(f, idx);
          if (word) *word = merged;
          return;
        }
      }
    }
    case kFb: {
      const uint8_t idx = fetch8(ip);
      uint32_t byte = 0;
      if (failed() || !fb_word(f, idx, &byte)) return;
      store_le32(scratch_.writable_view(), byte, merged);
      return;
    }
    case kPll: {
      const uint8_t idx = fetch8(ip);
      if (failed()) return;
      ++events_.pll_accesses;
      if (!host_.write_pll(idx, merged)) ++events_.pll_unavailable;
      return;
    }
    case kMc: {
      const uint8_t idx = fetch8(ip);
      if (failed()) return;
      ++events_.mc_accesses;
      if (!host_.write_mc(idx, merged)) ++events_.mc_unavailable;
      return;
    }
    default:
      fail(f, AtomError::BadDestination);
      return;
  }
}

void AmdAtomInterpreter::step(Frame& f, uint8_t opcode) {
  const OpInfo info = kOps.entry[opcode];
  uint32_t ip = f.instruction + 1;
  const uint32_t dst = info.destination;
  switch (info.op) {
    case Op::Invalid:
      fail(f, AtomError::InvalidOpcode);
      return;
    case Op::Undefined:
      fail(f, AtomError::NotImplemented);
      return;
    case Op::Move:
    case Op::And:
    case Op::Or:
    case Op::Add:
    case Op::Sub:
    case Op::Xor:
    case Op::Mask: {
      const uint8_t attr = fetch8(&ip);
      const uint32_t src_type = attr & 7, src_align = (attr >> 3) & 7, dst_align = kDstAlign[src_align][attr >> 6];
      f.src_align = static_cast<uint8_t>(src_align);
      const uint32_t dst_ip = ip;
      uint32_t saved = 0, value = 0;
      if (info.op == Op::Move && src_align == 0) skip_operand(dst, &ip);   // a full-dword MOVE does not read its destination
      else value = read_operand(f, dst, dst_align, &ip, &saved);
      const uint32_t mask = info.op == Op::Mask ? fetch_imm(src_align, &ip) : 0;
      const uint32_t src = read_operand(f, src_type, src_align, &ip, nullptr);
      if (failed()) return;
      switch (info.op) {
        case Op::Move: value = src; break;
        case Op::And: value &= src; break;
        case Op::Or: value |= src; break;
        case Op::Add: value += src; break;
        case Op::Sub: value -= src; break;
        case Op::Xor: value ^= src; break;
        default: value = (value & mask) | src; break;
      }
      uint32_t wp = dst_ip;
      write_operand(f, dst, dst_align, &wp, value, saved, false);
      break;
    }
    case Op::ShiftLeft:
    case Op::ShiftRight:
    case Op::Clear: {
      const uint8_t attr = fetch8(&ip);
      const uint32_t src_align = (attr >> 3) & 7, dst_align = kDstAlign[src_align][kDefaultSelector[src_align]];
      f.src_align = static_cast<uint8_t>(src_align);
      const uint32_t dst_ip = ip;
      uint32_t saved = 0;
      uint32_t value = read_operand(f, dst, dst_align, &ip, &saved);
      if (info.op != Op::Clear) {
        const uint8_t count = fetch8(&ip);
        value = info.op == Op::ShiftLeft ? shl32(value, count) : shr32(value, count);
      } else {
        value = 0;
      }
      if (failed()) return;
      uint32_t wp = dst_ip;
      write_operand(f, dst, dst_align, &wp, value, saved, info.op == Op::Clear);
      break;
    }
    case Op::Shl:
    case Op::Shr: {
      const uint8_t attr = fetch8(&ip);
      const uint32_t src_type = attr & 7, src_align = (attr >> 3) & 7, dst_align = kDstAlign[src_align][attr >> 6];
      f.src_align = static_cast<uint8_t>(src_align);
      const uint32_t dst_ip = ip;
      uint32_t saved = 0;
      (void)read_operand(f, dst, dst_align, &ip, &saved);
      const uint32_t count = read_operand(f, src_type, src_align, &ip, nullptr);
      if (failed()) return;
      const uint32_t value = reduce(info.op == Op::Shl ? shl32(saved, count) : shr32(saved, count), dst_align);
      uint32_t wp = dst_ip;
      write_operand(f, dst, dst_align, &wp, value, saved, false);
      break;
    }
    case Op::Mul:
    case Op::Div:
    case Op::Mul32:
    case Op::Div32:
    case Op::Compare:
    case Op::Test: {
      const uint8_t attr = fetch8(&ip);
      const uint32_t src_type = attr & 7, src_align = (attr >> 3) & 7, dst_align = kDstAlign[src_align][attr >> 6];
      f.src_align = static_cast<uint8_t>(src_align);
      const uint32_t a = read_operand(f, dst, dst_align, &ip, nullptr);
      const uint32_t b = read_operand(f, src_type, src_align, &ip, nullptr);
      if (failed()) return;
      switch (info.op) {
        case Op::Mul:
          divmul_[0] = a * b;
          break;
        case Op::Div:
          divmul_[0] = b ? a / b : 0;
          divmul_[1] = b ? a % b : 0;
          break;
        case Op::Mul32: {
          const uint64_t product = uint64_t{a} * b;
          divmul_[0] = static_cast<uint32_t>(product);
          divmul_[1] = static_cast<uint32_t>(product >> 32);
          break;
        }
        case Op::Div32: {
          const uint64_t quotient = b ? ((uint64_t{divmul_[1]} << 32) | a) / b : 0;
          divmul_[0] = static_cast<uint32_t>(quotient);
          divmul_[1] = static_cast<uint32_t>(quotient >> 32);
          break;
        }
        case Op::Compare:
          compare_ = a == b ? Compare::Equal : (a > b ? Compare::Above : Compare::Below);
          break;
        default:
          compare_ = (a & b) == 0 ? Compare::Equal : Compare::NotEqual;
          break;
      }
      break;
    }
    case Op::SetAtiPort: {
      const uint16_t port = fetch16(&ip);
      if (failed()) return;
      io_mode_ = port == 0 ? IoMode::Mm : IoMode::Iio;
      iio_port_ = port;
      break;
    }
    case Op::SetPciPort:
      io_mode_ = IoMode::Pci;
      ++events_.pci_port_selects;
      break;
    case Op::SetSysioPort:
      io_mode_ = IoMode::Sysio;
      ++events_.sysio_port_selects;
      break;
    case Op::SetRegBlock:
      reg_block_ = fetch16(&ip);
      break;
    case Op::SetFbBase: {
      const uint8_t attr = fetch8(&ip);
      f.src_align = (attr >> 3) & 7;
      const uint32_t value = read_operand(f, attr & 7, (attr >> 3) & 7, &ip, nullptr);
      if (!failed()) fb_base_ = value;
      break;
    }
    case Op::Switch: {
      const uint8_t attr = fetch8(&ip);
      const uint32_t align = (attr >> 3) & 7;
      f.src_align = static_cast<uint8_t>(align);
      const uint32_t value = read_operand(f, attr & 7, align, &ip, nullptr);
      while (!failed()) {
        uint8_t marker = 0;
        uint16_t end = 0;
        if (!image_.u8(ip, &marker)) [[unlikely]] {
          fail(f, AtomError::BadRead);
          return;
        }
        if (marker == kCaseMagic) {
          ++ip;
          const uint32_t match = fetch_imm(align, &ip);
          const uint16_t target = fetch16(&ip);
          if (failed()) return;
          if (match == value) {
            ip = f.start + target;
            break;
          }
          continue;
        }
        if (image_.u16(ip, &end) && end == kCaseEnd) {
          ip += 2;
          break;
        }
        fail(f, AtomError::BadSwitchCase);
        return;
      }
      break;
    }
    case Op::Jump:
    case Op::JumpEqual:
    case Op::JumpBelow:
    case Op::JumpAbove:
    case Op::JumpBelowOrEqual:
    case Op::JumpAboveOrEqual:
    case Op::JumpNotEqual: {
      const uint16_t target = fetch16(&ip);
      if (failed()) return;
      bool taken = false;
      switch (info.op) {
        case Op::Jump: taken = true; break;
        case Op::JumpEqual: taken = compare_ == Compare::Equal; break;
        case Op::JumpBelow: taken = compare_ == Compare::Below; break;
        case Op::JumpAbove: taken = compare_ == Compare::Above; break;
        case Op::JumpBelowOrEqual: taken = compare_ == Compare::Equal || compare_ == Compare::Below; break;
        case Op::JumpAboveOrEqual: taken = compare_ == Compare::Equal || compare_ == Compare::Above; break;
        default: taken = compare_ != Compare::Equal; break;
      }
      if (!taken) break;
      const uint32_t destination = f.start + target;
      const uint64_t now = time_.now_us();
      if (f.have_jump && f.last_jump == destination) {
        if (now > f.last_jump_us && now - f.last_jump_us > config_.loop_timeout_us) [[unlikely]] {
          fail(f, AtomError::Stuck);
          return;
        }
      } else {
        f.have_jump = true;
        f.last_jump = destination;
        f.last_jump_us = now;
      }
      ip = destination;
      break;
    }
    case Op::DelayMs:
    case Op::DelayUs: {
      const uint8_t count = fetch8(&ip);
      if (failed()) return;
      time_.delay_us(info.op == Op::DelayMs ? uint64_t{count} * 1000 : count);
      break;
    }
    case Op::CallTable: {
      const uint8_t index = fetch8(&ip);
      if (failed()) return;
      const AtomTable t = image_.command_table(index);
      if (t.error == AtomError::TableMissing) break;   // a table the image lacks is skipped (8.5.6)
      if (!t.present()) [[unlikely]] {
        fail(f, AtomError::TableMalformed);
        return;
      }
      if (f.depth >= kMaxDepth) [[unlikely]] {
        fail(f, AtomError::TooDeep);
        return;
      }
      ArrayView<uint32_t> window;
      if (f.ps_shift <= f.ps.size()) window = f.ps.subview(f.ps_shift);
      run_table(index, window, f.depth + 1, f.ws_base + static_cast<uint32_t>(f.ws.size()));
      if (failed()) return;   // the called table's error stands for the caller
      break;
    }
    case Op::Nop:
      break;
    case Op::Eot:
      f.done = true;
      break;
    case Op::PostCard:
      events_.last_post_code = fetch8(&ip);
      ++events_.post_codes;
      break;
    case Op::Debug:
      (void)fetch8(&ip);
      ++events_.debug_ops;
      break;
    case Op::SetDataBlock: {
      const uint8_t index = fetch8(&ip);
      if (failed()) return;
      data_block_ = index == 0 ? 0 : (index == 255 ? f.start : image_.data_table_entry(index));
      break;
    }
    case Op::CtbDs: {
      const uint16_t length = fetch16(&ip);
      ip += length;
      break;
    }
  }
  if (!failed()) f.instruction = ip;
}

void AmdAtomInterpreter::run_table(uint32_t index, ArrayView<uint32_t> ps, uint32_t depth, uint32_t ws_base) {
  Frame f;
  f.table = static_cast<uint8_t>(index);
  const AtomTable t = image_.command_table(index);
  if (!t.present()) [[unlikely]] {
    fail(f, t.error);
    return;
  }
  const uint32_t ws_words = config_.workspace_in_dwords ? t.ws_size : (uint32_t{t.ws_size} + 3) / 4;
  ArrayView<uint32_t> arena;
  if (!workspace_.writable_view().try_cast<uint32_t>(&arena) || !arena.try_subview(ws_base, ws_words, &f.ws)) [[unlikely]] {
    fail(f, AtomError::OutOfMemory);
    return;
  }
  f.ws.fill(0);
  f.ps = ps;
  f.ps_shift = t.ps_bytes / 4;
  f.start = t.offset;
  f.instruction = t.offset + 6;
  f.depth = depth;
  f.ws_base = ws_base;
  while (!f.done) {
    if (++operations_ > config_.max_operations) [[unlikely]] {
      fail(f, AtomError::TooManyOperations);
      return;
    }
    uint32_t at = f.instruction;
    const uint8_t opcode = fetch8(&at);
    if (failed()) [[unlikely]] {
      error_table_ = f.table;
      error_offset_ = f.instruction;
      return;
    }
    step(f, opcode);
    if (failed()) {
      if (error_offset_ == 0) {
        error_table_ = f.table;
        error_offset_ = f.instruction;
      }
      return;
    }
  }
}

AtomRun AmdAtomInterpreter::execute_locked(uint32_t index, ArrayView<uint32_t> ps) {
  AtomRun run;
  run.table = static_cast<uint8_t>(index);
  if (!ready_) [[unlikely]] {
    run.error = AtomError::NotOpen;
    return run;
  }
  if (index > 255) [[unlikely]] {
    run.error = AtomError::BadArgument;
    return run;
  }
  data_block_ = 0;
  reg_block_ = 0;
  fb_base_ = 0;
  io_mode_ = IoMode::Mm;
  iio_port_ = 0;
  divmul_[0] = divmul_[1] = 0;
  error_ = AtomError::None;
  error_table_ = 0;
  error_offset_ = 0;
  operations_ = 0;
  run_table(index, ps, 1, 0);
  run.error = error_;
  run.operations = operations_;
  if (failed()) {
    run.table = error_table_;
    run.offset = error_offset_;
  }
  return run;
}

AtomRun AmdAtomInterpreter::execute(uint32_t index, ArrayView<uint32_t> ps) {
  kernel::ScopedMutex lock(mutex_);
  return execute_locked(index, ps);
}

}  // namespace hardware::amd_atom
