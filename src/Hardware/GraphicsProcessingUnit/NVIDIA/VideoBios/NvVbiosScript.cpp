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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosScript.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosI2c.hpp"

namespace hardware {
namespace nv_vbios {

const char* script_status_name(NvVbiosScriptStatus status) {
  switch (status) {
    case NvVbiosScriptStatus::Ok: return "ok";
    case NvVbiosScriptStatus::UnknownOpcode: return "unknown opcode";
    case NvVbiosScriptStatus::Truncated: return "truncated";
    case NvVbiosScriptStatus::Unsupported: return "unsupported";
    case NvVbiosScriptStatus::BadOperand: return "bad operand";
    case NvVbiosScriptStatus::TooDeep: return "nesting too deep";
    case NvVbiosScriptStatus::TooLong: return "too many opcodes";
    case NvVbiosScriptStatus::PllFailed: return "PLL failed";
    case NvVbiosScriptStatus::MemoryFailed: return "memory sizing failed";
  }
  return "?";
}

namespace {

constexpr uint32_t kPfbBoot = 0x100000, kStraps = 0x101000, kPartitions = 0x001540, kPciShadow4c = 0x00184c,
                   kPciShadow50 = 0x001850;
constexpr uint16_t kInputStatusPort = 0x3da, kAttributePort = 0x3c0;
constexpr uint32_t kStreamBits = NvVbiosScriptInterpreter::kBufferBytes * 8;

// The shift operand (section 1): below 0x80 a right shift, else a left shift by 0x100 - byte. Shifts of 32 or more give 0.
uint32_t shift_operand(uint32_t value, uint8_t shift) {
  if (shift < 0x80) return shift < 32 ? value >> shift : 0;
  const uint32_t left = 0x100u - shift;
  return left < 32 ? value << left : 0;
}

// A signed shift: positive right, negative left (0x7e, 0x82).
uint32_t signed_shift(uint32_t value, int8_t count) {
  if (count >= 0) return count < 32 ? value >> count : 0;
  const int32_t left = -int32_t{count};
  return left < 32 ? value << left : 0;
}

// The GT215 partition ranges (section 1): first, last (inclusive), step.
struct PartitionRange {
  uint32_t first, last, step;
};
constexpr PartitionRange kPartitionRanges[] = {
    {0x100720, 0x1008bc, 4}, {0x100a20, 0x100adc, 4}, {0x100d80, 0x100ddc, 4}, {0x110000, 0x110f9c, 4},
    {0x111000, 0x11103c, 8}, {0x111080, 0x1110fc, 4}, {0x111120, 0x1111fc, 4}, {0x111300, 0x1114bc, 4},
};

// TMDS selector 0x80 / 0x81: the offset from 0x6808b0 per OR bit mask (0 - 12).
constexpr uint32_t kTmdsOrOffset[13] = {0, 0, 8, 0, 0x2000, 0, 0, 0, 0x2008, 0, 0, 0, 0x2000};

// GENERIC_CONDITION ids with a defined meaning and no data block (length 3).
bool generic_condition_known(uint8_t id) { return id <= 7 && id != 3 && id != 4; }

}  // namespace

// --- Bit-bang host -----------------------------------------------------------------------------------------------------------------------

NvVbiosHostStatus NvVbiosBitBangScriptHost::i2c_transfer(uint8_t bus, uint8_t address, ConstByteView out, ByteView in) {
  NvVbiosCcbEntry entry;
  if (read_ccb_entry(rom_, ccb_, bmp_, bus, &entry) != NvVbiosTableStatus::Ok) [[unlikely]] return NvVbiosHostStatus::Failed;
  NvVbiosI2cBitBang i2c(bar0_, time_, generation_);
  if (i2c.attach(entry) != NvVbiosI2cStatus::Ok) [[unlikely]] return NvVbiosHostStatus::Unavailable;
  NvVbiosI2cStatus status;
  if (in.size() == 0) status = i2c.write(address, out);
  else if (out.size() == 0) status = i2c.read(address, in);
  else status = i2c.write_read(address, out, in);
  if (status == NvVbiosI2cStatus::Unsupported) [[unlikely]] return NvVbiosHostStatus::Unavailable;
  return status == NvVbiosI2cStatus::Ok ? NvVbiosHostStatus::Ok : NvVbiosHostStatus::Failed;
}

// --- Entry points ------------------------------------------------------------------------------------------------------------------------

NvVbiosScriptResult NvVbiosScriptInterpreter::start(uint32_t address, const NvVbiosScriptTarget& target, uint8_t execute) {
  result_ = NvVbiosScriptResult{};
  if (env_.rom == nullptr || env_.bar0 == nullptr || env_.time == nullptr || env_.vga == nullptr) [[unlikely]] {
    result_.status = NvVbiosScriptStatus::Unsupported;
    return result_;
  }
  execute_ = execute;
  output_ = target.output;
  head_ = target.head;
  or_ = target.or_index;
  link_ = target.link;
  nesting_ = 0;
  repeat_depth_ = 0;
  repend_ = 0;
  stream_bit_ = 0;
  for (uint8_t& b : buffer_) b = 0;
  (void)exec(address);
  return result_;
}

NvVbiosScriptResult NvVbiosScriptInterpreter::run(uint32_t address, const NvVbiosScriptTarget& target) { return start(address, target, 0x01); }

NvVbiosScriptResult NvVbiosScriptInterpreter::parse(uint32_t address, const NvVbiosScriptTarget& target) {
  return start(address, target, 0x00);
}

bool NvVbiosScriptInterpreter::script_address(uint8_t index, uint16_t* address) const {
  if (env_.rom == nullptr) [[unlikely]] return false;
  if (env_.init != nullptr && env_.init->script_table.present) {
    uint16_t pointer = 0;
    if (!env_.rom->rd16(uint64_t{env_.init->script_table.value} + 2u * index, &pointer) || pointer == 0) return false;
    *address = pointer;
    return true;
  }
  // BMP-only images below 5.10: the two scripts of the BMP.
  if (env_.bmp != nullptr && index < 2) {
    const NvVbiosBmpField<uint16_t>& field = env_.bmp->info().init_script[index];
    if (!field.present || field.value == 0) return false;
    *address = field.value;
    return true;
  }
  return false;
}

NvVbiosScriptResult NvVbiosScriptInterpreter::run_table_script(uint8_t index, const NvVbiosScriptTarget& target) {
  uint16_t address = 0;
  if (!script_address(index, &address)) [[unlikely]] {
    result_ = NvVbiosScriptResult{};
    result_.status = NvVbiosScriptStatus::BadOperand;
    return result_;
  }
  return run(address, target);
}

NvVbiosScriptResult NvVbiosScriptInterpreter::run_boot_scripts(bool parse_only) {
  NvVbiosScriptResult total;
  const uint8_t execute = parse_only ? 0x00 : 0x01;
  for (uint32_t i = 0; i < 256; ++i) {
    uint16_t address = 0;
    if (!script_address(static_cast<uint8_t>(i), &address)) break;
    const NvVbiosScriptResult r = start(address, NvVbiosScriptTarget{}, execute);
    total.opcodes += r.opcodes;
    total.warnings |= r.warnings;
    total.skipped_reserved += r.skipped_reserved;
    total.zm_reg_indirect += r.zm_reg_indirect;
    total.poll_i2c += r.poll_i2c;
    if (!r.ok()) [[unlikely]] {
      total.status = r.status;
      total.offset = r.offset;
      total.opcode = r.opcode;
      return total;
    }
  }
  if (env_.init != nullptr && env_.init->length >= 16 && env_.init->private_boot_script.present && env_.init->private_boot_script.value != 0) {
    const NvVbiosScriptResult r = start(env_.init->private_boot_script.value, NvVbiosScriptTarget{}, execute);
    total.opcodes += r.opcodes;
    total.warnings |= r.warnings;
    total.skipped_reserved += r.skipped_reserved;
    total.zm_reg_indirect += r.zm_reg_indirect;
    total.poll_i2c += r.poll_i2c;
    total.status = r.status;
    total.offset = r.offset;
    total.opcode = r.opcode;
  }
  return total;
}

bool NvVbiosScriptInterpreter::run_sub(uint8_t index, const NvVbiosDcbOutput& output, int head) {
  NvVbiosScriptTarget target;
  target.output = &output;
  target.head = head;
  return run_table_script(index, target).ok();
}

bool NvVbiosScriptInterpreter::run_script(uint16_t script, const NvVbiosDcbOutput& output, int head) {
  NvVbiosScriptTarget target;
  target.output = &output;
  target.head = head;
  return run(script, target).ok();
}

bool NvVbiosScriptInterpreter::run_script_at(uint32_t address) { return run(address).ok(); }

// --- The run loop ------------------------------------------------------------------------------------------------------------------------

NvVbiosScriptInterpreter::End NvVbiosScriptInterpreter::fail(NvVbiosScriptStatus status, uint32_t offset) {
  if (result_.status == NvVbiosScriptStatus::Ok) {
    result_.status = status;
    result_.offset = offset;
    uint8_t op = 0;
    result_.opcode = env_.rom->rd8(offset, &op) ? op : 0;
  }
  return End::Error;
}

NvVbiosScriptInterpreter::End NvVbiosScriptInterpreter::exec(uint32_t address) {
  uint32_t offset = address;
  while (offset != 0) {
    const End end = step(&offset);
    if (end != End::Continue) return end;
  }
  return End::Done;
}

bool NvVbiosScriptInterpreter::opcode_length(uint32_t at, uint32_t* length, NvVbiosScriptStatus* status) const {
  uint8_t op = 0;
  if (!env_.rom->rd8(at, &op)) [[unlikely]] {
    *status = NvVbiosScriptStatus::Truncated;
    return false;
  }
  const NvVbiosOpcodeInfo& info = kNvVbiosOpcodes[op];
  if (!info.present) [[unlikely]] {
    *status = NvVbiosScriptStatus::UnknownOpcode;
    return false;
  }
  uint32_t fixed = info.fixed_length, count_offset = info.count_offset, element = info.element_size;
  NvVbiosOpArray array = info.array;
  // The two opcodes whose layout the sources disagree on (section 3).
  if (op == 0x34 && env_.reading_0x34 == NvVbiosOpReading::Mainline) fixed = 12;
  if (op == 0x59 && env_.reading_0x59 == NvVbiosOpReading::Mainline) {
    fixed = 7;
    array = NvVbiosOpArray::None;
  }
  uint64_t total = fixed;
  uint8_t byte = 0;
  switch (array) {
    case NvVbiosOpArray::None:
      break;
    case NvVbiosOpArray::Counted:
      if (!env_.rom->rd8(uint64_t{at} + count_offset, &byte)) [[unlikely]] {
        *status = NvVbiosScriptStatus::Truncated;
        return false;
      }
      total += uint64_t{byte} * element;
      break;
    case NvVbiosOpArray::GenericCondition: {
      uint8_t id = 0;
      if (!env_.rom->rd8(uint64_t{at} + 1, &id) || !env_.rom->rd8(uint64_t{at} + count_offset, &byte)) [[unlikely]] {
        *status = NvVbiosScriptStatus::Truncated;
        return false;
      }
      if (!generic_condition_known(id)) total += byte;
      break;
    }
    case NvVbiosOpArray::XmemselScreen:
    case NvVbiosOpArray::XmemselRow:
    case NvVbiosOpArray::XmemselRows: {
      if (env_.memory == nullptr) [[unlikely]] {   // the row size is the BIT 'M' count: without it the length is unknown
        *status = NvVbiosScriptStatus::BadOperand;
        return false;
      }
      const uint64_t n = env_.memory->ramcfg_count;
      if (array == NvVbiosOpArray::XmemselScreen) {
        total += (n + 7) / 8 + 4 * n;
      } else if (array == NvVbiosOpArray::XmemselRow) {
        total += 4 * n;
      } else {
        if (!env_.rom->rd8(uint64_t{at} + count_offset, &byte)) [[unlikely]] {
          *status = NvVbiosScriptStatus::Truncated;
          return false;
        }
        total += uint64_t{byte} * 4 * n;
      }
      break;
    }
  }
  if (!env_.rom->rd8(uint64_t{at} + total - 1, &byte)) [[unlikely]] {
    *status = NvVbiosScriptStatus::Truncated;
    return false;
  }
  *length = static_cast<uint32_t>(total);
  return true;
}

NvVbiosScriptInterpreter::End NvVbiosScriptInterpreter::step(uint32_t* offset) {
  const uint32_t at = *offset;
  if (++result_.opcodes > kMaxSteps) [[unlikely]] return fail(NvVbiosScriptStatus::TooLong, at);
  uint32_t length = 0;
  NvVbiosScriptStatus status = NvVbiosScriptStatus::Ok;
  if (!opcode_length(at, &length, &status)) [[unlikely]] return fail(status, at);
  *offset = at + length;
  const uint8_t op = op8(at);
  if ((op >= 0x10 && op <= 0x2e) || (op >= 0x7b && op <= 0x82)) return op_buffer(op, at);
  return op_core(op, at, offset);
}

// --- Operand and register access ---------------------------------------------------------------------------------------------------------

uint8_t NvVbiosScriptInterpreter::op8(uint32_t at) const {
  uint8_t v = 0;
  return env_.rom->rd8(at, &v) ? v : 0;
}
uint16_t NvVbiosScriptInterpreter::op16(uint32_t at) const {
  uint16_t v = 0;
  return env_.rom->rd16(at, &v) ? v : 0;
}
uint32_t NvVbiosScriptInterpreter::op32(uint32_t at) const {
  uint32_t v = 0;
  return env_.rom->rd32(at, &v) ? v : 0;
}

bool NvVbiosScriptInterpreter::partition_absent(uint32_t reg) {
  if (env_.chipset != 0xa3 && env_.chipset != 0xa5 && env_.chipset != 0xa8) return false;
  for (const PartitionRange& range : kPartitionRanges) {
    if (reg < range.first || reg > range.last) continue;
    if (!partitions_read_) {
      partitions_ = static_cast<uint32_t>(__builtin_popcount((env_.bar0->read32(kPartitions) >> 16) & 0xff));
      partitions_read_ = true;
    }
    return ((reg / range.step) & 7) >= partitions_;
  }
  return false;
}

uint32_t NvVbiosScriptInterpreter::address(uint32_t reg) {
  reg &= ~3u;
  if (env_.chipset >= 0x50) {
    if (reg & 0x80000000u) {
      reg &= ~0x80000000u;
      if (head_ < 0) warn(kScriptWarnNoHead);
      else reg += static_cast<uint32_t>(head_) * 0x800;
    }
    if (reg & 0x40000000u) {
      reg &= ~0x40000000u;
      if (or_ < 0) warn(kScriptWarnNoOr);
      else reg += static_cast<uint32_t>(or_) * 0x800;
    }
    if (reg & 0x20000000u) {
      reg &= ~0x20000000u;
      if (link_ == 0) warn(kScriptWarnNoLink);
      reg += link_ == 2 ? 0x80u : 0u;
    }
  }
  if (reg & ~0x00fffffcu) warn(kScriptWarnSuspiciousAddress);
  return partition_absent(reg) ? 0xffffffffu : reg;
}

uint32_t NvVbiosScriptInterpreter::rd32(uint32_t reg) {
  if (!access()) return 0;
  const uint32_t a = address(reg);
  return a == 0xffffffffu ? 0 : env_.bar0->read32(a);
}

void NvVbiosScriptInterpreter::wr32(uint32_t reg, uint32_t value) {
  if (!access()) return;
  const uint32_t a = address(reg);
  if (a != 0xffffffffu) env_.bar0->write32(a, value);
}

uint16_t NvVbiosScriptInterpreter::port(uint16_t p) {
  // Only the colour ports move to their mono addresses; asking for others would read the misc register for nothing.
  return (p >= 0x3d0 && p <= 0x3df) ? env_.vga->remap_mono(p, vga_head()) : p;
}

bool NvVbiosScriptInterpreter::vga_rd(uint16_t p, uint8_t index, uint8_t* value) {
  *value = 0;
  if (!access()) return true;
  const uint16_t q = port(p);
  if (q == kAttributePort) {
    // The attribute controller: a read of input status puts its flip-flop back to "index", then index at 0x3c0, data read at 0x3c1.
    uint8_t ignored = 0;
    return env_.vga->read_port(port(kInputStatusPort), vga_head(), &ignored) && env_.vga->write_port(q, vga_head(), index) &&
           env_.vga->read_port(q + 1, vga_head(), value);
  }
  return env_.vga->read_indexed(q, index, vga_head(), value);
}

bool NvVbiosScriptInterpreter::vga_wr(uint16_t p, uint8_t index, uint8_t value) {
  // Before NV50 a write to CR44 (the owner register, on head 0) moves the script to head 0, and a value of 3 then to head 1, even when
  // the write itself is suppressed.
  if (env_.chipset < 0x50 && (p == 0x3d4 || p == 0x3b4) && index == kCrOwner) {
    head_ = value == 3 ? 1 : 0;
    return !access() || env_.vga->write_indexed(env_.vga->remap_mono(p, 0), index, 0, value);
  }
  if (!access()) return true;
  const uint16_t q = port(p);
  if (q == kAttributePort) {
    uint8_t ignored = 0;
    return env_.vga->read_port(port(kInputStatusPort), vga_head(), &ignored) && env_.vga->write_port(q, vga_head(), index) &&
           env_.vga->write_port(q, vga_head(), value);
  }
  return env_.vga->write_indexed(q, index, vga_head(), value);
}

bool NvVbiosScriptInterpreter::port_rd(uint16_t p, uint8_t* value) {
  *value = 0;
  if (!access()) return true;
  return env_.vga->read_port(port(p), vga_head(), value);
}

bool NvVbiosScriptInterpreter::port_wr(uint16_t p, uint8_t value) {
  if (!access()) return true;
  return env_.vga->write_port(port(p), vga_head(), value);
}

// --- I2C and AUX -------------------------------------------------------------------------------------------------------------------------

NvVbiosScriptInterpreter::Bus NvVbiosScriptInterpreter::i2c_bus(uint8_t index, uint8_t* bus) {
  if (index < 0x80) {
    *bus = index;
    return Bus::Ok;
  }
  switch (index) {
    case 0x80:
    case 0x81:
      if (env_.ccb == nullptr) [[unlikely]] return Bus::Bad;
      *bus = index == 0x80 ? env_.ccb->primary : env_.ccb->secondary;
      return Bus::Ok;
    case 0xfe:
      if (output_ == nullptr) {
        warn(kScriptWarnNoOutput);
        return Bus::None;
      }
      *bus = output_->i2c_index;
      return Bus::Ok;
    case 0xff:
      if (output_ == nullptr || env_.ccb == nullptr) {
        warn(kScriptWarnNoOutput);
        return Bus::None;
      }
      *bus = output_->i2c_upper_default ? env_.ccb->secondary : env_.ccb->primary;
      return Bus::Ok;
    default:
      return Bus::Bad;
  }
}

NvVbiosHostStatus NvVbiosScriptInterpreter::i2c(uint8_t bus, uint8_t addr8, ConstByteView out, ByteView in) {
  if (!access()) return NvVbiosHostStatus::Failed;   // no traffic while skipping
  if (env_.host == nullptr) [[unlikely]] return NvVbiosHostStatus::Unavailable;
  return env_.host->i2c_transfer(bus, static_cast<uint8_t>(addr8 >> 1), out, in);
}

NvVbiosHostStatus NvVbiosScriptInterpreter::aux_rd(uint32_t addr, uint8_t* value) {
  *value = 0;
  if (!access()) return NvVbiosHostStatus::Failed;
  if (output_ == nullptr) {
    warn(kScriptWarnNoOutput);
    return NvVbiosHostStatus::Failed;
  }
  if (env_.host == nullptr) [[unlikely]] return NvVbiosHostStatus::Unavailable;
  return env_.host->aux_read(*output_, addr, value);
}

NvVbiosHostStatus NvVbiosScriptInterpreter::aux_wr(uint32_t addr, uint8_t value) {
  if (!access()) return NvVbiosHostStatus::Failed;
  if (output_ == nullptr) {
    warn(kScriptWarnNoOutput);
    return NvVbiosHostStatus::Failed;
  }
  if (env_.host == nullptr) [[unlikely]] return NvVbiosHostStatus::Unavailable;
  return env_.host->aux_write(*output_, addr, value);
}

bool NvVbiosScriptInterpreter::host_result(NvVbiosHostStatus status, uint32_t at, bool* ok) {
  if (status == NvVbiosHostStatus::Unavailable) [[unlikely]] {
    (void)fail(NvVbiosScriptStatus::Unsupported, at);
    return false;
  }
  *ok = status == NvVbiosHostStatus::Ok;
  return true;
}

// --- Tables ------------------------------------------------------------------------------------------------------------------------------

bool NvVbiosScriptInterpreter::condition(uint8_t index, bool* met, uint32_t at) {
  if (env_.init == nullptr || !env_.init->condition_table.present) [[unlikely]] {
    (void)fail(NvVbiosScriptStatus::BadOperand, at);
    return false;
  }
  const uint64_t e = uint64_t{env_.init->condition_table.value} + 12u * index;
  uint32_t reg = 0, mask = 0, value = 0;
  if (!env_.rom->rd32(e, &reg) || !env_.rom->rd32(e + 4, &mask) || !env_.rom->rd32(e + 8, &value)) [[unlikely]] {
    (void)fail(NvVbiosScriptStatus::Truncated, at);
    return false;
  }
  *met = (rd32(reg) & mask) == value;
  return true;
}

bool NvVbiosScriptInterpreter::io_condition(uint8_t index, bool* met, uint32_t at) {
  if (env_.init == nullptr || !env_.init->io_condition_table.present) [[unlikely]] {
    (void)fail(NvVbiosScriptStatus::BadOperand, at);
    return false;
  }
  const uint64_t e = uint64_t{env_.init->io_condition_table.value} + 5u * index;
  uint16_t p = 0;
  uint8_t reg = 0, mask = 0, value = 0;
  if (!env_.rom->rd16(e, &p) || !env_.rom->rd8(e + 2, &reg) || !env_.rom->rd8(e + 3, &mask) || !env_.rom->rd8(e + 4, &value)) [[unlikely]] {
    (void)fail(NvVbiosScriptStatus::Truncated, at);
    return false;
  }
  uint8_t v = 0;
  if (!vga_rd(p, reg, &v)) [[unlikely]] {
    (void)fail(NvVbiosScriptStatus::BadOperand, at);
    return false;
  }
  *met = (v & mask) == value;
  return true;
}

bool NvVbiosScriptInterpreter::io_flag_condition(uint8_t index, bool* met, uint32_t at) {
  if (env_.init == nullptr || !env_.init->io_flag_condition_table.present) [[unlikely]] {
    (void)fail(NvVbiosScriptStatus::BadOperand, at);
    return false;
  }
  const uint64_t e = uint64_t{env_.init->io_flag_condition_table.value} + 9u * index;
  uint16_t p = 0, data = 0;
  uint8_t reg = 0, mask = 0, shift = 0, dmask = 0, value = 0;
  if (!env_.rom->rd16(e, &p) || !env_.rom->rd8(e + 2, &reg) || !env_.rom->rd8(e + 3, &mask) || !env_.rom->rd8(e + 4, &shift) ||
      !env_.rom->rd16(e + 5, &data) || !env_.rom->rd8(e + 7, &dmask) || !env_.rom->rd8(e + 8, &value)) [[unlikely]] {
    (void)fail(NvVbiosScriptStatus::Truncated, at);
    return false;
  }
  uint8_t v = 0;
  if (!vga_rd(p, reg, &v)) [[unlikely]] {
    (void)fail(NvVbiosScriptStatus::BadOperand, at);
    return false;
  }
  // A plain right shift (not the signed shift operand).
  const uint32_t selector = shift < 8 ? static_cast<uint32_t>(v & mask) >> shift : 0;
  uint8_t flag = 0;
  if (!env_.rom->rd8(uint64_t{data} + selector, &flag)) [[unlikely]] {
    (void)fail(NvVbiosScriptStatus::Truncated, at);
    return false;
  }
  *met = (flag & dmask) == value;
  return true;
}

bool NvVbiosScriptInterpreter::xlat(uint8_t index, uint8_t value, uint8_t* out, uint32_t at) {
  if (env_.init == nullptr || !env_.init->xlat_table.present) [[unlikely]] {
    (void)fail(NvVbiosScriptStatus::BadOperand, at);
    return false;
  }
  uint16_t pointer = 0;
  if (!env_.rom->rd16(uint64_t{env_.init->xlat_table.value} + 2u * index, &pointer)) [[unlikely]] {
    (void)fail(NvVbiosScriptStatus::Truncated, at);
    return false;
  }
  if (pointer == 0) [[unlikely]] {
    (void)fail(NvVbiosScriptStatus::BadOperand, at);
    return false;
  }
  if (!env_.rom->rd8(uint64_t{pointer} + value, out)) [[unlikely]] {
    (void)fail(NvVbiosScriptStatus::Truncated, at);
    return false;
  }
  return true;
}

bool NvVbiosScriptInterpreter::tmds_register(uint8_t selector, uint32_t* reg) {
  static constexpr uint32_t kFixed[4] = {0x6808b0, 0x6808b8, 0x6828b0, 0x6828b8};
  if (selector < 4) {
    *reg = kFixed[selector];
    return true;
  }
  if (selector != 0x80 && selector != 0x81) return false;
  if (output_ == nullptr) {
    warn(kScriptWarnNoOutput);
    return false;
  }
  if (output_->or_mask >= 13) return false;
  *reg = (0x6808b0 + kTmdsOrOffset[output_->or_mask]) ^ (selector == 0x81 ? 8u : 0u);
  return true;
}

// --- Helpers -----------------------------------------------------------------------------------------------------------------------------

bool NvVbiosScriptInterpreter::pll_set(bool by_type, uint32_t key, uint32_t khz, uint32_t at) {
  if (!access()) return true;
  if (env_.pll == nullptr) [[unlikely]] {
    (void)fail(NvVbiosScriptStatus::Unsupported, at);
    return false;
  }
  const NvVbiosPllStatus status = set_pll(*env_.rom, env_.pll_limits_pointer, *env_.pll, *env_.bar0, by_type, key, khz);
  if (status == NvVbiosPllStatus::Ok) return true;
  if (status == NvVbiosPllStatus::Unsupported) {
    // A PLL whose programming another document owns: the family unit's host programs it.
    const NvVbiosHostStatus host =
        env_.host != nullptr ? env_.host->program_pll(by_type, key, khz) : NvVbiosHostStatus::Unavailable;
    if (host == NvVbiosHostStatus::Ok) return true;
    (void)fail(host == NvVbiosHostStatus::Unavailable ? NvVbiosScriptStatus::Unsupported : NvVbiosScriptStatus::PllFailed, at);
    return false;
  }
  (void)fail(NvVbiosScriptStatus::PllFailed, at);
  return false;
}

bool NvVbiosScriptInterpreter::ramcfg(uint8_t* index, uint32_t at) {
  // Cached from BIOS major 0x70 (re-reading the strap there disturbs the memory controller); recomputed before.
  if (env_.bios_major >= 0x70 && ramcfg_cached_) {
    *index = ramcfg_;
    return true;
  }
  NvVbiosRamcfg r;
  const NvVbiosTableStatus status = ramcfg_index(*env_.rom, env_.memory, env_.bar0->read32(kStraps), &r);
  if (status != NvVbiosTableStatus::Ok) [[unlikely]] {
    (void)fail(status == NvVbiosTableStatus::Truncated ? NvVbiosScriptStatus::Truncated : NvVbiosScriptStatus::BadOperand, at);
    return false;
  }
  ramcfg_ = r.index;
  ramcfg_cached_ = true;
  *index = r.index;
  return true;
}

bool NvVbiosScriptInterpreter::stream_take(uint32_t mask, uint32_t width, uint32_t* value, uint32_t at) {
  uint32_t v = 0;
  for (uint32_t b = 0; b < width; ++b) {
    if ((mask >> b) & 1) continue;
    if (stream_bit_ >= kStreamBits) [[unlikely]] {
      (void)fail(NvVbiosScriptStatus::BadOperand, at);
      return false;
    }
    v |= static_cast<uint32_t>((buffer_[stream_bit_ / 8] >> (stream_bit_ % 8)) & 1) << b;
    ++stream_bit_;
  }
  *value = v;
  return true;
}

bool NvVbiosScriptInterpreter::stream_put8(uint8_t value, uint32_t at) {
  if (stream_bit_ > kStreamBits - 8) [[unlikely]] {
    (void)fail(NvVbiosScriptStatus::BadOperand, at);
    return false;
  }
  for (uint32_t b = 0; b < 8; ++b) {
    const uint8_t bit = static_cast<uint8_t>(1u << (stream_bit_ % 8));
    uint8_t& byte = buffer_[stream_bit_ / 8];
    byte = static_cast<uint8_t>(((value >> b) & 1) ? (byte | bit) : (byte & ~bit));
    ++stream_bit_;
  }
  return true;
}

bool NvVbiosScriptInterpreter::buffer_index(uint8_t offset, uint32_t bytes, uint32_t* index, uint32_t at) {
  // From the start of the buffer, or from the stream's current byte once the stream has moved.
  const uint32_t i = stream_bit_ / 8 + offset;
  if (i > kBufferBytes - bytes) [[unlikely]] {
    (void)fail(NvVbiosScriptStatus::BadOperand, at);
    return false;
  }
  *index = i;
  return true;
}

uint32_t NvVbiosScriptInterpreter::buf32(uint32_t i) const {
  return uint32_t{buffer_[i]} | uint32_t{buffer_[i + 1]} << 8 | uint32_t{buffer_[i + 2]} << 16 | uint32_t{buffer_[i + 3]} << 24;
}

void NvVbiosScriptInterpreter::set_buf32(uint32_t i, uint32_t value) {
  for (uint32_t k = 0; k < 4; ++k) buffer_[i + k] = static_cast<uint8_t>(value >> (8 * k));
}

bool NvVbiosScriptInterpreter::gpio_reset_all(uint32_t at) {
  if (!access()) return true;
  if (env_.gpio == nullptr || env_.gpio_table == nullptr) [[unlikely]] {
    (void)fail(NvVbiosScriptStatus::Unsupported, at);
    return false;
  }
  const NvVbiosGpioStatus status = env_.gpio->reset(*env_.rom, *env_.gpio_table);
  if (status == NvVbiosGpioStatus::Ok) return true;
  (void)fail(status == NvVbiosGpioStatus::Unsupported ? NvVbiosScriptStatus::Unsupported
             : status == NvVbiosGpioStatus::Truncated ? NvVbiosScriptStatus::Truncated
                                                       : NvVbiosScriptStatus::BadOperand,
             at);
  return false;
}

bool NvVbiosScriptInterpreter::gpio_reset(uint32_t list, uint8_t count, bool include, uint32_t at) {
  if (!access()) return true;
  if (env_.gpio == nullptr || env_.gpio_table == nullptr) [[unlikely]] {
    (void)fail(NvVbiosScriptStatus::Unsupported, at);
    return false;
  }
  for (uint32_t i = 0; i < env_.gpio_table->entry_count; ++i) {
    NvVbiosGpioEntry entry;
    const NvVbiosTableStatus table = read_gpio_entry(*env_.rom, *env_.gpio_table, static_cast<uint8_t>(i), &entry);
    if (table != NvVbiosTableStatus::Ok) [[unlikely]] {
      (void)fail(table == NvVbiosTableStatus::Truncated ? NvVbiosScriptStatus::Truncated : NvVbiosScriptStatus::BadOperand, at);
      return false;
    }
    if (entry.unused()) continue;
    bool listed = false;
    for (uint32_t k = 0; k < count; ++k) listed |= op8(list + k) == entry.function;
    if (listed != include) continue;
    const NvVbiosGpioStatus status = env_.gpio->reset_entry(env_.gpio_table->version, entry);
    if (status != NvVbiosGpioStatus::Ok) [[unlikely]] {
      (void)fail(status == NvVbiosGpioStatus::Unsupported ? NvVbiosScriptStatus::Unsupported : NvVbiosScriptStatus::BadOperand, at);
      return false;
    }
  }
  return true;
}

bool NvVbiosScriptInterpreter::nested(uint32_t address, uint32_t at, bool keep_flag) {
  if (address == 0) return true;
  if (nesting_ >= kMaxNesting) [[unlikely]] {
    (void)fail(NvVbiosScriptStatus::TooDeep, at);
    return false;
  }
  // SUB and SUB_DIRECT save the condition flag and restore it afterwards (the VBIOS engine's behaviour, section 1).
  const uint8_t saved = execute_;
  ++nesting_;
  const End end = exec(address);
  --nesting_;
  if (!keep_flag) execute_ = saved;
  return end != End::Error;
}

void NvVbiosScriptInterpreter::vga_enable_sequence() {
  if (!access()) return;
  driver::IRegisterSpace& r = *env_.bar0;
  r.write32(0x614100, (r.read32(0x614100) & ~0xf0800000u) | 0x00800000u);
  r.write32(0x00e18c, r.read32(0x00e18c) | 0x00020000u);
  r.write32(0x614900, (r.read32(0x614900) & ~0xf0800000u) | 0x00800000u);
  r.write32(kPmcEnable, r.read32(kPmcEnable) & ~0x40000000u);
  env_.time->delay_us(10000);
  r.write32(0x00e18c, r.read32(0x00e18c) & ~0x00020000u);
  r.write32(kPmcEnable, r.read32(kPmcEnable) | 0x40000000u);
  r.write32(0x614100, 0x00800018);
  r.write32(0x614900, 0x00800018);
  env_.time->delay_us(10000);
  r.write32(0x614100, 0x10000018);
  r.write32(0x614900, 0x10000018);
}

bool NvVbiosScriptInterpreter::wait_until(uint64_t timeout_us, uint64_t interval_us, bool* met, uint32_t at,
                                          bool (NvVbiosScriptInterpreter::*test)(uint32_t, bool*, uint32_t), uint32_t argument) {
  const uint64_t begin = env_.time->now_us();
  for (;;) {
    if (!(this->*test)(argument, met, at)) [[unlikely]] return false;
    if (*met) return true;
    if (env_.time->now_us() - begin >= timeout_us) return true;
    env_.time->delay_us(interval_us);
  }
}

bool NvVbiosScriptInterpreter::test_io_condition(uint32_t index, bool* met, uint32_t at) {
  // POLL (0x55): an entry whose index byte is 0xff reads the port directly.
  if (env_.init != nullptr && env_.init->io_condition_table.present) {
    const uint64_t e = uint64_t{env_.init->io_condition_table.value} + 5u * index;
    uint16_t p = 0;
    uint8_t reg = 0, mask = 0, value = 0;
    if (env_.rom->rd16(e, &p) && env_.rom->rd8(e + 2, &reg) && env_.rom->rd8(e + 3, &mask) && env_.rom->rd8(e + 4, &value) && reg == 0xff) {
      uint8_t v = 0;
      if (!port_rd(p, &v)) [[unlikely]] {
        (void)fail(NvVbiosScriptStatus::BadOperand, at);
        return false;
      }
      *met = (v & mask) == value;
      return true;
    }
  }
  return io_condition(static_cast<uint8_t>(index), met, at);
}

bool NvVbiosScriptInterpreter::test_poll_i2c(uint32_t at, bool* met, uint32_t) {   // (`at` passed as the argument too)
  uint8_t bus = 0;
  const Bus b = i2c_bus(op8(at + 1), &bus);
  if (b == Bus::Bad) [[unlikely]] {
    (void)fail(NvVbiosScriptStatus::BadOperand, at);
    return false;
  }
  *met = true;   // without a bus (0xfe / 0xff and no output) the opcode does nothing
  if (b == Bus::None) return true;
  *met = false;
  const uint8_t reg = op8(at + 3);
  uint8_t value = 0;
  bool ok = false;
  if (!host_result(i2c(bus, op8(at + 2), ConstByteView(&reg, 1), ByteView(&value, 1)), at, &ok)) [[unlikely]] return false;
  if (!ok) {
    // A failed read ends the poll: report "met" so that the caller does not wait, and set the flag here.
    set_false();
    *met = true;
    return true;
  }
  *met = (value & op8(at + 4)) == op8(at + 5);
  return true;
}

bool NvVbiosScriptInterpreter::test_poll_dpcd(uint32_t at, bool* met, uint32_t) {
  uint8_t value = 0;
  bool ok = false;
  if (!host_result(aux_rd(op32(at + 1), &value), at, &ok)) [[unlikely]] return false;
  if (!ok) {
    set_false();
    *met = true;
    return true;
  }
  *met = (value & op8(at + 5)) == op8(at + 6);
  return true;
}

// CONFIGURE_MEM / CONFIGURE_CLK / CONFIGURE_PREINIT (0x66 - 0x68): BIOS major 2 and below; later versions end the script.
NvVbiosScriptInterpreter::End NvVbiosScriptInterpreter::configure_memory(uint32_t at, uint8_t op) {
  if (env_.bios_major > 2) return End::Done;
  if (!running()) return End::Continue;
  force_on();
  End end = End::Continue;
  if (op == 0x68) {
    const uint32_t s = rd32(kStraps);
    if (!vga_wr(0x3d4, 0x3c, static_cast<uint8_t>(((s << 2) & 0xf0) | ((s & 0x40) >> 6)))) [[unlikely]] end = fail(NvVbiosScriptStatus::BadOperand, at);
    force_off();
    return end;
  }
  const NvVbiosBmpInfo* bmp = env_.bmp != nullptr ? &env_.bmp->info() : nullptr;
  if (bmp == nullptr || !bmp->memory_init_table.present) [[unlikely]] {
    force_off();
    return fail(NvVbiosScriptStatus::BadOperand, at);
  }
  uint8_t cr3c = 0;
  if (!vga_rd(0x3d4, 0x3c, &cr3c)) [[unlikely]] {
    force_off();
    return fail(NvVbiosScriptStatus::BadOperand, at);
  }
  const uint64_t m = uint64_t{bmp->memory_init_table.value} + uint64_t{static_cast<uint32_t>(cr3c >> 4)} * 66;
  uint8_t flags = 0;
  uint16_t mpll = 0, nvpll = 0;
  if (!env_.rom->rd8(m, &flags) || !env_.rom->rd16(m + 2, &mpll) || !env_.rom->rd16(m + 4, &nvpll)) [[unlikely]] {
    force_off();
    return fail(NvVbiosScriptStatus::Truncated, at);
  }
  const bool ddr = (flags & 1) != 0;
  if (op == 0x67) {
    const bool ok = pll_set(false, 0x680500, uint32_t{nvpll} * 10, at) && pll_set(false, 0x680504, uint32_t{mpll} * 10 * (ddr ? 2u : 1u), at);
    force_off();
    return ok ? End::Continue : End::Error;
  }
  const NvVbiosBmpField<uint16_t>& sequence = ddr ? bmp->ddr_sequence_table : bmp->sdr_sequence_table;
  if (!sequence.present) [[unlikely]] {
    force_off();
    return fail(NvVbiosScriptStatus::BadOperand, at);
  }
  uint8_t sr01 = 0;
  if (!vga_rd(0x3c4, 0x01, &sr01) || !vga_wr(0x3c4, 0x01, static_cast<uint8_t>(sr01 | 0x20))) [[unlikely]] {
    force_off();
    return fail(NvVbiosScriptStatus::BadOperand, at);
  }
  // The record holds 6 header bytes and 15 data words (66 bytes): more data registers than that would read the next record.
  uint32_t words = 0;
  for (uint64_t s = sequence.value;; s += 4) {
    uint32_t reg = 0;
    if (!env_.rom->rd32(s, &reg)) [[unlikely]] {
      end = fail(NvVbiosScriptStatus::Truncated, at);
      break;
    }
    if (reg == 0xffffffffu) break;
    if (reg == 0x10021c || reg == 0x1002d0 || reg == 0x1002d4) {
      wr32(reg, 1);
      continue;
    }
    if (words >= 15) [[unlikely]] {
      end = fail(NvVbiosScriptStatus::BadOperand, at);
      break;
    }
    uint32_t data = 0;
    if (!env_.rom->rd32(m + 6 + 4u * words, &data)) [[unlikely]] {
      end = fail(NvVbiosScriptStatus::Truncated, at);
      break;
    }
    ++words;
    if (data != 0xffffffffu) wr32(reg, data);
  }
  force_off();
  return end;
}

// --- Data buffer opcodes (section 5) -----------------------------------------------------------------------------------------------------

NvVbiosScriptInterpreter::End NvVbiosScriptInterpreter::op_buffer(uint8_t op, uint32_t at) {
  uint32_t i = 0, v = 0;
  uint8_t cr = 0, b = 0;
  switch (op) {
    case 0x10:   // NV_REG_STREAM
      if (!stream_take(op32(at + 5), 32, &v, at)) return End::Error;
      mask32(op32(at + 1), op32(at + 5), v);
      return End::Continue;
    case 0x11:   // ZM_REG_STREAM
      if (!stream_take(0, 32, &v, at)) return End::Error;
      wr32(op32(at + 1), v);
      return End::Continue;
    case 0x12:
    case 0x13:   // SETBITS / RESETBITS_NV_REG_STREAM
      if (!stream_take(0, 32, &v, at)) return End::Error;
      wr32(op32(at + 1), op == 0x12 ? (rd32(op32(at + 1)) | v) : (rd32(op32(at + 1)) & ~v));
      return End::Continue;
    case 0x14:   // CRTC_STREAM
      if (!stream_take(op8(at + 2), 8, &v, at)) return End::Error;
      if (!vga_rd(0x3d4, op8(at + 1), &cr) || !vga_wr(0x3d4, op8(at + 1), static_cast<uint8_t>((cr & op8(at + 2)) | v))) [[unlikely]]
        return fail(NvVbiosScriptStatus::BadOperand, at);
      return End::Continue;
    case 0x15:   // INDEX_IO_STREAM
      if (!stream_take(op8(at + 4), 8, &v, at)) return End::Error;
      if (!vga_rd(op16(at + 1), op8(at + 3), &cr) || !vga_wr(op16(at + 1), op8(at + 3), static_cast<uint8_t>((cr & op8(at + 4)) | v)))
          [[unlikely]]
        return fail(NvVbiosScriptStatus::BadOperand, at);
      return End::Continue;
    case 0x16:   // ZM_CRTC_STREAM
      if (!stream_take(0, 8, &v, at)) return End::Error;
      if (!vga_wr(0x3d4, op8(at + 1), static_cast<uint8_t>(v))) [[unlikely]] return fail(NvVbiosScriptStatus::BadOperand, at);
      return End::Continue;
    case 0x18:
    case 0x19:   // SETBITS / RESETBITS_CRTC_STREAM
      if (!stream_take(0, 8, &v, at)) return End::Error;
      if (!vga_rd(0x3d4, op8(at + 1), &cr) ||
          !vga_wr(0x3d4, op8(at + 1), static_cast<uint8_t>(op == 0x18 ? (cr | v) : (cr & ~v)))) [[unlikely]]
        return fail(NvVbiosScriptStatus::BadOperand, at);
      return End::Continue;
    case 0x1a:   // IO_STREAM
      if (!stream_take(op8(at + 3), 8, &v, at)) return End::Error;
      if (!port_rd(op16(at + 1), &b) || !port_wr(op16(at + 1), static_cast<uint8_t>((b & op8(at + 3)) | v))) [[unlikely]]
        return fail(NvVbiosScriptStatus::BadOperand, at);
      return End::Continue;
    case 0x1b: {   // CRTC_READ_SPAN_STREAM: ignores the flag (the reads are forced while running)
      const uint8_t index = op8(at + 1), count = op8(at + 2);
      for (uint32_t k = 0; k < count; ++k) {
        cr = 0;
        if (running()) {
          force_on();
          const bool ok = vga_rd(0x3d4, static_cast<uint8_t>(index + k), &cr);
          force_off();
          if (!ok) [[unlikely]] return fail(NvVbiosScriptStatus::BadOperand, at);
        }
        if (!stream_put8(cr, at)) return End::Error;
      }
      return End::Continue;
    }
    case 0x1c: {   // SKIP_STREAM
      const int32_t moved = static_cast<int32_t>(stream_bit_) + static_cast<int8_t>(op8(at + 1));
      if (moved < 0 || moved > static_cast<int32_t>(kStreamBits)) [[unlikely]] return fail(NvVbiosScriptStatus::BadOperand, at);
      stream_bit_ = static_cast<uint32_t>(moved);
      return End::Continue;
    }
    case 0x1d: {   // CRTC_SPAN_STREAM
      const uint8_t index = op8(at + 1), count = op8(at + 2);
      for (uint32_t k = 0; k < count; ++k) {
        if (!stream_take(0, 8, &v, at)) return End::Error;
        if (!vga_wr(0x3d4, static_cast<uint8_t>(index + k), static_cast<uint8_t>(v))) [[unlikely]]
          return fail(NvVbiosScriptStatus::BadOperand, at);
      }
      return End::Continue;
    }
    case 0x1e:   // DISPLAY_METHOD_STREAM: never in the scripts a driver sees (section 5); the method encoding is not given
      if (!stream_take(0, 32, &v, at)) return End::Error;
      return access() ? fail(NvVbiosScriptStatus::Unsupported, at) : End::Continue;
    case 0x20:   // NV_REG_UNCOUPLED
      if (!buffer_index(op8(at + 9), 4, &i, at)) return End::Error;
      mask32(op32(at + 1), op32(at + 5), buf32(i));
      return End::Continue;
    case 0x21:
    case 0x22:
    case 0x23:   // ZM / SETBITS / RESETBITS_NV_REG_UNCOUPLED
      if (!buffer_index(op8(at + 5), 4, &i, at)) return End::Error;
      v = buf32(i);
      wr32(op32(at + 1), op == 0x21 ? v : op == 0x22 ? (rd32(op32(at + 1)) | v) : (rd32(op32(at + 1)) & ~v));
      return End::Continue;
    case 0x24:   // CRTC_UNCOUPLED
      if (!buffer_index(op8(at + 3), 1, &i, at)) return End::Error;
      if (!vga_rd(0x3d4, op8(at + 1), &cr) || !vga_wr(0x3d4, op8(at + 1), static_cast<uint8_t>((cr & op8(at + 2)) | buffer_[i])))
          [[unlikely]]
        return fail(NvVbiosScriptStatus::BadOperand, at);
      return End::Continue;
    case 0x25:   // INDEX_IO_UNCOUPLED
      if (!buffer_index(op8(at + 5), 1, &i, at)) return End::Error;
      if (!vga_rd(op16(at + 1), op8(at + 3), &cr) ||
          !vga_wr(op16(at + 1), op8(at + 3), static_cast<uint8_t>((cr & op8(at + 4)) | buffer_[i]))) [[unlikely]]
        return fail(NvVbiosScriptStatus::BadOperand, at);
      return End::Continue;
    case 0x26:
    case 0x28:
    case 0x29:   // ZM / SETBITS / RESETBITS_CRTC_UNCOUPLED
      if (!buffer_index(op8(at + 2), 1, &i, at)) return End::Error;
      b = buffer_[i];
      if (op != 0x26 && !vga_rd(0x3d4, op8(at + 1), &cr)) [[unlikely]] return fail(NvVbiosScriptStatus::BadOperand, at);
      if (!vga_wr(0x3d4, op8(at + 1), static_cast<uint8_t>(op == 0x26 ? b : op == 0x28 ? (cr | b) : (cr & ~b)))) [[unlikely]]
        return fail(NvVbiosScriptStatus::BadOperand, at);
      return End::Continue;
    case 0x2c:   // NV_REG_READ: ignores the flag
      if (!buffer_index(op8(at + 5), 4, &i, at)) return End::Error;
      if (running()) {
        force_on();
        set_buf32(i, rd32(op32(at + 1)));
        force_off();
      }
      return End::Continue;
    case 0x2d:   // CRTC_READ: ignores the flag
      if (!buffer_index(op8(at + 2), 1, &i, at)) return End::Error;
      if (running()) {
        force_on();
        const bool ok = vga_rd(0x3d4, op8(at + 1), &buffer_[i]);
        force_off();
        if (!ok) [[unlikely]] return fail(NvVbiosScriptStatus::BadOperand, at);
      }
      return End::Continue;
    case 0x2e:   // DISPLAY_METHOD_UNCOUPLED
      return access() ? fail(NvVbiosScriptStatus::Unsupported, at) : End::Continue;
    case 0x7b:
    case 0x7c:
    case 0x7d:   // AND / OR / XOR on buf32
      if (!buffer_index(op8(at + 5), 4, &i, at)) return End::Error;
      if (access()) {
        v = op32(at + 1);
        set_buf32(i, op == 0x7b ? (buf32(i) & v) : op == 0x7c ? (buf32(i) | v) : (buf32(i) ^ v));
      }
      return End::Continue;
    case 0x7e:   // SHIFT on buf32
      if (!buffer_index(op8(at + 2), 4, &i, at)) return End::Error;
      if (access()) set_buf32(i, signed_shift(buf32(i), static_cast<int8_t>(op8(at + 1))));
      return End::Continue;
    case 0x7f:
    case 0x80:
    case 0x81:   // AND_BYTE / OR_BYTE / XOR_BYTE
      if (!buffer_index(op8(at + 2), 1, &i, at)) return End::Error;
      if (access()) {
        b = op8(at + 1);
        buffer_[i] = static_cast<uint8_t>(op == 0x7f ? (buffer_[i] & b) : op == 0x80 ? (buffer_[i] | b) : (buffer_[i] ^ b));
      }
      return End::Continue;
    case 0x82:   // SHIFT_BYTE
      if (!buffer_index(op8(at + 2), 1, &i, at)) return End::Error;
      if (access()) buffer_[i] = static_cast<uint8_t>(signed_shift(buffer_[i], static_cast<int8_t>(op8(at + 1))));
      return End::Continue;
    default:
      return fail(NvVbiosScriptStatus::UnknownOpcode, at);
  }
}

// --- Opcodes of section 3 ----------------------------------------------------------------------------------------------------------------

NvVbiosScriptInterpreter::End NvVbiosScriptInterpreter::op_core(uint8_t op, uint32_t at, uint32_t* offset) {
  uint8_t cr = 0, bus = 0;
  bool met = false, ok = false;
  switch (op) {
    case 0x32:
    case 0x4a: {   // IO_RESTRICT_PROG / IO_RESTRICT_PLL2
      const uint8_t count = op8(at + 6), shift = op8(at + 5);
      if (!vga_rd(op16(at + 1), op8(at + 3), &cr)) [[unlikely]] return fail(NvVbiosScriptStatus::BadOperand, at);
      const uint32_t sel = shift < 8 ? static_cast<uint32_t>(cr & op8(at + 4)) >> shift : 0;
      if (sel >= count) {
        if (access()) warn(kScriptWarnSelectorRange);
        return End::Continue;
      }
      const uint32_t value = op32(at + 11 + 4 * sel);
      if (op == 0x32) wr32(op32(at + 7), value);
      else if (!pll_set(false, op32(at + 7), value, at)) return End::Error;
      return End::Continue;
    }
    case 0x33: {   // REPEAT
      const uint8_t count = op8(at + 1);
      if (count == 0) return End::Continue;   // the body then runs once at this level (section 3)
      if (nesting_ >= kMaxNesting) [[unlikely]] return fail(NvVbiosScriptStatus::TooDeep, at);
      const uint32_t body = at + 2, saved = repend_;
      repend_ = body;
      ++repeat_depth_;
      ++nesting_;
      End end = End::Continue;
      for (uint32_t k = 0; k < count && (end == End::Continue || end == End::EndRepeat); ++k) end = exec(body);
      --nesting_;
      --repeat_depth_;
      // DONE (or a script end) inside the body ends the whole script; an error is passed up.
      if (end == End::Error || end == End::Done) return end;
      *offset = repend_;
      repend_ = saved;
      return End::Continue;
    }
    case 0x34: {   // IO_RESTRICT_PLL
      const bool spec = env_.reading_0x34 == NvVbiosOpReading::Specification;
      const uint8_t shift = op8(at + 5), count = op8(at + 7);
      const int8_t iofc = static_cast<int8_t>(op8(at + 6));
      const uint32_t reg = spec ? op16(at + 8) : op32(at + 8), values = at + (spec ? 10 : 12);
      if (!vga_rd(op16(at + 1), op8(at + 3), &cr)) [[unlikely]] return fail(NvVbiosScriptStatus::BadOperand, at);
      const uint32_t sel = shift < 8 ? static_cast<uint32_t>(cr & op8(at + 4)) >> shift : 0;
      if (sel >= count) {
        if (access()) warn(kScriptWarnSelectorRange);
        return End::Continue;
      }
      uint32_t khz = uint32_t{op16(values + 2 * sel)} * 10;
      if (iofc > 0) {
        if (!io_flag_condition(static_cast<uint8_t>(iofc), &met, at)) return End::Error;
        if (met) khz *= 2;
      }
      if (spec && reg == 0) return End::Continue;   // the specification: a register of 0 is not programmed
      return pll_set(false, reg, khz, at) ? End::Continue : End::Error;
    }
    case 0x36:   // END_REPEAT
      if (repeat_depth_ == 0) return End::Continue;
      repend_ = *offset;
      return End::EndRepeat;
    case 0x37: {   // COPY
      const uint32_t value = shift_operand(rd32(op32(at + 1)), op8(at + 5)) & op8(at + 6);
      if (!vga_rd(op16(at + 7), op8(at + 9), &cr) ||
          !vga_wr(op16(at + 7), op8(at + 9), static_cast<uint8_t>((cr & op8(at + 10)) | value))) [[unlikely]]
        return fail(NvVbiosScriptStatus::BadOperand, at);
      return End::Continue;
    }
    case 0x38:   // NOT
      execute_ ^= 0x02;
      return End::Continue;
    case 0x39:   // IO_FLAG_CONDITION
      if (!io_flag_condition(op8(at + 1), &met, at)) return End::Error;
      if (!met) set_false();
      return End::Continue;
    case 0x3a: {   // GENERIC_CONDITION
      const uint8_t id = op8(at + 1);
      switch (id) {
        case 0: {   // INT_DP
          if (output_ == nullptr || env_.connectors == nullptr) {
            warn(kScriptWarnNoOutput);
            return End::Continue;
          }
          NvVbiosConnector connector;
          const NvVbiosTableStatus s = read_connector(*env_.rom, *env_.connectors, output_->connector, &connector);
          if (s == NvVbiosTableStatus::Truncated) [[unlikely]] return fail(NvVbiosScriptStatus::Truncated, at);
          if (s != NvVbiosTableStatus::Ok || connector.type != kConnectorEdp) set_false();
          return End::Continue;
        }
        case 1:
        case 2: {   // USE_SPPLL0 / USE_SPPLL1
          if (output_ == nullptr || env_.dp_table == nullptr) return End::Continue;
          NvVbiosDpOutput dp;
          const uint16_t hashm = static_cast<uint16_t>(output_->or_mask | (output_->link << 6));
          const NvVbiosTableStatus s = find_dp_output(*env_.rom, *env_.dp_table, output_->hasht(), hashm, NvVbiosKeyMatch::ModeSet, &dp);
          if (s == NvVbiosTableStatus::Truncated) [[unlikely]] return fail(NvVbiosScriptStatus::Truncated, at);
          if (s == NvVbiosTableStatus::Ok && !(id == 1 ? dp.sppll0() : dp.sppll1())) set_false();
          return End::Continue;
        }
        case 5: {   // ASSR_SUPPORT: DPCD 0x00d bit 0
          uint8_t value = 0;
          if (!host_result(aux_rd(0x00d, &value), at, &ok)) return End::Error;
          if (!ok || (value & 1) == 0) set_false();
          return End::Continue;
        }
        case 6:   // FINISH_VCO_CAL_IN_DEVINIT
          if (!env_.finish_vco_calibration) set_false();
          return End::Continue;
        case 7:   // NO_PANEL_SEQ_DELAYS
          if (!env_.panel_keeps_power) set_false();
          return End::Continue;
        default:   // 3, 4, 0xff and unknown ids: the data block is stepped over, the flag unchanged
          return End::Continue;
      }
    }
    case 0x3b:
    case 0x3c: {   // IO_MASK_OR / IO_OR
      if (or_ < 0) warn(kScriptWarnNoOr);
      const uint8_t bit = static_cast<uint8_t>(1u << ((or_ < 0 ? 0 : or_) & 7));
      if (!vga_rd(0x3d4, op8(at + 1), &cr) ||
          !vga_wr(0x3d4, op8(at + 1), static_cast<uint8_t>(op == 0x3b ? (cr & ~bit) : (cr | bit)))) [[unlikely]]
        return fail(NvVbiosScriptStatus::BadOperand, at);
      return End::Continue;
    }
    case 0x47:   // ANDN_REG
      wr32(op32(at + 1), rd32(op32(at + 1)) & ~op32(at + 5));
      return End::Continue;
    case 0x48:   // OR_REG
      wr32(op32(at + 1), rd32(op32(at + 1)) | op32(at + 5));
      return End::Continue;
    case 0x49: {   // INDEX_ADDRESS_LATCHED
      const uint32_t creg = op32(at + 1), dreg = op32(at + 5), mask = op32(at + 9), data = op32(at + 13);
      const uint8_t count = op8(at + 17);
      for (uint32_t k = 0; k < count; ++k) {
        wr32(dreg, op8(at + 18 + 2 * k + 1));
        wr32(creg, (rd32(creg) & mask) | data | op8(at + 18 + 2 * k));
      }
      return End::Continue;
    }
    case 0x4b:   // PLL2
      return pll_set(false, op32(at + 1), op32(at + 5), at) ? End::Continue : End::Error;
    case 0x4c:
    case 0x4d:
    case 0x4e: {   // I2C_BYTE / ZM_I2C_BYTE / ZM_I2C
      const Bus b = i2c_bus(op8(at + 1), &bus);
      if (b == Bus::Bad) [[unlikely]] return fail(NvVbiosScriptStatus::BadOperand, at);
      if (b == Bus::None || !access()) return End::Continue;
      const uint8_t addr = op8(at + 2), count = op8(at + 3);
      if (op == 0x4e) {
        uint8_t data[255];
        for (uint32_t k = 0; k < count; ++k) data[k] = op8(at + 4 + k);
        if (!host_result(i2c(bus, addr, ConstByteView(data, count), ByteView()), at, &ok)) return End::Error;
        return End::Continue;
      }
      const uint32_t element = op == 0x4c ? 3 : 2;
      for (uint32_t k = 0; k < count; ++k) {
        const uint32_t e = at + 4 + element * k;
        uint8_t msg[2] = {op8(e), op8(e + element - 1)};
        if (op == 0x4c) {
          uint8_t value = 0;
          if (!host_result(i2c(bus, addr, ConstByteView(msg, 1), ByteView(&value, 1)), at, &ok)) return End::Error;
          if (!ok) continue;   // a failed read skips the triplet
          msg[1] = static_cast<uint8_t>((value & op8(e + 1)) | op8(e + 2));
        }
        if (!host_result(i2c(bus, addr, ConstByteView(msg, 2), ByteView()), at, &ok)) return End::Error;
      }
      return End::Continue;
    }
    case 0x4f: {   // TMDS
      uint32_t c = 0;
      if (!tmds_register(op8(at + 1), &c)) return End::Continue;
      const uint8_t index = op8(at + 2);
      wr32(c, uint32_t{index} | 0x10000);
      wr32(c + 4, op8(at + 4) | (rd32(c + 4) & op8(at + 3)));
      wr32(c, index);
      return End::Continue;
    }
    case 0x50: {   // ZM_TMDS_GROUP
      uint32_t c = 0;
      if (!tmds_register(op8(at + 1), &c)) return End::Continue;
      const uint8_t count = op8(at + 2);
      for (uint32_t k = 0; k < count; ++k) {
        wr32(c + 4, op8(at + 3 + 2 * k + 1));
        wr32(c, op8(at + 3 + 2 * k));
      }
      return End::Continue;
    }
    case 0x51: {   // CR_INDEX_ADDRESS_LATCHED
      const uint8_t addr0 = op8(at + 1), addr1 = op8(at + 2), base = op8(at + 3), count = op8(at + 4);
      uint8_t saved = 0;
      if (!vga_rd(0x3d4, addr0, &saved)) [[unlikely]] return fail(NvVbiosScriptStatus::BadOperand, at);
      for (uint32_t k = 0; k < count; ++k) {
        if (!vga_wr(0x3d4, addr0, static_cast<uint8_t>(base + k)) || !vga_wr(0x3d4, addr1, op8(at + 5 + k))) [[unlikely]]
          return fail(NvVbiosScriptStatus::BadOperand, at);
      }
      if (!vga_wr(0x3d4, addr0, saved)) [[unlikely]] return fail(NvVbiosScriptStatus::BadOperand, at);
      return End::Continue;
    }
    case 0x52:   // CR
      if (!vga_rd(0x3d4, op8(at + 1), &cr) || !vga_wr(0x3d4, op8(at + 1), static_cast<uint8_t>((cr & op8(at + 2)) | op8(at + 3))))
          [[unlikely]]
        return fail(NvVbiosScriptStatus::BadOperand, at);
      return End::Continue;
    case 0x53:   // ZM_CR
      if (!vga_wr(0x3d4, op8(at + 1), op8(at + 2))) [[unlikely]] return fail(NvVbiosScriptStatus::BadOperand, at);
      return End::Continue;
    case 0x54: {   // ZM_CR_GROUP
      const uint8_t count = op8(at + 1);
      for (uint32_t k = 0; k < count; ++k)
        if (!vga_wr(0x3d4, op8(at + 2 + 2 * k), op8(at + 3 + 2 * k))) [[unlikely]] return fail(NvVbiosScriptStatus::BadOperand, at);
      return End::Continue;
    }
    case 0x56:   // CONDITION_TIME (POLL_NV): up to timeout x 100 ms
      if (!access()) return End::Continue;
      if (!wait_until(uint64_t{op8(at + 2)} * 100000, 1000, &met, at, &NvVbiosScriptInterpreter::test_condition, op8(at + 1)))
        return End::Error;
      if (!met) set_false();
      return End::Continue;
    case 0x57:   // LTIME
      if (access()) env_.time->delay_us(uint64_t{op16(at + 1)} * 1000);
      return End::Continue;
    case 0x58: {   // ZM_REG_SEQUENCE
      const uint32_t base = op32(at + 1);
      const uint8_t count = op8(at + 5);
      for (uint32_t k = 0; k < count; ++k) wr32(base + 4 * k, op32(at + 6 + 4 * k));
      return End::Continue;
    }
    case 0x59:
      if (env_.reading_0x59 == NvVbiosOpReading::Mainline)   // PLL_INDIRECT: the ROM word is in MHz
        return pll_set(false, op32(at + 1), uint32_t{op16(op16(at + 5))} * 1000, at) ? End::Continue : End::Error;
      {   // IO_RESTRICT_PROG_WM
        const uint8_t shift = op8(at + 5), count = op8(at + 6);
        const uint32_t reg = op32(at + 7);
        if (!vga_rd(op16(at + 1), op8(at + 3), &cr)) [[unlikely]] return fail(NvVbiosScriptStatus::BadOperand, at);
        const uint32_t sel = shift < 8 ? static_cast<uint32_t>(cr & op8(at + 4)) >> shift : 0;
        if (sel >= count) {
          if (access()) warn(kScriptWarnSelectorRange);
          return End::Continue;
        }
        if (reg != 0) mask32(reg, op32(at + 11), op32(at + 15 + 4 * sel));
        return End::Continue;
      }
    case 0x5a: {   // ZM_REG_INDIRECT or POLL_I2C (section 3 "0x5a")
      const uint8_t index = op8(at + 1);
      const bool bus_valid = (env_.ccb != nullptr && index < env_.ccb->entry_count) || index == 0x80 || index == 0x81 || index == 0xfe ||
                             index == 0xff;
      uint32_t data = 0;
      const bool points_into_image = env_.rom->rd32(op16(at + 5), &data);
      if (!(bus_valid && !points_into_image)) {
        ++result_.zm_reg_indirect;
        wr32(op32(at + 1), data);
        return End::Continue;
      }
      ++result_.poll_i2c;
      if (!access()) return End::Continue;
      if (!wait_until(uint64_t{op8(at + 6)} * 10000, 1000, &met, at, &NvVbiosScriptInterpreter::test_poll_i2c, at)) return End::Error;
      if (!met) set_false();
      return End::Continue;
    }
    case 0x5b:   // SUB_DIRECT
      if (!access()) return End::Continue;
      return nested(op16(at + 1), at, false) ? End::Continue : End::Error;
    case 0x5c:   // JUMP
      if (access()) *offset = op16(at + 1);
      return End::Continue;
    case 0x5e: {   // I2C_IF (I2C_CONDITION): the address is shifted like every other I2C opcode
      const Bus b = i2c_bus(op8(at + 1), &bus);
      if (b == Bus::Bad) [[unlikely]] return fail(NvVbiosScriptStatus::BadOperand, at);
      if (!access()) return End::Continue;   // already "skip": no traffic, and the result could only set it again
      if (b == Bus::None) return End::Continue;   // no output for bus 0xfe / 0xff: the opcode does nothing
      const uint8_t reg = op8(at + 3);
      uint8_t value = 0;
      if (!host_result(i2c(bus, op8(at + 2), ConstByteView(&reg, 1), ByteView(&value, 1)), at, &ok)) return End::Error;
      if (!ok || (value & op8(at + 4)) != op8(at + 5)) set_false();
      return End::Continue;
    }
    case 0x5f: {   // COPY_NV_REG
      const uint32_t value = (shift_operand(rd32(op32(at + 1)), op8(at + 5)) & op32(at + 6)) ^ op32(at + 10);
      mask32(op32(at + 14), op32(at + 18), value);
      return End::Continue;
    }
    case 0x62:   // ZM_INDEX_IO
      if (!vga_wr(op16(at + 1), op8(at + 3), op8(at + 4))) [[unlikely]] return fail(NvVbiosScriptStatus::BadOperand, at);
      return End::Continue;
    case 0x63: {   // COMPUTE_MEM (forced)
      if (!running()) return End::Continue;
      if (memory_sequence(env_.chipset) == NvVbiosMemorySequence::None) return End::Continue;
      INvVbiosFramebuffer* fb = env_.host != nullptr ? env_.host->framebuffer() : nullptr;
      if (fb == nullptr) [[unlikely]] return fail(NvVbiosScriptStatus::Unsupported, at);
      const NvVbiosMemoryStatus s = size_memory(*env_.bar0, *env_.vga, *fb, env_.chipset, env_.rom, env_.bmp);
      if (s != NvVbiosMemoryStatus::Done && s != NvVbiosMemoryStatus::NothingToDo) [[unlikely]]
        return fail(NvVbiosScriptStatus::MemoryFailed, at);
      return End::Continue;
    }
    case 0x65: {   // RESET (forced)
      if (!running()) return End::Continue;
      force_on();
      const uint32_t save = rd32(kPciShadow4c);
      wr32(kPciShadow4c, save & ~0xf00u);
      wr32(op32(at + 1), op32(at + 5));
      env_.time->delay_us(10);
      wr32(op32(at + 1), op32(at + 9));
      wr32(kPciShadow4c, save);
      wr32(kPciShadow50, rd32(kPciShadow50) & ~1u);
      force_off();
      return End::Continue;
    }
    case 0x66:
    case 0x67:
    case 0x68:
      return configure_memory(at, op);
    case 0x69: {   // IO
      const uint16_t p = op16(at + 1);
      const uint8_t mask = op8(at + 3), data = op8(at + 4);
      if (env_.chipset >= 0x50 && p == 0x3c3 && data == 1 && env_.nv50_vga_enable_sequence) vga_enable_sequence();
      uint8_t value = 0;
      if (!port_rd(p, &value) || !port_wr(p, static_cast<uint8_t>((value & mask) | data))) [[unlikely]]
        return fail(NvVbiosScriptStatus::BadOperand, at);
      return End::Continue;
    }
    case 0x6b: {   // SUB
      uint16_t address = 0;
      if (!access() || !script_address(op8(at + 1), &address)) return End::Continue;
      return nested(address, at, false) ? End::Continue : End::Error;
    }
    case 0x6d:   // RAM_CONDITION
      if ((rd32(kPfbBoot) & op8(at + 1)) != op8(at + 2)) set_false();
      return End::Continue;
    case 0x6e:   // NV_REG
      mask32(op32(at + 1), op32(at + 5), op32(at + 9));
      return End::Continue;
    case 0x6f: {   // MACRO (the specification's index table)
      if (!access()) return End::Continue;
      if (env_.init == nullptr || !env_.init->macro_index_table.present || !env_.init->macro_table.present) [[unlikely]]
        return fail(NvVbiosScriptStatus::BadOperand, at);
      const uint64_t entry = uint64_t{env_.init->macro_index_table.value} + 2u * op8(at + 1);
      uint8_t first = 0, count = 0;
      if (!env_.rom->rd8(entry, &first) || !env_.rom->rd8(entry + 1, &count)) [[unlikely]] return fail(NvVbiosScriptStatus::Truncated, at);
      for (uint32_t k = 0; k < count; ++k) {
        const uint64_t m = uint64_t{env_.init->macro_table.value} + 8u * (uint32_t{first} + k);
        uint32_t reg = 0, data = 0;
        if (!env_.rom->rd32(m, &reg) || !env_.rom->rd32(m + 4, &data)) [[unlikely]] return fail(NvVbiosScriptStatus::Truncated, at);
        wr32(reg, data);
      }
      return End::Continue;
    }
    case 0x71:   // DONE
      return End::Done;
    case 0x72:   // RESUME
      execute_ &= static_cast<uint8_t>(~0x02u);
      return End::Continue;
    case 0x73:   // STRAP_CONDITION
      if ((rd32(kStraps) & op32(at + 1)) != op32(at + 5)) set_false();
      return End::Continue;
    case 0x74:   // TIME
      if (access()) env_.time->delay_us(op16(at + 1));
      return End::Continue;
    case 0x75:   // CONDITION
      if (!condition(op8(at + 1), &met, at)) return End::Error;
      if (!met) set_false();
      return End::Continue;
    case 0x76:   // IO_CONDITION
      if (!io_condition(op8(at + 1), &met, at)) return End::Error;
      if (!met) set_false();
      return End::Continue;
    case 0x77:   // ZM_REG16
      wr32(op32(at + 1), op16(at + 5));
      return End::Continue;
    case 0x78:   // INDEX_IO
      if (!vga_rd(op16(at + 1), op8(at + 3), &cr) ||
          !vga_wr(op16(at + 1), op8(at + 3), static_cast<uint8_t>((cr & op8(at + 4)) | op8(at + 5)))) [[unlikely]]
        return fail(NvVbiosScriptStatus::BadOperand, at);
      return End::Continue;
    case 0x79:   // PLL (10 kHz units)
      return pll_set(false, op32(at + 1), uint32_t{op16(at + 5)} * 10, at) ? End::Continue : End::Error;
    case 0x7a: {   // ZM_REG: PMC_ENABLE keeps bit 0
      const uint32_t reg = op32(at + 1);
      wr32(reg, op32(at + 5) | ((reg & ~3u) == kPmcEnable ? 1u : 0u));
      return End::Continue;
    }
    case 0x87: {   // RAM_RESTRICT_PLL (XMEMSEL_PLLID)
      if (!access()) return End::Continue;
      uint8_t index = 0;
      if (!ramcfg(&index, at)) return End::Error;
      if (index >= env_.memory->ramcfg_count) [[unlikely]] return fail(NvVbiosScriptStatus::BadOperand, at);
      return pll_set(true, op8(at + 1), op32(at + 2 + 4u * index), at) ? End::Continue : End::Error;
    }
    case 0x8c:
    case 0x8d:   // RESET_BEGUN / RESET_END: markers
      return End::Continue;
    case 0x8e:   // GPIO
      return gpio_reset_all(at) ? End::Continue : End::Error;
    case 0x8f: {   // RAM_RESTRICT_ZM_REG_GROUP
      if (!access()) return End::Continue;
      uint8_t index = 0;
      if (!ramcfg(&index, at)) return End::Error;
      const uint32_t g = env_.memory->ramcfg_count;
      if (index >= g) [[unlikely]] return fail(NvVbiosScriptStatus::BadOperand, at);
      uint32_t reg = op32(at + 1);
      const uint8_t incr = op8(at + 5), num = op8(at + 6);
      for (uint32_t k = 0; k < num; ++k) {
        wr32(reg, op32(at + 7 + 4 * (k * g + index)));
        reg += incr;
      }
      return End::Continue;
    }
    case 0x90:   // COPY_ZM_REG
      wr32(op32(at + 5), rd32(op32(at + 1)));
      return End::Continue;
    case 0x91: {   // ZM_REG_GROUP
      const uint32_t reg = op32(at + 1);
      const uint8_t count = op8(at + 5);
      for (uint32_t k = 0; k < count; ++k) wr32(reg, op32(at + 6 + 4 * k));
      return End::Continue;
    }
    case 0x92:   // SPREAD (deprecated), skipped as section 3 says
    case 0xaa:   // VDT, skipped as section 3 says
      if (access()) ++result_.skipped_reserved;
      return End::Continue;
    case 0x96: {   // XLAT
      uint32_t v = shift_operand(rd32(op32(at + 1)), op8(at + 5)) & op8(at + 6);
      if (!access()) return End::Continue;
      uint8_t translated = 0;
      if (!xlat(op8(at + 7), static_cast<uint8_t>(v), &translated, at)) return End::Error;
      const uint8_t shift = op8(at + 16);
      v = shift < 32 ? uint32_t{translated} << shift : 0;
      mask32(op32(at + 8), op32(at + 12), v);
      return End::Continue;
    }
    case 0x97: {   // ZM_MASK_ADD
      const uint32_t reg = op32(at + 1), mask = op32(at + 5);
      const uint32_t d = rd32(reg);
      wr32(reg, (d & mask) | ((d + op32(at + 9)) & ~mask));
      return End::Continue;
    }
    case 0x98:
    case 0x99: {   // AUXCH / ZM_AUXCH
      if (!access()) return End::Continue;
      const uint32_t addr = op32(at + 1);
      const uint8_t count = op8(at + 5);
      for (uint32_t k = 0; k < count; ++k) {
        uint8_t value = 0;
        if (op == 0x98) {
          if (!host_result(aux_rd(addr, &value), at, &ok)) return End::Error;
          if (!ok) continue;
          value = static_cast<uint8_t>((value & op8(at + 6 + 2 * k)) | op8(at + 7 + 2 * k));
        } else {
          value = op8(at + 6 + k);
        }
        if (!host_result(aux_wr(addr, value), at, &ok)) return End::Error;
      }
      return End::Continue;
    }
    case 0x9a: {   // I2C_LONG_IF (I2C16_CONDITION): {reg high, reg low}, then one byte
      const Bus b = i2c_bus(op8(at + 1), &bus);
      if (b == Bus::Bad) [[unlikely]] return fail(NvVbiosScriptStatus::BadOperand, at);
      if (!access()) return End::Continue;
      if (b == Bus::None) return End::Continue;   // no output for bus 0xfe / 0xff: the opcode does nothing
      const uint8_t reg[2] = {op8(at + 4), op8(at + 3)};
      uint8_t value = 0;
      if (!host_result(i2c(bus, op8(at + 2), ConstByteView(reg, 2), ByteView(&value, 1)), at, &ok)) return End::Error;
      if (!ok || (value & op8(at + 5)) != op8(at + 6)) set_false();
      return End::Continue;
    }
    case 0xa8:
    case 0xa9:   // GPIO_INCLUDE_ARRAY / GPIO_NE (GPIO_EXCLUDE_ARRAY)
      return gpio_reset(at + 2, op8(at + 1), op == 0xa8, at) ? End::Continue : End::Error;
    default:
      return op_specification(op, at, offset);
  }
}

// --- Opcodes of section 5 ----------------------------------------------------------------------------------------------------------------

NvVbiosScriptInterpreter::End NvVbiosScriptInterpreter::op_specification(uint8_t op, uint32_t at, uint32_t* offset) {
  uint8_t cr = 0, bus = 0;
  bool met = false, ok = false;
  switch (op) {
    case 0x31: {   // RESTRICT_PROG
      const uint8_t shift = op8(at + 9), count = op8(at + 10);
      const uint32_t reg = op32(at + 11);
      const uint32_t sel = shift < 32 ? (rd32(op32(at + 1)) & op32(at + 5)) >> shift : 0;
      if (sel >= count) {
        if (access()) warn(kScriptWarnSelectorRange);
        return End::Continue;
      }
      if (reg != 0) wr32(reg, op32(at + 15 + 4 * sel));
      return End::Continue;
    }
    case 0x55:   // POLL: IO-condition entry, timeout in 100 ms units
      if (!access()) return End::Continue;
      if (!wait_until(uint64_t{op8(at + 2)} * 100000, 1000, &met, at, &NvVbiosScriptInterpreter::test_io_condition, op8(at + 1)))
        return End::Error;
      if (!met) set_false();
      return End::Continue;
    case 0x5d:   // DONE_CONDITION
      return access() ? End::Done : End::Continue;
    case 0x61:   // ZM_IO
      if (!port_wr(op16(at + 1), op8(at + 3))) [[unlikely]] return fail(NvVbiosScriptStatus::BadOperand, at);
      return End::Continue;
    case 0x6a: {   // JUMP to a script-table entry, no return
      uint16_t address = 0;
      if (!access()) return End::Continue;
      if (!script_address(op8(at + 1), &address)) [[unlikely]] return fail(NvVbiosScriptStatus::BadOperand, at);
      *offset = address;
      return End::Continue;
    }
    case 0x6c:   // EOS
    case 0xff:   // EOL (NV1)
      return End::Done;
    case 0x83:
    case 0x84:   // RESETBITS_CRTC / SETBITS_CRTC
      if (!vga_rd(0x3d4, op8(at + 1), &cr) ||
          !vga_wr(0x3d4, op8(at + 1), static_cast<uint8_t>(op == 0x83 ? (cr & ~op8(at + 2)) : (cr | op8(at + 2))))) [[unlikely]]
        return fail(NvVbiosScriptStatus::BadOperand, at);
      return End::Continue;
    case 0x85:
    case 0x86: {   // XMEMSEL_SCREEN_ZM_NV_REG / XMEMSEL_SCREEN_NV_REG
      if (!access()) return End::Continue;
      uint8_t index = 0;
      if (!ramcfg(&index, at)) return End::Error;
      const uint32_t n = env_.memory->ramcfg_count;
      if (index >= n) [[unlikely]] return fail(NvVbiosScriptStatus::BadOperand, at);
      const uint32_t screen = at + (op == 0x85 ? 5 : 9), values = screen + (n + 7) / 8;
      const uint32_t reg = op32(at + 1);
      if (((op8(screen + index / 8) >> (index % 8)) & 1) == 0 || reg == 0) return End::Continue;
      const uint32_t value = op32(values + 4 * index);
      if (op == 0x85) wr32(reg, value);
      else mask32(reg, op32(at + 5), value);
      return End::Continue;
    }
    case 0x88:   // PLLID
      return pll_set(true, op8(at + 1), op32(at + 2), at) ? End::Continue : End::Error;
    case 0x89:   // JUMP_REL: from the byte after the displacement
      if (access()) *offset = static_cast<uint32_t>(static_cast<int64_t>(at) + 2 + static_cast<int8_t>(op8(at + 1)));
      return End::Continue;
    case 0x8a: {   // IO_RESTRICT_PLLID
      const uint8_t shift = op8(at + 5), count = op8(at + 6), id = op8(at + 7);
      if (!vga_rd(op16(at + 1), op8(at + 3), &cr)) [[unlikely]] return fail(NvVbiosScriptStatus::BadOperand, at);
      const uint32_t sel = shift < 8 ? static_cast<uint32_t>(cr & op8(at + 4)) >> shift : 0;
      if (sel >= count) {
        if (access()) warn(kScriptWarnSelectorRange);
        return End::Continue;
      }
      if (id == 0) return End::Continue;
      return pll_set(true, id, op32(at + 8 + 4 * sel), at) ? End::Continue : End::Error;
    }
    case 0x9b:
    case 0x9c:
    case 0x9d: {   // OBTAIN_HW_MUTEX / RELEASE_HW_MUTEX / EXEC_PMU_ROUTINE through Falcon.md's PMU interface
      if (!access()) return End::Continue;
      if (env_.host == nullptr) [[unlikely]] return fail(NvVbiosScriptStatus::Unsupported, at);
      const uint32_t param = op32(at + 1);
      const NvVbiosHostStatus s = op == 0x9b   ? env_.host->pmu_obtain_mutex(param)
                                  : op == 0x9c ? env_.host->pmu_release_mutex(param)
                                               : env_.host->pmu_exec_routine(static_cast<uint8_t>(param & 0xff), param >> 8);
      if (!host_result(s, at, &ok)) return End::Error;
      if (!ok && op == 0x9b) set_false();
      if (!ok && op == 0x9d) [[unlikely]] return fail(NvVbiosScriptStatus::Unsupported, at);
      return End::Continue;
    }
    case 0x9e: {   // MEM_INFO: look the configuration up now and keep it
      if (!running()) return End::Continue;
      uint8_t index = 0;
      return ramcfg(&index, at) ? End::Continue : End::Error;
    }
    case 0xa6:   // POLL_DPCD_REG: timeout in 1 ms units
      if (!access()) return End::Continue;
      if (!wait_until(uint64_t{op8(at + 7)} * 1000, 100, &met, at, &NvVbiosScriptInterpreter::test_poll_dpcd, at)) return End::Error;
      if (!met) set_false();
      return End::Continue;
    case 0xa7: {   // DPCD_CONDITION
      if (!access()) return End::Continue;
      uint8_t value = 0;
      if (!host_result(aux_rd(op32(at + 1), &value), at, &ok)) return End::Error;
      if (!ok || (value & op8(at + 5)) != op8(at + 6)) set_false();
      return End::Continue;
    }
    case 0xab:   // NOP
      return End::Continue;
    case 0xac:   // NV_REG_CONDITION_DIRECT
      if ((rd32(op32(at + 1)) & op32(at + 5)) != op32(at + 9)) set_false();
      return End::Continue;
    case 0xad:
    case 0xae: {   // NV_PRIVLEVEL_DOWNGRADE / RESTORE
      if (!access()) return End::Continue;
      if (env_.host == nullptr) [[unlikely]] return fail(NvVbiosScriptStatus::Unsupported, at);
      if (!host_result(env_.host->set_priv_level(op == 0xad ? 0 : 3), at, &ok)) return End::Error;
      if (!ok) set_false();
      return End::Continue;
    }
    case 0xb1:   // POLL_NV_COND: nothing while skipping, else POLL_NV
      if (!access()) return End::Continue;
      if (!wait_until(uint64_t{op8(at + 2)} * 100000, 1000, &met, at, &NvVbiosScriptInterpreter::test_condition, op8(at + 1)))
        return End::Error;
      if (!met) set_false();
      return End::Continue;
    case 0xb3: {   // ZM_ALTERNATING16_I2CREG: one message per {register, value high, value low}
      const Bus b = i2c_bus(op8(at + 1), &bus);
      if (b == Bus::Bad) [[unlikely]] return fail(NvVbiosScriptStatus::BadOperand, at);
      if (b == Bus::None || !access()) return End::Continue;
      const uint8_t count = op8(at + 3);
      for (uint32_t k = 0; k < count; ++k) {
        const uint32_t e = at + 4 + 3 * k;
        const uint16_t value = op16(e + 1);
        const uint8_t msg[3] = {op8(e), static_cast<uint8_t>(value >> 8), static_cast<uint8_t>(value)};
        if (!host_result(i2c(bus, op8(at + 2), ConstByteView(msg, 3), ByteView()), at, &ok)) return End::Error;
      }
      return End::Continue;
    }
    case 0xb4: {   // I2C_WORD_CONDITION: a 16-bit value read most significant byte first
      const Bus b = i2c_bus(op8(at + 1), &bus);
      if (b == Bus::Bad) [[unlikely]] return fail(NvVbiosScriptStatus::BadOperand, at);
      if (!access()) return End::Continue;
      if (b == Bus::None) return End::Continue;   // no output for bus 0xfe / 0xff: the opcode does nothing
      const uint8_t reg = op8(at + 3);
      uint8_t value[2] = {};
      if (!host_result(i2c(bus, op8(at + 2), ConstByteView(&reg, 1), ByteView(value, 2)), at, &ok)) return End::Error;
      const uint16_t word = static_cast<uint16_t>(value[0] << 8 | value[1]);
      if (!ok || (word & op16(at + 4)) != op16(at + 6)) set_false();
      return End::Continue;
    }
    // Opcodes a driver cannot carry out (section 5): FUNCTION (the routines are undocumented), BREAK, DISPLAY_METHOD (never in driver
    // scripts), the virtual-strap opcodes (the BIT 'V' table layouts are not in the document), NV_REG_ARRAY_REITERATE (PMU engine only),
    // TSOSC (no formula), and the NV1 opcodes. They stop the script when they would act; a skipped or parse-only pass walks over them.
    case 0x35:
    case 0x8b:
    case 0x95:
    case 0xa0:
    case 0xa1:
    case 0xa2:
    case 0xa3:
    case 0xa4:
    case 0xaf:
    case 0xb0:
    case 0x64:
    case 0x70:
      return access() ? fail(NvVbiosScriptStatus::Unsupported, at) : End::Continue;
    default:
      return fail(NvVbiosScriptStatus::UnknownOpcode, at);
  }
}

// --- IED script 0 after a POST -----------------------------------------------------------------------------------------------------------

NvVbiosIedPostResult run_ied_post_scripts(NvVbiosScriptInterpreter& interpreter, const NvVbiosRom& rom, const NvVbiosDcb& dcb,
                                          const NvVbiosIedTable& ied) {
  NvVbiosIedPostResult result;
  for (uint32_t i = 0; i < dcb.output_count(); ++i) {
    const NvVbiosDcbOutput* output = dcb.output(i);
    NvVbiosScriptTarget target;
    uint8_t or_index = 0, link = 0;
    if (!ied_post_arguments(*output, &or_index, &link)) {
      ++result.no_or;
      continue;
    }
    NvVbiosIedOutput entry;
    const NvVbiosTableStatus status =
        find_ied_output(rom, ied, output->hasht(), output->hashm(dcb.header().version), NvVbiosKeyMatch::Post, &entry);
    if (status == NvVbiosTableStatus::Absent) {
      ++result.no_entry;
      continue;
    }
    if (status != NvVbiosTableStatus::Ok) [[unlikely]] {
      result.table = status;
      return result;
    }
    if (entry.driver_skip()) {
      ++result.driver_skip;
      continue;
    }
    if (entry.script[0] == 0) {
      ++result.no_script;
      continue;
    }
    target.output = output;
    target.or_index = or_index;
    target.link = link;
    result.script = interpreter.run(entry.script[0], target);
    if (!result.script.ok()) [[unlikely]] return result;
    ++result.ran;
  }
  return result;
}

}  // namespace nv_vbios
}  // namespace hardware
