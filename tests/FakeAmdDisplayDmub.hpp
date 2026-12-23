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

// Test helpers for the AMD display unit's DMCUB code: a DMCUB firmware file built to the layout of DisplayCore.md section 8.1, and a
// register-level model of the DMCUB that answers the way the document describes (GPINT acknowledgement, STOP_FW response, boot status
// after release, inbox1 consumption, outbox1 notifications, the inbox0 lock acknowledgement). Each behaviour can be turned off to test
// the driver's failure paths.
#pragma once
#include <stdint.h>
#include <atomic>
#include <functional>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayRegisterMap.hpp"
#include "RegisterModel.hpp"

namespace drivertest {

struct FakeDmubFileSpec {
  uint32_t ucode_version = 0x04003B00;
  uint32_t code_bytes = 4096;          // inst_const without PSP header and footer
  uint32_t footer_bytes = 256;
  uint32_t bss_bytes = 0;
  bool with_meta = true;
  uint32_t meta_end_offset = 0;        // without bss: bytes between the metadata and the end of inst_const (0..15)
  uint32_t fw_region_size = 0x20000;
  uint32_t trace_buffer_size = 0x10000;
  uint32_t shared_state_size = 0x800;
  uint32_t feature_bits = 0;
  uint32_t header_size = 40;
  uint32_t payload_offset = 256;
};

inline void fake_put32(std::vector<uint8_t>& bytes, size_t at, uint32_t value) {
  for (int i = 0; i < 4; ++i) bytes[at + i] = uint8_t(value >> (8 * i));
}

inline std::vector<uint8_t> fake_dmub_meta(const FakeDmubFileSpec& spec) {
  std::vector<uint8_t> meta(64, 0);
  fake_put32(meta, 0, 0x444D5542);
  fake_put32(meta, 4, spec.fw_region_size);
  fake_put32(meta, 8, spec.trace_buffer_size);
  fake_put32(meta, 12, spec.ucode_version);
  meta[16] = 1;
  fake_put32(meta, 20, spec.shared_state_size);
  meta[24] = 0x3;
  fake_put32(meta, 28, spec.feature_bits);
  return meta;
}

// The file: 32-byte common header + DMCUB v1.0 extension, then at payload_offset the PSP header, code, footer, then bss_data.
inline std::vector<uint8_t> fake_dmub_file(const FakeDmubFileSpec& spec) {
  const uint32_t inst_const_bytes = 256 + spec.code_bytes + spec.footer_bytes;
  const size_t total = size_t(spec.payload_offset) + inst_const_bytes + spec.bss_bytes;
  std::vector<uint8_t> file(total, 0);
  fake_put32(file, 0, uint32_t(total));
  fake_put32(file, 4, spec.header_size);
  fake_put32(file, 16, spec.ucode_version);
  fake_put32(file, 20, inst_const_bytes + spec.bss_bytes);
  fake_put32(file, 24, spec.payload_offset);
  fake_put32(file, 32, inst_const_bytes);
  fake_put32(file, 36, spec.bss_bytes);
  const size_t code = size_t(spec.payload_offset) + 256;
  for (uint32_t i = 0; i < spec.code_bytes; ++i) file[code + i] = uint8_t(0xC0 ^ i);
  for (uint32_t i = 0; i < 256; ++i) file[spec.payload_offset + i] = 0x50;                       // PSP header
  for (uint32_t i = 0; i < spec.footer_bytes; ++i) file[code + spec.code_bytes + i] = 0xF0;      // footer
  const size_t bss = size_t(spec.payload_offset) + inst_const_bytes;
  for (uint32_t i = 0; i < spec.bss_bytes; ++i) file[bss + i] = uint8_t(0xB0 + (i & 7));
  if (spec.with_meta) {
    const std::vector<uint8_t> meta = fake_dmub_meta(spec);
    size_t at;
    if (spec.bss_bytes > 0) at = bss + spec.bss_bytes - 0x24 - 64;
    else at = code + spec.code_bytes - spec.meta_end_offset - 64;
    for (size_t i = 0; i < 64; ++i) file[at + i] = meta[i];
  }
  return file;
}

// The DMCUB as the registers show it.
class FakeAmdDisplayDmub {
 public:
  bool ack_gpint = true;         // the firmware clears the GPINT status
  bool answer_stop = true;       // STOP_FW leaves 0xDEADDEAD in SCRATCH7 and sets PWAIT_MODE_STATUS
  bool boot = true;              // enable + release -> boot status
  uint32_t boot_bits = 0x83;     // dal_fw | mailbox_rdy | hw_power_init_done
  bool consume = true;           // inbox1 rptr follows wptr
  bool hang = false;             // inbox1 rptr jumps beyond the ring
  bool ack_lock = true;          // SCRATCH17 set after an inbox0 write
  std::atomic<uint32_t> gpints{0};
  std::vector<uint32_t> gpint_log;
  std::vector<uint32_t> inbox0_words;
  uint8_t* mailbox = nullptr;    // the CPU view of the mailbox window, once known (to write replies)
  uint32_t reply_marker = 0;     // non-zero: written into byte 60..63 of every consumed command (the firmware's reply)
  // Called with each consumed 64-byte command in the mailbox (once known), in order, before the read pointer moves: a test plays the
  // firmware's answer there (the reply fields of the slot, outbox1 notifications).
  std::function<void(uint8_t* slot)> on_command;

