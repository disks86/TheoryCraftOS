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

// Host tests only: a model of the running Adreno A6xx, written from docs/Hardware/Qualcomm/AdrenoA6xx.md (6.2, 10.1-10.3, 14.1-14.2):
//
// - FakeAdrenoA6xxCp: the CP. CP_RB_BASE resets the read pointer; CP_SQE_CNTL = 1 starts it, 3 halts it; a CP_RB_WPTR write makes it consume the
//   ring up to WPTR packet by packet (when started and not paused). CP_INDIRECT_BUFFER loads CP_IB1_BASE / CP_IB1_REM_SIZE. CP_EVENT_WRITE of
//   CACHE_FLUSH_TS with the IRQ bit writes its value to memptrs.fence and raises RBBM_INT_0_STATUS.CP_CACHE_FLUSH_TS (bit 20). CP_WHERE_AM_I
//   writes the read pointer to memptrs.rptr; CP_MEM_WRITE goes to `on_mem_write`; with the hardware shadow (HW_APRIV parts) memptrs.rptr follows CP_RB_RPTR. RBBM_INT_CLEAR_CMD
//   clears the bits written. `hang_at_seqno`: the CP stops in front of the CACHE_FLUSH_TS of that submit (the IB registers then stay put), as a
//   hung job does, until CP_RB_BASE is written again (the next init).
// - FakeAdrenoA6xxPower: IAdrenoA6xxPower that counts the calls and can refuse power_up.
// - FakeA6xxFirmwareSource: IFirmwareSource over named byte vectors.
// - sqe_image(): an SQE file as section 8.1 lays it out.
#pragma once
#include <stdint.h>
#include <functional>
#include <map>
#include <string>
#include <vector>
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsPm4.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsWriter.hpp"
#include "RegisterModel.hpp"

namespace drivertest {

class FakeAdrenoA6xxCp {
 public:
  struct Packet {
    uint8_t opcode = 0;     // type 7 (0 for type 4)
    uint32_t reg = 0;       // type 4
    bool type4 = false;
    std::vector<uint32_t> payload;
  };

  // `ring` and `memptrs` are read through the functions, so that the model follows the driver re-allocating them.
  FakeAdrenoA6xxCp(RegisterModel& gpu, std::function<hardware::adreno_cs::Ring*()> ring, std::function<hardware::adreno_cs::Memptrs*()> memptrs,
                   bool hardware_shadow)
      : gpu_(gpu), ring_(std::move(ring)), memptrs_(std::move(memptrs)), hardware_shadow_(hardware_shadow) {
    using namespace hardware::adreno_a6xx::reg::gpu;
    gpu.define(W(kCpRbWptr)).on_write([this](uint64_t value) { consume(static_cast<uint32_t>(value)); });
    gpu.define(W(kCpRbBase)).on_write([this](uint64_t) {
      rptr_ = 0;
      stuck_ = false;
      hang_at_seqno = 0;
      gpu_.poke(W(kCpRbRptr), 0);
      ++resets;
    });
    gpu.define(W(kCpSqeCntl)).on_write([this](uint64_t value) {
      started_ = value == 1;
      if (value == 3) ++halts;
    });
    gpu.define(W(kRbbmIntClearCmd)).on_write([this](uint64_t value) { gpu_.poke_bits(W(kRbbmInt0Status), 0, value); });
  }

  static uint64_t W(uint32_t reg) { return uint64_t{reg} * 4; }

  std::vector<Packet> packets;
  std::vector<uint32_t> fences_written;   // CACHE_FLUSH_TS values in the order the CP wrote them
  bool paused = false;                    // consume nothing (a CP that is busy elsewhere)
  uint32_t hang_at_seqno = 0;
  // CP_MEM_WRITE: called with the address and the data dwords (a test that needs the write in memory does it here).
  std::function<void(uint64_t, const std::vector<uint32_t>&)> on_mem_write;
  uint32_t resets = 0, halts = 0;
  bool started() const { return started_; }
  bool stuck() const { return stuck_; }
  uint32_t rptr() const { return rptr_; }
  uint32_t last_wptr() const { return wptr_; }
  // Picks up from where it stopped (after paused was cleared).
  void kick() { consume(wptr_); }
  uint32_t count(uint8_t opcode) const {
    uint32_t n = 0;
    for (const Packet& p : packets) n += !p.type4 && p.opcode == opcode;
    return n;
  }

