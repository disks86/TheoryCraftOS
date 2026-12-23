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

// Host test of the amdgpu interrupt handler (AmdgpuCore.md 14): IV decode and the 48-bit timestamp compare, the CP ring ID, source
// classification for both client numberings, the dispatch table, the IH init sequence on OSSSYS 6 (register values and the order of the
// platform steps), bus-address mode on OSSSYS 4, ring processing in passes of 31 with the read pointer written by doorbell, wrap-around,
// overflow recovery, the VF paths (recovery request, read-pointer re-arm), disable, init failures, and the interrupt routine with its
// deferred work.
#include <stdio.h>
#include <chrono>
#include <string>
#include <thread>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeInterruptLines.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreIh.hpp"
#include "RegisterModel.hpp"

using namespace hardware::amd_core;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kOssBase = 0x4260;
constexpr uint32_t kBases[] = {kOssBase, 0x10000};
constexpr uint64_t kWbGpu = 0x8000'0000, kRing0Gpu = 0x9000'0000, kRing1Gpu = 0x9100'0000;
constexpr uint32_t kIhDoorbell = 0x170;

uint64_t at(reg::Reg r) { return uint64_t{kBases[r.segment] + r.offset} * 4; }

struct Platform final : IIhPlatform {
  std::vector<std::string> steps;
  bool bus_master_ok = true;
  void nbio_interrupt_control() override { steps.push_back("nbio-irq"); }
  void nbio_ih_doorbell_range(uint32_t slot, uint32_t size) override { steps.push_back("range " + std::to_string(slot) + " " + std::to_string(size)); }
  bool enable_bus_mastering() override {
    steps.push_back("bus-master");
    return bus_master_ok;
  }
};

std::vector<uint32_t> iv_words(uint8_t client, uint8_t source, uint8_t ring_id, uint32_t data0) {
  return {uint32_t{client} | uint32_t{source} << 8 | uint32_t{ring_id} << 16 | 3u << 24, 0x11223344u, 0x8000'5566u, 0x0002'8001u, data0, 2, 3, 4};
}

struct Bench {
  drivertest::RegisterModel bar{"mmio", 0x20000 * 4};
  drivertest::RegisterModel doorbells{"doorbell", 0x2000};
  drivertest::FakeDriverTime time;
  AmdCoreMmio mmio{bar, time};
  std::vector<uint32_t> wb_memory = std::vector<uint32_t>(AmdCoreWriteback::kWords, 0);
  AmdCoreWriteback wb{ArrayView<uint32_t>(wb_memory.data(), wb_memory.size()), kWbGpu};
};

struct Recorder {
  std::vector<uint32_t> data0;
  static void on(void* self, const IvEntry& iv) { static_cast<Recorder*>(self)->data0.push_back(iv.data[0]); }
};

// The device side: writes an entry at the ring's write pointer and moves the write-pointer copy.
struct Producer {
  std::vector<uint32_t>& ring;
  AmdCoreWriteback* wb;
  uint32_t wptr_slot_or_word;
  bool bus;
  uint32_t wptr = 0;
  void push(const std::vector<uint32_t>& entry, uint32_t extra_bits = 0) {
    const uint32_t bytes = static_cast<uint32_t>((bus ? ring.size() - 2 : ring.size()) * 4);
    for (uint32_t i = 0; i < 8; ++i) ring[wptr / 4 + i] = entry[i];
    wptr = (wptr + 32) & (bytes - 1);
    publish(extra_bits);
  }
  void publish(uint32_t extra_bits = 0) {
    if (bus) {
      ring[wptr_slot_or_word] = wptr | extra_bits;
    } else {
      wb->write(wptr_slot_or_word, wptr | extra_bits);
    }
  }
};

