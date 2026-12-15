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

#pragma once
// A pretend Intel NPU for the tests of its driver: registers with power and reset behaviour, an SMMU that walks the page tables the host built, and a firmware that
// boots from what the host prepared, answers messages and runs job queues. Rig is a machine with one and the driver's device object on it.
#include <sys/mman.h>
#include <algorithm>
#include <deque>
#include <functional>
#include <map>
#include <set>
#include <vector>
#include "Hardware/Clock/IClock.hpp"
#include "Hardware/NeuralProcessingUnit/Intel/IntelNpuDevice.hpp"

using namespace hardware;

struct TestAllocator final : allocators::IAllocator {
  std::map<void*, size_t> dma;
  int dma_budget = -1;
  void* allocate(uint64_t size) override { return malloc(size); }
  void* allocate_aligned(uint64_t size, uint64_t alignment) override { const uint64_t al = alignment < 16 ? 16 : alignment; return aligned_alloc(al, (size + al - 1) / al * al); }
  void* allocate_dma(uint64_t size, uint64_t) override {
    if (dma_budget == 0) return nullptr;
    if (dma_budget > 0) --dma_budget;
    const size_t rounded = (size + 4095) / 4096 * 4096;
    void* p = mmap(nullptr, rounded, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_32BIT, -1, 0);
    if (p == MAP_FAILED) return nullptr;
    dma[p] = rounded;
    return p;
  }
  void deallocate(void* ptr) override {
    if (!ptr) return;
    auto it = dma.find(ptr);
    if (it != dma.end()) { munmap(ptr, it->second); dma.erase(it); } else free(ptr);
  }
};

struct SimBar final : INpuRegisters {
  std::map<uint64_t, uint32_t> regs;
  std::map<uint64_t, uint64_t> writes64;
  std::set<uint64_t> touched;
  std::vector<std::function<void(uint64_t, uint32_t)>> on_write;
  std::vector<std::function<bool(uint64_t, uint32_t*)>> on_read;
  bool chaos = false;
  uint64_t rng = 0x9E3779B97F4A7C15ull;
  uint32_t read32(uint64_t offset) override {
    touched.insert(offset);
    uint32_t v = 0;
    for (auto& h : on_read) if (h(offset, &v)) return v;
    if (chaos) { rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17; return static_cast<uint32_t>(rng); }
    auto it = regs.find(offset);
    return it == regs.end() ? 0 : it->second;
  }
  void write32(uint64_t offset, uint32_t value) override {
    touched.insert(offset);
    regs[offset] = value;
    for (auto& h : on_write) h(offset, value);
  }
  void write64(uint64_t offset, uint64_t value) override {
    touched.insert(offset);
    writes64[offset] = value;
    regs[offset] = static_cast<uint32_t>(value);
    regs[offset + 4] = static_cast<uint32_t>(value >> 32);
  }
};

static uint32_t ld32(const uint8_t* p) { return p[0] | (p[1] << 8) | (p[2] << 16) | (uint32_t{p[3]} << 24); }
static uint64_t ld64(const uint8_t* p) { return ld32(p) | (uint64_t{ld32(p + 4)} << 32); }
static void st32(uint8_t* p, uint32_t v) { for (int i = 0; i < 4; ++i) p[i] = static_cast<uint8_t>(v >> (8 * i)); }
static void st16(uint8_t* p, uint16_t v) { p[0] = static_cast<uint8_t>(v); p[1] = static_cast<uint8_t>(v >> 8); }
static void put32(std::vector<uint8_t>& b, size_t off, uint32_t v) { st32(b.data() + off, v); }
static void put64(std::vector<uint8_t>& b, size_t off, uint64_t v) { st32(b.data() + off, static_cast<uint32_t>(v)); st32(b.data() + off + 4, static_cast<uint32_t>(v >> 32)); }

constexpr uint32_t kSlot = 192;
constexpr uint64_t kCr0 = IntelNpuMmu::kRegCr0;

