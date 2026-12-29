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

// NvTuringChannel against the register models of tests/FakeNvTuringFifo.hpp (TU104 and GA104 without GSP-RM), checked word by word
// against docs/Hardware/Nvidia/TuringAndLater.md 10.2 to 10.10 and 16: the doorbell tokens of every family, the subchannel routes and
// SET_OBJECTs of 10.5/10.8, the FIFO set-up (runlists, engines, PBDMAs, the doorbell enables of 16), RAMFC and USERD of a new channel,
// the runlist entries and their submit, the bring-up order (bind, runlist, enable, doorbell), submission with the GPPut ordering of 16,
// a full ring and its reclaim, the kernel's fence, teardown and its timeouts, TSGs with several channels, every refusal of the
// configuration, a failed runlist update undone, GA104's channel RAM and runlist block, and the recovery of 10.9 with the engine reset.
#include <vector>
#include "FakeNvTuringCheck.hpp"
#include "FakeNvTuringFifo.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringChannel.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringMemory.hpp"

using namespace hardware::nv_turing;
using namespace nvturingtest;
using drivertest::DmaArena;
using drivertest::EventLog;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;
using S = NvTuringFifoStatus;
using R = NvTuringRoute;

namespace {

const NvTuringChip& chip(uint16_t chipset) { return *nv_turing_find_chip(chipset); }

std::string ev(const char* space, bool write, uint64_t offset, uint64_t value) {
  return std::string(space) + (write ? " w " : " r ") + drivertest::hex(offset) + " " + drivertest::hex(value);
}

// One GPU with a FIFO, the GR runlist and the memory of its channels.
struct Gpu {
  explicit Gpu(uint16_t chipset) : bar0("bar0", 0x1000000, &log), space(arena, tables) {
    if (chipset == 0x174) ga104_fifo(bar0);
    else tu104_fifo(bar0);
    tu = &chip(chipset);
    CHECK(nv_turing_space_init(*tu, space, 0, uint64_t{1} << 40) == NvTuringMemStatus::Ok);
  }
  NvTuringFifoStatus init_fifo() { return fifo.init(*tu, bar0); }
  NvTuringFifoStatus init_runlist(const NvTuringRunlistInfo& info) {
    mf::NvMemFifoRunlist::Buffer a{ByteView(rl.a.data(), rl.a.size()), FakeRunlistMemory::kA, mf::NvMemFifoAperture::Vram};
    mf::NvMemFifoRunlist::Buffer b{ByteView(rl.b.data(), rl.b.size()), FakeRunlistMemory::kB, mf::NvMemFifoAperture::Vram};
    return runlist.init(fifo, info, a, b, ArrayView<NvTuringRunlistMember>(members, 8),
                        ArrayView<mf::NvMemFifoRunlistItem>(scratch, 16));
  }
  NvTuringChannelConfig config(FakeChannelMemory& m, uint32_t id, uint32_t tsg) {
    NvTuringChannelConfig c;
    c.id = id;
    c.tsg = tsg;
    c.privileged = true;
    c.subdevice_mask = 0xfff;
    c.instance = ByteView(m.instance.data(), m.instance.size());
    c.instance_address = m.instance_address();
    c.userd = &m.userd;
    c.userd_address = m.userd_address();
    c.gpfifo = ArrayView<uint32_t>(m.gpfifo.data(), m.gpfifo.size());
    c.gpfifo_va = m.gpfifo_va();
    c.gpfifo_entries = m.entries;
    c.space = &space;
    c.fence = &m.fence;
    c.fence_offset = 0;
    c.fence_va = m.fence_va();
    return c;
  }
  EventLog log;
  RegisterModel bar0;
  FakeDriverTime time;
  DmaArena arena;
  FifoTables tables;
  mf::NvMemFifoAddressSpace space;
  const NvTuringChip* tu = nullptr;
  NvTuringFifo fifo;
  FakeRunlistMemory rl;
  NvTuringRunlistMember members[8];
  mf::NvMemFifoRunlistItem scratch[16];
  NvTuringRunlist runlist;
};

void tokens() {
  // 10.7 for every family, cross-checked with MemoryAndFifo's token where it has one.
  CHECK(nv_turing_doorbell_token(chip(0x164), 3, 5).value() == 0x00030005u);
  CHECK(nv_turing_doorbell_token(chip(0x168), 10, 0xfff).value() == 0x000a0fffu);
  CHECK(nv_turing_doorbell_token(chip(0x174), 0x12, 5).value() == 0x00120005u);
  CHECK(nv_turing_doorbell_token(chip(0x170), 0xffff, 1).value() == 0xffff0001u);
  CHECK(nv_turing_doorbell_token(chip(0x192), 0x20, 7).value() == 0x00200007u);
  CHECK(nv_turing_doorbell_token(chip(0x180), 0x20, 7).value() == 0x00200007u);
  CHECK(nv_turing_doorbell_token(chip(0x1b2), 2, 9).value() == 0x40020009u);
  CHECK(!nv_turing_doorbell_token(chip(0x1b2), 0x4000, 9).has_value());   // would reach bit 30
  CHECK(!nv_turing_doorbell_token(chip(0x1a0), 2, 9).has_value());        // GB10x: no form in 10.7
  CHECK(!nv_turing_doorbell_token(chip(0x164), 3, 0x1000).has_value());
  CHECK(!nv_turing_doorbell_token(chip(0x174), 0x10000, 1).has_value());
  for (const uint16_t chipset : {uint16_t(0x164), uint16_t(0x174), uint16_t(0x194)}) {
    mf::NvMemFifoChip m;
    CHECK(mf::nvmf_describe_chip(chipset, &m));
    CHECK(mf::nvmf_doorbell_token(m, 4, 0x123).value() == nv_turing_doorbell_token(chip(chipset), 4, 0x123).value());
  }
}

void routes() {
  // 10.5: host methods on any front-end or engine subchannel, software subchannels 5-7 for everything, GRCOPY on 4 of the GR runlist.
  CHECK(nv_turing_subchannel_route(true, 0, 0x0000).value() == R::Host);
  CHECK(nv_turing_subchannel_route(true, 3, 0x00fc).value() == R::Host);
  CHECK(nv_turing_subchannel_route(true, 0, 0x0100).value() == R::FrontEnd);
  CHECK(nv_turing_subchannel_route(true, 3, 0x3ffc).value() == R::FrontEnd);
  CHECK(nv_turing_subchannel_route(true, 4, 0x0400).value() == R::GrCopy);
  CHECK(nv_turing_subchannel_route(false, 4, 0x0400).value() == R::Engine);
  CHECK(nv_turing_subchannel_route(false, 0, 0x0400).value() == R::Engine);   // the subchannel number is ignored off the GR runlist
  CHECK(nv_turing_subchannel_route(false, 1, 0x0010).value() == R::Host);
  for (uint32_t s = 5; s < 8; ++s) {
    CHECK(nv_turing_subchannel_route(true, s, 0x0000).value() == R::Software);   // SET_OBJECT included
    CHECK(nv_turing_subchannel_route(false, s, 0x0200).value() == R::Software);
  }
  CHECK(!nv_turing_subchannel_route(true, 8, 0).has_value());
  CHECK(!nv_turing_subchannel_route(true, 0, 0x4000).has_value());
  CHECK(!nv_turing_subchannel_route(true, 0, 0x0102).has_value());
}

uint32_t inc_header(uint32_t subc, uint32_t method, uint32_t count) { return (1u << 29) | (count << 16) | (subc << 13) | (method >> 2); }

void subchannels() {
  mf::NvMemFifoChip m;
  CHECK(mf::nvmf_describe_chip(0x164, &m));
  uint32_t words[16] = {};
  {
    mf::NvMemFifoPushWriter push(m, ArrayView<uint32_t>(words, 16));
    CHECK(nv_turing_bind_subchannels(chip(0x164), push, NvTuringChannelKind::Graphics));
    CHECK(push.size() == 4);
    CHECK(words[0] == inc_header(0, 0, 1) && words[1] == 0xc597);
    CHECK(words[2] == inc_header(1, 0, 1) && words[3] == 0xc5c0);
    CHECK(nv_turing_bind_subchannels(chip(0x164), push, NvTuringChannelKind::Copy));
    CHECK(push.size() == 4);   // no SET_OBJECT for copy
    CHECK(nv_turing_bind_subchannels(chip(0x164), push, NvTuringChannelKind::Video));
    CHECK(push.size() == 6 && words[4] == inc_header(4, 0, 1) && words[5] == (0x1fu << 16 | chip(0x164).classes.nvdec));   // ENGINE SW (13.2)
  }
  {
    // GA100 has no graphics engine: compute only.
    mf::NvMemFifoChip ga;
    CHECK(mf::nvmf_describe_chip(0x170, &ga));
    mf::NvMemFifoPushWriter push(ga, ArrayView<uint32_t>(words, 16));
    CHECK(nv_turing_bind_subchannels(chip(0x170), push, NvTuringChannelKind::Graphics));
    CHECK(push.size() == 2 && words[0] == inc_header(1, 0, 1) && words[1] == 0xc6c0);
  }
  {
    // A writer with room for one SET_OBJECT only: nothing is appended.
    mf::NvMemFifoPushWriter push(m, ArrayView<uint32_t>(words, 3));
    CHECK(!nv_turing_bind_subchannels(chip(0x164), push, NvTuringChannelKind::Graphics));
    CHECK(push.size() == 0 && !push.failed());
  }
}

void fifo_turing() {
  Gpu g(0x164);
  CHECK(g.init_fifo() == S::Ok);
  CHECK(g.fifo.ready());
  // 16: doorbells reach the scheduler only with PENDING_ENABLE of VIRTUAL_CHANNEL_CFG(0); MASK kept.
  CHECK(g.bar0.peek(0xb65000) == 0x80000fffu);
  CHECK(g.fifo.pbdma_mask() == 0xf);
  const auto rls = g.fifo.runlists();
  CHECK(rls.size() == 3);
  CHECK(rls[0].id == 0 && rls[0].graphics && rls[0].engine_count == 2 && rls[0].pbdma_mask == 0x3 && rls[0].channels == 4096);
  CHECK(rls[0].engines[0] == 0 && rls[0].engine_resets[0] == 12 && rls[0].engines[1] == 1 && rls[0].engine_resets[1] == 6);
  CHECK(rls[0].doorbell_id == 0 && rls[0].block == 0);
  CHECK(rls[1].id == 1 && !rls[1].graphics && rls[1].pbdma_mask == 0x4 && rls[1].engine_ids[0].kind == NvTuringEngineKind::Copy);
  CHECK(rls[2].id == 2 && rls[2].pbdma_mask == 0x8 && rls[2].engine_ids[0].kind == NvTuringEngineKind::Nvdec);
  CHECK(g.fifo.runlist_of(NvTuringEngineKind::Copy, 0) == &rls[0]);
  CHECK(g.fifo.runlist_of(NvTuringEngineKind::Copy, 2) == &rls[1]);
  CHECK(g.fifo.runlist_of(NvTuringEngineKind::Nvdec, 0) == &rls[2]);
  CHECK(g.fifo.runlist_of(NvTuringEngineKind::Nvenc, 0) == nullptr);
  CHECK(g.bar0.violations().empty());

  // CFG1 all-ones: dead.
  {
    Gpu d(0x164);
    d.bar0.define(0x002008).reset_value(0xffffffffu);
    CHECK(d.init_fifo() == S::Dead && !d.fifo.ready());
  }
  {
    Gpu d(0x164);
    d.bar0.set_dead(true);
    CHECK(d.init_fifo() == S::Dead);
  }
  // More engines on one runlist than the unit keeps.
  {
    RegisterModel bar0("bar0", 0x1000000);
    std::vector<std::vector<uint32_t>> extra;
    for (uint32_t i = 0; i < kNvTuringMaxRunlistEngines; ++i) extra.push_back({tu_type(0x13), tu_data(1, 0x104000), tu_enum(4 + i, 0, 8, 8)});
    tu104_fifo(bar0, extra);
    NvTuringFifo f;
    CHECK(f.init(chip(0x164), bar0) == S::BadArgument && !f.ready());
  }
  // GSP-RM owns the FIFO on Hopper and Blackwell.
  {
    RegisterModel bar0("bar0", 0x1000000);
    NvTuringFifo f;
    CHECK(f.init(chip(0x180), bar0) == S::Unsupported);
    CHECK(f.init(chip(0x1b2), bar0) == S::Unsupported);
    CHECK(bar0.writes().empty());
  }
}

void fifo_ampere() {
  Gpu g(0x174);
  CHECK(g.init_fifo() == S::Ok);
  const auto rls = g.fifo.runlists();
  CHECK(rls.size() == 2);
  CHECK(rls[0].block == 0x002000 && rls[0].doorbell_id == 0x12 && rls[0].channels == 2048 && rls[0].channel_ram == 0x00a00000);
  CHECK(rls[0].graphics && rls[0].pbdma_mask == 0x1 && rls[0].vector[0] == 0x0a1 && rls[0].engine_resets[0] == 8);
  CHECK(rls[1].block == 0x002400 && rls[1].doorbell_id == 0x13 && rls[1].channels == 512 && rls[1].pbdma_mask == 0x2);
  CHECK(!rls[1].graphics && rls[1].engine_ids[0].kind == NvTuringEngineKind::Copy);
  // 16: the doorbell enable of each runlist block (+0x300 bit 31), MASK kept.
  CHECK(g.bar0.peek(0x002300) == 0x800007ffu && g.bar0.peek(0x002700) == 0x800007ffu);
  CHECK(g.fifo.pbdma_mask() == 0x3);
}

void runlist_init() {
  Gpu g(0x164);
  CHECK(g.init_fifo() == S::Ok);
  mf::NvMemFifoRunlist::Buffer a{ByteView(g.rl.a.data(), g.rl.a.size()), FakeRunlistMemory::kA, mf::NvMemFifoAperture::Vram};
  mf::NvMemFifoRunlist::Buffer b{ByteView(g.rl.b.data(), g.rl.b.size()), FakeRunlistMemory::kB, mf::NvMemFifoAperture::Vram};
  mf::NvMemFifoRunlist::Buffer misaligned = b;
  misaligned.address += 0x800;
  mf::NvMemFifoRunlist::Buffer shorter = b;
  shorter.view = ByteView(g.rl.b.data(), 2048);
  ArrayView<NvTuringRunlistMember> members(g.members, 8);
  ArrayView<mf::NvMemFifoRunlistItem> scratch(g.scratch, 16);
  NvTuringRunlistInfo foreign = g.fifo.runlists()[0];
  foreign.id = 9;
  CHECK(g.runlist.init(g.fifo, foreign, a, b, members, scratch) == S::BadArgument);
  CHECK(g.runlist.init(g.fifo, g.fifo.runlists()[0], a, misaligned, members, scratch) == S::BadArgument);
  CHECK(g.runlist.init(g.fifo, g.fifo.runlists()[0], a, shorter, members, scratch) == S::BadArgument);
  CHECK(g.runlist.init(g.fifo, g.fifo.runlists()[0], a, b, members, ArrayView<mf::NvMemFifoRunlistItem>(g.scratch, 15)) == S::BadArgument);
  CHECK(!g.runlist.ready());
  CHECK(g.init_runlist(g.fifo.runlists()[0]) == S::Ok && g.runlist.ready() && g.runlist.current_buffer() == 1);
  NvTuringFifo none;
  NvTuringRunlist other;
  CHECK(other.init(none, g.fifo.runlists()[0], a, b, members, scratch) == S::BadArgument);

  // Membership rules.
  NvTuringRunlistMember m;
  m.channel = 1;
  m.tsg = 0x1000;
  CHECK(g.runlist.add(m) == S::BadArgument);
  m.tsg = 1;
  m.channel = 4096;
  CHECK(g.runlist.add(m) == S::BadArgument);
  m.channel = 1;
  m.runqueue = 2;
  CHECK(g.runlist.add(m) == S::BadArgument);
  m.runqueue = 0;
  for (uint32_t i = 0; i < 8; ++i) {
    m.channel = i;
    CHECK(g.runlist.add(m) == S::Ok);
  }
  m.channel = 3;
  CHECK(g.runlist.add(m) == S::BadArgument);   // already on it
  m.channel = 8;
  CHECK(g.runlist.add(m) == S::NoRoom);
  CHECK(g.runlist.size() == 8 && g.runlist.contains(7));
  CHECK(g.runlist.remove(7) && !g.runlist.remove(7) && !g.runlist.contains(7));
  // Eight channels in one TSG: one TSG entry, eight channel entries.
  CHECK(g.runlist.add(m) == S::Ok);
  CHECK(g.runlist.commit(g.bar0, g.time) == S::Ok);
  CHECK(g.runlist.entries() == 9 && g.runlist.current_buffer() == 0);
  CHECK(g.rl.word(0, 0) == ((128u << 24) | (3u << 16) | 1u) && g.rl.word(0, 4) == 8 && g.rl.word(0, 8) == 1);
}

// The 10.2 RAMFC words of a new Turing channel and the 10.3 USERD clear.
void check_ramfc_turing(const FakeChannelMemory& m, uint32_t id, bool privileged, uint32_t devm) {
  CHECK(m.word(0x008) == uint32_t(m.userd_address()));
  CHECK(m.word(0x00c) == uint32_t(m.userd_address() >> 32));
  CHECK(m.word(0x010) == 0x0000face);
  CHECK(m.word(0x030) == 0x7ffff902);
  CHECK(m.word(0x048) == uint32_t(m.gpfifo_va()));
  uint32_t log2 = 0;
  while ((1u << log2) < m.entries) ++log2;
  CHECK(m.word(0x04c) == ((uint32_t(m.gpfifo_va() >> 32) & 0xff) | (log2 << 16)));
  CHECK(m.word(0x084) == 0x20400000);
  CHECK(m.word(0x094) == (0x30000000u | devm));
  CHECK(m.word(0x0e4) == (privileged ? 0x20u : 0u));
  CHECK(m.word(0x0e8) == id);
  CHECK(m.word(0x0f4) == (0x1000u | (privileged ? 0x100u : 0u)));
  CHECK(m.word(0x0f8) == 0x10003080);
  CHECK(m.word(0x0fc) == 0);
  // 9.2: the page directory pointer; 16: unused subcontexts INVALID (1 in both words).
  CHECK(m.word(0x200) != 0 && m.word(0x200) != 0xa5a5a5a5u);
  for (uint32_t i = 1; i < 64; ++i) CHECK(m.word(0x2a0 + 0x10 * i) == 1 && m.word(0x2a4 + 0x10 * i) == 1);
  for (const uint32_t o : {0x40u, 0x44u, 0x48u, 0x4cu, 0x50u, 0x58u, 0x5cu, 0x60u, 0x88u, 0x8cu}) CHECK(m.userd.peek(o) == 0);
  CHECK(m.userd.peek(0x54) == 0xdeadbeefu);   // not in nouveau's list
  CHECK(m.fence.peek(0) == 0);
}

void channel_turing() {
  Gpu g(0x164);
  CHECK(g.init_fifo() == S::Ok);
  CHECK(g.init_runlist(g.fifo.runlists()[0]) == S::Ok);
  FakeChannelMemory m(&g.log, 0, 4);
  NvTuringChannelConfig c = g.config(m, 5, 7);
  c.subdevice_mask = 0x1;
  c.runqueue = 1;
  NvTuringChannel ch;
  g.log.clear();
  CHECK(ch.create(g.fifo, g.runlist, g.bar0, g.time, c) == S::Ok);
  CHECK(ch.live() && !ch.killed() && ch.token().value() == 0x00000005u);
  check_ramfc_turing(m, 5, true, 0x1);

  // 10.8 step 3: bind; step 4: the runlist with its TSG; step 5: enable, then the doorbell.
  const uint32_t bind = 0x800000 + 8 * 5;
  CHECK((g.bar0.peek(bind) & 0x8fffffffu) == (0x80000000u | uint32_t(m.instance_address() >> 12)));
  CHECK((g.bar0.peek(bind + 4) & (1u << 10)) != 0);
  CHECK(g.runlist.entries() == 2 && g.runlist.current_buffer() == 0);
  CHECK(g.rl.word(0, 0x00) == ((128u << 24) | (3u << 16) | 1u));
  CHECK(g.rl.word(0, 0x04) == 1 && g.rl.word(0, 0x08) == 7 && g.rl.word(0, 0x0c) == 0);
  CHECK(g.rl.word(0, 0x10) == (uint32_t(m.userd_address()) | (1u << 1)));   // USERD | runqueue << 1, targets VRAM
  CHECK(g.rl.word(0, 0x14) == uint32_t(m.userd_address() >> 32));
  CHECK(g.rl.word(0, 0x18) == (uint32_t(m.instance_address()) | 5));
  CHECK(g.rl.word(0, 0x1c) == uint32_t(m.instance_address() >> 32));
  CHECK(g.bar0.peek(0x002b00) == uint32_t(FakeRunlistMemory::kA) && g.bar0.peek(0x002b04) == 0 && g.bar0.peek(0x002b08) == 2);
  const int64_t bound = g.log.find(ev("bar0", true, bind, g.bar0.peek(bind)));
  const int64_t submitted = g.log.find(ev("bar0", true, 0x002b08, 2));
  const int64_t enabled = g.log.find(ev("bar0", true, bind + 4, g.bar0.peek(bind + 4)));
  const int64_t rung = g.log.find(ev("bar0", true, 0xbb0090, 0x5));
  CHECK(bound >= 0 && bound < submitted && submitted < enabled && enabled < rung);

  // 10.4 and 16: the entry, GPPut, USERD read back, then the doorbell.
  g.log.clear();
  CHECK(ch.submit(g.bar0, g.time, 0x12345678a0ull, 0x40, true, false) == S::Ok);
  CHECK(m.gpfifo[0] == 0x345678a0u);
  CHECK(m.gpfifo[1] == (0x12u | (1u << 9) | (0x40u << 10)));
  CHECK(g.log.in_order({ev("userd0", true, 0x8c, 1), ev("userd0", false, 0x8c, 1), ev("bar0", true, 0xbb0090, 5)}));
  CHECK(ch.submit(g.bar0, g.time, 0x1000, 8, false, true) == S::Ok);
  CHECK(m.gpfifo[2] == 0x1000 && m.gpfifo[3] == ((8u << 10) | (1u << 31)));
  CHECK(ch.submit(g.bar0, g.time, 0x2000, 8, false, false) == S::Ok);
  // The fourth entry would fill the ring (the last slot is never used): NoRoom after 2 s of GPGet not moving.
  const uint64_t before = g.time.now_us();
  CHECK(ch.submit(g.bar0, g.time, 0x3000, 8, false, false) == S::NoRoom);
  CHECK(g.time.now_us() - before >= 2000000);
  CHECK(m.userd.peek(0x8c) == 3);
  m.userd.poke(0x88, 2);   // the PBDMA consumed two entries
  CHECK(ch.reclaim() == 2);
  CHECK(ch.submit(g.bar0, g.time, 0x3000, 8, false, false) == S::Ok);
  CHECK(m.userd.peek(0x8c) == 0);   // wrapped
  CHECK(ch.submit(g.bar0, g.time, 0x3001, 8, false, false) == S::BadArgument);   // GET bits 31:2
  CHECK(ch.submit(g.bar0, g.time, 0x3000, 0, false, false) == S::BadArgument);

  // 10.10: the kernel's fence.
  uint32_t words[32] = {};
  mf::NvMemFifoPushWriter push(g.fifo.memfifo_chip(), ArrayView<uint32_t>(words, 32));
  uint32_t seq = 0;
  CHECK(ch.emit_fence(push, &seq) == S::Ok && seq == 1 && ch.last_sequence() == 1);
  CHECK((words[0] & 0xfff) == (0x5c >> 2) && (words[0] >> 13 & 7) == 0);
  CHECK(words[1] == uint32_t(m.fence_va()) && words[2] == uint32_t(m.fence_va() >> 32) && words[3] == 1);
  mf::NvMemFifoPushWriter tiny(g.fifo.memfifo_chip(), ArrayView<uint32_t>(words, 4));
  CHECK(ch.emit_fence(tiny, &seq) == S::NoRoom && ch.last_sequence() == 1 && tiny.size() == 0);
  CHECK(ch.fence_value().value() == 0);
  CHECK(ch.wait_fence(g.time, 1, 1000) == S::Timeout);
  m.fence.poke(0, 1);
  CHECK(ch.fence_value().value() == 1 && ch.wait_fence(g.time, 1, 1000) == S::Ok);
  m.fence.poke(0, 0xffffffffu);
  CHECK(ch.fence_value().value() == 0xffffffffu);   // BOOT_0 answers: a real value
  g.bar0.set_dead(true);
  CHECK(!ch.fence_value().has_value() && ch.wait_fence(g.time, 2, 1000) == S::Dead);
  g.bar0.set_dead(false);

  // Teardown of 10.8: disable, preempt the TSG, the runlist without it, unbind.
  g.log.clear();
  CHECK(ch.destroy(g.bar0, g.time) == S::Ok);
  CHECK(!ch.live() && !g.runlist.contains(5));
  CHECK((g.bar0.peek(bind + 4) & (1u << 11)) != 0);
  CHECK(g.bar0.writes_to(0x002634).back() == 0x01000007u);
  CHECK(g.runlist.entries() == 0 && g.runlist.current_buffer() == 1);
  CHECK(g.bar0.peek(bind) == 0);
  CHECK(g.log.in_order({ev("bar0", true, 0x002634, 0x01000007), ev("bar0", true, 0x002b18 - 0x10, 0), ev("bar0", true, bind, 0)}));
  CHECK(ch.destroy(g.bar0, g.time) == S::BadArgument);
  CHECK(ch.submit(g.bar0, g.time, 0x1000, 8, false, false) == S::BadArgument);
  CHECK(g.bar0.violations().empty() && m.userd.violations().empty());
}

void channel_tsgs() {
  // Two channels in TSG 3 and one in TSG 4: TSG 3 with both channels, then TSG 4.
  Gpu g(0x164);
  CHECK(g.init_fifo() == S::Ok);
  CHECK(g.init_runlist(g.fifo.runlists()[0]) == S::Ok);
  FakeChannelMemory m0(&g.log, 0), m1(&g.log, 1), m2(&g.log, 2);
  NvTuringChannel a, b, c;
  CHECK(a.create(g.fifo, g.runlist, g.bar0, g.time, g.config(m0, 1, 3)) == S::Ok);
  CHECK(b.create(g.fifo, g.runlist, g.bar0, g.time, g.config(m1, 2, 4)) == S::Ok);
  CHECK(c.create(g.fifo, g.runlist, g.bar0, g.time, g.config(m2, 3, 3)) == S::Ok);
  CHECK(g.runlist.entries() == 5 && g.runlist.current_buffer() == 0);   // the third commit
  CHECK(g.rl.word(0, 0x00) == ((128u << 24) | (3u << 16) | 1u) && g.rl.word(0, 0x04) == 2 && g.rl.word(0, 0x08) == 3);
  CHECK((g.rl.word(0, 0x18) & 0xfff) == 1 && (g.rl.word(0, 0x28) & 0xfff) == 3);
  CHECK((g.rl.word(0, 0x30) & 1) == 1 && g.rl.word(0, 0x34) == 1 && g.rl.word(0, 0x38) == 4 && (g.rl.word(0, 0x48) & 0xfff) == 2);
  // The same channel ID twice is refused.
  FakeChannelMemory m3(&g.log, 3);
  NvTuringChannel d;
  CHECK(d.create(g.fifo, g.runlist, g.bar0, g.time, g.config(m3, 2, 5)) == S::BadArgument);
  CHECK(a.destroy(g.bar0, g.time) == S::Ok && b.destroy(g.bar0, g.time) == S::Ok && c.destroy(g.bar0, g.time) == S::Ok);
  CHECK(g.runlist.size() == 0);
}

void channel_refusals() {
  Gpu g(0x164);
  CHECK(g.init_fifo() == S::Ok);
  NvTuringChannel ch;
  FakeChannelMemory m(&g.log, 0);
  CHECK(ch.create(g.fifo, g.runlist, g.bar0, g.time, g.config(m, 1, 1)) == S::BadArgument);   // runlist not set up
  CHECK(g.init_runlist(g.fifo.runlists()[0]) == S::Ok);
  auto refused = [&](auto edit) {
    NvTuringChannelConfig c = g.config(m, 1, 1);
    edit(c);
    const uint64_t writes = g.bar0.write_count();
    CHECK(ch.create(g.fifo, g.runlist, g.bar0, g.time, c) == S::BadArgument);
    CHECK(g.bar0.write_count() == writes && !ch.live());
  };
  refused([](NvTuringChannelConfig& c) { c.id = 4096; });
  refused([](NvTuringChannelConfig& c) { c.tsg = 0x1000; });
  refused([](NvTuringChannelConfig& c) { c.runqueue = 2; });
  refused([](NvTuringChannelConfig& c) { c.subdevice_mask = 0x1000; });
  refused([](NvTuringChannelConfig& c) { c.nonstall_vector = 0x1000; });
  refused([](NvTuringChannelConfig& c) { c.instance_address += 0x800; });
  refused([](NvTuringChannelConfig& c) { c.instance = c.instance.first(0x800); });
  refused([](NvTuringChannelConfig& c) { c.userd_address += 0x100; });
  refused([](NvTuringChannelConfig& c) { c.userd = nullptr; });
  refused([](NvTuringChannelConfig& c) { c.gpfifo_entries = 6; });
  refused([](NvTuringChannelConfig& c) { c.gpfifo_entries = 1; });
  refused([](NvTuringChannelConfig& c) { c.gpfifo = c.gpfifo.first(c.gpfifo.size() - 1); });
  refused([](NvTuringChannelConfig& c) { c.gpfifo_va = 0x1004; });
  refused([](NvTuringChannelConfig& c) { c.gpfifo_va = uint64_t{1} << 40; });
  refused([](NvTuringChannelConfig& c) { c.space = nullptr; });
  refused([](NvTuringChannelConfig& c) { c.fence = nullptr; });
  refused([](NvTuringChannelConfig& c) { c.fence_offset = 16; });
  refused([](NvTuringChannelConfig& c) { c.fence_va = 0x1002; });
  // A space without a root.
  mf::NvMemFifoAddressSpace empty(g.arena, g.tables);
  refused([&](NvTuringChannelConfig& c) { c.space = &empty; });

  // The runlist update never finishes: the channel is taken off again and unbound.
  g.bar0.poke(0x002b0c, 1u << 15);
  CHECK(ch.create(g.fifo, g.runlist, g.bar0, g.time, g.config(m, 1, 1)) == S::Timeout);
  CHECK(!ch.live() && !g.runlist.contains(1) && g.bar0.peek(0x800000 + 8) == 0);
  CHECK((g.bar0.peek(0x800004 + 8) & (1u << 10)) == 0);   // never enabled
  CHECK(g.bar0.writes_to(0xbb0090).empty());
  g.bar0.poke(0x002b0c, 0);
  CHECK(ch.create(g.fifo, g.runlist, g.bar0, g.time, g.config(m, 1, 1)) == S::Ok);
  NvTuringChannel twice;
  CHECK(ch.create(g.fifo, g.runlist, g.bar0, g.time, g.config(m, 2, 1)) == S::BadArgument);   // already live

  // The preempt of the teardown times out: the rest still runs and the timeout is reported.
  g.bar0.define(0x002634).on_read([](uint64_t v) { return v | (1u << 20); });   // PENDING never clears
  CHECK(ch.destroy(g.bar0, g.time) == S::Timeout);
  CHECK(!ch.live() && !g.runlist.contains(1) && g.bar0.peek(0x800000 + 8) == 0);
}

void channel_ampere() {
  Gpu g(0x174);
  CHECK(g.init_fifo() == S::Ok);
  CHECK(g.init_runlist(g.fifo.runlists()[0]) == S::Ok);
  FakeChannelMemory m(&g.log, 0);
  NvTuringChannelConfig c = g.config(m, 9, 2);
  c.nonstall_vector = 0x0a7;
  c.privileged = false;
  NvTuringChannel ch;
  g.log.clear();
  CHECK(ch.create(g.fifo, g.runlist, g.bar0, g.time, c) == S::Ok);
  CHECK(ch.token().value() == 0x00120009u);
  // GA100+: no USERD in RAMFC (the runlist entry carries it), INTR_NOTIFY = CTRL_CPU | the non-stall vector.
  CHECK(m.word(0x008) == 0 && m.word(0x00c) == 0);
  CHECK(m.word(0x0f8) == (0x80000000u | 0x0a7) && m.word(0x0e4) == 0 && m.word(0x0f4) == 0x1000);
  // The runlist block's submit, the channel RAM enable and the internal doorbell, then the usermode doorbell.
  CHECK(g.bar0.peek(0x002080) == uint32_t(FakeRunlistMemory::kA) && g.bar0.peek(0x002088) == 2);
  CHECK(g.log.in_order({ev("bar0", true, 0x002088, 2), ev("bar0", true, 0x00a00000 + 4 * 9, 2), ev("bar0", true, 0x002090, 9),
                        ev("bar0", true, 0xbb0090, 0x00120009)}));
  CHECK(ch.submit(g.bar0, g.time, 0x4000, 16, true, false) == S::Ok);
  CHECK(g.bar0.writes_to(0xbb0090).back() == 0x00120009u);
  // Teardown: channel RAM disable, the TSG preempt in the block, the runlist without it, channel RAM cleared.
  g.log.clear();
  CHECK(ch.destroy(g.bar0, g.time) == S::Ok);
  CHECK(g.log.in_order({ev("bar0", true, 0x00a00000 + 4 * 9, 3), ev("bar0", true, 0x002098, 0x01000002), ev("bar0", true, 0x002088, 0),
                        ev("bar0", true, 0x00a00000 + 4 * 9, 0xffffffff)}));
  // An ID beyond the block's channels.
  CHECK(ch.create(g.fifo, g.runlist, g.bar0, g.time, g.config(m, 2048, 2)) == S::BadArgument);
}

void recovery() {
  Gpu g(0x164);
  CHECK(g.init_fifo() == S::Ok);
  CHECK(g.init_runlist(g.fifo.runlists()[0]) == S::Ok);
  FakeChannelMemory m0(&g.log, 0), m1(&g.log, 1);
  NvTuringChannel a, b;
  CHECK(a.create(g.fifo, g.runlist, g.bar0, g.time, g.config(m0, 1, 7)) == S::Ok);
  CHECK(b.create(g.fifo, g.runlist, g.bar0, g.time, g.config(m1, 2, 9)) == S::Ok);
  // GR (engine 0) holds TSG 7, CE0 (engine 1) TSG 9.
  g.bar0.define(0x002640).reset_value((1u << 12) | 7);
  g.bar0.define(0x002648).reset_value((1u << 12) | 9);
  g.bar0.define(0x002638).self_clearing(0xffffffffu);   // the runlist preempt finishes at once
  g.log.clear();
  NvTuringChannel* killed[] = {&a};
  NvTuringRecoveryReport report;
  CHECK(nv_turing_recover(g.runlist, g.bar0, g.time, ArrayView<NvTuringChannel* const>(killed, 1), &report) == S::Ok);
  CHECK(report.channels_killed == 1 && report.steps.channels_disabled == 1 && report.steps.engines_reset == 0x1);
  CHECK(!report.steps.preempt_timed_out && !report.steps.pbdmas_timed_out);
  CHECK(a.killed() && !b.killed() && !g.runlist.contains(1) && g.runlist.contains(2));
  // Block, preempt, disable, the GR reset through PMC bit 12, the runlist with TSG 9 only, the fault clear, unblock.
  CHECK(g.log.in_order({ev("bar0", true, 0x002630, 1), ev("bar0", true, 0x002638, 1), ev("bar0", true, 0x800004 + 8, g.bar0.peek(0x800004 + 8)),
                        ev("bar0", true, 0x000200, 0xffffefff), ev("bar0", true, 0x000200, 0xffffffff), ev("bar0", true, 0x002b08 + 0x0, 2),
                        ev("bar0", true, 0x00262c, 1), ev("bar0", true, 0x002630, 0)}));
  CHECK(g.bar0.writes_to(0x000200).size() == 2);   // CE0 was not reset
  CHECK(g.runlist.entries() == 2 && (g.rl.word(g.runlist.current_buffer(), 0x18) & 0xfff) == 2);
  // A killed channel: every later use answers Killed (nouveau's ENODEV).
  CHECK(a.submit(g.bar0, g.time, 0x1000, 8, false, false) == S::Killed);
  uint32_t words[32];
  mf::NvMemFifoPushWriter push(g.fifo.memfifo_chip(), ArrayView<uint32_t>(words, 32));
  uint32_t seq = 0;
  CHECK(a.emit_fence(push, &seq) == S::Killed && push.size() == 0);
  CHECK(a.wait_fence(g.time, 1, 10) == S::Killed);
  // Recovering it again, or a channel of another runlist, is refused.
  CHECK(nv_turing_recover(g.runlist, g.bar0, g.time, ArrayView<NvTuringChannel* const>(killed, 1), &report) == S::BadArgument);
  CHECK(nv_turing_recover(g.runlist, g.bar0, g.time, ArrayView<NvTuringChannel* const>(), &report) == S::BadArgument);
  // Its teardown only unbinds (recovery disabled it and took it off the runlist).
  const uint64_t writes = g.bar0.write_count();
  CHECK(a.destroy(g.bar0, g.time) == S::Ok);
  CHECK(g.bar0.write_count() == writes + 1 && g.bar0.peek(0x800000 + 8) == 0);
  CHECK(b.destroy(g.bar0, g.time) == S::Ok && g.runlist.size() == 0);

  // The engine holding the TSG has no reset ID, and the runlist preempt never finishes: both are reported, recovery still commits and
  // unblocks, and the channel is killed.
  {
    Gpu h(0x164);
    CHECK(h.init_fifo() == S::Ok);
    NvTuringRunlistInfo info = h.fifo.runlists()[0];
    info.engine_resets[0] = 0xffffffffu;
    CHECK(h.init_runlist(info) == S::Ok);
    FakeChannelMemory n(&h.log, 0);
    NvTuringChannel x;
    CHECK(x.create(h.fifo, h.runlist, h.bar0, h.time, h.config(n, 1, 7)) == S::Ok);
    h.bar0.define(0x002640).reset_value((1u << 12) | 7);
    // 0x002638 keeps what is written: the pending bit never clears.
    NvTuringChannel* one[] = {&x};
    NvTuringRecoveryReport r;
    CHECK(nv_turing_recover(h.runlist, h.bar0, h.time, ArrayView<NvTuringChannel* const>(one, 1), &r) == S::Timeout);
    CHECK(r.steps.preempt_timed_out && r.steps.engine_reset_failed == 0x1 && r.steps.engines_reset == 0);
    CHECK(h.bar0.writes_to(0x000200).empty());
    CHECK(x.killed() && r.channels_killed == 1 && !h.runlist.contains(1) && h.bar0.peek(0x002630) == 0);
  }
}

}  // namespace

int main() {
  tokens();
  routes();
  subchannels();
  fifo_turing();
  fifo_ampere();
  runlist_init();
  channel_turing();
  channel_tsgs();
  channel_refusals();
  channel_ampere();
  recovery();
  for (const S s : {S::Ok, S::Unsupported, S::BadArgument, S::Timeout, S::Dead, S::NoRoom, S::Killed, S::Failed}) {
    CHECK(nv_turing_fifo_status_name(s)[0] != '?');
  }
  return report("NvTuringChannelTest");
}
