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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Gr.hpp"
#include <initializer_list>

namespace hardware::nv_nv50 {
namespace {

constexpr uint64_t kTimeoutUs = 2'000'000, kIntervalUs = 10;   // every wait of the document: 2 s (section 6)

// Visits the enabled TP slots of the chip.
template <typename F>
void for_each_tp(const Nv50Chip& chip, uint16_t tp_mask, F&& f) {
  uint32_t mask = tp_mask & ((1u << chip.tp_slots) - 1);
  while (mask) {
    const uint32_t tp = static_cast<uint32_t>(__builtin_ctz(mask));
    mask &= mask - 1;
    f(tp);
  }
}

uint32_t tp_reg(const Nv50Chip& chip, uint32_t base, uint32_t tp) { return base + (tp << chip.tp_shift); }

void read_details(driver::IRegisterSpace& bar0, uint32_t first, uint32_t count, uint32_t* out) {
  for (uint32_t i = 0; i < count; ++i) out[i] = bar0.read32(first + 4 * i);
}

void unit_trap(driver::IRegisterSpace& bar0, uint32_t status_reg, const uint32_t (&detail_regs)[4], Nv50GrUnitTrap* out) {
  out->status = bar0.read32(status_reg);
  for (uint32_t i = 0; i < 4; ++i) out->detail[i] = bar0.read32(detail_regs[i]);
}

void reset_unit(driver::IRegisterSpace& bar0, uint32_t bit) {
  bar0.write32(kGrDisable, bit);
  bar0.write32(kGrDisable, 0);
}

void dispatch_trap(driver::IRegisterSpace& bar0, Nv50GrInterrupt* r) {
  bar0.write32(kGrFifoControl, 0);
  r->dispatch_status = bar0.read32(kGrDispatchTrap) & 0x7fffffff;
  if (r->dispatch_status & 1) {
    r->dispatch_method_fault = true;
    r->dispatch_method = bar0.read32(0x400808);
    r->dispatch_data[0] = bar0.read32(0x40080c);
    r->dispatch_data[1] = bar0.read32(0x400810);
    r->dispatch_848 = bar0.read32(0x400848);
    bar0.write32(0x400808, 0);
    (void)bar0.update32(kGrDispatchCond, ~uint32_t{3}, 0);   // 0x4008e8 &= 3: drops the COND block bit 6
    bar0.write32(0x400848, 0);
  }
  if (r->dispatch_status & 2) {
    r->dispatch_query_fault = true;
    r->query_address = bar0.read32(0x40084c);
    r->query_data = bar0.read32(0x40085c);
    bar0.write32(0x40084c, 0);
  }
  bar0.write32(kGrDispatchTrap, kGrTrapReset);
}

void mp_errors(const Nv50Chip& chip, driver::IRegisterSpace& bar0, uint32_t tp, uint8_t mp_mask, Nv50GrInterrupt* r) {
  uint32_t mask = mp_mask & 0xf;
  while (mask) {
    const uint32_t mp = static_cast<uint32_t>(__builtin_ctz(mask));
    mask &= mask - 1;
    const uint32_t block = chip.mp_block + (tp << chip.tp_shift) + (mp << 7);
    const uint32_t status = bar0.read32(block + 0x14);
    if (status == 0) continue;
    if (r->mp_error_count < sizeof(r->mp_errors) / sizeof(r->mp_errors[0])) {
      Nv50GrMpError& e = r->mp_errors[r->mp_error_count++];
      e.tp = static_cast<uint8_t>(tp);
      e.mp = static_cast<uint8_t>(mp);
      e.status = status;
      const uint32_t pc = bar0.read32(block + 0x24);
      e.pc = pc & 0x00ffffff;
      e.warp = static_cast<uint8_t>(pc >> 24);
      e.instruction[0] = bar0.read32(block + 0x70);
      e.instruction[1] = bar0.read32(block + 0x74);
    }
    bar0.write32(block + 0x10, bar0.read32(block + 0x10));
    bar0.write32(block + 0x14, 0);
  }
}

void tp_traps(const Nv50Chip& chip, driver::IRegisterSpace& bar0, uint32_t bit, uint16_t tp_mask, uint8_t mp_mask, Nv50GrInterrupt* r) {
  for_each_tp(chip, tp_mask, [&](uint32_t tp) {
    if (bit == kGrTrapTexture) {
      const uint32_t reg = tp_reg(chip, chip.tex_trap, tp);
      Nv50GrTpTrap& t = r->texture[tp];
      t.status = bar0.read32(reg);
      if (t.status == 0) return;
      read_details(bar0, reg + 4, 4, t.detail);
      bar0.write32(reg, kGrTrapReset);
    } else if (bit == kGrTrapMp) {
      const uint32_t reg = tp_reg(chip, chip.mp_trap, tp);
      Nv50GrTpTrap& t = r->mp[tp];
      t.status = bar0.read32(reg);
      if (t.status == 0) return;
      if (t.status & ((1u << 16) | (1u << 17) | (1u << 26))) mp_errors(chip, bar0, tp, mp_mask, r);
      bar0.write32(reg, kGrTrapReset);
    } else {
      const uint32_t reg = tp_reg(chip, chip.prop_trap, tp);
      Nv50GrTpTrap& t = r->prop[tp];
      t.status = bar0.read32(reg);
      if (t.status == 0) return;
      read_details(bar0, reg + 4, 7, t.detail);   // +0x04 .. +0x1c
      Nv50GrPropFault& f = r->prop_fault[tp];
      f.address = (uint64_t{t.detail[2]} << 32) | t.detail[1];   // +0x0c high, +0x08 low
      if (t.status & (1u << 7)) {                                   // CUDA_FAULT: +0x10 tells the access
        const uint32_t access = t.detail[3];
        if (access & 0x80000000u) f.cuda = Nv50GrCudaAccess::GlobalRead, f.low_bits = static_cast<uint8_t>((access >> 24) & 0x1f);
        else if (access & 0xc) f.cuda = Nv50GrCudaAccess::GlobalWrite, f.low_bits = static_cast<uint8_t>((access >> 7) & 0x1f);
      }
      bar0.write32(reg, kGrTrapReset);
    }
  });
}

}  // namespace

const char* nv50_gr_status_name(Nv50GrStatus status) {
  switch (status) {
    case Nv50GrStatus::Ok: return "ok";
    case Nv50GrStatus::BadCtxprog: return "context program invalid";
    case Nv50GrStatus::Timeout: return "PGRAPH TLB flush timed out";
    case Nv50GrStatus::Unsupported: return "not an NV50-family chip";
  }
  return "?";
}

bool nv50_ctxprog_valid(ArrayView<const uint32_t> words) {
  if (words.size() > kGrCtxprogMaxWords) [[unlikely]] return false;
  for (const uint32_t w : words)
    if ((w >> 24) == 0xff) [[unlikely]] return false;
  return true;
}

Nv50GrStatus nv50_gr_init(const Nv50Chip& chip, driver::IRegisterSpace& bar0, uint16_t tp_mask, ArrayView<const uint32_t> ctxprog) {
  if (!nv50_ctxprog_valid(ctxprog)) [[unlikely]] return Nv50GrStatus::BadCtxprog;
  bar0.write32(kGrDebug3, 4);
  for (const uint32_t reg : {kGrDispatchTrap, kGrM2mfTrap, kGrVfetchTrap, kGrStrmoutTrap, kGrCcacheTrap, kGrClipidTrap})
    bar0.write32(reg, kGrTrapReset);
  for_each_tp(chip, tp_mask, [&](uint32_t tp) {
    bar0.write32(tp_reg(chip, chip.tex_trap, tp), kGrTrapReset);
    bar0.write32(tp_reg(chip, chip.prop_trap, tp), kGrTrapReset);
    bar0.write32(tp_reg(chip, chip.mp_trap, tp), kGrTrapReset);
  });
  for (const uint32_t reg : {kGrTrap, kGrTrapEn, kGrIntr, kGrIntrEn}) bar0.write32(reg, 0xffffffff);
  bar0.write32(kGrFifoControl, kGrFifoAccept);
  bar0.write32(kGrCtxprogAddr, 0);
  for (const uint32_t w : ctxprog) bar0.write32(kGrCtxprogData, w);
  for (const uint32_t reg : {kGrCtxFlags0, kGrCtxFlags1, kGrCtxFlags2, kGrCtxFlags3, kGrCtxCur, kGrCtxNext}) bar0.write32(reg, 0);
  switch (chip.zcull) {
    case Nv50Zcull::Ca8_0800: bar0.write32(kGrZcullCtrlA8, 0x800); break;
    case Nv50Zcull::Ca8_0802: bar0.write32(kGrZcullCtrlA8, 0x802); break;
    case Nv50Zcull::Cc0ThenCa8_2:
      bar0.write32(kGrZcullCtrlC0, 0);
      bar0.write32(kGrZcullCtrlA8, 2);
      break;
  }
  for (uint32_t i = 0; i < 8; ++i)
    for (uint32_t word = 0; word < 4; ++word) bar0.write32(kGrZcullRegion + i * 0x10 + word * 4, 0);
  return Nv50GrStatus::Ok;
}

bool nv50_gr_units_idle(uint32_t units0, uint32_t units1, uint32_t units2) {
  bool busy = false;
  for (const uint32_t v : {units0, units1, units2})
    for (uint32_t field = 0; field < 10; ++field) busy |= ((v >> (3 * field)) & 7) == 1;
  return !busy;
}

Nv50GrStatus nv50_gr_tlb_flush(const Nv50Chip& chip, const nv_memfifo::NvMemFifoChip& memfifo, driver::IRegisterSpace& bar0,
                               driver::ITimeSource& time) {
  using W = nv_memfifo::NvMemFifoWait;
  if (!chip.gr_tlb_idle_wait) {
    const W w = nv_memfifo::nvmf_nv50_tlb_flush(memfifo, bar0, time, nv_memfifo::kNvmfNv50TlbGr);
    if (w == W::Unsupported) [[unlikely]] return Nv50GrStatus::Unsupported;
    return w == W::Ok ? Nv50GrStatus::Ok : Nv50GrStatus::Timeout;
  }
  bar0.clear_bits32(kGrFifoControl, 1);
  const bool idle = driver::IRegisterSpace::poll(time, kTimeoutUs, kIntervalUs, [&] {
    return nv50_gr_units_idle(bar0.read32(kGrStatusUnits0), bar0.read32(kGrStatusUnits1), bar0.read32(kGrStatusUnits2));
  });
  if (!idle) [[unlikely]] {
    bar0.set_bits32(kGrFifoControl, 1);   // never flush a busy PGRAPH (9.3: it can lock the chip up on G86)
    return Nv50GrStatus::Timeout;
  }
  const W w = nv_memfifo::nvmf_nv50_tlb_flush(memfifo, bar0, time, nv_memfifo::kNvmfNv50TlbGr);
  bar0.set_bits32(kGrFifoControl, 1);
  if (w == W::Unsupported) [[unlikely]] return Nv50GrStatus::Unsupported;
  return w == W::Ok ? Nv50GrStatus::Ok : Nv50GrStatus::Timeout;
}

bool nv50_gr_intr(const Nv50Chip& chip, driver::IRegisterSpace& bar0, uint16_t tp_mask, uint8_t mp_mask, Nv50GrInterrupt* out) {
  Nv50GrInterrupt local;
  Nv50GrInterrupt& r = out ? *out : local;
  r = Nv50GrInterrupt{};
  r.status = bar0.read32(kGrIntr);
  if (r.status == 0) return false;
  r.channel_instance = bar0.read32(kGrCtxCur) & 0x0fffffff;
  const uint32_t addr = bar0.read32(kGrTrappedAddr);
  r.subchannel = static_cast<uint8_t>((addr >> 16) & 7);
  r.method = static_cast<uint16_t>(addr & 0x1ffc);
  r.data = bar0.read32(kGrTrappedData);
  r.object_class = bar0.read32(kGrTrappedClass);

  if (r.status & kGrIntrDataError) {
    r.data_error = true;
    r.data_error_code = bar0.read32(kGrDataError);
  }
  if (r.status & kGrIntrTrap) {
    r.trap = bar0.read32(kGrTrap);
    uint32_t left = r.trap;
    while (left) {
      const uint32_t bit = left & (0u - left);
      left &= left - 1;
      switch (bit) {
        case kGrTrapDispatch: dispatch_trap(bar0, &r); break;
        case kGrTrapM2mf:
          unit_trap(bar0, kGrM2mfTrap, {0x406804, 0x406808, 0x40680c, 0x406810}, &r.m2mf);
          reset_unit(bar0, 0x2);
          bar0.write32(kGrM2mfTrap, kGrTrapReset);
          break;
        case kGrTrapVfetch:
          unit_trap(bar0, kGrVfetchTrap, {0x400c00, 0x400c08, 0x400c0c, 0x400c10}, &r.vfetch);
          bar0.write32(kGrVfetchTrap, kGrTrapReset);
          break;
        case kGrTrapStrmout:
          unit_trap(bar0, kGrStrmoutTrap, {0x401804, 0x401808, 0x40180c, 0x401810}, &r.strmout);
          reset_unit(bar0, 0x80);
          bar0.write32(kGrStrmoutTrap, kGrTrapReset);
          break;
        case kGrTrapCcache:
          unit_trap(bar0, kGrCcacheTrap, {0x405000, 0x405004, 0x405008, 0x40500c}, &r.ccache);
          bar0.write32(kGrCcacheTrap, kGrTrapReset);
          break;
        case kGrTrapClipid:
          r.clipid_status = bar0.read32(kGrClipidTrap);
          bar0.write32(kGrClipidTrap, kGrTrapReset);
          break;
        case kGrTrapTexture:
        case kGrTrapMp:
        case kGrTrapProp: tp_traps(chip, bar0, bit, tp_mask, mp_mask, &r); break;
        default: r.unknown_traps |= bit; break;
      }
      bar0.write32(kGrTrap, bit);
    }
  }
  r.reported = r.status & ~(kGrIntrDataError | kGrIntrTrap);
  bar0.write32(kGrIntr, r.status);
  bar0.write32(kGrFifoControl, kGrFifoAccept);
  if (bar0.read32(kGrCtxFlags0) & 0x80000000u) bar0.clear_bits32(kGrCtxFlags0, 0x80000000u);
  return true;
}

const char* nv50_gr_data_error_name(uint32_t code) {
  for (const Nv50DataErrorName& e : kNv50DataErrors)
    if (e.code == code) return e.name;
  return "?";
}

const char* nv50_gr_trap_name(uint32_t bit) {
  static constexpr const char* kNames[] = {"DISPATCH", "M2MF", "VFETCH", "STRMOUT", "CCACHE", "CLIPID", "TEXTURE", "MP", "PROP"};
  if (bit == 0 || (bit & (bit - 1)) != 0) return "?";
  const uint32_t index = static_cast<uint32_t>(__builtin_ctz(bit));
  return index < sizeof(kNames) / sizeof(kNames[0]) ? kNames[index] : "?";
}

}  // namespace hardware::nv_nv50
