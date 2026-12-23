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

// Display interrupts (DisplayCore.md section 14, Tables section 3): the generated source tables, IH entry decoding on DCN and DCE (client
// check, context matching, rows without a context, the DCE vertical-interrupt and DCE 6 VBLANK rules, the DCN 3.1+ DMCUB outbox), the
// reverse route of every event, and enabling and acknowledging each interrupt of the section's tables on a register model.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayInterrupts.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::amd_display;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

using R = AmdDisplayReg;
using Fd = AmdDisplayField;
using S = AmdDisplayStatus;
using K = AmdDisplayIrqKind;
using V = AmdDisplayVersion;

AmdDisplayIdentity ip(uint8_t major, uint8_t minor, uint8_t revision) { return amd_display_identify_by_ip(major, minor, revision, 0, 0, 0); }
AmdDisplayIdentity family(AmdGpuFamily f, uint8_t revision) { return amd_display_identify_by_family(uint16_t(f), revision, 0); }

struct Rig {
  RegisterModel mmio{"display", 0x1000000};
  FakeDriverTime time;
  AmdDisplayRegisterMap map;
  AmdDisplayInterrupts irq;
  explicit Rig(AmdDisplayIdentity id) : map(mmio, amd_display_register_table(id.version), amd_display_default_segments(id)), irq(map, time, id.version) {}
  uint64_t at(Fd f, uint32_t instance = 0) const {
    uint64_t offset = 0;
    return map.offset(kAmdDisplayFieldRegister[uint32_t(f)], instance, &offset) ? offset : ~uint64_t{0};
  }
  uint32_t get(Fd f, uint32_t instance = 0) const { return map.field(f).take(uint32_t(mmio.peek(at(f, instance)))); }
  void set(Fd f, uint32_t v, uint32_t instance = 0) { mmio.poke_bits(at(f, instance), map.field(f).place(v), map.field(f).mask()); }
};

bool is(const Optional<AmdDisplayIrq>& irq, K kind, uint8_t instance, const char* name) {
  return irq.has_value() && irq.value().kind == kind && irq.value().instance == instance && strcmp(irq.value().name, name) == 0;
}

void test_tables() {
  const ArrayView<const AmdDisplayIrqSource> dcn = amd_display_dcn_irq_sources();
  const ArrayView<const AmdDisplayIrqSource> dce = amd_display_dce_irq_sources();
  CHECK(dcn.size() == 398);
  CHECK(dce.size() == 57);
  for (const ArrayView<const AmdDisplayIrqSource>& rows : {dcn, dce}) {
    for (uint64_t i = 1; i < rows.size(); ++i) {
      const bool ordered = rows[i - 1].src_id < rows[i].src_id || (rows[i - 1].src_id == rows[i].src_id && rows[i - 1].ctx_id < rows[i].ctx_id);
      CHECK(ordered);
    }
  }
  uint32_t no_lock = 0, hpd = 0, aux_done = 0;
  for (const AmdDisplayIrqSource& row : dcn) {
    no_lock += row.kind == K::VUpdateNoLock;
    hpd += row.kind == K::Hpd;
    aux_done += row.kind == K::AuxSwDone;
  }
  CHECK(no_lock == 6 && hpd == 6 && aux_done == 6);
}

void test_client() {
  CHECK(amd_display_ih_client(V::Dce60) == 0);
  CHECK(amd_display_ih_client(V::Dce80) == 0);
  CHECK(amd_display_ih_client(V::Dce1122) == 0);
  CHECK(amd_display_ih_client(V::Dce120) == 4);
  CHECK(amd_display_ih_client(V::Dcn10) == 4);
  CHECK(amd_display_ih_client(V::Dcn60) == 4);
  CHECK(amd_display_ih_client(V::Unknown) == ~0u);
}

