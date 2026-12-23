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

// A model of the Adreno GMU firmware as the host sees it, written from docs/Hardware/Qualcomm/AdrenoGmu.md (sections 7.4, 9.2, 10.1, 10.2,
// 10.12, 15.8) and AdrenoGmu.Hfi.md (sections 4 and 10), not from the driver. It sits on the `gmu` window RegisterModel of a test and answers:
//
// - the boot handshake: CM3_SYSRESET 1 -> 0 makes CM3_FW_INIT_RESULT read the handshake value; HFI_CTRL_INIT = 1 sets HFI_CTRL_STATUS bit 0;
// - HFI: a write of bit 0 to HOST2GMU_INTR_SET makes the model read every message of the command queue (from the queue table whose GMU address
//   was written to HFI_QTBL_ADDR, or set with set_hfi_memory()) and put an acknowledgement for each into the response queue, then set MSGQ
//   (bit 0) in GMU2HOST_INTR_INFO;
// - OOB: a set bit of the configured scheme sets its acknowledgement bit; a clear bit releases the request;
// - GMU2HOST_INTR_CLR clears the bits written in GMU2HOST_INTR_INFO.
//
// Assumptions of this model (switches where the document leaves a choice):
// - A v2 acknowledgement has the command's id and header type 1 (Hfi.md 4); a v1 acknowledgement has id 126 and type 2 ("acknowledgement v1",
//   section 10.1). Both carry: header, the command's header, the error word, (from HFI 2.5: the status word,) then the reply payload.
// - The model ignores queue-header dwords 5-9 (KGSL: the firmware does not rely on them).
// - The response queue is padded to 4 dwords with 0xfafafafa on HFI v2, as the host pads the command queue (section 10.2).
// - An OOB set is acknowledged at once (a real GMU powers GX first: tests delay it with `oob_delay_us` through FakeDriverTime::at when needed).
#pragma once
#include <stdint.h>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>
#include "FakeDriverTime.hpp"
#include "RegisterModel.hpp"

namespace drivertest {

class FakeAdrenoGmuFirmware {
 public:
  // GMU registers (dword numbers in the GPU numbering, AdrenoGmu.Registers.md section 2).
  static constexpr uint32_t kCm3Sysreset = 0x1f800, kCm3FwInitResult = 0x1f81c, kCoreFwVersion = 0x1d3f8;
  static constexpr uint32_t kHfiCtrlStatus = 0x1f980, kHfiQtblAddr = 0x1f985, kHfiCtrlInit = 0x1f986;
  static constexpr uint32_t kGmu2HostInfo = 0x1f992, kGmu2HostClr = 0x1f991, kHost2GmuSet = 0x1f994;
  static constexpr uint32_t kHeaderTypeAck = 1, kHeaderTypeAckV1 = 2;
  static constexpr uint32_t kRsccControlReq = 0x23b07, kRsccControlAck = 0x23b08, kCxBusyStatus = 0x23b0c;
  static constexpr uint32_t kBootSlumberOption = 0x1cbf8, kDcvsReturn = 0x1cbff, kRpmhPowerStateA6xx = 0x1f8ec;
  static constexpr uint32_t kRsccStatus0 = 0x4, kRsccSeqBusy = 0x101;
  static constexpr uint32_t kPrepareSlumber = 33;

  enum class Scheme { Legacy, V2, Rgmu };
  struct Oob {
    uint32_t set, ack, clear;
  };
  struct Message {
    uint32_t id, sequence, type;
    std::vector<uint32_t> payload;
    uint32_t header = 0;   // as written, the NOP / RECORD flags (bits 18-19) included
    uint32_t flags() const { return header & (3u << 18); }
  };
  // How the model answers one message id.
  struct Answer {
    uint32_t error = 0;            // dword 2
    uint32_t status = 0;           // dword 3 (HFI 2.5)
    std::vector<uint32_t> payload;
    bool silent = false;           // never acknowledged
    bool error_message_first = false;   // an ERR (id 100) message precedes the acknowledgement
    bool stale_ack_first = false;       // an acknowledgement with another sequence number precedes it
  };

