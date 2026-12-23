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

// The QSM firmware's side of the NNC commands (docs/Hardware/Qualcomm/CloudAi100.md 10.3, 10.3.1, 10.3.2, 11.2; layouts in CloudAi100.Nnc.md),
// plugged into the QSM model (tests/FakeQcomAicQsm.hpp) as its passthrough answer. Offsets are written out here from the companion's tables, not
// taken from the unit's generated header, so a wrong offset on either side shows up as a mismatch.
//
// Assumptions of this model:
// - Every command must be a multiple of 8 bytes, at least its layout's size, and carry zero padding. Strings must be NUL-terminated in their field.
// - LOAD_CONSTANTS / LOAD_CONSTANTS_PAYLOAD must carry tag 300 and LOAD_ELF tag 100 (10.3.2); the data arrives in the DMA transaction of the
//   same message (checked by the test through the QSM model's `received`). IDs are handed out from 1.
// - ACTIVATE needs a loaded ELF and constants (else NNC_STATUS_RESOURCE_NOT_FOUND, -11); its virtual channel is the DBC the QSM model will take
//   for the activate transaction that follows (its lowest free one), or `vc_override`.
// - DEACTIVATE with opt_vc_teardown adds DEACTIVATE_FROM_DEV {status 0, the activation's DBC} to the same answer (10.2.5).
// - `status_for[type]` replaces the NNC status of the answer to command `type` (an injected failure).
// - Long-running (10.3.1): a command whose type is in `long_running` is answered WORK_IN_PROGRESS {63, transaction ID, 0}; each PROGRESS_CHECK
//   (64) carrying that ID is answered WORK_IN_PROGRESS again `rounds - 1` times, then with the real answer. With `new_id_each_round` every
//   WORK_IN_PROGRESS carries a fresh ID. DELAYED_STATUS (62) always runs this flow, with as many rounds as its delay in seconds.
#pragma once
#include <stdint.h>
#include <algorithm>
#include <map>
#include <set>
#include <string>
#include <vector>
#include "FakeQcomAicQsm.hpp"

namespace drivertest {

class FakeQcomAicNnc {
 public:
  using Bytes = std::vector<uint8_t>;
  struct Activation {
    uint32_t elf = 0, constants = 0, dbc = 0;
    int32_t state = 1;
  };
  std::map<uint32_t, Bytes> constants;   // id -> descriptor
  std::map<uint32_t, uint64_t> constants_bytes;
  std::map<uint32_t, std::string> elfs;  // id -> network name
  std::map<uint32_t, Activation> activations;
  std::map<int32_t, std::string> groups;
  std::map<uint32_t, int32_t> status_for;
  std::set<uint32_t> long_running;
  uint32_t rounds = 2;
  bool new_id_each_round = false;
  int64_t vc_override = -1;
  Bytes status_info;                     // 496 bytes of host_api_info_data_t; zeros if empty
  std::vector<uint32_t> commands;        // every command type seen, progress checks included
  std::vector<uint32_t> progress_ids;
  std::vector<std::string> violations;

  FakeQcomAicNnc(FakeQcomAicQsm& qsm) : qsm_(qsm) {
    qsm.passthrough = [this](const Bytes& p) { return answer(p); };
  }

  static void put32(Bytes& m, uint32_t v) { FakeQcomAicQsm::put32(m, v); }
  static void put64(Bytes& m, uint64_t v) { FakeQcomAicQsm::put64(m, v); }
  static uint32_t word(const Bytes& m, size_t at) { return at + 4 <= m.size() ? FakeQcomAicQsm::word(m, at) : 0; }
  static uint64_t dword(const Bytes& m, size_t at) { return word(m, at) | (uint64_t{word(m, at + 4)} << 32); }

 private:
  Bytes answer(const Bytes& c) {
    const uint32_t type = word(c, 0);
    commands.push_back(type);
    if (c.size() % 8 != 0 || c.size() < 8) violations.push_back("command of " + std::to_string(c.size()) + " bytes");
    if (type == 64) {   // PROGRESS_CHECK_REQ {type, transaction_id}
      const uint32_t id = word(c, 4);
      progress_ids.push_back(id);
      if (!pending_valid_ || id != pending_id_) {
        violations.push_back("PROGRESS_CHECK for transaction " + std::to_string(id) + " not in progress");
        return plain(12, -6);   // an answer the host must refuse (not of the type it waits for)
      }
      if (--left_ > 0) return in_progress();
      pending_valid_ = false;
      return pending_;
    }
    Bytes final_answer = handle(type, c);
    if (type == 62 || long_running.count(type)) {
      pending_ = final_answer;
      pending_valid_ = true;
      pending_id_ = 0;   // a fresh transaction ID for each long-running command
      left_ = type == 62 ? static_cast<uint32_t>(c[4] | (c[5] << 8)) : rounds;
      if (left_ == 0) {
        pending_valid_ = false;
        return final_answer;
      }
      return in_progress();
    }
    return final_answer;
  }