void test_decode_dcn() {
  const V v = V::Dcn31;
  CHECK(is(amd_display_decode_irq(v, 4, 0x57, 0), K::VUpdateNoLock, 0, "OTG0_IHC_V_UPDATE_NO_LOCK_INTERRUPT"));
  CHECK(is(amd_display_decode_irq(v, 4, 0x5C, 3), K::VUpdateNoLock, 5, "OTG5_IHC_V_UPDATE_NO_LOCK_INTERRUPT"));   // no context: any
  CHECK(is(amd_display_decode_irq(v, 4, 0x3E, 0), K::VStartup, 2, "DC_D3_OTG_VSTARTUP"));
  CHECK(is(amd_display_decode_irq(v, 4, 0x1E, 6), K::VerticalInterrupt0, 0, "OTG1_VERTICAL_INTERRUPT0_CONTROL"));
  CHECK(is(amd_display_decode_irq(v, 4, 0x38, 6), K::VerticalInterrupt0, 5, "OTG6_VERTICAL_INTERRUPT0_CONTROL"));   // not 0x23
  CHECK(is(amd_display_decode_irq(v, 4, 0x1E, 7), K::Other, 0, "OTG1_VERTICAL_INTERRUPT1_CONTROL"));
  CHECK(is(amd_display_decode_irq(v, 4, 0x1E, 0), K::Other, 0, "DC_D1_OTG_SNAPSHOT"));
  CHECK(is(amd_display_decode_irq(v, 4, 0x09, 0), K::Hpd, 0, "DC_HPD1_INT"));
  CHECK(is(amd_display_decode_irq(v, 4, 0x09, 5), K::Hpd, 5, "DC_HPD6_INT"));
  CHECK(is(amd_display_decode_irq(v, 4, 0x09, 7), K::HpdRx, 1, "DC_HPD2_RX_INT"));
  CHECK(is(amd_display_decode_irq(v, 4, 0x10, 2), K::AuxSwDone, 1, "DC_AUX2_SW_DONE"));
  CHECK(is(amd_display_decode_irq(v, 4, 0x10, 3), K::AuxLsDone, 1, "DC_AUX2_LS_DONE"));
  CHECK(is(amd_display_decode_irq(v, 4, 0x52, 0), K::Flip, 3, "HUBP3_FLIP_INTERRUPT"));
  CHECK(is(amd_display_decode_irq(v, 4, 0x15, 9), K::Underflow, 3, "OPTC3_DATA_UNDERFLOW_INT"));
  CHECK(is(amd_display_decode_irq(v, 4, 0x68, 8), K::DmcubOutbox1, 0, "DMCUB_OUTBOX_LOW_PRIORITY_READY_INT"));
  CHECK(is(amd_display_decode_irq(v, 4, 0x68, 6), K::DmcubOutbox0, 0, "DMCUB_OUTBOX_HIGH_PRIORITY_READY_INT"));
  CHECK(is(amd_display_decode_irq(v, 4, 0x06, 4), K::Abm, 1, "DMCU_ABM1_LS_READY_INT"));
  CHECK(is(amd_display_decode_irq(v, 4, 0x0A, 3), K::AudioFormatChanged, 1, "AZ_ENDPOINT1_AUDIO_FMT_CHANGED_INT"));
  // Failure paths: another client, an unlisted context or source, out-of-range numbers, the outbox before DCN 3.1.
  CHECK(!amd_display_decode_irq(v, 0, 0x57, 0).has_value());
  CHECK(!amd_display_decode_irq(v, 4, 0x09, 12).has_value());
  CHECK(!amd_display_decode_irq(v, 4, 0xF0, 0).has_value());
  CHECK(!amd_display_decode_irq(v, 4, 0x157, 0).has_value());
  CHECK(!amd_display_decode_irq(v, 4, 0x57, 0x100).has_value());
  CHECK(!amd_display_decode_irq(V::Dcn20, 4, 0x68, 8).has_value());
  CHECK(!amd_display_decode_irq(V::Unknown, 4, 0x57, 0).has_value());
  // The same table on every DCN.
  CHECK(is(amd_display_decode_irq(V::Dcn10, 4, 0x58, 0), K::VUpdateNoLock, 1, "OTG1_IHC_V_UPDATE_NO_LOCK_INTERRUPT"));
  CHECK(is(amd_display_decode_irq(V::Dcn401, 4, 0x68, 8), K::DmcubOutbox1, 0, "DMCUB_OUTBOX_LOW_PRIORITY_READY_INT"));
}

