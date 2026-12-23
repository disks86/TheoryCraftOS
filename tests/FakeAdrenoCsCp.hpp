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

// A model of the Adreno CP's ring front end for host tests, written from docs/Hardware/Qualcomm/AdrenoCommandStream.md 5.1, 6, 7 and 10.1-10.2:
//   - it starts when the generation's start register is written (CP_ME_CNTL = 0, CP_PFP_ME_CNTL = 0, CP_SQE_CNTL = 1);
//   - writing CP_RB_BASE resets its read pointer to the ring start;
//   - writing CP_RB_WPTR makes it consume the ring up to WPTR: every header is decoded for the generation and the packets are recorded; a header that
//     is not well formed stops it (it records the fault and RPTR stays at the bad packet);
//   - CP_WHERE_AM_I writes RPTR (the fetch position: WPTR) into memptrs; with the hardware shadow (APRIV) RPTR is written to memptrs after every
//     batch; CP_RB_RPTR always reads the current position.
// `broken` models firmware that does not run: WPTR writes are ignored.
#pragma once
#include <stdint.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsRing.hpp"
#include "RegisterModel.hpp"

namespace drivertest {

class FakeAdrenoCsCp {
 public:
  struct Packet {
    hardware::adreno_cs::PacketType type;
    uint8_t opcode = 0;       // type 3 / 7
    uint32_t reg = 0;         // type 0 / 4
    std::vector<uint32_t> payload;
  };

  FakeAdrenoCsCp(RegisterModel& regs, hardware::adreno_cs::Generation generation, hardware::adreno_cs::Ring& ring, hardware::adreno_cs::Memptrs* memptrs,
                 bool hardware_shadow)
      : regs_(regs), generation_(generation), ring_(ring), memptrs_(memptrs), hardware_shadow_(hardware_shadow) {
    using namespace hardware::adreno_cs;
    const CpRegisters& cp = cp_registers(generation);
    regs.define(reg_byte(cp.rb_wptr)).on_write([this](uint64_t value) { consume(static_cast<uint32_t>(value)); });
    regs.define(reg_byte(cp.rb_base)).on_write([this](uint64_t) {
      rptr_ = 0;
      regs_.poke(hardware::adreno_cs::reg_byte(hardware::adreno_cs::cp_registers(generation_).rb_rptr), 0);
    });
    if (generation <= Generation::A4xx) {
      regs.define(reg_byte(cp.me_cntl)).on_write([this](uint64_t value) { started_ = value == 0; });
    } else if (generation == Generation::A5xx) {
      regs.define(reg_byte(cp.pfp_me_cntl)).on_write([this](uint64_t value) { started_ = value == 0; });
    } else {
      regs.define(reg_byte(cp.sqe_cntl)).on_write([this](uint64_t value) { started_ = value == 1; });
    }
  }

  std::vector<Packet> packets;
  bool started() const { return started_; }
  bool broken = false;
  bool faulted = false;

 private:
  void consume(uint32_t wptr) {
    using namespace hardware::adreno_cs;
    if (broken || !started_ || faulted) return;
    const uint32_t size = ring_.size_dwords();
    while (rptr_ != wptr) {
      const PacketHeader header = decode_header(generation_, ring_.dword_at(rptr_));
      if (!header.ok()) {
        faulted = true;
        break;
      }
      Packet packet;
      packet.type = header.type;
      packet.opcode = header.is_opcode() ? header.opcode : 0;
      packet.reg = header.is_opcode() ? 0 : header.reg;
      for (uint32_t i = 1; i < header.total_dwords(); ++i) packet.payload.push_back(ring_.dword_at(rptr_ + i));
      rptr_ = static_cast<uint32_t>((rptr_ + header.total_dwords()) % size);
      if (header.is_opcode() && header.opcode == op::kCpWhereAmI && memptrs_) {
        const uint64_t address = packet.payload.size() >= 2 ? (uint64_t{packet.payload[1]} << 32 | packet.payload[0]) : 0;
        if (address == memptrs_->address_of(kMemptrsRptr)) memptrs_->set_rptr(wptr);
      }
      packets.push_back(packet);
    }
    regs_.poke(reg_byte(cp_registers(generation_).rb_rptr), rptr_);
    if (hardware_shadow_ && memptrs_) memptrs_->set_rptr(rptr_);
  }

  RegisterModel& regs_;
  hardware::adreno_cs::Generation generation_;
  hardware::adreno_cs::Ring& ring_;
  hardware::adreno_cs::Memptrs* memptrs_;
  bool hardware_shadow_;
  bool started_ = false;
  uint32_t rptr_ = 0;
};

}  // namespace drivertest
