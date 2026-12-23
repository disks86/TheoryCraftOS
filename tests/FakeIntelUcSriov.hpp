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

// The GuC as an SR-IOV VF sees it over MMIO (docs/Hardware/Intel/GuCHuC.SrIov.md 2), for the GuC/HuC unit's tests: VF2GUC_VF_RESET,
// VF2GUC_MATCH_VERSION and VF2GUC_QUERY_SINGLE_KLV, plugged into FakeIntelUcCtGuc::other_mmio (which answers the CT registration). Action
// codes, keys and the reply layouts are typed in from the document's tables, not taken from the unit's headers.
//
// Assumptions of this model (not stated in the document):
//   - MATCH_VERSION: with `use_reply_version`, `reply_version` is the answer whatever was asked; otherwise the GuC answers with its own
//     version (`own_*`) and leaves the decision to the VF.
//   - A KLV that is not in `klvs` is answered with length 0 (as for an unprovisioned key).
//   - `lose_resets` drops that many VF_RESET requests (no answer at all: the transport reports them lost).
//   - RESFIX_START / RESFIX_DONE (9.2): the marker is header bits 27:16; DONE must carry the marker of the last START (when one was sent);
//     `migrate_again` answers that many DONEs with VF_MIGRATED (0x107); `resfix_data` answers with DATA0 1 (a protocol error for the VF).
#pragma once
#include <stdint.h>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace drivertest {

class FakeIntelUcVfMmio {
 public:
  static constexpr uint32_t kSuccess = 0xF0000000u, kFailure = 0xE0000000u;
  static constexpr uint32_t kVfReset = 0x5507, kMatchVersion = 0x5500, kQueryKlv = 0x5509;
  static constexpr uint32_t kResfixStart = 0x550F, kResfixDone = 0x5508;

  uint8_t own_branch = 0, own_major = 1, own_minor = 27, own_patch = 3;
  bool use_reply_version = false;
  uint32_t reply_version = 0;          // the whole dword 1 of the answer
  std::map<uint16_t, std::vector<uint32_t>> klvs;   // key -> value dwords
  std::map<uint16_t, uint32_t> klv_extra_header;    // key -> bits ORed into the answer's header (MBZ tests)
  std::map<uint16_t, uint32_t> klv_length;          // key -> the length to report instead of the value's
  std::map<uint16_t, uint16_t> klv_fail;            // key -> answer RESPONSE_FAILURE with this error
  uint32_t lose_resets = 0;
  bool fail_reset = false;
  uint32_t migrate_again = 0;
  bool resfix_data = false;
  bool fail_resfix_start = false;

  std::vector<uint32_t> handle(const std::vector<uint32_t>& request) {
    std::lock_guard<std::mutex> guard(mutex_);
    requests_.push_back(request);
    const uint32_t action = request[0] & 0xFFFF;
    if (action == kVfReset) {
      ++reset_requests_;
      if (lose_resets > 0) {
        --lose_resets;
        return {};
      }
      if (fail_reset) return {kFailure | 0x30};
      return {kSuccess};
    }
    if (action == kMatchVersion) {
      ++match_requests_;
      if (use_reply_version) {
        asked_.push_back(request[1]);
        return {kSuccess, reply_version};
      }
      asked_.push_back(request[1]);
      return {kSuccess, uint32_t{own_branch} << 24 | uint32_t{own_major} << 16 | uint32_t{own_minor} << 8 | own_patch};
    }
    if (action == kResfixStart || action == kResfixDone) {
      const uint32_t marker = request[0] >> 16 & 0xFFF;
      resfix_.push_back(action << 16 | marker);
      if (action == kResfixStart) {
        if (marker == 0) violations_.push_back("RESFIX_START with marker 0");
        started_marker_ = marker;
        if (fail_resfix_start) return {kFailure | 0x30};
        return {kSuccess | (resfix_data ? 1u : 0u)};
      }
      if (started_marker_ != marker) violations_.push_back("RESFIX_DONE with another marker than RESFIX_START");
      if (migrate_again > 0) {
        --migrate_again;
        return {kFailure | 0x107};
      }
      ++fixups_done_;
      return {kSuccess | (resfix_data ? 1u : 0u)};
    }
    if (action == kQueryKlv) {
      const uint16_t key = static_cast<uint16_t>(request[1] & 0xFFFF);
      keys_.push_back(key);
      if (klv_fail.count(key)) return {kFailure | klv_fail[key]};
      std::vector<uint32_t> value;
      if (klvs.count(key)) value = klvs[key];
      uint32_t length = static_cast<uint32_t>(value.size());
      if (klv_length.count(key)) length = klv_length[key];
      uint32_t header = kSuccess | (length & 0xFFFF);
      if (klv_extra_header.count(key)) header |= klv_extra_header[key];
      std::vector<uint32_t> reply = {header};
      for (uint32_t i = 0; i < 3; ++i) reply.push_back(i < value.size() ? value[i] : 0);
      return reply;
    }
    return {kFailure | 0x30};
  }

  std::vector<uint16_t> keys() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return keys_;
  }
  std::vector<std::vector<uint32_t>> requests() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return requests_;
  }
  uint32_t reset_requests() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return reset_requests_;
  }
  std::vector<uint32_t> asked() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return asked_;
  }
  uint32_t match_requests() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return match_requests_;
  }
  // RESFIX requests as (action << 16 | marker).
  std::vector<uint32_t> resfix() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return resfix_;
  }
  uint32_t fixups_done() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return fixups_done_;
  }
  std::vector<std::string> violations() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return violations_;
  }
  void clear_log() {
    std::lock_guard<std::mutex> guard(mutex_);
    keys_.clear();
    requests_.clear();
    asked_.clear();
    resfix_.clear();
    reset_requests_ = match_requests_ = 0;
  }

  // A provisioned VF: GGTT [start, start + size), contexts and doorbells.
  void provision(uint64_t start, uint64_t size, uint32_t contexts, uint32_t doorbells) {
    klvs[0x0001] = {static_cast<uint32_t>(start), static_cast<uint32_t>(start >> 32)};
    klvs[0x0002] = {static_cast<uint32_t>(size), static_cast<uint32_t>(size >> 32)};
    klvs[0x0004] = {contexts};
    klvs[0x0006] = {doorbells};
  }

 private:
  mutable std::mutex mutex_;
  std::vector<std::vector<uint32_t>> requests_;
  std::vector<uint16_t> keys_;
  std::vector<uint32_t> asked_;   // MATCH_VERSION dword 1 of every request (also with use_reply_version)
  uint32_t reset_requests_ = 0, match_requests_ = 0;
  std::vector<uint32_t> resfix_;
  std::vector<std::string> violations_;
  uint32_t started_marker_ = 0, fixups_done_ = 0;
};

}  // namespace drivertest