  FakeAdrenoGmuFirmware(RegisterModel& gmu, uint64_t gmu_offset, Scheme scheme) : gmu_(gmu), gmu_offset_(gmu_offset), scheme_(scheme) {
    gmu_.define(byte(kGmu2HostClr)).clears(byte(kGmu2HostInfo));
    gmu_.define(byte(kHost2GmuSet)).on_write([this](uint64_t value) { on_host_interrupt(static_cast<uint32_t>(value)); });
    gmu_.define(byte(kCm3Sysreset)).on_write([this](uint64_t value) { on_sysreset(static_cast<uint32_t>(value)); });
    gmu_.define(byte(kHfiCtrlInit)).on_write([this](uint64_t value) {
      if ((value & 1) && hfi_starts) gmu_.poke_bits(byte(kHfiCtrlStatus), 1);
    });
    gmu_.define(byte(kHfiQtblAddr)).on_write([this](uint64_t value) { table_gmu_address_ = static_cast<uint32_t>(value); });
  }

  uint64_t byte(uint32_t reg) const { return uint64_t{reg} * 4 - gmu_offset_; }

  // The RSC as the firmware side drives it (section 15.8, 15.6): RSCC_CONTROL_REQ = 1 puts it to sleep (RSC_STATUS0_DRV0 `sleep_bit` set),
  // 2 wakes it (RSCC_CONTROL_ACK bit 1, SEQ_BUSY_DRV0 0, the status bit cleared). The TCS status registers (`tcs_status`, RSCC dword offsets)
  // read idle unless listed in `busy_tcs`. `base` is where the RSCC starts in `rscc` (bytes): 0 for the `rscc` resource, 0x23000 in the `gmu`
  // window of the A630 and A640 families, 0x50000 in the GPU block of A8xx (section 4.1).
  void attach_rscc(RegisterModel& rscc, uint32_t sleep_bit, std::vector<uint32_t> tcs_status, uint64_t base = 0) {
    rscc_ = &rscc;
    rscc_base_ = base;
    rscc_sleep_bit_ = sleep_bit;
    for (uint32_t reg : tcs_status) rscc.define(base + uint64_t{reg} * 4).on_read([this, reg](uint64_t) -> uint64_t { return busy_tcs.count(reg) ? 0 : 1; });
    gmu_.define(byte(kRsccControlReq)).on_write([this](uint64_t value) {
      if (value == 1 && rsc_answers) {
        rscc_->poke_bits(rscc_base_ + kRsccStatus0 * 4, 1u << rscc_sleep_bit_);
        ++rsc_sleeps;
      }
      if (value == 2 && rsc_answers) {
        rscc_->poke_bits(rscc_base_ + kRsccStatus0 * 4, 0, 1u << rscc_sleep_bit_);
        rscc_->poke(rscc_base_ + kRsccSeqBusy * 4, 0);
        gmu_.poke_bits(byte(kRsccControlAck), 1u << 1);
        ++rsc_wakes;
      }
      if (value == 0) gmu_.poke_bits(byte(kRsccControlAck), 0, 1u << 1);
    });
  }
  std::set<uint32_t> busy_tcs;
  bool rsc_answers = true;
  uint32_t rsc_sleeps = 0, rsc_wakes = 0;

  // Slumber as the firmware sees it (section 15.5): PREPARE_SLUMBER (v2) or the BOOT_SLUMBER OOB with BOOT_SLUMBER_OPTION = 1 (legacy, which then
  // reports RPMH_POWER_STATE 0xf) ends GPU activity: GPU_CX_BUSY_STATUS bit 30 clears unless `stays_busy`.
  bool stays_busy = false;
  uint32_t slumbers = 0;
  // Legacy DCVS (section 15.3): what DCVS_RETURN reads after the DCVS OOB.
  uint32_t dcvs_return = 0;
  uint32_t dcvs_requests = 0;

  // The host view of the `hfi` buffer and its GMU address (what HFI_QTBL_ADDR will hold).
  void set_hfi_memory(uint8_t* memory, uint32_t bytes, uint32_t gmu_address) {
    memory_ = memory;
    memory_bytes_ = bytes;
    memory_gmu_address_ = gmu_address;
    table_gmu_address_ = gmu_address;
  }
  // HFI 2.5 status words in acknowledgements.
  bool with_status = false;
  // The boot handshake the firmware answers with (section 7.4 step 12) and whether it answers at all.
  uint32_t handshake = 0x100;
  bool boots = true;
  bool hfi_starts = true;
  bool oob_answers = true;
  std::set<uint32_t> oob_ignored;   // set bits the model never acknowledges

  std::map<uint32_t, Answer> answers;
  std::vector<Message> received;
  std::set<uint32_t> held_requests;     // OOB requests (by set bit) set and not yet cleared
  std::vector<uint32_t> oob_log;        // every OOB bit written, in order
  uint32_t doorbells = 0, boots_seen = 0;
  std::vector<std::string> violations;  // protocol errors the model saw (bad queue headers, overflows)

