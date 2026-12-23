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

#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoMmsch.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoFirmware.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoMemory.hpp"

namespace hardware::amd_video {

namespace {

constexpr bool same(reg::Reg a, reg::Reg b) { return a.dword == b.dword && a.segment == b.segment && a.indirect == b.indirect; }

// The registers one VCN instance list names (Sequences 2.3 to 2.7).
struct VcnTableRegs {
  reg::Reg status, bar_lo, bar_hi, offset0, size0, bar1_lo, bar1_hi, offset1, size1, bar2_lo, bar2_hi, offset2, size2;
  reg::Reg rb_base_lo, rb_base_hi, rb_size, rbc_bar_lo, rbc_bar_hi, rbc_cntl;   // VCN 2.0 / 2.5 / 3.0
  reg::Reg nc0_lo, nc0_hi, nc0_size;                                            // VCN 4.0 / 4.0.3 / 5.0.x
};
#define VCN_WINDOW_REGS(ns)                                                                                                        \
  reg::ns::kUvdStatus, reg::ns::kUvdLmiVcpuCache64bitBarLow, reg::ns::kUvdLmiVcpuCache64bitBarHigh, reg::ns::kUvdVcpuCacheOffset0, \
      reg::ns::kUvdVcpuCacheSize0, reg::ns::kUvdLmiVcpuCache164bitBarLow, reg::ns::kUvdLmiVcpuCache164bitBarHigh,                 \
      reg::ns::kUvdVcpuCacheOffset1, reg::ns::kUvdVcpuCacheSize1, reg::ns::kUvdLmiVcpuCache264bitBarLow,                          \
      reg::ns::kUvdLmiVcpuCache264bitBarHigh, reg::ns::kUvdVcpuCacheOffset2, reg::ns::kUvdVcpuCacheSize2
#define VCN_RING_REGS(ns)                                                                                                 \
  VcnTableRegs{VCN_WINDOW_REGS(ns), reg::ns::kUvdRbBaseLo, reg::ns::kUvdRbBaseHi, reg::ns::kUvdRbSize,                     \
               reg::ns::kUvdLmiRbcRb64bitBarLow, reg::ns::kUvdLmiRbcRb64bitBarHigh, reg::ns::kUvdRbcRbCntl, {}, {}, {}}
#define VCN_NC0_REGS(ns)                                                                                                     \
  VcnTableRegs{VCN_WINDOW_REGS(ns), {}, {}, {}, {}, {}, {}, reg::ns::kUvdLmiVcpuNc064bitBarLow, reg::ns::kUvdLmiVcpuNc064bitBarHigh, \
               reg::ns::kUvdVcpuNoncacheSize0}
constexpr VcnTableRegs kVcn20 = VCN_RING_REGS(vcn20);
constexpr VcnTableRegs kVcn25 = VCN_RING_REGS(vcn25);
constexpr VcnTableRegs kVcn30 = VCN_RING_REGS(vcn30);
constexpr VcnTableRegs kVcn40 = VCN_NC0_REGS(vcn40);
constexpr VcnTableRegs kVcn403 = VCN_NC0_REGS(vcn403);
constexpr VcnTableRegs kVcn50 = VCN_NC0_REGS(vcn50);   // 5.0.1 and 5.0.2 use the VCN 5.0.0 register header
#undef VCN_WINDOW_REGS
#undef VCN_RING_REGS
#undef VCN_NC0_REGS

// UVD_RBC_RB_CNTL of the VCN decode ring in the table: RB_BLKSZ 1 | RB_NO_FETCH | RB_NO_UPDATE | RB_RPTR_WR_EN (| RB_BUFSZ).
constexpr uint32_t kVcnRbcBits = reg::vcn20::kUvdRbcRbCntl_RbBlksz.place(1) | reg::vcn20::kUvdRbcRbCntl_RbNoFetch.mask() |
                                 reg::vcn20::kUvdRbcRbCntl_RbNoUpdate.mask() | reg::vcn20::kUvdRbcRbCntl_RbRptrWrEn.mask();
static_assert(kVcnRbcBits == 0x11010100u);
static_assert(reg::vcn25::kUvdRbcRbCntl_RbNoFetch.mask() == reg::vcn20::kUvdRbcRbCntl_RbNoFetch.mask() &&
              reg::vcn30::kUvdRbcRbCntl_RbRptrWrEn.mask() == reg::vcn20::kUvdRbcRbCntl_RbRptrWrEn.mask());
constexpr uint32_t kUvdBusy = 4;   // UVD_STATUS.UVD_BUSY (2 << VCPU_REPORT)

// The mailbox registers per version (7.10 table): VCN 2.0 has them only in the driver header mmsch_v2_0.h, at the 2.5 offsets.
struct MailboxRegs {
  reg::Reg vmid, addr_lo, addr_hi, size, host, resp;
  uint32_t vmid_mask;
};
namespace m2 = reg::local::mmsch_v2_0;
constexpr MailboxRegs kMailboxV1{reg::vce40::kVceMmschVfVmid,       reg::vce40::kVceMmschVfCtxAddrLo,   reg::vce40::kVceMmschVfCtxAddrHi,
                                 reg::vce40::kVceMmschVfCtxSize,    reg::vce40::kVceMmschVfMailboxHost, reg::vce40::kVceMmschVfMailboxResp,
                                 reg::vce40::kVceMmschVfVmid_VfCtxVmid.mask()};
constexpr MailboxRegs kMailboxV2{reg::Reg{m2::kMmschVfVmid, 0, false},       reg::Reg{m2::kMmschVfCtxAddrLo, 0, false},
                                 reg::Reg{m2::kMmschVfCtxAddrHi, 0, false},  reg::Reg{m2::kMmschVfCtxSize, 0, false},
                                 reg::Reg{m2::kMmschVfMailboxHost, 0, false}, reg::Reg{m2::kMmschVfMailboxResp, 0, false},
                                 reg::vcn25::kMmschVfVmid_VfCtxVmid.mask()};
constexpr MailboxRegs kMailboxV25{reg::vcn25::kMmschVfVmid,       reg::vcn25::kMmschVfCtxAddrLo,   reg::vcn25::kMmschVfCtxAddrHi,
                                  reg::vcn25::kMmschVfCtxSize,    reg::vcn25::kMmschVfMailboxHost, reg::vcn25::kMmschVfMailboxResp,
                                  reg::vcn25::kMmschVfVmid_VfCtxVmid.mask()};
constexpr MailboxRegs kMailboxV4{reg::vcn40::kMmschVfVmid,       reg::vcn40::kMmschVfCtxAddrLo,   reg::vcn40::kMmschVfCtxAddrHi,
                                 reg::vcn40::kMmschVfCtxSize,    reg::vcn40::kMmschVfMailboxHost, reg::vcn40::kMmschVfMailboxResp,
                                 reg::vcn40::kMmschVfVmid_VfCtxVmid.mask()};
static_assert(same(kMailboxV2.resp, kMailboxV25.resp) && same(kMailboxV2.vmid, kMailboxV25.vmid) &&
              same(reg::vcn30::kMmschVfMailboxResp, kMailboxV25.resp) && same(reg::vcn30::kMmschVfCtxSize, kMailboxV25.size) &&
              same(reg::vcn403::kMmschVfMailboxResp, kMailboxV4.resp) && same(reg::vcn403::kMmschVfCtxSize, kMailboxV4.size) &&
              same(reg::vcn50::kMmschVfMailboxResp, kMailboxV4.resp) && same(reg::vcn50::kMmschVfCtxAddrLo, kMailboxV4.addr_lo));

constexpr uint32_t kRespDone = 0x10000002u;   // v1-v3 success pattern
constexpr uint32_t kHostV1 = 0x10000001u, kHostV4 = 0x00000001u;

bool header_set(ArrayView<uint32_t> table, uint32_t index, uint32_t value) {
  uint32_t* slot = table.try_at(index);
  if (slot == nullptr) [[unlikely]] return false;
  *slot = value;
  return true;
}
// Clears the header and writes the version word (and, on v1.0 / v2, header_size; elsewhere total_size = header size).
bool header_init(ArrayView<uint32_t> table, MmschVersion version) {
  const uint32_t dwords = mmsch_header_dwords(version);
  if (dwords == 0 || table.size() < dwords) [[unlikely]] return false;
  for (uint32_t i = 0; i < dwords; ++i) table[i] = 0;
  table[0] = mmsch_version_word(version);
  table[1] = dwords;
  return true;
}

bool firmware_window(uint32_t firmware_bytes, uint32_t* out) {
  uint64_t aligned = 0;
  if (firmware_bytes == 0 || !page_align(uint64_t{firmware_bytes} + 4, &aligned) || aligned > UINT32_MAX) [[unlikely]] return false;
  *out = static_cast<uint32_t>(aligned);
  return true;
}

bool ring_ok(const MmschRing& r) { return r.bytes >= 64 && (r.bytes & 3) == 0 && r.address <= UINT64_MAX - r.bytes; }

const VcnTableRegs* vcn_table_regs(VcnModel model) {
  switch (model) {
    case VcnModel::Vcn20: return &kVcn20;
    case VcnModel::Vcn25: return &kVcn25;
    case VcnModel::Vcn30: return &kVcn30;
    case VcnModel::Vcn40: return &kVcn40;
    case VcnModel::Vcn403: return &kVcn403;
    case VcnModel::Vcn501:
    case VcnModel::Vcn502: return &kVcn50;
    default: return nullptr;
  }
}

MmschVersion vcn_mmsch_version(VcnModel model) {
  switch (model) {
    case VcnModel::Vcn20: return MmschVersion::V2;
    case VcnModel::Vcn25: return MmschVersion::V1_1;
    case VcnModel::Vcn30: return MmschVersion::V3;
    case VcnModel::Vcn40: return MmschVersion::V4;
    case VcnModel::Vcn403: return MmschVersion::V4_0_3;
    case VcnModel::Vcn501:
    case VcnModel::Vcn502: return MmschVersion::V5;
    default: return MmschVersion::None;
  }
}

// One VCN instance list (2.3 to 2.7).
void vcn_instance_list(MmschList& l, const VcnTableRegs& r, VcnModel model, bool psp_load, uint32_t cache_size, const MmschVcnInstance& in) {
  // UVD_BUSY: VCN 2.0 RMW(0xFFFFFFFF, 4) keeps every bit and adds BUSY; the later tables RMW(~BUSY, BUSY): the same result.
  if (model == VcnModel::Vcn20) {
    l.read_modify_write(r.status, 0xFFFFFFFFu, kUvdBusy);
  } else {
    l.read_modify_write(r.status, ~kUvdBusy, kUvdBusy);
  }
  uint64_t off = 0;
  if (psp_load) {
    l.write(r.bar_lo, static_cast<uint32_t>(in.psp_tmr));
    l.write(r.bar_hi, static_cast<uint32_t>(in.psp_tmr >> 32));
    l.write(r.offset0, 0);
  } else {
    l.write(r.bar_lo, static_cast<uint32_t>(in.buffer));
    l.write(r.bar_hi, static_cast<uint32_t>(in.buffer >> 32));
    // VCN 2.0 writes OFFSET0 = 0 in both cases (2.3 step 2); the later versions 256 >> 3 with driver load (2.4 step 2).
    l.write(r.offset0, model == VcnModel::Vcn20 ? 0 : kFirmwareOffset >> 3);
    off = cache_size;
  }
  l.write(r.size0, cache_size);
  const uint64_t stack = in.buffer + off;
  l.write(r.bar1_lo, static_cast<uint32_t>(stack));
  l.write(r.bar1_hi, static_cast<uint32_t>(stack >> 32));
  l.write(r.offset1, 0);
  l.write(r.size1, static_cast<uint32_t>(kVcnStackBytes));
  const uint64_t context = stack + kVcnStackBytes;
  l.write(r.bar2_lo, static_cast<uint32_t>(context));
  l.write(r.bar2_hi, static_cast<uint32_t>(context >> 32));
  l.write(r.offset2, 0);
  l.write(r.size2, static_cast<uint32_t>(kVcnContextBytes));
  const bool rings = model == VcnModel::Vcn20 || model == VcnModel::Vcn25 || model == VcnModel::Vcn30;
  if (rings) {
    // VCN 2.5 writes encode ring 0 only; 2.0 and 3.0 every ring, each to ring 0's registers (the last one wins, as the driver writes it).
    const uint32_t count = model == VcnModel::Vcn25 ? 1 : in.encode_rings;
    for (uint32_t i = 0; i < count; ++i) {
      const MmschRing& e = in.encode[i];
      l.write(r.rb_base_lo, static_cast<uint32_t>(e.address));
      l.write(r.rb_base_hi, static_cast<uint32_t>(e.address >> 32));
      l.write(r.rb_size, e.bytes / 4);
    }
    uint32_t order = 0;
    (void)ring_order(in.decode.bytes, &order);   // checked by the caller
    l.write(r.rbc_bar_lo, static_cast<uint32_t>(in.decode.address));
    l.write(r.rbc_bar_hi, static_cast<uint32_t>(in.decode.address >> 32));
    l.write(r.rbc_cntl, order | kVcnRbcBits);
  } else {
    l.write(r.nc0_lo, static_cast<uint32_t>(in.fw_shared));
    l.write(r.nc0_hi, static_cast<uint32_t>(in.fw_shared >> 32));
    uint64_t shared = 0;
    (void)page_align(kVcn4FwSharedBytes, &shared);   // the VCN 4 fw_shared size, also on 5.0.x (2.7)
    l.write(r.nc0_size, static_cast<uint32_t>(shared));
  }
  l.end();
}

// Waits for the mailbox answer. All-ones is no answer (a device that is powered off or gone).
enum class RespTest : uint8_t { Pattern, Exact, NonZero };
bool wait_response(AmdVideoRegisters& regs, driver::ITimeSource& time, reg::Reg resp, RespTest test, uint32_t reads, uint32_t interval_us,
                   uint32_t* last) {
  for (uint32_t i = 0; i < reads; ++i) {
    if (i != 0) time.delay_us(interval_us);
    const uint32_t v = regs.read(resp);
    *last = v;
    if (regs.fault()) [[unlikely]] return false;
    if (v == 0xFFFFFFFFu) continue;
    const bool done = test == RespTest::Pattern ? (v & kRespDone) == kRespDone : test == RespTest::Exact ? v == kRespDone : v != 0;
    if (done) return true;
  }
  return false;
}

EngineStatus handoff_common(const MailboxRegs& m, AmdVideoRegisters& regs, const MmschHandoff& h) {
  // The table's stores must be visible to the MMSCH before the mailbox is written (the register writes are device stores).
  __atomic_thread_fence(__ATOMIC_SEQ_CST);
  regs.write(m.addr_lo, static_cast<uint32_t>(h.address));
  regs.write(m.addr_hi, static_cast<uint32_t>(h.address >> 32));
  (void)regs.update(m.vmid, m.vmid_mask, 0);   // VF_CTX_VMID = 0 (domain 0 for the MM scheduler), the other fields kept
  regs.write(m.size, h.total_dwords);
  regs.write(m.resp, 0);
  return regs.fault() ? EngineStatus::RegisterFault : EngineStatus::Ok;
}

bool handoff_ok(const MmschHandoff& h) {
  return (h.address & 63) == 0 && h.address != 0 && h.total_dwords != 0 && h.total_dwords <= h.table.size();
}

}  // namespace

// --- MmschList

void MmschList::put(uint32_t value) {
  if (failed_) [[unlikely]] return;
  uint32_t* slot = table_.try_at(position_);
  if (slot == nullptr || position_ == UINT32_MAX) [[unlikely]] {
    failed_ = true;
    return;
  }
  *slot = value;
  ++position_;
}

void MmschList::command(reg::Reg r, MmschCommand type) {
  if (failed_) [[unlikely]] return;
  if (r.indirect || r.segment >= bases_.size()) [[unlikely]] {
    failed_ = true;
    return;
  }
  const uint64_t absolute = uint64_t{bases_[r.segment]} + r.dword;
  if (absolute > kMmschMaxRegOffset) [[unlikely]] {
    failed_ = true;
    return;
  }
  put(mmsch_header(static_cast<uint32_t>(absolute), type));
}

void MmschList::write(reg::Reg r, uint32_t value) {
  command(r, MmschCommand::DirectWrite);
  put(value);
}
void MmschList::read_modify_write(reg::Reg r, uint32_t mask, uint32_t data) {
  command(r, MmschCommand::ReadModifyWrite);
  put(data);
  put(mask);
}
void MmschList::poll(reg::Reg r, uint32_t mask, uint32_t value) {
  command(r, MmschCommand::Poll);
  put(mask);
  put(value);
}
void MmschList::indirect_write(uint32_t offset, uint32_t index_space, uint32_t value) {
  if (offset > 0xFFFFFu || index_space > 0xFFu) [[unlikely]] {
    failed_ = true;
    return;
  }
  put(mmsch_indirect_header(offset, index_space));
  put(value);
}
void MmschList::end() { put(static_cast<uint32_t>(MmschCommand::End) << 28); }

// --- Headers

uint32_t mmsch_version_word(MmschVersion version) {
  switch (version) {
    case MmschVersion::V1_0:
    case MmschVersion::V1_1: return 1;
    case MmschVersion::V2: return 2u << 16;
    case MmschVersion::V3: return 3u << 16;
    case MmschVersion::V4:
    case MmschVersion::V4_0_3: return 4u << 16;
    case MmschVersion::V5: return 5u << 16;
    case MmschVersion::None: break;
  }
  return 0;
}

uint32_t mmsch_header_dwords(MmschVersion version) {
  switch (version) {
    case MmschVersion::V1_0: return 8;
    case MmschVersion::V1_1: return 2 + 2 * 3;
    case MmschVersion::V2: return 5;
    case MmschVersion::V3: return 2 + 2 * 3;
    case MmschVersion::V4: return 2 + 3 * 3;
    case MmschVersion::V4_0_3: return 2 + 3 + 2 * 4 * 3;
    case MmschVersion::V5: return 2 + 3 + 2 * 5 * 3;
    case MmschVersion::None: break;
  }
  return 0;
}

bool mmsch_init_status_dword(MmschVersion version, uint32_t slot, uint32_t* out) {
  uint32_t slots = 0, first = 2;
  switch (version) {
    case MmschVersion::V1_0: slots = 2; break;   // vce_init_status (2), uvd_init_status (3)
    case MmschVersion::V1_1:
    case MmschVersion::V3: slots = 2; break;
    case MmschVersion::V2: slots = 1; break;
    case MmschVersion::V4: slots = 3; break;
    case MmschVersion::V4_0_3: slots = 1 + 8; break;
    case MmschVersion::V5: slots = 1 + 10; break;
    case MmschVersion::None: return false;
  }
  if (slot >= slots) [[unlikely]] return false;
  *out = version == MmschVersion::V1_0 ? first + slot : first + 3 * slot;
  return true;
}

bool mmsch_total_dwords(ArrayView<const uint32_t> table, MmschVersion version, uint32_t* out) {
  const uint32_t dwords = mmsch_header_dwords(version);
  if (dwords == 0 || table.size() < dwords || table[0] != mmsch_version_word(version)) [[unlikely]] return false;
  uint64_t total = 0;
  if (version == MmschVersion::V1_0) {
    total = uint64_t{table[1]} + table[5] + table[7];
  } else if (version == MmschVersion::V2) {
    total = uint64_t{table[1]} + table[4];
  } else {
    total = table[1];
  }
  if (total < dwords || total > table.size()) [[unlikely]] return false;
  *out = static_cast<uint32_t>(total);
  return true;
}

// --- 2.1 UVD 7

EngineStatus mmsch_add_uvd7(ArrayView<uint32_t> table, const MmschUvd7Config& c) {
  namespace u = reg::uvd70;
  uint32_t cache_size = 0, order = 0;
  if (c.instances < 1 || c.instances > 2 || (c.harvest >> c.instances) != 0 || c.harvest == (1u << c.instances) - 1 ||
      !firmware_window(c.firmware_bytes, &cache_size) || !ring_order(c.decode_ring_bytes, &order) ||
      (c.max_handles != 10 && c.max_handles != 40) || table.size() < 8) [[unlikely]] {
    return EngineStatus::BadConfig;
  }
  for (uint32_t i = 0; i < c.instances; ++i) {
    if ((c.harvest & (1u << i)) != 0) continue;
    const MmschUvd7Instance& in = c.inst[i];
    if (!ring_ok(in.encode0) || (c.psp_load && in.psp_tmr == 0)) [[unlikely]] return EngineStatus::BadConfig;
  }
  uint32_t offset = table[6];
  if (offset == 0 && table[7] == 0) {
    table[0] = mmsch_version_word(MmschVersion::V1_0);
    table[1] = mmsch_header_dwords(MmschVersion::V1_0);
    // After the VCE list if that was written first, otherwise right after the header.
    offset = table[4] == 0 && table[5] == 0 ? table[1] : table[4] + table[5];
  }
  if (table[0] != mmsch_version_word(MmschVersion::V1_0)) [[unlikely]] return EngineStatus::BadConfig;
  MmschList l(table, c.inst[0].bases, offset);
  for (uint32_t i = 0; i < c.instances; ++i) {
    if ((c.harvest & (1u << i)) != 0) continue;
    const MmschUvd7Instance& in = c.inst[i];
    l.select(in.bases);
    l.read_modify_write(u::kUvdStatus, 0xFFFFFFFFu, 4);                                              // 1
    uint64_t off = 0;
    if (c.psp_load) {                                                                                 // 2
      l.write(u::kUvdLmiVcpuCache64bitBarLow, static_cast<uint32_t>(in.psp_tmr));
      l.write(u::kUvdLmiVcpuCache64bitBarHigh, static_cast<uint32_t>(in.psp_tmr >> 32));
      l.write(u::kUvdVcpuCacheOffset0, 0);
    } else {
      l.write(u::kUvdLmiVcpuCache64bitBarLow, static_cast<uint32_t>(in.buffer));
      l.write(u::kUvdLmiVcpuCache64bitBarHigh, static_cast<uint32_t>(in.buffer >> 32));
      l.write(u::kUvdVcpuCacheOffset0, kFirmwareOffset >> 3);
      off = cache_size;
    }
    l.write(u::kUvdVcpuCacheSize0, cache_size);                                                      // 3
    const uint64_t heap = in.buffer + off;                                                            // 4
    l.write(u::kUvdLmiVcpuCache164bitBarLow, static_cast<uint32_t>(heap));
    l.write(u::kUvdLmiVcpuCache164bitBarHigh, static_cast<uint32_t>(heap >> 32));
    l.write(u::kUvdVcpuCacheOffset1, 1u << 21);
    l.write(u::kUvdVcpuCacheSize1, static_cast<uint32_t>(kUvdHeapBytes));
    const uint64_t stack = heap + kUvdHeapBytes;                                                      // 5
    l.write(u::kUvdLmiVcpuCache264bitBarLow, static_cast<uint32_t>(stack));
    l.write(u::kUvdLmiVcpuCache264bitBarHigh, static_cast<uint32_t>(stack >> 32));
    l.write(u::kUvdVcpuCacheOffset2, 2u << 21);
    l.write(u::kUvdVcpuCacheSize2, static_cast<uint32_t>(kUvdStackBytes + kUvdSessionBytes * 40));
    l.write(u::kUvdGpScratch4, c.max_handles);                                                       // 6
    l.read_modify_write(u::kUvdCgcCtrl, ~u::kUvdCgcCtrl_DynClockMode.mask(), 0);                     // 7
    l.read_modify_write(u::kUvdMastintEn, ~u::kUvdMastintEn_VcpuEn.mask(), 0);                       // 8
    const uint32_t stall = u::kUvdLmiCtrl2_StallArbUmc.mask();
    l.read_modify_write(u::kUvdLmiCtrl2, ~stall, stall);                                              // 9
    const uint32_t vcpu = u::kUvdSoftReset_VcpuSoftReset.mask();
    l.write(u::kUvdSoftReset, u::kUvdSoftReset_LmiSoftReset.mask() | vcpu | u::kUvdSoftReset_LbsiSoftReset.mask() |
                                  u::kUvdSoftReset_RbcSoftReset.mask() | u::kUvdSoftReset_CsmSoftReset.mask() |
                                  u::kUvdSoftReset_CxwSoftReset.mask() | u::kUvdSoftReset_TapSoftReset.mask() |
                                  u::kUvdSoftReset_LmiUmcSoftReset.mask());                           // 10
    l.write(u::kUvdLmiCtrl, u::kUvdLmiCtrl_WriteCleanTimer.place(0x40) | u::kUvdLmiCtrl_WriteCleanTimerEn.mask() |
                                u::kUvdLmiCtrl_DataCoherencyEn.mask() | u::kUvdLmiCtrl_VcpuDataCoherencyEn.mask() |
                                u::kUvdLmiCtrl_ReqMode.mask() | 0x00100000u);                         // 11
    l.write(u::kUvdSoftReset, vcpu);                                                                  // 12
    l.write(u::kUvdVcpuCntl, u::kUvdVcpuCntl_ClkEn.mask());                                           // 13
    const uint32_t ints = u::kUvdMastintEn_VcpuEn.mask() | u::kUvdMastintEn_SysEn.mask();
    l.read_modify_write(u::kUvdMastintEn, ~ints, ints);                                               // 14
    l.read_modify_write(u::kUvdStatus, ~(2u << u::kUvdStatus_VcpuReport.shift), 0);                   // 15
    l.write(u::kUvdRbcRbCntl, u::kUvdRbcRbCntl_RbBufsz.place(order) | u::kUvdRbcRbCntl_RbNoFetch.mask());   // 16
    l.write(u::kUvdRbBaseLo, static_cast<uint32_t>(in.encode0.address));                             // 17
    l.write(u::kUvdRbBaseHi, static_cast<uint32_t>(in.encode0.address >> 32));
    l.write(u::kUvdRbSize, in.encode0.bytes / 4);
    l.write(u::kUvdSoftReset, 0);                                                                     // 18
    l.read_modify_write(u::kUvdLmiCtrl2, ~stall, 0);                                                  // 19
    l.poll(u::kUvdStatus, 2, 2);                                                                      // 20
  }
  l.end();
  if (!l.ok()) [[unlikely]] return EngineStatus::BadConfig;
  table[3] = 0;   // uvd_init_status, filled by the MMSCH
  table[6] = offset;
  table[7] = l.size();
  return EngineStatus::Ok;
}

// --- 2.2 VCE 4

EngineStatus mmsch_add_vce4(ArrayView<uint32_t> table, const MmschVce4Config& c) {
  namespace v = reg::vce40;
  if (!ring_ok(c.ring0) || (c.psp_load && c.psp_tmr == 0) || c.buffer == 0 || table.size() < 8) [[unlikely]] return EngineStatus::BadConfig;
  uint32_t offset = table[4];
  if (offset == 0 && table[5] == 0) {
    table[0] = mmsch_version_word(MmschVersion::V1_0);
    table[1] = mmsch_header_dwords(MmschVersion::V1_0);
    offset = table[6] == 0 && table[7] == 0 ? table[1] : table[6] + table[7];
  }
  if (table[0] != mmsch_version_word(MmschVersion::V1_0)) [[unlikely]] return EngineStatus::BadConfig;
  constexpr uint32_t kFirmware = 384 * 1024, kStack = 64 * 1024, kData = 16 * 1024 * 16 + 52 * 1024;   // VCE_V4_0_*_SIZE
  constexpr uint32_t kOffsetMask = 0x0F000000u;
  MmschList l(table, c.bases, offset);
  l.write(v::kVceRbBaseLo, static_cast<uint32_t>(c.ring0.address));                                  // 1
  l.write(v::kVceRbBaseHi, static_cast<uint32_t>(c.ring0.address >> 32));
  l.write(v::kVceRbSize, c.ring0.bytes / 4);
  l.write(v::kVceLmiCtrl, 0x398000u);                                                                 // 2
  l.read_modify_write(v::kVceLmiCacheCtrl, ~1u, 0);                                                   // 3
  l.write(v::kVceLmiSwapCntl, 0);                                                                     // 4
  l.write(v::kVceLmiSwapCntl1, 0);
  l.write(v::kVceLmiVmCtrl, 0);
  const uint64_t fw = c.psp_load ? c.psp_tmr : c.buffer;                                              // 5
  l.write(v::kVceLmiVcpuCache40bitBar0, static_cast<uint32_t>(fw >> 8));
  l.write(v::kVceLmiVcpuCache64bitBar0, static_cast<uint32_t>((fw >> 40) & 0xFF));
  l.write(v::kVceVcpuCacheOffset0, c.psp_load ? 0 : (kFirmwareOffset & ~kOffsetMask));
  l.write(v::kVceLmiVcpuCache40bitBar1, static_cast<uint32_t>(c.buffer >> 8));                       // 6
  l.write(v::kVceLmiVcpuCache64bitBar1, static_cast<uint32_t>((c.buffer >> 40) & 0xFF));
  l.write(v::kVceLmiVcpuCache40bitBar2, static_cast<uint32_t>(c.buffer >> 8));
  l.write(v::kVceLmiVcpuCache64bitBar2, static_cast<uint32_t>((c.buffer >> 40) & 0xFF));
  l.write(v::kVceVcpuCacheSize0, kFirmware);                                                          // 7
  const uint32_t o1 = c.psp_load ? 0 : kFirmwareOffset + kFirmware;                                   // 8
  l.write(v::kVceVcpuCacheOffset1, (o1 & ~kOffsetMask) | (1u << 24));
  l.write(v::kVceVcpuCacheSize1, kStack);
  l.write(v::kVceVcpuCacheOffset2, ((o1 + kStack) & ~kOffsetMask) | (2u << 24));                      // 9
  l.write(v::kVceVcpuCacheSize2, kData);
  l.read_modify_write(v::kVceLmiCtrl2, ~0x100u, 0);                                                   // 10
  // 11 and 12 as the driver writes them (Sequences 1.1: the argument order of WREG32_P; intent: set TRAP_EN and JOB_BUSY).
  const uint32_t trap = v::kVceSysIntEn_VceSysIntTrapInterruptEn.mask(), busy = v::kVceStatus_JobBusy.mask();
  l.read_modify_write(v::kVceSysIntEn, trap, trap);                                                   // 11
  l.read_modify_write(v::kVceStatus, busy, ~busy);                                                    // 12
  l.read_modify_write(v::kVceVcpuCntl, ~0x200001u, v::kVceVcpuCntl_ClkEn.mask());                    // 13
  l.read_modify_write(v::kVceSoftReset, ~v::kVceSoftReset_EcpuSoftReset.mask(), 0);                  // 14
  l.poll(v::kVceStatus, 2, 2);                                                                        // 15 firmware loaded
  l.read_modify_write(v::kVceStatus, ~busy, 0);                                                       // 16
  l.end();                                                                                            // 17
  if (!l.ok()) [[unlikely]] return EngineStatus::BadConfig;
  table[2] = 0;   // vce_init_status
  table[4] = offset;
  table[5] = l.size();
  return EngineStatus::Ok;
}

// --- 2.3 to 2.7 VCN

EngineStatus mmsch_build_vcn(ArrayView<uint32_t> table, const MmschVcnConfig& c, uint32_t* total) {
  const VcnTableRegs* regs = vcn_table_regs(c.model);
  const MmschVersion version = vcn_mmsch_version(c.model);
  uint32_t cache_size = 0;
  if (regs == nullptr || !firmware_window(c.firmware_bytes, &cache_size)) [[unlikely]] return EngineStatus::BadConfig;
  const bool single = c.model == VcnModel::Vcn20 || c.model == VcnModel::Vcn403 || c.model == VcnModel::Vcn501 ||
                      c.model == VcnModel::Vcn502;
  const bool rings = c.model == VcnModel::Vcn20 || c.model == VcnModel::Vcn25 || c.model == VcnModel::Vcn30;
  if (c.instances < 1 || c.instances > (single ? 1u : 2u) || (c.harvest >> c.instances) != 0) [[unlikely]] return EngineStatus::BadConfig;
  // VCN 2.5 does not check harvesting (2.4); the others skip a harvested instance.
  const uint32_t harvest = c.model == VcnModel::Vcn25 || single ? 0 : c.harvest;
  if (harvest == (1u << c.instances) - 1) [[unlikely]] return EngineStatus::BadConfig;
  for (uint32_t i = 0; i < c.instances; ++i) {
    if ((harvest & (1u << i)) != 0) continue;
    const MmschVcnInstance& in = c.inst[i];
    if (in.buffer == 0 || (c.psp_load && in.psp_tmr == 0)) [[unlikely]] return EngineStatus::BadConfig;
    if (rings) {
      uint32_t order = 0;
      const uint32_t min_rings = c.model == VcnModel::Vcn25 ? 1 : 0;
      if (!ring_order(in.decode.bytes, &order) || (in.decode.address & 255) != 0 || in.encode_rings < min_rings || in.encode_rings > 3)
          [[unlikely]] {
        return EngineStatus::BadConfig;
      }
      for (uint32_t e = 0; e < in.encode_rings; ++e) {
        if (!ring_ok(in.encode[e])) [[unlikely]] return EngineStatus::BadConfig;
      }
    } else if (in.fw_shared == 0) [[unlikely]] {
      return EngineStatus::BadConfig;
    }
  }
  if (!header_init(table, version)) [[unlikely]] return EngineStatus::BadConfig;
  uint32_t position = mmsch_header_dwords(version);
  for (uint32_t i = 0; i < c.instances; ++i) {
    if ((harvest & (1u << i)) != 0) continue;
    MmschList l(table, c.inst[i].bases, position);
    vcn_instance_list(l, *regs, c.model, c.psp_load, cache_size, c.inst[i]);
    if (!l.ok()) [[unlikely]] return EngineStatus::BadConfig;
    if (version == MmschVersion::V2) {
      table[3] = position;   // vcn_table_offset
      table[4] = l.size();   // vcn_table_size
    } else {
      // {init_status, table_offset, table_size} of instance i (vcn0 on v4.0.3 / v5).
      table[2 + 3 * i + 1] = position;
      table[2 + 3 * i + 2] = l.size();
      table[1] += l.size();
    }
    position = l.position();
  }
  const bool counted = mmsch_total_dwords(table, version, total);
  if (!counted) [[unlikely]] return EngineStatus::BadConfig;
  return EngineStatus::Ok;
}

// --- 2.8 JPEG

EngineStatus mmsch_append_jpeg40(ArrayView<uint32_t> table, AmdVideoRegisters& vcn0, ArrayView<const uint32_t> jpeg_bases, MmschRing ring,
                                 uint32_t* total) {
  const uint32_t header = mmsch_header_dwords(MmschVersion::V4);
  if (!ring_ok(ring) || table.size() < header) [[unlikely]] return EngineStatus::BadConfig;
  vcn0.clear_fault();
  const uint32_t start = vcn0.read(reg::vcn40::kMmschVfCtxSize);
  if (vcn0.fault()) [[unlikely]] return EngineStatus::RegisterFault;
  // The VCN 4.0 table the hand-off reported: at least the header, inside the table memory.
  if (start < header || start >= table.size()) [[unlikely]] return EngineStatus::BadConfig;
  MmschList l(table, jpeg_bases, start);
  l.write(reg::vcn40::kUvdLmiJrbcRb64bitBarLow, static_cast<uint32_t>(ring.address));
  l.write(reg::vcn40::kUvdLmiJrbcRb64bitBarHigh, static_cast<uint32_t>(ring.address >> 32));
  l.write(reg::vcn40::kUvdJrbcRbSize, ring.bytes / 4);
  l.end();
  if (!l.ok()) [[unlikely]] return EngineStatus::BadConfig;
  table[0] = mmsch_version_word(MmschVersion::V4);
  table[8] = 0;            // jpegdec.init_status
  table[9] = start;        // jpegdec.table_offset
  table[10] = l.size();    // jpegdec.table_size
  table[1] = start + l.size();
  *total = table[1];
  return EngineStatus::Ok;
}

EngineStatus mmsch_build_jpeg_rings(ArrayView<uint32_t> table, JpegModel model, ArrayView<const uint32_t> bases,
                                    ArrayView<const MmschRing> rings, uint32_t* total) {
  MmschVersion version = MmschVersion::None;
  uint32_t per_decoder = 0;
  reg::Reg bar_lo{}, bar_hi{}, size{};
  if (model == JpegModel::Jpeg403) {
    version = MmschVersion::V4_0_3, per_decoder = 4;
    bar_lo = reg::vcn403::kUvdJmi0UvdLmiJrbcRb64bitBarLow, bar_hi = reg::vcn403::kUvdJmi0UvdLmiJrbcRb64bitBarHigh;
    size = reg::vcn403::kUvdJrbc0UvdJrbcRbSize;
  } else if (model == JpegModel::Jpeg501) {
    version = MmschVersion::V5, per_decoder = 5;
    bar_lo = reg::vcn50::kUvdLmiJrbcRb64bitBarLow, bar_hi = reg::vcn50::kUvdLmiJrbcRb64bitBarHigh, size = reg::vcn50::kUvdJrbcRbSize;
  } else [[unlikely]] {
    return EngineStatus::BadConfig;
  }
  if (rings.empty() || rings.size() > 2 * per_decoder) [[unlikely]] return EngineStatus::BadConfig;
  for (const MmschRing& r : rings) {
    if (!ring_ok(r)) [[unlikely]] return EngineStatus::BadConfig;
  }
  if (!header_init(table, version)) [[unlikely]] return EngineStatus::BadConfig;
  uint32_t position = mmsch_header_dwords(version);
  // mjpegdec0[j] at dword 5 + 3j, mjpegdec1[j] right after the per_decoder entries of mjpegdec0.
  for (uint32_t j = 0; j < rings.size(); ++j) {
    MmschList l(table, bases, position);
    l.write(bar_lo, static_cast<uint32_t>(rings[j].address));
    l.write(bar_hi, static_cast<uint32_t>(rings[j].address >> 32));
    l.write(size, rings[j].bytes / 4);
    if (!l.ok()) [[unlikely]] return EngineStatus::BadConfig;
    const uint32_t entry = 5 + 3 * j;   // mjpegdec1 follows mjpegdec0 directly, so ring j's entry is the j-th after vcn0
    if (!header_set(table, entry + 1, position) || !header_set(table, entry + 2, l.size())) [[unlikely]] return EngineStatus::BadConfig;
    table[1] += l.size();
    position = l.position();
  }
  MmschList last(table, bases, position);
  last.end();   // closes the table; total_size does not count it (2.8)
  if (!last.ok()) [[unlikely]] return EngineStatus::BadConfig;
  *total = table[1];
  return EngineStatus::Ok;
}

// --- 1.3 Hand-off

EngineStatus mmsch_handoff(MmschVersion version, AmdVideoRegisters& regs, driver::ITimeSource& time, const MmschHandoff& h, MmschResult* out) {
  const MailboxRegs* m = nullptr;
  uint32_t host = kHostV4, reads = 100, interval = 10;
  RespTest test = RespTest::NonZero;
  switch (version) {
    case MmschVersion::V2: m = &kMailboxV2, host = kHostV1, reads = 1000, test = RespTest::Pattern; break;
    case MmschVersion::V1_1: m = &kMailboxV25, host = kHostV1, reads = 10, interval = 100, test = RespTest::Pattern; break;
    case MmschVersion::V3: m = &kMailboxV25, host = kHostV1, test = RespTest::Exact; break;   // 1000 us in 10 us steps
    case MmschVersion::V4:
    case MmschVersion::V4_0_3:
    case MmschVersion::V5: m = &kMailboxV4; break;                                            // resp != 0 within 1000 us
    case MmschVersion::V1_0:
    case MmschVersion::None: return EngineStatus::BadConfig;
  }
  uint32_t status_dword = 0;
  const bool v4 = test == RespTest::NonZero;
  if (!handoff_ok(h) || (v4 && (!mmsch_init_status_dword(version, h.status_slot, &status_dword) || status_dword >= h.table.size())))
      [[unlikely]] {
    return EngineStatus::BadConfig;
  }
  regs.clear_fault();
  const EngineStatus programmed = handoff_common(*m, regs, h);
  if (programmed != EngineStatus::Ok) [[unlikely]] return programmed;
  regs.write(m->host, host);
  MmschResult result;
  const bool answered = wait_response(regs, time, m->resp, test, reads, interval, &result.response);
  if (regs.fault()) [[unlikely]] return EngineStatus::RegisterFault;
  if (!answered) [[unlikely]] {
    *out = result;
    return EngineStatus::FirmwareTimeout;
  }
  if (v4) {
    const uint32_t init_status = __atomic_load_n(&h.table[status_dword], __ATOMIC_ACQUIRE);
    result.accepted = result.response == kMmschRespOk || result.response == kMmschRespIncomplete || init_status == kMmschPass;
  } else {
    result.accepted = true;
  }
  *out = result;
  return EngineStatus::Ok;
}

EngineStatus mmsch_handoff_v1(AmdVideoRegisters& vce, driver::ITimeSource& time, AmdVideoDoorbells& doorbells, uint32_t doorbell_index,
                              ArrayView<uint32_t> wptr_shadow, const MmschHandoff& h, MmschResult* out) {
  if (!handoff_ok(h) || wptr_shadow.size() > 1) [[unlikely]] return EngineStatus::BadConfig;
  vce.clear_fault();
  const EngineStatus programmed = handoff_common(kMailboxV1, vce, h);
  if (programmed != EngineStatus::Ok) [[unlikely]] return programmed;
  doorbells.write32(doorbell_index, 0);
  for (uint32_t& slot : wptr_shadow) __atomic_store_n(&slot, 0u, __ATOMIC_RELAXED);
  vce.write(kMailboxV1.host, kHostV1);
  MmschResult result;
  // 1000 polls 10 us apart (the driver reads once before the loop and once per step).
  const bool answered = wait_response(vce, time, kMailboxV1.resp, RespTest::Pattern, 1000, 10, &result.response);
  if (vce.fault()) [[unlikely]] return EngineStatus::RegisterFault;
  if (!answered) [[unlikely]] {
    *out = result;
    return EngineStatus::FirmwareTimeout;
  }
  result.accepted = true;
  *out = result;
  return EngineStatus::Ok;
}

}  // namespace hardware::amd_video