  Bytes in_progress() {
    if (new_id_each_round || pending_id_ == 0) pending_id_ = next_transaction_++;
    Bytes r;
    put32(r, 63);
    put32(r, pending_id_);
    put64(r, 0);
    return r;
  }
  int32_t injected(uint32_t type, int32_t otherwise) const {
    auto it = status_for.find(type);
    return it == status_for.end() ? otherwise : it->second;
  }
  Bytes plain(uint32_t type, int32_t status) {
    Bytes r;
    put32(r, type);
    put32(r, static_cast<uint32_t>(status));
    return r;
  }
  bool need(const Bytes& c, size_t bytes, const char* what) {
    if (c.size() >= bytes) return true;
    violations.push_back(std::string(what) + " shorter than its layout");
    return false;
  }
  bool zero(const Bytes& c, size_t at, size_t n, const char* what) {
    for (size_t i = at; i < at + n && i < c.size(); ++i)
      if (c[i]) {
        violations.push_back(std::string(what) + " padding not zero");
        return false;
      }
    return true;
  }
  std::string name_at(const Bytes& c, size_t at) {
    std::string s;
    size_t i = at;
    for (; i < at + 64 && i < c.size() && c[i]; ++i) s.push_back(static_cast<char>(c[i]));
    if (i >= at + 64) violations.push_back("name not NUL-terminated");
    return s;
  }
  uint32_t lowest_free_dbc() const {
    if (vc_override >= 0) return static_cast<uint32_t>(vc_override);
    for (uint32_t d = 0; d < 16; ++d)
      if (!qsm_.dbc_used[d]) return d;
    return 16;
  }

