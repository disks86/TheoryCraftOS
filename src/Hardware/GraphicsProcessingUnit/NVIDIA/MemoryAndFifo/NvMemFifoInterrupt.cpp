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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoInterrupt.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoBits.hpp"

namespace hardware::nv_memfifo {

namespace {

using G = NvMemFifoGeneration;

constexpr uint32_t kCache1Nv04 = 0x003800;      // METHOD[i] at +8i, DATA[i] at +8i + 4 (NV04-NV3x)
constexpr uint32_t kCache1Nv40 = 0x090000;      // NV4x (and the NV50 family, status file)
constexpr uint32_t kNv50MethodCount = 0x003364;
constexpr uint32_t kNv50HoPut = 0x003320;
constexpr uint32_t kNv50HoGet = 0x003328;
constexpr uint32_t kNv50IbPut = 0x003330;
constexpr uint32_t kNv50IbGet = 0x003334;
constexpr uint32_t kGt215IntrNonStall = 0x002104;
constexpr uint32_t kGt215IntrNonStallEnable = 0x002144;
constexpr uint32_t kNv40GrContext = 0x0032e0;
constexpr uint32_t kNv40MpegContext = 0x00330c;
constexpr uint32_t kNv40RamfcGr = 0x38;
constexpr uint32_t kNv40RamfcMpeg = 0x54;
constexpr uint32_t kPull0Enable = 1u << 0;
constexpr uint32_t kPull0HashFailed = 1u << 4;
constexpr uint32_t kPull0HashBusy = 1u << 12;
constexpr uint64_t kPauseTimeoutUs = 2000 * 1000;
constexpr uint64_t kPollUs = 10;

bool pre_gpfifo(const NvMemFifoChip& chip) { return chip.known() && !chip.gpfifo; }
bool nv50_family(const NvMemFifoChip& chip) { return chip.generation == G::Nv50 || chip.generation == G::G84; }

uint32_t rd(driver::IRegisterSpace& bar0, uint32_t offset) { return static_cast<uint32_t>(bar0.read(offset, 4)); }
void wr(driver::IRegisterSpace& bar0, uint32_t offset, uint32_t value) { bar0.write(offset, 4, value); }

// The loaded channel: CACHE1_PUSH1 masked to the channel ids ([3:0] NV04, [4:0] NV10-NV4x, [6:0] NV50 family).
uint32_t loaded_channel(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0) { return rd(bar0, kNvmfCache1Push1) & (chip.channels - 1); }

void cache_error(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, INvMemFifoSoftwareObjects* objects, NvMemFifoCacheError* out) {
  NvMemFifoCacheError e;
  e.channel = loaded_channel(chip, bar0);
  e.get = rd(bar0, kNvmfCache1Get);
  const uint32_t index = (e.get & 0x7ff) >> 2;
  const uint32_t base = chip.at_least(G::Nv40) ? kCache1Nv40 : kCache1Nv04;
  const uint32_t word = rd(bar0, base + 8 * index);
  e.data = rd(bar0, base + 8 * index + 4);
  e.subchannel = (word >> 13) & 7;
  e.method = word & 0x1ffc;
  if (objects != nullptr) {
    if (e.method == 0) {
      // SET_OBJECT on a software object: the subchannel's engine becomes software, so its later methods come to the driver too.
      e.handled = objects->bind_object(e.channel, e.subchannel, e.data);
      if (e.handled) {
        const uint32_t engine = rd(bar0, kNvmfCache1Engine);
        wr(bar0, kNvmfCache1Engine, engine & ~(0xfu << (4 * e.subchannel)));
      }
    } else {
      e.handled = objects->method(e.channel, e.subchannel, e.method, e.data);
    }
  }
  // Recovery (14.2 step 4): stop the pusher, acknowledge, step CACHE1 past the method, start again.
  wr(bar0, kNvmfCache1DmaPush, rd(bar0, kNvmfCache1DmaPush) & ~1u);
  wr(bar0, kNvmfPfifoIntr, kNvmfIntrCacheError);
  wr(bar0, kNvmfCache1Push0, 0);
  wr(bar0, kNvmfCache1Get, e.get + 4);
  wr(bar0, kNvmfCache1Push0, 1);
  wr(bar0, kNvmfCache1Hash, 0);
  wr(bar0, kNvmfCache1DmaPush, rd(bar0, kNvmfCache1DmaPush) | 1u);
  wr(bar0, kNvmfCache1Pull0, 1);
  *out = e;
}

void dma_pusher(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, NvMemFifoDmaPusherFault* out) {
  NvMemFifoDmaPusherFault f;
  f.channel = loaded_channel(chip, bar0);
  f.state = rd(bar0, kNvmfCache1DmaState);
  f.error = static_cast<NvMemFifoDmaPusherError>(f.state >> 29);
  f.get = rd(bar0, kNvmfCache1DmaGet);
  f.put = rd(bar0, kNvmfCache1DmaPut);
  if (nv50_family(chip)) {
    wr(bar0, kNv50MethodCount, 0);
    f.ho_get = rd(bar0, kNv50HoGet);
    f.ho_put = rd(bar0, kNv50HoPut);
    f.ib_get = rd(bar0, kNv50IbGet);
    f.ib_put = rd(bar0, kNv50IbPut);
    if (f.get != f.put || f.ho_get != f.ho_put) {
      wr(bar0, kNvmfCache1DmaGet, f.put);
      wr(bar0, kNv50HoGet, f.ho_put);
    } else if (f.ib_get != f.ib_put) {
      wr(bar0, kNv50IbGet, f.ib_put);
      f.skipped_ib = true;
    }
  } else if (f.get != f.put) {
    wr(bar0, kNvmfCache1DmaGet, f.put);
  }
  wr(bar0, kNvmfCache1DmaState, 0);
  wr(bar0, kNvmfCache1DmaPush, 1);
  wr(bar0, kNvmfPfifoIntr, kNvmfIntrDmaPusher);
  *out = f;
}

}  // namespace

const char* nvmf_dma_pusher_error_name(NvMemFifoDmaPusherError error) {
  switch (error) {
    case NvMemFifoDmaPusherError::None: return "NONE";
    case NvMemFifoDmaPusherError::CallSubrActive: return "CALL_SUBR_ACTIVE";
    case NvMemFifoDmaPusherError::InvalidMethod: return "INVALID_MTHD";
    case NvMemFifoDmaPusherError::RetSubrInactive: return "RET_SUBR_INACTIVE";
    case NvMemFifoDmaPusherError::InvalidCommand: return "INVALID_CMD";
    case NvMemFifoDmaPusherError::IbEmpty: return "IB_EMPTY";
    case NvMemFifoDmaPusherError::MemFault: return "MEM_FAULT";
    case NvMemFifoDmaPusherError::Unknown7: break;
  }
  return "UNKNOWN";
}

const char* nvmf_pfifo_intr_name(const NvMemFifoChip& chip, uint32_t bit) {
  if (nv50_family(chip)) {
    switch (bit) {
      case 0: return "CACHE_ERROR";
      case 4: return "BAR_FAULT";
      case 6: return "PEEPHOLE_FAULT";
      case 8: return "PIO_ERROR";
      case 11: return "MTHD_UNK2C";
      case 12: return "DMA_PUSHER";
      case 20: return "SEMAPHORE";
      case 30: return "NOTIFY";
      default: return nullptr;
    }
  }
  switch (bit) {
    case 0: return "CACHE_ERROR";
    case 4: return "RUNOUT";
    case 8: return "RUNOUT_OVERFLOW";
    case 12: return "DMA_PUSHER";
    case 16: return "DMA_PT";
    case 20: return "SEMAPHORE";
    case 24: return "ACQUIRE_TIMEOUT";
    default: return nullptr;
  }
}

bool nvmf_nv04_pfifo_intr(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, INvMemFifoSoftwareObjects* objects, NvMemFifoPfifoReport* report) {
  if (!pre_gpfifo(chip) && !nv50_family(chip)) [[unlikely]] return false;
  NvMemFifoPfifoReport r;
  const uint32_t intr = rd(bar0, kNvmfPfifoIntr);
  if (intr == 0xffffffffu) [[unlikely]] {
    r.device_gone = true;
    *report = r;
    return true;
  }
  const uint32_t enable = rd(bar0, kNvmfPfifoIntrEnable);
  r.status = intr & enable;
  if (r.status == 0) {
    *report = r;
    return true;
  }
  // NV04-NV4x: no caches filling while the handler edits CACHE1 (14.1).
  const bool pre = pre_gpfifo(chip);
  const uint32_t caches = pre ? rd(bar0, kNvmfPfifoCaches) : 0;
  if (pre) wr(bar0, kNvmfPfifoCaches, 0);

  uint32_t pending = r.status;
  if (pending & kNvmfIntrCacheError) {
    cache_error(chip, bar0, objects, &r.cache);
    r.cache_error = true;
    r.handled |= kNvmfIntrCacheError;
    pending &= ~kNvmfIntrCacheError;
  }
  if (pending & kNvmfIntrDmaPusher) {
    dma_pusher(chip, bar0, &r.pusher);
    r.dma_pusher = true;
    r.handled |= kNvmfIntrDmaPusher;
    pending &= ~kNvmfIntrDmaPusher;
  }
  // SEMAPHORE: NV17+ (the semaphore registers) and the NV50 family.
  if ((pending & kNvmfIntrSemaphore) && chip.at_least(G::Nv17)) {
    r.semaphore = true;
    r.semaphore_channel = loaded_channel(chip, bar0);
    wr(bar0, kNvmfCache1Semaphore, rd(bar0, kNvmfCache1Semaphore) | 1u);
    wr(bar0, kNvmfCache1Get, rd(bar0, kNvmfCache1Get) + 4);
    wr(bar0, kNvmfCache1Pull0, 1);
    wr(bar0, kNvmfPfifoIntr, kNvmfIntrSemaphore);
    r.handled |= kNvmfIntrSemaphore;
    pending &= ~kNvmfIntrSemaphore;
  }
  if ((pending & kNvmfIntrNonStall) && chip.generation == G::G84) {
    r.non_stall = true;
    wr(bar0, kNvmfPfifoIntr, kNvmfIntrNonStall);
    r.handled |= kNvmfIntrNonStall;
    pending &= ~kNvmfIntrNonStall;
  }
  if ((pending & kNvmfIntrBarFault) && nv50_family(chip)) {
    // The BAR fault is a VM fault: its details are in the PFB trap (14.3).
    r.bar_fault = true;
    r.vm_trap = nvmf_nv50_vm_trap(chip, bar0, &r.trap);
    wr(bar0, kNvmfPfifoIntr, kNvmfIntrBarFault);
    r.handled |= kNvmfIntrBarFault;
    pending &= ~kNvmfIntrBarFault;
  }
  if (pending != 0) [[unlikely]] {
    // Not understood: acknowledge, and take it out of INTR_EN so that it cannot storm (14.1).
    wr(bar0, kNvmfPfifoIntr, pending);
    wr(bar0, kNvmfPfifoIntrEnable, enable & ~pending);
    r.masked = pending;
  }
  if (pre) wr(bar0, kNvmfPfifoCaches, caches);
  *report = r;
  return true;
}

bool nvmf_gt215_nonstall_intr(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0) {
  if (chip.generation != G::G84 || chip.chipset < 0xa3) return false;
  const uint32_t pending = rd(bar0, kGt215IntrNonStall) & rd(bar0, kGt215IntrNonStallEnable) & kNvmfIntrNonStall;
  if (pending == 0) return false;
  wr(bar0, kGt215IntrNonStall, kNvmfIntrNonStall);
  return true;
}

NvMemFifoWait nvmf_nv04_fifo_pause(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time) {
  if (!pre_gpfifo(chip)) [[unlikely]] return NvMemFifoWait::Unsupported;
  wr(bar0, kNvmfPfifoCaches, 0);
  wr(bar0, kNvmfCache1Pull0, rd(bar0, kNvmfCache1Pull0) & ~kPull0Enable);
  const uint64_t start = time.now_us();
  uint32_t pull0 = rd(bar0, kNvmfCache1Pull0);
  while ((pull0 & kPull0HashBusy) != 0) {
    if (pull0 == 0xffffffffu) [[unlikely]] return NvMemFifoWait::NoDevice;
    if (time.now_us() - start >= kPauseTimeoutUs) [[unlikely]] return NvMemFifoWait::Timeout;
    time.delay_us(kPollUs);
    pull0 = rd(bar0, kNvmfCache1Pull0);
  }
  if ((pull0 & kPull0HashFailed) != 0) wr(bar0, kNvmfPfifoIntr, kNvmfIntrCacheError);
  wr(bar0, kNvmfCache1Hash, 0);
  return NvMemFifoWait::Ok;
}

bool nvmf_nv04_fifo_resume(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0) {
  if (!pre_gpfifo(chip)) [[unlikely]] return false;
  wr(bar0, kNvmfCache1Pull0, rd(bar0, kNvmfCache1Pull0) | kPull0Enable);
  wr(bar0, kNvmfPfifoCaches, 1);
  return true;
}

bool nvmf_nv40_set_engine_context(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, ByteView ramfc, uint32_t channel,
                                  NvMemFifoNv40Context engine, uint64_t address) {
  if (chip.generation != G::Nv40 || !chip.channel_usable(channel)) [[unlikely]] return false;
  if ((address & 0xf) != 0 || (address >> 32) != 0) [[unlikely]] return false;
  const uint32_t value = static_cast<uint32_t>(address >> 4);
  const bool gr = engine == NvMemFifoNv40Context::Graphics;
  const uint32_t at = gr ? kNv40RamfcGr : kNv40RamfcMpeg;
  if (ramfc.size() < chip.ramfc_bytes || at + 4 > ramfc.size()) [[unlikely]] return false;
  const uint32_t caches = rd(bar0, kNvmfPfifoCaches);
  wr(bar0, kNvmfPfifoCaches, 0);
  if (loaded_channel(chip, bar0) == channel) wr(bar0, gr ? kNv40GrContext : kNv40MpegContext, value);
  const bool ok = nvmf_store32(ramfc, at, value);
  wr(bar0, kNvmfPfifoCaches, caches);
  return ok;
}

// ---- GF100 to TU10x ----

namespace {

constexpr uint32_t kBindError = 0x00252c;
constexpr uint32_t kSchedError = 0x00254c;
constexpr uint32_t kChswError = 0x00256c;
constexpr uint32_t kPbdmaPending = 0x0025a0;
constexpr uint32_t kEnginePending = 0x0025a4;
constexpr uint32_t kEngineStatus = 0x0025a8;
constexpr uint32_t kEngineEnable = 0x002628;
constexpr uint32_t kRunlistIntr = 0x002a00;
constexpr uint32_t kGf100RunlistUpdate = 1u << 28;
constexpr uint32_t kIfbTouch = 0x001718;
constexpr uint32_t kPbdmaBase = 0x040000;
constexpr uint32_t kPbdmaMethod0 = 0x0c0;
constexpr uint32_t kPbdmaData0 = 0x0c4;
constexpr uint32_t kPbdmaContextValid = 0x0ac;
constexpr uint32_t kPbdmaIntr0 = 0x108;
constexpr uint32_t kPbdmaIntr0Enable = 0x10c;
constexpr uint32_t kPbdmaChannel = 0x120;
constexpr uint32_t kPbdmaIntr1 = 0x148;
constexpr uint32_t kPbdmaIntr1Enable = 0x14c;
constexpr uint32_t kPbdmaFatal = 0xc67fe000u;
constexpr uint32_t kGa100PbdmaFatal = 0xc6afe000u;   // 5.8: the GA100+ device-fatal mask
constexpr uint32_t kPbdmaCtxNotValid = 1u << 31;
constexpr uint32_t kPbdmaContextValidBits = 0x00030000u;

bool gf100_pfifo(const NvMemFifoChip& chip) {
  return chip.at_least(G::Fermi) && !chip.per_runlist_blocks && !chip.gsp_only && chip.pbdma_stride != 0;
}

void mmu_faults(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, INvMemFifoPfifoEvents& events, NvMemFifoGf100Report* r) {
  const uint32_t units = rd(bar0, kNvmfFaultUnitPending);
  for (uint32_t bits_left = units; bits_left != 0; bits_left &= bits_left - 1) {
    const uint32_t unit = static_cast<uint32_t>(__builtin_ctz(bits_left));
    NvMemFifoMmuFault fault;
    if (nvmf_read_fault_unit(chip, bar0, unit, &fault)) {
      // BAR faults (14.4): BAR1 (fault id 4) and BAR2 / instance memory (5) are re-bound; IFB (3, GK104+) is touched.
      if (unit == 4) events.rebind_bar(1);
      if (unit == 5) events.rebind_bar(2);
      if (unit == 3 && chip.at_least(G::Kepler)) wr(bar0, kIfbTouch, rd(bar0, kIfbTouch));
      events.mmu_fault(fault);
    }
    wr(bar0, kNvmfFaultUnitPending, 1u << unit);
  }
  r->fault_units = units;
}

// One PBDMA's INTR_0 / INTR_1 (14.4): the software method, CTXNOTVALID (GV100+), the error report, the METHOD0 NOP and the acknowledgement.
// `stat0` is INTR_0 as the caller qualified it (GF100-TU10x: & INTR_0_EN). Returns whether a software method was handled and whether a
// bit of `fatal_mask` is set.
struct PbdmaOutcome {
  bool software = false;
  bool fatal = false;
};
PbdmaOutcome pbdma_one(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, INvMemFifoPfifoEvents& events, uint32_t id, uint32_t base,
                       uint32_t channel, uint32_t stat0, uint32_t fatal_mask) {
  PbdmaOutcome o;
  uint32_t show0 = stat0;
  if (stat0 & kNvmfPbdmaSoftwareMethod) {
    const uint32_t addr = rd(bar0, base + kPbdmaMethod0);
    const uint32_t data = rd(bar0, base + kPbdmaData0);
    if (events.software_method(id, channel, (addr >> 16) & 7, addr & 0x3ffc, data)) {
      show0 &= ~kNvmfPbdmaSoftwareMethod;
      o.software = true;
    }
  }
  uint32_t stat1 = 0;
  if (chip.at_least(G::Kepler)) {
    stat1 = rd(bar0, base + kPbdmaIntr1);
    if (!chip.per_runlist_blocks) stat1 &= rd(bar0, base + kPbdmaIntr1Enable);
    if ((stat1 & kPbdmaCtxNotValid) && chip.at_least(G::Volta)) {
      // GV100+: the engine and CE contexts of the channel are marked valid again.
      wr(bar0, base + kPbdmaContextValid, rd(bar0, base + kPbdmaContextValid) | kPbdmaContextValidBits);
    }
  }
  o.fatal = (show0 & fatal_mask) != 0;
  if (show0 != 0 || stat1 != 0) events.pbdma_error(id, channel, show0, stat1, o.fatal);
  if (stat0 != 0) {
    // The stuck method becomes a NOP the PBDMA executes harmlessly when it resumes (5.8), then the status is acknowledged.
    wr(bar0, base + kPbdmaMethod0, kNvmfPbdmaMethod0Nop);
    wr(bar0, base + kPbdmaIntr0, stat0);
  }
  if (stat1 != 0) wr(bar0, base + kPbdmaIntr1, stat1);
  return o;
}

void pbdma_intr(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, INvMemFifoPfifoEvents& events, NvMemFifoGf100Report* r) {
  const uint32_t pending = rd(bar0, kPbdmaPending);
  for (uint32_t bits_left = pending; bits_left != 0; bits_left &= bits_left - 1) {
    const uint32_t p = static_cast<uint32_t>(__builtin_ctz(bits_left));
    const uint32_t base = kPbdmaBase + p * chip.pbdma_stride;
    const uint32_t channel = rd(bar0, base + kPbdmaChannel) & 0xfff;
    const uint32_t stat0 = rd(bar0, base + kPbdmaIntr0) & rd(bar0, base + kPbdmaIntr0Enable);
    const PbdmaOutcome o = pbdma_one(chip, bar0, events, p, base, channel, stat0, kPbdmaFatal);
    r->software_methods += o.software;
    if (o.fatal) r->fatal_pbdmas |= 1u << p;
  }
  r->pbdmas = pending;
}

void engine_intr(driver::IRegisterSpace& bar0, INvMemFifoPfifoEvents& events, NvMemFifoGf100Report* r) {
  const uint32_t engines = rd(bar0, kEnginePending);
  for (uint32_t bits_left = engines; bits_left != 0; bits_left &= bits_left - 1) {
    const uint32_t e = static_cast<uint32_t>(__builtin_ctz(bits_left));
    const uint32_t value = rd(bar0, kEngineStatus + 4 * e);
    const uint32_t enable = rd(bar0, kEngineEnable);
    uint32_t errors = 0;
    for (uint32_t unit = 0; unit < 8; ++unit) {
      const uint32_t nibble = ((value >> (4 * unit)) & 0xf) & enable;
      if (nibble & 1) {
        r->non_stall = true;
        events.non_stall();
      }
      errors |= nibble & ~1u;
    }
    if (errors != 0) [[unlikely]] {
      wr(bar0, kEngineEnable, enable & ~errors);   // unknown sub-unit errors: masked off (14.4)
      r->engine_errors |= errors;
    }
    wr(bar0, kEngineStatus + 4 * e, value);
  }
}

}  // namespace

const char* nvmf_gf100_pfifo_intr_name(const NvMemFifoChip& chip, uint32_t bit) {
  if (chip.at_least(G::Turing)) {
    switch (bit) {
      case 0: return "BIND_ERROR";
      case 1: return "CTXSW_TIMEOUT";
      case 4: return "RUNLIST_IDLE";
      case 5: return "RUNLIST_AND_ENG_IDLE";
      case 6: return "RUNLIST_ACQUIRE";
      case 7: return "RUNLIST_ACQUIRE_AND_ENG_IDLE";
      case 8: return "SCHED_ERROR";
      case 16: return "CHSW_ERROR";
      case 23: return "MEMOP_TIMEOUT";
      case 24: return "LB_ERROR";
      case 28: return "TSG_PREEMPT_COMPLETE";
      case 29: return "PBDMA_INTR";
      case 30: return "RUNLIST_EVENT";
      case 31: return "CHANNEL_INTR";
      default: return nullptr;
    }
  }
  const bool kepler = chip.at_least(G::Kepler);
  switch (bit) {
    case 0: return "BIND_ERROR";
    case 4: return kepler ? "PIO_ERROR" : nullptr;
    case 8: return "SCHED_ERROR";
    case 16: return "CHSW_ERROR";
    case 23: return kepler ? "FB_FLUSH_TIMEOUT" : nullptr;
    case 24: return kepler ? "LB_ERROR" : "FB_FLUSH";
    case 27: return kepler ? "DROPPED_MMU_FAULT" : nullptr;
    case 28: return "MMU_FAULT";
    case 29: return "PBDMA";
    case 30: return "RUNLIST";
    case 31: return kepler ? "NON_STALL" : "ENGINE";
    default: return nullptr;
  }
}

bool nvmf_gf100_pfifo_intr(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, INvMemFifoPfifoEvents& events, NvMemFifoGf100Report* report) {
  if (!gf100_pfifo(chip)) [[unlikely]] return false;
  NvMemFifoGf100Report r;
  const uint32_t intr = rd(bar0, kNvmfPfifoIntr);
  if (intr == 0xffffffffu) [[unlikely]] {
    r.device_gone = true;
    *report = r;
    return true;
  }
  const uint32_t enable = rd(bar0, kNvmfPfifoIntrEnable);
  r.status = intr & enable;
  uint32_t pending = r.status;
  auto done = [&](uint32_t bit) {
    wr(bar0, kNvmfPfifoIntr, bit);
    r.handled |= bit;
    pending &= ~bit;
  };
  const bool fermi = chip.generation == G::Fermi;
  const bool turing = chip.at_least(G::Turing);
  if (pending & kNvmfGf100IntrBindError) {
    r.bind_error = true;
    r.bind_code = rd(bar0, kBindError) & 0xff;
    done(kNvmfGf100IntrBindError);
  }
  if ((pending & kNvmfTu102IntrCtxswTimeout) && turing) {
    r.ctxsw_timeout = true;
    events.ctxsw_timeout();
    // Cleared at its source (0x002a30, by the recovery of 14.6), not by writing INTR.
    r.handled |= kNvmfTu102IntrCtxswTimeout;
    pending &= ~kNvmfTu102IntrCtxswTimeout;
  }
  if (pending & kNvmfGf100IntrSchedError) {
    r.sched_error = true;
    r.sched_code = rd(bar0, kSchedError) & 0xff;
    if (r.sched_code == kNvmfSchedCtxswTimeout && !turing) {
      r.ctxsw_timeout = true;
      events.ctxsw_timeout();
    }
    done(kNvmfGf100IntrSchedError);
  }
  if (pending & kNvmfGf100IntrChswError) {
    r.chsw_error = true;
    r.chsw_status = rd(bar0, kChswError);
    wr(bar0, kChswError, r.chsw_status);
    done(kNvmfGf100IntrChswError);
  }
  if ((pending & kNvmfGk104IntrDroppedMmuFault) && chip.at_least(G::Kepler) && !turing) {
    r.dropped_units = rd(bar0, kNvmfFaultUnitPending);
    done(kNvmfGk104IntrDroppedMmuFault);
  }
  if ((pending & kNvmfGf100IntrMmuFault) && !chip.fault_buffers) {
    mmu_faults(chip, bar0, events, &r);
    done(kNvmfGf100IntrMmuFault);
  }
  if (pending & kNvmfGf100IntrPbdma) {
    pbdma_intr(chip, bar0, events, &r);
    done(kNvmfGf100IntrPbdma);
  }
  if (pending & kNvmfGf100IntrRunlist) {
    r.runlist_events = rd(bar0, kRunlistIntr);
    if (fermi) r.runlist_errors = r.runlist_events & ~kGf100RunlistUpdate;
    wr(bar0, kRunlistIntr, r.runlist_events);
    done(kNvmfGf100IntrRunlist);
  }
  if (pending & kNvmfGf100IntrEngine) {
    if (fermi) {
      engine_intr(bar0, events, &r);
    } else {
      r.non_stall = true;
      events.non_stall();
    }
    done(kNvmfGf100IntrEngine);
  }
  if (pending != 0) [[unlikely]] {
    wr(bar0, kNvmfPfifoIntr, pending);
    wr(bar0, kNvmfPfifoIntrEnable, enable & ~pending);
    r.masked = pending;
  }
  *report = r;
  return true;
}

// ---- GA100 and later, non-GSP: the per-runlist interrupt ----

namespace {

constexpr uint32_t kRlIntr0 = 0x100;
constexpr uint32_t kRlIntrEnClearTree = 0x140;   // + 8t
constexpr uint32_t kRlBadTsg = 0x174;
constexpr uint32_t kRlRetrigger = 0x180;         // + 4t
constexpr uint32_t kRlTrees = 2;

}  // namespace

const char* nvmf_ga100_runlist_intr_name(uint32_t bit) {
  switch (bit) {
    case 0: return "CTXSW_TIMEOUT_ENG0";
    case 1: return "CTXSW_TIMEOUT_ENG1";
    case 2: return "CTXSW_TIMEOUT_ENG2";
    case 4: return "RUNLIST_IDLE";
    case 5: return "RUNLIST_AND_ENG_IDLE";
    case 6: return "RUNLIST_ACQUIRE";
    case 7: return "RUNLIST_ACQUIRE_AND_ENG_IDLE";
    case 8: return "TSG_PREEMPT_COMPLETE";
    case 9: return "RUNLIST_PREEMPT_COMPLETE";
    case 12: return "BAD_TSG";
    case 16: return "PBDMA0_INTR_TREE_0";
    case 17: return "PBDMA1_INTR_TREE_0";
    case 18: return "PBDMA0_INTR_TREE_1";
    case 19: return "PBDMA1_INTR_TREE_1";
    default: return nullptr;
  }
}

const char* nvmf_ga100_bad_tsg_name(uint32_t code) {
  static constexpr const char* kNames[7] = {nullptr,
                                            "ZERO_LENGTH_TSG",
                                            "MAX_LENGTH_EXCEEDED",
                                            "RUNLIST_OVERFLOW",
                                            "EXPECTED_A_CHID_ENTRY",
                                            "EXPECTED_A_TSG_HEADER",
                                            "INVALID_RUNQUEUE"};
  return code < 7 ? kNames[code] : nullptr;
}

bool nvmf_ga100_runlist_intr(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, const NvMemFifoRunlistBlock& block, uint32_t tree,
                             INvMemFifoPfifoEvents& events, NvMemFifoGa100Report* report) {
  if (!chip.per_runlist_blocks || chip.gsp_only || block.base == 0 || (block.base & 0x3ff) != 0 || tree >= kRlTrees) [[unlikely]] return false;
  NvMemFifoGa100Report r;
  const uint32_t intr = rd(bar0, block.base + kRlIntr0);
  if (intr == 0xffffffffu) [[unlikely]] {
    r.device_gone = true;
    *report = r;
    return true;
  }
  r.status = intr;
  uint32_t pending = intr;
  if (pending & kNvmfGa100RlIntrCtxswTimeout) {
    // The records are read and their bits acknowledged by nvmf_ga100_ctxsw_timeouts (+0x224 + 0x40e, 14.6).
    const Optional<uint32_t> n = nvmf_ga100_ctxsw_timeouts(chip, bar0, block.base, ArrayView<NvMemFifoCtxswTimeout>(r.ctxsw));
    if (n.has_value()) r.ctxsw_count = n.value();
    events.ctxsw_timeout();
    r.handled |= pending & kNvmfGa100RlIntrCtxswTimeout;
    pending &= ~kNvmfGa100RlIntrCtxswTimeout;
  }
  uint32_t ack = 0;
  if (pending & kNvmfGa100RlIntrTsgPreemptComplete) {
    r.tsg_preempt_complete = true;
    ack |= kNvmfGa100RlIntrTsgPreemptComplete;
  }
  if (pending & kNvmfGa100RlIntrRunlistPreemptComplete) {
    r.runlist_preempt_complete = true;
    ack |= kNvmfGa100RlIntrRunlistPreemptComplete;
  }
  if (pending & kNvmfGa100RlIntrBadTsg) {
    r.bad_tsg = true;
    r.bad_tsg_code = rd(bar0, block.base + kRlBadTsg) & 0xf;
    ack |= kNvmfGa100RlIntrBadTsg;
  }
  const uint32_t pbdma_bits = pending & (kNvmfGa100RlIntrPbdmaTree0 | kNvmfGa100RlIntrPbdmaTree1);
  for (uint32_t i = 0; i < 2; ++i) {
    const uint32_t bits = pbdma_bits & ((1u << (16 + i)) | (1u << (18 + i)));
    if (bits == 0) continue;
    ack |= bits;
    if (!block.pbdma[i].valid) [[unlikely]] continue;   // a PBDMA bit for a PBDMA the block does not have: acknowledged only
    const uint32_t base = block.pbdma[i].base;
    const uint32_t channel = rd(bar0, base + kPbdmaChannel) & 0xfff;
    // GA100+ PBDMAs use enable set/clear registers (+0x170/+0x190) whose read value 5.8 does not give; 7.9 step 5 enables every bit.
    const uint32_t stat0 = rd(bar0, base + kPbdmaIntr0);
    const PbdmaOutcome o = pbdma_one(chip, bar0, events, block.pbdma[i].id, base, channel, stat0, kGa100PbdmaFatal);
    r.pbdmas |= 1u << i;
    r.software_methods += o.software;
    if (o.fatal) r.fatal_pbdmas |= 1u << i;
  }
  pending &= ~ack;
  if (ack != 0) {
    wr(bar0, block.base + kRlIntr0, ack);
    r.handled |= ack;
  }
  if (pending != 0) [[unlikely]] {
    wr(bar0, block.base + kRlIntr0, pending);
    wr(bar0, block.base + kRlIntrEnClearTree + 8 * tree, pending);
    r.masked = pending;
  }
  wr(bar0, block.base + kRlRetrigger + 4 * tree, 1);
  *report = r;
  return true;
}

}  // namespace hardware::nv_memfifo
