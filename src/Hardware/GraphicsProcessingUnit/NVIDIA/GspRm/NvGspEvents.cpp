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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspEvents.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspBytes.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspLayouts.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspRegisters.hpp"

namespace hardware::nv_gsp {

// --- 14.1

NvGspIrqResult nv_gsp_service_interrupt(NvGspFalcon& gsp, bool retrigger) {
  NvGspIrqResult result;
  const uint32_t mask_reg = gsp.ga102() ? reg::kRiscvIrqmaskGa102 : reg::kRiscvIrqmaskTu102;
  const uint32_t dest_reg = gsp.ga102() ? reg::kRiscvIrqdestGa102 : reg::kRiscvIrqdestTu102;
  const uint32_t stat = gsp.read(reg::kFalconIrqstat) & gsp.read2(mask_reg) & gsp.read2(dest_reg);
  // A device that fell off the bus reads all-ones everywhere: that is not a cause to act on.
  if (stat == 0 || stat == 0xffffffffu) return result;
  result.ours = true;
  if ((stat & reg::kIrqSwgen0) != 0) {
    // Cleared before the queue is read, so a message posted during the drain raises it again (6).
    gsp.write(reg::kFalconIrqsclr, reg::kIrqSwgen0);
    result.drain = true;
  }
  const uint32_t faults = stat & ~reg::kIrqSwgen0;
  if (faults != 0) [[unlikely]] {
    // Reported once, then masked.
    gsp.write(reg::kFalconIrqmclr, faults);
    gsp.write(reg::kFalconIrqsclr, faults);
    result.fault_bits = faults;
  }
  if (retrigger) gsp.write(reg::kFalconIntrRetrigger0, 1);
  return result;
}

// --- 14.2 payloads

bool nv_gsp_parse_post_event(ConstByteView p, NvGspPostEvent* out) {
  namespace L = r535::rpc_post_event_v17_00;   // the same in both versions
  *out = NvGspPostEvent{};
  if (p.size() < L::kEventData) [[unlikely]] return false;
  const uint32_t size = get32(p, L::kEventDataSize);
  if (size > p.size() - L::kEventData) [[unlikely]] return false;
  out->client = get32(p, L::kHClient);
  out->event = get32(p, L::kHEvent);
  out->notify_index = get32(p, L::kNotifyIndex);
  out->data = get32(p, L::kData);
  out->info16 = get16(p, L::kInfo16);
  out->status = get32(p, L::kStatus);
  out->notify_list = get8(p, L::kBNotifyList) != 0;
  out->event_data = p.subview(L::kEventData, size);
  return true;
}

bool nv_gsp_parse_rc_triggered(NvGspVersion version, ConstByteView p, NvGspRcTriggered* out) {
  *out = NvGspRcTriggered{};
  if (version == NvGspVersion::R535) {
    namespace L = r535::rpc_rc_triggered_v17_02;
    if (p.size() < L::kBytes) [[unlikely]] return false;
    out->engine_type = get32(p, L::kNv2080EngineType);
    out->chid = get32(p, L::kChid);
    out->except_type = get32(p, L::kExceptType);
    out->scope = get32(p, L::kScope);
    out->partition = get16(p, L::kPartitionAttributionId);
    return true;
  }
  namespace L = r570::rpc_rc_triggered_v17_02;
  if (p.size() < L::kRcJournalBuffer) [[unlikely]] return false;
  const uint32_t journal = get32(p, L::kRcJournalBufferSize);
  if (journal > p.size() - L::kRcJournalBuffer) [[unlikely]] return false;
  out->engine_type = get32(p, L::kNv2080EngineType);
  out->chid = get32(p, L::kChid);
  out->gfid = get32(p, L::kGfid);
  out->except_level = get32(p, L::kExceptLevel);
  out->except_type = get32(p, L::kExceptType);
  out->scope = get32(p, L::kScope);
  out->partition = get16(p, L::kPartitionAttributionId);
  out->mmu_fault_address = uint64_t{get32(p, L::kMmuFaultAddrHi)} << 32 | get32(p, L::kMmuFaultAddrLo);
  out->mmu_fault_type = get32(p, L::kMmuFaultType);
  out->callback_needed = get8(p, L::kBCallbackNeeded) != 0;
  out->journal = p.subview(L::kRcJournalBuffer, journal);
  return true;
}

bool nv_gsp_parse_os_error_log(NvGspVersion version, ConstByteView p, NvGspOsErrorLog* out) {
  namespace L = r535::rpc_os_error_log_v17_00;   // the 570 layout adds a field at the end
  *out = NvGspOsErrorLog{};
  const uint64_t needed = version == NvGspVersion::R535 ? L::kBytes : r570::rpc_os_error_log_v17_00::kBytes;
  if (p.size() < needed) [[unlikely]] return false;
  out->xid = get32(p, L::kExceptType);
  out->runlist = get32(p, L::kRunlistId);
  out->chid = get32(p, L::kChid);
  if (version == NvGspVersion::R570) out->previous_xid = get32(p, r570::rpc_os_error_log_v17_00::kPreemptiveRemovalPreviousXid);
  // errString is a C string in a 256-byte field: copied up to its terminator, the copy always terminated.
  const ConstByteView text = p.subview(L::kErrString, 256);
  uint32_t length = 0;
  while (length < 256 && text[length] != 0) {
    out->text[length] = static_cast<char>(text[length]);
    ++length;
  }
  out->text[length] = 0;
  return true;
}

// --- the router

void NvGspEventRouter::on_event(Event event, ConstByteView payload) {
  switch (event) {
    case Event::GspInitDone:
      __atomic_store_n(&init_done_, true, __ATOMIC_RELEASE);
      return;
    case Event::GspRunCpuSequencer: {
      ++sequencer_runs_;
      last_sequencer_ = nv_gsp_run_sequencer(payload, sequencer_, bar0_, time_);
      // No reply is sent (8.10); a failure is kept for the boot to report.
      __atomic_store_n(&sequencer_failed_, last_sequencer_.status != NvGspSequencerStatus::Ok, __ATOMIC_RELEASE);
      return;
    }
    case Event::PostEvent: {
      NvGspPostEvent decoded;
      if (!nv_gsp_parse_post_event(payload, &decoded)) [[unlikely]] {
        ++malformed_;
        return;
      }
      if (handler_) handler_->on_post_event(decoded);
      return;
    }
    case Event::RcTriggered: {
      NvGspRcTriggered decoded;
      if (!nv_gsp_parse_rc_triggered(version_, payload, &decoded)) [[unlikely]] {
        ++malformed_;
        return;
      }
      if (handler_) handler_->on_rc_triggered(decoded);
      return;
    }
    case Event::MmuFaultQueued:
      // No payload structure (14.2): the shadow buffer holds the packets.
      if (handler_) handler_->on_mmu_fault_queued();
      return;
    case Event::OsErrorLog: {
      NvGspOsErrorLog decoded;
      if (!nv_gsp_parse_os_error_log(version_, payload, &decoded)) [[unlikely]] {
        ++malformed_;
        return;
      }
      if (handler_) handler_->on_os_error(decoded);
      return;
    }
    case Event::UcodeLibosPrint:
      ++libos_prints_;   // no layout is documented for the print: the raw record is not decoded
      return;
    case Event::PerfBridgelessInfoUpdate:
    case Event::GspSendUserSharedData:
    case Event::GspPostNocatRecord:
    case Event::GspLockdownNotice:
      ++ignored_;
      return;
    default:
      ++unhandled_;
      return;
  }
}

void NvGspEventRouter::on_unknown_event(uint32_t number, ConstByteView payload) {
  (void)payload;
  ++unknown_;
  last_unknown_ = number;
}

}  // namespace hardware::nv_gsp
