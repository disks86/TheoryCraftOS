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

// NvTuringInstmem and NvTuringHost against the device model of tests/FakeNvTuringHost.hpp (TU104 and GA104 without GSP-RM), from
// docs/Hardware/Nvidia/TuringAndLater.md 4.3, 7.2, 9.1, 9.2, 9.6, 9.7, 10.2 to 10.10 and 15: instance memory through PRAMIN (shadows written
// out, page tables flushed word by word, save and restore, refusals), the bring-up of 7.2 in order with every register the document names
// (PMC, the FB set-up, the BAR binds with the BAR2 page tables walked by the model's MMU, the fault buffer through BAR2, the FIFO and its
// interrupt), kernel copy channels end to end (instance block in VRAM, USERD through BAR2, the GPFIFO consumer running the push buffer and
// the fence), faults routed to channel recovery and BAR rebinds, suspend, and the failure paths with everything undone.
#include <string.h>
#include <atomic>
#include <thread>
#include <vector>
#include "FakeNvTuringCheck.hpp"
#include "FakeNvTuringDisplayVbios.hpp"
#include "FakeNvTuringHost.hpp"
#include "FakeNvTuringPci.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringInstance.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoBits.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringHost.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringKinds.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringInstmem.hpp"

using namespace hardware::nv_turing;
using namespace nvturingtest;
namespace mf = hardware::nv_memfifo;
using F = NvTuringFifoStatus;
using M = NvTuringMemStatus;