void test_decode() {
  const std::vector<uint32_t> w = {0x8B14'B514u, 0xDEADBEEFu, 0x8000'1234u, 0x0007'ABCDu, 1, 2, 3, 4};
  const Optional<IvEntry> iv = decode_iv(ArrayView<const uint32_t>(w.data(), w.size()));
  CHECK(iv.has_value());
  CHECK(iv->client == 0x14 && iv->source == 0xB5 && iv->ring_id == 0x14 && iv->vmid == 0xB && iv->vmid_mmhub);
  CHECK(iv->timestamp == 0x1234'DEADBEEFull && iv->timestamp_source && iv->pasid == 0xABCD && iv->node == 7);
  CHECK(iv->data[0] == 1 && iv->data[3] == 4);
  CHECK(!decode_iv(ArrayView<const uint32_t>(w.data(), 7)).has_value());
  CHECK(!decode_iv(ArrayView<const uint32_t>()).has_value());
  // Every single-bit flip still decodes, into fields within their widths, and changes exactly what that bit belongs to.
  for (uint32_t bit = 0; bit < 256; ++bit) {
    std::vector<uint32_t> f = w;
    f[bit / 32] ^= 1u << (bit % 32);
    const Optional<IvEntry> g = decode_iv(ArrayView<const uint32_t>(f.data(), f.size()));
    CHECK(g.has_value() && g->vmid < 16 && g->timestamp < (uint64_t{1} << 48));
    if (bit / 32 >= 4) CHECK(g->data[bit / 32 - 4] == (w[bit / 32] ^ (1u << (bit % 32))));
  }
  CHECK(iv_timestamp_before(5, 6) && !iv_timestamp_before(6, 5) && !iv_timestamp_before(6, 6));
  CHECK(iv_timestamp_before(0xFFFF'FFFF'FFF0ull, 0x10));        // across the 48-bit wrap
  CHECK(!iv_timestamp_before(0x10, 0xFFFF'FFFF'FFF0ull));
  const CpRingId r = cp_ring_id(0x5E);   // queue 5, ME 3, pipe 2
  CHECK(r.queue == 5 && r.me == 3 && r.pipe == 2 && r.me == kCpMeMes);
  CHECK(mes_context_type(0x1C00'0000u) == kMesContextDebugMessage);
}

void test_classify() {
  IvEntry iv;
  iv.client = reg::client_soc21::kGrbmCp;
  iv.source = 181;
  CHECK(classify_iv(iv, IhClients::kSoc21).kind == IrqKind::kCpEndOfPipe);
  iv.source = 178;
  CHECK(classify_iv(iv, IhClients::kSoc21).kind == IrqKind::kKiqFence);
  iv.source = 184;
  CHECK(classify_iv(iv, IhClients::kSoc15).kind == IrqKind::kCpPrivilegedRegister);
  iv.source = 183;
  CHECK(classify_iv(iv, IhClients::kSoc15).kind == IrqKind::kCpBadOpcode);
  iv.source = 185;
  CHECK(classify_iv(iv, IhClients::kSoc15).kind == IrqKind::kCpPrivilegedInstruction);
  iv.source = 200;
  CHECK(classify_iv(iv, IhClients::kSoc15).kind == IrqKind::kOther);
  iv.client = reg::client_soc21::kGfx;
  iv.source = 49;
  iv.ring_id = 1;
  IrqClass c = classify_iv(iv, IhClients::kSoc21);
  CHECK(c.kind == IrqKind::kSdmaTrap && c.instance == 1);
  CHECK(classify_iv(iv, IhClients::kSoc15).kind == IrqKind::kOther);
  iv.client = reg::client_soc15::kSdma1;
  iv.source = 224;
  c = classify_iv(iv, IhClients::kSoc15);
  CHECK(c.kind == IrqKind::kSdmaTrap && c.instance == 1);
  iv.client = reg::client_soc15::kSdma7;
  CHECK(classify_iv(iv, IhClients::kSoc15).instance == 7);
  iv.client = reg::client_soc15::kVmc1;
  iv.source = 0;
  iv.vmid_mmhub = true;
  c = classify_iv(iv, IhClients::kSoc15);
  CHECK(c.kind == IrqKind::kVmFault && c.instance == 1);
  iv.client = reg::client_soc21::kUtcl2;
  iv.vmid_mmhub = false;
  c = classify_iv(iv, IhClients::kSoc21);
  CHECK(c.kind == IrqKind::kVmFault && c.instance == 0);
  iv.client = 0;
  CHECK(classify_iv(iv, IhClients::kSoc21).kind == IrqKind::kIhSelf);
  CHECK(ih_clients_for(IpVersion{6, 0, 0, 0, 0}) == IhClients::kSoc21 && ih_clients_for(IpVersion{4, 2, 0, 0, 0}) == IhClients::kSoc15);
}

void test_vm_fault() {
  IvEntry iv;
  iv.client = reg::client_soc21::kUtcl2;
  iv.data[0] = 0x0012'3456;
  iv.data[1] = 0x80 | 0x20 | 0x7;
  iv.data[2] = 0x5FF;
  iv.vmid = 5;
  iv.pasid = 0x8001;
  VmFault f = decode_vm_fault(iv, false, true);
  CHECK(f.address == (0x0012'3456ull << 12 | 0x7ull << 44) && f.retry && f.write && !f.read && !f.execute);
  CHECK(f.has_cam_index && f.cam_index == 0x1FF && f.vmid == 5 && !f.mmhub && f.pasid == 0x8001);
  f = decode_vm_fault(iv, false, false);
  CHECK(!f.has_cam_index && f.cam_index == 0);
  // GC 12.1: 13 high bits, its own access bits, retry as source 1, CAM index in data 3.
  iv.data[1] = 0x1FFF | 0x400000 | 0x100000 | 0x80;
  iv.data[3] = 0x3;
  iv.source = 0;
  f = decode_vm_fault(iv, true, true);
  CHECK(f.address == (0x0012'3456ull << 12 | 0x1FFFull << 44) && f.read && f.execute && !f.write && !f.retry && f.cam_index == 3);
  iv.source = 1;
  CHECK(decode_vm_fault(iv, true, false).retry && classify_iv(iv, IhClients::kSoc21).kind == IrqKind::kVmFault);

  AmdCoreFaultFilter filter;
  CHECK(!filter.seen(0x1000, 1, 100));
  CHECK(filter.seen(0x1000, 1, 100 + 4999));      // within 5000 ticks: a duplicate
  CHECK(filter.seen(0x1FFF, 1, 200));             // same page
  CHECK(!filter.seen(0x1000, 2, 200));            // other PASID (may share the slot: then it replaces the first)
  AmdCoreFaultFilter f2;
  CHECK(!f2.seen(0x5000, 7, 0xFFFF'FFFF'F000ull));
  CHECK(f2.seen(0x5000, 7, 0x100));               // across the 48-bit wrap: still within 5000 ticks
  CHECK(!f2.seen(0x5000, 7, 0x2000));             // expired
  f2.remove(0x5000, 7);
  CHECK(!f2.seen(0x5000, 7, 0x2001));             // removed: handled again
  f2.remove(0x9000, 7);                           // not there: nothing happens
  // Many faults: every one is new once, a duplicate right after.
  AmdCoreFaultFilter f3;
  uint32_t duplicates = 0;
  for (uint64_t page = 0; page < 1000; ++page) {
    duplicates += f3.seen(page << 12, 3, page) ? 1 : 0;
    CHECK(f3.seen(page << 12, 3, page + 1));
  }
  CHECK(duplicates == 0);
}

void test_table() {
  AmdCoreIrqTable t;
  Recorder r;
  CHECK(t.add(0x14, 181, &Recorder::on, &r));
  CHECK(!t.add(0x14, 181, &Recorder::on, &r));   // the pair is taken
  CHECK(!t.add(0x14, 182, nullptr, &r));
  IvEntry iv;
  iv.client = 0x14;
  iv.source = 181;
  iv.data[0] = 9;
  CHECK(!t.dispatch(iv));                           // not sealed yet
  t.seal();
  CHECK(!t.add(0x14, 183, &Recorder::on, &r));      // sealed
  CHECK(t.dispatch(iv) && r.data0.size() == 1 && r.data0[0] == 9);
  iv.source = 182;
  CHECK(!t.dispatch(iv));
  AmdCoreIrqTable full;
  for (uint32_t i = 0; i < AmdCoreIrqTable::kMaxHandlers; ++i) CHECK(full.add(1, static_cast<uint8_t>(i), &Recorder::on, &r));
  CHECK(!full.add(2, 0, &Recorder::on, &r) && full.size() == AmdCoreIrqTable::kMaxHandlers);
}

void test_init_and_process() {
  Bench b;
  const reg::IhLayout& l = reg::kIhOsssys6;
  std::vector<uint32_t> ring0_memory(1024 / 4), ring1_memory(kIhRing1Bytes / 4);
  IhRingConfig c0;
  c0.doorbell_slot = ih_ring_doorbell(kIhDoorbell, 0);
  AmdCoreIhRing ring0(c0, ArrayView<uint32_t>(ring0_memory.data(), ring0_memory.size()), kRing0Gpu, b.wb, b.mmio, &b.doorbells);
  CHECK(ring0.init(1024) == IhError::kNone);
  IhRingConfig c1;
  c1.index = 1;
  c1.doorbell_slot = ih_ring_doorbell(kIhDoorbell, 1);
  AmdCoreIhRing ring1(c1, ArrayView<uint32_t>(ring1_memory.data(), ring1_memory.size()), kRing1Gpu, b.wb, b.mmio, &b.doorbells);
  CHECK(ring1.init(kIhRing1Bytes) == IhError::kNone && b.wb.used() == 4);
  b.bar.poke(at(l.rb_cntl), l.rb_cntl_rb_enable.mask() | l.rb_cntl_enable_intr.mask());   // left running by firmware

  AmdCoreIh ih(b.mmio, l, ArrayView<const uint32_t>(kBases, 2));
  Platform platform;
  IhInitConfig config;
  config.ih_doorbell = kIhDoorbell;
  config.retry_cam = true;
  CHECK(ih.init(config, platform, &ring0, &ring1, nullptr) == IhInitError::kNone && ih.enabled());
  CHECK(platform.steps == std::vector<std::string>({"nbio-irq", "range " + std::to_string(kIhDoorbell << 1) + " 2", "bus-master"}));
  CHECK(b.time.total_delay_us() >= 1000);   // step 1 waited
  const uint32_t cntl = b.bar.peek(at(l.rb_cntl));
  CHECK((cntl & l.rb_cntl_rb_enable.mask()) && (cntl & l.rb_cntl_enable_intr.mask()) && (cntl & l.rb_cntl_rptr_rearm.mask()));
  CHECK(((cntl & l.rb_cntl_mc_space.mask()) >> l.rb_cntl_mc_space.shift) == 4 && ((cntl & l.rb_cntl_rb_size.mask()) >> l.rb_cntl_rb_size.shift) == 8);
  CHECK((cntl & l.rb_cntl_wptr_overflow_enable.mask()) && (cntl & l.rb_cntl_wptr_writeback_enable.mask()) && (cntl & l.rb_cntl_mc_snoop.mask()));
  CHECK((cntl & l.rb_cntl_wptr_overflow_clear.mask()) == 0);
  const uint32_t cntl1 = b.bar.peek(at(l.rb_cntl_ring1));
  CHECK((cntl1 & l.rb_cntl_rb_enable.mask()) && !(cntl1 & l.rb_cntl_enable_intr.mask()) && !(cntl1 & l.rb_cntl_wptr_overflow_enable.mask()));
  CHECK((cntl1 & l.rb_cntl_rb_full_drain_enable.mask()) && !(cntl1 & l.rb_cntl_rptr_rearm.mask()) && !(cntl1 & l.rb_cntl_rb_used_int_threshold.mask()));
  CHECK(((cntl1 & l.rb_cntl_rb_size.mask()) >> l.rb_cntl_rb_size.shift) == 16);
  CHECK(b.bar.peek(at(l.rb_base)) == (kRing0Gpu >> 8) && b.bar.peek(at(l.rb_base_hi)) == 0 && b.bar.peek(at(l.rb_base_ring1)) == (kRing1Gpu >> 8));
  CHECK(b.bar.peek(at(l.rb_wptr_addr_lo)) == static_cast<uint32_t>(ring0.wptr_address()) && b.bar.peek(at(l.rb_wptr_addr_hi)) == 0);
  CHECK(b.bar.peek(at(l.doorbell_rptr)) == ((kIhDoorbell << 1) | 1u << 28));
  CHECK(b.bar.peek(at(l.doorbell_rptr_ring1)) == (((kIhDoorbell + 1) << 1) | 1u << 28));
  CHECK(b.bar.peek(at(l.doorbell_retry_cam)) == (((kIhDoorbell + 2) << 1) | 1u << 28));
  CHECK(b.bar.peek(at(l.retry_int_cam_cntl)) == (l.retry_int_cam_cntl_enable.place(1) | l.retry_int_cam_cntl_cam_size.place(0xF)));
  CHECK(b.bar.peek(at(l.storm_client_list_cntl)) == l.storm_client_list_cntl_client18_is_storm_client.mask());
  CHECK(b.bar.peek(at(l.int_flood_cntl)) == l.int_flood_cntl_flood_cntl_enable.mask() && b.bar.peek(at(l.msi_storm_ctrl)) == 3);
  CHECK(b.bar.peek(at(l.ring1_client_cfg_data)) == (0x0Au | 1u << 16));
  CHECK(b.bar.peek(at(l.cntl2)) == (l.cntl2_self_iv_force_wptr_update_timeout.place(8) | l.cntl2_self_iv_force_wptr_update_enable.mask()));
  // The overflow clear was pulsed 1, 0 (step 4 sets it, step 10 writes 0, 1, 0).
  std::vector<uint64_t> clears;
  for (uint64_t v : b.bar.writes_to(at(l.rb_cntl))) clears.push_back((v & l.rb_cntl_wptr_overflow_clear.mask()) != 0);
  CHECK(clears.size() >= 6 && clears[clears.size() - 6] == 1 && clears[clears.size() - 5] == 0 && clears[clears.size() - 4] == 1 &&
        clears[clears.size() - 3] == 0);

  // 40 entries in a 32-entry ring would overflow; push 20, process (one pass), then 25 more across the wrap (31 + 1 passes... 25 < 31).
  AmdCoreIrqTable table;
  Recorder rec;
  CHECK(table.add(0x14, 181, &Recorder::on, &rec));
  table.seal();
  Producer p{ring0_memory, &b.wb, static_cast<uint32_t>((ring0.wptr_address() - kWbGpu) / 4), false};
  CHECK(!ring0.pending());
  for (uint32_t i = 0; i < 20; ++i) p.push(iv_words(0x14, 181, 0, i));
  p.push(iv_words(0x14, 99, 0, 0xFF));   // nobody's
  CHECK(ring0.pending());
  CHECK(ih.process_all(table) == 21 && rec.data0.size() == 20 && rec.data0[19] == 19 && ring0.unhandled() == 1);
  CHECK(b.doorbells.writes_to(uint64_t{kIhDoorbell << 1} * 4).back() == 21 * 32 && b.wb.read((ring0.rptr_address() - kWbGpu) / 4) == 21 * 32);
  for (uint32_t i = 0; i < 25; ++i) p.push(iv_words(0x14, 181, 0, 100 + i));
  const size_t doorbells_before = b.doorbells.writes_to(uint64_t{kIhDoorbell << 1} * 4).size();
  CHECK(ring0.process(table) == 25);
  CHECK(rec.data0.size() == 45 && rec.data0.back() == 124 && ring0.read_pointer() == (46 * 32) % 1024);
  CHECK(b.doorbells.writes_to(uint64_t{kIhDoorbell << 1} * 4).size() == doorbells_before + 1);

  // Passes of 31: 31 entries, the read pointer written, then 9 more found when the write pointer is read again... here 31 then 0 more.
  std::vector<uint32_t> big_memory(kIhRing0Bytes / 4);
  IhRingConfig cb;
  cb.doorbell_slot = 0x300;
  AmdCoreIhRing big(cb, ArrayView<uint32_t>(big_memory.data(), big_memory.size()), kRing0Gpu, b.wb, b.mmio, &b.doorbells);
  CHECK(big.init(kIhRing0Bytes) == IhError::kNone);
  big.set_registers(kOssBase + l.rb_cntl.offset, kOssBase + l.rb_wptr.offset, kOssBase + l.rb_rptr.offset, l.rb_cntl_wptr_overflow_clear,
                    l.rb_wptr_rb_overflow);
  Producer bp{big_memory, &b.wb, static_cast<uint32_t>((big.wptr_address() - kWbGpu) / 4), false};
  for (uint32_t i = 0; i < 40; ++i) bp.push(iv_words(0x14, 181, 0, i));
  CHECK(big.process(table) == 40);
  const std::vector<uint64_t> writes = b.doorbells.writes_to(0x300 * 4);
  CHECK(writes.size() == 2 && writes[0] == 31 * 32 && writes[1] == 40 * 32);

  // 14.6.
  ih.disable();
  CHECK(!(b.bar.peek(at(l.rb_cntl)) & (l.rb_cntl_rb_enable.mask() | l.rb_cntl_enable_intr.mask())) && !ih.enabled());
  CHECK(!(b.bar.peek(at(l.rb_cntl_ring1)) & l.rb_cntl_rb_enable.mask()) && !(b.bar.peek(at(l.cntl2)) & l.cntl2_self_iv_force_wptr_update_enable.mask()));
}

void test_overflow_and_vf() {
  Bench b;
  const reg::IhLayout& l = reg::kIhOsssys6;
  std::vector<uint32_t> memory(1024 / 4);
  IhRingConfig c;
  c.doorbell_slot = 0x20;
  AmdCoreIhRing ring(c, ArrayView<uint32_t>(memory.data(), memory.size()), kRing0Gpu, b.wb, b.mmio, &b.doorbells);
  CHECK(ring.init(1024) == IhError::kNone);
  ring.set_registers(kOssBase + l.rb_cntl.offset, kOssBase + l.rb_wptr.offset, kOssBase + l.rb_rptr.offset, l.rb_cntl_wptr_overflow_clear,
                     l.rb_wptr_rb_overflow);
  AmdCoreIrqTable table;
  Recorder rec;
  CHECK(table.add(0x14, 181, &Recorder::on, &rec));
  table.seal();
  Producer p{memory, &b.wb, static_cast<uint32_t>((ring.wptr_address() - kWbGpu) / 4), false};
  // The ring filled up: 32 entries written over 10 old ones; the write pointer is at 10 entries, with RB_OVERFLOW.
  for (uint32_t i = 0; i < 42; ++i) p.push(iv_words(0x14, 181, 0, i));
  p.publish(1);
  b.bar.poke(at(l.rb_wptr), p.wptr | 1);
  // WPTR_OVERFLOW_CLEAR clears RB_OVERFLOW in the register and in the copy.
  const uint32_t copy_slot = static_cast<uint32_t>((ring.wptr_address() - kWbGpu) / 4);
  b.bar.define(at(l.rb_cntl)).on_write([&](uint64_t v) {
    if (v & l.rb_cntl_wptr_overflow_clear.mask()) {
      b.bar.poke(at(l.rb_wptr), b.bar.peek(at(l.rb_wptr)) & ~1ull);
      b.wb.write(copy_slot, b.wb.read(copy_slot) & ~1u);
    }
  });
  const size_t cntl_writes = b.bar.writes_to(at(l.rb_cntl)).size();
  // The oldest intact entry is the one after the write pointer (entry 11 of the ring, data 11), up to the write pointer (entry 10).
  CHECK(ring.process(table) == 31 && ring.overflows() == 1);
  CHECK(rec.data0.size() == 31 && rec.data0.front() == 11 && rec.data0.back() == 41);
  const std::vector<uint64_t> cw = b.bar.writes_to(at(l.rb_cntl));
  CHECK(cw.size() == cntl_writes + 2 && (cw[cw.size() - 2] & l.rb_cntl_wptr_overflow_clear.mask()) && !(cw.back() & l.rb_cntl_wptr_overflow_clear.mask()));

  // The copy says overflow but the register does not: the register's pointer is used, nothing is cleared.
  rec.data0.clear();
  p.push(iv_words(0x14, 181, 0, 500));
  p.publish(1);
  b.bar.poke(at(l.rb_wptr), p.wptr);
  CHECK(ring.process(table) == 1 && ring.overflows() == 1 && rec.data0.size() == 1 && rec.data0[0] == 500);

  // VF: the read pointer is checked after the doorbell and written again up to 10 times.
  std::vector<uint32_t> m2(1024 / 4 + 2);
  IhRingConfig vf;
  vf.doorbell_slot = 0x40;
  vf.virtual_function = true;
  vf.bus_address = true;
  AmdCoreIhRing vring(vf, ArrayView<uint32_t>(m2.data(), m2.size()), kRing1Gpu, b.wb, b.mmio, &b.doorbells);
  CHECK(vring.init(1024) == IhError::kNone && vring.wptr_address() == kRing1Gpu + 1024 && vring.rptr_address() == kRing1Gpu + 1028);
  const uint32_t rptr_reg = 0x500;
  vring.set_registers(0x501, 0x502, rptr_reg, l.rb_cntl_wptr_overflow_clear, l.rb_wptr_rb_overflow);
  Producer vp{m2, nullptr, 256, true};
  vp.push(iv_words(0x14, 181, 0, 1));
  CHECK(vring.process(table) == 1 && b.doorbells.writes_to(0x40 * 4).size() == 11 && m2[257] == 32);   // never matched: 1 + 10
  b.bar.define(rptr_reg * 4).on_read([](uint64_t) -> uint64_t { return 64; });
  vp.push(iv_words(0x14, 181, 0, 2));
  CHECK(vring.process(table) == 1 && b.doorbells.writes_to(0x40 * 4).size() == 12);                   // matched at once

  // VF in SR-IOV runtime: an overflow stops read-pointer updates and asks for recovery.
  std::vector<uint32_t> m3(1024 / 4);
  IhRingConfig rt;
  rt.doorbell_slot = 0x60;
  rt.virtual_function = true;
  rt.sriov_runtime = true;
  AmdCoreIhRing rring(rt, ArrayView<uint32_t>(m3.data(), m3.size()), kRing0Gpu, b.wb, b.mmio, &b.doorbells);
  CHECK(rring.init(1024) == IhError::kNone);
  rring.set_registers(0x601, 0x602, 0x603, l.rb_cntl_wptr_overflow_clear, l.rb_wptr_rb_overflow);
  b.bar.poke(0x602 * 4, 32 | 1);
  Producer rp{m3, &b.wb, static_cast<uint32_t>((rring.wptr_address() - kWbGpu) / 4), false};
  rp.push(iv_words(0x14, 181, 0, 1), 1);
  CHECK(rring.process(table) == 0 && rring.recovery_needed() && b.doorbells.writes_to(0x60 * 4).empty());
  CHECK(rring.process(table) == 0);   // stays stopped until the recovery
  rring.clear_recovery();
  b.bar.poke(0x602 * 4, 32);
  b.bar.poke(0x603 * 4, 32);   // the VF's read pointer took the doorbell
  CHECK(rring.process(table) == 1 && b.doorbells.writes_to(0x60 * 4).size() == 1);
}

void test_bus_address_and_failures() {
  Bench b;
  const reg::IhLayout& l = reg::kIhOsssys4;
  std::vector<uint32_t> memory(4096 / 4 + 2);
  IhRingConfig c;
  c.bus_address = true;
  c.use_doorbell = false;
  AmdCoreIhRing ring(c, ArrayView<uint32_t>(memory.data(), memory.size()), 0x12'3456'7800ull, b.wb, b.mmio, nullptr);
  CHECK(ring.init(4096) == IhError::kNone && b.wb.used() == 0);
  AmdCoreIh ih(b.mmio, l, ArrayView<const uint32_t>(kBases, 2));
  Platform platform;
  IhInitConfig config;
  config.direct_firmware_load = true;
  config.msi = false;
  config.dgpu = false;
  CHECK(ih.init(config, platform, &ring, nullptr, nullptr) == IhInitError::kNone);
  const uint32_t cntl = b.bar.peek(at(l.rb_cntl));
  CHECK(((cntl & l.rb_cntl_mc_space.mask()) >> l.rb_cntl_mc_space.shift) == 2 && !(cntl & l.rb_cntl_rptr_rearm.mask()));
  CHECK(b.bar.peek(at(l.chicken)) == l.chicken_mc_space_gpa_enable.mask());
  CHECK(b.bar.peek(at(l.rb_base_hi)) == 0 && b.bar.peek(at(l.rb_base)) == 0x1234'5678u);
  CHECK(b.bar.peek(at(l.rb_wptr_addr_lo)) == 0x3456'7800u + 4096 && b.bar.peek(at(l.rb_wptr_addr_hi)) == 0x12);
  CHECK(b.bar.peek(at(l.doorbell_rptr)) == 0);
  // Without a doorbell the read pointer goes to IH_RB_RPTR.
  AmdCoreIrqTable table;
  table.seal();
  Producer p{memory, nullptr, 1024, true};
  p.push(iv_words(1, 2, 0, 0));
  CHECK(ring.process(table) == 1 && b.bar.peek(at(l.rb_rptr)) == 32 && memory[1025] == 32 && ring.unhandled() == 1);

  // Failures.
  CHECK(ih.init(config, platform, nullptr, nullptr, nullptr) == IhInitError::kNoRing0);
  std::vector<uint32_t> small(64);
  IhRingConfig bad;
  AmdCoreIhRing r(bad, ArrayView<uint32_t>(small.data(), small.size()), kRing0Gpu, b.wb, b.mmio, nullptr);
  CHECK(r.init(256) == IhError::kBadConfig);                    // doorbell without a doorbell space
  bad.use_doorbell = false;
  AmdCoreIhRing r2(bad, ArrayView<uint32_t>(small.data(), small.size()), kRing0Gpu, b.wb, b.mmio, nullptr);
  CHECK(r2.init(512) == IhError::kBadConfig && r2.init(96) == IhError::kBadConfig && r2.init(16) == IhError::kBadConfig);
  AmdCoreIhRing r3(bad, ArrayView<uint32_t>(small.data(), small.size()), kRing0Gpu + 0x40, b.wb, b.mmio, nullptr);
  CHECK(r3.init(256) == IhError::kBadConfig);                   // not 256-byte aligned
  CHECK(r2.process(table) == 0 && !r2.pending());
  AmdCoreIhRing r4(bad, ArrayView<uint32_t>(small.data(), small.size()), kRing0Gpu, b.wb, b.mmio, nullptr);
  CHECK(r4.init(256) == IhError::kNone);
  CHECK(ih.init(config, platform, &ring, &r4, nullptr) == IhInitError::kBadRing);   // index 0 given as ring 1
  // OSSSYS 7 has no ring 2.
  IhRingConfig c2;
  c2.index = 2;
  c2.use_doorbell = false;
  AmdCoreIhRing r5(c2, ArrayView<uint32_t>(small.data(), small.size()), kRing0Gpu, b.wb, b.mmio, nullptr);
  CHECK(r5.init(256) == IhError::kNone);
  AmdCoreIh ih7(b.mmio, reg::kIhOsssys7, ArrayView<const uint32_t>(kBases, 2));
  CHECK(ih7.init(config, platform, &ring, nullptr, &r5) == IhInitError::kMissingRegister);
  platform.bus_master_ok = false;
  CHECK(ih7.init(config, platform, &ring, nullptr, nullptr) == IhInitError::kBusMaster && !ih7.enabled());
  // Out of write-back slots.
  std::vector<uint32_t> held;
  while (true) {
    const Optional<uint32_t> s = b.wb.allocate();
    if (!s) break;
    held.push_back(s.value());
  }
  b.wb.free(held.back());
  IhRingConfig wbc;
  wbc.use_doorbell = false;
  AmdCoreIhRing r6(wbc, ArrayView<uint32_t>(small.data(), small.size()), kRing0Gpu, b.wb, b.mmio, nullptr);
  CHECK(r6.init(256) == IhError::kNoWriteback && b.wb.used() == 1023);
}

struct Pumped {
  AmdCoreIh* ih;
  AmdCoreIrqTable* table;
  uint32_t handled = 0;
  static void run(void* self) {
    Pumped* p = static_cast<Pumped*>(self);
    __atomic_fetch_add(&p->handled, p->ih->process_all(*p->table), __ATOMIC_RELEASE);
  }
  // With a thread the work runs there; without one pump() runs it here.
  bool wait_for(uint32_t count, hardware::driver::DeferredWork& work) {
    for (int i = 0; i < 2000; ++i) {
      if (!work.threaded()) (void)work.pump();
      if (__atomic_load_n(&handled, __ATOMIC_ACQUIRE) >= count) return true;
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return false;
  }
};

void test_interrupt_routine() {
  Bench b;
  const reg::IhLayout& l = reg::kIhOsssys6;
  std::vector<uint32_t> memory(1024 / 4);
  IhRingConfig c;
  c.doorbell_slot = 0x20;
  AmdCoreIhRing ring(c, ArrayView<uint32_t>(memory.data(), memory.size()), kRing0Gpu, b.wb, b.mmio, &b.doorbells);
  CHECK(ring.init(1024) == IhError::kNone);
  AmdCoreIh ih(b.mmio, l, ArrayView<const uint32_t>(kBases, 2));
  Platform platform;
  CHECK(ih.init(IhInitConfig{}, platform, &ring, nullptr, nullptr) == IhInitError::kNone);
  AmdCoreIrqTable table;
  Recorder rec;
  CHECK(table.add(0x14, 181, &Recorder::on, &rec));
  table.seal();
  drivertest::FakeInterruptLines lines;
  hardware::driver::DeferredWork work;
  Pumped pumped{&ih, &table};
  (void)work.start("ih", &Pumped::run, &pumped);
  CHECK(ih.attach(lines, 7, work) && lines.attached(7) == 1);
  CHECK(!lines.raise(7));                            // nothing pending: not ours
  Producer p{memory, &b.wb, static_cast<uint32_t>((ring.wptr_address() - kWbGpu) / 4), false};
  p.push(iv_words(0x14, 181, 0, 77));
  CHECK(lines.raise(7) && pumped.wait_for(1, work) && rec.data0.back() == 77);
  work.stop();
  ih.detach(lines, 7);
  CHECK(lines.attached(7) == 0);
  lines.refuse_attach = true;
  CHECK(!ih.attach(lines, 8, work));
}

}  // namespace

int main() {
  test_decode();
  test_classify();
  test_vm_fault();
  test_table();
  test_init_and_process();
  test_overflow_and_vf();
  test_bus_address_and_failures();
  test_interrupt_routine();
  if (g_failed) {
    printf("AmdCoreIhTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdCoreIhTest: all passed\n");
  return 0;
}
