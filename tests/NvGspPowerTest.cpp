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

// Unload, suspend, resume and channel errors (GspRm.md 15.1 to 15.4, 8.5.3, 16) against the RM model (tests/FakeNvGspRmRig.hpp), the falcon
// models of GSP and SEC2 (tests/FakeNvGspFalcon.hpp) on the same BAR0, the FSP model (tests/FakeNvGspFsp.hpp) and a PCI configuration-space
// model: the UNLOADING_GUEST_DRIVER bytes, the "processor suspended" and RISC-V halt waits, the booter teardown in its three modes (mailbox
// arguments, FWSEC-SB, WPR2 down or kept, booter_unload skipped or run after a failed FWSEC-SB), the whole unload in order and best effort,
// the S/R buffer sizes and GspFwSRMeta of both versions, the FBSR of 535.113.01 (temporary client, lists, regions, offsets) and of 570.144
// (scheduling, raw compression, compbit store, the host's objects, RM's internal client), every failure undone before the unload message,
// the resume on booter and FSP chips (RM arguments for resume, booter_load with the S/R address, the COT message, INIT_DONE, the 570
// restore), the GB20x BAR firewall, the GCx readiness query, and the channel table with RC_TRIGGERED. Every buffer is given back.
#include <stdio.h>
#include <string.h>
#include <algorithm>
#include <string>
#include <vector>
#include "FakeNvGspFalcon.hpp"
#include "FakeNvGspFsp.hpp"
#include "FakeNvGspImages.hpp"
#include "FakeNvGspRmRig.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspBytes.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspChannelErrors.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspLayouts.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspPower.hpp"

using namespace hardware::nv_gsp;
using drivertest::Bytes;
using drivertest::FakeNvGspFalcon;
using drivertest::FakeNvGspFsp;
using drivertest::FakeNvGspRm;
using drivertest::NvGspImages;
using drivertest::RegisterModel;
using drivertest::RmRig;
using drivertest::rd32;
using drivertest::rd64;
using drivertest::wr32;
using drivertest::wr64;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

using PS = NvGspPowerStatus;
using PSt = NvGspPowerStep;

constexpr uint32_t G = 0x110000, G2 = 0x111000, SEC = 0x840000;
constexpr uint32_t kWpr2Hi = 0x1fa828;
constexpr uint32_t kSbScratch = 0x001454;
constexpr uint32_t kIntClient = 0xc1e00002, kIntDevice = 0xde1e0001, kIntSubdevice = 0x5d1e0002;
constexpr uint64_t kFb = 0x40000000;

const NvGspChip& chip(uint16_t id) { return *nv_gsp_chip_by_id(id); }
uint32_t r32(const uint8_t* p) { uint32_t v; memcpy(&v, p, 4); return v; }
uint64_t r64(const uint8_t* p) { uint64_t v; memcpy(&v, p, 8); return v; }

// The host's GspFwWprMeta of a booter chip: 535 S/R size 4 MiB (WPR2 0x3fa00000 to 0x3fe00000), 570 S/R size 5 MiB (non-WPR heap end
// 0x3f900000 to FRTS end 0x3fe00000).
Bytes wpr_meta(NvGspVersion version, uint8_t flags = 0) {
  NvGspWprLayout l;
  l.host_placed = true;
  l.fb_size = kFb;
  l.vga_workspace_offset = kFb - kMiB;
  l.vga_workspace_size = kMiB;
  l.gsp_fw_wpr_end = 0x3fe00000;
  l.frts_offset = 0x3fd00000;
  l.frts_size = kMiB;
  l.wpr2_start = 0x3fa00000;
  l.non_wpr_heap_offset = 0x3f800000;
  l.non_wpr_heap_size = kMiB;
  Bytes meta(256);
  nv_gsp_fill_wpr_meta(version, l, NvGspWprMetaSources{}, ByteView(meta.data(), meta.size()));
  if (version == NvGspVersion::R570) meta[0xf1] = flags;
  return meta;
}

struct Preserved final : INvGspPreservedMemory {
  std::vector<std::string>* order = nullptr;
  std::vector<NvGspVramRegion> regions = {{0x10000000, 0x2000}, {0x10100000, 0x10000}};
  bool fail_list = false, fail_save = false, fail_restore = false;
  bool list_preserved_regions(List<NvGspVramRegion>& out) override {
    order->push_back("list");
    if (fail_list) return false;
    for (const NvGspVramRegion& r : regions) {
      if (!out.push_back(r)) return false;
    }
    return true;
  }
  bool save_objects() override {
    order->push_back("save");
    return !fail_save;
  }
  bool restore_objects() override {
    order->push_back("restore");
    return !fail_restore;
  }
};

// One GPU: the RM model, the GSP and SEC2 falcons, the images, the WPR metadata and the static info.
struct Power {
  const NvGspChip* c;
  RmRig rig;
  FakeNvGspFalcon gsp_model{rig.bar0, G};
  FakeNvGspFalcon sec2_model{rig.bar0, SEC};
  NvGspFalcon gsp, sec2;
  NvGspImages::Fwsec fwsec;
  NvGspImages::Bootloader bl;
  NvGspImages::Hs unload_image, load_image;
  NvGspPowerContext ctx;
  NvGspStaticInfo info;
  Bytes meta;
  Preserved preserved;
  std::vector<std::string> events;
  bool suspends = true;          // GSP answers UNLOADING_GUEST_DRIVER by writing 0x80000000 to MAILBOX0
  bool booter_lowers_wpr2 = true;
  bool resuming = false;         // SEC2 runs booter_load: the RISC-V core becomes active and GSP-RM posts INIT_DONE
  bool post_init_done = true;
  uint32_t booter_error = 0;

  Power(uint16_t id, NvGspVersion v)
      : c(&chip(id)),
        rig(v),
        gsp(rig.bar0, rig.time, G, c->riscv_ga102()),
        sec2(rig.bar0, rig.time, SEC, c->riscv_ga102()),
        fwsec(c->turing() || c->family == NvGspFamily::Ga100 ? 2 : 3),
        unload_image(c->boot_path() == NvGspBootPath::FwsecBrom),
        load_image(c->boot_path() == NvGspBootPath::FwsecBrom),
        meta(wpr_meta(v)) {
    if (!rig.up()) {
      printf("FAILED: rig\n");
      ++g_failed;
    }
    if (c->riscv_ga102()) {
      rig.bar0.define(G + 0x0f4).reset_value(1u << 31);
      rig.bar0.define(SEC + 0x0f4).reset_value(1u << 31);
    }
    rig.bar0.poke(NvGspImages::Fwsec::kFuseRegister, 0x2);
    if (c->booter()) rig.bar0.poke(kWpr2Hi, 1);
    rig.gsp->hook = [this](const FakeNvGspRm::Command& command, Bytes& reply, uint32_t& result) {
      const bool answer = rig.rm.handle(command, reply, result);
      if (command.function == 47 && suspends) {
        rig.bar0.poke(G + 0x040, kLibosProcessorSuspended);
        rig.bar0.poke_bits(G2 + 0x388, 1u << 4);   // GA102+: the RISC-V core halts
      }
      return answer;
    };
    gsp_model.on_start = [this](FakeNvGspFalcon&) { events.push_back("fwsec"); };
    sec2_model.on_start = [this](FakeNvGspFalcon& m) {
      char text[64];
      snprintf(text, sizeof(text), "booter %x %x", m.reg(0x040), m.reg(0x044));
      events.push_back(text);
      m.set(0x040, booter_error);
      if (resuming && booter_error == 0) {
        if (c->riscv_ga102()) rig.bar0.poke_bits(G2 + 0x388, 1u << 7, 1u << 4);
        else rig.bar0.poke(G2 + 0x240, 1);
        if (post_init_done) (void)rig.gsp->event(nv_gsp_event_number(rig.version, Event::GspInitDone), {});
      } else if (booter_lowers_wpr2) {
        rig.bar0.poke(kWpr2Hi, 0);
      }
    };
    ctx.chip = c;
    ctx.rpc = &rig.rpc;
    ctx.gsp = &gsp;
    ctx.sec2 = &sec2;
    ctx.bar0 = &rig.bar0;
    ctx.time = &rig.time;
    ctx.allocator = &rig.arena;
    ctx.fwsec = {NvGspImages::view(fwsec.section), &fwsec.descriptor, fwsec.descriptor.version == 2 ? &bl.bl : nullptr};
    ctx.booter_unload = &unload_image.hs;
    ctx.booter_load = &load_image.hs;
    info.internal_client = kIntClient;
    info.internal_device = kIntDevice;
    info.internal_subdevice = kIntSubdevice;
    preserved.order = &rig.rm.order;
  }
  NvGspSuspendInputs suspend_inputs() {
    NvGspSuspendInputs in;
    in.version = rig.version;
    in.wpr_meta = NvGspImages::view(meta);
    in.static_info = &info;
    in.rm_reserved = 2 * kMiB;
    return in;
  }
  bool order_has(const std::vector<std::string>& wanted) const {   // `wanted` appears in order (not necessarily adjacent)
    size_t at = 0;
    for (const std::string& s : rig.rm.order) {
      if (at < wanted.size() && s == wanted[at]) ++at;
    }
    return at == wanted.size();
  }
  size_t index_of(const std::string& what) const {
    for (size_t i = 0; i < rig.rm.order.size(); ++i) {
      if (rig.rm.order[i] == what) return i;
    }
    return SIZE_MAX;
  }
  const drivertest::RmOther* other(uint32_t function, size_t nth = 0) const {
    for (const drivertest::RmOther& o : rig.rm.others) {
      if (o.function == function && nth-- == 0) return &o;
    }
    return nullptr;
  }
  std::vector<const drivertest::RmControl*> controls(uint32_t cmd) const {
    std::vector<const drivertest::RmControl*> out;
    for (const drivertest::RmControl& k : rig.rm.calls) {
      if (k.cmd == cmd) out.push_back(&k);
    }
    return out;
  }
  // DMA memory is what a failed or finished step must give back (host-heap lists keep their capacity until their owner goes).
  uint64_t baseline() const { return live(); }
  uint64_t live() const { return rig.arena.live_device_allocations(); }
};

