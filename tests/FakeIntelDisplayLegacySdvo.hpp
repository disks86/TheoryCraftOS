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

// A model of an SDVO transmitter chip on its I2C control bus (DisplayLegacy.md section 12.13, DisplayLegacy.Sdvo.md), as the II2cBus the
// unit's IntelDisplayLegacySdvoChip talks to.
//
// Register file: writes of [register, value] to the chip's address store the value; a write of register 0x08 (the opcode) runs the
// command with the arguments written since the last opcode (argument 0 at 0x07 downward); a write of [register] alone sets the read
// pointer, and a read returns that register (0x09 the status, 0x0A upward the reply). The status read returns "pending" (or "target not
// specified") `pending_reads` times first.
//
// Commands: every opcode the unit sends, with the argument count the companion layout gives (another count answers INVALID_ARG), and the
// state behind it: targets, timings per target output, the preferred input timing (a fixed DTD the test sets), the clock multiplier,
// trained inputs, active outputs, encode, colorimetry, pixel replication, the HBUF buffers (index select, size - 1 in GET_HBUF_INFO,
// data written and read 8 bytes at a time with auto-increment, transmit rate), audio state and TV formats. Opcodes in `unsupported`
// answer NOTSUPP.
//
// DDC: SET_CONTROL_BUS_SWITCH arms the switch when the transfer that carried it ends; the next transfer may then talk to the monitor at
// 0x50 (an EDID image, a one-byte offset write then reads). Any transfer that reaches the chip, or the end of the DDC transfer, disarms
// it, so a status read between the switch and the DDC transaction loses the monitor (as the document warns).
#pragma once
#include <stdint.h>
#include <map>
#include <set>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/AMD/I2cEdid.hpp"

namespace intel_display_legacy_test {

class FakeSdvoChip final : public hardware::II2cBus {
 public:
  struct Command {
    uint8_t opcode;
    std::vector<uint8_t> args;
  };

  explicit FakeSdvoChip(uint8_t address8 = 0x70) : address7_(static_cast<uint8_t>(address8 >> 1)) {}

  // --- What the test sets
  bool nak = false;                      // the chip does not acknowledge
  int nak_after_commands = -1;           // >= 0: stop acknowledging once this many commands ran
  uint32_t pending_reads = 0;            // status reads that answer pending before each command's status
  uint8_t pending_code = 4;              // SDVO_CMD_STATUS_PENDING (or 5, target not specified)
  std::set<uint8_t> unsupported;         // opcodes answering NOTSUPP
  std::map<uint8_t, uint8_t> forced_status;   // opcode -> a status to answer instead of running it
  uint8_t caps[8] = {0x04, 0x11, 0x02, 1, 3, 1, 0, 0};
  uint16_t attached = 0;
  // Hotplug (opcodes 0x0C to 0x0F): the outputs the chip can signal, those set to signal, and the last interrupt's event source.
  uint16_t hotplug_support = 0;
  uint16_t hotplug_active = 0;
  uint16_t interrupt_outputs = 0;
  uint8_t interrupt_flags = 0;   // bit 0 ambient light, bit 1 HDMI audio encryption change
  bool input0_trained = true;
  uint8_t colorimetry_caps = 0x03;       // RGB256 | RGB220
  uint8_t preferred[16] = {};            // the DTD of GET_PREFERRED_INPUT_TIMING_PART1/2
  uint8_t supported_tv[6] = {};
  uint8_t sdtv_reply[3] = {};
  uint16_t input_clock_min = 2500, input_clock_max = 16500;   // 10 kHz units
  std::map<uint8_t, uint32_t> hbuf_size;   // index -> size in bytes (0: empty)
  std::vector<uint8_t> edid;             // the monitor behind the DDC switch

  // --- What the chip saw
  std::vector<Command> log;
  uint32_t status_reads = 0;
  uint16_t in_out_map[2] = {};
  uint16_t target_output = 0;
  uint8_t target_input = 0xFF;
  std::map<uint16_t, std::vector<uint8_t>> output_timings;   // per target output, part 1 then part 2
  std::vector<uint8_t> input_timings;
  std::vector<uint8_t> preferred_request;
  uint8_t clock_mult = 0;
  uint16_t active = 0;
  int encode = -1;
  int colorimetry = -1;
  int pixel_repli = -1;
  uint8_t audio_stat = 0;
  std::map<uint8_t, std::vector<uint8_t>> hbuf;   // index -> contents
  std::map<uint8_t, uint8_t> hbuf_rate;
  uint8_t tv_format[6] = {};
  uint8_t ddc_bus = 0;
  uint32_t ddc_transfers = 0;

  [[nodiscard]] std::vector<uint8_t> opcodes() const {
    std::vector<uint8_t> out;
    for (const Command& c : log) out.push_back(c.opcode);
    return out;
  }
  [[nodiscard]] const Command* last(uint8_t opcode) const {
    for (auto it = log.rbegin(); it != log.rend(); ++it) {
      if (it->opcode == opcode) return &*it;
    }
    return nullptr;
  }

