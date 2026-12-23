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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellFifoIntr.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellPoll.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellRegisters.hpp"

namespace hardware::nv_maxwell {
namespace {

constexpr const char* kReasons[16] = {
    "PDE", "PDE_SIZE", "PTE", "VA_LIMIT_VIOLATION", "UNBOUND_INST_BLOCK", "PRIV_VIOLATION", "RO_VIOLATION", "WO_VIOLATION",
    "PITCH_MASK_VIOLATION", "WORK_CREATION", "UNSUPPORTED_APERTURE", "COMPRESSION_FAILURE", "UNSUPPORTED_KIND", "REGION_VIOLATION",
    "BOTH_PTES_VALID", "INFO_TYPE_POISONED"};

constexpr const char* kHubClients[32] = {
    "VIP", "CE0", "CE1", "DNISO", "FE", "FECS", "HOST", "HOST_CPU", "HOST_CPU_NB", "ISO", "MMU", "MSPDEC", "MSPPP", "MSVLD", "NISO", "P2P",
    "PD", "PERF", "PMU", "RASTERTWOD", "SCC", "SCC_NB", "SEC", "SSYNC", "GR_CE", "CE2", "XV", "MMU_NB", "MSENC", "DFALCON", "SKED",
    "AFALCON"};

constexpr const char* kGpcClients[0x25] = {
    "L1_0", "T1_0", "PE_0", "L1_1", "T1_1", "PE_1", "L1_2", "T1_2", "PE_2", "L1_3", "T1_3", "PE_3", "RAST", "GCC", "GPCCS", "PROP_0",
    "PROP_1", "PROP_2", "PROP_3", "L1_4", "T1_4", "PE_4", "L1_5", "T1_5", "PE_5", "L1_6", "T1_6", "PE_6", "L1_7", "T1_7", "PE_7", "GPM",
    "LTP_UTLB_0", "LTP_UTLB_1", "LTP_UTLB_2", "LTP_UTLB_3", "GPC_RGG_UTLB"};

// 14.3 fixed fault units, null where the family has none.
constexpr const char* kMaxwellUnits[32] = {
    nullptr, "DISPLAY", "CAPTURE", "IFB", "BAR1", "BAR2", "SCHED", "HOST0", "HOST1", "HOST2", "HOST3", "HOST4", "HOST5", "HOST6", "HOST7",
    "HOSTSR", nullptr, nullptr, nullptr, "PERF", nullptr, nullptr, nullptr, "PMU", "PTP", nullptr, nullptr, nullptr, nullptr, nullptr,
    nullptr, nullptr};
constexpr const char* kPascalUnits[32] = {
    nullptr, "DISPLAY", nullptr, "IFB", "BAR1", "BAR2", "HOST0", "HOST1", "HOST2", "HOST3", "HOST4", "HOST5", "HOST6", "HOST7", "HOST8",
    "HOST9", "HOST10", nullptr, nullptr, "PERF", nullptr, nullptr, nullptr, "PMU", "PTP", nullptr, nullptr, nullptr, nullptr, nullptr,
    nullptr, "PHYSICAL"};

constexpr const char* kPbdmaIntr0[32] = {
    "MEMREQ", "MEMACK_TIMEOUT", "MEMACK_EXTRA", "MEMDAT_TIMEOUT", "MEMDAT_EXTRA", "MEMFLUSH", "MEMOP", "LBCONNECT", "LBREQ",
    "LBACK_TIMEOUT", "LBACK_EXTRA", "LBDAT_TIMEOUT", "LBDAT_EXTRA", "GPFIFO", "GPPTR", "GPENTRY", "GPCRC", "PBPTR", "PBENTRY", "PBCRC",
    "XBARCONNECT", "METHOD", "METHODCRC", "DEVICE", nullptr, "SEMAPHORE", "ACQUIRE", "PRI", nullptr, "NO_CTXSW_SEG", "PBSEG", "SIGNATURE"};
constexpr const char* kPbdmaIntr1[5] = {"HCE_RE_ILLEGAL_OP", "HCE_RE_ALIGNB", "HCE_PRIV", "HCE_ILLEGAL_MTHD", "HCE_ILLEGAL_CLASS"};

constexpr uint32_t bits(uint32_t v, uint32_t shift, uint32_t width) { return (v >> shift) & ((1u << width) - 1u); }

// The engine of PTOP whose fault ID is `unit`, or -1.
int8_t engine_of_unit(const NvMaxwellFifoInfo* fifo, uint32_t unit) {
  if (fifo == nullptr) return -1;
  for (uint32_t e = 0; e < fifo->engine_count && e < kFifoMaxEngines; ++e) {
    if (fifo->engines[e].has_fault_id && fifo->engines[e].fault_id == unit) return static_cast<int8_t>(e);
  }
  return -1;
}

// The engine status word of 5.8.
struct EngineStatus {
  bool busy = false, faulted = false, ctxsw = false, next_tsg = false, prev_tsg = false;
  uint32_t next = 0, prev = 0;
};
EngineStatus decode_engine(uint32_t v) {
  EngineStatus s;
  s.busy = (v >> 31) & 1;
  s.faulted = (v >> 30) & 1;
  s.next_tsg = (v >> 28) & 1;
  s.next = bits(v, 16, 12);
  s.ctxsw = (v >> 15) & 1;
  s.prev_tsg = (v >> 12) & 1;
  s.prev = v & 0xfff;
  return s;
}
// Whether the engine holds `id` (a TSG when `tsg`): as its loaded context, or as the one it is switching to.
bool holds(const EngineStatus& s, uint32_t id, bool tsg) {
  const bool prev = s.prev == id && s.prev_tsg == tsg;
  const bool next = s.ctxsw && s.next == id && s.next_tsg == tsg;
  return prev || next;
}

uint32_t pbdma_base(uint32_t n) { return reg::kPbdmaBase + reg::kPbdmaStride * n; }

// One PBDMA (14.4). Returns the INTR_0 causes that remain after the software methods.
void service_pbdma(const NvMaxwellFifoInfo& fifo, driver::IRegisterSpace& bar0, INvMaxwellFifoEvents& events, uint32_t n, NvMaxwellFifoReport* r) {
  (void)fifo;
  const uint32_t base = pbdma_base(n);
  const uint32_t stat0 = bar0.read32(base + reg::kPbdmaIntr0) & bar0.read32(base + reg::kPbdmaIntr0Enable);
  const uint32_t channel = bar0.read32(base + reg::kPbdmaChannel) & 0xfff;
  uint32_t left = stat0;
  if (stat0 & kPbdmaIntrDevice) {
    // nvgpu's walk of the four method slots: only subchannels 5-7 carry software methods; each one is handed over and replaced by a NOP.
    bool all = true;
    for (uint32_t slot = 0; slot < 4; ++slot) {
      const uint32_t at = base + reg::kPbdmaMethod0 + reg::kPbdmaMethodSlotStride * slot;
      const uint32_t method = bar0.read32(at);
      const uint32_t subchannel = bits(method, 16, 3);
      if (subchannel < 5) continue;
      const uint32_t data = bar0.read32(at + 4);
      const bool handled = events.software_method(n, channel, subchannel, method & 0x3ffc, data);
      r->software_methods += handled;
      all &= handled;
      bar0.write32(at, kPbdmaMethodNop);
    }
    if (all) left &= ~kPbdmaIntrDevice;
  }
  uint32_t stat1 = bar0.read32(base + reg::kPbdmaIntr1) & bar0.read32(base + reg::kPbdmaIntr1Enable);
  if (stat1 != 0) {
    (void)bar0.read32(base + reg::kPbdmaHceInfo0);   // the extra information of 14.4, read with the status (reported by the receiver)
    (void)bar0.read32(base + reg::kPbdmaHceInfo1);
  }
  const bool fatal = (left & kPbdmaFatal) != 0;
  if (fatal) r->fatal_pbdmas |= 1u << n;
  if (left != 0 || stat1 != 0) events.pbdma_error(n, channel, left, stat1, fatal);
  // Every cause but DEVICE stops on METHOD0: it becomes a NOP so the PBDMA can continue (14.4); PBENTRY also resets PB_HEADER.
  if ((stat0 & ~kPbdmaIntrDevice) != 0) {
    bar0.write32(base + reg::kPbdmaMethod0, kPbdmaMethodNop);
    if (stat0 & kPbdmaIntrPbentry) bar0.write32(base + reg::kPbdmaPbHeader, kPbdmaPbHeaderReset);
  }
  if (stat0 != 0) bar0.write32(base + reg::kPbdmaIntr0, stat0);
  if (stat1 != 0) bar0.write32(base + reg::kPbdmaIntr1, stat1);
}

}  // namespace

const char* nvmaxwell_fault_reason_name(uint32_t reason) { return reason < 16 ? kReasons[reason] : "UNKNOWN"; }
const char* nvmaxwell_fault_hub_client_name(uint32_t client) { return client < 32 ? kHubClients[client] : "UNKNOWN"; }
const char* nvmaxwell_fault_gpc_client_name(uint32_t client) { return client < 0x25 ? kGpcClients[client] : "UNKNOWN"; }

const char* nvmaxwell_fault_unit_name(const NvMaxwellChip& chip, const NvMaxwellFifoInfo* fifo, uint32_t unit) {
  if (unit >= kFaultUnits) return "UNKNOWN";
  const char* fixed = chip.is_pascal() ? kPascalUnits[unit] : kMaxwellUnits[unit];
  if (fixed) return fixed;
  const int8_t e = engine_of_unit(fifo, unit);
  return e >= 0 ? nvmaxwell_engine_kind_name(fifo->engines[e].kind) : "UNKNOWN";
}

bool nvmaxwell_decode_fault(const NvMaxwellChip& chip, const NvMaxwellFifoInfo* fifo, uint32_t unit, uint32_t instance_word, uint32_t address_lo,
                            uint32_t address_hi, uint32_t info, NvMaxwellMmuFault* out) {
  if (unit >= kFaultUnits || out == nullptr) [[unlikely]] return false;
  NvMaxwellMmuFault f;
  f.unit = unit;
  f.instance = uint64_t{instance_word & 0x0fffffffu} << 12;
  f.address = (uint64_t{address_hi} << 32) | address_lo;
  f.info = info;
  f.gpc = static_cast<uint8_t>(bits(info, 24, 5));
  if (chip.is_pascal()) {
    f.reason = static_cast<uint8_t>(bits(info, 0, 5));
    f.hub = bits(info, 20, 1) != 0;
    f.access = static_cast<uint8_t>(bits(info, 16, 3));
    f.client = static_cast<uint8_t>(bits(info, 8, 7));
  } else {
    f.reason = static_cast<uint8_t>(bits(info, 0, 4));
    f.hub = bits(info, 6, 1) != 0;
    f.access = static_cast<uint8_t>(bits(info, 7, 1));
    f.client = static_cast<uint8_t>(bits(info, 8, 6));
  }
  f.engine = engine_of_unit(fifo, unit);
  f.unit_name = nvmaxwell_fault_unit_name(chip, fifo, unit);
  f.reason_name = nvmaxwell_fault_reason_name(f.reason);
  f.client_name = f.hub ? nvmaxwell_fault_hub_client_name(f.client) : nvmaxwell_fault_gpc_client_name(f.client);
  *out = f;
  return true;
}

const char* nvmaxwell_pfifo_intr_name(uint32_t bit) {
  switch (bit) {
    case 0: return "BIND_ERROR";
    case 4: return "PIO_ERROR";
    case 8: return "SCHED_ERROR";
    case 16: return "CHSW_ERROR";
    case 23: return "FB_FLUSH_TIMEOUT";
    case 24: return "LB_ERROR";
    case 27: return "DROPPED_MMU_FAULT";
    case 28: return "MMU_FAULT";
    case 29: return "PBDMA_INTR";
    case 30: return "RUNLIST_EVENT";
    case 31: return "NON_STALL";
    default: return nullptr;
  }
}

const char* nvmaxwell_bind_error_name(uint32_t code) {
  switch (code) {
    case 1: return "BIND_NOT_UNBOUND";
    case 2: return "SNOOP_WITHOUT_BAR1";
    case 3: return "UNBIND_WHILE_RUNNING";
    case 5: return "INVALID_RUNLIST";
    case 6: return "INVALID_CTX_TGT";
    case 0xb: return "UNBIND_WHILE_PARKED";
    default: return "UNKNOWN";
  }
}

const char* nvmaxwell_pbdma_intr0_name(uint32_t bit) { return bit < 32 ? kPbdmaIntr0[bit] : nullptr; }
const char* nvmaxwell_pbdma_intr1_name(uint32_t bit) { return bit < 5 ? kPbdmaIntr1[bit] : nullptr; }

void nvmaxwell_fifo_intr(const NvMaxwellChip& chip, const NvMaxwellFifoInfo& fifo, driver::IRegisterSpace& bar0, INvMaxwellFifoEvents& events,
                         NvMaxwellFifoReport* report) {
  NvMaxwellFifoReport r;
  const uint32_t intr = bar0.read32(reg::kFifoIntr);
  r.read = nvmaxwell_check_read(intr);
  if (r.read != NvMaxwellStatus::Ok) [[unlikely]] {
    if (report) *report = r;
    return;
  }
  const uint32_t enable = bar0.read32(reg::kFifoIntrEnable);
  r.status = intr & enable;
  uint32_t pending = r.status;
  auto done = [&](uint32_t bit) {
    bar0.write32(reg::kFifoIntr, bit);
    r.handled |= bit;
    pending &= ~bit;
  };
  if (pending & kPfifoBindError) {
    r.bind_code = static_cast<uint8_t>(bar0.read32(reg::kFifoBindError) & 0xff);
    done(kPfifoBindError);
  }
  if (pending & kPfifoPioError) done(kPfifoPioError);   // NVE0Kepler.md 14.3: reported only
  if (pending & kPfifoSchedError) {
    r.sched_code = static_cast<uint8_t>(bar0.read32(reg::kFifoSchedError) & 0xff);
    if (r.sched_code == kSchedCtxswTimeout) {
      r.ctxsw_timeout = true;
      events.ctxsw_timeout();
    }
    done(kPfifoSchedError);
  }
  if (pending & kPfifoChswError) {
    r.chsw_status = bar0.read32(reg::kFifoChswError);
    bar0.write32(reg::kFifoChswError, r.chsw_status);
    done(kPfifoChswError);
  }
  if (pending & kPfifoFbFlushTimeout) done(kPfifoFbFlushTimeout);
  if (pending & kPfifoLbError) done(kPfifoLbError);
  if (pending & kPfifoDroppedMmuFault) {
    r.dropped_units = bar0.read32(reg::kFifoFaultPending);
    done(kPfifoDroppedMmuFault);
  }
  if (pending & kPfifoMmuFault) {
    const uint32_t units = bar0.read32(reg::kFifoFaultPending);
    if (nvmaxwell_check_read(units) == NvMaxwellStatus::Ok) {
      for (uint32_t left = units; left != 0; left &= left - 1) {
        const uint32_t unit = static_cast<uint32_t>(__builtin_ctz(left));
        const uint32_t at = reg::kFifoFaultUnit + reg::kFifoFaultUnitStride * unit;
        NvMaxwellMmuFault fault;
        const uint32_t instance = bar0.read32(at), lo = bar0.read32(at + 4), hi = bar0.read32(at + 8), info = bar0.read32(at + 0xc);
        if (nvmaxwell_decode_fault(chip, &fifo, unit, instance, lo, hi, info, &fault)) {
          if (fault.engine >= 0) {
            const uint32_t trigger = bar0.read32(reg::kFifoEngineFault + 4u * fifo.engines[fault.engine].engine_id);
            fault.forced = nvmaxwell_check_read(trigger) == NvMaxwellStatus::Ok && (trigger & 0x100u) != 0;
          }
          if (unit == 4) events.bar_fault(1);
          if (unit == 5) events.bar_fault(2);
          events.mmu_fault(fault);
        }
        bar0.write32(reg::kFifoFaultPending, 1u << unit);
      }
      r.fault_units = units;
    }
    done(kPfifoMmuFault);
  }
  if (pending & kPfifoPbdma) {
    const uint32_t pbdmas = bar0.read32(reg::kFifoPbdmaPending);
    if (nvmaxwell_check_read(pbdmas) == NvMaxwellStatus::Ok) {
      for (uint32_t left = pbdmas; left != 0; left &= left - 1) {
        const uint32_t n = static_cast<uint32_t>(__builtin_ctz(left));
        if ((fifo.pbdma_mask >> n) & 1) service_pbdma(fifo, bar0, events, n, &r);
        bar0.write32(reg::kFifoPbdmaPending, 1u << n);
      }
      r.pbdmas = pbdmas;
    }
    done(kPfifoPbdma);
  }
  if (pending & kPfifoRunlistEvent) {
    r.runlist_events = bar0.read32(reg::kFifoRunlistIntr);
    bar0.write32(reg::kFifoRunlistIntr, r.runlist_events);
    done(kPfifoRunlistEvent);
  }
  if (pending & kPfifoNonStall) {
    r.non_stall = true;
    events.non_stall();
    done(kPfifoNonStall);
  }
  if (pending != 0) [[unlikely]] {
    // Not understood: acknowledged and masked off (NVE0Kepler.md 14.3).
    bar0.write32(reg::kFifoIntr, pending);
    bar0.write32(reg::kFifoIntrEnable, enable & ~pending);
    r.masked = pending;
  }
  if (report) *report = r;
}

NvMaxwellStatus nvmaxwell_fifo_recover(const NvMaxwellChip& chip, const NvMaxwellFifoInfo& fifo, NvMaxwellScheduler& scheduler,
                                       driver::IRegisterSpace& bar0, driver::ITimeSource& time, INvMaxwellRecoveryHooks& hooks, uint32_t channel,
                                       NvMaxwellRecoveryReport* report) {
  (void)chip;
  NvMaxwellRecoveryReport rep;
  const Optional<NvMaxwellChannelRecord> found = scheduler.find_channel(channel);
  if (!found.has_value()) [[unlikely]] return NvMaxwellStatus::BadArgument;
  const NvMaxwellChannelRecord self = found.value();
  rep.tsg = self.in_tsg;
  rep.group = self.in_tsg ? self.tsg : self.id;
  rep.runlist = self.runlist;
  uint32_t group[kMaxTsgChannels] = {};
  const uint32_t members = scheduler.group_of(channel, ArrayView<uint32_t>(group));
  const uint32_t stored = members < kMaxTsgChannels ? members : kMaxTsgChannels;
  const uint32_t runlist_bit = 1u << self.runlist;
  NvMaxwellStatus first = NvMaxwellStatus::Ok;
  auto note = [&first](NvMaxwellStatus s) {
    if (first == NvMaxwellStatus::Ok && s != NvMaxwellStatus::Ok) first = s;
  };

  // 1. Block the runlist, disable every channel of the group, preempt the group.
  note(nvmaxwell_update(bar0, reg::kFifoRunlistBlock, runlist_bit, runlist_bit));
  for (uint32_t i = 0; i < stored; ++i) note(nvmaxwell_channel_disable(bar0, group[i]));
  const NvMaxwellStatus preempted = nvmaxwell_preempt(bar0, time, self.in_tsg, rep.group);
  if (preempted == NvMaxwellStatus::Timeout) {
    rep.preempt_timed_out = true;
  } else {
    note(preempted);
  }
  // 2. Off the runlist; the runlist's PBDMAs idle.
  rep.channels = scheduler.kill(ArrayView<const uint32_t>(group, stored));
  for (uint32_t p = 0; p < kFifoMaxPbdmas; ++p) {
    if (((fifo.pbdma_mask >> p) & 1) == 0 || (fifo.pbdma_runlists[p] & runlist_bit) == 0) continue;
    const NvMaxwellStatus idle = nvmaxwell_poll(bar0, time, reg::kFifoPbdmaStatus + 4 * p, reg::kFifoPbdmaStatusBusy, 0);
    if (idle == NvMaxwellStatus::Timeout) {
      rep.pbdmas_timed_out = true;
    } else {
      note(idle);
    }
  }
  // 3. Every engine of the runlist that still holds the group (or reports a fault) is reset.
  for (uint32_t e = 0; e < fifo.engine_count && e < kFifoMaxEngines; ++e) {
    const NvMaxwellEngine& engine = fifo.engines[e];
    if (engine.runlist != self.runlist) continue;
    const uint32_t value = bar0.read32(reg::kFifoEngineStatus + reg::kFifoEngineStatusStride * engine.engine_id);
    const NvMaxwellStatus read = nvmaxwell_check_read(value);
    if (read != NvMaxwellStatus::Ok) [[unlikely]] {
      note(read);
      continue;
    }
    const EngineStatus status = decode_engine(value);
    if (status.faulted) rep.faulted_engines |= 1u << e;
    if (!holds(status, rep.group, self.in_tsg) && !status.faulted) continue;
    if (hooks.reset_engine(engine)) {
      rep.engines_reset |= 1u << e;
    } else {
      rep.engines_reset_failed |= 1u << e;
      note(NvMaxwellStatus::ResetFailed);
    }
  }
  // 4. Resubmit without the group, clear the runlist's fault state, unblock.
  note(scheduler.commit(bar0, time, self.runlist));
  bar0.write32(reg::kFifoRunlistFaultClear, runlist_bit);
  note(nvmaxwell_update(bar0, reg::kFifoRunlistBlock, runlist_bit, 0));
  if (report) *report = rep;
  return first;
}

NvMaxwellStatus nvmaxwell_ctxsw_timeout_begin(const NvMaxwellFifoInfo& fifo, driver::IRegisterSpace& bar0, uint32_t* forced) {
  uint32_t done = 0;
  for (uint32_t e = 0; e < fifo.engine_count && e < kFifoMaxEngines; ++e) {
    const NvMaxwellEngine& engine = fifo.engines[e];
    const uint32_t value = bar0.read32(reg::kFifoEngineStatus + reg::kFifoEngineStatusStride * engine.engine_id);
    const NvMaxwellStatus read = nvmaxwell_check_read(value);
    if (read != NvMaxwellStatus::Ok) [[unlikely]] {
      if (forced) *forced = done;
      return read;
    }
    const EngineStatus status = decode_engine(value);
    if (!status.busy || !status.ctxsw || !engine.has_fault_id || engine.runlist >= kMaxRunlists) continue;
    const uint32_t runlist_bit = 1u << engine.runlist;
    NvMaxwellStatus s = nvmaxwell_update(bar0, reg::kFifoRunlistBlock, runlist_bit, runlist_bit);
    if (s == NvMaxwellStatus::Ok) s = nvmaxwell_update(bar0, reg::kFifoIntrEnable, kPfifoSchedError, 0);
    if (s != NvMaxwellStatus::Ok) [[unlikely]] {
      if (forced) *forced = done;
      return s;
    }
    bar0.write32(reg::kFifoIntr, kPfifoSchedError);
    bar0.write32(reg::kFifoEngineFault + 4 * engine.engine_id, 0x100u | engine.fault_id);
    s = nvmaxwell_update(bar0, reg::kFifoRunlistBlock, runlist_bit, 0);
    if (s != NvMaxwellStatus::Ok) [[unlikely]] {
      if (forced) *forced = done;
      return s;
    }
    done |= 1u << e;
  }
  if (forced) *forced = done;
  return NvMaxwellStatus::Ok;
}

NvMaxwellStatus nvmaxwell_ctxsw_timeout_end(const NvMaxwellFifoInfo& fifo, driver::IRegisterSpace& bar0, uint32_t engine) {
  if (engine >= fifo.engine_count || engine >= kFifoMaxEngines) [[unlikely]] return NvMaxwellStatus::BadArgument;
  bar0.write32(reg::kFifoEngineFault + 4 * fifo.engines[engine].engine_id, 0);
  return nvmaxwell_update(bar0, reg::kFifoIntrEnable, kPfifoSchedError, kPfifoSchedError);
}

}  // namespace hardware::nv_maxwell