// --- the message and the waits

void test_unload_message() {
  Power p(0x194, NvGspVersion::R535);
  NvGspUnloadMessage m;
  CHECK(nv_gsp_send_unloading_guest_driver(p.rig.rpc, m) == NvGspRpcStatus::Ok);
  m.pm_transition = true;
  m.new_level = kPowerLevelSuspend;
  CHECK(nv_gsp_send_unloading_guest_driver(p.rig.rpc, m) == NvGspRpcStatus::Ok);
  m.gc6_entering = true;
  CHECK(nv_gsp_send_unloading_guest_driver(p.rig.rpc, m) == NvGspRpcStatus::Ok);
  CHECK(p.other(47, 0) && p.other(47, 0)->payload == Bytes({0, 0, 0, 0, 0, 0, 0, 0}));
  CHECK(p.other(47, 1) && p.other(47, 1)->payload == Bytes({1, 0, 0, 0, 3, 0, 0, 0}));
  CHECK(p.other(47, 2) && p.other(47, 2)->payload == Bytes({1, 1, 0, 0, 3, 0, 0, 0}));
  // A transport error and no reply.
  p.rig.rm.rpc_result[47] = 3;
  CHECK(nv_gsp_send_unloading_guest_driver(p.rig.rpc, m) == NvGspRpcStatus::Transport);
  p.rig.rm.no_reply.insert(47);
  CHECK(nv_gsp_send_unloading_guest_driver(p.rig.rpc, m, 10'000) == NvGspRpcStatus::Timeout);
}

void test_waits() {
  {
    Power p(0x194, NvGspVersion::R535);
    p.rig.time.at(3000, [&] { p.rig.bar0.poke(G + 0x040, kLibosProcessorSuspended); });
    const uint64_t start = p.rig.time.now_us();
    CHECK(nv_gsp_wait_processor_suspended(p.gsp, p.rig.time, kSuspendSuspendedTimeoutUs).ok());
    CHECK(p.rig.time.now_us() - start >= 3000);
    p.rig.bar0.poke(G + 0x040, 0x1234);
    const NvGspPowerResult r = nv_gsp_wait_processor_suspended(p.gsp, p.rig.time, 20'000);
    CHECK(r.status == PS::NotSuspended && r.code == 0x1234 && r.step == PSt::ProcessorSuspended);
    p.rig.bar0.poke(G + 0x040, 0xffffffff);
    CHECK(nv_gsp_wait_processor_suspended(p.gsp, p.rig.time, 20'000).status == PS::DeviceDead);
  }
  {  // The halt is read only once HWCFG2 is readable.
    Power p(0x180, NvGspVersion::R570);
    p.rig.bar0.poke(G + 0x0f4, 0xbadf4100);
    p.rig.bar0.poke(G2 + 0x388, 1u << 4);
    p.rig.time.at(4000, [&] { p.rig.bar0.poke(G + 0x0f4, 0x400); });
    const uint64_t start = p.rig.time.now_us();
    p.rig.time.at(3500, [&] { CHECK_EQ(p.rig.bar0.read_count(G2 + 0x388), 0); });
    CHECK(nv_gsp_wait_riscv_halt(p.gsp, p.rig.time).ok());
    CHECK(p.rig.time.now_us() - start >= 4000);
    p.rig.bar0.poke(G2 + 0x388, 1u << 7);
    const NvGspPowerResult r = nv_gsp_wait_riscv_halt(p.gsp, p.rig.time, 20'000);
    CHECK(r.status == PS::NotHalted && r.step == PSt::RiscvHalt);
    p.rig.bar0.poke(G + 0x0f4, 0);   // never readable
    p.rig.bar0.poke(G2 + 0x388, 1u << 4);
    CHECK(nv_gsp_wait_riscv_halt(p.gsp, p.rig.time, 20'000).status == PS::NotHalted);
    p.rig.bar0.poke(G + 0x0f4, 0xffffffff);
    CHECK(nv_gsp_wait_riscv_halt(p.gsp, p.rig.time, 20'000).status == PS::DeviceDead);
  }
}

// --- the booter teardown

NvGspTeardownInputs teardown_inputs(Power& p, uint64_t sr = 0) {
  NvGspTeardownInputs in;
  in.chip = p.c;
  in.fwsec = p.ctx.fwsec;
  in.booter_unload = &p.unload_image.hs;
  in.sr_meta_address = sr;
  return in;
}

void test_teardown() {
  {  // Driver unload on AD104: FWSEC-SB through the BROM, then booter_unload with 0xff / 0xff, WPR2 down.
    Power p(0x194, NvGspVersion::R570);
    const NvGspPowerResult r = nv_gsp_booter_teardown(teardown_inputs(p), NvGspTeardownMode::Unload, p.gsp, p.sec2, p.rig.bar0, p.rig.arena);
    CHECK(r.ok() && !r.booter_skipped);
    CHECK(p.events == std::vector<std::string>({"fwsec", "booter ff ff"}));
  }
  {  // Turing: FWSEC-SB through the generic bootloader.
    Power p(0x164, NvGspVersion::R535);
    CHECK(nv_gsp_booter_teardown(teardown_inputs(p), NvGspTeardownMode::Unload, p.gsp, p.sec2, p.rig.bar0, p.rig.arena).ok());
    CHECK(p.events == std::vector<std::string>({"fwsec", "booter ff ff"}));
  }
  {  // Suspend: the S/R metadata address in the mailboxes.
    Power p(0x194, NvGspVersion::R570);
    CHECK(nv_gsp_booter_teardown(teardown_inputs(p, 0x0000001234567000ull), NvGspTeardownMode::Suspend, p.gsp, p.sec2, p.rig.bar0, p.rig.arena).ok());
    CHECK(p.events == std::vector<std::string>({"fwsec", "booter 34567000 12"}));
    // Without an address.
    CHECK(nv_gsp_booter_teardown(teardown_inputs(p), NvGspTeardownMode::Suspend, p.gsp, p.sec2, p.rig.bar0, p.rig.arena).status == PS::BadArgument);
  }
  {  // GC6 entry: no FWSEC-SB, 0xdeaddead, WPR2 must stay up.
    Power p(0x194, NvGspVersion::R570);
    p.booter_lowers_wpr2 = false;
    CHECK(nv_gsp_booter_teardown(teardown_inputs(p), NvGspTeardownMode::Gc6, p.gsp, p.sec2, p.rig.bar0, p.rig.arena).ok());
    CHECK(p.events == std::vector<std::string>({"booter deaddead deaddead"}));
    CHECK(p.rig.bar0.writes_to(G + 0x3c0).empty());   // the GSP falcon was not reset
    p.booter_lowers_wpr2 = true;
    const NvGspPowerResult lost = nv_gsp_booter_teardown(teardown_inputs(p), NvGspTeardownMode::Gc6, p.gsp, p.sec2, p.rig.bar0, p.rig.arena);
    CHECK(lost.status == PS::Wpr2Lost && lost.step == PSt::Wpr2);
    // WPR2 already down: booter_unload skipped, still lost.
    const NvGspPowerResult down = nv_gsp_booter_teardown(teardown_inputs(p), NvGspTeardownMode::Gc6, p.gsp, p.sec2, p.rig.bar0, p.rig.arena);
    CHECK(down.status == PS::Wpr2Lost && down.booter_skipped);
  }
  {  // WPR2 already down: booter_unload is skipped.
    Power p(0x194, NvGspVersion::R535);
    p.rig.bar0.poke(kWpr2Hi, 0);
    const NvGspPowerResult r = nv_gsp_booter_teardown(teardown_inputs(p), NvGspTeardownMode::Unload, p.gsp, p.sec2, p.rig.bar0, p.rig.arena);
    CHECK(r.ok() && r.booter_skipped && p.sec2_model.starts == 0 && p.gsp_model.starts == 1);
  }
  {  // FWSEC-SB fails: booter_unload still runs; the SB error is reported.
    Power p(0x194, NvGspVersion::R535);
    p.gsp_model.on_start = [&p](FakeNvGspFalcon&) { p.rig.bar0.poke(kSbScratch, 0xbeef); };
    const NvGspPowerResult r = nv_gsp_booter_teardown(teardown_inputs(p), NvGspTeardownMode::Unload, p.gsp, p.sec2, p.rig.bar0, p.rig.arena);
    CHECK(r.status == PS::Boot && r.step == PSt::FwsecSb && r.boot.status == NvGspBootStatus::FwsecError && r.code == 0xbeef);
    CHECK(p.sec2_model.starts == 1 && p.rig.bar0.peek(kWpr2Hi) == 0);
    // No FWSEC descriptor at all: the same.
    Power q(0x194, NvGspVersion::R535);
    NvGspTeardownInputs in = teardown_inputs(q);
    in.fwsec.descriptor = nullptr;
    const NvGspPowerResult s = nv_gsp_booter_teardown(in, NvGspTeardownMode::Unload, q.gsp, q.sec2, q.rig.bar0, q.rig.arena);
    CHECK(s.step == PSt::FwsecSb && q.sec2_model.starts == 1);
  }
  {  // The booter's error code; WPR2 left up.
    Power p(0x194, NvGspVersion::R535);
    p.booter_error = 0x55;
    p.booter_lowers_wpr2 = false;
    const NvGspPowerResult r = nv_gsp_booter_teardown(teardown_inputs(p), NvGspTeardownMode::Unload, p.gsp, p.sec2, p.rig.bar0, p.rig.arena);
    CHECK(r.status == PS::Boot && r.step == PSt::BooterUnload && r.boot.status == NvGspBootStatus::BooterError && r.boot.code == 0x55);
    // The booter succeeded but WPR2 stayed up.
    p.booter_error = 0;
    p.rig.bar0.poke(kWpr2Hi, 0x77);
    const NvGspPowerResult up = nv_gsp_booter_teardown(teardown_inputs(p), NvGspTeardownMode::Unload, p.gsp, p.sec2, p.rig.bar0, p.rig.arena);
    CHECK(up.status == PS::Wpr2StillSet && up.code == 0x77 && up.step == PSt::Wpr2);
    // No booter_unload image while WPR2 is up.
    NvGspTeardownInputs in = teardown_inputs(p);
    in.booter_unload = nullptr;
    CHECK(nv_gsp_booter_teardown(in, NvGspTeardownMode::Unload, p.gsp, p.sec2, p.rig.bar0, p.rig.arena).status == PS::BadArgument);
    // A dead device.
    p.rig.bar0.poke(kWpr2Hi, 0xffffffff);
    CHECK(nv_gsp_booter_teardown(teardown_inputs(p), NvGspTeardownMode::Unload, p.gsp, p.sec2, p.rig.bar0, p.rig.arena).status == PS::DeviceDead);
    // An FMC chip has no booter.
    NvGspTeardownInputs fmc = teardown_inputs(p);
    fmc.chip = &chip(0x180);
    CHECK(nv_gsp_booter_teardown(fmc, NvGspTeardownMode::Unload, p.gsp, p.sec2, p.rig.bar0, p.rig.arena).status == PS::BadArgument);
  }
}

// --- 15.1

void test_unload() {
  {  // Two clients, freed last first; the message; the teardown.
    Power p(0x194, NvGspVersion::R535);
    NvGspRmClient a(p.rig.rpc), b(p.rig.rpc);
    CHECK(a.create(1, "a").ok() && b.create(2, "b").ok());
    p.rig.rm.clear_logs();
    NvGspRmClient* clients[] = {&a, &b};
    const NvGspPowerResult r = nv_gsp_unload(p.ctx, ArrayView<NvGspRmClient* const>(clients, 2));
    CHECK(r.ok());
    CHECK(p.rig.rm.order == std::vector<std::string>({"free 0x5d1d0000", "free 0xde1d0000", "free 0xc1d00002", "free 0x5d1d0000", "free 0xde1d0000",
                                                       "free 0xc1d00001", "rpc 47"}));
    CHECK(p.rig.rm.frees[2].client == 0xc1d00002 && p.rig.rm.frees[5].client == 0xc1d00001);
    CHECK(p.events == std::vector<std::string>({"fwsec", "booter ff ff"}));
    CHECK(!a.created() && !b.created());
  }
  {  // Best effort: the message fails and GSP never reports "suspended", the teardown still takes WPR2 down.
    Power p(0x194, NvGspVersion::R535);
    p.rig.rm.rpc_result[47] = 1;
    p.suspends = false;
    const NvGspPowerResult r = nv_gsp_unload(p.ctx, ArrayView<NvGspRmClient* const>());
    CHECK(r.status == PS::Rpc && r.step == PSt::UnloadMessage && r.rpc == NvGspRpcStatus::Transport);
    CHECK(p.sec2_model.starts == 1 && p.rig.bar0.peek(kWpr2Hi) == 0);
  }
  {  // A refused free is reported, the rest still runs.
    Power p(0x194, NvGspVersion::R535);
    NvGspRmClient a(p.rig.rpc);
    CHECK(a.create(1, "a").ok());
    p.rig.rm.free_status[kDeviceHandle] = 0x1f;
    NvGspRmClient* clients[] = {&a};
    const NvGspPowerResult r = nv_gsp_unload(p.ctx, ArrayView<NvGspRmClient* const>(clients, 1));
    CHECK(r.status == PS::Rpc && r.step == PSt::FreeObjects && r.rm_status == 0x1f);
    CHECK(p.other(47) != nullptr && p.sec2_model.starts == 1);
  }
  {  // GH100: the RISC-V halt instead of the booter.
    Power p(0x180, NvGspVersion::R570);
    CHECK(nv_gsp_unload(p.ctx, ArrayView<NvGspRmClient* const>()).ok());
    CHECK(p.sec2_model.starts == 0 && p.gsp_model.starts == 0);
    Power q(0x180, NvGspVersion::R570);
    q.suspends = false;
    q.rig.bar0.poke(G + 0x040, 0);
    const NvGspPowerResult r = nv_gsp_unload(q.ctx, ArrayView<NvGspRmClient* const>());
    CHECK(r.status == PS::NotSuspended && r.step == PSt::ProcessorSuspended);
  }
  {  // An incomplete context.
    Power p(0x194, NvGspVersion::R535);
    NvGspPowerContext bad = p.ctx;
    bad.sec2 = nullptr;
    CHECK(nv_gsp_unload(bad, ArrayView<NvGspRmClient* const>()).status == PS::BadArgument);
    CHECK(p.other(47) == nullptr);
  }
}

// --- 8.5.3, 15.2 steps 1 and 2

void test_sizes_and_meta() {
  uint64_t bytes = 0;
  Bytes m535 = wpr_meta(NvGspVersion::R535), m570 = wpr_meta(NvGspVersion::R570, 5);
  CHECK(nv_gsp_sr_buffer_size(NvGspVersion::R535, NvGspImages::view(m535), &bytes) && bytes == 4 * kMiB);
  CHECK(nv_gsp_sr_buffer_size(NvGspVersion::R570, NvGspImages::view(m570), &bytes) && bytes == 5 * kMiB);
  // Not a GspFwWprMeta, short, an empty range, a wrapping sum.
  Bytes bad = m535;
  bad[0] ^= 1;
  CHECK(!nv_gsp_sr_buffer_size(NvGspVersion::R535, NvGspImages::view(bad), &bytes) && bytes == 0);
  CHECK(!nv_gsp_sr_buffer_size(NvGspVersion::R535, ConstByteView(m535.data(), 255), &bytes));
  bad = m535;
  wr64(bad, 0x70, 0x3fe00000);
  CHECK(!nv_gsp_sr_buffer_size(NvGspVersion::R535, NvGspImages::view(bad), &bytes));
  bad = m570;
  wr64(bad, 0xa0, UINT64_MAX);
  CHECK(!nv_gsp_sr_buffer_size(NvGspVersion::R570, NvGspImages::view(bad), &bytes));
  bad = m570;
  wr64(bad, 0x60, 0x3fd00000);
  CHECK(!nv_gsp_sr_buffer_size(NvGspVersion::R570, NvGspImages::view(bad), &bytes));

  // GspFwSRMeta of both revisions, byte by byte.
  for (int v = 0; v < 2; ++v) {
    const NvGspVersion version = v ? NvGspVersion::R570 : NvGspVersion::R535;
    uint8_t out[300];
    memset(out, 0xcc, sizeof(out));
    nv_gsp_fill_sr_meta(version, 0x123456000ull, 0x500000, 0x5, ByteView(out, 256));
    CHECK_EQ(r64(out), 0x8a3bb9e6c6c39d93ull);
    CHECK_EQ(r64(out + 8), 2);
    CHECK_EQ(r64(out + 0x10), 0x123456000ull);
    CHECK_EQ(r64(out + 0x18), 0x500000);
    for (uint32_t i = 0x20; i < 256; ++i) {
      if (v && i >= 0xa0 && i < 0xa4) continue;
      if (out[i] != 0) {
        printf("FAILED: SR meta byte 0x%x = 0x%x\n", i, out[i]);
        ++g_failed;
        break;
      }
    }
    CHECK_EQ(r32(out + 0xa0), v ? 5u : 0u);
    CHECK_EQ(out[256], 0xcc);
  }

  // fwWprLayoutOffset of the 570 static info, recorded into the metadata.
  Bytes reply(r570::GspStaticConfigInfo::kBytes);
  wr64(reply, 0x668, 0x7fe00000);
  wr64(reply, 0x670, 0x7ff00000);
  NvGspFwWprLayout l;
  CHECK(nv_gsp_parse_fw_wpr_layout(NvGspVersion::R570, NvGspImages::view(reply), &l));
  CHECK(l.non_wpr_heap_offset == 0x7fe00000 && l.frts_offset == 0x7ff00000);
  CHECK(!nv_gsp_parse_fw_wpr_layout(NvGspVersion::R535, NvGspImages::view(reply), &l));
  CHECK(!nv_gsp_parse_fw_wpr_layout(NvGspVersion::R570, ConstByteView(reply.data(), 0x677), &l));
  // An FMC chip's sizes-only metadata gets the offsets; the 570 size then works.
  NvGspWprLayout fmc;
  fmc.non_wpr_heap_size = 2 * kMiB;
  fmc.frts_size = kMiB;
  Bytes meta(256);
  nv_gsp_fill_wpr_meta(NvGspVersion::R570, fmc, NvGspWprMetaSources{}, ByteView(meta.data(), meta.size()));
  CHECK(!nv_gsp_sr_buffer_size(NvGspVersion::R570, NvGspImages::view(meta), &bytes));
  nv_gsp_record_fw_wpr_layout(NvGspFwWprLayout{0x7f000000, 0x7ff00000}, ByteView(meta.data(), meta.size()));
  CHECK(nv_gsp_sr_buffer_size(NvGspVersion::R570, NvGspImages::view(meta), &bytes) && bytes == 0x7ff00000 + kMiB - 0x7f000000 - 2 * kMiB);
  CHECK_EQ(get64(ConstByteView(meta.data(), meta.size()), 0x60), 0x7f000000);
  CHECK_EQ(get64(ConstByteView(meta.data(), meta.size()), 0x98), 0x7ff00000);
}

// --- 15.2 535.113.01

void test_suspend_535() {
  Power p(0x164, NvGspVersion::R535);
  const uint64_t base = p.baseline();
  p.rig.rm.clear_logs();
  NvGspSuspendResume sr(p.rig.arena);
  const uint64_t start = p.rig.time.now_us();
  const NvGspPowerResult r = sr.suspend(p.ctx, p.suspend_inputs(), p.preserved);
  CHECK(r.ok());
  CHECK(sr.suspended());
  CHECK(p.rig.time.now_us() - start >= kSuspendDelayUs);
  CHECK(p.rig.rm.order == std::vector<std::string>({"list", "alloc 0xc1d0caf0", "alloc 0xde1d0000", "rpc 4", "control 0x20800ac2", "free 0xcaf00003",
                                                    "rpc 4", "control 0x20800ac3", "free 0xcaf00004", "rpc 4", "control 0x20800ac3", "free 0xcaf00005",
                                                    "rpc 4", "control 0x20800ac3", "free 0xcaf00006", "free 0xde1d0000", "free 0xc1d0caf0", "rpc 47"}));
  // The temporary client has no subdevice; its device shares the client.
  CHECK(p.rig.rm.allocs.size() == 2 && p.rig.rm.allocs[1].class_id == 0x80 && rd32(p.rig.rm.allocs[1].params, 4) == 0xc1d0caf0);
  // The S/R buffer and its metadata.
  CHECK_EQ(sr.sr_bytes(), 4 * kMiB);
  const ConstByteView meta = sr.sr_meta();
  CHECK_EQ(get64(meta, 0), kSrMetaMagic);
  CHECK_EQ(get64(meta, 0x10), sr.sr_radix3_address());
  CHECK_EQ(get64(meta, 0x18), 4 * kMiB);
  // The FBSR buffer: regions 0x2000 + 0x10000 + the heap 1 MiB, then RM-reserved 2 MiB and the VGA workspace 1 MiB.
  const uint64_t sum = 0x2000 + 0x10000 + kMiB;
  CHECK_EQ(sr.fbsr_bytes(), sum + 3 * kMiB);
  const drivertest::RmOther* list = p.other(4, 0);
  CHECK(list != nullptr);
  if (list) {
    CHECK_EQ(rd32(list->payload, 0x00), 0xc1d0caf0);
    CHECK_EQ(rd32(list->payload, 0x04), kDeviceHandle);
    CHECK_EQ(rd32(list->payload, 0x08), kFbsrSysmemHandle);
    CHECK_EQ(rd32(list->payload, 0x0c), 0x81);
    CHECK_EQ(rd32(list->payload, 0x10), nv_gsp_sysmem_list_flags());
    CHECK_EQ(rd64(list->payload, 0x20), sr.fbsr_bytes());
    CHECK_EQ(rd32(list->payload, 0x28), sr.fbsr_bytes() / 4096);
    CHECK_EQ(rd64(list->payload, 0x38), sr.fbsr().page_address(0) >> 12);
    CHECK_EQ(rd64(list->payload, 0x38 + 8 * (sr.fbsr_bytes() / 4096 - 1)), sr.fbsr().page_address(sr.fbsr_bytes() / 4096 - 1) >> 12);
  }
  const drivertest::RmControl* init = p.rig.rm.last_control(0x20800ac2);
  CHECK(init && init->client == kIntClient && init->object == kIntSubdevice);
  if (init) {
    CHECK_EQ(rd32(init->params, 0x00), 4);
    CHECK_EQ(rd32(init->params, 0x04), 3);
    CHECK_EQ(rd32(init->params, 0x08), 0xc1d0caf0);
    CHECK_EQ(rd32(init->params, 0x0c), kFbsrSysmemHandle);
    CHECK_EQ(rd64(init->params, 0x10), sum);
  }
  const auto regions = p.controls(0x20800ac3);
  const uint64_t offsets[3] = {0, 0x2000, 0x12000}, sizes[3] = {0x2000, 0x10000, kMiB}, bases[3] = {0x10000000, 0x10100000, 0x3f800000};
  CHECK(regions.size() == 3);
  for (size_t i = 0; i < regions.size() && i < 3; ++i) {
    CHECK_EQ(rd32(regions[i]->params, 0x00), 4);
    CHECK_EQ(rd32(regions[i]->params, 0x04), 0xc1d0caf0);
    CHECK_EQ(rd32(regions[i]->params, 0x08), 0xcaf00004 + i);
    CHECK_EQ(rd64(regions[i]->params, 0x10), 0);
    CHECK_EQ(rd64(regions[i]->params, 0x18), offsets[i]);
    CHECK_EQ(rd64(regions[i]->params, 0x20), sizes[i]);
    const drivertest::RmOther* vram = p.other(4, i + 1);
    CHECK(vram && rd32(vram->payload, 0x0c) == 0x82 && rd32(vram->payload, 0x18) == 6 && rd32(vram->payload, 0x10) == nv_gsp_vidmem_list_flags());
    CHECK(vram && rd32(vram->payload, 0x28) == sizes[i] / 4096 && rd64(vram->payload, 0x38) == bases[i] >> 12);
    CHECK(vram && rd64(vram->payload, 0x40) == (bases[i] >> 12) + 1);   // every region here is at least two pages
  }
  // The unload with newLevel 3, then FWSEC-SB and booter_unload with the S/R metadata address.
  CHECK(p.other(47) && p.other(47)->payload == Bytes({1, 0, 0, 0, 3, 0, 0, 0}));
  char booter[64];
  snprintf(booter, sizeof(booter), "booter %x %x", uint32_t(sr.sr_meta_address()), uint32_t(sr.sr_meta_address() >> 32));
  CHECK(p.events == std::vector<std::string>({"fwsec", booter}));
  // The radix-3 table describes the S/R buffer.
  CHECK(sr.sr_radix3_address() != 0);
  sr.release();
  CHECK_EQ(p.live(), base);
}

void test_suspend_535_failures() {
  {  // The family unit cannot list its regions: nothing is sent, nothing stays allocated.
    Power p(0x164, NvGspVersion::R535);
    const uint64_t base = p.baseline();
    p.preserved.fail_list = true;
    NvGspSuspendResume sr(p.rig.arena);
    const NvGspPowerResult r = sr.suspend(p.ctx, p.suspend_inputs(), p.preserved);
    CHECK(r.status == PS::Objects && r.step == PSt::FbsrRegions && !sr.suspended());
    CHECK(p.other(47) == nullptr && p.rig.rm.count("alloc") == 0);
    CHECK_EQ(p.live(), base);
  }
  {  // FBSR_INIT refused: the list and the temporary client are freed again.
    Power p(0x164, NvGspVersion::R535);
    const uint64_t base = p.baseline();
    p.rig.rm.clear_logs();
    p.rig.rm.control_status[0x20800ac2] = 0x1f;
    NvGspSuspendResume sr(p.rig.arena);
    const NvGspPowerResult r = sr.suspend(p.ctx, p.suspend_inputs(), p.preserved);
    CHECK(r.status == PS::Rpc && r.step == PSt::FbsrInit && r.rm_status == 0x1f);
    CHECK(p.order_has({"control 0x20800ac2", "free 0xcaf00003", "free 0xde1d0000", "free 0xc1d0caf0"}));
    CHECK(p.rig.rm.count("control 0x20800ac3") == 0 && p.other(47) == nullptr);
    CHECK_EQ(p.live(), base);
  }
  {  // SEND_REGION_INFO refused for the second region.
    Power p(0x164, NvGspVersion::R535);
    const uint64_t base = p.baseline();
    p.rig.rm.clear_logs();
    int calls = 0;
    p.rig.rm.controls[0x20800ac3] = [&](Bytes&) { ++calls; };
    p.rig.gsp->hook = [&p, &calls](const FakeNvGspRm::Command& c, Bytes& reply, uint32_t& result) {
      const bool answer = p.rig.rm.handle(c, reply, result);
      if (c.function == FakeNvGspRm::kControl && rd32(c.payload, 8) == 0x20800ac3 && calls == 2) wr32(reply, 0x0c, 0x40);
      return answer;
    };
    NvGspSuspendResume sr(p.rig.arena);
    const NvGspPowerResult r = sr.suspend(p.ctx, p.suspend_inputs(), p.preserved);
    CHECK(r.status == PS::Rpc && r.step == PSt::FbsrRegions && r.rm_status == 0x40);
    CHECK(p.order_has({"free 0xcaf00005", "free 0xc1d0caf0"}) && p.index_of("free 0xcaf00006") == SIZE_MAX);
    CHECK_EQ(p.live(), base);
  }
  {  // A misaligned region, an empty one.
    Power p(0x164, NvGspVersion::R535);
    const uint64_t base = p.baseline();
    p.preserved.regions = {{0x10000800, 0x1000}};
    NvGspSuspendResume sr(p.rig.arena);
    CHECK(sr.suspend(p.ctx, p.suspend_inputs(), p.preserved).status == PS::BadArgument);
    p.preserved.regions = {{0x10000000, 0}};
    CHECK(sr.suspend(p.ctx, p.suspend_inputs(), p.preserved).status == PS::BadArgument);
    CHECK_EQ(p.live(), base);
  }
  {  // A malformed WPR metadata, a missing static info, a version that is not the engine's, twice in a row.
    Power p(0x164, NvGspVersion::R535);
    NvGspSuspendResume sr(p.rig.arena);
    NvGspSuspendInputs in = p.suspend_inputs();
    Bytes bad = p.meta;
    bad[0] = 0;
    in.wpr_meta = NvGspImages::view(bad);
    NvGspPowerResult r = sr.suspend(p.ctx, in, p.preserved);
    CHECK(r.status == PS::BadArgument && r.step == PSt::SrBuffer);
    in = p.suspend_inputs();
    in.static_info = nullptr;
    CHECK(sr.suspend(p.ctx, in, p.preserved).status == PS::BadArgument);
    in = p.suspend_inputs();
    in.version = NvGspVersion::R570;
    CHECK(sr.suspend(p.ctx, in, p.preserved).status == PS::BadArgument);
    CHECK(sr.suspend(p.ctx, p.suspend_inputs(), p.preserved).ok());
    CHECK(sr.suspend(p.ctx, p.suspend_inputs(), p.preserved).status == PS::BadArgument);
  }
  {  // The unload message fails: the memory is kept for a resume or a reset.
    Power p(0x164, NvGspVersion::R535);
    p.rig.rm.rpc_result[47] = 2;
    NvGspSuspendResume sr(p.rig.arena);
    const NvGspPowerResult r = sr.suspend(p.ctx, p.suspend_inputs(), p.preserved);
    CHECK(r.status == PS::Rpc && r.step == PSt::UnloadMessage && sr.suspended() && sr.sr_bytes() != 0);
    CHECK(p.sec2_model.starts == 0);
    sr.release();
    CHECK(!sr.suspended() && sr.sr_bytes() == 0);
  }
  {  // GSP never suspends.
    Power p(0x164, NvGspVersion::R535);
    p.suspends = false;
    NvGspSuspendResume sr(p.rig.arena);
    const NvGspPowerResult r = sr.suspend(p.ctx, p.suspend_inputs(), p.preserved);
    CHECK(r.status == PS::NotSuspended && r.step == PSt::ProcessorSuspended && p.sec2_model.starts == 0);
  }
  // Out of memory at every allocation: the outcome is a clean failure (or success); before the unload message nothing stays allocated.
  for (uint32_t n = 0; n < 40; ++n) {
    Power p(0x164, NvGspVersion::R535);
    const uint64_t base = p.baseline();
    NvGspSuspendResume sr(p.rig.arena);
    p.rig.arena.fail_after(n);
    const NvGspPowerResult r = sr.suspend(p.ctx, p.suspend_inputs(), p.preserved);
    p.rig.arena.clear_failures();
    // (Objects: the family unit's list ran out of memory.)
    const bool clean = r.ok() || r.status == PS::OutOfMemory || r.status == PS::Objects || (r.status == PS::Rpc && r.rpc == NvGspRpcStatus::OutOfMemory) ||
                       r.status == PS::Boot;
    CHECK(clean);
    if (!clean) printf("  oom %u: %s at %s rpc %s\n", n, nv_gsp_power_status_name(r.status), nv_gsp_power_step_name(r.step), nv_gsp_rpc_status_name(r.rpc));
    if (!r.ok() && !sr.suspended()) CHECK_EQ(p.live(), base);
    sr.release();
    CHECK_EQ(p.live(), base);
  }
}

// --- 15.2 570.144

void test_suspend_570() {
  Power p(0x194, NvGspVersion::R570);
  p.meta = wpr_meta(NvGspVersion::R570, 5);
  const uint64_t base = p.baseline();
  p.rig.rm.clear_logs();
  p.rig.rm.controls[0x801306] = [](Bytes& b) { wr64(b, 0, 0x30000); };
  NvGspSuspendResume sr(p.rig.arena);
  NvGspSuspendInputs in = p.suspend_inputs();
  in.raw_mode_comptag = true;
  const NvGspPowerResult r = sr.suspend(p.ctx, in, p.preserved);
  CHECK(r.ok());
  CHECK(p.rig.rm.order == std::vector<std::string>({"control 0x20800ac3", "control 0x20800a6f", "control 0x801306", "save", "rpc 4", "control 0x20800ac2",
                                                    "free 0xcaf00003", "rpc 47"}));
  const auto toggle = p.controls(0x20800ac3);
  CHECK(toggle.size() == 1 && toggle[0]->client == kIntClient && toggle[0]->object == kIntSubdevice && toggle[0]->params == Bytes({1}));
  const auto raw = p.controls(0x20800a6f);
  CHECK(raw.size() == 1 && raw[0]->params == Bytes({0}));
  const drivertest::RmControl* compbit = p.rig.rm.last_control(0x801306);
  CHECK(compbit && compbit->client == kIntClient && compbit->object == kIntDevice && compbit->params.size() == 0x50);
  // The buffer under RM's internal client and device: heap 1 MiB + RM-reserved 2 MiB + VGA 1 MiB + compbit 0x30000.
  CHECK_EQ(sr.fbsr_bytes(), 4 * kMiB + 0x30000);
  const drivertest::RmOther* list = p.other(4);
  CHECK(list && rd32(list->payload, 0) == kIntClient && rd32(list->payload, 4) == kIntDevice && rd32(list->payload, 8) == kFbsrSysmemHandle);
  const drivertest::RmControl* init = p.rig.rm.last_control(0x20800ac2);
  CHECK(init && init->object == kIntSubdevice && init->params.size() == 0x18);
  if (init) {
    CHECK_EQ(rd32(init->params, 0), kIntClient);
    CHECK_EQ(rd32(init->params, 4), kFbsrSysmemHandle);
    CHECK_EQ(init->params[8], 1);
    CHECK_EQ(rd64(init->params, 0x10), sr.sr_meta_address());
  }
  CHECK(p.rig.rm.frees.size() == 1 && p.rig.rm.frees[0].client == kIntClient);
  // S/R 5 MiB, flags copied from the WPR metadata.
  CHECK_EQ(get64(sr.sr_meta(), 0x18), 5 * kMiB);
  CHECK_EQ(get32(sr.sr_meta(), 0xa0), 5);
  sr.release();
  CHECK_EQ(p.live(), base);
  // A chip outside Ampere and Ada, or no raw mode: no raw-compression call.
  for (int k = 0; k < 2; ++k) {
    Power q(k ? 0x162 : 0x194, NvGspVersion::R570);
    NvGspSuspendResume s(q.rig.arena);
    NvGspSuspendInputs i = q.suspend_inputs();
    i.raw_mode_comptag = k != 0;
    CHECK(s.suspend(q.ctx, i, q.preserved).ok());
    CHECK(q.rig.rm.count("control 0x20800a6f") == 0);
  }
}

void test_suspend_570_failures() {
  {  // The compbit query fails: raw mode and scheduling are turned back on; the objects were never saved.
    Power p(0x194, NvGspVersion::R570);
    const uint64_t base = p.baseline();
    p.rig.rm.clear_logs();
    p.rig.rm.control_status[0x801306] = 0x1f;
    NvGspSuspendResume sr(p.rig.arena);
    NvGspSuspendInputs in = p.suspend_inputs();
    in.raw_mode_comptag = true;
    const NvGspPowerResult r = sr.suspend(p.ctx, in, p.preserved);
    CHECK(r.status == PS::Rpc && r.step == PSt::CompbitStore);
    CHECK(p.rig.rm.order == std::vector<std::string>({"control 0x20800ac3", "control 0x20800a6f", "control 0x801306", "control 0x20800a6f", "control 0x20800ac3"}));
    const auto toggle = p.controls(0x20800ac3);
    const auto raw = p.controls(0x20800a6f);
    CHECK(toggle.size() == 2 && toggle[1]->params == Bytes({0}) && raw.size() == 2 && raw[1]->params == Bytes({1}));
    CHECK(!sr.suspended());
    CHECK_EQ(p.live(), base);
  }
  {  // FBSR_INIT fails after the objects were saved: they are restored.
    Power p(0x194, NvGspVersion::R570);
    const uint64_t base = p.baseline();
    p.rig.rm.clear_logs();
    p.rig.rm.control_status[0x20800ac2] = 0x22;
    NvGspSuspendResume sr(p.rig.arena);
    const NvGspPowerResult r = sr.suspend(p.ctx, p.suspend_inputs(), p.preserved);
    CHECK(r.status == PS::Rpc && r.step == PSt::FbsrInit && r.rm_status == 0x22);
    CHECK(p.order_has({"save", "rpc 4", "control 0x20800ac2", "free 0xcaf00003", "restore", "control 0x20800ac3"}));
    CHECK(p.other(47) == nullptr);
    CHECK_EQ(p.live(), base);
  }
  {  // The objects cannot be saved; scheduling cannot be stopped.
    Power p(0x194, NvGspVersion::R570);
    p.preserved.fail_save = true;
    NvGspSuspendResume sr(p.rig.arena);
    NvGspPowerResult r = sr.suspend(p.ctx, p.suspend_inputs(), p.preserved);
    CHECK(r.status == PS::Objects && r.step == PSt::SaveObjects && p.rig.rm.count("restore") == 0);
    p.rig.rm.control_status[0x20800ac3] = 0x1f;
    r = sr.suspend(p.ctx, p.suspend_inputs(), p.preserved);
    CHECK(r.status == PS::Rpc && r.step == PSt::Scheduling);
  }
}

// --- 15.3

struct Resume {
  NvGspLibos libos;
  NvGspFlushPage flush;
  NvGspEventRouter router;
  NvGspResumeInputs in;
  explicit Resume(Power& p) : libos(p.rig.arena), router(p.rig.version, p.rig.bar0, p.rig.time) {
    if (!libos.allocate() || flush.setup(p.rig.arena, *p.c, p.rig.bar0) != NvGspPrepareStatus::Ok) {
      printf("FAILED: resume setup\n");
      ++g_failed;
    }
    p.rig.rpc.set_event_sink(&router);
    in.libos = &libos;
    in.queues = p.rig.queue.geometry();
    in.flush_page = &flush;
    in.router = &router;
    in.sequencer.gsp = &p.gsp;
    in.sequencer.sec2 = &p.sec2;
    in.sequencer.libos_address = libos.arguments_address();
    in.app_version = 0x5a5a0001;
    in.init_timeout_us = 50'000;
    // GFW boot done (booter chips).
    p.rig.bar0.poke(0x118128, 1);
    p.rig.bar0.poke(0x118234, 0xff);
  }
  ~Resume() {
    libos.release();
    flush.release();
  }
};

void test_resume_booter() {
  for (int v = 0; v < 2; ++v) {
    const NvGspVersion version = v ? NvGspVersion::R570 : NvGspVersion::R535;
    Power p(v ? 0x194 : 0x164, version);
    Resume res(p);
    const uint64_t base = p.baseline();
    NvGspSuspendResume sr(p.rig.arena);
    NvGspSuspendInputs in = p.suspend_inputs();
    in.raw_mode_comptag = true;
    CHECK(sr.suspend(p.ctx, in, p.preserved).ok());
    const uint64_t meta = sr.sr_meta_address();
    p.events.clear();
    p.rig.rm.clear_logs();
    p.resuming = true;
    const size_t flush_writes = p.rig.bar0.writes_to(0x100c10).size();
    const NvGspPowerResult r = sr.resume(p.ctx, res.in, p.preserved);
    CHECK(r.ok());
    if (!r.ok()) printf("  resume: %s at %s\n", nv_gsp_power_status_name(r.status), nv_gsp_power_step_name(r.step));
    char booter[64];
    snprintf(booter, sizeof(booter), "booter %x %x", uint32_t(meta), uint32_t(meta >> 32));
    CHECK(p.events == std::vector<std::string>({booter}));   // no FWSEC-FRTS on resume
    CHECK(res.router.init_done());
    // The GSP got the kept libos page and appVersion; the flush page was programmed again.
    CHECK_EQ(p.rig.bar0.peek(G + 0x040), uint32_t(res.libos.arguments_address()));
    CHECK_EQ(p.rig.bar0.peek(G + 0x080), 0x5a5a0001);
    CHECK(p.rig.bar0.writes_to(0x100c10).size() > flush_writes);
    // GSP_ARGUMENTS_CACHED for resume.
    const ConstByteView args = res.libos.rm_arguments();
    const uint32_t sr_args = v ? r570::GSP_ARGUMENTS_CACHED::kSrInitArguments : r535::GSP_ARGUMENTS_CACHED::kSrInitArguments;
    CHECK_EQ(get32(args, sr_args + 0), 3);
    CHECK_EQ(get32(args, sr_args + 4), v ? 5u : 0u);
    CHECK_EQ(get8(args, sr_args + 8), 1);
    // 570.144: the objects, raw compression and scheduling restored after INIT_DONE, in that order.
    if (v) {
      CHECK(p.rig.rm.order == std::vector<std::string>({"restore", "control 0x20800a6f", "control 0x20800ac3"}));
      CHECK(p.controls(0x20800a6f)[0]->params == Bytes({1}) && p.controls(0x20800ac3)[0]->params == Bytes({0}));
    } else {
      CHECK(p.rig.rm.order.empty());
    }
    // 15.3 step 5: everything of the suspend is freed.
    CHECK(!sr.suspended() && sr.sr_bytes() == 0 && sr.fbsr_bytes() == 0);
    CHECK_EQ(p.live(), base);
    // Not suspended any more.
    CHECK(sr.resume(p.ctx, res.in, p.preserved).status == PS::BadArgument);
  }
}

void test_resume_failures() {
  {  // booter_load reports an error.
    Power p(0x194, NvGspVersion::R535);
    Resume res(p);
    NvGspSuspendResume sr(p.rig.arena);
    CHECK(sr.suspend(p.ctx, p.suspend_inputs(), p.preserved).ok());
    p.resuming = true;
    p.booter_error = 0x77;
    const NvGspPowerResult r = sr.resume(p.ctx, res.in, p.preserved);
    CHECK(r.status == PS::Boot && r.step == PSt::BooterLoad && r.boot.status == NvGspBootStatus::BooterError && r.boot.code == 0x77);
    CHECK(sr.suspended());   // kept: a retry or a reset follows
    // No INIT_DONE.
    p.booter_error = 0;
    p.post_init_done = false;
    const NvGspPowerResult t = sr.resume(p.ctx, res.in, p.preserved);
    CHECK(t.status == PS::InitDone && t.init.status == NvGspPostInitStatus::Timeout);
    // GSP-RM never starts.
    p.resuming = false;
    p.rig.bar0.poke(G2 + 0x388, 0);
    const NvGspPowerResult s = sr.resume(p.ctx, res.in, p.preserved);
    CHECK(s.status == PS::Boot && s.step == PSt::StartRm && s.boot.status == NvGspBootStatus::NotActive);
    // The GFW boot never completes.
    p.rig.bar0.poke(0x118234, 0x10);
    const NvGspPowerResult g = sr.resume(p.ctx, res.in, p.preserved);
    CHECK(g.status == PS::Prepare && g.step == PSt::GfwBoot && g.prepare == NvGspPrepareStatus::Timeout);
    // Missing inputs.
    NvGspResumeInputs bad = res.in;
    bad.flush_page = nullptr;
    CHECK(sr.resume(p.ctx, bad, p.preserved).status == PS::BadArgument);
    bad = res.in;
    bad.router = nullptr;
    CHECK(sr.resume(p.ctx, bad, p.preserved).status == PS::BadArgument);
    p.rig.bar0.poke(0x118234, 0xff);
    bad = res.in;
    bad.queues = NvGspQueueGeometry{};
    CHECK(sr.resume(p.ctx, bad, p.preserved).step == PSt::RmArguments);
    NvGspPowerContext no_booter = p.ctx;
    no_booter.booter_load = nullptr;
    CHECK(sr.resume(no_booter, res.in, p.preserved).step == PSt::BooterLoad);
  }
  {  // 570.144: the objects cannot be restored.
    Power p(0x194, NvGspVersion::R570);
    Resume res(p);
    NvGspSuspendResume sr(p.rig.arena);
    CHECK(sr.suspend(p.ctx, p.suspend_inputs(), p.preserved).ok());
    p.resuming = true;
    p.preserved.fail_restore = true;
    const NvGspPowerResult r = sr.resume(p.ctx, res.in, p.preserved);
    CHECK(r.status == PS::Objects && r.step == PSt::RestoreObjects);
  }
}

// --- FSP chips and the GB20x BAR firewall

void test_firewall() {
  drivertest::FakeDriverTime time;
  RegisterModel pci("pci", 0x1000);
  pci.poke(0, 0xffffffff);
  pci.poke(kPcfgVsecDebugSec2, kBarFirewallEngage | 0x5);
  time.at(2000, [&] { pci.poke(0, 0x2b8510de); });
  time.at(9000, [&] { pci.poke(kPcfgVsecDebugSec2, 0x5); });
  CHECK(nv_gsp_wait_bar_firewall(pci, time).ok());
  CHECK(time.now_us() >= 9000);
  // The device answers before the firewall poll reads the register.
  pci.poke(kPcfgVsecDebugSec2, kBarFirewallEngage);
  const NvGspPowerResult r = nv_gsp_wait_bar_firewall(pci, time, 50'000);
  CHECK(r.status == PS::Firewall && r.code == kBarFirewallEngage && r.step == PSt::BarFirewall);
  pci.poke(0, 0xffffffff);
  CHECK(nv_gsp_wait_bar_firewall(pci, time, 50'000).code == 0xffffffff);
}

struct FmcGpu {
  Power p{0x1b2, NvGspVersion::R570};
  FakeNvGspFsp fsp{p.rig.bar0};
  Bytes image = NvGspImages::fill(3000, 0x41), hash = NvGspImages::fill(48, 0x42), key = NvGspImages::fill(97, 0x43), sig = NvGspImages::fill(96, 0x44);
  NvGspFmcImage fmc;
  NvGspFspBoot boot;
  Bytes cot;
  RegisterModel pci{"pci", 0x1000};
  FmcGpu() {
    fmc.cot_version = 2;
    fmc.image = NvGspImages::view(image);
    fmc.hash = NvGspImages::view(hash);
    fmc.public_key = NvGspImages::view(key);
    fmc.signature = NvGspImages::view(sig);
    p.rig.bar0.poke(0xad00bc, 0xff);
    p.rig.bar0.poke(G + 0x0f4, 0x400);
    fsp.handler = [this](const Bytes& m) {
      cot = m;
      if (p.resuming) {
        // The FMC took the S/R descriptor: GSP-RM resumes.
        p.rig.bar0.poke(G + 0x040, 0);
        p.rig.bar0.poke(G2 + 0x388, 1u << 7);
        if (p.post_init_done) (void)p.rig.gsp->event(nv_gsp_event_number(p.rig.version, Event::GspInitDone), {});
      }
      return FakeNvGspFsp::response(0x14, 0);
    };
    pci.poke(0, 0x2b8510de);
  }
};

void test_fmc_suspend_resume() {
  FmcGpu f;
  Power& p = f.p;
  NvGspWprLayout layout;
  layout.host_placed = false;
  layout.non_wpr_heap_size = 2 * kMiB + 128 * kKiB;
  layout.frts_size = kMiB;
  CHECK(f.boot.boot(*p.c, f.fmc, layout, 0x5550000, 0x6660000, p.gsp, p.rig.bar0, p.rig.time, p.rig.arena).ok());
  // The FMC's offsets recorded in the sizes-only metadata.
  nv_gsp_fill_wpr_meta(NvGspVersion::R570, layout, NvGspWprMetaSources{}, ByteView(p.meta.data(), p.meta.size()));
  nv_gsp_record_fw_wpr_layout(NvGspFwWprLayout{0x3f700000, 0x3fd00000}, ByteView(p.meta.data(), p.meta.size()));
  Resume res(p);
  res.in.fsp_boot = &f.boot;
  res.in.fmc = &f.fmc;
  NvGspSuspendResume sr(p.rig.arena);
  p.rig.rm.clear_logs();
  CHECK(sr.suspend(p.ctx, p.suspend_inputs(), p.preserved).ok());
  CHECK_EQ(sr.sr_bytes(), 0x3fd00000 + kMiB - (0x3f700000 + 2 * kMiB + 128 * kKiB));
  CHECK(p.order_has({"control 0x20800ac3", "control 0x801306", "save", "rpc 4", "control 0x20800ac2", "free 0xcaf00003", "rpc 47"}));
  CHECK(p.sec2_model.starts == 0 && p.gsp_model.starts == 0);
  // Resume: the BAR firewall first.
  p.resuming = true;
  NvGspPowerResult r = sr.resume(p.ctx, res.in, p.preserved);
  CHECK(r.status == PS::BadArgument && r.step == PSt::BarFirewall);
  res.in.pci_config = &f.pci;
  f.pci.poke(kPcfgVsecDebugSec2, kBarFirewallEngage);
  p.rig.time.at(p.rig.time.now_us() + 5000, [&f] { f.pci.poke(kPcfgVsecDebugSec2, 0); });
  NvGspResumeInputs no_fsp = res.in;
  no_fsp.fsp_boot = nullptr;
  r = sr.resume(p.ctx, no_fsp, p.preserved);
  CHECK(r.status == PS::BadArgument && r.step == PSt::FspResume);
  CHECK(f.pci.read_count(kPcfgVsecDebugSec2) > 1);
  const uint64_t meta = sr.sr_meta_address();
  r = sr.resume(p.ctx, res.in, p.preserved);
  CHECK(r.ok());
  if (!r.ok()) printf("  fmc resume: %s at %s\n", nv_gsp_power_status_name(r.status), nv_gsp_power_step_name(r.step));
  // The COT message again: FRTS fields 0, the boot parameters with the S/R metadata.
  CHECK(f.cot.size() == 868);
  if (f.cot.size() == 868) {
    const uint8_t* d = f.cot.data() + 8;
    CHECK_EQ(r64(d + 0x18), 0);
    CHECK_EQ(r32(d + 0x20), 0);
  }
  const uint8_t* params = f.boot.boot_params().data();
  CHECK_EQ(r32(params + 0x08), kGspDmaTargetCoherentSystem);
  CHECK_EQ(r32(params + 0x0c), 256);
  CHECK_EQ(r64(params + 0x10), meta);
  CHECK_EQ(r64(params + 0x30), 0x6660000);
  CHECK(res.router.init_done() && !sr.suspended());
  CHECK(p.order_has({"restore", "control 0x20800ac3"}));
  // The FSP refuses: reported.
  CHECK(sr.suspend(p.ctx, p.suspend_inputs(), p.preserved).ok());
  f.fsp.handler = [](const Bytes&) { return FakeNvGspFsp::response(0x14, 0x9); };
  r = sr.resume(p.ctx, res.in, p.preserved);
  CHECK(r.status == PS::Fsp && r.step == PSt::FspResume && r.fsp.status == NvGspFspStatus::FspError && r.fsp.code == 0x9);
  sr.release();
  f.boot.release();
}

// --- GCx readiness

void test_gcx() {
  Power p(0x194, NvGspVersion::R570);
  p.rig.rm.controls[0x2080a7d7] = [](Bytes& b) {
    b[0] = 1;
    b[1] = 0;
  };
  NvGspGcxReadiness g;
  CHECK(nv_gsp_gcx_entry_prerequisite(p.rig.rpc, NvGspInternal{kIntClient, kIntSubdevice}, &g).ok());
  CHECK(g.gc6 && !g.gcoff);
  const drivertest::RmControl* k = p.rig.rm.last_control(0x2080a7d7);
  CHECK(k && k->client == kIntClient && k->object == kIntSubdevice && k->params.size() == 2);
  p.rig.rm.control_status[0x2080a7d7] = 0x56;
  CHECK(nv_gsp_gcx_entry_prerequisite(p.rig.rpc, NvGspInternal{kIntClient, kIntSubdevice}, &g).status == NvGspRpcStatus::RmInvalid);
  Power q(0x194, NvGspVersion::R535);
  CHECK(nv_gsp_gcx_entry_prerequisite(q.rig.rpc, NvGspInternal{kIntClient, kIntSubdevice}, &g).status == NvGspRpcStatus::NotInVersion);
  CHECK(q.rig.rm.calls.empty());
}

// --- 15.4

void test_channel_errors() {
  Power p(0x194, NvGspVersion::R570);
  NvGspRmClient client(p.rig.rpc);
  CHECK(client.create(1, "chan").ok());
  // Two channels with an engine object each, and one more object under the first.
  CHECK(client.alloc(kDeviceHandle, 0xf1f00001, 0xc96f, ConstByteView()).ok());
  CHECK(client.alloc(0xf1f00001, 0x97000001, 0xc797, ConstByteView()).ok());
  CHECK(client.alloc(0x97000001, 0x97100001, 0x1234, ConstByteView()).ok());
  CHECK(client.alloc(kDeviceHandle, 0xf1f00002, 0xc96f, ConstByteView()).ok());
  CHECK(client.alloc(0xf1f00002, 0x97000002, 0xc7b5, ConstByteView()).ok());
  NvGspChannelTable table(p.rig.arena);
  CHECK(table.add(0xf1f00001, kNv2080Gr0, 1));
  CHECK(table.add(0xf1f00002, kNv2080Copy0 + 1, 1));   // the same chid on another engine
  CHECK(!table.add(0xf1f00001, kNv2080Gr0, 7));         // the handle again
  CHECK(!table.add(0xf1f00009, kNv2080Gr0, 1));         // the pair again
  CHECK(!table.add(0, kNv2080Gr0, 9));
  CHECK_EQ(table.count(), 2);
  // RC_TRIGGERED on the copy engine's channel.
  NvGspRcTriggered rc;
  rc.engine_type = kNv2080Copy0 + 1;
  rc.chid = 1;
  uint32_t handle = 0;
  CHECK(table.mark_dead(rc, &handle) && handle == 0xf1f00002);
  CHECK(table.dead(0xf1f00002) && !table.dead(0xf1f00001) && table.dead_count() == 1);
  rc.chid = 5;
  CHECK(!table.mark_dead(rc, &handle) && handle == 0 && table.unmatched() == 1);
  // Freed with its engine object first; the owner hears of it.
  p.rig.rm.clear_logs();
  std::vector<uint32_t> freed;
  CHECK(table.free_dead(client, [&](uint32_t h) { freed.push_back(h); }).ok());
  CHECK(p.rig.rm.order == std::vector<std::string>({"free 0x97000002", "free 0xf1f00002"}));
  CHECK(freed == std::vector<uint32_t>({0xf1f00002}) && table.count() == 1 && table.dead_count() == 0);
  CHECK(!client.tracks(0xf1f00002) && !client.tracks(0x97000002) && client.tracks(0x97100001));
  // RM refuses the channel's free: it stays dead; a later call frees it.
  rc.engine_type = kNv2080Gr0;
  rc.chid = 1;
  CHECK(table.mark_dead(rc, &handle) && handle == 0xf1f00001);
  p.rig.rm.clear_logs();
  p.rig.rm.free_status[0xf1f00001] = 0x1f;
  freed.clear();
  const NvGspRmResult refused = table.free_dead(client, [&](uint32_t h) { freed.push_back(h); });
  CHECK(!refused.ok() && refused.rm_status == 0x1f && freed.empty());
  CHECK(p.rig.rm.order == std::vector<std::string>({"free 0x97100001", "free 0x97000001", "free 0xf1f00001"}));
  CHECK(table.dead(0xf1f00001) && client.tracks(0xf1f00001) && !client.tracks(0x97000001));
  p.rig.rm.free_status.clear();
  CHECK(table.free_dead(client, [&](uint32_t h) { freed.push_back(h); }).ok());
  CHECK(freed == std::vector<uint32_t>({0xf1f00001}) && table.count() == 0);
  // A child RM refuses stops the tree there.
  CHECK(client.alloc(kDeviceHandle, 0xf1f00003, 0xc96f, ConstByteView()).ok());
  CHECK(client.alloc(0xf1f00003, 0x97000003, 0xc797, ConstByteView()).ok());
  p.rig.rm.free_status[0x97000003] = 0x1f;
  CHECK(!client.free_tree(0xf1f00003).ok() && client.tracks(0xf1f00003));
  CHECK(client.free_tree(0).status == NvGspRpcStatus::InvalidArgument);
  // remove() for a channel freed by its owner.
  CHECK(table.add(0xf1f00003, kNv2080Gr0, 3) && table.remove(0xf1f00003) && !table.remove(0xf1f00003));
  // A full table.
  NvGspChannelTable full(p.rig.arena);
  for (uint32_t i = 0; i < NvGspChannelTable::kMaxEntries; ++i) CHECK(full.add(0x100 + i, 1, i));
  CHECK(!full.add(0x10000, 2, 0));
  // Out of memory while adding.
  NvGspChannelTable oom(p.rig.arena);
  p.rig.arena.fail_after(0);
  CHECK(!oom.add(0x1, 1, 1));
  p.rig.arena.clear_failures();
  CHECK(oom.add(0x1, 1, 1));
}

void test_names() {
  for (uint32_t s = 0; s <= static_cast<uint32_t>(PS::DeviceDead); ++s) CHECK(strcmp(nv_gsp_power_status_name(static_cast<PS>(s)), "unknown") != 0);
  for (uint32_t s = 0; s <= static_cast<uint32_t>(PSt::RestoreObjects); ++s) CHECK(strcmp(nv_gsp_power_step_name(static_cast<PSt>(s)), "unknown") != 0);
}

}  // namespace

int main() {
  test_unload_message();
  test_waits();
  test_teardown();
  test_unload();
  test_sizes_and_meta();
  test_suspend_535();
  test_suspend_535_failures();
  test_suspend_570();
  test_suspend_570_failures();
  test_resume_booter();
  test_resume_failures();
  test_firewall();
  test_fmc_suspend_resume();
  test_gcx();
  test_channel_errors();
  test_names();
  if (g_failed) {
    printf("NvGspPowerTest: %d failed\n", g_failed);
    return 1;
  }
  printf("NvGspPowerTest: all passed\n");
  return 0;
}