 private:
  void consume(uint32_t wptr) {
    using namespace hardware::adreno_cs;
    using namespace hardware::adreno_a6xx::reg::gpu;
    wptr_ = wptr;
    Ring* ring = ring_();
    Memptrs* memptrs = memptrs_();
    if (!ring || !ring->ready() || !started_ || paused || stuck_) return;
    const uint32_t size = ring->size_dwords();
    while (rptr_ != wptr) {
      const PacketHeader header = decode_header(Generation::A6xx, ring->dword_at(rptr_));
      if (!header.ok()) {
        stuck_ = true;
        break;
      }
      Packet packet;
      packet.type4 = !header.is_opcode();
      packet.opcode = header.is_opcode() ? header.opcode : 0;
      packet.reg = header.is_opcode() ? 0 : header.reg;
      for (uint32_t i = 1; i < header.total_dwords(); ++i) packet.payload.push_back(ring->dword_at(rptr_ + i));
      const auto address = [&](uint32_t at) {
        return packet.payload.size() > at + 1 ? (uint64_t{packet.payload[at + 1]} << 32 | packet.payload[at]) : 0;
      };
      if (!packet.type4 && packet.opcode == op::kCpEventWrite && packet.payload.size() >= 4 && (packet.payload[0] & 0xff) == event::kCacheFlushTs) {
        if (hang_at_seqno != 0 && packet.payload[3] == hang_at_seqno) {
          stuck_ = true;
          break;
        }
        if (memptrs && address(1) == memptrs->address_of(kMemptrsFence)) {
          memptrs->set_fence(packet.payload[3]);
          fences_written.push_back(packet.payload[3]);
          if ((packet.payload[0] & kEventIrq) != 0) gpu_.poke_bits(W(kRbbmInt0Status), hardware::adreno_a6xx::kIntCpCacheFlushTs);
        }
      }
      if (!packet.type4 && packet.opcode == op::kCpMemWrite && packet.payload.size() >= 3 && on_mem_write) {
        on_mem_write(address(0), std::vector<uint32_t>(packet.payload.begin() + 2, packet.payload.end()));
      }
      if (!packet.type4 && packet.opcode == op::kCpIndirectBuffer && packet.payload.size() >= 3) {
        gpu_.poke(W(kCpIb1Base), packet.payload[0]);
        gpu_.poke(W(kCpIb1Base + 1), packet.payload[1]);
        gpu_.poke(W(kCpIb1RemSize), packet.payload[2]);
      }
      rptr_ = static_cast<uint32_t>((rptr_ + header.total_dwords()) % size);
      if (!packet.type4 && packet.opcode == op::kCpWhereAmI && memptrs && address(0) == memptrs->address_of(kMemptrsRptr)) memptrs->set_rptr(rptr_);
      packets.push_back(std::move(packet));
    }
    gpu_.poke(W(kCpRbRptr), rptr_);
    if (hardware_shadow_ && memptrs) memptrs->set_rptr(rptr_);
  }

  RegisterModel& gpu_;
  std::function<hardware::adreno_cs::Ring*()> ring_;
  std::function<hardware::adreno_cs::Memptrs*()> memptrs_;
  bool hardware_shadow_;
  bool started_ = false;
  bool stuck_ = false;
  uint32_t rptr_ = 0;
  uint32_t wptr_ = 0;
};

class FakeAdrenoA6xxPower final : public hardware::adreno_a6xx::IAdrenoA6xxPower {
 public:
  bool power_up() override {
    ++ups;
    if (fail_up_from != 0 && ups >= fail_up_from) return false;
    on = true;
    return true;
  }
  void power_down() override {
    ++downs;
    on = false;
  }
  void force_off() override {
    ++forced;
    on = false;
  }
  // A power-side fault (the RGMU's firmware error): reported once by poll_fault(), which counts its calls.
  bool poll_fault() override {
    ++fault_polls;
    if (!fault_pending) return false;
    fault_pending = false;
    return true;
  }
  // The A630 family's BOOT_SLUMBER request, as the GMU power leaves it after its firmware start; hw_init's end is counted.
  bool boot_slumber_held() const override { return slumber_held; }
  void gpu_initialized() override {
    ++inits;
    slumber_held = false;
  }
  uint32_t ups = 0, downs = 0, forced = 0, fault_polls = 0, inits = 0;
  bool slumber_held = false;
  bool fault_pending = false;
  uint32_t fail_up_from = 0;   // power_up number n (1-based) and later fail; 0: never
  bool on = false;
};

class FakeA6xxFirmwareSource final : public hardware::driver::IFirmwareSource {
 public:
  bool read(StringView name, ByteBuffer& out) override {
    requests.emplace_back(name.data(), name.size());
    const auto found = files.find(requests.back());
    if (found == files.end()) return false;
    out.clear();
    return out.append(ConstByteView(found->second.data(), found->second.size()));
  }
  std::map<std::string, std::vector<uint8_t>> files;
  std::vector<std::string> requests;
};

// File dword 0 the header (not loaded), then the image: dword 0 the version NOP, dword 1 the jump-table NOP, dword 2 `patch`, then filler.
inline std::vector<uint8_t> sqe_image(uint32_t version_word, uint32_t patch = 0, uint32_t extra_dwords = 4) {
  std::vector<uint8_t> out;
  const auto put = [&](uint32_t v) {
    for (int i = 0; i < 4; ++i) out.push_back(static_cast<uint8_t>(v >> (8 * i)));
  };
  put(0);
  put(version_word);
  put(0x01000040);
  put(patch);
  for (uint32_t i = 0; i < extra_dwords; ++i) put(0x10000000 + i);
  return out;
}

}  // namespace drivertest