// The whole pretend NPU.
struct SimNpu {
  IntelNpuPlatform platform;
  SimBar ip, btrs;
  bool mtl;
  // behaviours to provoke
  bool wp_stuck = false, island_stuck = false, cpu_noc_refused = false, mmu_cr0_dead = false, fw_silent = false, fw_no_ready = false, jobs_stall = false;
  uint32_t job_status = 0, fail_type = 0, force_result = 0;
  std::function<uint32_t(uint32_t ssid, uint64_t commands)> run_job;   // carries a job out and gives its status; without it jobs are done at once
  // state
  bool powered = false, alive = false;
  uint32_t resets = 0, d0i3_entries = 0, cpu_starts = 0, wp_disables = 0, tx_count = 0;
  uint64_t entry_seen = 0;
  bool entry_has_image = false, boot_params_ok = false;
  uint32_t boot_cr0_when_started = 0;
  // smmu
  std::map<uint32_t, uint64_t> cd_w0, cd_ttb;
  std::map<uint64_t, uint64_t> tlb;
  uint32_t evt_prod = 0, evt_cons = 0, icb_extra = 0;
  uint32_t cfgi = 0, tlbi_asid = 0;
  // firmware
  std::deque<uint32_t> fifo;
  uint64_t rx_vpu = 0;
  uint32_t rx_size = 0, rx_next = 0, overruns = 0;
  std::vector<IntelNpuJsmMessage> requests;
  uint32_t resets_engine = 0, resumes = 0, heartbeat = 0x1000;
  struct Db { uint32_t id, ssid; uint64_t base, size; };
  std::vector<Db> dbs;
  std::vector<uint32_t> doorbells;
  std::vector<uint8_t> image_expect;

  explicit SimNpu(uint16_t device_id) : platform(intel_npu_platform(device_id)), mtl(platform.buttress == IntelNpuButtress::Mtl) {
    btrs.regs[mtl ? 0x24 : 0x174] = 0x1008;
    btrs.regs[mtl ? 0x28 : 0x178] = 0x30;
    if (!mtl) btrs.regs[0x150] = 0x1;
    ip.regs[0x108] = 0x00010203;
    ip.regs[0x10C] = 0x42;
    btrs.on_write.push_back([this](uint64_t off, uint32_t v) { btrs_write(off, v); });
    ip.on_write.push_back([this](uint64_t off, uint32_t v) { ip_write(off, v); });
    ip.on_read.push_back([this](uint64_t off, uint32_t* v) { return ip_read(off, v); });
  }

  void btrs_write(uint64_t off, uint32_t v) {
    const uint64_t cmd = mtl ? 0x14 : 0x13C;
    if (off == cmd && (v & 1)) {
      if (wp_stuck) return;
      btrs.regs[cmd] = v & ~1u;
      const uint32_t p1 = btrs.regs[mtl ? 0x0C : 0x134];
      const bool enable = (p1 & 0xFFFF) != 0 && (mtl || (btrs.regs[0x138] >> 16) != 0);
      const uint64_t status = mtl ? 0x44 : 0x154;
      btrs.regs[status] = (btrs.regs[status] & ~1u) | (enable ? 1u : 0u) | (mtl ? 2u : 0u);
      if (!mtl) btrs.regs[status] |= 2u;
      if (mtl) btrs.regs[0x40] = enable ? 2u : 0u; else btrs.regs[0x14C] = btrs.regs[0x138] >> 16;
      if (!mtl && enable) btrs.regs[0x154] |= (1u << 6);
      powered = enable;
      if (!enable) ++wp_disables;
    }
    if (off == (mtl ? 0x60u : 0x164u)) {
      btrs.regs[off] = v & ~1u;
      if (v & 4) ++d0i3_entries;
    }
    if (off == (mtl ? 0x50u : 0x160u) && (v & 1)) {   // IP reset: the chip loses everything
      btrs.regs[off] = v & ~1u;
      ++resets;
      powered = false; alive = false;
      fifo.clear();
      cd_w0.clear(); cd_ttb.clear(); tlb.clear();
      for (uint64_t r : {kCr0, uint64_t{IntelNpuMmu::kRegCr0Ack}, uint64_t{IntelNpuMmu::kRegIrqCtrl}, uint64_t{IntelNpuMmu::kRegIrqCtrlAck}}) ip.regs[r] = 0;
      evt_prod = evt_cons = 0; icb_extra = 0;
      ip.regs[IntelNpuMmu::kRegEvtqProdSec] = 0;
      ip.regs[0x154] = ip.regs[0x158] = ip.regs[0x160] = ip.regs[0x164] = 0;
      ip.regs[0x30024] = ip.regs[0x3002C] = 0;
      ip.regs[0x01010030] = ip.regs[0x01010034] = 0;
    }
  }

