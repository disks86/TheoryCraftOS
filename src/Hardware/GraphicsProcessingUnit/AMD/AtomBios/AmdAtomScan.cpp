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

#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomScan.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomLayoutFirmware.hpp"

namespace hardware::amd_atom {

namespace {
using namespace bytecode;

constexpr uint32_t kCodeStart = 6;   // the first instruction of a command table (8.4)

uint32_t stop_index(AtomScanStop stop) { return static_cast<uint32_t>(stop); }

// The opcodes whose second byte is an attribute byte (8.5.2).
constexpr bool has_attribute(Op op) {
  switch (op) {
    case Op::Move: case Op::And: case Op::Or: case Op::ShiftLeft: case Op::ShiftRight: case Op::Mul: case Op::Div: case Op::Add:
    case Op::Sub: case Op::SetFbBase: case Op::Compare: case Op::Switch: case Op::Test: case Op::Clear: case Op::Mask: case Op::Xor:
    case Op::Shl: case Op::Shr: case Op::Mul32: case Op::Div32:
      return true;
    default:
      return false;
  }
}

// Reads of the table's bytes [0, size): false past the declared size or the image.
struct CodeReader {
  const AmdAtomImage& image;
  uint32_t start, size;
  bool u8(uint32_t at, uint8_t* out) const { return at < size && image.u8(start + at, out); }
  bool u16(uint32_t at, uint16_t* out) const { return size >= 2 && at <= size - 2 && image.u16(start + at, out); }
  // The last byte of [at, at + bytes) lies inside the table.
  bool fits(uint32_t at, uint32_t bytes) const { return bytes <= size && at <= size - bytes; }
};

}  // namespace

void AtomScanCounts::add(const AtomScanCounts& o) {
  images += o.images;
  tables_present += o.tables_present;
  tables_absent += o.tables_absent;
  tables_malformed += o.tables_malformed;
  instructions += o.instructions;
  for (uint32_t i = 0; i < 256; ++i) opcode[i] += o.opcode[i];
  for (uint32_t i = 0; i < kOperandTypes; ++i) {
    source_space[i] += o.source_space[i];
    destination_space[i] += o.destination_space[i];
  }
  for (uint32_t i = 0; i < kAtomScanStops; ++i) stops[i] += o.stops[i];
  call_absent_table += o.call_absent_table;
  call_out_of_range += o.call_out_of_range;
  ctb_ds_bytes += o.ctb_ds_bytes;
  undecoded_bytes += o.undecoded_bytes;
}

void AmdAtomScanner::push(uint32_t at) {
  const uint64_t bit = uint64_t{1} << (at & 63);
  uint64_t& word = queued_[at >> 6];
  if (word & bit) return;
  word |= bit;
  work_[work_count_++] = static_cast<uint16_t>(at);   // at most one entry per offset, so the list cannot overflow
}

AtomError AmdAtomScanner::scan(const AmdAtomImage& image, AtomImageScan* out) {
  *out = AtomImageScan();
  if (!image.is_open()) [[unlikely]] return AtomError::NotOpen;
  out->counts.images = 1;
  out->atomfirmware = image.atomfirmware_header();
  for (uint32_t i = 0; i < command::kCount; ++i) {
    const AtomTable t = image.command_table(i);
    AtomScanTable& st = out->command[i];
    st.error = t.error;
    if (t.error == AtomError::TableMissing) {
      ++out->counts.tables_absent;
      continue;
    }
    st.frev = t.frev;
    st.crev = t.crev;
    st.size = t.size;
    st.ws_size = t.ws_size;
    st.ps_bytes = t.ps_bytes;
    if (!t.present()) {
      ++out->counts.tables_malformed;
      continue;
    }
    ++out->counts.tables_present;
    scan_table(image, static_cast<uint8_t>(i), t, out);
  }
  for (uint32_t i = 0; i < data::kCount; ++i) {
    const AtomTable t = image.data_table(i);
    AtomScanDataTable& d = out->data[i];
    d.error = t.error;
    d.frev = t.frev;
    d.crev = t.crev;
    d.size = t.size;
  }
  // Section 19: firmware_info 3.5's two reserved boot-clock dwords, read as data.
  const AtomTable fw = image.data_table(data::kfirmwareinfo);
  if (fw.present() && fw.frev == 3 && fw.crev == 5) {
    uint32_t a = 0, b = 0;
    if (fw.size >= 0x10 && image.u32(fw.offset + 0x08, &a) && image.u32(fw.offset + 0x0C, &b)) {
      out->has_firmware_info_35 = true;
      out->firmware_info_35_word08 = a;
      out->firmware_info_35_word0c = b;
    }
  }
  return AtomError::None;
}

void AmdAtomScanner::scan_table(const AmdAtomImage& image, uint8_t index, const AtomTable& table, AtomImageScan* out) {
  AtomScanCounts& c = out->counts;
  AtomScanTable& st = out->command[index];
  const CodeReader r{image, table.offset, table.size};
  for (uint64_t& w : queued_) w = 0;
  work_count_ = 0;
  uint32_t decoded_bytes = 0;
  auto stop = [&](AtomScanStop why) {
    ++c.stops[stop_index(why)];
    ++st.stops[stop_index(why)];
  };
  auto target = [&](uint16_t to) {
    if (to < kCodeStart || to >= table.size) [[unlikely]] {
      stop(AtomScanStop::JumpOutside);
      return;
    }
    push(to);
  };
  if (table.size > kCodeStart) push(kCodeStart);
  else stop(AtomScanStop::OutsideTable);
  // Bytes decoded as instructions, for undecoded_bytes: an overlapping decode (two paths entering one instruction at different bytes) is
  // counted twice, so the figure is a lower bound on unreached bytes.
  while (work_count_ > 0) {
    uint32_t ip = work_[--work_count_];
    for (;;) {
      uint8_t opcode = 0;
      if (!r.u8(ip, &opcode)) [[unlikely]] {
        stop(AtomScanStop::OutsideTable);
        break;
      }
      const OpInfo info = kOps.entry[opcode];
      const uint32_t at = ip;
      uint32_t length = 1;
      bool ends = false, falls_through = true;
      uint8_t a = 0;
      const bool has_attr = has_attribute(info.op);
      if (has_attr && !r.u8(ip + 1, &a)) [[unlikely]] {
        stop(AtomScanStop::OutsideTable);
        break;
      }
      const uint32_t src_type = a & 7, src_align = (a >> 3) & 7;
      switch (info.op) {
        case Op::Invalid:
        case Op::Undefined:
          if (st.first_undefined == 0) st.first_undefined = table.offset + ip;
          ++c.opcode[opcode];
          stop(info.op == Op::Invalid ? AtomScanStop::InvalidOpcode : AtomScanStop::UndefinedOpcode);
          ends = true;
          break;
        case Op::Move:
        case Op::And:
        case Op::Or:
        case Op::Add:
        case Op::Sub:
        case Op::Xor:
        case Op::Mask:
        case Op::Shl:
        case Op::Shr:
        case Op::Mul:
        case Op::Div:
        case Op::Mul32:
        case Op::Div32:
        case Op::Compare:
        case Op::Test: {
          const uint32_t dst_align = kDstAlign[src_align][a >> 6];
          length = 2 + operand_bytes(info.destination, dst_align) + (info.op == Op::Mask ? kAlignBytes[src_align] : 0) +
                   operand_bytes(src_type, src_align);
          ++c.destination_space[info.destination];
          ++c.source_space[src_type];
          st.uses_pll |= info.destination == kPll || src_type == kPll;
          st.uses_mc |= info.destination == kMc || src_type == kMc;
          break;
        }
        case Op::ShiftLeft:
        case Op::ShiftRight:
        case Op::Clear: {
          const uint32_t dst_align = kDstAlign[src_align][kDefaultSelector[src_align]];
          length = 2 + operand_bytes(info.destination, dst_align) + (info.op == Op::Clear ? 0 : 1);
          ++c.destination_space[info.destination];
          st.uses_pll |= info.destination == kPll;
          st.uses_mc |= info.destination == kMc;
          break;
        }
        case Op::SetFbBase:
          length = 2 + operand_bytes(src_type, src_align);
          ++c.source_space[src_type];
          st.uses_pll |= src_type == kPll;
          st.uses_mc |= src_type == kMc;
          break;
        case Op::SetAtiPort:
        case Op::SetRegBlock:
          length = 3;
          break;
        case Op::SetPciPort:
        case Op::SetSysioPort:
          // One byte, as the interpreter and the AMD parser decode them (Linux takes two; section 8.5.6, a section 19 question).
          st.uses_pci_or_sysio = true;
          break;
        case Op::Switch: {
          ++c.source_space[src_type];
          st.uses_pll |= src_type == kPll;
          st.uses_mc |= src_type == kMc;
          uint32_t p = ip + 2 + operand_bytes(src_type, src_align);
          const uint32_t imm = kAlignBytes[src_align];
          bool ok = true;
          for (;;) {
            uint8_t marker = 0;
            uint16_t end = 0;
            if (!r.u8(p, &marker)) [[unlikely]] {
              ok = false;
              stop(AtomScanStop::OutsideTable);
              break;
            }
            if (marker == kCaseMagic) {
              uint16_t to = 0;
              if (!r.fits(p + 1, imm + 2) || !r.u16(p + 1 + imm, &to)) [[unlikely]] {
                ok = false;
                stop(AtomScanStop::OutsideTable);
                break;
              }
              target(to);
              p += 1 + imm + 2;
              continue;
            }
            if (r.u16(p, &end) && end == kCaseEnd) {
              p += 2;
              break;
            }
            ok = false;
            stop(AtomScanStop::BadSwitchCase);
            break;
          }
          if (!ok) {   // a broken case list gives the SWITCH no length: not counted as an instruction
            ends = true;
            break;
          }
          length = p - ip;
          break;
        }
        case Op::Jump:
        case Op::JumpEqual:
        case Op::JumpBelow:
        case Op::JumpAbove:
        case Op::JumpBelowOrEqual:
        case Op::JumpAboveOrEqual:
        case Op::JumpNotEqual: {
          uint16_t to = 0;
          length = 3;
          if (!r.u16(ip + 1, &to)) break;   // reported as OutsideTable below
          target(to);
          falls_through = info.op != Op::Jump;
          break;
        }
        case Op::DelayMs:
        case Op::DelayUs:
        case Op::PostCard:
        case Op::Debug:
        case Op::SetDataBlock:
          length = 2;
          break;
        case Op::CallTable: {
          length = 2;
          uint8_t called = 0;
          if (!r.u8(ip + 1, &called)) break;
          if (called >= command::kCount) ++c.call_out_of_range;
          else if (image.command_table(called).error == AtomError::TableMissing) ++c.call_absent_table;
          break;
        }
        case Op::Nop:
          break;
        case Op::Eot:
          falls_through = false;
          break;
        case Op::CtbDs: {
          uint16_t bytes = 0;
          if (!r.u16(ip + 1, &bytes)) {
            length = 3;
            break;
          }
          length = 3 + uint32_t{bytes};
          c.ctb_ds_bytes += bytes;
          st.uses_ctb_ds = true;
          break;
        }
      }
      if (ends) break;
      if (!r.fits(at, length)) [[unlikely]] {
        stop(AtomScanStop::OutsideTable);
        break;
      }
      ++c.opcode[opcode];
      ++c.instructions;
      ++st.instructions;
      decoded_bytes += length;
      ip = at + length;
      if (!falls_through) {
        if (info.op == Op::Eot) stop(AtomScanStop::Eot);
        break;
      }
      // Fall into an instruction another path has decoded already: this path is done (that path counted the rest).
      if (ip < kMaxTableBytes && (queued_[ip >> 6] >> (ip & 63) & 1)) break;
      if (ip < kMaxTableBytes) queued_[ip >> 6] |= uint64_t{1} << (ip & 63);
    }
  }
  const uint32_t code = table.size > kCodeStart ? table.size - kCodeStart : 0;
  c.undecoded_bytes += decoded_bytes < code ? code - decoded_bytes : 0;
}

}  // namespace hardware::amd_atom
