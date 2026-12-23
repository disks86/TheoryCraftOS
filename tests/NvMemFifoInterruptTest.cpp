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

// NV04-NV4x and NV50-family PFIFO interrupts against docs/Hardware/Nvidia/MemoryAndFifo.md 14.1-14.3 on BAR0 register models, as exact
// write sequences: CACHE_ERROR with the fence method handed to NvMemFifoSoftwareFence, SET_OBJECT on a software object (the engine
// nibble), unhandled methods, both CACHE1 locations and channel masks; DMA_PUSHER on NV17 and the three NV50 recoveries; SEMAPHORE;
// the G84 non-stall bit and the GT215 NRHOST register; the NV50 BAR fault with the VM trap; bits that are not understood (masked);
// disabled bits; a dead GPU; the PFIFO pause and resume with HASH_BUSY and HASH_FAILED; the NV40 engine-context switch.
#include <string>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeNvMemFifoCheck.hpp"
#include "RegisterModel.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoFence.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoInterrupt.hpp"

using namespace hardware::nv_memfifo;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;
using W = NvMemFifoWait;

namespace {

struct Objects final : INvMemFifoSoftwareObjects {
  NvMemFifoSoftwareFence fence;
  uint32_t software_handle = 0x006e;
  int binds = 0;
  int methods = 0;
  uint32_t last_channel = 0, last_subchannel = 0, last_method = 0, last_data = 0;
  bool bind_object(uint32_t channel, uint32_t subchannel, uint32_t handle) override {
    ++binds;
    last_channel = channel;
    last_subchannel = subchannel;
    last_data = handle;
    return handle == software_handle;
  }
  bool method(uint32_t channel, uint32_t subchannel, uint32_t method, uint32_t data) override {
    ++methods;
    last_channel = channel;
    last_subchannel = subchannel;
    last_method = method;
    last_data = data;
    return fence.method(method, data);
  }
};

// PFIFO as the handler finds it: every interrupt enabled, caches on, the DMA pusher running.
void pfifo(RegisterModel& m) {
  m.poke(kNvmfPfifoIntrEnable, 0xffffffffu);
  m.poke(kNvmfPfifoCaches, 1);
  m.poke(kNvmfCache1DmaPush, 1);
}

void cache_error_nv04() {
  RegisterModel bar0("nv04", 0x1000000);
  pfifo(bar0);
  bar0.poke(kNvmfPfifoIntr, kNvmfIntrCacheError);
  bar0.poke(kNvmfCache1Push1, 0x103);            // channel 3, DMA flag bit 8
  bar0.poke(kNvmfCache1Get, 0x10);               // entry 4
  bar0.poke(0x003800 + 32, (1u << 13) | 0x150);  // subchannel 1, the fence method
  bar0.poke(0x003804 + 32, 0x55);
  Objects objects;
  NvMemFifoPfifoReport r;
  CHECK(nvmf_nv04_pfifo_intr(nvmftest::chip(0x04), bar0, &objects, &r));
  CHECK(r.status == 1 && r.handled == 1 && r.masked == 0 && r.cache_error && r.cache.handled);
  CHECK(r.cache.channel == 3 && r.cache.subchannel == 1 && r.cache.method == 0x150 && r.cache.data == 0x55 && r.cache.get == 0x10);
  CHECK(objects.fence.current() == 0x55 && objects.methods == 1 && objects.binds == 0);
  CHECK(bar0.wrote_exactly({{kNvmfPfifoCaches, 0},
                            {kNvmfCache1DmaPush, 0},
                            {kNvmfPfifoIntr, 1},
                            {kNvmfCache1Push0, 0},
                            {kNvmfCache1Get, 0x14},
                            {kNvmfCache1Push0, 1},
                            {kNvmfCache1Hash, 0},
                            {kNvmfCache1DmaPush, 1},
                            {kNvmfCache1Pull0, 1},
                            {kNvmfPfifoCaches, 1}}));
  // The same with no software objects: reported, discarded, the same recovery.
  RegisterModel bare("bare", 0x1000000);
  pfifo(bare);
  bare.poke(kNvmfPfifoIntr, kNvmfIntrCacheError);
  bare.poke(0x003800, 0x1234);
  CHECK(nvmf_nv04_pfifo_intr(nvmftest::chip(0x10), bare, nullptr, &r));
  CHECK(r.cache_error && !r.cache.handled && r.cache.method == 0x1234 && r.cache.subchannel == 0 && bare.write_count() == 10);
}

void cache_error_nv40() {
  RegisterModel bar0("nv40", 0x1000000);
  pfifo(bar0);
  bar0.poke(kNvmfPfifoIntr, kNvmfIntrCacheError);
  bar0.poke(kNvmfCache1Push1, 0x1003f);          // NV4x DMA flag bit 16; channel [4:0] = 0x1f
  bar0.poke(kNvmfCache1Get, 0x7fc);              // entry 0x1ff
  bar0.poke(kNvmfCache1Engine, 0x55555555);
  bar0.poke(0x090000 + 8 * 0x1ff, 5u << 13);     // SET_OBJECT on subchannel 5
  bar0.poke(0x090004 + 8 * 0x1ff, 0x006e);
  Objects objects;
  NvMemFifoPfifoReport r;
  CHECK(nvmf_nv04_pfifo_intr(nvmftest::chip(0x40), bar0, &objects, &r));
  CHECK(r.cache.handled && r.cache.channel == 0x1f && r.cache.subchannel == 5 && objects.binds == 1 && objects.last_data == 0x006e);
  CHECK(bar0.wrote_in_order({{kNvmfCache1Engine, 0x55055555}, {kNvmfCache1DmaPush, 0}, {kNvmfCache1Get, 0x800}}));
  // A handle that is not a software object: the engine nibble stays.
  RegisterModel other("other", 0x1000000);
  pfifo(other);
  other.poke(kNvmfPfifoIntr, kNvmfIntrCacheError);
  other.poke(kNvmfCache1Engine, 0x55555555);
  other.poke(0x090000, 2u << 13);
  other.poke(0x090004, 0xbeef);
  CHECK(nvmf_nv04_pfifo_intr(nvmftest::chip(0x44), other, &objects, &r));
  CHECK(!r.cache.handled && other.writes_to(kNvmfCache1Engine).empty());
}

void dma_pusher() {
  RegisterModel bar0("nv17", 0x1000000);
  pfifo(bar0);
  bar0.poke(kNvmfPfifoIntr, kNvmfIntrDmaPusher);
  bar0.poke(kNvmfCache1Push1, 0x107);
  bar0.poke(kNvmfCache1DmaState, 0x80000000u);   // [31:29] = 4 INVALID_CMD
  bar0.poke(kNvmfCache1DmaGet, 0x100);
  bar0.poke(kNvmfCache1DmaPut, 0x200);
  NvMemFifoPfifoReport r;
  CHECK(nvmf_nv04_pfifo_intr(nvmftest::chip(0x17), bar0, nullptr, &r));
  CHECK(r.dma_pusher && r.pusher.error == NvMemFifoDmaPusherError::InvalidCommand && r.pusher.channel == 7 && r.pusher.get == 0x100 &&
        r.pusher.put == 0x200);
  CHECK(std::string(nvmf_dma_pusher_error_name(r.pusher.error)) == "INVALID_CMD");
  CHECK(bar0.wrote_exactly({{kNvmfPfifoCaches, 0},
                            {kNvmfCache1DmaGet, 0x200},
                            {kNvmfCache1DmaState, 0},
                            {kNvmfCache1DmaPush, 1},
                            {kNvmfPfifoIntr, kNvmfIntrDmaPusher},
                            {kNvmfPfifoCaches, 1}}));
  // GET already at PUT: nothing to skip.
  RegisterModel at("at", 0x1000000);
  pfifo(at);
  at.poke(kNvmfPfifoIntr, kNvmfIntrDmaPusher);
  CHECK(nvmf_nv04_pfifo_intr(nvmftest::chip(0x17), at, nullptr, &r) && at.writes_to(kNvmfCache1DmaGet).empty());

  // NV50: the pushbuffer pointers differ (HO only).
  RegisterModel nv50("nv50", 0x1000000);
  pfifo(nv50);
  nv50.poke(kNvmfPfifoIntr, kNvmfIntrDmaPusher);
  nv50.poke(kNvmfCache1DmaState, 0xc0000000u);    // 6 MEM_FAULT
  nv50.poke(0x003320, 0x12);
  nv50.poke(0x003330, 9);
  CHECK(nvmf_nv04_pfifo_intr(nvmftest::chip(0x50), nv50, nullptr, &r));
  CHECK(r.pusher.error == NvMemFifoDmaPusherError::MemFault && !r.pusher.skipped_ib && r.pusher.ho_put == 0x12);
  CHECK(nv50.wrote_exactly({{0x003364, 0},
                            {kNvmfCache1DmaGet, 0},
                            {0x003328, 0x12},
                            {kNvmfCache1DmaState, 0},
                            {kNvmfCache1DmaPush, 1},
                            {kNvmfPfifoIntr, kNvmfIntrDmaPusher}}));
  // Only the GPFIFO pointers differ: IB_GET = IB_PUT.
  RegisterModel ib("ib", 0x1000000);
  pfifo(ib);
  ib.poke(kNvmfPfifoIntr, kNvmfIntrDmaPusher);
  ib.poke(kNvmfCache1DmaState, 0xa0000000u);      // 5 IB_EMPTY
  ib.poke(0x003330, 9);
  ib.poke(0x003334, 4);
  CHECK(nvmf_nv04_pfifo_intr(nvmftest::chip(0x84), ib, nullptr, &r));
  CHECK(r.pusher.skipped_ib && r.pusher.error == NvMemFifoDmaPusherError::IbEmpty && r.pusher.ib_get == 4 && r.pusher.ib_put == 9);
  CHECK(ib.wrote_exactly({{0x003364, 0}, {0x003334, 9}, {kNvmfCache1DmaState, 0}, {kNvmfCache1DmaPush, 1}, {kNvmfPfifoIntr, kNvmfIntrDmaPusher}}));
  // Everything equal: no pointer moves.
  RegisterModel same("same", 0x1000000);
  pfifo(same);
  same.poke(kNvmfPfifoIntr, kNvmfIntrDmaPusher);
  CHECK(nvmf_nv04_pfifo_intr(nvmftest::chip(0x84), same, nullptr, &r) && same.write_count() == 4 && !r.pusher.skipped_ib);
}

void semaphore_and_others() {
  RegisterModel bar0("sem", 0x1000000);
  pfifo(bar0);
  bar0.poke(kNvmfPfifoIntr, kNvmfIntrSemaphore);
  bar0.poke(kNvmfCache1Push1, 0x102);
  bar0.poke(kNvmfCache1Get, 0x20);
  NvMemFifoPfifoReport r;
  CHECK(nvmf_nv04_pfifo_intr(nvmftest::chip(0x30), bar0, nullptr, &r));
  CHECK(r.semaphore && r.semaphore_channel == 2 && r.handled == kNvmfIntrSemaphore);
  CHECK(bar0.wrote_exactly({{kNvmfPfifoCaches, 0},
                            {kNvmfCache1Semaphore, 1},
                            {kNvmfCache1Get, 0x24},
                            {kNvmfCache1Pull0, 1},
                            {kNvmfPfifoIntr, kNvmfIntrSemaphore},
                            {kNvmfPfifoCaches, 1}}));
  // NV10 has no semaphore state: not understood, masked. RUNOUT (bit 4) the same.
  RegisterModel nv10("nv10", 0x1000000);
  pfifo(nv10);
  nv10.poke(kNvmfPfifoIntr, kNvmfIntrSemaphore | 0x10);
  CHECK(nvmf_nv04_pfifo_intr(nvmftest::chip(0x10), nv10, nullptr, &r));
  CHECK(r.masked == (kNvmfIntrSemaphore | 0x10) && r.handled == 0);
  CHECK(nv10.wrote_exactly({{kNvmfPfifoCaches, 0},
                            {kNvmfPfifoIntr, kNvmfIntrSemaphore | 0x10},
                            {kNvmfPfifoIntrEnable, ~(kNvmfIntrSemaphore | 0x10)},
                            {kNvmfPfifoCaches, 1}}));
  CHECK(std::string(nvmf_pfifo_intr_name(nvmftest::chip(0x10), 4)) == "RUNOUT" && nvmf_pfifo_intr_name(nvmftest::chip(0x10), 5) == nullptr);
  CHECK(std::string(nvmf_pfifo_intr_name(nvmftest::chip(0x84), 4)) == "BAR_FAULT");
  // Disabled bits are ignored; nothing pending writes nothing.
  RegisterModel off("off", 0x1000000);
  pfifo(off);
  off.poke(kNvmfPfifoIntr, kNvmfIntrDmaPusher);
  off.poke(kNvmfPfifoIntrEnable, kNvmfIntrCacheError);
  CHECK(nvmf_nv04_pfifo_intr(nvmftest::chip(0x17), off, nullptr, &r) && r.status == 0 && off.write_count() == 0);
  // A dead GPU.
  RegisterModel dead("dead", 0x1000000);
  pfifo(dead);
  dead.set_dead(true);
  CHECK(nvmf_nv04_pfifo_intr(nvmftest::chip(0x17), dead, nullptr, &r) && r.device_gone && dead.write_count() == 0);
  // Not a PFIFO of this kind.
  CHECK(!nvmf_nv04_pfifo_intr(nvmftest::chip(0xc0), dead, nullptr, &r));
}

void nv50_bits() {
  // G84: the non-stall bit is acknowledged and reported; NV50 has none, so it is masked there.
  RegisterModel g84("g84", 0x1000000);
  pfifo(g84);
  g84.poke(kNvmfPfifoIntr, kNvmfIntrNonStall);
  NvMemFifoPfifoReport r;
  CHECK(nvmf_nv04_pfifo_intr(nvmftest::chip(0x84), g84, nullptr, &r));
  CHECK(r.non_stall && g84.wrote_exactly({{kNvmfPfifoIntr, kNvmfIntrNonStall}}));
  RegisterModel nv50("nv50", 0x1000000);
  pfifo(nv50);
  nv50.poke(kNvmfPfifoIntr, kNvmfIntrNonStall);
  CHECK(nvmf_nv04_pfifo_intr(nvmftest::chip(0x50), nv50, nullptr, &r) && !r.non_stall && r.masked == kNvmfIntrNonStall);

  // The BAR fault reads the VM trap.
  const uint32_t trap[6] = {0x0136, 0x10, 0, 0x2000, 0, 0x100};
  RegisterModel bar("bar", 0x1000000);
  pfifo(bar);
  bar.poke(kNvmfPfifoIntr, kNvmfIntrBarFault);
  bar.define(kNvmfNv50VmTrap).on_write([&](uint64_t v) {
    if ((v & 0x80000000u) == 0 && (v >> 24) < 6) bar.poke(kNvmfNv50VmTrapData, trap[v >> 24]);
  });
  bar.poke(kNvmfNv50VmTrap, 0x80000007u);
  CHECK(nvmf_nv04_pfifo_intr(nvmftest::chip(0x86), bar, nullptr, &r));
  CHECK(r.bar_fault && r.vm_trap && r.trap.instance == 0x10000 && r.trap.address == 0x2000 && r.trap.read && r.handled == kNvmfIntrBarFault);
  CHECK(std::string(r.trap.engine_name) == "BAR" && std::string(r.trap.client_name) == "IN");
  CHECK(bar.wrote_in_order({{kNvmfNv50VmTrap, 0x80000007u}, {kNvmfPfifoIntr, kNvmfIntrBarFault}}));
  // No trap pending: still acknowledged.
  RegisterModel quiet("quiet", 0x1000000);
  pfifo(quiet);
  quiet.poke(kNvmfPfifoIntr, kNvmfIntrBarFault);
  CHECK(nvmf_nv04_pfifo_intr(nvmftest::chip(0x50), quiet, nullptr, &r) && r.bar_fault && !r.vm_trap);
  CHECK(quiet.wrote_exactly({{kNvmfPfifoIntr, kNvmfIntrBarFault}}));

  // GT215+: NRHOST.
  RegisterModel nr("nr", 0x1000000);
  CHECK(!nvmf_gt215_nonstall_intr(nvmftest::chip(0xa3), nr));
  nr.poke(0x002104, kNvmfIntrNonStall);
  CHECK(!nvmf_gt215_nonstall_intr(nvmftest::chip(0xa3), nr));   // not enabled
  nr.poke(0x002144, kNvmfIntrNonStall);
  CHECK(nvmf_gt215_nonstall_intr(nvmftest::chip(0xa3), nr) && nr.wrote_exactly({{0x002104, kNvmfIntrNonStall}}));
  CHECK(!nvmf_gt215_nonstall_intr(nvmftest::chip(0x84), nr));
}

void pause_resume() {
  RegisterModel bar0("pause", 0x1000000);
  bar0.define(kNvmfCache1Pull0).script({0x1011, 0x1010, 0x0010});
  FakeDriverTime time;
  CHECK(nvmf_nv04_fifo_pause(nvmftest::chip(0x17), bar0, time) == W::Ok);
  CHECK(bar0.wrote_exactly({{kNvmfPfifoCaches, 0}, {kNvmfCache1Pull0, 0x1010}, {kNvmfPfifoIntr, kNvmfIntrCacheError}, {kNvmfCache1Hash, 0}}));
  CHECK(time.now_us() > 0);
  // HASH_BUSY never clears.
  RegisterModel busy("busy", 0x1000000);
  busy.poke(kNvmfCache1Pull0, 0x1001);
  FakeDriverTime t2;
  const uint64_t start = t2.now_us();
  CHECK(nvmf_nv04_fifo_pause(nvmftest::chip(0x04), busy, t2) == W::Timeout);
  CHECK(t2.now_us() - start >= 2000 * 1000);
  CHECK(busy.writes_to(kNvmfCache1Hash).empty());
  // No HASH_FAILED: no acknowledgement.
  RegisterModel clean("clean", 0x1000000);
  clean.poke(kNvmfCache1Pull0, 1);
  CHECK(nvmf_nv04_fifo_pause(nvmftest::chip(0x40), clean, time) == W::Ok && clean.writes_to(kNvmfPfifoIntr).empty());
  RegisterModel dead("dead", 0x1000000);
  dead.set_dead(true);
  CHECK(nvmf_nv04_fifo_pause(nvmftest::chip(0x40), dead, time) == W::NoDevice);
  CHECK(nvmf_nv04_fifo_pause(nvmftest::chip(0x50), clean, time) == W::Unsupported);
  // Resume.
  RegisterModel res("resume", 0x1000000);
  res.poke(kNvmfCache1Pull0, 0x10);
  CHECK(nvmf_nv04_fifo_resume(nvmftest::chip(0x17), res));
  CHECK(res.wrote_exactly({{kNvmfCache1Pull0, 0x11}, {kNvmfPfifoCaches, 1}}));
  CHECK(!nvmf_nv04_fifo_resume(nvmftest::chip(0x50), res));
}

void nv40_context() {
  const NvMemFifoChip chip = nvmftest::chip(0x40);
  std::vector<uint8_t> ramfc(128, 0);
  RegisterModel bar0("ctx", 0x1000000);
  bar0.poke(kNvmfPfifoCaches, 1);
  bar0.poke(kNvmfCache1Push1, 0x10005);   // channel 5 loaded
  CHECK(nvmf_nv40_set_engine_context(chip, bar0, ByteView(ramfc.data(), ramfc.size()), 5, NvMemFifoNv40Context::Graphics, 0x123450));
  CHECK(bar0.wrote_exactly({{kNvmfPfifoCaches, 0}, {0x0032e0, 0x12345}, {kNvmfPfifoCaches, 1}}));
  CHECK(ramfc[0x38] == 0x45 && ramfc[0x39] == 0x23 && ramfc[0x3a] == 0x01 && ramfc[0x3b] == 0);
  // Not the loaded channel: RAMFC only.
  RegisterModel other("other", 0x1000000);
  other.poke(kNvmfCache1Push1, 0x10005);
  CHECK(nvmf_nv40_set_engine_context(chip, other, ByteView(ramfc.data(), ramfc.size()), 6, NvMemFifoNv40Context::Mpeg, 0xabc0));
  CHECK(other.wrote_exactly({{kNvmfPfifoCaches, 0}, {kNvmfPfifoCaches, 0}}));
  CHECK(ramfc[0x54] == 0xbc && ramfc[0x55] == 0x0a);
  // MPEG on the loaded channel.
  RegisterModel mpeg("mpeg", 0x1000000);
  mpeg.poke(kNvmfCache1Push1, 6);
  CHECK(nvmf_nv40_set_engine_context(chip, mpeg, ByteView(ramfc.data(), ramfc.size()), 6, NvMemFifoNv40Context::Mpeg, 0x100));
  CHECK(mpeg.wrote_in_order({{0x00330c, 0x10}}));
  // Refusals: misaligned, above 4 GiB, a short RAMFC, a channel past the last, not NV40.
  RegisterModel none("none", 0x1000000);
  CHECK(!nvmf_nv40_set_engine_context(chip, none, ByteView(ramfc.data(), ramfc.size()), 5, NvMemFifoNv40Context::Graphics, 0x123458));
  CHECK(!nvmf_nv40_set_engine_context(chip, none, ByteView(ramfc.data(), ramfc.size()), 5, NvMemFifoNv40Context::Graphics, uint64_t{1} << 32));
  CHECK(!nvmf_nv40_set_engine_context(chip, none, ByteView(ramfc.data(), 64), 5, NvMemFifoNv40Context::Graphics, 0x100));
  CHECK(!nvmf_nv40_set_engine_context(chip, none, ByteView(ramfc.data(), ramfc.size()), 32, NvMemFifoNv40Context::Graphics, 0x100));
  CHECK(!nvmf_nv40_set_engine_context(nvmftest::chip(0x17), none, ByteView(ramfc.data(), ramfc.size()), 5, NvMemFifoNv40Context::Graphics, 0x100));
  CHECK(none.write_count() == 0);
}

// ---- GF100 to TU10x ----

struct Events final : INvMemFifoPfifoEvents {
  std::vector<NvMemFifoMmuFault> faults;
  std::vector<uint32_t> rebinds;
  struct Pbdma {
    uint32_t pbdma, channel, intr0, intr1;
    bool fatal;
  };
  std::vector<Pbdma> pbdma_errors;
  struct Sw {
    uint32_t pbdma, channel, subchannel, method, data;
  };
  std::vector<Sw> sw;
  bool take_software = true;
  int ctxsw = 0;
  int non_stalls = 0;
  void mmu_fault(const NvMemFifoMmuFault& fault) override { faults.push_back(fault); }
  void rebind_bar(uint32_t bar) override { rebinds.push_back(bar); }
  bool software_method(uint32_t pbdma, uint32_t channel, uint32_t subchannel, uint32_t method, uint32_t data) override {
    sw.push_back({pbdma, channel, subchannel, method, data});
    return take_software;
  }
  void pbdma_error(uint32_t pbdma, uint32_t channel, uint32_t intr0, uint32_t intr1, bool fatal) override {
    pbdma_errors.push_back({pbdma, channel, intr0, intr1, fatal});
  }
  void ctxsw_timeout() override { ++ctxsw; }
  void non_stall() override { ++non_stalls; }
};

void gf100_mmu_faults() {
  RegisterModel bar0("gf100", 0x1000000);
  pfifo(bar0);
  bar0.poke(kNvmfPfifoIntr, kNvmfGf100IntrMmuFault);
  bar0.poke(kNvmfFaultUnitPending, (1u << 5) | 1u);
  bar0.poke(0x002800, 0x111);           // unit 0: instance 0x111000, PGRAPH
  bar0.poke(0x00280c, 0x00000002);
  bar0.poke(0x002850, 0x222);           // unit 5: BAR3 (instance memory), write
  bar0.poke(0x002854, 0x1000);
  bar0.poke(0x00285c, 0x000000c6);
  Events ev;
  NvMemFifoGf100Report r;
  CHECK(nvmf_gf100_pfifo_intr(nvmftest::chip(0xc0), bar0, ev, &r));
  CHECK(r.handled == kNvmfGf100IntrMmuFault && r.fault_units == 0x21 && r.masked == 0);
  CHECK(ev.faults.size() == 2 && ev.faults[0].engine == 0 && ev.faults[0].instance == 0x111000 && ev.faults[1].engine == 5 &&
        ev.faults[1].instance == 0x222000 && ev.faults[1].write() && ev.faults[1].address == 0x1000);
  CHECK(ev.rebinds == std::vector<uint32_t>{2});
  CHECK(bar0.wrote_exactly({{kNvmfFaultUnitPending, 1}, {kNvmfFaultUnitPending, 0x20}, {kNvmfPfifoIntr, kNvmfGf100IntrMmuFault}}));
  // GK104: IFB (3) is touched, BAR1 (4) re-bound.
  RegisterModel gk("gk104", 0x1000000);
  pfifo(gk);
  gk.poke(kNvmfPfifoIntr, kNvmfGf100IntrMmuFault | kNvmfGk104IntrDroppedMmuFault);
  gk.poke(kNvmfFaultUnitPending, 0x18);
  gk.poke(0x001718, 0x77);
  Events e2;
  CHECK(nvmf_gf100_pfifo_intr(nvmftest::chip(0xe4), gk, e2, &r));
  CHECK(e2.rebinds == std::vector<uint32_t>{1} && e2.faults.size() == 2 && r.dropped_units == 0x18);
  CHECK(gk.wrote_exactly({{kNvmfPfifoIntr, kNvmfGk104IntrDroppedMmuFault},
                          {0x001718, 0x77},
                          {kNvmfFaultUnitPending, 0x8},
                          {kNvmfFaultUnitPending, 0x10},
                          {kNvmfPfifoIntr, kNvmfGf100IntrMmuFault}}));
}

void gf100_pbdma() {
  // PBDMA 1 (0x042000): a software method the receiver takes.
  RegisterModel bar0("pbdma", 0x1000000);
  pfifo(bar0);
  bar0.poke(kNvmfPfifoIntr, kNvmfGf100IntrPbdma);
  bar0.poke(0x0025a0, 0x2);
  bar0.poke(0x042120, 0x45);
  bar0.poke(0x042108, kNvmfPbdmaSoftwareMethod);
  bar0.poke(0x04210c, 0xfffffeff);
  bar0.poke(0x0420c0, (3u << 16) | 0x1234 | 0x80000001u);
  bar0.poke(0x0420c4, 0x99);
  Events ev;
  NvMemFifoGf100Report r;
  CHECK(nvmf_gf100_pfifo_intr(nvmftest::chip(0xc0), bar0, ev, &r));
  CHECK(ev.sw.size() == 1 && ev.sw[0].pbdma == 1 && ev.sw[0].channel == 0x45 && ev.sw[0].subchannel == 3 && ev.sw[0].method == 0x1234 &&
        ev.sw[0].data == 0x99);
  CHECK(ev.pbdma_errors.empty() && r.software_methods == 1 && r.pbdmas == 2 && r.fatal_pbdmas == 0);
  CHECK(bar0.wrote_exactly({{0x0420c0, kNvmfPbdmaMethod0Nop}, {0x042108, kNvmfPbdmaSoftwareMethod}, {kNvmfPfifoIntr, kNvmfGf100IntrPbdma}}));
  // Not taken: reported, not fatal. A fatal bit (13) on PBDMA 0 in the same pass.
  RegisterModel two("two", 0x1000000);
  pfifo(two);
  two.poke(kNvmfPfifoIntr, kNvmfGf100IntrPbdma);
  two.poke(0x0025a0, 0x3);
  two.poke(0x040108, 0x00002000);
  two.poke(0x04010c, 0xffffffff);
  two.poke(0x040120, 7);
  two.poke(0x042108, kNvmfPbdmaSoftwareMethod | 0x100);
  two.poke(0x04210c, 0xfffffeff);       // bit 8 disabled: not reported, not acknowledged
  Events e2;
  e2.take_software = false;
  CHECK(nvmf_gf100_pfifo_intr(nvmftest::chip(0xc0), two, e2, &r));
  CHECK(e2.pbdma_errors.size() == 2 && r.fatal_pbdmas == 1);
  CHECK(e2.pbdma_errors[0].pbdma == 0 && e2.pbdma_errors[0].channel == 7 && e2.pbdma_errors[0].intr0 == 0x2000 && e2.pbdma_errors[0].fatal);
  CHECK(e2.pbdma_errors[1].pbdma == 1 && e2.pbdma_errors[1].intr0 == kNvmfPbdmaSoftwareMethod && !e2.pbdma_errors[1].fatal);
  CHECK(two.writes_to(0x042108) == std::vector<uint64_t>{kNvmfPbdmaSoftwareMethod});
  // GV100: INTR_1 CTXNOTVALID marks the contexts valid; GK104 HCE errors do not.
  RegisterModel gv("gv100", 0x1000000);
  pfifo(gv);
  gv.poke(kNvmfPfifoIntr, kNvmfGf100IntrPbdma);
  gv.poke(0x0025a0, 0x1);
  gv.poke(0x040148, 0x80000000u);
  gv.poke(0x04014c, 0xffffffffu);
  gv.poke(0x0400ac, 0x1);
  Events e3;
  CHECK(nvmf_gf100_pfifo_intr(nvmftest::chip(0x140), gv, e3, &r));
  CHECK(gv.wrote_exactly({{0x0400ac, 0x30001}, {0x040148, 0x80000000u}, {kNvmfPfifoIntr, kNvmfGf100IntrPbdma}}));
  CHECK(e3.pbdma_errors.size() == 1 && e3.pbdma_errors[0].intr1 == 0x80000000u && !e3.pbdma_errors[0].fatal);
  RegisterModel hce("hce", 0x1000000);
  pfifo(hce);
  hce.poke(kNvmfPfifoIntr, kNvmfGf100IntrPbdma);
  hce.poke(0x0025a0, 0x1);
  hce.poke(0x040148, 0x1);
  hce.poke(0x04014c, 0x1f);
  Events e4;
  CHECK(nvmf_gf100_pfifo_intr(nvmftest::chip(0xf0), hce, e4, &r));
  CHECK(hce.wrote_exactly({{0x040148, 0x1}, {kNvmfPfifoIntr, kNvmfGf100IntrPbdma}}) && e4.pbdma_errors.size() == 1);
}

void gf100_others() {
  // SCHED CTXSW_TIMEOUT, BIND, CHSW, RUNLIST (with an error bit), ENGINE with an unknown sub-unit bit, and an unknown bit (24 FB_FLUSH).
  RegisterModel bar0("misc", 0x1000000);
  pfifo(bar0);
  const uint32_t intr = kNvmfGf100IntrBindError | kNvmfGf100IntrSchedError | kNvmfGf100IntrChswError | kNvmfGf100IntrRunlist |
                        kNvmfGf100IntrEngine | (1u << 24);
  bar0.poke(kNvmfPfifoIntr, intr);
  bar0.poke(0x00252c, 0x105);
  bar0.poke(0x00254c, 0x0a);
  bar0.poke(0x00256c, 0x33);
  bar0.poke(0x002a00, 0x10000001);
  bar0.poke(0x0025a4, 0x1);
  bar0.poke(0x0025a8, 0x31);
  bar0.poke(0x002628, 0x3);
  Events ev;
  NvMemFifoGf100Report r;
  CHECK(nvmf_gf100_pfifo_intr(nvmftest::chip(0xc8), bar0, ev, &r));
  CHECK(r.bind_error && r.bind_code == 5 && r.sched_error && r.sched_code == 0x0a && r.ctxsw_timeout && ev.ctxsw == 1);
  CHECK(r.chsw_error && r.chsw_status == 0x33 && r.runlist_events == 0x10000001 && r.runlist_errors == 1);
  CHECK(r.non_stall && ev.non_stalls == 2 && r.engine_errors == 0x2 && r.masked == (1u << 24));
  CHECK(bar0.wrote_exactly({{kNvmfPfifoIntr, kNvmfGf100IntrBindError},
                            {kNvmfPfifoIntr, kNvmfGf100IntrSchedError},
                            {0x00256c, 0x33},
                            {kNvmfPfifoIntr, kNvmfGf100IntrChswError},
                            {0x002a00, 0x10000001},
                            {kNvmfPfifoIntr, kNvmfGf100IntrRunlist},
                            {0x002628, 0x1},
                            {0x0025a8, 0x31},
                            {kNvmfPfifoIntr, kNvmfGf100IntrEngine},
                            {kNvmfPfifoIntr, 1u << 24},
                            {kNvmfPfifoIntrEnable, ~(1u << 24)}}));
  CHECK(std::string(nvmf_gf100_pfifo_intr_name(nvmftest::chip(0xc0), 24)) == "FB_FLUSH");
  CHECK(std::string(nvmf_gf100_pfifo_intr_name(nvmftest::chip(0xe4), 24)) == "LB_ERROR");
  CHECK(std::string(nvmf_gf100_pfifo_intr_name(nvmftest::chip(0x162), 28)) == "TSG_PREEMPT_COMPLETE");
  CHECK(nvmf_gf100_pfifo_intr_name(nvmftest::chip(0xc0), 27) == nullptr);
  // Another SCHED code is reported only.
  RegisterModel sched("sched", 0x1000000);
  pfifo(sched);
  sched.poke(kNvmfPfifoIntr, kNvmfGf100IntrSchedError);
  sched.poke(0x00254c, 0x03);
  Events e2;
  CHECK(nvmf_gf100_pfifo_intr(nvmftest::chip(0x130), sched, e2, &r) && r.sched_code == 3 && !r.ctxsw_timeout && e2.ctxsw == 0);
  // GK104+: bit 31 is the non-stall interrupt; the runlist bits are not errors.
  RegisterModel gk("gk", 0x1000000);
  pfifo(gk);
  gk.poke(kNvmfPfifoIntr, kNvmfGf100IntrEngine | kNvmfGf100IntrRunlist);
  gk.poke(0x002a00, 0x5);
  Events e3;
  CHECK(nvmf_gf100_pfifo_intr(nvmftest::chip(0x117), gk, e3, &r) && e3.non_stalls == 1 && r.runlist_errors == 0 && r.runlist_events == 5);
  CHECK(gk.writes_to(0x0025a4).empty());
  // TU102: CTXSW_TIMEOUT (bit 1) is cleared at its source; bit 28 is not a fault here and is masked.
  RegisterModel tu("tu", 0x1000000);
  pfifo(tu);
  tu.poke(kNvmfPfifoIntr, kNvmfTu102IntrCtxswTimeout | kNvmfGf100IntrMmuFault);
  Events e4;
  CHECK(nvmf_gf100_pfifo_intr(nvmftest::chip(0x162), tu, e4, &r));
  CHECK(e4.ctxsw == 1 && r.ctxsw_timeout && e4.faults.empty() && r.masked == kNvmfGf100IntrMmuFault);
  CHECK(tu.wrote_exactly({{kNvmfPfifoIntr, kNvmfGf100IntrMmuFault}, {kNvmfPfifoIntrEnable, ~kNvmfGf100IntrMmuFault}}));
  // Dead GPU; chips this handler is not for.
  RegisterModel dead("dead", 0x1000000);
  dead.set_dead(true);
  CHECK(nvmf_gf100_pfifo_intr(nvmftest::chip(0xc0), dead, e4, &r) && r.device_gone && dead.write_count() == 0);
  CHECK(!nvmf_gf100_pfifo_intr(nvmftest::chip(0x172), dead, e4, &r));
  CHECK(!nvmf_gf100_pfifo_intr(nvmftest::chip(0x180), dead, e4, &r));
  CHECK(!nvmf_gf100_pfifo_intr(nvmftest::chip(0x84), dead, e4, &r));
}

// GA100+ runlist block INTR_0 (5.9, 7.9, 14.4, 14.6): CTXSW timeout records, preempt-complete bits, BAD_TSG, both PBDMAs with the
// GA100 fatal mask, a bit that is not understood, the retrigger, a dead GPU and refusals.
NvMemFifoRunlistBlock ga100_block() {
  NvMemFifoRunlistBlock b;
  b.base = 0x002000;
  b.pbdma[0] = {true, 3, 0x041800};
  b.pbdma[1] = {true, 4, 0x042000};
  return b;
}

void ga100_runlist() {
  const NvMemFifoRunlistBlock b = ga100_block();
  RegisterModel bar0("ga100", 0x1000000);
  const uint32_t intr = (1u << 2) | (1u << 4) | kNvmfGa100RlIntrRunlistPreemptComplete | kNvmfGa100RlIntrBadTsg | (1u << 16) | (1u << 19);
  bar0.poke(0x002100, intr);
  bar0.poke(0x002000 + 0x224 + 0x80, (1u << 14) | (7u << 16) | 2u);   // engine 2: LOAD, next TSG 7, awaiting acknowledgement
  bar0.poke(0x002174, 5);
  // PBDMA 0 (id 3): a software method nobody takes, which is fatal on GA100+ (bit 23 is in 0xc6afe000).
  bar0.poke(0x041920, 0x21);
  bar0.poke(0x041908, kNvmfPbdmaSoftwareMethod);
  bar0.poke(0x0418c0, (2u << 16) | 0x0400 | 0x80000000u);
  // PBDMA 1 (id 4): bit 20 (XBARCONNECT) is fatal on GF100-TU10x only, and CTXNOTVALID in INTR_1.
  bar0.poke(0x042120, 0x22);
  bar0.poke(0x042108, 1u << 20);
  bar0.poke(0x042148, 0x80000000u);
  bar0.poke(0x0420ac, 0x1);
  Events ev;
  ev.take_software = false;
  NvMemFifoGa100Report r;
  CHECK(nvmf_ga100_runlist_intr(nvmftest::chip(0x172), bar0, b, 0, ev, &r));
  CHECK(r.status == intr && r.ctxsw_count == 1 && r.ctxsw[0].engine == 2 && r.ctxsw[0].tsg == 7 && r.ctxsw[0].recover && ev.ctxsw == 1);
  CHECK(r.runlist_preempt_complete && !r.tsg_preempt_complete && r.bad_tsg && r.bad_tsg_code == 5);
  CHECK(std::string(nvmf_ga100_bad_tsg_name(r.bad_tsg_code)) == "EXPECTED_A_TSG_HEADER" && nvmf_ga100_bad_tsg_name(7) == nullptr);
  CHECK(r.pbdmas == 3 && r.fatal_pbdmas == 1 && r.software_methods == 0 && r.masked == (1u << 4));
  CHECK(ev.sw.size() == 1 && ev.sw[0].pbdma == 3 && ev.sw[0].channel == 0x21 && ev.sw[0].subchannel == 2 && ev.sw[0].method == 0x400);
  CHECK(ev.pbdma_errors.size() == 2 && ev.pbdma_errors[0].pbdma == 3 && ev.pbdma_errors[0].fatal);
  CHECK(ev.pbdma_errors[1].pbdma == 4 && ev.pbdma_errors[1].channel == 0x22 && ev.pbdma_errors[1].intr0 == (1u << 20) &&
        ev.pbdma_errors[1].intr1 == 0x80000000u && !ev.pbdma_errors[1].fatal);
  const uint32_t ack = kNvmfGa100RlIntrRunlistPreemptComplete | kNvmfGa100RlIntrBadTsg | (1u << 16) | (1u << 19);
  CHECK(bar0.wrote_exactly({{0x002100, 1u << 2},
                            {0x0418c0, kNvmfPbdmaMethod0Nop},
                            {0x041908, kNvmfPbdmaSoftwareMethod},
                            {0x0420ac, 0x30001},
                            {0x0420c0, kNvmfPbdmaMethod0Nop},
                            {0x042108, 1u << 20},
                            {0x042148, 0x80000000u},
                            {0x002100, ack},
                            {0x002100, 1u << 4},
                            {0x002140, 1u << 4},
                            {0x002180, 1}}));
  CHECK(std::string(nvmf_ga100_runlist_intr_name(12)) == "BAD_TSG" && nvmf_ga100_runlist_intr_name(3) == nullptr);
  // Tree 1, a software method taken, TSG preempt complete; a PBDMA bit for a PBDMA the block lacks is acknowledged only.
  NvMemFifoRunlistBlock one = b;
  one.pbdma[1].valid = false;
  RegisterModel t1("tree1", 0x1000000);
  t1.poke(0x002100, kNvmfGa100RlIntrTsgPreemptComplete | (1u << 18) | (1u << 17));
  t1.poke(0x041908, kNvmfPbdmaSoftwareMethod);
  Events e2;
  CHECK(nvmf_ga100_runlist_intr(nvmftest::chip(0x172), t1, one, 1, e2, &r));
  CHECK(r.tsg_preempt_complete && r.pbdmas == 1 && r.software_methods == 1 && r.fatal_pbdmas == 0 && e2.pbdma_errors.empty());
  CHECK(t1.wrote_exactly({{0x0418c0, kNvmfPbdmaMethod0Nop},
                          {0x041908, kNvmfPbdmaSoftwareMethod},
                          {0x002100, kNvmfGa100RlIntrTsgPreemptComplete | (1u << 18) | (1u << 17)},
                          {0x002184, 1}}));
  // Nothing pending: only the retrigger. Dead GPU: nothing written. Refusals.
  RegisterModel idle("idle", 0x1000000);
  CHECK(nvmf_ga100_runlist_intr(nvmftest::chip(0x172), idle, b, 0, e2, &r) && r.status == 0 && idle.wrote_exactly({{0x002180, 1}}));
  RegisterModel dead("dead", 0x1000000);
  dead.set_dead(true);
  CHECK(nvmf_ga100_runlist_intr(nvmftest::chip(0x172), dead, b, 0, e2, &r) && r.device_gone && dead.write_count() == 0);
  CHECK(!nvmf_ga100_runlist_intr(nvmftest::chip(0x172), dead, b, 2, e2, &r));
  NvMemFifoRunlistBlock bad = b;
  bad.base = 0x002100;
  CHECK(!nvmf_ga100_runlist_intr(nvmftest::chip(0x172), dead, bad, 0, e2, &r));
  CHECK(!nvmf_ga100_runlist_intr(nvmftest::chip(0x162), dead, b, 0, e2, &r));
  CHECK(!nvmf_gf100_pfifo_intr(nvmftest::chip(0x172), dead, e2, nullptr));
}

}  // namespace

int main() {
  cache_error_nv04();
  cache_error_nv40();
  dma_pusher();
  semaphore_and_others();
  nv50_bits();
  pause_resume();
  nv40_context();
  gf100_mmu_faults();
  gf100_pbdma();
  gf100_others();
  ga100_runlist();
  return nvmftest::report("NvMemFifoInterruptTest");
}