  bool ip_read(uint64_t off, uint32_t* v) {
    if (off == IntelNpuIpc::kRxFifoStatus) { *v = static_cast<uint32_t>(fifo.size() > 255 ? 255 : fifo.size()) << 16; return true; }
    if (off == IntelNpuIpc::kRxFifoAddress) { if (fifo.empty()) *v = 0; else { *v = fifo.front(); fifo.pop_front(); } return true; }
    if (off == IntelNpuIrq::kIcbStatus0) { *v = (fifo.empty() ? 0u : 0x10u) | (evt_prod != evt_cons ? 0x20u : 0u) | icb_extra; return true; }
    return false;
  }

  void ip_write(uint64_t off, uint32_t v) {
    // the Hw sequences (power island, NoC queues, host subsystem)
    if (off == 0x154) ip.regs[0x158] = v;
    if (off == 0x160 && !(platform.ip == IntelNpuIp::Ip37xx && false)) ip.regs[0x164] = v;
    if (off == 0x30024 && !island_stuck) ip.regs[0x3002C] = v;
    if (off == 0x01010030 && !cpu_noc_refused) ip.regs[0x01010034] = v;
    if (off == IntelNpuIrq::kIcbClear0) icb_extra &= ~v;
    // SMMU
    if (off == kCr0 && !mmu_cr0_dead) ip.regs[IntelNpuMmu::kRegCr0Ack] = v;
    if (off == IntelNpuMmu::kRegIrqCtrl) ip.regs[IntelNpuMmu::kRegIrqCtrlAck] = v;
    if (off == IntelNpuMmu::kRegCmdqProd) process_commands();
    if (off == IntelNpuMmu::kRegEvtqConsSec) evt_cons = v & 0x1F;
    // CPU start
    if (platform.ip == IntelNpuIp::Ip37xx) {
      if (off == 0x41040 && (v & 1)) cpu_start(uint64_t{v & ~1u} << 9);
    } else {
      if (off == 0x40040 && (v & 1)) cpu_start(ip.writes64[0x40040] >> 3);
    }
    // TX FIFO
    if (off == (platform.ip == IntelNpuIp::Ip37xx ? IntelNpuIpc::kTx37xx : IntelNpuIpc::kTxLater)) on_tx(v);
    // doorbells
    const uint64_t db_base = platform.ip == IntelNpuIp::Ip37xx ? IntelNpuDoorbells::kBase37xx : IntelNpuDoorbells::kBaseLater;
    if (off >= db_base && off < db_base + 256 * IntelNpuDoorbells::kStride && ((off - db_base) % IntelNpuDoorbells::kStride) == 0 && v == 1)
      on_doorbell(static_cast<uint32_t>((off - db_base) / IntelNpuDoorbells::kStride));
  }