  FakeAmdDisplayDmub(RegisterModel& mmio, hardware::amd_display::AmdDisplayRegisterMap& map) : mmio_(mmio), map_(map) {}

  uint64_t at(hardware::amd_display::AmdDisplayReg reg, uint32_t instance = 0) const {
    uint64_t offset = 0;
    if (!map_.offset(reg, instance, &offset)) return ~uint64_t{0};
    return offset;
  }
  uint32_t mask(hardware::amd_display::AmdDisplayField f) const { return map_.field(f).mask(); }

  void install() {
    using R = hardware::amd_display::AmdDisplayReg;
    using F = hardware::amd_display::AmdDisplayField;
    const uint64_t datain1 = at(R::DmcubGpintDatain, 1);
    const uint64_t scratch7 = at(R::DmcubScratch, 7);
    const uint64_t cntl = at(R::DmcubCntl);
    const uint64_t scratch0 = at(R::DmcubScratch, 0);
    const uint64_t wptr = at(R::DmcubInboxWptr, 1);
    const uint64_t rptr = at(R::DmcubInboxRptr, 1);
    const uint64_t inbox0 = at(R::DmcubInboxWptr, 0);
    const uint64_t scratch17 = at(R::DmcubScratch, 17);
    const uint32_t pwait = mask(F::DmcubCntl_DmcubPwaitModeStatus);
    const uint32_t enable = mask(F::DmcubCntl_DmcubEnable);
    const bool cntl2 = map_.has(R::DmcubCntl2);
    const uint64_t reset_reg = cntl2 ? at(R::DmcubCntl2) : cntl;
    const uint32_t reset_mask = cntl2 ? mask(F::DmcubCntl2_DmcubSoftReset) : mask(F::DmcubCntl_DmcubSoftReset);
    mmio_.define(datain1).on_write([this, datain1, scratch7, cntl, pwait](uint64_t value) {
      gpints++;
      gpint_log.push_back(uint32_t(value));
      if (!ack_gpint || (value >> 28) == 0) return;
      if (((value >> 16) & 0xFFF) == 2 && answer_stop) {
        mmio_.poke(scratch7, 0xDEADDEAD);
        mmio_.poke(cntl, mmio_.peek(cntl) | pwait);
      }
      mmio_.poke(datain1, value & 0x0FFFFFFF);
    });
    auto released = [this, cntl, enable, reset_reg, reset_mask, scratch0]() {
      if (boot && (mmio_.peek(cntl) & enable) != 0 && (mmio_.peek(reset_reg) & reset_mask) == 0) mmio_.poke(scratch0, boot_bits);
    };
    mmio_.define(cntl).on_write([released](uint64_t) { released(); });
    if (cntl2) mmio_.define(reset_reg).on_write([released](uint64_t) { released(); });
    mmio_.define(wptr).on_write([this, rptr](uint64_t value) {
      if (hang) {
        mmio_.poke(rptr, 0x4000);
        return;
      }
      if (!consume) return;
      if (mailbox != nullptr && on_command) {
        for (uint32_t at = uint32_t(mmio_.peek(rptr)) & 8191; at != (uint32_t(value) & 8191); at = (at + 64) & 8191) on_command(mailbox + at);
      }
      if (mailbox != nullptr && reply_marker != 0) {
        const uint32_t last = uint32_t((value + 8192 - 64) & 8191);
        for (int i = 0; i < 4; ++i) mailbox[last + 60 + i] = uint8_t(reply_marker >> (8 * i));
      }
      mmio_.poke(rptr, value);
    });
    mmio_.define(inbox0).on_write([this, scratch17](uint64_t value) {
      inbox0_words.push_back(uint32_t(value));
      if (ack_lock) mmio_.poke(scratch17, 1);
    });
  }

 private:
  RegisterModel& mmio_;
  hardware::amd_display::AmdDisplayRegisterMap& map_;
};

}  // namespace drivertest
