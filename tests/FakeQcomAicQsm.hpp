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

// The QSM's answers to MANAGE messages (docs/Hardware/Qualcomm/CloudAi100.md 10.2.5, 10.2.8, 10.2.9, 10.3.3), plugged into the control model
// (tests/FakeQcomAicControl.hpp) as its responder, with the DMA Bridge model (tests/FakeQcomAicDbc.hpp) behind it. Written from the document.
//
// Assumptions of this model:
// - PASSTHROUGH_TO_DEV is echoed as PASSTHROUGH_FROM_DEV unless `passthrough` gives the answer (bytes after the 8-byte transaction header).
// - DMA_XFER_TO_DEV: the pairs are read from host memory (each must lie inside a live device allocation) and appended to `received[tag]`. A
//   transfer with a nonzero chunk ID continues while `expected[tag]` bytes have not all arrived: the answer is then only DMA_XFER_CONT with the
//   bytes received so far. count 0 with tag 0 is an abort (counted). Nothing says how the QSM learns a transfer's total size (the NNC command that
//   comes with it carries it); the test tells the model.
// - ACTIVATE_TO_DEV takes the lowest free DBC (or `activate_status` / `activate_dbc` when set), tells the DMA Bridge model where the queues are,
//   and answers ACTIVATE_FROM_DEV {status, dbc_id, options}.
// - STATUS_TO_DEV answers STATUS_FROM_DEV {5, 0, status_value, flags}; TERMINATE_TO_DEV frees the handle's DBCs and answers status 0;
//   VALIDATE_PARTITION_TO_DEV answers {status 0 if the partition is in `partitions`, else 1}.
// - `extra` transactions (DEACTIVATE_FROM_DEV, say) are appended to the next answer, then cleared.
// - With `hold_vc_in_progress`, the ACTIVATE_FROM_DEV of a message whose passthrough was answered WORK_IN_PROGRESS (63, 10.3.1) is held back and
//   sent after the next passthrough answer that is not WORK_IN_PROGRESS (the document does not say where it goes: G-LRC).
#pragma once
#include <stdint.h>
#include <string.h>
#include <map>
#include <set>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "FakeQcomAicControl.hpp"
#include "FakeQcomAicDbc.hpp"

namespace drivertest {

class FakeQcomAicQsm {
 public:
  using Bytes = std::vector<uint8_t>;
  std::map<uint32_t, Bytes> received;
  std::map<uint32_t, uint64_t> expected;
  std::vector<uint32_t> chunks_seen;
  uint32_t aborts = 0;
  int64_t activate_status = 0;
  int64_t activate_dbc = -1;
  uint32_t status_value = 0;
  std::set<int32_t> partitions;
  std::function<Bytes(const Bytes& payload)> passthrough;
  Bytes extra;
  bool hold_vc_in_progress = false;
  Bytes held;
  bool dbc_used[16] = {};
  uint32_t dbc_owner[16] = {};
  std::vector<uint32_t> terminated;
  std::vector<std::string> violations;

  FakeQcomAicQsm(FakeQcomAicControl& control, FakeQcomAicDbc& dbc, DmaArena& arena) : dbc_(dbc), arena_(arena) {
    control.responder = [this](const Bytes& m) { return answer(m); };
  }

  static void put32(Bytes& m, uint32_t v) { FakeQcomAicControl::put32(m, v); }
  static void put64(Bytes& m, uint64_t v) { FakeQcomAicControl::put64(m, v); }
  static uint32_t word(const Bytes& m, size_t at) { return FakeQcomAicControl::word(m, at); }
  static uint64_t dword(const Bytes& m, size_t at) { return word(m, at) | (uint64_t{word(m, at + 4)} << 32); }