  // ---- SMMU ----
  void process_commands() {
    if (!(ip.regs[kCr0] & IntelNpuMmu::kCr0CmdqEn) || mmu_cr0_dead) return;
    const uint64_t base = ip.writes64[IntelNpuMmu::kRegCmdqBase] & (((1ull << 52) - 1) & ~0x1Full);
    const uint32_t prod = ip.regs[IntelNpuMmu::kRegCmdqProd] & 0x1F;
    uint32_t cons = ip.regs[IntelNpuMmu::kRegCmdqCons] & 0xFFFFFF;
    while (cons != prod) {
      const uint64_t* q = reinterpret_cast<const uint64_t*>(base) + (cons & 15) * 2;
      const uint32_t op = q[0] & 0xFF;
      if (op == IntelNpuMmu::kCmdCfgiAll) { ++cfgi; cd_w0.clear(); cd_ttb.clear(); }
      else if (op == IntelNpuMmu::kCmdTlbiNsnhAll) tlb.clear();
      else if (op == IntelNpuMmu::kCmdTlbiNhAsid) {
        ++tlbi_asid;
        const uint32_t asid = static_cast<uint32_t>(q[0] >> 48);
        for (auto it = tlb.begin(); it != tlb.end();) it = (it->first >> 48) == asid ? tlb.erase(it) : std::next(it);
      } else if (op != IntelNpuMmu::kCmdSync) { ip.regs[IntelNpuMmu::kRegCmdqCons] = cons | (1u << 24); return; }
      cons = (cons + 1) & 0x1F;
    }
    ip.regs[IntelNpuMmu::kRegCmdqCons] = cons;
  }
  void report(uint32_t op, uint32_t sid, uint32_t ssid, uint64_t va) {
    if (!(ip.regs[kCr0] & IntelNpuMmu::kCr0EvtqEn)) return;
    const uint64_t base = ip.writes64[IntelNpuMmu::kRegEvtqBase] & (((1ull << 52) - 1) & ~0x1Full);
    uint32_t* e = reinterpret_cast<uint32_t*>(base) + (evt_prod & 15) * 8;
    e[0] = op | (ssid << 12); e[1] = sid; e[2] = e[3] = 0; e[4] = static_cast<uint32_t>(va); e[5] = static_cast<uint32_t>(va >> 32); e[6] = 0x1000; e[7] = 0;
    evt_prod = (evt_prod + 1) & 0x1F;
    ip.regs[IntelNpuMmu::kRegEvtqProdSec] = evt_prod;
  }
  bool translate(uint32_t sid, uint32_t ssid, uint64_t va, bool write, uint64_t* pa, bool quiet = false) {
    auto fault = [&](uint32_t op) { if (!quiet) report(op, sid, ssid, va); return false; };
    if (!(ip.regs[kCr0] & IntelNpuMmu::kCr0SmmuEn)) return false;
    const uint64_t key = (uint64_t{ssid} << 48) | (va >> 12);
    uint64_t leaf = 0;
    auto cached = tlb.find(key);
    if (cached != tlb.end()) leaf = cached->second;
    else {
      if (sid >= IntelNpuMmu::kStreams) return fault(IntelNpuMmu::kEvtBadStreamId);
      const uint64_t strtab = ip.writes64[IntelNpuMmu::kRegStrtabBase] & (((1ull << 52) - 1) & ~0x3Full);
      const uint64_t* ste = reinterpret_cast<const uint64_t*>(strtab) + sid * 8;
      if (!(ste[0] & 1) || ((ste[0] >> 1) & 7) != 5) return fault(IntelNpuMmu::kEvtBadSte);
      if (ssid >= (1u << (ste[0] >> 59))) return fault(IntelNpuMmu::kEvtBadSubstreamId);
      if (!cd_w0.count(ssid)) {
        const uint64_t* cd = reinterpret_cast<const uint64_t*>(ste[0] & (((1ull << 52) - 1) & ~0x3Full)) + ssid * 8;
        cd_w0[ssid] = cd[0]; cd_ttb[ssid] = cd[1] & (((1ull << 52) - 1) & ~0xFull);
      }
      if (!((cd_w0[ssid] >> 31) & 1)) return fault(IntelNpuMmu::kEvtBadCd);
      uint64_t table = cd_ttb[ssid];
      for (int shift : {39, 30, 21}) {
        const uint64_t e = reinterpret_cast<const uint64_t*>(table)[(va >> shift) & 511];
        if ((e & 3) != 3) return fault(IntelNpuMmu::kEvtTranslation);
        table = e & IntelNpuPageTable::kAddressMask;
      }
      leaf = reinterpret_cast<const uint64_t*>(table)[(va >> 12) & 511];
      if ((leaf & 3) != 3) return fault(IntelNpuMmu::kEvtTranslation);
      tlb[key] = leaf;
    }
    if (write && (leaf & IntelNpuPageTable::kReadOnly)) return fault(IntelNpuMmu::kEvtPermission);
    *pa = (leaf & IntelNpuPageTable::kAddressMask) | (va & 0xFFF);
    return true;
  }
  // The firmware's view of memory: a range in the global context that must be contiguous in host memory.
  uint8_t* host(uint64_t vpu, uint32_t size, uint32_t ssid = 0) {
    uint64_t a = 0, b = 0;
    if (size == 0 || !translate(0, ssid, vpu, false, &a, true) || !translate(0, ssid, vpu + size - 1, false, &b, true) || b != a + size - 1) return nullptr;
    return reinterpret_cast<uint8_t*>(a);
  }

