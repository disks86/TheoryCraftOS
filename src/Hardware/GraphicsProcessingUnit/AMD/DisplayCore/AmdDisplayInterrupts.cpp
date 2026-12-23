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

#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayInterrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayHpd.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayHubp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayOtg.hpp"

namespace hardware::amd_display {

namespace {

using V = AmdDisplayVersion;
using K = AmdDisplayIrqKind;
using S = AmdDisplayStatus;
using Fd = AmdDisplayField;

bool is_dce6(V version) { return version == V::Dce60 || version == V::Dce61 || version == V::Dce64; }
bool is_legacy_client(V version) { return uint8_t(version) >= uint8_t(V::Dce60) && uint8_t(version) <= uint8_t(V::Dce1122); }

// DCE 6's VBLANK sources 1..6 (source = 1 + CRTC): not in Tables section 3.2, which starts at DCE 8.
constexpr uint32_t kDce6VBlankFirst = 1;
constexpr uint32_t kDceCrtcs = 6;
// DCE vertical-interrupt sources 19..24 (one per CRTC) and their interrupt-0 ext id.
constexpr uint32_t kDceVerticalFirst = 19;
constexpr uint8_t kDceVertical0Ext = 7;

// The DMCUB outbox interrupt is in the interrupt tables from DCN 3.1 on (section 14).
bool has_dmcub_outbox_irq(V version) { return amd_dcn_at_least_31(amd_dcn_group(version)); }

// The row of (src, ctx): an exact context match, else a row without a context. The table is sorted by (src, ctx) with 0xFF last.
const AmdDisplayIrqSource* find_row(ArrayView<const AmdDisplayIrqSource> rows, uint32_t src, uint32_t ctx) {
  uint64_t low = 0, high = rows.size();
  while (low < high) {   // first row with src_id >= src
    const uint64_t mid = low + (high - low) / 2;
    const bool before = rows[mid].src_id < src;
    low = before ? mid + 1 : low;
    high = before ? high : mid;
  }
  for (uint64_t i = low; i < rows.size() && rows[i].src_id == src; ++i) {
    const AmdDisplayIrqSource& row = rows[i];
    if (row.ctx_id == ctx || row.ctx_id == kAmdDisplayIrqAnyContext) return &row;
  }
  return nullptr;
}

AmdDisplayIrq to_irq(const AmdDisplayIrqSource& row) { return AmdDisplayIrq{row.kind, row.instance, row.name}; }

}  // namespace

uint32_t amd_display_ih_client(AmdDisplayVersion version) {
  if (version == V::Unknown || version == V::Count) [[unlikely]] return ~0u;
  return is_legacy_client(version) ? kAmdDisplayIhClientLegacy : kAmdDisplayIhClientDce;
}

Optional<AmdDisplayIrq> amd_display_decode_irq(AmdDisplayVersion version, uint32_t client, uint32_t src_id, uint32_t ctx_id) {
  const uint32_t expected = amd_display_ih_client(version);
  if (expected == ~0u || client != expected) [[unlikely]] return {};
  if (src_id > 0xFF || ctx_id > 0xFF) [[unlikely]] return {};
  if (amd_display_is_dcn(version)) {
    const AmdDisplayIrqSource* row = find_row(amd_display_dcn_irq_sources(), src_id, ctx_id);
    if (row == nullptr) return {};
    if ((row->kind == K::DmcubOutbox0 || row->kind == K::DmcubOutbox1) && !has_dmcub_outbox_irq(version)) return {};
    return to_irq(*row);
  }
  if (is_dce6(version) && src_id - kDce6VBlankFirst < kDceCrtcs) {
    static constexpr const char* kNames[kDceCrtcs] = {"D1_VBLANK", "D2_VBLANK", "D3_VBLANK", "D4_VBLANK", "D5_VBLANK", "D6_VBLANK"};
    const uint32_t crtc = src_id - kDce6VBlankFirst;
    return AmdDisplayIrq{K::VBlank, uint8_t(crtc), kNames[crtc]};
  }
  const AmdDisplayIrqSource* row = find_row(amd_display_dce_irq_sources(), src_id, ctx_id);
  if (row != nullptr) return to_irq(*row);
  if (src_id - kDceVerticalFirst < kDceCrtcs) {
    // The source id alone identifies the CRTC (section 14): report it as that CRTC's vertical interrupt 0.
    const AmdDisplayIrqSource* vertical = find_row(amd_display_dce_irq_sources(), src_id, kDceVertical0Ext);
    if (vertical != nullptr) return to_irq(*vertical);
  }
  return {};
}

Optional<AmdDisplayIrqRoute> amd_display_irq_route(AmdDisplayVersion version, AmdDisplayIrqKind kind, uint32_t instance) {
  const uint32_t client = amd_display_ih_client(version);
  if (client == ~0u || kind == K::Other) [[unlikely]] return {};
  if (!amd_display_is_dcn(version) && is_dce6(version) && kind == K::VBlank) {
    if (instance >= kDceCrtcs) [[unlikely]] return {};
    return AmdDisplayIrqRoute{client, uint8_t(kDce6VBlankFirst + instance), kAmdDisplayIrqAnyContext};
  }
  if ((kind == K::DmcubOutbox0 || kind == K::DmcubOutbox1) && !has_dmcub_outbox_irq(version)) return {};
  const ArrayView<const AmdDisplayIrqSource> rows = amd_display_is_dcn(version) ? amd_display_dcn_irq_sources() : amd_display_dce_irq_sources();
  for (const AmdDisplayIrqSource& row : rows) {
    if (row.kind == kind && row.instance == instance) return AmdDisplayIrqRoute{client, row.src_id, row.ctx_id};
  }
  return {};
}

AmdDisplayIrqKind amd_display_vblank_kind(AmdDisplayVersion version) {
  if (amd_display_is_dcn(version)) return K::VUpdateNoLock;
  return is_dce6(version) ? K::VBlank : K::VerticalInterrupt0;
}

AmdDisplayStatus AmdDisplayInterrupts::set_enabled(AmdDisplayIrqKind kind, uint32_t instance, bool enable) {
  if (version_ == V::Unknown || version_ == V::Count) [[unlikely]] return S::NotSupported;
  if (kind == K::Hpd) {
    AmdDisplayHpd hpd(registers_);
    return hpd.set_interrupt(instance, enable);
  }
  if (kind == K::HpdRx) {
    AmdDisplayHpd hpd(registers_);
    return hpd.set_rx_interrupt(instance, enable);
  }
  return dcn_ ? set_enabled_dcn(kind, instance, enable) : set_enabled_dce(kind, instance, enable);
}

AmdDisplayStatus AmdDisplayInterrupts::acknowledge(AmdDisplayIrqKind kind, uint32_t instance, bool* connected) {
  if (version_ == V::Unknown || version_ == V::Count) [[unlikely]] return S::NotSupported;
  if (kind == K::Hpd) {
    AmdDisplayHpd hpd(registers_);
    bool sense = false;
    const S status = hpd.handle_interrupt(instance, &sense);
    if (status == S::Ok && connected != nullptr) *connected = sense;
    return status;
  }
  if (kind == K::HpdRx) {
    AmdDisplayHpd hpd(registers_);
    return hpd.acknowledge_rx_interrupt(instance);
  }
  return dcn_ ? acknowledge_dcn(kind, instance) : acknowledge_dce(kind, instance);
}

AmdDisplayStatus AmdDisplayInterrupts::set_enabled_dcn(AmdDisplayIrqKind kind, uint32_t instance, bool enable) {
  AmdDisplayOtg otg(registers_, time_, version_);
  switch (kind) {
    case K::VStartup: return otg.set_interrupt(instance, AmdDisplayOtgInterrupt::VStartup, enable);
    case K::VUpdateNoLock: return otg.set_interrupt(instance, AmdDisplayOtgInterrupt::VUpdateNoLock, enable);
    case K::VerticalInterrupt0: return otg.set_interrupt(instance, AmdDisplayOtgInterrupt::VerticalLine0, enable);
    case K::Flip: {
      AmdDisplayHubp hubp(registers_, time_, version_);
      return hubp.set_flip_interrupt(instance, enable);
    }
    case K::AuxSwDone:
      // AUX_SW_DONE_MASK = 1 enables (the layout of DC_I2C_INTERRUPT_CONTROL; section 19 lists the polarity as a hardware test).
      return amd_update_field(registers_, Fd::AuxInterruptControl_AuxSwDoneMask, instance, enable ? 1 : 0);
    case K::DmcubOutbox1:
      if (!has_dmcub_outbox_irq(version_)) [[unlikely]] return S::NotSupported;
      if (instance != 0) [[unlikely]] return S::BadArgument;
      return amd_update_field(registers_, Fd::DmcubInterruptEnable_DmcubOutbox1ReadyIntEn, 0, enable ? 1 : 0);
    default: return S::NotSupported;
  }
}

AmdDisplayStatus AmdDisplayInterrupts::acknowledge_dcn(AmdDisplayIrqKind kind, uint32_t instance) {
  AmdDisplayOtg otg(registers_, time_, version_);
  switch (kind) {
    case K::VStartup: return otg.acknowledge_interrupt(instance, AmdDisplayOtgInterrupt::VStartup);
    case K::VUpdateNoLock: return otg.acknowledge_interrupt(instance, AmdDisplayOtgInterrupt::VUpdateNoLock);
    case K::VerticalInterrupt0: return otg.acknowledge_interrupt(instance, AmdDisplayOtgInterrupt::VerticalLine0);
    case K::Flip: {
      AmdDisplayHubp hubp(registers_, time_, version_);
      return hubp.acknowledge_flip(instance);
    }
    case K::AuxSwDone: return amd_update_field(registers_, Fd::AuxInterruptControl_AuxSwDoneAck, instance, 1);
    case K::DmcubOutbox1:
      if (!has_dmcub_outbox_irq(version_)) [[unlikely]] return S::NotSupported;
      if (instance != 0) [[unlikely]] return S::BadArgument;
      return amd_update_field(registers_, Fd::DmcubInterruptAck_DmcubOutbox1ReadyIntAck, 0, 1);
    default: return S::NotSupported;
  }
}

AmdDisplayStatus AmdDisplayInterrupts::set_enabled_dce(AmdDisplayIrqKind kind, uint32_t instance, bool enable) {
  const uint32_t value = enable ? 1 : 0;
  switch (kind) {
    case K::Flip: return amd_update_field(registers_, Fd::GrphInterruptControl_GrphPflipIntMask, instance, value);
    case K::VUpdate: return amd_update_field(registers_, Fd::CrtcInterruptControl_CrtcVUpdateIntMsk, instance, value);
    case K::VerticalInterrupt0:
      return amd_update_field(registers_, Fd::CrtcVerticalInterrupt0Control_CrtcVerticalInterrupt0IntEnable, instance, value);
    case K::AuxSwDone: return amd_update_field(registers_, Fd::AuxInterruptControl_AuxSwDoneMask, instance, value);
    default: return S::NotSupported;   // DCE 6 VBLANK: section 14 names the source but no enable register
  }
}

AmdDisplayStatus AmdDisplayInterrupts::acknowledge_dce(AmdDisplayIrqKind kind, uint32_t instance) {
  switch (kind) {
    case K::Flip: return amd_update_field(registers_, Fd::GrphInterruptStatus_GrphPflipIntClear, instance, 1);
    case K::VUpdate: return amd_update_field(registers_, Fd::CrtcVUpdateIntStatus_CrtcVUpdateIntClear, instance, 1);
    case K::VerticalInterrupt0:
      return amd_update_field(registers_, Fd::CrtcVerticalInterrupt0Control_CrtcVerticalInterrupt0Clear, instance, 1);
    case K::AuxSwDone: return amd_update_field(registers_, Fd::AuxInterruptControl_AuxSwDoneAck, instance, 1);
    default: return S::NotSupported;
  }
}

}  // namespace hardware::amd_display