void test_decode_dce() {
  CHECK(is(amd_display_decode_irq(V::Dce112, 0, 42, 3), K::Hpd, 3, "HOTPLUG_DETECT_D"));
  CHECK(is(amd_display_decode_irq(V::Dce112, 0, 42, 9), K::HpdRx, 3, "HPD_RX_D"));
  CHECK(is(amd_display_decode_irq(V::Dce112, 0, 8, 0), K::Flip, 0, "D1_GRPH_PFLIP"));
  CHECK(is(amd_display_decode_irq(V::Dce112, 0, 17, 0), K::VUpdate, 5, "D6_V_UPDATE_INT"));
  CHECK(is(amd_display_decode_irq(V::Dce112, 0, 24, 7), K::VerticalInterrupt0, 5, "D6_VERTICAL_INTERRUPT0"));
  CHECK(is(amd_display_decode_irq(V::Dce112, 0, 19, 8), K::Other, 0, "D1_VERTICAL_INTERRUPT1"));
  // The source id alone names the CRTC: an unlisted ext id on 19..24 is that CRTC's vertical interrupt 0.
  CHECK(is(amd_display_decode_irq(V::Dce80, 0, 21, 0), K::VerticalInterrupt0, 2, "D3_VERTICAL_INTERRUPT0"));
  CHECK(is(amd_display_decode_irq(V::Dce80, 0, 24, 13), K::VerticalInterrupt0, 5, "D6_VERTICAL_INTERRUPT0"));
  CHECK(!amd_display_decode_irq(V::Dce80, 0, 42, 12).has_value());   // the ext id is needed for HPD
  CHECK(!amd_display_decode_irq(V::Dce80, 0, 25, 0).has_value());
  CHECK(!amd_display_decode_irq(V::Dce80, 4, 42, 0).has_value());     // DCE 8 is on the legacy client
  CHECK(is(amd_display_decode_irq(V::Dce120, 4, 42, 0), K::Hpd, 0, "HOTPLUG_DETECT_A"));
  CHECK(!amd_display_decode_irq(V::Dce120, 0, 42, 0).has_value());
  // DCE 6: the VBLANK sources 1..6.
  CHECK(is(amd_display_decode_irq(V::Dce60, 0, 3, 0), K::VBlank, 2, "D3_VBLANK"));
  CHECK(is(amd_display_decode_irq(V::Dce64, 0, 6, 5), K::VBlank, 5, "D6_VBLANK"));
  CHECK(!amd_display_decode_irq(V::Dce80, 0, 3, 0).has_value());
  CHECK(!amd_display_decode_irq(V::Dce60, 0, 0, 0).has_value());
  CHECK(is(amd_display_decode_irq(V::Dce60, 0, 42, 1), K::Hpd, 1, "HOTPLUG_DETECT_B"));
}

