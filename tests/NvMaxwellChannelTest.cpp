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

// Command submission of the Maxwell/Pascal unit against docs/Hardware/Nvidia/MaxwellPascal.md section 10 (and the Kepler channel model
// of NVE0Kepler.md 10 it refers to): the RAMFC words of the 10.1 table for Maxwell and Pascal, kernel and user channels, the USERD words of
// step 4, the bind / enable / disable / unbind writes, the preempt of 10.3, the runlist submit of 10.2 with its poll, the TSG and channel
// entries (the Pascal runq bit) as the hardware reads them from the double buffer, the GPFIFO entry and kick-off of 10.4, the open and
// close sequences in order, every timeout and dead GPU, the undo of a failed open, allocation failure at every index, and several threads
// opening and closing channels at once.
#include <string.h>
#include <deque>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeNvMaxwellCheck.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellChannel.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellRegisters.hpp"

using namespace hardware::nv_maxwell;
using drivertest::FakeDriverTime;
using A = hardware::nv_memfifo::NvMemFifoAperture;

namespace {

uint32_t load(const std::vector<uint8_t>& bytes, size_t at) {
  uint32_t v = 0;
  memcpy(&v, bytes.data() + at, 4);
  return v;
}

ByteView bv(std::vector<uint8_t>& bytes) { return ByteView(bytes.data(), bytes.size()); }

// A channel with its own memory (instance block in VRAM, USERD in the USERD array).
struct Channel {
  std::vector<uint8_t> instance = std::vector<uint8_t>(0x1000, 0xcd);
  std::vector<uint8_t> userd = std::vector<uint8_t>(0x200, 0xcd);
  NvMaxwellChannelDesc desc;
  Channel(const NvMaxwellChip& chip, uint32_t id, uint8_t runlist) {
    desc.id = id;
    desc.runlist = runlist;
    desc.root.aperture = chip.tegra ? A::SystemNonCoherent : A::Vram;
    desc.root.address = 0x200000 + 0x1000ull * id;
    desc.root.big_page_64k = chip.is_pascal();
    desc.root.limit = (uint64_t{1} << (chip.is_pascal() ? 49 : 40)) - 1;
    desc.memory.instance = bv(instance);
    desc.memory.instance_address = 0x01000000 + 0x1000ull * id;
    desc.memory.instance_aperture = chip.tegra ? A::SystemNonCoherent : A::Vram;
    desc.memory.userd = bv(userd);
    desc.memory.userd_address = 0x00400000 + 0x200ull * id;
    desc.memory.userd_aperture = chip.tegra ? A::SystemNonCoherent : A::Vram;
    desc.memory.gpfifo_address = 0x0000001234560000ull;
    desc.memory.gpfifo_entries = 512;
  }
};

// GR on runlist 0 (two PBDMAs), CE0 on runlist 2 (one PBDMA).
NvMaxwellFifoInfo fifo_info(uint32_t channels = 512) {
  NvMaxwellFifoInfo f;
  f.channels = channels;
  f.pbdma_mask = 0x7;
  f.pbdma_count = 3;
  f.pbdma_runlists[0] = 1u << 0;
  f.pbdma_runlists[1] = 1u << 0;
  f.pbdma_runlists[2] = 1u << 2;
  f.engine_count = 2;
  f.engines[0].kind = NvMaxwellEngineKind::Gr;
  f.engines[0].runlist = 0;
  f.engines[1].kind = NvMaxwellEngineKind::Ce;
  f.engines[1].engine_id = 1;
  f.engines[1].runlist = 2;
  return f;
}

// BAR0 whose channel-control trigger bits read 0 again (they are write-1 triggers).
void define_channel_controls(nvmaxtest::Bar0& bar0, uint32_t channels) {
  for (uint32_t id = 0; id < channels; ++id) bar0.define(reg::kFifoChannelControl + 8 * id).self_clearing(0xc00);
}

void test_prepare_maxwell() {
  const NvMaxwellChip chip = nvmaxtest::chip(0x124);   // GM204
  Channel ch(chip, 5, 0);
  CHECK(nvmaxwell_channel_prepare(chip, ch.desc) == NvMaxwellStatus::Ok);
  const auto& i = ch.instance;
  CHECK_EQ(load(i, 0x08), 0x00400000u + 0x200 * 5);   // USERD low (VRAM: target 0)
  CHECK_EQ(load(i, 0x0c), 0u);
  CHECK_EQ(load(i, 0x10), 0x0000faceu);
  CHECK_EQ(load(i, 0x30), 0xfffff902u);
  CHECK_EQ(load(i, 0x48), 0x34560000u);
  CHECK_EQ(load(i, 0x4c), 0x12u | (9u << 16));          // address bits 39:32 | log2(512) << 16
  CHECK_EQ(load(i, 0x84), 0x20400000u);
  CHECK_EQ(load(i, 0x94), 0x30000fffu);
  CHECK_EQ(load(i, 0x9c), 0x00000100u);
  CHECK_EQ(load(i, 0xac), 0x0000001fu);
  CHECK_EQ(load(i, 0xb8), 0xf8000000u);
  CHECK_EQ(load(i, 0xe4), 0u);                           // user channel
  CHECK_EQ(load(i, 0xe8), 5u);
  CHECK_EQ(load(i, 0xf4), 0u);                           // Maxwell: no CONFIG word
  CHECK_EQ(load(i, 0xf8), 0x10003080u);
  CHECK_EQ(load(i, 0xfc), 0x10000010u);
  // Every other RAMFC word is cleared.
  static constexpr uint32_t kSet[] = {0x08, 0x10, 0x30, 0x48, 0x4c, 0x84, 0x94, 0x9c, 0xac, 0xb8, 0xe8, 0xf8, 0xfc};
  for (uint32_t at = 0; at < 0x200; at += 4) {
    bool listed = false;
    for (const uint32_t s : kSet) listed |= s == at;
    if (!listed) CHECK_EQ(load(i, at), 0u);
  }
  // The page directory (9.1): VRAM, 128 KiB big pages (no bit 11), address, limit.
  CHECK_EQ(load(i, 0x200) & 0x3u, 0u);
  CHECK_EQ(load(i, 0x200) & ~0xfffu, 0x200000u + 0x5000);
  CHECK_EQ(load(i, 0x200) & (1u << 11), 0u);
  CHECK_EQ(load(i, 0x208), 0xffffffffu);
  CHECK_EQ(load(i, 0x20c), 0xffu);
  // USERD step 4: those ten words cleared, nothing else touched.
  static constexpr uint32_t kCleared[] = {0x40, 0x44, 0x48, 0x4c, 0x50, 0x58, 0x5c, 0x60, 0x88, 0x8c};
  for (uint32_t at = 0; at < 0x200; at += 4) {
    bool cleared = false;
    for (const uint32_t c : kCleared) cleared |= c == at;
    CHECK_EQ(load(ch.userd, at), cleared ? 0u : 0xcdcdcdcdu);
  }
}

void test_prepare_pascal() {
  const NvMaxwellChip chip = nvmaxtest::chip(0x134);   // GP104
  Channel ch(chip, 7, 0);
  ch.desc.privileged = true;
  ch.desc.replayable = true;
  CHECK(nvmaxwell_channel_prepare(chip, ch.desc) == NvMaxwellStatus::Ok);
  CHECK_EQ(load(ch.instance, 0xe4), 0x20u);    // HCE privileged
  CHECK_EQ(load(ch.instance, 0xf4), 0x100u);   // Pascal CONFIG for a kernel channel
  CHECK_EQ(load(ch.instance, 0xe8), 7u);
  const uint32_t pdb = load(ch.instance, 0x200);
  CHECK((pdb & (1u << 10)) != 0);              // VER2
  CHECK((pdb & (1u << 11)) != 0);              // 64 KiB
  CHECK((pdb & 0x30u) == 0x30u);               // replay TEX/GCC
  // A user channel has no CONFIG word.
  Channel user(chip, 8, 0);
  CHECK(nvmaxwell_channel_prepare(chip, user.desc) == NvMaxwellStatus::Ok);
  CHECK_EQ(load(user.instance, 0xf4), 0u);
  CHECK_EQ(load(user.instance, 0xe4), 0u);
  // GP10B: system memory only; the USERD target of non-coherent memory.
  const NvMaxwellChip tegra = nvmaxtest::chip(0x13b);
  Channel t(tegra, 1, 0);
  CHECK(nvmaxwell_channel_prepare(tegra, t.desc) == NvMaxwellStatus::Ok);
  CHECK_EQ(load(t.instance, 0x08) & 0x3u, 3u);
  t.desc.memory.instance_aperture = A::Vram;
  CHECK(nvmaxwell_channel_prepare(tegra, t.desc) == NvMaxwellStatus::BadArgument);
}

void test_prepare_failures() {
  const NvMaxwellChip chip = nvmaxtest::chip(0x124);
  Channel ch(chip, 1, 0);
  auto refused = [&](auto change) {
    Channel c(chip, 1, 0);
    change(c.desc);
    CHECK(nvmaxwell_channel_prepare(chip, c.desc) == NvMaxwellStatus::BadArgument);
  };
  refused([](NvMaxwellChannelDesc& d) { d.id = 4096; });
  refused([](NvMaxwellChannelDesc& d) { d.memory.instance = d.memory.instance.first(0xfff); });
  refused([](NvMaxwellChannelDesc& d) { d.memory.userd = d.memory.userd.first(0x1fc); });
  refused([](NvMaxwellChannelDesc& d) { d.memory.instance_address += 0x800; });
  refused([](NvMaxwellChannelDesc& d) { d.memory.instance_address = uint64_t{1} << 40; });
  refused([](NvMaxwellChannelDesc& d) { d.memory.userd_address += 0x100; });
  refused([](NvMaxwellChannelDesc& d) { d.memory.gpfifo_address += 4; });
  refused([](NvMaxwellChannelDesc& d) { d.memory.gpfifo_entries = 384; });
  refused([](NvMaxwellChannelDesc& d) { d.memory.gpfifo_entries = 1; });
  refused([](NvMaxwellChannelDesc& d) { d.memory.userd_aperture = A::Peer; });
  refused([](NvMaxwellChannelDesc& d) { d.replayable = true; });   // replay is Pascal's (9.1)
  CHECK(nvmaxwell_channel_prepare(chip, ch.desc) == NvMaxwellStatus::Ok);
}

void test_registers() {
  {
    nvmaxtest::Bar0 bar0;
    define_channel_controls(bar0, 8);
    bar0.poke(reg::kFifoChannelControl + 8 * 3, 0x00000001);   // some status bit that must survive the runlist select
    CHECK(nvmaxwell_channel_bind(bar0, 3, 2, 0x01003000, A::Vram) == NvMaxwellStatus::Ok);
    CHECK(nvmaxwell_channel_enable(bar0, 3) == NvMaxwellStatus::Ok);
    CHECK(nvmaxwell_channel_disable(bar0, 3) == NvMaxwellStatus::Ok);
    CHECK(nvmaxwell_channel_unbind(bar0, 3) == NvMaxwellStatus::Ok);
    CHECK(bar0.wrote_exactly({{0x800004 + 24, 0x00020001},          // runlist select first (Kepler model), other bits kept
                              {0x800000 + 24, 0x80000000u | 0x1003},
                              {0x800004 + 24, 0x00020401},          // ENABLE_SET
                              {0x800004 + 24, 0x00020801},          // ENABLE_CLR
                              {0x800000 + 24, 0}}));
    CHECK(nvmaxwell_channel_bind(bar0, 4, 0, 0x7000, A::SystemNonCoherent) == NvMaxwellStatus::Ok);
    CHECK_EQ(bar0.writes_to(0x800000 + 32).back(), 0xb0000007u);
    CHECK(nvmaxwell_channel_bind(bar0, 4, 0, 0x7000, A::SystemCoherent) == NvMaxwellStatus::Ok);
    CHECK_EQ(bar0.writes_to(0x800000 + 32).back(), 0xa0000007u);
    const size_t before = bar0.writes().size();
    CHECK(nvmaxwell_channel_bind(bar0, 4096, 0, 0x7000, A::Vram) == NvMaxwellStatus::BadArgument);
    CHECK(nvmaxwell_channel_bind(bar0, 1, 16, 0x7000, A::Vram) == NvMaxwellStatus::BadArgument);
    CHECK(nvmaxwell_channel_bind(bar0, 1, 0, 0x7800, A::Vram) == NvMaxwellStatus::BadArgument);
    CHECK(nvmaxwell_channel_bind(bar0, 1, 0, 0x7000, A::Peer) == NvMaxwellStatus::BadArgument);
    CHECK(nvmaxwell_channel_enable(bar0, 4096) == NvMaxwellStatus::BadArgument);
    CHECK(nvmaxwell_channel_unbind(bar0, 4096) == NvMaxwellStatus::BadArgument);
    CHECK_EQ(bar0.writes().size(), before);
  }
  {
    nvmaxtest::Bar0 dead;
    dead.set_dead(true);
    CHECK(nvmaxwell_channel_bind(dead, 1, 0, 0x7000, A::Vram) == NvMaxwellStatus::DeviceLost);
    CHECK(nvmaxwell_channel_enable(dead, 1) == NvMaxwellStatus::DeviceLost);
  }
}

void test_preempt_and_submit() {
  FakeDriverTime time;
  {
    nvmaxtest::Bar0 bar0;
    CHECK(nvmaxwell_preempt(bar0, time, false, 9) == NvMaxwellStatus::Ok);
    CHECK(nvmaxwell_preempt(bar0, time, true, 0x123) == NvMaxwellStatus::Ok);
    CHECK(bar0.wrote_exactly({{reg::kFifoPreempt, 9}, {reg::kFifoPreempt, 0x01000123}}));
    CHECK(nvmaxwell_preempt(bar0, time, true, 0x1000) == NvMaxwellStatus::BadArgument);
  }
  {
    nvmaxtest::Bar0 bar0;
    FakeDriverTime t;
    bar0.define(reg::kFifoPreempt).on_write([&](uint64_t v) { bar0.poke(reg::kFifoPreempt, v | (1u << 20)); });
    t.at(700, [&] { bar0.poke(reg::kFifoPreempt, 0); });
    CHECK(nvmaxwell_preempt(bar0, t, false, 1) == NvMaxwellStatus::Ok);
    CHECK(t.total_delay_us() >= 700);
    nvmaxtest::Bar0 stuck;
    FakeDriverTime t2;
    stuck.poke(reg::kFifoPreempt, 1u << 20);
    stuck.define(reg::kFifoPreempt).read_only();
    CHECK(nvmaxwell_preempt(stuck, t2, false, 1) == NvMaxwellStatus::Timeout);
    CHECK(t2.total_delay_us() >= 2'000'000);
    nvmaxtest::Bar0 dead;
    dead.set_dead(true);
    CHECK(nvmaxwell_preempt(dead, time, false, 1) == NvMaxwellStatus::DeviceLost);
  }
  {
    nvmaxtest::Bar0 bar0;
    CHECK(nvmaxwell_runlist_submit(bar0, time, 2, A::Vram, 0x00abc000, 5) == NvMaxwellStatus::Ok);
    CHECK(nvmaxwell_runlist_submit(bar0, time, 0, A::SystemNonCoherent, 0x00def000, 0xffff) == NvMaxwellStatus::Ok);
    CHECK(bar0.wrote_exactly({{reg::kFifoRunlistBase, 0x00000abc}, {reg::kFifoRunlistSubmit, 0x00200005},
                              {reg::kFifoRunlistBase, 0x30000def}, {reg::kFifoRunlistSubmit, 0x0000ffff}}));
    CHECK_EQ(bar0.read_count(reg::kFifoRunlistStatus + 16), 1u);
    const size_t before = bar0.writes().size();
    CHECK(nvmaxwell_runlist_submit(bar0, time, 0, A::SystemCoherent, 0x1000, 1) == NvMaxwellStatus::BadArgument);
    CHECK(nvmaxwell_runlist_submit(bar0, time, 0, A::Vram, 0x1800, 1) == NvMaxwellStatus::BadArgument);
    CHECK(nvmaxwell_runlist_submit(bar0, time, 0, A::Vram, 0x1000, 0x10000) == NvMaxwellStatus::BadArgument);
    CHECK(nvmaxwell_runlist_submit(bar0, time, 16, A::Vram, 0x1000, 1) == NvMaxwellStatus::BadArgument);
    CHECK_EQ(bar0.writes().size(), before);
    nvmaxtest::Bar0 pending;
    FakeDriverTime t;
    pending.poke(reg::kFifoRunlistStatus + 8 * 3, 1u << 20);
    CHECK(nvmaxwell_runlist_submit(pending, t, 3, A::Vram, 0x1000, 1) == NvMaxwellStatus::Timeout);
    CHECK(t.total_delay_us() >= 2'000'000);
    pending.poke(reg::kFifoRunlistStatus + 8 * 3, 0xbadf1100);
    CHECK(nvmaxwell_runlist_submit(pending, time, 3, A::Vram, 0x1000, 1) == NvMaxwellStatus::PrivError);
  }
}

void test_gpfifo() {
  const Optional<NvMaxwellGpfifoEntry> e = nvmaxwell_gpfifo_entry(0x00000012345678f0ull, 0x40, false, false);
  CHECK(e.has_value());
  if (e.has_value()) {
    CHECK_EQ(e.value().word0, 0x345678f0u);
    CHECK_EQ(e.value().word1, 0x12u | (0x40u << 10));
  }
  const Optional<NvMaxwellGpfifoEntry> s = nvmaxwell_gpfifo_entry(0x1000, 0x1fffff, true, true);
  CHECK(s.has_value());
  if (s.has_value()) CHECK_EQ(s.value().word1, (1u << 9) | (0x1fffffu << 10) | (1u << 31));
  CHECK(!nvmaxwell_gpfifo_entry(0x1002, 1).has_value());
  CHECK(!nvmaxwell_gpfifo_entry(uint64_t{1} << 40, 1).has_value());
  CHECK(!nvmaxwell_gpfifo_entry(0x1000, 0).has_value());
  CHECK(!nvmaxwell_gpfifo_entry(0x1000, 0x200000).has_value());
  std::vector<uint8_t> userd(0x200, 0);
  CHECK(nvmaxwell_kick(bv(userd), 17, 512) == NvMaxwellStatus::Ok);
  CHECK_EQ(load(userd, 0x8c), 17u);
  CHECK(nvmaxwell_kick(bv(userd), 512, 512) == NvMaxwellStatus::BadArgument);
  CHECK(nvmaxwell_kick(bv(userd).first(0x100), 1, 512) == NvMaxwellStatus::BadArgument);
  userd[0x88] = 9;
  const Optional<uint32_t> get = nvmaxwell_gp_get(ConstByteView(userd.data(), userd.size()));
  CHECK(get.has_value() && get.value() == 9u);
}

struct Runlists {
  std::vector<uint8_t> mem[4];
  NvMaxwellRunlistBuffer buffer[4];
  Runlists(A aperture = A::Vram) {
    for (int i = 0; i < 4; ++i) {
      mem[i].assign(0x1000, 0xcd);
      buffer[i].view = bv(mem[i]);
      buffer[i].address = 0x00800000 + 0x1000ull * i;
      buffer[i].aperture = aperture;
    }
  }
};

void test_scheduler_maxwell() {
  const NvMaxwellChip chip = nvmaxtest::chip(0x124);
  drivertest::DmaArena arena(1u << 20);
  nvmaxtest::Bar0 bar0;
  define_channel_controls(bar0, 64);
  FakeDriverTime time;
  const NvMaxwellFifoInfo fifo = fifo_info();
  NvMaxwellScheduler sched(arena, chip, fifo);
  Runlists rl;
  CHECK(sched.add_runlist(1, rl.buffer[0], rl.buffer[1]) == NvMaxwellStatus::BadArgument);   // no engine uses runlist 1
  CHECK(sched.add_runlist(0, rl.buffer[0], rl.buffer[1]) == NvMaxwellStatus::Ok);
  CHECK(sched.add_runlist(0, rl.buffer[0], rl.buffer[1]) == NvMaxwellStatus::InUse);
  // A bare channel (Maxwell allows channels outside TSGs): the open sequence of 10.1.
  Channel a(chip, 3, 0);
  CHECK(sched.open_channel(bar0, time, a.desc, {}, 0) == NvMaxwellStatus::Ok);
  CHECK(bar0.wrote_exactly({{reg::kFlush, 1},
                            {0x800004 + 24, 0x00000000},
                            {0x800000 + 24, 0x80000000u | 0x1003},
                            {reg::kFifoRunlistBase, 0x00000800},          // buffer 0 first, then they alternate
                            {reg::kFifoRunlistSubmit, 0x00000001},
                            {0x800004 + 24, 0x00000400}}));
  CHECK_EQ(load(rl.mem[0], 0), 3u);
  CHECK_EQ(load(rl.mem[0], 4), 0x01003u);
  CHECK_EQ(sched.runlist_entries(0), 1u);
  CHECK(sched.open_channel(bar0, time, a.desc, {}, 0) == NvMaxwellStatus::InUse);
  CHECK(sched.open_channel(bar0, time, a.desc, {}, 1) == NvMaxwellStatus::BadArgument);   // no runq bit before Pascal
  // A TSG with two channels: the header, then exactly its channels; the bare channel after the groups; written to the other buffer.
  CHECK(sched.create_tsg(0, 0x20, {}) == NvMaxwellStatus::Ok);
  CHECK(sched.create_tsg(0, 0x20, {}) == NvMaxwellStatus::InUse);
  CHECK(sched.create_tsg(1, 0x21, {}) == NvMaxwellStatus::BadArgument);
  CHECK(sched.create_tsg(0, 0x21, {0, 3}) == NvMaxwellStatus::BadArgument);
  CHECK(sched.create_tsg(0, 0x21, {128, 4}) == NvMaxwellStatus::BadArgument);    // 10.2: the scale field is bits 15:14
  CHECK(sched.create_tsg(0, 0x21, {128, 0xf}) == NvMaxwellStatus::BadArgument);
  CHECK(sched.create_tsg(0, 512, {}) == NvMaxwellStatus::BadArgument);
  Channel b(chip, 4, 0), c(chip, 5, 0);
  CHECK(sched.open_channel(bar0, time, b.desc, 0x20u, 0) == NvMaxwellStatus::Ok);
  CHECK(sched.open_channel(bar0, time, c.desc, 0x20u, 0) == NvMaxwellStatus::Ok);
  CHECK_EQ(sched.runlist_entries(0), 4u);
  const std::vector<uint8_t>& list = rl.mem[0];   // third commit: buffer 0 again
  CHECK_EQ(load(list, 0), (2u << 26) | (128u << 18) | (3u << 14) | 0x2000u | 0x20u);
  CHECK_EQ(load(list, 4), 0u);
  CHECK_EQ(load(list, 8), 4u);
  CHECK_EQ(load(list, 12), 0x01004u);
  CHECK_EQ(load(list, 16), 5u);
  CHECK_EQ(load(list, 24), 3u);
  CHECK_EQ(bar0.writes_to(reg::kFifoRunlistBase).back(), 0x00000800u);
  CHECK_EQ(bar0.writes_to(reg::kFifoRunlistSubmit).back(), 4u);
  // Fault lookup and groups (14.3).
  const Optional<NvMaxwellChannelRecord> found = sched.find_instance(0x01005000);
  CHECK(found.has_value() && found.value().id == 5 && found.value().in_tsg && found.value().tsg == 0x20);
  CHECK(!sched.find_instance(0x01009000).has_value());
  uint32_t group[4] = {};
  CHECK_EQ(sched.group_of(5, ArrayView<uint32_t>(group)), 2u);
  CHECK(group[0] == 4 && group[1] == 5);
  CHECK_EQ(sched.group_of(3, ArrayView<uint32_t>(group)), 1u);
  CHECK(sched.destroy_tsg(0x20) == NvMaxwellStatus::InUse);
  // Close: disable, preempt the TSG, off the runlist, unbind.
  const size_t mark = bar0.writes().size();
  CHECK(sched.close_channel(bar0, time, 4) == NvMaxwellStatus::Ok);
  CHECK(bar0.wrote_exactly({{0x800004 + 32, 0x00000800},
                            {reg::kFifoPreempt, 0x01000020},
                            {reg::kFifoRunlistBase, 0x00000801},
                            {reg::kFifoRunlistSubmit, 3},
                            {0x800000 + 32, 0}},
                           mark));
  CHECK_EQ(load(rl.mem[1], 0) >> 26, 1u);   // the group now holds one channel
  // Killing a channel takes it off at the next commit; closing it then only unbinds.
  const uint32_t dead[] = {5};
  CHECK_EQ(sched.kill(ArrayView<const uint32_t>(dead)), 1u);
  CHECK(sched.commit(bar0, time, 0) == NvMaxwellStatus::Ok);
  CHECK_EQ(sched.runlist_entries(0), 1u);                   // the empty group is not listed
  const size_t mark2 = bar0.writes().size();
  CHECK(sched.close_channel(bar0, time, 5) == NvMaxwellStatus::Ok);
  CHECK(bar0.wrote_exactly({{0x800000 + 40, 0}}, mark2));
  CHECK(sched.destroy_tsg(0x20) == NvMaxwellStatus::Ok);
  CHECK(sched.close_channel(bar0, time, 3) == NvMaxwellStatus::Ok);
  CHECK_EQ(sched.runlist_entries(0), 0u);
  CHECK_EQ(sched.channel_count(), 0u);
  CHECK(sched.close_channel(bar0, time, 3) == NvMaxwellStatus::BadArgument);
}

void test_scheduler_pascal() {
  const NvMaxwellChip chip = nvmaxtest::chip(0x134);
  drivertest::DmaArena arena(1u << 20);
  nvmaxtest::Bar0 bar0;
  define_channel_controls(bar0, 64);
  FakeDriverTime time;
  NvMaxwellScheduler sched(arena, chip, fifo_info());
  Runlists rl;
  CHECK(sched.add_runlist(0, rl.buffer[0], rl.buffer[1]) == NvMaxwellStatus::Ok);
  CHECK(sched.add_runlist(2, rl.buffer[2], rl.buffer[3]) == NvMaxwellStatus::Ok);
  Channel a(chip, 1, 0);
  CHECK(sched.open_channel(bar0, time, a.desc, {}, 0) == NvMaxwellStatus::BadArgument);   // Pascal: TSGs only
  CHECK(sched.create_tsg(0, 1, {64, 2}) == NvMaxwellStatus::Ok);
  CHECK(sched.create_tsg(2, 2, {}) == NvMaxwellStatus::Ok);
  CHECK(sched.open_channel(bar0, time, a.desc, 2u, 0) == NvMaxwellStatus::BadArgument);   // TSG of another runlist
  CHECK(sched.open_channel(bar0, time, a.desc, 1u, 1) == NvMaxwellStatus::Ok);            // runq 1: runlist 0 has two PBDMAs
  CHECK_EQ(load(rl.mem[0], 0), (1u << 26) | (64u << 18) | (2u << 14) | 0x2000u | 1u);
  CHECK_EQ(load(rl.mem[0], 8), 1u | (1u << 14));                                          // the runq bit
  CHECK_EQ(load(rl.mem[0], 12), 0x01001u);
  Channel ce(chip, 2, 2);
  CHECK(sched.open_channel(bar0, time, ce.desc, 2u, 1) == NvMaxwellStatus::BadArgument);   // runlist 2 has one PBDMA
  CHECK(sched.open_channel(bar0, time, ce.desc, 2u, 0) == NvMaxwellStatus::Ok);
  CHECK_EQ(bar0.writes_to(reg::kFifoRunlistSubmit).back(), (2u << 20) | 2u);
  CHECK_EQ(bar0.writes_to(0x800004 + 16).front(), 0x00020000u);   // runlist 2 selected
  // 63 channels per group at most.
  CHECK(sched.create_tsg(0, 3, {}) == NvMaxwellStatus::Ok);
  std::deque<Channel> many;
  bool all_ok = true;
  for (uint32_t i = 0; i < 64; ++i) {
    many.emplace_back(chip, 100 + i, 0);
    const NvMaxwellStatus s = sched.open_channel(bar0, time, many.back().desc, 3u, 0);
    all_ok &= i < 63 ? s == NvMaxwellStatus::Ok : s == NvMaxwellStatus::InUse;
  }
  CHECK(all_ok);
  CHECK_EQ(sched.runlist_entries(0), 1u + 1u + 1u + 63u);   // group 1 (one channel) and group 3 (63 channels)
  for (uint32_t i = 0; i < 63; ++i) CHECK(sched.close_channel(bar0, time, 100 + i) == NvMaxwellStatus::Ok);
  // GP10B: VRAM runlists refused.
  const NvMaxwellChip tegra = nvmaxtest::chip(0x13b);
  NvMaxwellScheduler t(arena, tegra, fifo_info());
  CHECK(t.add_runlist(0, rl.buffer[0], rl.buffer[1]) == NvMaxwellStatus::BadArgument);
  Runlists sys(A::SystemNonCoherent);
  CHECK(t.add_runlist(0, sys.buffer[0], sys.buffer[1]) == NvMaxwellStatus::Ok);
}

void test_open_failures() {
  const NvMaxwellChip chip = nvmaxtest::chip(0x124);
  FakeDriverTime time;
  // The runlist update never completes: the open is undone (disabled, the list resubmitted without it, unbound).
  {
    drivertest::DmaArena arena(1u << 20);
    nvmaxtest::Bar0 bar0;
    define_channel_controls(bar0, 8);
    FakeDriverTime t;
    NvMaxwellScheduler sched(arena, chip, fifo_info());
    Runlists rl;
    CHECK(sched.add_runlist(0, rl.buffer[0], rl.buffer[1]) == NvMaxwellStatus::Ok);
    bar0.poke(reg::kFifoRunlistStatus, 1u << 20);
    Channel a(chip, 2, 0);
    CHECK(sched.open_channel(bar0, t, a.desc, {}, 0) == NvMaxwellStatus::Timeout);
    CHECK(bar0.wrote_in_order({{0x800000 + 16, 0x80001002u}, {reg::kFifoRunlistSubmit, 1}, {0x800004 + 16, 0x800},
                               {reg::kFifoRunlistSubmit, 0}, {0x800000 + 16, 0}}));
    CHECK(bar0.writes_to(0x800004 + 16).size() == 2u);   // the runlist select and the disable; never enabled
    CHECK_EQ(sched.channel_count(), 0u);
  }
  // The flush never ends: nothing bound.
  {
    drivertest::DmaArena arena(1u << 20);
    nvmaxtest::Bar0 bar0;
    FakeDriverTime t;
    NvMaxwellScheduler sched(arena, chip, fifo_info());
    Runlists rl;
    CHECK(sched.add_runlist(0, rl.buffer[0], rl.buffer[1]) == NvMaxwellStatus::Ok);
    bar0.define(reg::kFlush).on_write([&](uint64_t) { bar0.poke(reg::kFlush, 3); });
    Channel a(chip, 2, 0);
    CHECK(sched.open_channel(bar0, t, a.desc, {}, 0) == NvMaxwellStatus::Timeout);
    CHECK(bar0.writes_to(0x800000 + 16).empty());
    CHECK_EQ(sched.channel_count(), 0u);
  }
  // A dead GPU.
  {
    drivertest::DmaArena arena(1u << 20);
    nvmaxtest::Bar0 bar0;
    NvMaxwellScheduler sched(arena, chip, fifo_info());
    Runlists rl;
    CHECK(sched.add_runlist(0, rl.buffer[0], rl.buffer[1]) == NvMaxwellStatus::Ok);
    bar0.set_dead(true);
    Channel a(chip, 2, 0);
    CHECK(sched.open_channel(bar0, time, a.desc, {}, 0) == NvMaxwellStatus::DeviceLost);
    CHECK_EQ(sched.channel_count(), 0u);
  }
  // A runlist buffer too small for the list: refused, undone.
  {
    drivertest::DmaArena arena(1u << 20);
    nvmaxtest::Bar0 bar0;
    define_channel_controls(bar0, 8);
    NvMaxwellScheduler sched(arena, chip, fifo_info());
    Runlists rl;
    rl.buffer[0].view = rl.buffer[0].view.first(8);
    rl.buffer[1].view = rl.buffer[1].view.first(8);
    CHECK(sched.add_runlist(0, rl.buffer[0], rl.buffer[1]) == NvMaxwellStatus::Ok);
    Channel a(chip, 2, 0), b(chip, 3, 0);
    CHECK(sched.open_channel(bar0, time, a.desc, {}, 0) == NvMaxwellStatus::Ok);
    CHECK(sched.open_channel(bar0, time, b.desc, {}, 0) == NvMaxwellStatus::BadArgument);
    CHECK_EQ(sched.channel_count(), 1u);
    CHECK_EQ(bar0.writes_to(0x800000 + 24).back(), 0u);   // unbound again
  }
  // Allocation failure at every index: the scheduler's own lists.
  for (uint32_t n = 0;; ++n) {
    drivertest::DmaArena arena(1u << 20);
    const uint64_t before = arena.live_heap_allocations();
    NvMaxwellStatus s = NvMaxwellStatus::Ok;
    {
      nvmaxtest::Bar0 bar0;
      define_channel_controls(bar0, 8);
      NvMaxwellScheduler sched(arena, chip, fifo_info());
      Runlists rl;
      CHECK(sched.add_runlist(0, rl.buffer[0], rl.buffer[1]) == NvMaxwellStatus::Ok);
      arena.fail_after(n);
      s = sched.create_tsg(0, 1, {});
      Channel a(chip, 2, 0);
      if (s == NvMaxwellStatus::Ok) s = sched.open_channel(bar0, time, a.desc, 1u, 0);
      arena.clear_failures();
      CHECK(s == NvMaxwellStatus::Ok || s == NvMaxwellStatus::OutOfMemory);
      if (s == NvMaxwellStatus::OutOfMemory) CHECK_EQ(sched.channel_count(), 0u);
    }
    CHECK_EQ(arena.live_heap_allocations(), before);
    if (s == NvMaxwellStatus::Ok) break;
    if (n > 16) {
      CHECK(false);
      break;
    }
  }
}

void test_close_failures() {
  const NvMaxwellChip chip = nvmaxtest::chip(0x134);
  drivertest::DmaArena arena(1u << 20);
  nvmaxtest::Bar0 bar0;
  define_channel_controls(bar0, 8);
  FakeDriverTime time;
  NvMaxwellScheduler sched(arena, chip, fifo_info());
  Runlists rl;
  CHECK(sched.add_runlist(0, rl.buffer[0], rl.buffer[1]) == NvMaxwellStatus::Ok);
  CHECK(sched.create_tsg(0, 1, {}) == NvMaxwellStatus::Ok);
  Channel a(chip, 2, 0);
  CHECK(sched.open_channel(bar0, time, a.desc, 1u, 0) == NvMaxwellStatus::Ok);
  // The preempt hangs: reported, and the channel still leaves the runlist and is unbound.
  bar0.poke(reg::kFifoPreempt, 1u << 20);
  bar0.define(reg::kFifoPreempt).read_only();
  FakeDriverTime t;
  CHECK(sched.close_channel(bar0, t, 2) == NvMaxwellStatus::Timeout);
  CHECK_EQ(sched.runlist_entries(0), 0u);
  CHECK_EQ(bar0.writes_to(0x800000 + 16).back(), 0u);
  CHECK_EQ(sched.channel_count(), 0u);
}

// Several threads open and close their own channels on one runlist at once; the scheduler's mutex keeps the list consistent.
void test_threads() {
  const NvMaxwellChip chip = nvmaxtest::chip(0x124);
  drivertest::DmaArena arena(4u << 20);
  nvmaxtest::Bar0 bar0;
  define_channel_controls(bar0, 64);
  FakeDriverTime time;
  NvMaxwellScheduler sched(arena, chip, fifo_info());
  Runlists rl;
  CHECK(sched.add_runlist(0, rl.buffer[0], rl.buffer[1]) == NvMaxwellStatus::Ok);
  constexpr int kThreads = 4, kRounds = 25;
  std::vector<std::thread> threads;
  int failures[kThreads] = {};
  for (int t = 0; t < kThreads; ++t) {
    threads.emplace_back([&, t] {
      for (int r = 0; r < kRounds; ++r) {
        Channel c(chip, static_cast<uint32_t>(10 + t * 8 + (r % 8)), 0);
        failures[t] += sched.open_channel(bar0, time, c.desc, {}, 0) != NvMaxwellStatus::Ok;
        failures[t] += !sched.find_channel(c.desc.id).has_value();
        failures[t] += sched.close_channel(bar0, time, c.desc.id) != NvMaxwellStatus::Ok;
      }
    });
  }
  for (std::thread& th : threads) th.join();
  for (int t = 0; t < kThreads; ++t) CHECK_EQ(failures[t], 0);
  CHECK_EQ(sched.channel_count(), 0u);
  CHECK_EQ(sched.runlist_entries(0), 0u);
}

}  // namespace

int main() {
  test_prepare_maxwell();
  test_prepare_pascal();
  test_prepare_failures();
  test_registers();
  test_preempt_and_submit();
  test_gpfifo();
  test_scheduler_maxwell();
  test_scheduler_pascal();
  test_open_failures();
  test_close_failures();
  test_threads();
  return nvmaxtest::report("NvMaxwellChannelTest");
}