  // ---- firmware ----
  void cpu_start(uint64_t entry) {
    ++cpu_starts;
    entry_seen = entry;
    boot_cr0_when_started = ip.regs[kCr0];
    if (!powered) return;
    alive = true;
    uint64_t pa = 0;
    entry_has_image = translate(0, 0, entry, false, &pa, true) && !image_expect.empty() && std::equal(image_expect.begin(), image_expect.begin() + 16, reinterpret_cast<const uint8_t*>(pa));
    // The boot parameters sit in the first page of the runtime range, as the header says; the sim finds them through the MMU like the real firmware.
    const uint8_t* bp = host(boot_params_addr, 4096);
    boot_params_ok = bp && ld32(bp) == 0x10000 && ld32(bp + 800) == 8 && ld32(bp + 804) == 0x30;
    if (!boot_params_ok || fw_no_ready) return;
    rx_vpu = ld64(bp + 256);
    rx_size = ld32(bp + 264) * 2;
    rx_next = 0;
    deliver(IntelNpuIpc::kBootChannel, nullptr, IntelNpuIpc::kBootMessageData);
  }
  uint64_t boot_params_addr = 0;

  bool deliver(uint32_t channel, const IntelNpuJsmMessage* msg, uint32_t boot_data = 0) {
    const uint32_t slots = rx_size / kSlot;
    if (slots == 0) return false;
    const uint32_t slot = rx_next;
    uint8_t* base = host(rx_vpu + uint64_t{slot} * kSlot, kSlot);
    if (!base) return false;
    if (base[12] != 0 || base[64 + 12] != 0) { ++overruns; return false; }
    rx_next = (rx_next + 1) % slots;
    std::fill(base, base + kSlot, 0);
    st32(base, msg ? static_cast<uint32_t>(rx_vpu + slot * kSlot + 64) : boot_data);
    st32(base + 4, msg ? 128 : 0);
    st16(base + 8, static_cast<uint16_t>(channel));
    base[10] = 1; base[11] = 0; base[12] = 1;
    if (msg) { std::copy(msg->bytes, msg->bytes + 128, base + 64); st32(base + 64 + 12, 1); }
    fifo.push_back(static_cast<uint32_t>(rx_vpu + slot * kSlot));
    return true;
  }

  void on_tx(uint32_t slot_vpu) {
    ++tx_count;
    if (!alive || fw_silent) return;
    const uint8_t* p = host(slot_vpu, kSlot);
    if (!p) return;
    IntelNpuJsmMessage req;
    std::copy(p + 64, p + 64 + 128, req.bytes);
    requests.push_back(req);
    IntelNpuJsmMessage rsp;
    rsp.set_type(IntelNpuJsm::response_type(req.type()));
    rsp.set_request_id(req.request_id());
    rsp.set_result(req.type() == fail_type ? 2 : force_result);
    switch (req.type()) {
      case IntelNpuJsm::kQueryEngineHeartbeat: rsp.put64(8, ++heartbeat); break;
      case IntelNpuJsm::kRegisterDb:
        dbs.erase(std::remove_if(dbs.begin(), dbs.end(), [&](const Db& d) { return d.id == req.get32(0); }), dbs.end());
        dbs.push_back({req.get32(0), req.get32(20), req.get64(8), req.get32(16)});
        break;
      case IntelNpuJsm::kHwsRegisterDb:
        dbs.erase(std::remove_if(dbs.begin(), dbs.end(), [&](const Db& d) { return d.id == req.get32(0); }), dbs.end());
        dbs.push_back({req.get32(0), req.get32(4), req.get64(16), req.get64(24)});
        break;
      case IntelNpuJsm::kUnregisterDb:
        dbs.erase(std::remove_if(dbs.begin(), dbs.end(), [&](const Db& d) { return d.id == req.get32(0); }), dbs.end());
        break;
      case IntelNpuJsm::kEngineReset: ++resets_engine; break;
      case IntelNpuJsm::kHwsEngineResume: ++resumes; break;
      default: break;
    }
    deliver(p[8] | (p[9] << 8), &rsp);
  }