namespace {

const NvTuringChip& chip(uint16_t chipset) { return *nv_turing_find_chip(chipset); }

mf::NvMemFifoVram vram_of(const NvTuringChip& c, FakeNvTuringHost& gpu) {
  mf::NvMemFifoVram v;
  CHECK(nv_turing_detect_vram(c, gpu.bar0, &v) == NvTuringBringUpStatus::Ok);
  return v;
}

uint32_t word(ConstByteView v, uint64_t offset) {
  return uint32_t(v[offset]) | uint32_t(v[offset + 1]) << 8 | uint32_t(v[offset + 2]) << 16 | uint32_t(v[offset + 3]) << 24;
}

// ---- NvTuringInstmem ----

void instmem() {
  FakeNvTuringHost gpu(0x164);
  const NvTuringChip& tu = chip(0x164);
  NvTuringInstmem mem(gpu.arena);
  CHECK(!mem.allocate(4096, 4096, true).has_value());   // not initialised
  CHECK(mem.init(tu, gpu.bar0, vram_of(tu, gpu)) == M::Ok);
  // A shadowed object: zero in VRAM and in its shadow; written out word by word through PRAMIN.
  for (uint32_t a = 0x40000; a < 0x50000; a += 4) gpu.set_vram32(a, 0xdeadbeefu);
  Optional<NvTuringVramObject> o = mem.allocate(100, 4096, true);
  CHECK(o.has_value() && o.value().bytes == 4096 && o.value().shadow.size() == 4096 && (o.value().address & 0xfff) == 0);
  const NvTuringVramObject obj = o.value();
  CHECK(obj.address >= 0x40000);   // the VGA reservation of the first 256 KiB stays out
  CHECK(gpu.vram32(obj.address) == 0 && gpu.vram32(obj.address + 0xffc) == 0);
  CHECK(mf::nvmf_store32(obj.shadow, 0x10, 0x0000face));
  CHECK(mf::nvmf_store32(obj.shadow, 0x200, 0x12345678));
  CHECK(gpu.vram32(obj.address + 0x10) == 0);   // only the shadow
  CHECK(mem.write_out(obj, 0x10, 4) == M::Ok);
  CHECK(gpu.vram32(obj.address + 0x10) == 0xface && gpu.vram32(obj.address + 0x200) == 0);
  CHECK(mem.vram_written(obj.address, ConstByteView(obj.shadow.data(), 4096)));
  CHECK(gpu.vram32(obj.address + 0x200) == 0x12345678);
  // The PRAMIN window was moved to the object's MiB and put back.
  CHECK(gpu.regs.peek(0x001700) == 0);
  // The GPU writes the object (a RAMFC save); read_in and save bring it into the shadow.
  gpu.set_vram32(obj.address + 0x48, 0xabcd0000u);
  CHECK(mem.read_in(obj, 0x48, 4) == M::Ok && word(obj.shadow, 0x48) == 0xabcd0000u);
  gpu.set_vram32(obj.address + 0x4c, 0x77);
  CHECK(mem.save() == M::Ok && word(obj.shadow, 0x4c) == 0x77);
  // Resume after VRAM was lost: restore writes every shadow back.
  for (uint32_t off = 0; off < 4096; off += 4) gpu.set_vram32(obj.address + off, 0x55555555u);
  CHECK(mem.restore() == M::Ok);
  CHECK(gpu.vram32(obj.address + 0x10) == 0xface && gpu.vram32(obj.address + 0x48) == 0xabcd0000u && gpu.vram32(obj.address + 0x8) == 0);
  // Refusals: unaligned or outside the object, an unknown object.
  CHECK(mem.write_out(obj, 2, 4) == M::BadArgument);
  CHECK(mem.write_out(obj, 0, 4097) == M::BadArgument);
  CHECK(mem.write_out(obj, 4096, 4) == M::BadArgument);
  NvTuringVramObject stranger = obj;
  stranger.address += 0x100000;
  stranger.handle = stranger.address;
  CHECK(mem.write_out(stranger, 0, 4) == M::BadArgument && !mem.release(stranger));
  CHECK(!mem.allocate(0, 4096, true).has_value() && !mem.allocate(4096, 3000, true).has_value());
  // A VRAM-only block leaves VRAM as it was and has no shadow.
  gpu.set_vram32(0x60000, 0x11111111u);
  Optional<NvTuringVramObject> raw = mem.allocate(0x10000, 0x10000, false);
  CHECK(raw.has_value() && raw.value().shadow.empty() && (raw.value().address & 0xffff) == 0);
  CHECK(mem.write_out(raw.value(), 0, 4) == M::BadArgument);
  CHECK(mem.counts().objects == 2 && mem.counts().bytes == 4096 + 0x10000);
  CHECK(mem.release(raw.value()) && mem.release(obj) && !mem.release(obj));
  CHECK(mem.counts().objects == 0);

  // Page tables: zero everywhere when allocated; after a change only the changed words go out.
  mf::NvMemFifoTable t;
  CHECK(mem.allocate_table(256, 256, &t) && t.view.size() == 256 && t.aperture == mf::NvMemFifoAperture::Vram);
  CHECK(gpu.vram32(t.address) == 0);
  const uint64_t before = mem.counts().words_written;
  CHECK(mf::nvmf_store32(t.view, 0x20, 0xaaaa0001u) && mf::nvmf_store32(t.view, 0x24, 0xbbbb0002u) && mf::nvmf_store32(t.view, 0x80, 7));
  mem.tables_written();
  CHECK(mem.table_error() == M::Ok);
  CHECK(gpu.vram32(t.address + 0x20) == 0xaaaa0001u && gpu.vram32(t.address + 0x24) == 0xbbbb0002u && gpu.vram32(t.address + 0x80) == 7);
  CHECK(mem.counts().words_written - before == 3);
  mem.tables_written();   // nothing changed: nothing written
  CHECK(mem.counts().words_written - before == 3);
  CHECK(mem.counts().tables == 1);
  mem.free_table(t);
  CHECK(mem.counts().tables == 0);
  // An address space over the table memory: its root lands in VRAM.
  {
    mf::NvMemFifoAddressSpace space(gpu.arena, mem);
    CHECK(nv_turing_space_init(tu, space, 0, uint64_t{1} << 40) == M::Ok);
    NvTuringMapping m;
    m.va = 0x200000;
    m.bytes = 0x2000;
    m.aperture = mf::NvMemFifoAperture::Vram;
    m.physical = 0x3000000;
    m.kind = kinds::kPitch;
    CHECK(nv_turing_map(tu, NvTuringMemoryConfig{}, space, m) == M::Ok);
    const Optional<mf::NvMemFifoPdb> pdb = space.pdb();
    CHECK(pdb.has_value());
    FakeNvTuringHost::Physical p;
    const uint32_t lo = uint32_t(pdb.value().address) | (1u << 10) | (1u << 11);
    CHECK(gpu.translate(lo, uint32_t(pdb.value().address >> 32), 0x201234, &p) && !p.system && p.address == 0x3001234);
    CHECK(!gpu.translate(lo, uint32_t(pdb.value().address >> 32), 0x203000, &p));
    space.shutdown();
  }
  CHECK(mem.counts().tables == 0);
  // Dead GPU: PRAMIN reads all-ones.
  gpu.set_dead(true);
  CHECK(!mem.allocate(4096, 4096, true).has_value());
  gpu.set_dead(false);
  mem.shutdown();
  CHECK(!mem.ready());
  // GSP-only chips have no host instance memory.
  NvTuringInstmem gh(gpu.arena);
  CHECK(gh.init(chip(0x180), gpu.bar0, vram_of(tu, gpu)) == M::Unsupported);
}

void sysmem_space() {
  uint8_t bytes[16] = {};
  NvTuringSysmemSpace s(ByteView(bytes, sizeof(bytes)));
  s.write32(4, 0x11223344u);
  CHECK(bytes[4] == 0x44 && s.read32(4) == 0x11223344u && s.read16(4) == 0x3344 && s.read8(7) == 0x11);
  s.write64(8, 0x0102030405060708ull);
  CHECK(s.read64(8) == 0x0102030405060708ull);
  CHECK(s.read32(2) == 0xffffffffu && s.read32(16) == 0xffffffffu && s.read(0, 3) == 0xffffff && s.length() == 16);
  s.write32(14, 0);   // misaligned: dropped
  CHECK(bytes[14] == 0x02);
}

// ---- NvTuringHost ----

struct Board {
  explicit Board(uint16_t chipset) : gpu(chipset), irq(gpu.bar0), tu(chip(chipset)) {
    CHECK(nv_turing_read_engines(tu, gpu.bar0, &engines) == NvTuringBringUpStatus::Ok);
    (void)irq.start(nullptr, nullptr, "nv-turing-test");
  }
  NvTuringHostSetup setup() {
    NvTuringHostSetup s;
    s.chip = &tu;
    s.bar0 = &gpu.bar0;
    s.bar2 = &gpu.bar2;
    s.bar1_bytes = FakeNvTuringHost::kBar1Bytes;
    s.bar2_bytes = FakeNvTuringHost::kBar2Bytes;
    s.time = &gpu.time;
    s.allocator = &gpu.arena;
    s.irq = &irq;
    s.engines = &engines;
    return s;
  }
  FakeNvTuringHost gpu;
  NvTuringIrq irq;
  const NvTuringChip& tu;
  NvTuringEngines engines;
};

void bring_up(uint16_t chipset) {
  Board b(chipset);
  NvTuringHost host(b.gpu.arena);
  const NvTuringHostResult r = host.start(b.setup());
  CHECK(r.ok());
  if (!r.ok()) {
    printf("  step %s: %s\n", nv_turing_host_step_name(r.step), r.text);
    return;
  }
  CHECK(host.running() && host.vram().size == (uint64_t{8} << 30));
  // 7.2 step 1.
  CHECK(b.gpu.regs.peek(0x000200) == 0xffffffffu);
  // Step 3: the flush page and the debug buffers.
  CHECK(b.gpu.regs.peek(0x100c10) != 0 && b.gpu.regs.peek(0x100cc8) != 0 && b.gpu.regs.peek(0x100ccc) != 0 &&
        b.gpu.regs.peek(0x100cc8) != b.gpu.regs.peek(0x100ccc));
  CHECK(b.gpu.regs.peek(0x1facc8) == b.gpu.regs.peek(0x100cc8) && b.gpu.regs.peek(0x1faccc) == b.gpu.regs.peek(0x100ccc));
  // Step 4: BAR2 and BAR1 bound to their blocks (9.6 step 2: MODE virtual, TARGET VRAM, DEBUG_CYA 0), the blocks written out to VRAM.
  CHECK(b.gpu.regs.peek(0xb80f48) == (0x80000000u | uint32_t(host.bar2_block() >> 12)));
  CHECK(b.gpu.regs.peek(0xb80f40) == (0x80000000u | uint32_t(host.bar1_block() >> 12)));
  const Optional<mf::NvMemFifoPdb> pdb = host.bar2_space()->pdb();
  CHECK(pdb.has_value() && (b.gpu.vram32(host.bar2_block() + 0x200) & 0xfffff000u) == uint32_t(pdb.value().address));
  CHECK((b.gpu.vram32(host.bar2_block() + 0x200) & (1u << 10)) != 0);   // VER2
  CHECK(b.gpu.vram32(host.bar2_block() + 0x208) == FakeNvTuringHost::kBar2Bytes - 1);
  // Step 5: the fault buffer at a BAR2 address, which the BAR2 tables in VRAM resolve to its system memory.
  CHECK(host.fault_buffer_va() != 0 && b.gpu.regs.peek(0xb83000) == uint32_t(host.fault_buffer_va()));
  CHECK((b.gpu.regs.peek(0xb83010) & 0x80000000u) != 0);
  FakeNvTuringHost::Physical p;
  CHECK(b.gpu.bar2_translate(host.fault_buffer_va(), &p) && p.system);
  CHECK(host.fault_vector() == FakeNvTuringHost::kFaultVector && b.irq.registered(FakeNvTuringHost::kFaultVector));
  // Step 6 and 9: the FIFO, a runlist per device-information runlist, the FIFO interrupt.
  CHECK(host.fifo().ready() && host.fifo().runlists().size() == (chipset >= 0x170 ? 2u : 3u));
  if (chipset >= 0x170) {
    CHECK(b.irq.registered(0xa1));
  } else {
    CHECK(b.irq.pmc_used() && b.irq.pmc_registered(8));
    CHECK((b.gpu.regs.peek(0xb65000) & 0x80000000u) != 0);   // 16: doorbell enable
  }
  host.stop();
  CHECK(!host.running() && (b.gpu.regs.peek(0xb80f48) & 0x80000000u) == 0 && (b.gpu.regs.peek(0xb80f40) & 0x80000000u) == 0);
  CHECK((b.gpu.regs.peek(0xb83010) & 0x80000000u) == 0 && !b.irq.registered(FakeNvTuringHost::kFaultVector));
  CHECK(host.instmem().counts().objects == 0 && host.instmem().counts().tables == 0);
  // Only the flush page stays (0x100c10 points at it until a reset).
  CHECK(b.gpu.arena.live_device_allocations() == 1);
  // A second start after stop works the same.
  CHECK(host.start(b.setup()).ok());
}

void copy_channel(uint16_t chipset) {
  Board b(chipset);
  NvTuringHost host(b.gpu.arena);
  CHECK(host.start(b.setup()).ok());
  const uint8_t ce = chipset >= 0x170 ? 0 : 2;   // TU104: CE0 is GRCOPY on the graphics runlist; CE2 has its own
  NvTuringHostChannel* ch = nullptr;
  if (chipset < 0x170) CHECK(host.create_copy_channel(0, &ch) == F::Unsupported && ch == nullptr);
  CHECK(host.create_copy_channel(7, &ch) == F::Unsupported);
  CHECK(host.create_copy_channel(ce, &ch) == F::Ok && ch != nullptr);
  if (ch == nullptr) return;
  CHECK(host.channels() == 1 && host.recovery().size() == 1);
  // The instance block in VRAM (10.2): the signature, the PDB of the kernel space, the CE method buffer and CE_CTX_VALID (9.2, 10.2).
  const uint64_t inst = ch->instance.address;
  CHECK(b.gpu.vram32(inst + 0x010) == 0x0000faceu);
  CHECK((b.gpu.vram32(inst + 0x200) & 0xfffff000u) == uint32_t(host.kernel_space()->pdb().value().address));
  CHECK(b.gpu.vram32(inst + 0x220) == uint32_t(ch->method_va) && (b.gpu.vram32(inst + 0x0ac) & (1u << 17)) != 0);
  CHECK(b.gpu.vram32(inst + 0x2a0 + 0x10) == 1);   // 16: an unused subcontext is INVALID
  // USERD in VRAM through BAR2: cleared by the bring-up (10.3).
  FakeNvTuringHost::Physical p;
  CHECK(b.gpu.bar2_translate(ch->userd_va, &p) && !p.system && p.address == ch->userd.address);
  // Submission end to end: methods for the copy engine on subchannel 4, then the fence; the model's PBDMA runs them.
  const uint32_t push[] = {0x20018000u | (0x0200 >> 2), 0x00000001u};   // INC, subchannel 4, one word to method 0x200
  uint32_t seq = 0;
  CHECK(host.submit(*ch, ArrayView<const uint32_t>(push, 2), &seq) == F::Ok && seq == 1);
  CHECK(b.gpu.entries_run() == 1 && b.gpu.bad_channels() == 0);
  CHECK(host.wait(*ch, seq, 1000) == F::Ok);
  bool engine_method = false, release = false;
  for (const FakeNvTuringHost::Method& m : b.gpu.methods()) {
    engine_method |= m.subchannel == 4 && m.method == 0x200 && m.value == 1 && m.channel == ch->channel.id();
    release |= m.method == 0x06c && (m.value & 7) == 1;
  }
  CHECK(engine_method && release);
  CHECK(b.gpu.vram32(ch->userd.address + 0x88) == 1 && b.gpu.vram32(ch->userd.address + 0x8c) == 1);   // GPGet caught up with GPPut
  // Many submissions wrap the push buffer (after waiting for the fence) and the ring.
  std::vector<uint32_t> big(4000, 0);
  for (uint32_t i = 0; i < big.size(); i += 2) big[i] = 0x20018000u | (0x0204 >> 2), big[i + 1] = i;
  for (uint32_t n = 0; n < 100; ++n) {
    CHECK(host.submit(*ch, ArrayView<const uint32_t>(big.data(), big.size()), &seq) == F::Ok);
  }
  CHECK(seq == 101 && host.wait(*ch, seq, 1000) == F::Ok && b.gpu.entries_run() == 101);
  std::vector<uint32_t> huge(kNvTuringHostPushBytes / 4, 0);
  CHECK(host.submit(*ch, ArrayView<const uint32_t>(huge.data(), huge.size()), &seq) == F::NoRoom);
  CHECK(host.submit(*ch, ArrayView<const uint32_t>(), &seq) == F::BadArgument);
  // A stuck engine: the fence never comes.
  b.gpu.hold = true;
  CHECK(host.submit(*ch, ArrayView<const uint32_t>(push, 2), &seq) == F::Ok);
  CHECK(host.wait(*ch, seq, 1000) == F::Timeout);
  b.gpu.hold = false;
  // Teardown gives every resource back.
  const NvTuringInstmemCounts with = host.instmem().counts();
  CHECK(host.destroy_channel(ch) == F::Ok);
  CHECK(host.channels() == 0 && host.recovery().size() == 0);
  CHECK(host.instmem().counts().objects == with.objects - 3);
  CHECK(host.destroy_channel(ch) == F::BadArgument);
  CHECK(host.destroy_channel(nullptr) == F::BadArgument);
  // Every kernel channel slot, then NoRoom.
  NvTuringHostChannel* all[kNvTuringHostChannels] = {};
  for (NvTuringHostChannel*& c : all) CHECK(host.create_copy_channel(ce, &c) == F::Ok);
  NvTuringHostChannel* extra = nullptr;
  CHECK(host.create_copy_channel(ce, &extra) == F::NoRoom && extra == nullptr);
  host.stop();
  CHECK(host.channels() == 0 && b.gpu.arena.live_device_allocations() == 1);
}

void faults() {
  Board b(0x164);
  NvTuringHost host(b.gpu.arena);
  CHECK(host.start(b.setup()).ok());
  NvTuringHostChannel* ch = nullptr;
  CHECK(host.create_copy_channel(2, &ch) == F::Ok && ch != nullptr);
  if (ch == nullptr) return;
  // A BAR2 fault (TU102 engine 0xc0, 9.7): the BAR is bound again.
  CHECK(b.gpu.inject_fault(0, 0, 0xc0, 2));
  const uint32_t binds = uint32_t(b.gpu.regs.peek(0xb80f48));
  b.gpu.regs.poke(0xb80f48, 0);   // as if the binding were lost
  b.irq.poll();
  CHECK(host.counts().faults == 1 && host.counts().bar_rebinds == 1 && b.gpu.regs.peek(0xb80f48) == binds);
  // A fault of the channel's instance block (HOST2, 0x22): its TSG is recovered and the channel killed for good.
  CHECK(b.gpu.inject_fault(ch->instance.address, 0, 0x22, 2));
  b.irq.poll();
  CHECK(host.counts().faults == 2 && host.counts().channels_killed == 1 && ch->channel.killed());
  CHECK((ch->killed_causes & kNvTuringKillMmuFault) != 0);
  uint32_t seq = 0;
  const uint32_t push[] = {0x20018000u | (0x0200 >> 2), 1};
  CHECK(host.submit(*ch, ArrayView<const uint32_t>(push, 2), &seq) == F::Killed);
  // A fault of an instance block nobody has: counted, nothing killed.
  CHECK(b.gpu.inject_fault(0x7000000, 0, 0x22, 2));
  b.irq.poll();
  CHECK(host.counts().faults == 3 && host.counts().channels_killed == 1 && host.recovery().counts().unmatched == 1);
  CHECK(host.destroy_channel(ch) == F::Ok);
}

void suspend() {
  Board b(0x164);
  NvTuringHost host(b.gpu.arena);
  CHECK(host.start(b.setup()).ok());
  NvTuringHostChannel* ch = nullptr;
  CHECK(host.create_copy_channel(2, &ch) == F::Ok);
  uint32_t seq = 0;
  const uint32_t push[] = {0x20018000u | (0x0200 >> 2), 1};
  CHECK(host.submit(*ch, ArrayView<const uint32_t>(push, 2), &seq) == F::Ok);
  CHECK(host.suspend() == F::Ok && !host.running() && host.channels() == 0);
  CHECK(host.start(b.setup()).ok());
  CHECK(host.create_copy_channel(2, &ch) == F::Ok);
  // A channel that never finishes: suspend reports it, and stops anyway.
  b.gpu.hold = true;
  CHECK(host.submit(*ch, ArrayView<const uint32_t>(push, 2), &seq) == F::Ok);
  CHECK(host.suspend() == F::Timeout && !host.running());
}

// 7.2 step 7 on the host (start_ctxsw): refused while stopped; a firmware source without the ACR files is reported (Files, the first
// name) and the host keeps running with its copy channels; the full chain against falcon models is NvTuringAcrTest.
struct NoFiles final : hardware::driver::IFirmwareSource {
  bool read(StringView, ByteBuffer&) override { return false; }
};

void ctxsw() {
  Board b(0x164);
  NvTuringHost host(b.gpu.arena);
  NoFiles files;
  CHECK(host.start_ctxsw(files, nullptr).status == hardware::nv_falcon::NvFalconStatus::Unsupported);
  CHECK(host.start(b.setup()).ok());
  const NvTuringInstmemCounts before = host.instmem().counts();
  const NvTuringAcrResult r = host.start_ctxsw(files, nullptr);
  CHECK(r.step == NvTuringAcrStep::Files && r.status == hardware::nv_falcon::NvFalconStatus::NoFirmware && r.missing.view().equals("nvidia/tu104/sec2/desc.bin"));
  CHECK(host.running() && !host.acr().running() && host.instmem().counts().objects == before.objects);
  NvTuringHostChannel* ch = nullptr;
  CHECK(host.create_copy_channel(2, &ch) == F::Ok);
  host.stop();
  CHECK(!host.running());
}

// Several kernel threads create, use and destroy channels at once while another one raises BAR2 faults and runs the interrupt path:
// every submission is run by the model and fenced, every channel is given back, and the rebinds leave BAR2 bound.
void threads(uint16_t chipset) {
  Board b(chipset);
  NvTuringHost host(b.gpu.arena);
  CHECK(host.start(b.setup()).ok());
  const uint8_t ce = chipset >= 0x170 ? 0 : 2;
  constexpr uint32_t kThreads = 4, kRounds = 3, kSubmits = 150;
  std::atomic<uint32_t> errors{0}, fenced{0};
  std::atomic<bool> done{false};
  std::thread faulter([&] {
    uint32_t n = 0;
    while (!done.load()) {
      if (n++ % 8 == 0) (void)b.gpu.inject_fault(0, 0, 0xc0, 2);
      b.irq.poll();
      std::this_thread::yield();
    }
  });
  std::vector<std::thread> workers;
  for (uint32_t t = 0; t < kThreads; ++t) {
    workers.emplace_back([&, t] {
      for (uint32_t round = 0; round < kRounds; ++round) {
        NvTuringHostChannel* ch = nullptr;
        if (host.create_copy_channel(ce, &ch) != F::Ok || ch == nullptr) {
          ++errors;
          continue;
        }
        uint32_t seq = 0;
        for (uint32_t i = 0; i < kSubmits; ++i) {
          const uint32_t push[] = {0x20018000u | (0x0200 >> 2), (t << 16) | i};
          if (host.submit(*ch, ArrayView<const uint32_t>(push, 2), &seq) != F::Ok) ++errors;
        }
        if (host.wait(*ch, seq, 100000) == F::Ok && seq == kSubmits) ++fenced;
        if (host.destroy_channel(ch) != F::Ok) ++errors;
      }
    });
  }
  for (std::thread& w : workers) w.join();
  done = true;
  faulter.join();
  CHECK(errors.load() == 0 && fenced.load() == kThreads * kRounds);
  CHECK(b.gpu.entries_run() == kThreads * kRounds * kSubmits && b.gpu.bad_channels() == 0);
  CHECK(host.channels() == 0 && host.counts().bar_rebinds >= 1 && (b.gpu.regs.peek(0xb80f48) & 0x80000000u) != 0);
  host.stop();
  CHECK(b.gpu.arena.live_device_allocations() == 1);
}

void failures() {
  // Missing parts and a GSP-only chip.
  {
    Board b(0x164);
    NvTuringHost host(b.gpu.arena);
    NvTuringHostSetup s = b.setup();
    s.bar2 = nullptr;
    CHECK(host.start(s).step == NvTuringHostStep::None);
    s = b.setup();
    s.bar2_bytes = 0x1000;
    CHECK(host.start(s).step == NvTuringHostStep::None);
    s = b.setup();
    s.chip = &chip(0x180);
    CHECK(host.start(s).step == NvTuringHostStep::None);
  }
  // A dead GPU stops at step 1.
  {
    Board b(0x164);
    NvTuringHost host(b.gpu.arena);
    b.gpu.set_dead(true);
    CHECK(host.start(b.setup()).step == NvTuringHostStep::Pmc);
    CHECK(b.gpu.arena.live_device_allocations() == 0);
  }
  // VRAM locked by VPR without a scrubber image: reported, VRAM stays locked, the bring-up goes on (7.2 step 2, as nouveau does).
  {
    Board b(0x164);
    b.gpu.regs.poke(0x1fa80c, 0x10);
    NvTuringHost host(b.gpu.arena);
    CHECK(host.start(b.setup()).ok() && host.vpr().locked && host.vpr().image_missing);
  }
  // The fault vector is taken: step 5 fails and everything before it is undone.
  {
    Board b(0x164);
    CHECK(b.irq.add(FakeNvTuringHost::kFaultVector, [](void*, uint32_t) { return true; }, nullptr, nullptr));
    NvTuringHost host(b.gpu.arena);
    const NvTuringHostResult r = host.start(b.setup());
    CHECK(r.step == NvTuringHostStep::Fault && !host.running());
    CHECK((b.gpu.regs.peek(0xb80f48) & 0x80000000u) == 0 && (b.gpu.regs.peek(0xb80f40) & 0x80000000u) == 0);
    CHECK((b.gpu.regs.peek(0xb83010) & 0x80000000u) == 0);
    CHECK(host.instmem().counts().objects == 0 && b.gpu.arena.live_device_allocations() == 1);
  }
  // System memory runs out at every allocation in turn: each start fails cleanly, and a later one succeeds.
  // Device memory only (the flush page, the fault buffer), then every allocation (shadows, page-table records, address spaces too);
  // AddressSanitizer reports anything a failed start leaves behind.
  for (const bool device_only : {true, false}) {
    uint32_t failed = 0;
    for (uint32_t n = 0; n < 2000; ++n) {
      Board b(0x164);
      NvTuringHost host(b.gpu.arena);
      b.gpu.arena.fail_after(n, device_only);
      const NvTuringHostResult r = host.start(b.setup());
      b.gpu.arena.clear_failures();
      if (r.ok()) break;
      ++failed;
      CHECK(!host.running() && host.instmem().counts().objects == 0 && host.instmem().counts().tables == 0);
      CHECK(b.gpu.arena.live_device_allocations() <= 1);
      CHECK((b.gpu.regs.peek(0xb80f48) & 0x80000000u) == 0 && (b.gpu.regs.peek(0xb83010) & 0x80000000u) == 0);
      CHECK(host.start(b.setup()).ok());
      host.stop();
    }
    CHECK(failed >= (device_only ? 2u : 20u));
  }
  // Out of memory while creating a channel: nothing kept.
  for (uint32_t n = 0; n < 3; ++n) {   // the ring, the push buffer, the fence slot
    Board b(0x164);
    NvTuringHost host(b.gpu.arena);
    CHECK(host.start(b.setup()).ok());
    const uint64_t live = b.gpu.arena.live_device_allocations();
    const uint32_t objects = host.instmem().counts().objects;
    b.gpu.arena.fail_after(n, true);
    NvTuringHostChannel* ch = nullptr;
    CHECK(host.create_copy_channel(2, &ch) == F::Failed && ch == nullptr);
    b.gpu.arena.clear_failures();
    CHECK(b.gpu.arena.live_device_allocations() == live && host.instmem().counts().objects == objects && host.channels() == 0);
    CHECK(host.create_copy_channel(2, &ch) == F::Ok);
  }
}

// The instance (checklist step 9): without a firmware source the host of 7.2 starts on a non-GSP chip, offers channels, is stopped by
// suspend and started again by resume; the boot display and a GPU whose BAR2 the platform does not map are left alone.
struct InstanceBoard final : hardware::driver::IRegisterSpaceSource {
  explicit InstanceBoard(uint16_t chipset) : gpu(chipset), pci(&gpu.time) {}
  hardware::driver::IRegisterSpace* open(uint64_t physical, uint64_t bytes) override {
    if (physical == pci.bars_[0].base && bytes <= 0x1000000) return &gpu.bar0;
    if (physical == pci.bars_[3].base && bytes <= FakeNvTuringHost::kBar2Bytes && map_bar2) return &gpu.bar2;
    return nullptr;
  }
  hardware::driver::DriverServices services() {
    hardware::driver::DriverServices s;
    s.allocator = &gpu.arena;
    s.register_spaces = this;
    s.time = &gpu.time;
    s.pci = &pci;
    return s;
  }
  FakeNvTuringHost gpu;
  FakeNvTuringPci pci;
  bool map_bar2 = true;
};

// The kernel's register mapper lending plain memory (BAR1 as the CPU would see it).
struct PlainMapper final : hardware::IRegisterMapper {
  bool map_registers(uint64_t, uint64_t length, hardware::MmioRegion* region) override {
    windows.emplace_back(length, 0);
    *region = hardware::MmioRegion(reinterpret_cast<uint64_t>(windows.back().data()), length);
    return true;
  }
  bool combine_writes(uint64_t, uint64_t) override {
    ++combined;
    return true;
  }
  std::vector<std::vector<uint8_t>> windows;
  int combined = 0;
};

void instance(uint16_t chipset) {
  {
    InstanceBoard board(chipset);
    NvTuringInstance inst(hardware::driver::DriverBindContext{board.services(), nullptr, board.pci.info_, 0});
    CHECK(inst.start());
    // Step 10 needs the CPU's mapping of BAR1, which these services do not lend.
    const char* want = "identified; host: running; display: not started: no CPU mapping of BAR1";
    if (strcmp(inst.status(), want) != 0) printf("  chipset %#x: %s\n", chipset, inst.status());
    CHECK(inst.running() && strcmp(inst.status(), want) == 0 && inst.host() != nullptr && inst.display() == nullptr);
    CHECK(inst.video_codec() == nullptr);   // no video without GSP-RM (13.1)
    NvTuringHost* host = inst.host();
    if (host == nullptr) return;
    NvTuringHostChannel* ch = nullptr;
    CHECK(host->create_copy_channel(chipset >= 0x170 ? 0 : 2, &ch) == F::Ok);
    uint32_t seq = 0;
    const uint32_t push[] = {0x20018000u | (0x0200 >> 2), 1};
    CHECK(ch != nullptr && host->submit(*ch, ArrayView<const uint32_t>(push, 2), &seq) == F::Ok && host->wait(*ch, seq, 1000) == F::Ok);
    CHECK(inst.suspend() && inst.host() == nullptr && (board.gpu.regs.peek(0xb80f48) & 0x80000000u) == 0);
    CHECK(inst.resume() && inst.host() != nullptr && inst.host()->channels() == 0);
    inst.stop();
    CHECK(inst.host() == nullptr && board.gpu.arena.live_device_allocations() == 0);
  }
  {
    // Step 10 through the instance: the VBIOS from the PROM window, the display over the host's VRAM and BAR1. This host model has no
    // display engine (no heads), so the display start fails at the engine and is undone; the host keeps running.
    InstanceBoard board(chipset);
    const std::vector<uint8_t> rom = turing_vbios();
    for (size_t i = 0; i + 4 <= rom.size(); i += 4) {
      uint32_t w = 0;
      memcpy(&w, rom.data() + i, 4);
      board.gpu.regs.poke(0x300000 + i, w);
    }
    PlainMapper mapper;
    hardware::driver::DriverServices services = board.services();
    services.registers = &mapper;
    NvTuringInstance inst(hardware::driver::DriverBindContext{services, nullptr, board.pci.info_, 0});
    CHECK(inst.start() && inst.host() != nullptr && inst.display() == nullptr && inst.host_display() == nullptr);
    const char* prefix = "identified; host: running; display: ";
    if (strncmp(inst.status(), prefix, strlen(prefix)) != 0) printf("  chipset %#x: %s\n", chipset, inst.status());
    CHECK(strncmp(inst.status(), prefix, strlen(prefix)) == 0 && inst.display_bios() == nullptr);
    CHECK(!mapper.windows.empty());   // the display's block was mapped through BAR1 before the engine refused
    inst.stop();
    CHECK(board.gpu.arena.live_device_allocations() == 0);
  }
  {
    InstanceBoard board(chipset);
    board.map_bar2 = false;
    NvTuringInstance inst(hardware::driver::DriverBindContext{board.services(), nullptr, board.pci.info_, 0});
    CHECK(inst.start() && strcmp(inst.status(), "identified") == 0 && inst.host() == nullptr);
  }
  {
    InstanceBoard board(chipset);
    board.pci.write32(board.pci.info_.address, 0x04, 0x1);   // the firmware left I/O decoding on: the boot display
    NvTuringInstance inst(hardware::driver::DriverBindContext{board.services(), nullptr, board.pci.info_, 0});
    CHECK(inst.start() && inst.host() == nullptr);
    CHECK(strcmp(inst.status(), "identified; host: not started on the boot display (the firmware console keeps it)") == 0);
    CHECK((board.gpu.regs.peek(0xb80f48) & 0x80000000u) == 0 && board.gpu.vram_pages() == 0);
  }
  {
    InstanceBoard board(chipset);
    board.gpu.regs.poke(0x1fa828, 0x100);   // WPR2 set and the FLR does not clear it in this model: refused before the host
    NvTuringInstance inst(hardware::driver::DriverBindContext{board.services(), nullptr, board.pci.info_, 0});
    CHECK(!inst.start() && inst.host() == nullptr);
  }
}

// 7.2 steps 7 and 8 on the host without GSP-RM: init_graphics() (topology and the GR init), then make_golden() with a FECS that finds
// the golden channel in VRAM the way the GPU would (the instance block from the bind word, the context pointer at + 0x210 through the
// kernel space's page tables) and saves an image into the context buffer; the global buffers mapped and their VAs in the 11.2 writes;
// the golden channel given back; stop_graphics() and teardown giving the buffers back; a failed save undoing everything.
class HostFecs final : public INvTuringGrCtxFecs {
 public:
  explicit HostFecs(FakeNvTuringHost& gpu) : gpu_(gpu) {}
  hardware::nv_falcon::NvFalconStatus bind_pointer(uint32_t word) override {
    instance_ = uint64_t(word & 0x0fffffffu) << 12;
    const uint32_t lo = gpu_.vram32(instance_ + 0x210), hi = gpu_.vram32(instance_ + 0x214);
    pointer_ = (uint64_t(hi) << 32) | (lo & ~0xfffull);
    pointer_valid = (word & 0x80000000u) != 0 && (lo & 4u) != 0;
    FakeNvTuringHost::Physical p;
    found = gpu_.translate(gpu_.vram32(instance_ + 0x200), gpu_.vram32(instance_ + 0x204), pointer_, &p) && !p.system;
    image_ = p.address;
    return hardware::nv_falcon::NvFalconStatus::Ok;
  }
  hardware::nv_falcon::NvFalconStatus wfi_golden_save(uint32_t) override {
    if (!save_ok) return hardware::nv_falcon::NvFalconStatus::FirmwareError;
    header_seen = gpu_.vram32(image_ + 0x1c) == 1;
    for (uint32_t i = 0; i < kBytes; i += 4) gpu_.set_vram32(image_ + i, 0xc0000000u + i);
    gpu_.set_vram32(image_ + kNvTuringGrImageMagicOffset, kNvTuringGrImageMagic);
    return hardware::nv_falcon::NvFalconStatus::Ok;
  }
  static constexpr uint32_t kBytes = 0x3000;
  bool save_ok = true, pointer_valid = false, found = false, header_seen = false;
  uint64_t instance() const { return instance_; }