  // A HWSCHED firmware model (tests/FakeAdrenoGmuHwsched.hpp) sees every message first; true: it handled the message and answers itself.
  std::function<bool(const Message&)> intercept;
  // Puts a message into the response queue and raises MSGQ (requests of the GMU and deferred acknowledgements).
  void send_to_host(const std::vector<uint32_t>& words) {
    respond(queue_header(1), words);
    gmu_.poke_bits(byte(kGmu2HostInfo), 1);
  }
  // The acknowledgement `answer` gives `message` (header, its header, dword 2, status, payload).
  std::vector<uint32_t> acknowledgement(const Message& message, const Answer& answer) const { return ack(message, message.header, answer); }
  static uint32_t header_of(uint32_t id, uint32_t dwords, uint32_t type, uint32_t sequence) { return make_header(id, dwords, type, sequence); }

 private:
  static constexpr uint32_t kTableHeaderDwords = 6, kQueueHeaderDwords = 12;
  static constexpr uint32_t kReadIndex = 10, kWriteIndex = 11, kSize = 3, kAddress = 1;

  uint32_t* word_at(uint32_t gmu_address) {
    if (!memory_ || gmu_address < memory_gmu_address_ || gmu_address - memory_gmu_address_ + 4 > memory_bytes_ || (gmu_address & 3)) return nullptr;
    return reinterpret_cast<uint32_t*>(memory_ + (gmu_address - memory_gmu_address_));
  }
  uint32_t load(uint32_t gmu_address) {
    uint32_t* p = word_at(gmu_address);
    if (!p) {
      violations.push_back("read outside the hfi buffer");
      return 0;
    }
    return __atomic_load_n(p, __ATOMIC_ACQUIRE);
  }
  void store(uint32_t gmu_address, uint32_t value) {
    uint32_t* p = word_at(gmu_address);
    if (!p) {
      violations.push_back("write outside the hfi buffer");
      return;
    }
    __atomic_store_n(p, value, __ATOMIC_RELEASE);
  }
  uint32_t queue_header(uint32_t queue) const { return table_gmu_address_ + (kTableHeaderDwords + queue * kQueueHeaderDwords) * 4; }

  void on_sysreset(uint32_t value) {
    if (value & 1) {
      in_reset_ = true;
      gmu_.poke(byte(kCm3FwInitResult), 0);
      return;
    }
    if (in_reset_ && boots) {
      ++boots_seen;
      gmu_.poke(byte(kCm3FwInitResult), handshake);
    }
    in_reset_ = false;
  }

  Oob oob_for_set(uint32_t bit, bool* found) const {
    *found = true;
    switch (scheme_) {
      case Scheme::Legacy:
        if (bit == 16) return {16, 24, 24};
        if (bit == 17) return {17, 25, 25};
        if (bit == 22) return {22, 30, 30};
        if (bit == 23) return {23, 31, 31};
        break;
      case Scheme::V2:
        if (bit == 30) return {30, 31, 31};
        if (bit == 28) return {28, 30, 29};
        break;
      case Scheme::Rgmu:
        if (bit == 16 || bit == 17) return {bit, bit, bit + 8};
        break;
    }
    *found = false;
    return {0, 0, 0};
  }
  bool is_clear_bit(uint32_t bit, uint32_t* set_bit) const {
    for (uint32_t candidate : held_requests) {
      bool found = false;
      const Oob oob = oob_for_set(candidate, &found);
      if (found && oob.clear == bit) {
        *set_bit = candidate;
        return true;
      }
    }
    return false;
  }

  void on_host_interrupt(uint32_t value) {
    if (value & 1) {
      ++doorbells;
      process_commands();
    }
    for (uint32_t bit = 1; bit < 32; ++bit) {
      if (!(value & (1u << bit))) continue;
      oob_log.push_back(bit);
      uint32_t set_bit = 0;
      if (is_clear_bit(bit, &set_bit)) {
        held_requests.erase(set_bit);
        continue;
      }
      bool found = false;
      const Oob oob = oob_for_set(bit, &found);
      if (!found) {
        violations.push_back("unknown OOB bit " + std::to_string(bit));
        continue;
      }
      held_requests.insert(bit);
      if (scheme_ == Scheme::Legacy && bit == 22 && gmu_.peek(byte(kBootSlumberOption)) == 1) {
        gmu_.poke(byte(kRpmhPowerStateA6xx), 0xf);
        end_activity();
      }
      if (scheme_ == Scheme::Legacy && bit == 23) {
        ++dcvs_requests;
        gmu_.poke(byte(kDcvsReturn), dcvs_return);
      }
      if (oob_answers && !oob_ignored.count(bit)) gmu_.poke_bits(byte(kGmu2HostInfo), 1u << oob.ack);
    }
  }