  void on_doorbell(uint32_t id) {
    doorbells.push_back(id);
    if (!alive || jobs_stall) return;
    const Db* db = nullptr;
    for (const Db& d : dbs) if (d.id == id) db = &d;
    if (!db) return;
    uint8_t* q = host(db->base, static_cast<uint32_t>(db->size));
    if (!q) return;
    const uint32_t entries = static_cast<uint32_t>((db->size - 64) / 64);
    uint32_t head = ld32(q + 4);
    const uint32_t tail = ld32(q + 8);
    while (head != tail && head < entries) {
      const uint8_t* e = q + 64 + head * 64;
      uint64_t pa = 0;
      if (!translate(0, db->ssid, ld64(e), false, &pa)) break;   // the job's commands are not mapped in its context: a fault, no completion
      IntelNpuJsmMessage done;
      done.set_type(IntelNpuJsm::kJobDone);
      const uint32_t status = job_status == 0 && run_job ? run_job(db->ssid, ld64(e)) : job_status;
      done.put32(4, id); done.put32(8, ld32(e + 8)); done.put32(12, status); done.put32(16, db->ssid); done.put64(24, 7);
      deliver(IntelNpuJsm::kChannelJobReturn, &done);
      head = (head + 1) % entries;
    }
    st32(q + 4, head);
  }
};

// A firmware file for `ip`, as in IntelNpuHwTest.
static std::vector<uint8_t> make_firmware(IntelNpuIp ip) {
  const uint64_t base = IntelNpuMemoryMap::for_ip(ip).runtime.start;
  const uint32_t image_size = 0x4000;
  std::vector<uint8_t> f(IntelNpuFirmware::kFileImageOffset + image_size);
  put32(f, 0, 1); put32(f, 4, 1);
  put64(f, 8, base + 0x2000); put32(f, 16, image_size); put64(f, 20, base + 0x2000);
  put64(f, 64, base + 0x1000); put32(f, 72, 32); put64(f, 76, base);
  put32(f, 84, (3u << 16) | 29); put32(f, 84 + 16, (3u << 16) | 34);
  put32(f, 148, 0x2000 + 0x10000); put32(f, 152, 0x1800);
  put32(f, 156, 0x3000); put32(f, 160, 0x5000);
  put64(f, 188, base + 0x2000); put32(f, 196, 0x1000);
  const char* v = "FW 2026.1 test";
  for (size_t i = 0; v[i]; ++i) f[4096 + i] = static_cast<uint8_t>(v[i]);
  for (size_t i = 0; i < image_size; ++i) f[IntelNpuFirmware::kFileImageOffset + i] = static_cast<uint8_t>(i * 7 + 1);
  return f;
}

struct Rig {
  TestAllocator alloc;
  SimNpu npu;
  std::vector<uint8_t> file;
  IntelNpuDeviceConfig config;
  UniquePointer<IntelNpuDevice> dev;
  explicit Rig(uint16_t id) : npu(id) {
    file = make_firmware(npu.platform.ip);
    npu.boot_params_addr = IntelNpuMemoryMap::for_ip(npu.platform.ip).runtime.start;
    npu.image_expect.assign(file.begin() + IntelNpuFirmware::kFileImageOffset, file.begin() + IntelNpuFirmware::kFileImageOffset + 16);
    config.ip = &npu.ip; config.buttress = &npu.btrs; config.allocator = &alloc;
    config.device_id = id; config.revision = 4; config.pci_bus = 3; config.snoop = true;
    config.boot_tries = 200; config.reply_tries = 200;
    dev = UniquePointer<IntelNpuDevice>::make(alloc, config);
  }
  IntelNpuDevice& d() { return *dev; }
  ConstByteView fw() const { return ConstByteView(file.data(), file.size()); }
  bool boot() { return d().load_firmware(fw()) == IntelNpuDeviceError::None && d().start(1789000000000000ull) == IntelNpuDeviceError::None; }
};

struct StepClock final : IClock {
  mutable uint64_t t = 0;
  uint64_t now_us() const override { return t += 100; }
  const char* name() const override { return "step"; }
  bool initialize() override { return true; }
  void shutdown() override {}
};