  bool transfer(ArrayView<Message> messages) override {
    if (messages.size() == 0) return false;
    bool touched_chip = false, touched_ddc = false, armed_now = false, ok = true;
    for (const Message& m : messages) {
      if (m.address == address7_) {
        if (nak || (nak_after_commands >= 0 && static_cast<int>(log.size()) >= nak_after_commands)) {
          ok = false;
          break;
        }
        touched_chip = true;
        if (!m.read) {
          if (m.data.size() == 0) {
            ok = false;
            break;
          }
          pointer_ = m.data[0];
          if (m.data.size() >= 2) {
            const uint8_t reg = m.data[0], value = m.data[1];
            if (reg <= 7) {
              regs_[reg] = value;
              ++args_written_;
            } else if (reg == 8) {
              armed_now = run(value);
            }
          }
        } else {
          for (uint64_t i = 0; i < m.data.size(); ++i) m.data[i] = read_register(static_cast<uint8_t>(pointer_ + i));
        }
      } else if ((m.address == 0x50 || m.address == 0x30) && switch_armed_) {
        touched_ddc = true;
        if (m.address == 0x30) continue;   // segment pointer: one segment only
        if (!m.read) {
          if (m.data.size() >= 1) ddc_offset_ = m.data[0];
        } else {
          for (uint64_t i = 0; i < m.data.size(); ++i) {
            m.data[i] = ddc_offset_ < edid.size() ? edid[ddc_offset_] : 0xFF;
            ++ddc_offset_;
          }
        }
      } else {
        ok = false;
        break;
      }
    }
    if (touched_ddc) ++ddc_transfers;
    switch_armed_ = armed_now && ok;
    (void)touched_chip;
    return ok;
  }

 private:
  uint8_t read_register(uint8_t reg) {
    if (reg == 9) {
      ++status_reads;
      if (pending_left_ > 0) {
        --pending_left_;
        return pending_code;
      }
      return status_;
    }
    if (reg >= 0x0A && reg < 0x0A + 8) return reply_[reg - 0x0A];
    return reg < sizeof(regs_) ? regs_[reg] : 0;
  }

  // The argument count of each opcode the unit sends (DisplayLegacy.Sdvo.md); -1: not modelled.
  static int expected_args(uint8_t op) {
    switch (op) {
      case 0x0C: case 0x0E: case 0x0F:
      case 0x02: case 0x03: case 0x04: case 0x0B: case 0x1D: case 0x1E: case 0x1F: case 0x20: case 0x12: case 0x13: case 0x18: case 0x19:
      case 0x1B: case 0x1C: case 0x27: case 0x28: case 0x9D: case 0x8D: case 0x92: case 0x95: case 0x99: return 0;
      case 0x05: case 0x0D: case 0x11: case 0x93: return 2;
      case 0x07: return 4;
      case 0x10: case 0x21: case 0x7A: case 0x9F: case 0x8E: case 0x8B: case 0x91: case 0x9A: return 1;
      case 0x14: case 0x15: case 0x16: case 0x17: case 0x98: return 8;
      case 0x1A: return 7;
      case 0x29: return 6;
      case 0x83: return 3;
      default: return -1;
    }
  }

  void reply(std::initializer_list<uint8_t> bytes) {
    size_t i = 0;
    for (const uint8_t b : bytes) reply_[i++] = b;
  }

