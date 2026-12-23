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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerFifo.hpp"

namespace hardware::nv_kepler {

namespace {

namespace mf = nv_memfifo;

constexpr uint32_t kFifoIntr = 0x002100;
constexpr uint32_t kFifoIntrEn = 0x002140;
constexpr uint32_t kBindError = 0x00252c;
constexpr uint32_t kSchedError = 0x00254c;
constexpr uint32_t kChswError = 0x00256c;
constexpr uint32_t kFaultUnits = 0x00259c;
constexpr uint32_t kPbdmaPending = 0x0025a0;
constexpr uint32_t kRunlistIntr = 0x002a00;
constexpr uint32_t kIfbBlock = 0x001718;
constexpr uint32_t kEngineStatus = 0x002640;

constexpr uint32_t kPbdmaBase = 0x040000;
constexpr uint32_t kPbdmaStride = 0x2000;
constexpr uint32_t kPbdmaMethod0 = 0x0c0;
constexpr uint32_t kPbdmaData0 = 0x0c4;
constexpr uint32_t kPbdmaIntr0 = 0x108;
constexpr uint32_t kPbdmaIntrEn0 = 0x10c;
constexpr uint32_t kPbdmaChannel = 0x120;
constexpr uint32_t kPbdmaIntr1 = 0x148;
constexpr uint32_t kPbdmaIntrEn1 = 0x14c;

constexpr uint32_t kFaultBar1 = 0x04, kFaultBar2 = 0x05, kFaultIfb = 0x03;

constexpr uint32_t kGrLoadingNvidia = 0x409808, kGrLoadingNvidiaBit = 1u << 19;
constexpr uint32_t kGrLoadingNouveau = 0x40981c, kGrLoadingNouveauBit = 1u << 6;

void mmu_faults(driver::IRegisterSpace& bar0, const NvKeplerFifoState& fifo, INvKeplerFifoEvents& events, NvKeplerFifoIntr* r) {
  const uint32_t units = bar0.read32(kFaultUnits);
  for (uint32_t left = units; left != 0; left &= left - 1) {
    const uint32_t unit = static_cast<uint32_t>(__builtin_ctz(left));
    mf::NvMemFifoMmuFault fault;
    const bool decoded = mf::nvmf_read_fault_unit(fifo.memfifo, bar0, unit, &fault);
    bar0.write32(kFaultUnits, 1u << unit);
    // Recovery step 2 (14.3): BAR1 and BAR2 are re-bound by the receiver; the IFB register is rewritten unchanged here.
    if (unit == kFaultBar1) events.rebind_bar(1);
    if (unit == kFaultBar2) events.rebind_bar(2);
    if (unit == kFaultIfb) bar0.write32(kIfbBlock, bar0.read32(kIfbBlock));
    if (decoded) events.mmu_fault(fault);
  }
  r->fault_units = units;
}

void pbdma_one(driver::IRegisterSpace& bar0, INvKeplerFifoEvents& events, uint32_t p, NvKeplerFifoIntr* r) {
  const uint32_t base = kPbdmaBase + p * kPbdmaStride;
  const uint32_t stat0 = bar0.read32(base + kPbdmaIntr0) & bar0.read32(base + kPbdmaIntrEn0);
  const uint32_t method = bar0.read32(base + kPbdmaMethod0);
  const uint32_t data = bar0.read32(base + kPbdmaData0);
  const uint32_t channel = bar0.read32(base + kPbdmaChannel) & 0xfff;
  uint32_t report0 = stat0;
  if ((stat0 & kNvKeplerPbdmaDevice) != 0 && events.software_method(channel, (method >> 16) & 7, method & 0x3ffc, data)) {
    report0 &= ~kNvKeplerPbdmaDevice;
    ++r->software_methods;
  }
  const bool fatal = (stat0 & kNvKeplerPbdmaFatal) != 0;
  if (fatal) r->fatal_pbdmas |= 1u << p;
  // Step 4: the method slot becomes a NOP, then INTR_0 is acknowledged.
  bar0.write32(base + kPbdmaMethod0, kNvKeplerPbdmaMethodReset);
  bar0.write32(base + kPbdmaIntr0, stat0);
  // Step 5: the host copy engine errors.
  const uint32_t stat1 = bar0.read32(base + kPbdmaIntr1) & bar0.read32(base + kPbdmaIntrEn1);
  if (stat1 != 0) bar0.write32(base + kPbdmaIntr1, stat1);
  if (report0 != 0 || stat1 != 0) events.pbdma_error(p, channel, report0, stat1, fatal);
}

void pbdmas(driver::IRegisterSpace& bar0, const NvKeplerFifoState& fifo, INvKeplerFifoEvents& events, NvKeplerFifoIntr* r) {
  const uint32_t pending = bar0.read32(kPbdmaPending);
  r->pbdmas = pending;
  for (uint32_t left = pending; left != 0; left &= left - 1) {
    const uint32_t p = static_cast<uint32_t>(__builtin_ctz(left));
    // A bit for a PBDMA the probe did not find has no registers to service: it is only acknowledged.
    if ((fifo.pbdmas.mask >> p) & 1u) pbdma_one(bar0, events, p, r);
    bar0.write32(kPbdmaPending, 1u << p);
  }
}

}  // namespace

NvKeplerStatus nvk_memfifo_chip(const NvKeplerChip& chip, mf::NvMemFifoChip* out) {
  if (out == nullptr) [[unlikely]] return NvKeplerStatus::BadArgument;
  mf::NvMemFifoChip memfifo;
  if (!mf::nvmf_describe_chip(chip.chipset, &memfifo) || memfifo.generation != mf::NvMemFifoGeneration::Kepler) [[unlikely]] {
    return NvKeplerStatus::UnknownChip;
  }
  if (memfifo.channels != chip.channels || memfifo.pbdma_stride != kPbdmaStride) [[unlikely]] return NvKeplerStatus::BadState;
  *out = memfifo;
  return NvKeplerStatus::Ok;
}

NvKeplerStatus nvk_fifo_init(driver::IRegisterSpace& bar0, const NvKeplerChip& chip, uint64_t userd_bar1, NvKeplerFifoState* out) {
  if (out == nullptr) [[unlikely]] return NvKeplerStatus::BadArgument;
  if ((userd_bar1 & 0xfff) != 0 || (userd_bar1 >> 12) > 0x0fffffffu) [[unlikely]] return NvKeplerStatus::BadArgument;
  NvKeplerFifoState fifo;
  const NvKeplerStatus described = nvk_memfifo_chip(chip, &fifo.memfifo);
  if (described != NvKeplerStatus::Ok) [[unlikely]] return described;
  mf::NvMemFifoTopology topology;
  const mf::NvMemFifoWait wait = mf::nvmf_gk104_fifo_init(fifo.memfifo, bar0, userd_bar1, &fifo.pbdmas, &topology);
  switch (wait) {
    case mf::NvMemFifoWait::Ok: break;
    case mf::NvMemFifoWait::BadArgument: [[unlikely]] return NvKeplerStatus::BadArgument;
    case mf::NvMemFifoWait::NoDevice: [[unlikely]] return fifo.pbdmas.mask == 0 ? NvKeplerStatus::DeviceLost : NvKeplerStatus::BadState;
    default: [[unlikely]] return NvKeplerStatus::BadState;
  }
  const NvKeplerStatus engines = nvk_engines_from_topology(topology, &fifo.engines);
  if (engines != NvKeplerStatus::Ok) [[unlikely]] return engines;
  *out = fifo;
  return NvKeplerStatus::Ok;
}

const char* nvk_fifo_intr_name(uint32_t bit) {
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
    case 30: return "RUNLIST";
    case 31: return "NON_STALL";
    default: return nullptr;
  }
}

