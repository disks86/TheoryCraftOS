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

// The first branch device of a DisplayPort MST topology as the DP controller sees it over AUX (FakeQcomDisplayDpMstSink) and the
// topology layer below it (FakeQcomDisplayDpMstTopology), for QcomDisplayDpMstStreamsTest.
//
// The sink keeps a packed VC payload table of 63 slots: a write of (vcpi, start, count) to 0x1c0..0x1c2 adds a payload, which must
// start right after the last one; count 0 removes the payload and moves the later ones down; (0, 0, 0x3f) clears the table. Every
// accepted update sets PAYLOAD_TABLE_UPDATE_STATUS bit 0 (cleared by writing 1); `act()` (wired to the source's DP_MST_ACT) sets bit 1.
// Knobs make it refuse AUX at one address, never set a status bit, or reject a malformed entry (it then records `protocol_errors`).
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDpMstStreams.hpp"

class FakeQcomDisplayDpMstSink final : public hardware::IDpcdAux {
 public:
  uint8_t mstm_cap = 1, mstm_ctrl = 0, status = 0;
  uint8_t slot_vcpi[64] = {};          // slot 1..63 -> VC id, 0 free
  int fail_address = -1;               // AUX at this address fails
  bool never_updated = false, never_act = false;
  int protocol_errors = 0, acts = 0;
  std::vector<std::string> log;        // "w 1c0 01 01 0a", "r 2c0", ...

  bool dpcd_read(uint32_t address, ByteView out) override {
    log.push_back(fmt("r", address, nullptr, 0));
    if (static_cast<int>(address) == fail_address) return false;
    for (uint64_t i = 0; i < out.size(); ++i) out[i] = byte_at(address + static_cast<uint32_t>(i));
    return true;
  }
  bool dpcd_write(uint32_t address, ConstByteView data) override {
    log.push_back(fmt("w", address, data.data(), data.size()));
    if (static_cast<int>(address) == fail_address) return false;
    using namespace hardware::qcom_display::dp_mst_dpcd;
    if (address == kMstmCtrl && data.size() == 1) { mstm_ctrl = data[0]; return true; }
    if (address == kPayloadTableUpdateStatus && data.size() == 1) { status &= static_cast<uint8_t>(~(data[0] & kTableUpdated)); return true; }
    if (address == kPayloadAllocateSet) {
      if (data.size() != 3) { ++protocol_errors; return true; }   // must be one transaction
      apply(data[0], data[1], data[2]);
      return true;
    }
    return true;
  }
  void act() { ++acts; if (!never_act) status |= hardware::qcom_display::dp_mst_dpcd::kActHandled; }

  // Slots of `vcpi` as (start, count); (0, 0) when absent.
  void payload(uint8_t vcpi, uint32_t* start, uint32_t* count) const {
    *start = 0, *count = 0;
    for (uint32_t s = 1; s < 64; ++s)
      if (slot_vcpi[s] == vcpi) { if (*count == 0) *start = s; ++*count; }
  }
  uint32_t used() const { uint32_t n = 0; for (uint32_t s = 1; s < 64; ++s) n += slot_vcpi[s] != 0; return n; }

 private:
  uint8_t byte_at(uint32_t address) const {
    using namespace hardware::qcom_display::dp_mst_dpcd;
    if (address == kMstmCap) return mstm_cap;
    if (address == kMstmCtrl) return mstm_ctrl;
    if (address == kPayloadTableUpdateStatus) return status;
    return 0;
  }
  void apply(uint8_t vcpi, uint8_t start, uint8_t count) {
    using namespace hardware::qcom_display::dp_mst_dpcd;
    if (vcpi == 0 && start == 0 && count == kClearAllCount) {
      memset(slot_vcpi, 0, sizeof slot_vcpi);
    } else if (count == 0) {
      uint32_t first = 0, n = 0;
      payload(vcpi, &first, &n);
      if (n == 0 || first != start) { ++protocol_errors; return; }
      for (uint32_t s = first; s < 64; ++s) slot_vcpi[s] = s + n < 64 ? slot_vcpi[s + n] : 0;
    } else {
      uint32_t first = 0, n = 0;
      payload(vcpi, &first, &n);
      if (vcpi == 0 || n != 0 || start != used() + 1 || uint32_t{start} + count - 1 > 63) { ++protocol_errors; return; }
      for (uint32_t s = start; s < uint32_t{start} + count; ++s) slot_vcpi[s] = vcpi;
    }
    if (!never_updated) status |= kTableUpdated;
  }
  static std::string fmt(const char* op, uint32_t address, const uint8_t* data, uint64_t size) {
    char buffer[64];
    snprintf(buffer, sizeof buffer, "%s %x", op, address);
    std::string s = buffer;
    for (uint64_t i = 0; i < size; ++i) { snprintf(buffer, sizeof buffer, " %02x", data[i]); s += buffer; }
    return s;
  }
};

class FakeQcomDisplayDpMstTopology final : public hardware::qcom_display::IDpMstTopology {
 public:
  struct Call { uint32_t port; uint8_t vcpi; uint32_t pbn; };
  uint32_t available = 2560;
  bool fail_enum = false, fail_allocate = false;
  std::vector<Call> allocations;

  bool available_pbn(uint32_t, uint32_t* pbn) override {
    if (fail_enum) return false;
    *pbn = available;
    return true;
  }
  bool allocate_payload(uint32_t port, uint8_t vcpi, uint32_t pbn) override {
    allocations.push_back(Call{port, vcpi, pbn});
    return !(fail_allocate && pbn != 0);
  }
};