  Bytes handle(uint32_t type, const Bytes& c) {
    switch (type) {
      case 13:   // STATUS {type, info_type u8, pad[3]} -> nnc_cmd_status_query_response (504)
      case 62: { // DELAYED_STATUS {type, delay u16, pad[2]}
        if (!need(c, 8, "STATUS")) return {};
        if (type == 13) (void)zero(c, 5, 3, "STATUS");
        if (type == 62) (void)zero(c, 6, 2, "DELAYED_STATUS");
        Bytes r;
        put32(r, 14);
        put32(r, static_cast<uint32_t>(injected(13, 0)));
        Bytes info = status_info;
        info.resize(496, 0);
        r.insert(r.end(), info.begin(), info.end());
        return r;
      }
      case 1: {  // LOAD_CONSTANTS (88): type, process_id, tag, crc, data_length u64, name[64]
        if (!need(c, 88, "LOAD_CONSTANTS")) return {};
        if (word(c, 8) != 300) violations.push_back("LOAD_CONSTANTS tag not 300");
        (void)name_at(c, 24);
        const uint32_t id = next_id_++;
        constants[id] = {};
        constants_bytes[id] = dword(c, 16);
        return load_answer(2, id, injected(1, 0));
      }
      case 15: { // LOAD_CONSTANTS_EX (80 + descriptor): type, process_id, name[64] at 8, descriptor_len at 72, pad, descriptor at 80
        if (!need(c, 80, "LOAD_CONSTANTS_EX")) return {};
        (void)name_at(c, 8);
        (void)zero(c, 76, 4, "LOAD_CONSTANTS_EX");
        const uint32_t n = word(c, 72);
        if (80 + uint64_t{n} > c.size() || (80 + n + 7) / 8 * 8 != c.size()) violations.push_back("LOAD_CONSTANTS_EX descriptor length");
        (void)zero(c, 80 + n, c.size() > 80 + n ? c.size() - 80 - n : 0, "LOAD_CONSTANTS_EX tail");
        const uint32_t id = next_id_++;
        constants[id] = Bytes(c.begin() + 80, c.begin() + static_cast<long>(std::min<size_t>(c.size(), 80 + n)));
        return load_answer(2, id, injected(15, 0));
      }
      case 16: { // LOAD_CONSTANTS_PAYLOAD (32): type, process_id, tag, constants_id, data_length u64, offset u64
        if (!need(c, 32, "LOAD_CONSTANTS_PAYLOAD")) return {};
        if (word(c, 8) != 300) violations.push_back("LOAD_CONSTANTS_PAYLOAD tag not 300");
        const uint32_t id = word(c, 12);
        if (!constants.count(id)) return load_answer(2, id, -11);
        constants_bytes[id] += dword(c, 16);
        return load_answer(2, id, injected(16, 0));
      }
      case 3: {  // LOAD_ELF (96): type, tag, process_id, metadata_crc, name[64] at 16, data_length u64 at 80, fb crc at 88, pad[4]
        if (!need(c, 96, "LOAD_ELF")) return {};
        if (word(c, 4) != 100) violations.push_back("LOAD_ELF tag not 100");
        (void)zero(c, 92, 4, "LOAD_ELF");
        const uint32_t id = next_id_++;
        elfs[id] = name_at(c, 16);
        Bytes r;
        put32(r, 4);
        put32(r, id);
        put32(r, static_cast<uint32_t>(injected(3, 0)));
        put32(r, 0);
        return r;
      }
      case 9: {  // ACTIVATE (48) -> nnc_cmd_activate_response (96)
        if (!need(c, 48, "ACTIVATE")) return {};
        (void)zero(c, 41, 7, "ACTIVATE");
        const uint32_t constants_id = word(c, 8), elf_id = word(c, 12);
        int32_t status = injected(9, 0);
        if (status == 0 && (!elfs.count(elf_id) || !constants.count(constants_id))) status = -11;
        if (word(c, 32) > 2) status = -6;
        Bytes r;
        put32(r, 10);
        put32(r, static_cast<uint32_t>(status));
        const uint32_t id = status == 0 ? next_id_++ : 0;
        const uint32_t vc = lowest_free_dbc();
        if (status == 0) activations[id] = Activation{elf_id, constants_id, vc, static_cast<int32_t>(word(c, 32))};
        put32(r, id);
        put32(r, vc);
        put64(r, 0x1000'0000ull + vc * 0x100'0000ull);   // static_ddr_base
        put64(r, 0x2000'0000ull);                        // dynamic_ddr_base
        put64(r, 0x3000'0000ull + vc);                   // mcid_base
        put64(r, 0x4000'0000ull);                        // mcid_base_dma_cmd
        put32(r, word(c, 36));                           // dma_type
        put32(r, 0x3);                                   // pc_mask
        put64(r, 0x5000'0000ull);                        // cmd_nsp_base_polling_addr
        put32(r, 64);
        put32(r, 0xabcd);
        put64(r, 0x6000'0000ull);                        // cmd_doorbell_addr
        r.push_back(4);                                  // cmd_doorbell_length (80)
        r.push_back(1);                                  // cmd_doorbell_valid (81)
        r.push_back(0);
        r.push_back(0);
        put32(r, 0xf0);                                  // nspMask (84)
        put64(r, 0);                                     // padding (88..96)
        return r;
      }
      case 11: { // DEACTIVATE (16): type, activation_id, opt_vc_teardown, pad
        if (!need(c, 16, "DEACTIVATE")) return {};
        const uint32_t id = word(c, 4);
        int32_t status = injected(11, 0);
        if (status == 0 && !activations.count(id)) status = -87;   // NO_NW_TO_DEACTIVATE
        if (status == 0) {
          const uint32_t dbc = activations[id].dbc;
          activations.erase(id);
          if (word(c, 8) == 1) {
            Bytes t;
            for (uint32_t w : {11u, 16u, 0u, dbc}) put32(t, w);
            qsm_.extra.insert(qsm_.extra.end(), t.begin(), t.end());
            if (dbc < 16) qsm_.dbc_used[dbc] = false;
          }
        }
        return plain(12, status);
      }
      case 7: {  // UNLOAD_ELF {type, elf_id}
        if (!need(c, 8, "UNLOAD_ELF")) return {};
        const uint32_t id = word(c, 4);
        int32_t status = injected(7, elfs.count(id) ? 0 : -11);
        for (const auto& a : activations)
          if (a.second.elf == id) status = -9;
        if (status == 0) elfs.erase(id);
        return plain(8, status);
      }
      case 5: {  // UNLOAD_CONSTANTS {type, constants_id}
        if (!need(c, 8, "UNLOAD_CONSTANTS")) return {};
        const uint32_t id = word(c, 4);
        int32_t status = injected(5, constants.count(id) ? 0 : -11);
        for (const auto& a : activations)
          if (a.second.constants == id) status = -9;
        if (status == 0) constants.erase(id);
        return plain(6, status);
      }
      case 36: { // ACTIVATE_STATE_CMD (72): type, num_cmds, 8 x {acid, cmd}
        if (!need(c, 72, "ACTIVATE_STATE_CMD")) return {};
        const uint32_t n = word(c, 4);
        int32_t status = injected(36, 0);
        if (n == 0 || n > 8) status = -6;
        for (uint32_t i = 0; i < n && i < 8 && status == 0; ++i) {
          const uint32_t acid = word(c, 8 + 8 * i), cmd = word(c, 12 + 8 * i);
          if (!activations.count(acid) || cmd > 2) status = -6;
          else activations[acid].state = static_cast<int32_t>(cmd);
        }
        for (uint32_t i = n; i < 8; ++i)
          if (word(c, 8 + 8 * i) || word(c, 12 + 8 * i)) violations.push_back("ACTIVATE_STATE_CMD unused entries not zero");
        return plain(37, status);
      }
      case 32: { // RESOURCE_INFO (16): type, process_id, res_grp_id, pad -> 56 bytes
        if (!need(c, 16, "RESOURCE_INFO")) return {};
        Bytes r;
        put32(r, 33);
        put32(r, word(c, 8));
        put32(r, 16 * 1024 * 1024);   // dram_total (KiB)
        put32(r, 12 * 1024 * 1024);   // dram_free
        put32(r, 7);                  // fragmentation
        for (uint8_t b : {16, 15, 16, 14}) r.push_back(b);   // vc total/free, nsp total/free
        put32(r, 4096);               // mcid
        put32(r, 4000);
        put32(r, 32);                 // semaphores
        put32(r, 30);
        r.push_back(8);               // pc_total (32)
        r.push_back(2);               // pc_reserved (33)
        for (int i = 0; i < 6; ++i) r.push_back(0);
        put32(r, static_cast<uint32_t>(injected(32, 0)));   // status (48)
        put32(r, 0);
        return r;
      }
      case 34: { // PERFORMANCE_INFO (8) -> 64 bytes
        if (!need(c, 8, "PERFORMANCE_INFO")) return {};
        Bytes r;
        put32(r, 35);
        put32(r, static_cast<uint32_t>(injected(34, 0)));
        for (uint32_t hz : {1'450'000'000u, 2'133'000'000u, 1'000'000'000u, 1'600'000'000u, 800'000'000u, 0u}) put32(r, hz);
        put64(r, 400'000'000'000'000ull);   // peak compute
        put64(r, 136'000'000'000ull);       // DRAM bandwidth
        put64(r, 0);
        put64(r, 0);
        return r;
      }
      case 28: { // CREATE_RESOURCE_GROUP (72) -> 16 bytes
        if (!need(c, 72, "CREATE_RESOURCE_GROUP")) return {};
        (void)zero(c, 28, 4, "CREATE_RESOURCE_GROUP");
        (void)zero(c, 66, 6, "CREATE_RESOURCE_GROUP");
        const int32_t id = static_cast<int32_t>(next_id_++);
        groups[id] = "nsp=" + std::to_string(word(c, 12)) + " vc=" + std::to_string(word(c, 24)) + " networks=" +
                     std::to_string(c[64] | (c[65] << 8));
        Bytes r;
        put32(r, 29);
        put32(r, static_cast<uint32_t>(injected(28, 0)));
        put32(r, static_cast<uint32_t>(id));
        put32(r, 0);
        return r;
      }
      case 30: { // RELEASE_RESOURCE_GROUP {type, res_grp_id}
        if (!need(c, 8, "RELEASE_RESOURCE_GROUP")) return {};
        const int32_t id = static_cast<int32_t>(word(c, 4));
        const int32_t status = injected(30, groups.count(id) ? 0 : -11);
        groups.erase(id);
        return plain(31, status);
      }
      default: violations.push_back("unknown command type " + std::to_string(type)); return plain(0, -3);
    }
  }
  Bytes load_answer(uint32_t type, uint32_t id, int32_t status) {
    Bytes r;
    put32(r, type);
    put32(r, id);
    put32(r, static_cast<uint32_t>(status));
    put32(r, 0);
    return r;
  }

  FakeQcomAicQsm& qsm_;
  uint32_t next_id_ = 1;
  uint32_t next_transaction_ = 0x5eed0001;
  Bytes pending_;
  bool pending_valid_ = false;
  uint32_t pending_id_ = 0;
  uint32_t left_ = 0;
};

}  // namespace drivertest