 private:
  FakeNvTuringHost& gpu_;
  uint64_t instance_ = 0, pointer_ = 0, image_ = 0;
};

void put_le32(std::vector<uint8_t>& out, uint32_t v) {
  for (int i = 0; i < 4; ++i) out.push_back(static_cast<uint8_t>(v >> (8 * i)));
}

void graphics_engine() {
  Board b(0x164);
  NvTuringHost host(b.gpu.arena);
  NvTuringGrFirmware gr(b.gpu.arena);
  std::vector<uint8_t> nonctx, ctx, bundle, method, veid;
  put_le32(nonctx, 0x404000), put_le32(nonctx, 1);
  put_le32(ctx, 0x405000), put_le32(ctx, 0), put_le32(ctx, 0x11);
  put_le32(bundle, 0x3000), put_le32(bundle, 0x21);
  put_le32(method, (0x0100u << 16) | 0xc597u), put_le32(method, 0x31);
  put_le32(veid, 0x1000), put_le32(veid, 8);
  auto cv = [](const std::vector<uint8_t>& v) { return ConstByteView(v.data(), v.size()); };
  CHECK(gr.load_turing(cv(nonctx), cv(ctx), cv(bundle), cv(method), cv(veid)) == NvTuringFirmwareStatus::Ok);
  HostFecs fecs(b.gpu);
  // Refused while stopped.
  CHECK(host.init_graphics(gr).gr == NvTuringGrStatus::Unsupported && host.make_golden(gr, fecs, HostFecs::kBytes).gr == NvTuringGrStatus::Unsupported);
  CHECK(host.start(b.setup()).ok());
  // No GPCs reported: the topology is refused, nothing written.
  NvTuringGraphicsResult r = host.init_graphics(gr);
  CHECK(r.step == NvTuringGraphicsStep::Topology && r.gr == NvTuringGrStatus::BadTopology);
  // One GPC of two TPCs in one PPC, two ROPs.
  b.gpu.regs.define(0x409604).reset_value(0x00020001u);
  b.gpu.regs.define(0x12006c).reset_value(2);
  b.gpu.regs.define(0x502608).reset_value(2);
  b.gpu.regs.define(0x500c30).reset_value(0x3);
  b.gpu.regs.define(0x404170).self_clearing(0x10);   // FE_PWR_MODE: the request bit drops once the mode is reached
  CHECK(host.make_golden(gr, fecs, HostFecs::kBytes).gr == NvTuringGrStatus::Unsupported);   // before init_graphics
  r = host.init_graphics(gr);
  CHECK(r.ok());
  if (!r.ok()) printf("  init_graphics: %s %s\n", nv_turing_graphics_step_name(r.step), nv_turing_gr_status_name(r.gr));
  CHECK(host.gr_topology().gpc_nr == 1 && host.gr_topology().tpc_total == 2 && host.gr_engine_status() == 0x002640u);
  CHECK(host.init_graphics(gr).gr == NvTuringGrStatus::Unsupported);   // once
  // A save that fails: everything given back, no image. The first VRAM clear makes the host's clear channel (it stays), so the second
  // failure is the one that shows nothing else is kept.
  fecs.save_ok = false;
  r = host.make_golden(gr, fecs, HostFecs::kBytes);
  CHECK(r.step == NvTuringGraphicsStep::Golden && r.golden.step == NvTuringGoldenStep::Save && r.gr == NvTuringGrStatus::Firmware);
  CHECK(!host.graphics_ready() && host.golden_image().size() == 0 && host.gr_buffers().pagepool == 0);
  const NvTuringInstmemCounts before = host.instmem().counts();
  r = host.make_golden(gr, fecs, HostFecs::kBytes);
  CHECK(r.golden.step == NvTuringGoldenStep::Save && host.instmem().counts().objects == before.objects && host.instmem().counts().bytes == before.bytes);
  // Sizes FECS does not report.
  CHECK(host.make_golden(gr, fecs, 0x80).gr == NvTuringGrStatus::BadArgument && host.make_golden(gr, fecs, 0x1002).gr == NvTuringGrStatus::BadArgument);
  // The golden context.
  fecs.save_ok = true;
  r = host.make_golden(gr, fecs, HostFecs::kBytes);
  CHECK(r.ok());
  if (!r.ok()) printf("  make_golden: %s %s / %s\n", nv_turing_graphics_step_name(r.step), nv_turing_gr_status_name(r.gr), nv_turing_golden_step_name(r.golden.step));
  CHECK(fecs.pointer_valid && fecs.found && fecs.header_seen);
  CHECK(host.graphics_ready() && host.golden_image().size() == HostFecs::kBytes);
  if (host.golden_image().size() == HostFecs::kBytes) {
    const ConstByteView img = host.golden_image();
    CHECK(img[0] == 0x00 && img[3] == 0xc0 && img[0x100] == 0x00 && img[0x101] == 0x01 && img[0x103] == 0xc0);
    CHECK(img[0xfc] == 0xde && img[0xfd] == 0xc0 && img[0xfe] == 0x0d && img[0xff] == 0x60);
  }
  // The global buffers: mapped, in VRAM, and their VAs in the 11.2 writes (straight to BAR0 for the golden channel).
  const NvTuringGrCtxBuffers& g = host.gr_buffers();
  CHECK(g.pagepool != 0 && g.bundle != 0 && g.attrib != 0 && g.unknown != 0 && (g.attrib & 0xfff) == 0);
  CHECK(b.gpu.regs.peek(0x40800c) == uint32_t(g.pagepool >> 8) && b.gpu.regs.peek(0x408004) == uint32_t(g.bundle >> 8) &&
        b.gpu.regs.peek(0x419e00) == uint32_t(g.attrib >> 12) && b.gpu.regs.peek(0x408070) == uint32_t(g.unknown >> 8));
  FakeNvTuringHost::Physical p;
  const uint32_t lo = b.gpu.vram32(fecs.instance() + 0x200), hi = b.gpu.vram32(fecs.instance() + 0x204);
  CHECK(b.gpu.translate(lo, hi, g.attrib, &p) && !p.system && b.gpu.translate(lo, hi, g.unknown + host.gr_sizes().unknown - 4, &p) && !p.system);
  // The golden channel went back; the four buffers stay.
  CHECK(host.instmem().counts().objects == before.objects + 4);
  CHECK(host.make_golden(gr, fecs, HostFecs::kBytes).gr == NvTuringGrStatus::Unsupported);   // once
  host.stop_graphics();
  CHECK(!host.graphics_ready() && host.instmem().counts().objects == before.objects && host.instmem().counts().bytes == before.bytes);
  // start_graphics without the ACR files: the ctxsw step is reported, the host keeps running.
  NoFiles files;
  NvTuringHost second(b.gpu.arena);
  r = second.start_graphics(files, gr);
  CHECK(r.gr == NvTuringGrStatus::Unsupported && r.step == NvTuringGraphicsStep::None);   // stopped
  host.stop();
  CHECK(second.start(b.setup()).ok());
  r = second.start_graphics(files, gr);
  CHECK(r.step == NvTuringGraphicsStep::Ctxsw && r.acr.step == NvTuringAcrStep::Files && second.running() && !second.graphics_ready());
  // A golden context made and kept until stop(), which gives everything back.
  r = second.make_golden(gr, fecs, HostFecs::kBytes);
  CHECK(r.ok() && second.graphics_ready());
  second.stop();
  CHECK(!second.graphics_ready() && second.instmem().counts().objects == 0);
}

}  // namespace

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  instmem();
  sysmem_space();
  bring_up(0x164);
  bring_up(0x174);
  copy_channel(0x164);
  copy_channel(0x174);
  faults();
  suspend();
  ctxsw();
  graphics_engine();
  failures();
  threads(0x164);
  threads(0x174);
  instance(0x164);
  instance(0x174);
  return nvturingtest::report("NvTuringHostTest");
}