void test_routes() {
  Optional<AmdDisplayIrqRoute> route = amd_display_irq_route(V::Dcn30, K::VUpdateNoLock, 2);
  CHECK(route.has_value() && route.value().client == 4 && route.value().src_id == 0x59 && route.value().ctx_id == kAmdDisplayIrqAnyContext);
  route = amd_display_irq_route(V::Dcn30, K::VerticalInterrupt0, 5);
  CHECK(route.has_value() && route.value().src_id == 0x38 && route.value().ctx_id == 6);
  route = amd_display_irq_route(V::Dcn31, K::DmcubOutbox1, 0);
  CHECK(route.has_value() && route.value().src_id == 0x68 && route.value().ctx_id == 8);
  CHECK(!amd_display_irq_route(V::Dcn21, K::DmcubOutbox1, 0).has_value());
  CHECK(!amd_display_irq_route(V::Dcn31, K::Hpd, 6).has_value());
  CHECK(!amd_display_irq_route(V::Dcn31, K::Other, 0).has_value());
  CHECK(!amd_display_irq_route(V::Unknown, K::Hpd, 0).has_value());
  route = amd_display_irq_route(V::Dce61, K::VBlank, 1);
  CHECK(route.has_value() && route.value().client == 0 && route.value().src_id == 2);
  CHECK(!amd_display_irq_route(V::Dce61, K::VBlank, 6).has_value());
  route = amd_display_irq_route(V::Dce120, K::HpdRx, 5);
  CHECK(route.has_value() && route.value().client == 4 && route.value().src_id == 42 && route.value().ctx_id == 11);
  // Every named DCN and DCE event routes to an entry that decodes back to it.
  const V versions[] = {V::Dcn35, V::Dce112};
  for (const V v : versions) {
    const ArrayView<const AmdDisplayIrqSource> rows = amd_display_is_dcn(v) ? amd_display_dcn_irq_sources() : amd_display_dce_irq_sources();
    for (const AmdDisplayIrqSource& row : rows) {
      if (row.kind == K::Other) continue;
      const Optional<AmdDisplayIrqRoute> back = amd_display_irq_route(v, row.kind, row.instance);
      CHECK(back.has_value());
      if (!back.has_value()) continue;
      const uint32_t ctx = back.value().ctx_id == kAmdDisplayIrqAnyContext ? 0x33 : back.value().ctx_id;
      const Optional<AmdDisplayIrq> decoded = amd_display_decode_irq(v, back.value().client, back.value().src_id, ctx);
      CHECK(decoded.has_value() && decoded.value().kind == row.kind && decoded.value().instance == row.instance);
    }
  }
  CHECK(amd_display_vblank_kind(V::Dcn20) == K::VUpdateNoLock);
  CHECK(amd_display_vblank_kind(V::Dce80) == K::VerticalInterrupt0);
  CHECK(amd_display_vblank_kind(V::Dce120) == K::VerticalInterrupt0);
  CHECK(amd_display_vblank_kind(V::Dce60) == K::VBlank);
}