  // Runs a command; returns whether it was the DDC bus switch.
  bool run(uint8_t op) {
    std::vector<uint8_t> args;
    for (uint32_t i = 0; i < args_written_ && i < 8; ++i) args.push_back(regs_[7 - i]);
    args_written_ = 0;
    log.push_back({op, args});
    for (uint8_t& b : reply_) b = 0;
    pending_left_ = pending_reads;
    status_ = 1;
    if (auto f = forced_status.find(op); f != forced_status.end()) {
      status_ = f->second;
      return false;
    }
    if (unsupported.count(op)) {
      status_ = 2;
      return false;
    }
    const int want = expected_args(op);
    if (want < 0) {
      status_ = 2;
      return false;
    }
    if (static_cast<int>(args.size()) != want) {
      status_ = 3;
      return false;
    }
    auto u16 = [&](size_t i) { return static_cast<uint16_t>(args[i] | args[i + 1] << 8); };
    switch (op) {
      case 0x02: for (int i = 0; i < 8; ++i) reply_[i] = caps[i]; break;
      case 0x03: reply({static_cast<uint8_t>(input0_trained ? 1 : 0)}); break;
      case 0x04: reply({static_cast<uint8_t>(active), static_cast<uint8_t>(active >> 8)}); break;
      case 0x05: active = u16(0); break;
      case 0x07: in_out_map[0] = u16(0); in_out_map[1] = u16(2); break;
      case 0x0B: reply({static_cast<uint8_t>(attached), static_cast<uint8_t>(attached >> 8)}); break;
      case 0x0C: reply({static_cast<uint8_t>(hotplug_support), static_cast<uint8_t>(hotplug_support >> 8)}); break;
      case 0x0D: hotplug_active = u16(0); break;
      case 0x0E: reply({static_cast<uint8_t>(hotplug_active), static_cast<uint8_t>(hotplug_active >> 8)}); break;
      case 0x0F: reply({static_cast<uint8_t>(interrupt_outputs), static_cast<uint8_t>(interrupt_outputs >> 8), interrupt_flags}); break;
      case 0x10: target_input = args[0]; break;
      case 0x11: target_output = u16(0); break;
      case 0x14: input_timings.assign(args.begin(), args.end()); break;
      case 0x15: input_timings.insert(input_timings.end(), args.begin(), args.end()); break;
      case 0x16: output_timings[target_output].assign(args.begin(), args.end()); break;
      case 0x17: output_timings[target_output].insert(output_timings[target_output].end(), args.begin(), args.end()); break;
      case 0x12: for (int i = 0; i < 8; ++i) reply_[i] = i < static_cast<int>(input_timings.size()) ? input_timings[i] : 0; break;
      case 0x13: for (int i = 0; i < 8; ++i) reply_[i] = 8 + i < static_cast<int>(input_timings.size()) ? input_timings[8 + i] : 0; break;
      case 0x1A:
        if (output_timings[target_output].size() != 16) {
          status_ = 5;   // target (or its timing) not specified: the status never leaves this state
          break;
        }
        preferred_request = args;
        break;
      case 0x1B: for (int i = 0; i < 8; ++i) reply_[i] = preferred[i]; break;
      case 0x1C: for (int i = 0; i < 8; ++i) reply_[i] = preferred[8 + i]; break;
      case 0x1D:
        reply({static_cast<uint8_t>(input_clock_min), static_cast<uint8_t>(input_clock_min >> 8), static_cast<uint8_t>(input_clock_max),
               static_cast<uint8_t>(input_clock_max >> 8)});
        break;
      case 0x1E: reply({0x10, 0x27, 0x50, 0xC3}); break;   // 100 MHz to 500 MHz
      case 0x1F: reply({0x0B}); break;
      case 0x20: reply({clock_mult}); break;
      case 0x21:
        if (args[0] != 1 && args[0] != 2 && args[0] != 8) status_ = 3;
        else clock_mult = args[0];
        break;
      case 0x27: for (int i = 0; i < 6; ++i) reply_[i] = supported_tv[i]; break;
      case 0x28: for (int i = 0; i < 6; ++i) reply_[i] = tv_format[i]; break;
      case 0x29: for (int i = 0; i < 6; ++i) tv_format[i] = args[i]; break;
      case 0x83: for (int i = 0; i < 3; ++i) reply_[i] = sdtv_reply[i]; break;
      case 0x7A: ddc_bus = args[0]; return true;
      case 0x9D: reply({1, 1}); break;
      case 0x9F: encode = args[0]; break;
      case 0x8D: reply({colorimetry_caps}); break;
      case 0x8E: colorimetry = args[0]; break;
      case 0x8B: pixel_repli = args[0]; break;
      case 0x91: audio_stat = args[0]; break;
      case 0x92: reply({audio_stat}); break;
      case 0x93: hbuf_index_ = args[0]; hbuf_pos_ = 0; break;
      case 0x95: {
        const uint32_t size = hbuf_size.count(hbuf_index_) ? hbuf_size[hbuf_index_] : 0;
        reply({static_cast<uint8_t>(size == 0 ? 0 : size - 1)});
        break;
      }
      case 0x98: {
        const uint32_t size = hbuf_size.count(hbuf_index_) ? hbuf_size[hbuf_index_] : 0;
        std::vector<uint8_t>& buf = hbuf[hbuf_index_];
        if (buf.size() < size) buf.resize(size);
        for (uint8_t b : args) {
          if (hbuf_pos_ < size) buf[hbuf_pos_] = b;
          ++hbuf_pos_;
        }
        break;
      }
      case 0x99: {
        std::vector<uint8_t>& buf = hbuf[hbuf_index_];
        for (int i = 0; i < 8; ++i) reply_[i] = hbuf_pos_ + i < buf.size() ? buf[hbuf_pos_ + i] : 0;
        hbuf_pos_ += 8;
        break;
      }
      case 0x9A: hbuf_rate[hbuf_index_] = args[0]; break;
      default: status_ = 2; break;
    }
    return false;
  }

  uint8_t address7_;
  uint8_t regs_[0x40] = {};
  uint8_t reply_[8] = {};
  uint8_t pointer_ = 0;
  uint32_t args_written_ = 0;
  uint8_t status_ = 0;   // SDVO_CMD_STATUS_POWER_ON until the first command
  uint32_t pending_left_ = 0;
  bool switch_armed_ = false;
  uint8_t ddc_offset_ = 0;
  uint8_t hbuf_index_ = 0;
  uint32_t hbuf_pos_ = 0;
};

}  // namespace intel_display_legacy_test