  void process_commands() {
    const uint32_t command = queue_header(0), response = queue_header(1);
    const uint32_t size = load(command + kSize * 4), base = load(command + kAddress * 4);
    uint32_t read = load(command + kReadIndex * 4);
    const uint32_t write = load(command + kWriteIndex * 4);
    if (size == 0 || read >= size || write >= size) {
      violations.push_back("bad command queue header");
      return;
    }
    bool answered = false;
    while (read != write) {
      const uint32_t header = load(base + read * 4);
      const uint32_t dwords = (header >> 8) & 0xff;
      if (dwords == 0) {
        violations.push_back("message of size 0");
        return;
      }
      Message message{header & 0xff, header >> 20, (header >> 16) & 0x3, {}, header};
      for (uint32_t i = 1; i < dwords; ++i) message.payload.push_back(load(base + ((read + i) % size) * 4));
      read = (read + dwords) % size;
      // HFI v2 pads each message to a multiple of 4 dwords with 0xfafafafa.
      if (scheme_ != Scheme::Legacy) {
        while (read % 4 != 0 && read != write) {
          if (load(base + read * 4) != 0xfafafafau) violations.push_back("bad padding");
          read = (read + 1) % size;
        }
      }
      received.push_back(message);
      if (intercept && intercept(message)) continue;
      if (message.id == kPrepareSlumber && !(answers.count(message.id) && answers[message.id].silent)) end_activity();
      const Answer answer = answers.count(message.id) ? answers[message.id] : Answer{};
      if (answer.silent) continue;
      if (answer.error_message_first) respond(response, {make_header(100, 3, 0, 0), 0x00010002u, 0});
      if (answer.stale_ack_first) respond(response, ack(message, header ^ (1u << 20), answer));
      respond(response, ack(message, header, answer));
      answered = true;
    }
    store(command + kReadIndex * 4, read);
    if (answered) gmu_.poke_bits(byte(kGmu2HostInfo), 1);
  }

  void end_activity() {
    ++slumbers;
    if (!stays_busy) gmu_.poke_bits(byte(kCxBusyStatus), 0, 1u << 30);
  }

  static uint32_t make_header(uint32_t id, uint32_t dwords, uint32_t type, uint32_t sequence) {
    return (id & 0xff) | ((dwords & 0xff) << 8) | ((type & 0xf) << 16) | ((sequence & 0xfff) << 20);
  }
  std::vector<uint32_t> ack(const Message& message, uint32_t echoed, const Answer& answer) const {
    std::vector<uint32_t> words{0, echoed, answer.error};
    if (with_status) words.push_back(answer.status);
    words.insert(words.end(), answer.payload.begin(), answer.payload.end());
    const bool v1 = scheme_ == Scheme::Legacy;
    words[0] = make_header(v1 ? 126 : message.id, static_cast<uint32_t>(words.size()), v1 ? kHeaderTypeAckV1 : kHeaderTypeAck, message.sequence);
    return words;
  }
  void respond(uint32_t header, const std::vector<uint32_t>& words) {
    const uint32_t size = load(header + kSize * 4), base = load(header + kAddress * 4);
    const uint32_t read = load(header + kReadIndex * 4);
    uint32_t write = load(header + kWriteIndex * 4);
    const uint32_t padded = scheme_ == Scheme::Legacy ? static_cast<uint32_t>(words.size()) : (static_cast<uint32_t>(words.size()) + 3) & ~3u;
    const uint32_t free = (read + size - write - 1) % size;
    if (free < padded) {
      violations.push_back("response queue full");
      return;
    }
    for (uint32_t i = 0; i < padded; ++i) {
      store(base + write * 4, i < words.size() ? words[i] : 0xfafafafau);
      write = (write + 1) % size;
    }
    store(header + kWriteIndex * 4, write);
  }

  RegisterModel& gmu_;
  uint64_t gmu_offset_;
  Scheme scheme_;
  uint8_t* memory_ = nullptr;
  uint32_t memory_bytes_ = 0, memory_gmu_address_ = 0, table_gmu_address_ = 0;
  bool in_reset_ = false;
  RegisterModel* rscc_ = nullptr;
  uint64_t rscc_base_ = 0;
  uint32_t rscc_sleep_bit_ = 16;
};

}  // namespace drivertest