void test_enable_dcn() {
  Rig rig(ip(3, 1, 2));
  CHECK(rig.irq.set_enabled(K::VUpdateNoLock, 1, true) == S::Ok);
  CHECK(rig.get(Fd::OtgGlobalSyncStatus_VupdateNoLockIntEn, 1) == 1 && rig.get(Fd::OtgGlobalSyncStatus_VupdateNoLockIntEn, 0) == 0);
  CHECK(rig.irq.acknowledge(K::VUpdateNoLock, 1) == S::Ok && rig.get(Fd::OtgGlobalSyncStatus_VupdateNoLockEventClear, 1) == 1);
  CHECK(rig.irq.set_enabled(K::VStartup, 0, true) == S::Ok && rig.get(Fd::OtgGlobalSyncStatus_VstartupIntEn, 0) == 1);
  CHECK(rig.irq.acknowledge(K::VStartup, 0) == S::Ok && rig.get(Fd::OtgGlobalSyncStatus_VstartupEventClear, 0) == 1);
  CHECK(rig.irq.set_enabled(K::VerticalInterrupt0, 2, true) == S::Ok);
  CHECK(rig.get(Fd::OtgVerticalInterrupt0Control_OtgVerticalInterrupt0IntEnable, 2) == 1);
  CHECK(rig.irq.acknowledge(K::VerticalInterrupt0, 2) == S::Ok && rig.get(Fd::OtgVerticalInterrupt0Control_OtgVerticalInterrupt0Clear, 2) == 1);
  CHECK(rig.irq.set_enabled(K::Flip, 3, true) == S::Ok && rig.get(Fd::DcsurfSurfaceFlipInterrupt_SurfaceFlipIntMask, 3) == 1);
  CHECK(rig.irq.acknowledge(K::Flip, 3) == S::Ok && rig.get(Fd::DcsurfSurfaceFlipInterrupt_SurfaceFlipClear, 3) == 1);
  CHECK(rig.irq.set_enabled(K::Flip, 3, false) == S::Ok && rig.get(Fd::DcsurfSurfaceFlipInterrupt_SurfaceFlipIntMask, 3) == 0);
  // AUX done: mask bit 2 = enable, ack bit 1.
  CHECK(rig.irq.set_enabled(K::AuxSwDone, 2, true) == S::Ok && rig.get(Fd::AuxInterruptControl_AuxSwDoneMask, 2) == 1);
  CHECK((rig.mmio.peek(rig.at(Fd::AuxInterruptControl_AuxSwDoneMask, 2)) & 0x7) == 0x4);
  CHECK(rig.irq.acknowledge(K::AuxSwDone, 2) == S::Ok && rig.get(Fd::AuxInterruptControl_AuxSwDoneAck, 2) == 1);
  CHECK(rig.irq.set_enabled(K::AuxSwDone, 2, false) == S::Ok && rig.get(Fd::AuxInterruptControl_AuxSwDoneMask, 2) == 0);
  // DMCUB outbox1.
  CHECK(rig.irq.set_enabled(K::DmcubOutbox1, 0, true) == S::Ok && rig.get(Fd::DmcubInterruptEnable_DmcubOutbox1ReadyIntEn) == 1);
  CHECK(rig.get(Fd::DmcubInterruptEnable_DmcubOutbox0ReadyIntEn) == 0);
  CHECK(rig.irq.acknowledge(K::DmcubOutbox1, 0) == S::Ok && rig.get(Fd::DmcubInterruptAck_DmcubOutbox1ReadyIntAck) == 1);
  CHECK(rig.irq.set_enabled(K::DmcubOutbox1, 1, true) == S::BadArgument);
  CHECK(rig.irq.acknowledge(K::DmcubOutbox1, 1) == S::BadArgument);
  // HPD: armed on the opposite of the sense; the acknowledgement re-arms and reports the sense.
  rig.set(Fd::DcHpdIntStatus_DcHpdSenseDelayed, 1, 1);
  CHECK(rig.irq.set_enabled(K::Hpd, 1, true) == S::Ok);
  CHECK(rig.get(Fd::DcHpdIntControl_DcHpdIntEn, 1) == 1 && rig.get(Fd::DcHpdIntControl_DcHpdIntPolarity, 1) == 0);
  rig.set(Fd::DcHpdIntStatus_DcHpdSenseDelayed, 0, 1);
  bool connected = true;
  CHECK(rig.irq.acknowledge(K::Hpd, 1, &connected) == S::Ok && !connected);
  CHECK(rig.get(Fd::DcHpdIntControl_DcHpdIntPolarity, 1) == 1);
  CHECK(rig.irq.set_enabled(K::HpdRx, 1, true) == S::Ok && rig.get(Fd::DcHpdIntControl_DcHpdRxIntEn, 1) == 1);
  CHECK(rig.irq.acknowledge(K::HpdRx, 1) == S::Ok && rig.get(Fd::DcHpdIntControl_DcHpdRxIntAck, 1) == 1);
  // Kinds without an enable in section 14, a kind of the other generation, an instance the part does not have.
  CHECK(rig.irq.set_enabled(K::Other, 0, true) == S::NotSupported);
  CHECK(rig.irq.set_enabled(K::DmcubOutbox0, 0, true) == S::NotSupported);
  CHECK(rig.irq.set_enabled(K::VUpdate, 0, true) == S::NotSupported);
  CHECK(rig.irq.acknowledge(K::Underflow, 0) == S::NotSupported);
  CHECK(rig.irq.set_enabled(K::VUpdateNoLock, 9, true) == S::MissingRegister);
  CHECK(rig.irq.set_enabled(K::AuxSwDone, 9, true) == S::MissingRegister);
}

void test_enable_dcn_before_31() {
  Rig rig(ip(2, 1, 0));
  CHECK(rig.irq.set_enabled(K::DmcubOutbox1, 0, true) == S::NotSupported);
  CHECK(rig.irq.acknowledge(K::DmcubOutbox1, 0) == S::NotSupported);
  CHECK(rig.get(Fd::DmcubInterruptEnable_DmcubOutbox1ReadyIntEn) == 0);
  CHECK(rig.irq.set_enabled(K::VUpdateNoLock, 0, true) == S::Ok);
}

