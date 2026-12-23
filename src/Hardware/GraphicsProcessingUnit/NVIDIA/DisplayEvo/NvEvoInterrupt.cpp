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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoInterrupt.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoRegisters.hpp"

namespace hardware::nv_evo {
namespace {

constexpr bool all_ones(uint32_t v) { return v == 0xffffffffu; }

NvEvoStatus service_nv04(driver::IRegisterSpace& bar0, const NvEvoChip& chip, const NvEvoInterruptContext& context, NvEvoInterruptReport& out) {
  for (uint32_t h = 0; h < 2; ++h) {
    if (!(context.head_mask & (1u << h))) continue;
    const uint32_t status = bar0.read32(nv04::intr(h));
    if (all_ones(status)) [[unlikely]] return NvEvoStatus::DeviceLost;
    if (status & 1u) {
      out.vblank_heads |= 1u << h;
      out.any = true;
      bar0.write32(nv04::intr(h), 1);
    }
  }
  if (chip.chipset >= 0x10 && chip.chipset <= 0x40) {
    const uint32_t pvideo = bar0.read32(nv04::kPvideoIntr);
    if (pvideo && !all_ones(pvideo)) {
      bar0.write32(nv04::kPvideoIntr, pvideo);
      out.pvideo = true;
      out.any = true;
    }
  }
  return NvEvoStatus::Ok;
}

NvEvoStatus service_evo1(driver::IRegisterSpace& bar0, NvEvoInterruptReport& out) {
  const uint32_t intr0 = bar0.read32(evo1::kIntr0);
  const uint32_t intr1 = bar0.read32(evo1::kIntr1);
  if (all_ones(intr0) || all_ones(intr1)) [[unlikely]] return NvEvoStatus::DeviceLost;
  out.any = (intr0 & 0x001f001fu) || (intr1 & 0x17cu);

  // 1. Channel errors, chid 0 to 4.
  for (uint32_t chid = 0; chid < 5; ++chid) {
    const uint32_t bit = 0x10000u << chid;
    if (!(intr0 & bit)) continue;
    NvEvoException e = nv_evo_decode_exception(NvEvoFamily::Evo1, chid, bar0.read32(evo1::error_addr(chid)));
    e.data = bar0.read32(evo1::error_data(chid));
    out.add_exception(e);
    bar0.write32(evo1::kIntr0, bit);
    bar0.write32(evo1::error_addr(chid), bits::kExcAcknowledge);
  }
  // 2. Awaken.
  const uint32_t awaken = intr0 & 0x1fu;
  if (awaken) {
    out.awaken[0] |= awaken;
    bar0.write32(evo1::kIntr0, awaken);
  }
  // 3. Vblank, 4. supervisor, and the VBIOS release request: written back to acknowledge.
  out.vblank_heads |= (intr1 >> 2) & 0x3u;
  out.supervisor = static_cast<uint8_t>((intr1 >> 4) & 0x7u);
  out.vbios_release = (intr1 & bits::kVbiosRelease) != 0;
  const uint32_t ack = intr1 & 0x17cu;
  if (ack) bar0.write32(evo1::kIntr1, ack);
  return NvEvoStatus::Ok;
}

NvEvoStatus service_evo2(driver::IRegisterSpace& bar0, const NvEvoChip& chip, const NvEvoInterruptContext& context, NvEvoInterruptReport& out) {
  const uint32_t intr = bar0.read32(evo2::kIntr);
  if (all_ones(intr)) [[unlikely]] return NvEvoStatus::DeviceLost;
  out.any = (intr & 0x0f100003u) != 0;
  const bool gp102 = chip.gp102_push_registers;

  if (intr & 0x1u) {   // 1. awaken
    const uint32_t awaken = bar0.read32(evo2::kIntrAwaken);
    out.awaken[0] |= awaken & 0x1ffffu;
    if (awaken) bar0.write32(evo2::kIntrAwaken, awaken);
  }
  if (intr & 0x2u) {   // 2. exceptions, lowest channel first
    uint32_t pending = bar0.read32(evo2::kIntrExc) & 0x1ffffu;
    while (pending) {
      const uint32_t chid = static_cast<uint32_t>(__builtin_ctz(pending));
      pending &= pending - 1;
      NvEvoException e = nv_evo_decode_exception(NvEvoFamily::Evo2, chid, bar0.read32(evo2::exc_stat(chid, gp102)));
      e.data = bar0.read32(evo2::exc_data(chid, gp102));
      e.code = bar0.read32(evo2::exc_code(chid, gp102));
      out.add_exception(e);
      bar0.write32(evo2::kIntrExc, 1u << chid);
      bar0.write32(evo2::exc_stat(chid, gp102), bits::kExcAcknowledge);
    }
  }
  if (intr & 0x100000u) {   // 3. supervisor: every bit read is written back
    const uint32_t super = bar0.read32(evo2::kIntrSuper);
    out.supervisor = static_cast<uint8_t>(super & 0x7u);
    out.vbios_release = (super & bits::kVbiosRelease) != 0;
    if (super) bar0.write32(evo2::kIntrSuper, super);
  }
  for (uint32_t h = 0; h < evo2::kMaxHeads; ++h) {   // 4. heads
    if (!(intr & (0x01000000u << h)) || !(context.head_mask & (1u << h))) continue;
    const uint32_t status = bar0.read32(evo2::head_intr(h));
    if (status & 1u) out.vblank_heads |= 1u << h;
    bar0.write32(evo2::head_intr(h), status);
    (void)bar0.read32(evo2::head_intr_en(h));   // (the read 14.3 step 4 does after the acknowledge)
  }
  return NvEvoStatus::Ok;
}

void nvd_exception(driver::IRegisterSpace& bar0, uint32_t chid, NvEvoInterruptReport& out) {
  NvEvoException e = nv_evo_decode_exception(NvEvoFamily::NvDisplay, chid, bar0.read32(nvd::exc_stat(chid)));
  if (chid <= 32) {
    e.data = bar0.read32(nvd::exc_data(chid));
    e.code = bar0.read32(nvd::exc_code(chid));
  }
  out.add_exception(e);
  bar0.write32(nvd::exc_stat(chid), bits::kExcAcknowledge);
}

NvEvoStatus service_nvd(driver::IRegisterSpace& bar0, const NvEvoInterruptContext& context, NvEvoInterruptReport& out) {
  const uint32_t intr = bar0.read32(nvd::kIntr);
  if (all_ones(intr)) [[unlikely]] return NvEvoStatus::DeviceLost;
  out.any = (intr & 0x1effu) != 0;

  for (uint32_t h = 0; h < nvd::kMaxHeads; ++h) {   // head timing
    if (!(intr & (1u << h)) || !(context.head_mask & (1u << h))) continue;
    const uint32_t status = bar0.read32(nvd::head_timing(h));
    if (status & 0x4u) out.vblank_heads |= 1u << h;
    if (status & 0x7u) bar0.write32(nvd::head_timing(h), status & 0x7u);
  }
  if (intr & (1u << 9)) {   // window exceptions: chid 1 + n
    uint32_t pending = bar0.read32(nvd::kExcWindow);
    if (pending) bar0.write32(nvd::kExcWindow, pending);
    for (; pending; pending &= pending - 1) nvd_exception(bar0, 1u + static_cast<uint32_t>(__builtin_ctz(pending)), out);
  }
  if (intr & (1u << 10)) {   // window-immediate exceptions: chid 33 + n
    uint32_t pending = bar0.read32(nvd::kExcWindowImm);
    if (pending) bar0.write32(nvd::kExcWindowImm, pending);
    for (; pending; pending &= pending - 1) nvd_exception(bar0, 33u + static_cast<uint32_t>(__builtin_ctz(pending)), out);
  }
  if (intr & (1u << 11)) {   // other: core (chid 0) and cursors (chid 73 + h)
    const uint32_t pending = bar0.read32(nvd::kExcOther) & 0x00ff0001u;
    if (pending) bar0.write32(nvd::kExcOther, pending);
    if (pending & 1u) nvd_exception(bar0, 0, out);
    for (uint32_t cursors = pending >> 16; cursors; cursors &= cursors - 1) nvd_exception(bar0, 73u + static_cast<uint32_t>(__builtin_ctz(cursors)), out);
  }
  if (intr & (1u << 12)) {   // CTRL_DISP
    const uint32_t ctrl = bar0.read32(nvd::kCtrlDisp);
    const uint32_t stage = ctrl & 0x7u;
    if (stage) {
      out.supervisor = static_cast<uint8_t>(stage);
      bar0.write32(nvd::kSuperStat, stage);
    }
    out.vbios_release = (ctrl & 0x8u) != 0;   // (no acknowledge is known for it, 14.4)
    if (ctrl & 0x80u) {
      out.error_disp = bar0.read32(nvd::kCtrlError);
      if (out.error_disp) bar0.write32(nvd::kCtrlError, out.error_disp);
    }
    if (ctrl & 0x100u) {
      const uint32_t windows = bar0.read32(nvd::kAwakenWindow);
      const uint32_t other = bar0.read32(nvd::kAwakenOther);
      if (windows) bar0.write32(nvd::kAwakenWindow, windows);
      if (other) bar0.write32(nvd::kAwakenOther, other);
      if (other & 1u) out.add_awaken(0);
      for (uint32_t w = windows; w; w &= w - 1) out.add_awaken(1u + static_cast<uint32_t>(__builtin_ctz(w)));
    }
  }
  return NvEvoStatus::Ok;
}

NvEvoStatus service_gsp(driver::IRegisterSpace& bar0, const NvEvoChip& chip, const NvEvoInterruptContext& context, NvEvoInterruptReport& out) {
  for (uint32_t h = 0; h < nvd::kMaxHeads; ++h) {
    if (!(context.head_mask & (1u << h))) continue;
    const uint32_t status = bar0.read32(nvd::gsp_head_timing(h));
    if (all_ones(status)) [[unlikely]] return NvEvoStatus::DeviceLost;
    if (status & 0x2u) {
      out.vblank_heads |= 1u << h;
      out.any = true;
      bar0.write32(nvd::head_timing(h), 0x2u);
    }
  }
  if (chip.display == NvEvoDisplayImpl::Gb202) bar0.write32(nvd::kGb202Rearm, 1);
  return NvEvoStatus::Ok;
}

}  // namespace

const char* nv_evo_error_type_name(NvEvoErrorType type) {
  switch (type) {
    case NvEvoErrorType::None: return "none";
    case NvEvoErrorType::PushBuffer: return "push buffer error";
    case NvEvoErrorType::Trap: return "trap";
    case NvEvoErrorType::ReservedMethod: return "reserved method";
    case NvEvoErrorType::InvalidArgument: return "invalid argument";
    case NvEvoErrorType::InvalidState: return "invalid state";
    case NvEvoErrorType::Reserved6: return "type 6";
    case NvEvoErrorType::UnresolvableHandle: return "unresolvable handle";
  }
  return "unknown";
}

NvEvoException nv_evo_decode_exception(NvEvoFamily family, uint32_t chid, uint32_t status) {
  NvEvoException e;
  e.chid = chid;
  e.type = static_cast<NvEvoErrorType>((status >> 12) & 0x7u);
  if (family == NvEvoFamily::NvDisplay) {
    e.method = (status & 0xfffu) * 4;   // bits 11:0 are the method >> 2
  } else {
    e.method = status & 0xffcu;         // bits 11:2 are the byte offset's bits 11:2
  }
  if (family == NvEvoFamily::Evo1) e.code = (status >> 16) & 0xffu;
  return e;
}

NvEvoStatus nv_evo_service_interrupt(driver::IRegisterSpace& bar0, const NvEvoChip& chip, const NvEvoInterruptContext& context,
                                     NvEvoInterruptReport& out) {
  out = NvEvoInterruptReport{};
  switch (chip.family) {
    case NvEvoFamily::Nv04: return service_nv04(bar0, chip, context, out);
    case NvEvoFamily::Evo1: return service_evo1(bar0, out);
    case NvEvoFamily::Evo2: return service_evo2(bar0, chip, context, out);
    case NvEvoFamily::NvDisplay:
      if (context.gsp_rm) {
        if (chip.display < NvEvoDisplayImpl::Tu102) [[unlikely]] return NvEvoStatus::BadArgument;
        return service_gsp(bar0, chip, context, out);
      }
      if (chip.gsp == NvEvoGsp::Required) [[unlikely]] return NvEvoStatus::Unsupported;
      return service_nvd(bar0, context, out);
    case NvEvoFamily::None: break;
  }
  return NvEvoStatus::Unsupported;
}

NvEvoStatus nv_evo_set_vblank(driver::IRegisterSpace& bar0, const NvEvoChip& chip, const NvEvoInterruptContext& context, uint32_t head, bool enable) {
  switch (chip.family) {
    case NvEvoFamily::Nv04:
      if (head >= 2) [[unlikely]] return NvEvoStatus::BadArgument;
      if (enable) bar0.write32(nv04::intr(head), 1);   // a stale vblank would fire at once
      bar0.write32(nv04::intr_en(head), enable ? 1u : 0u);
      return NvEvoStatus::Ok;
    case NvEvoFamily::Evo1:
      if (head >= evo1::kMaxHeads) [[unlikely]] return NvEvoStatus::BadArgument;
      bar0.update32(evo1::kIntrEn1, 4u << head, enable ? 4u << head : 0u);
      return NvEvoStatus::Ok;
    case NvEvoFamily::Evo2:
      if (head >= evo2::kMaxHeads) [[unlikely]] return NvEvoStatus::BadArgument;
      bar0.update32(evo2::head_intr_en(head), 1u, enable ? 1u : 0u);
      return NvEvoStatus::Ok;
    case NvEvoFamily::NvDisplay: {
      if (head >= nvd::kMaxHeads) [[unlikely]] return NvEvoStatus::BadArgument;
      if (!context.gsp_rm) {
        if (chip.gsp == NvEvoGsp::Required) [[unlikely]] return NvEvoStatus::Unsupported;
        bar0.update32(nvd::head_timing_en(head), 4u, enable ? 4u : 0u);
        return NvEvoStatus::Ok;
      }
      if (chip.display < NvEvoDisplayImpl::Tu102) [[unlikely]] return NvEvoStatus::BadArgument;
      const uint32_t enable_reg = chip.display == NvEvoDisplayImpl::Gb202 ? nvd::gb202_head_timing_en(head) : nvd::head_timing_en(head);
      if (enable) bar0.write32(nvd::head_timing(head), 2u);
      bar0.update32(enable_reg, 2u, enable ? 2u : 0u);
      return NvEvoStatus::Ok;
    }
    case NvEvoFamily::None: break;
  }
  return NvEvoStatus::Unsupported;
}

}  // namespace hardware::nv_evo