const char* nvk_fifo_bind_error_name(uint32_t code) {
  switch (code) {
    case 0x01: return "BIND_NOT_UNBOUND";
    case 0x02: return "SNOOP_WITHOUT_BAR1";
    case 0x03: return "UNBIND_WHILE_RUNNING";
    case 0x05: return "INVALID_RUNLIST";
    case 0x06: return "INVALID_CTX_TGT";
    case 0x0b: return "UNBIND_WHILE_PARKED";
    default: return nullptr;
  }
}

const char* nvk_pbdma_intr0_name(uint32_t bit) {
  static constexpr const char* kNames[32] = {
      "MEMREQ",     "MEMACK_TIMEOUT", "MEMACK_EXTRA", "MEMDAT_TIMEOUT", "MEMDAT_EXTRA", "MEMFLUSH", "MEMOP",         "LBCONNECT",
      "LBREQ",      "LBACK_TIMEOUT",  "LBACK_EXTRA",  "LBDAT_TIMEOUT",  "LBDAT_EXTRA",  "GPFIFO",   "GPPTR",         "GPENTRY",
      "GPCRC",      "PBPTR",          "PBENTRY",      "PBCRC",          "XBARCONNECT",  "METHOD",   "METHODCRC",     "DEVICE",
      nullptr,      "SEMAPHORE",      "ACQUIRE",      "PRI",            nullptr,        "NO_CTXSW_SEG", "PBSEG",     "SIGNATURE",
  };
  return bit < 32 ? kNames[bit] : nullptr;
}

const char* nvk_pbdma_intr1_name(uint32_t bit) {
  static constexpr const char* kNames[5] = {"RE_ILLEGAL_OP", "RE_ALIGNB", "PRIV", "ILLEGAL_MTHD", "ILLEGAL_CLASS"};
  return bit < 5 ? kNames[bit] : nullptr;
}