void test_enable_dce() {
  Rig rig(family(AmdGpuFamily::Vi, 80));   // DCE 11.2
  CHECK(rig.irq.set_enabled(K::Flip, 2, true) == S::Ok && rig.get(Fd::GrphInterruptControl_GrphPflipIntMask, 2) == 1);
  CHECK(rig.get(Fd::GrphInterruptControl_GrphPflipIntMask, 1) == 0);
  CHECK(rig.irq.acknowledge(K::Flip, 2) == S::Ok && rig.get(Fd::GrphInterruptStatus_GrphPflipIntClear, 2) == 1);
  CHECK(rig.irq.set_enabled(K::VUpdate, 4, true) == S::Ok && rig.get(Fd::CrtcInterruptControl_CrtcVUpdateIntMsk, 4) == 1);
  CHECK(rig.irq.acknowledge(K::VUpdate, 4) == S::Ok && rig.get(Fd::CrtcVUpdateIntStatus_CrtcVUpdateIntClear, 4) == 1);
  CHECK(rig.irq.set_enabled(K::VerticalInterrupt0, 0, true) == S::Ok);
  CHECK(rig.get(Fd::CrtcVerticalInterrupt0Control_CrtcVerticalInterrupt0IntEnable, 0) == 1);
  CHECK(rig.irq.acknowledge(K::VerticalInterrupt0, 0) == S::Ok && rig.get(Fd::CrtcVerticalInterrupt0Control_CrtcVerticalInterrupt0Clear, 0) == 1);
  CHECK(rig.irq.set_enabled(K::AuxSwDone, 1, true) == S::Ok && rig.get(Fd::AuxInterruptControl_AuxSwDoneMask, 1) == 1);
  CHECK(rig.irq.set_enabled(K::Hpd, 0, true) == S::Ok && rig.get(Fd::DcHpdIntControl_DcHpdIntEn, 0) == 1);
  // DCN-only kinds.
  CHECK(rig.irq.set_enabled(K::VUpdateNoLock, 0, true) == S::NotSupported);
  CHECK(rig.irq.set_enabled(K::VStartup, 0, true) == S::NotSupported);
  CHECK(rig.irq.acknowledge(K::DmcubOutbox1, 0) == S::NotSupported);
  CHECK(rig.irq.set_enabled(K::Flip, 6, true) == S::MissingRegister);

  Rig vega(family(AmdGpuFamily::Ai, 39));   // DCE 12: segment-based addresses
  CHECK(vega.irq.set_enabled(K::Flip, 5, true) == S::Ok && vega.get(Fd::GrphInterruptControl_GrphPflipIntMask, 5) == 1);
  CHECK(vega.irq.acknowledge(K::VUpdate, 3) == S::Ok && vega.get(Fd::CrtcVUpdateIntStatus_CrtcVUpdateIntClear, 3) == 1);

  Rig si(family(AmdGpuFamily::Si, 0x01));   // DCE 6: no enable for its VBLANK source
  CHECK(si.irq.set_enabled(K::VBlank, 0, true) == S::NotSupported);
  CHECK(si.irq.set_enabled(K::Flip, 0, true) == S::Ok && si.get(Fd::GrphInterruptControl_GrphPflipIntMask, 0) == 1);
}

void test_unknown_version() {
  RegisterModel mmio{"none", 0x1000};
  FakeDriverTime time;
  AmdDisplayIdentity none;
  AmdDisplayRegisterMap map(mmio, amd_display_register_table(V::Dcn31), amd_display_default_segments(ip(3, 1, 2)));
  AmdDisplayInterrupts irq(map, time, none.version);
  CHECK(irq.set_enabled(K::Hpd, 0, true) == S::NotSupported);
  CHECK(irq.acknowledge(K::Flip, 0) == S::NotSupported);
}

}  // namespace

int main() {
  test_tables();
  test_client();
  test_decode_dcn();
  test_decode_dce();
  test_routes();
  test_enable_dcn();
  test_enable_dcn_before_31();
  test_enable_dce();
  test_unknown_version();
  if (g_failed == 0) printf("AmdDisplayInterruptsTest: all passed\n");
  return g_failed == 0 ? 0 : 1;
}