 private:
  Bytes answer(const Bytes& m) {
    Bytes out;
    bool holding = false;
    const uint32_t handle = word(m, 20), count = word(m, 16);
    size_t at = 32;
    for (uint32_t i = 0; i < count && at + 8 <= m.size(); ++i) {
      const uint32_t type = word(m, at), len = word(m, at + 4);
      if (len < 8 || at + len > m.size()) break;
      if (type == 4) {
        const Bytes payload(m.begin() + static_cast<long>(at + 8), m.begin() + static_cast<long>(at + len));
        const Bytes reply = passthrough ? passthrough(payload) : payload;
        put32(out, 3);
        put32(out, static_cast<uint32_t>(8 + reply.size()));
        out.insert(out.end(), reply.begin(), reply.end());
        const bool wip = reply.size() >= 4 && word(reply, 0) == 63;
        holding = wip && hold_vc_in_progress;
        if (!wip && !held.empty()) {
          out.insert(out.end(), held.begin(), held.end());
          held.clear();
        }
      } else if (type == 6) {
        const uint32_t tag = word(m, at + 8), pairs = word(m, at + 12), chunk = word(m, at + 16);
        if (len != 24 + 16 * pairs) violations.push_back("DMA transfer length does not match its pair count");
        if (pairs == 0 && tag == 0 && chunk != 0) {
          ++aborts;
          at += len;
          continue;
        }
        Bytes& got = received[tag];
        for (uint32_t p = 0; p < pairs; ++p) {
          const uint64_t address = dword(m, at + 24 + 16 * p), size = dword(m, at + 32 + 16 * p);
          if (!arena_.device_range_ok(address, size)) {
            violations.push_back("DMA pair outside device memory");
            continue;
          }
          const uint8_t* src = reinterpret_cast<const uint8_t*>(address);
          got.insert(got.end(), src, src + size);
        }
        if (chunk != 0) {
          chunks_seen.push_back(chunk);
          if (got.size() < expected[tag]) {
            Bytes cont;
            put32(cont, 18);
            put32(cont, 24);
            put32(cont, chunk);
            put32(cont, 0);
            put64(cont, got.size());
            return cont;   // the only transaction of this answer
          }
        }
      } else if (type == 9) {
        if (len != 40) violations.push_back("ACTIVATE_TO_DEV length");
        const uint64_t req = dword(m, at + 8), rsp = dword(m, at + 16);
        const uint32_t req_size = word(m, at + 24), rsp_size = word(m, at + 28), buf_len = word(m, at + 32);
        const uint64_t options = word(m, at + 36);
        if (req_size != rsp_size) violations.push_back("queue sizes differ");
        if (rsp + uint64_t{rsp_size} * 4 != req + buf_len) violations.push_back("response queue not at the end of the buffer (9.3)");
        if (!arena_.device_range_ok(req, buf_len)) violations.push_back("queue buffer outside device memory");
        uint32_t chosen = 16;
        for (uint32_t d = 0; d < 16 && chosen == 16; ++d)
          if (!dbc_used[d]) chosen = d;
        if (activate_dbc >= 0) chosen = static_cast<uint32_t>(activate_dbc);
        const uint32_t status = static_cast<uint32_t>(activate_status);
        if (status == 0 && chosen < 16) {
          dbc_used[chosen] = true;
          dbc_owner[chosen] = handle;
          dbc_.configure(chosen, req, req_size, rsp - req);
        }
        Bytes& to = holding ? held : out;
        put32(to, 8);
        put32(to, 24);
        put32(to, status);
        put32(to, chosen);
        put64(to, options);
      } else if (type == 15) {
        put32(out, 14);
        put32(out, 24);
        put32(out, 5);
        put32(out, status_value);
        put64(out, 1);
      } else if (type == 17) {
        terminated.push_back(word(m, at + 8));
        if (len != 16 || word(m, at + 8) != handle || word(m, 24) != 0) violations.push_back("TERMINATE message not as 10.2.9 says");
        for (uint32_t d = 0; d < 16; ++d)
          if (dbc_used[d] && dbc_owner[d] == handle) dbc_used[d] = false;
        for (uint32_t w : {16u, 16u, 0u, 0u}) put32(out, w);
      } else if (type == 20) {
        const int32_t part = static_cast<int32_t>(word(m, at + 8));
        for (uint32_t w : {19u, 16u, partitions.count(part) ? 0u : 1u, 0u}) put32(out, w);
      } else {
        violations.push_back("unexpected transaction type " + std::to_string(type));
      }
      at += len;
    }
    out.insert(out.end(), extra.begin(), extra.end());
    extra.clear();
    return out;
  }

  FakeQcomAicDbc& dbc_;
  DmaArena& arena_;
};

}  // namespace drivertest