NvKeplerStatus nvk_fifo_intr(driver::IRegisterSpace& bar0, const NvKeplerFifoState& fifo, INvKeplerFifoEvents& events, NvKeplerFifoIntr* out) {
  if (out == nullptr) [[unlikely]] return NvKeplerStatus::BadArgument;
  NvKeplerFifoIntr r;
  const uint32_t intr = bar0.read32(kFifoIntr);
  if (intr == 0xffffffffu) [[unlikely]] {
    *out = r;
    return NvKeplerStatus::DeviceLost;
  }
  const uint32_t enable = bar0.read32(kFifoIntrEn);
  r.status = intr & enable;
  const uint32_t pending = r.status;
  auto ack = [&](uint32_t bit) {
    bar0.write32(kFifoIntr, bit);
    r.handled |= bit;
  };
  if (pending & kNvKeplerFifoBindError) {
    r.bind_code = bar0.read32(kBindError) & 0xff;
    ack(kNvKeplerFifoBindError);
  }
  if (pending & kNvKeplerFifoPioError) {
    r.pio_error = true;
    ack(kNvKeplerFifoPioError);
  }
  if (pending & kNvKeplerFifoSchedError) {
    r.sched_code = bar0.read32(kSchedError) & 0xff;
    if (r.sched_code == kNvKeplerSchedCtxswTimeout) {
      r.ctxsw_timeout = true;
      events.ctxsw_timeout();
    }
    ack(kNvKeplerFifoSchedError);
  }
  if (pending & kNvKeplerFifoChswError) {
    r.chsw_status = bar0.read32(kChswError);
    bar0.write32(kChswError, r.chsw_status);
    ack(kNvKeplerFifoChswError);
  }
  if (pending & kNvKeplerFifoFbFlushTimeout) {
    r.fb_flush_timeout = true;
    ack(kNvKeplerFifoFbFlushTimeout);
  }
  if (pending & kNvKeplerFifoLbError) {
    r.lb_error = true;
    ack(kNvKeplerFifoLbError);
  }
  if (pending & kNvKeplerFifoDroppedMmuFault) {
    r.dropped_units = bar0.read32(kFaultUnits);
    ack(kNvKeplerFifoDroppedMmuFault);
  }
  if (pending & kNvKeplerFifoMmuFault) {
    mmu_faults(bar0, fifo, events, &r);
    ack(kNvKeplerFifoMmuFault);
  }
  if (pending & kNvKeplerFifoPbdma) {
    pbdmas(bar0, fifo, events, &r);
    ack(kNvKeplerFifoPbdma);
  }
  if (pending & kNvKeplerFifoRunlist) {
    r.runlists = bar0.read32(kRunlistIntr);
    bar0.write32(kRunlistIntr, r.runlists);
    if (r.runlists != 0) events.runlist_event(r.runlists);
    ack(kNvKeplerFifoRunlist);
  }
  if (pending & kNvKeplerFifoNonStall) {
    r.non_stall = true;
    ack(kNvKeplerFifoNonStall);
    events.non_stall();
  }
  const uint32_t unnamed = pending & ~kNvKeplerFifoNamed;
  if (unnamed != 0) [[unlikely]] {
    bar0.write32(kFifoIntrEn, enable & ~unnamed);
    bar0.write32(kFifoIntr, unnamed);
    r.masked = unnamed;
  }
  *out = r;
  return NvKeplerStatus::Ok;
}

NvKeplerEngineStatus nvk_engine_status_decode(uint32_t value, bool gr_loading) {
  NvKeplerEngineStatus s;
  s.busy = (value >> 31) & 1;
  s.faulted = (value >> 30) & 1;
  s.next_is_tsg = (value >> 28) & 1;
  s.next_id = (value >> 16) & 0xfff;
  s.ctxsw = (value >> 15) & 1;
  s.save = (value >> 14) & 1;
  s.load = (value >> 13) & 1;
  s.prev_is_tsg = (value >> 12) & 1;
  s.prev_id = value & 0xfff;
  const bool next = s.busy && s.ctxsw && s.load && (!s.save || gr_loading);
  s.owner = next ? s.next_id : s.prev_id;
  s.owner_is_tsg = next ? s.next_is_tsg : s.prev_is_tsg;
  return s;
}

Optional<uint32_t> nvk_engine_status_read(driver::IRegisterSpace& bar0, uint32_t engine_id) {
  if (engine_id >= 32) [[unlikely]] return {};
  const uint32_t value = bar0.read32(kEngineStatus + engine_id * 8);
  if (value == 0xffffffffu) [[unlikely]] return {};
  return value;
}

bool nvk_gr_ctxsw_loading(driver::IRegisterSpace& bar0, bool nvidia_firmware) {
  return nvidia_firmware ? (bar0.read32(kGrLoadingNvidia) & kGrLoadingNvidiaBit) != 0
                         : (bar0.read32(kGrLoadingNouveau) & kGrLoadingNouveauBit) != 0;
}

}  // namespace hardware::nv_kepler
