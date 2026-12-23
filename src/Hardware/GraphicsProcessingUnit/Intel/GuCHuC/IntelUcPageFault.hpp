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

// Recoverable page faults and access counters forwarded by the GuC (docs/Hardware/Intel/GuCHuC.md 9.2):
//   - REPORT_PAGE_FAULT_REQ_DESC (0x6002): the 4-dword fault descriptor, decoded;
//   - PAGE_FAULT_RES_DESC (0x6003): the 2-dword reply, encoded; replies are batched (up to 16 written before the tail is published once);
//   - ACCESS_COUNTER_NOTIFY (0x6004): the 4-dword access-counter descriptor, decoded, with the address Linux 6.8 xe serviced.
// The page-table work itself belongs to the memory unit; this file is the wire format.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcCt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcPlatform.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_uc {

inline constexpr uint32_t kUcPageFaultDescDwords = 4, kUcPageFaultReplyDwords = 2, kUcAccessCounterDescDwords = 4;

enum class UcFaultAccess : uint8_t { Read = 0, Write = 1, Atomic = 2, Reserved = 3 };

struct UcPageFault {
  uint8_t level = 0;            // 2:0
  uint8_t source_id = 0;        // 10:3
  bool trva = false;            // 18
  uint8_t engine_instance = 0;  // 24:19
  uint8_t engine_class = 0;     // 27:25
  uint16_t pdata = 0;           // dw0 31:28 | dw1 11:0 << 4
  uint32_t asid = 0;            // dw1 31:12
  UcFaultAccess access = UcFaultAccess::Read;
  uint8_t fault_type = 0;       // dw2 3:2
  uint8_t vf_id = 0;            // dw2 9:4
  bool prefetch = false;        // dw2 11
  uint64_t address = 0;         // dw3 << 32 | dw2 31:12 << 12
};

// False when the payload is not exactly the 4-dword descriptor.
[[nodiscard]] bool uc_decode_page_fault(ArrayView<const uint32_t> payload, UcPageFault* out);
// Xe2 and later: a TRVA fault must be refused whatever the servicing result.
constexpr bool uc_page_fault_must_nack(const UcPlatform& p, const UcPageFault& fault) { return p.graphics_ip >= 2000 && fault.trva; }
// The whole PAGE_FAULT_RES_DESC message (fast request header and two dwords). `failed`: servicing failed (the drivers then set the "success"
// bit, and echo the prefetch bit).
void uc_encode_page_fault_reply(const UcPageFault& fault, bool failed, uint32_t out[1 + kUcPageFaultReplyDwords]);

// Collects replies and sends them in one batch when 16 are waiting or flush() is called.
class UcPageFaultReplier {
 public:
  static constexpr uint32_t kBatch = 16;
  explicit UcPageFaultReplier(UcCtChannel& ct) : ct_(ct) {}
  [[nodiscard]] UcCtStatus add(const UcPageFault& fault, bool failed);
  [[nodiscard]] UcCtStatus flush();
  uint32_t waiting() const;

 private:
  [[nodiscard]] UcCtStatus flush_locked();
  UcCtChannel& ct_;
  mutable kernel::Mutex mutex_;
  uint32_t messages_[kBatch * (1 + kUcPageFaultReplyDwords)] = {};
  uint32_t count_ = 0;
};

// --- Access counters
enum class UcAccessCounterType : uint8_t { Trigger = 0, Notify = 1 };
struct UcAccessCounter {
  UcAccessCounterType type = UcAccessCounterType::Trigger;
  uint32_t sub_granularity = 0;   // one bit per 1/32 of the granule
  uint8_t engine_instance = 0, engine_class = 0;
  uint32_t asid = 0;
  uint8_t vf_id = 0;
  uint8_t granularity_code = 0;   // 0..3
  uint64_t granule_bytes = 0;     // 128 KiB, 2 MiB, 16 MiB, 64 MiB
  uint64_t base = 0;              // dw3 << 32 | dw2 & 0xFFFE0000
};
// False when the payload is not the 4-dword descriptor or the granularity code is not 0..3.
[[nodiscard]] bool uc_decode_access_counter(ArrayView<const uint32_t> payload, UcAccessCounter* out);
// The one address Linux 6.8 xe serviced: base + (lowest set sub-granularity bit) x granule / 32. False for notify descriptors and an empty
// mask (6.8 rejected them). No reply is sent for access counters.
[[nodiscard]] bool uc_access_counter_address(const UcAccessCounter& counter, uint64_t* address);

}  // namespace hardware::intel_uc
