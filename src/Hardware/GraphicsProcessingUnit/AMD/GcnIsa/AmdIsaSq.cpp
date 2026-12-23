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

#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaSq.hpp"

namespace hardware::amd_isa {

namespace {

constexpr uint32_t bits(uint32_t value, uint32_t lo, uint32_t width) { return (value >> lo) & ((1u << width) - 1u); }

enum class SqLayout : uint8_t { None, Gfx9, Gfx10, Gfx11, Gfx121 };

SqLayout interrupt_layout(const IsaTarget& t) {
  if (t.cdna == Cdna::Gfx942 || t.cdna == Cdna::Gfx950) return SqLayout::None;   // event_interrupt_class_v9_4_3, not covered
  switch (t.level) {
    case GfxLevel::Gfx9: return SqLayout::Gfx9;
    case GfxLevel::Gfx10:
    case GfxLevel::Gfx10_3: return SqLayout::Gfx10;
    case GfxLevel::Gfx11:
    case GfxLevel::Gfx11_5:
    case GfxLevel::Gfx11_7:
    case GfxLevel::Gfx12: return SqLayout::Gfx11;
    case GfxLevel::Gfx12_5: return SqLayout::Gfx121;
    default: return SqLayout::None;
  }
}

// GFX9 auto causes: ctx0 bits 0-8 in the order of section 14.
constexpr uint32_t kGfx9Auto[9] = {
    sq_auto::kThreadTrace,     sq_auto::kWlt,              sq_auto::kThreadTraceBufferFull, sq_auto::kRegTimestamp,
    sq_auto::kCmdTimestamp,    sq_auto::kHostCmdOverflow,  sq_auto::kHostRegOverflow,       sq_auto::kImmediateOverflow,
    sq_auto::kThreadTraceUtcError,
};

uint32_t auto_causes(SqLayout layout, uint32_t ctx0) {
  uint32_t causes = 0;
  if (layout == SqLayout::Gfx9) {
    uint32_t bit = 0;
    for (const uint32_t cause : kGfx9Auto) {
      causes |= ((ctx0 >> bit) & 1u) != 0 ? cause : 0u;
      ++bit;
    }
    return causes;
  }
  causes |= (ctx0 & 1u) != 0 ? sq_auto::kThreadTrace : 0u;
  causes |= (ctx0 & 2u) != 0 ? sq_auto::kWlt : 0u;
  causes |= (ctx0 & 4u) != 0 ? sq_auto::kThreadTraceBuffer0Full : 0u;
  causes |= (ctx0 & 8u) != 0 ? sq_auto::kThreadTraceBuffer1Full : 0u;
  const uint32_t utc_bit = layout == SqLayout::Gfx121 ? 8u : 7u;
  causes |= ((ctx0 >> utc_bit) & 1u) != 0 ? sq_auto::kThreadTraceUtcError : 0u;
  return causes;
}

enum class SqCmdLayout : uint8_t { None, Gfx9, Gfx10 };

SqCmdLayout cmd_layout(const IsaTarget& t) {
  switch (t.level) {
    case GfxLevel::Gfx9: return SqCmdLayout::Gfx9;
    case GfxLevel::Gfx10:
    case GfxLevel::Gfx10_3:
    case GfxLevel::Gfx11:
    case GfxLevel::Gfx11_5:
    case GfxLevel::Gfx12:
    case GfxLevel::Gfx12_5: return SqCmdLayout::Gfx10;
    default: return SqCmdLayout::None;
  }
}

}  // namespace

Optional<SqInterrupt> decode_sq_interrupt(const IsaTarget& t, uint32_t ctx0, uint32_t ctx1) {
  const SqLayout layout = interrupt_layout(t);
  if (layout == SqLayout::None) [[unlikely]] return {};
  SqInterrupt r;
  const uint32_t encoding = layout == SqLayout::Gfx9 ? bits(ctx0, 26, 2) : bits(ctx1, 6, 2);
  r.encoding = static_cast<SqIntEncoding>(encoding);
  if (layout == SqLayout::Gfx10) r.se_id = static_cast<uint8_t>(bits(ctx1, 4, 2));
  if (r.encoding == SqIntEncoding::Auto) {
    r.auto_causes = auto_causes(layout, ctx0);
    return r;
  }
  if (r.encoding == SqIntEncoding::Reserved) return r;

  switch (layout) {
    case SqLayout::Gfx9:
      r.data = bits(ctx0, 0, 12) | bits(ctx0, 28, 4) << 12 | bits(ctx1, 0, 8) << 16;
      r.sh_id = static_cast<uint8_t>(bits(ctx0, 12, 1));
      r.priv = bits(ctx0, 13, 1) != 0;
      r.wave_id = static_cast<uint8_t>(bits(ctx0, 14, 4));
      r.simd_id = static_cast<uint8_t>(bits(ctx0, 18, 2));
      r.cu_id = static_cast<uint8_t>(bits(ctx0, 20, 4));
      r.se_id = static_cast<uint8_t>(bits(ctx0, 24, 2));
      r.error_type = static_cast<uint8_t>(bits(r.data, 20, 4));
      break;
    case SqLayout::Gfx10:
      r.data = bits(ctx0, 0, 23);
      r.sh_id = static_cast<uint8_t>(bits(ctx0, 23, 1));
      r.priv = bits(ctx0, 24, 1) != 0;
      r.wave_id = static_cast<uint8_t>(bits(ctx0, 25, 5));
      r.simd_id = static_cast<uint8_t>(bits(ctx0, 30, 2));
      r.wgp_id = static_cast<uint8_t>(bits(ctx1, 0, 4));
      r.error_type = static_cast<uint8_t>(bits(ctx0, 19, 4));
      break;
    case SqLayout::Gfx11:
    case SqLayout::Gfx121:
      r.data = bits(ctx0, 0, 24);
      r.sh_id = static_cast<uint8_t>(bits(ctx0, 25, 1));
      r.priv = bits(ctx0, 26, 1) != 0;
      r.wave_id = static_cast<uint8_t>(bits(ctx0, 27, 5));
      r.simd_id = static_cast<uint8_t>(bits(ctx1, 0, 2));
      r.wgp_id = static_cast<uint8_t>(bits(ctx1, 2, 4));
      r.error_type = static_cast<uint8_t>(bits(ctx0, 21, 4));
      if (layout == SqLayout::Gfx11) {
        r.error_detail = bits(ctx0, 0, 21);
      } else {
        r.error_detail = bits(ctx0, 0, 19);
        r.memory_violation_kind = static_cast<uint8_t>(bits(ctx0, 19, 2));
      }
      break;
    case SqLayout::None: return {};
  }
  if (r.encoding != SqIntEncoding::Error) {
    r.error_type = 0;
    r.error_detail = 0;
    r.memory_violation_kind = 0;
  }
  if (r.priv) {
    r.doorbell_id = static_cast<uint16_t>(bits(r.data, 0, 10));
    r.trap_code = static_cast<uint16_t>(layout == SqLayout::Gfx121 ? bits(r.data, 10, 14) : bits(r.data, 10, 9));
  }
  return r;
}

Optional<uint16_t> sq_cp_bad_opcode_code(const IsaTarget& t, uint32_t ctx0) {
  if (interrupt_layout(t) != SqLayout::Gfx10) [[unlikely]] return {};
  return static_cast<uint16_t>(bits(ctx0, 10, 16));
}

SqIntAction sq_interrupt_action(const SqInterrupt& i) {
  const SqIntAction signal = i.priv ? SqIntAction::SignalEventAndDebugger : SqIntAction::SignalEvent;
  switch (i.encoding) {
    case SqIntEncoding::Auto: return SqIntAction::None;
    case SqIntEncoding::Wave: return signal;
    case SqIntEncoding::Error:
      switch (i.error_type) {
        case static_cast<uint8_t>(SqErrorType::IllegalInstruction):
        case static_cast<uint8_t>(SqErrorType::MemoryViolation): return signal;
        case static_cast<uint8_t>(SqErrorType::EdcFue):
        case static_cast<uint8_t>(SqErrorType::EdcFed): return SqIntAction::RasPoison;
        default: return SqIntAction::Ignore;
      }
    case SqIntEncoding::Reserved: return SqIntAction::Ignore;
  }
  return SqIntAction::Ignore;
}

SqCmdStatus encode_sq_cmd(const IsaTarget& t, const SqCommand& c, SqCmdWrite* out) {
  const SqCmdLayout layout = cmd_layout(t);
  if (layout == SqCmdLayout::None) [[unlikely]] return SqCmdStatus::NotOnLevel;
  const uint32_t cmd = static_cast<uint8_t>(c.cmd);
  const uint32_t mode = static_cast<uint8_t>(c.mode);
  const bool gfx9 = layout == SqCmdLayout::Gfx9;
  if (gfx9 && c.cmd == SqCmd::SingleStep) [[unlikely]] return SqCmdStatus::NotOnLevel;
  if (cmd > 8 || mode > 4 || c.data > 0xF || c.queue_id > 7 || c.vmid > 0xF) [[unlikely]] return SqCmdStatus::FieldRange;
  if (gfx9 ? (c.wave_id > 0xF || c.simd_id > 3) : (c.wave_id > 0x1F || c.simd_id != 0)) [[unlikely]] return SqCmdStatus::FieldRange;
  uint32_t value = cmd | mode << 4 | (c.check_vmid ? 1u : 0u) << 7 | static_cast<uint32_t>(c.data) << 8 |
                   static_cast<uint32_t>(c.wave_id) << 16 | static_cast<uint32_t>(c.queue_id) << 24 | static_cast<uint32_t>(c.vmid) << 28;
  if (gfx9) value |= static_cast<uint32_t>(c.simd_id) << 20;
  const GcRegister reg = gfx9 ? GcRegister{0x037B, 0} : GcRegister{0x111B, 0};
  *out = SqCmdWrite{GcRegWrite{reg, value}, c.mode == SqCmdMode::SingleWave};
  return SqCmdStatus::Ok;
}

Optional<SqCommand> decode_sq_cmd(const IsaTarget& t, uint32_t value) {
  const SqCmdLayout layout = cmd_layout(t);
  if (layout == SqCmdLayout::None) [[unlikely]] return {};
  const bool gfx9 = layout == SqCmdLayout::Gfx9;
  const uint32_t cmd = gfx9 ? bits(value, 0, 3) : bits(value, 0, 4);
  const uint32_t mode = bits(value, 4, 3);
  if (cmd > 8 || mode > 4) [[unlikely]] return {};
  SqCommand c;
  c.cmd = static_cast<SqCmd>(cmd);
  c.mode = static_cast<SqCmdMode>(mode);
  c.check_vmid = bits(value, 7, 1) != 0;
  c.data = static_cast<uint8_t>(bits(value, 8, 4));
  c.wave_id = static_cast<uint8_t>(gfx9 ? bits(value, 16, 4) : bits(value, 16, 5));
  c.simd_id = static_cast<uint8_t>(gfx9 ? bits(value, 20, 2) : 0u);
  c.queue_id = static_cast<uint8_t>(bits(value, 24, 3));
  c.vmid = static_cast<uint8_t>(bits(value, 28, 4));
  return c;
}

SqCmdStatus sq_kill_vmid(const IsaTarget& t, uint32_t vmid, SqCmdWrite* out) {
  if (vmid > 0xF) [[unlikely]] return SqCmdStatus::FieldRange;
  SqCommand c;
  c.cmd = SqCmd::Kill;
  c.mode = SqCmdMode::Broadcast;
  c.check_vmid = true;
  c.vmid = static_cast<uint8_t>(vmid);
  return encode_sq_cmd(t, c, out);
}

}  // namespace hardware::amd_isa
