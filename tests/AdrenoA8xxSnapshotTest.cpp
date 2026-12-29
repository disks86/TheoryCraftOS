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

// The A8xx GPU state capture (AdrenoA8xx.md section 15 "GPU state capture", AdrenoA8xx.Snapshot.md) against the banked GPU model with the capture
// model of tests/FakeAdrenoA8xxSnapshot.hpp: the generated tables, the crash dumper (script layout, the write order of a run, a timeout and an
// incomplete run, every builder limit), a whole capture for each KGSL table family with every value checked against the model's patterns and the
// crash-dumper capture equal to the AHB-only one, the stabilise bit around the memory pools, the debug-bus selection protocol, CX block 3, the trace
// buffer, the preemption record, a capture with the SMMU stalled, a dumper that hangs part-way, a cut capture, out of memory at every allocation,
// GX off and a GMU that refuses the vote.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <vector>
#include "FakeAdrenoA8xxBoard.hpp"
#include "FakeAdrenoA8xxSnapshot.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxCrashDumper.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxSnapshot.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuRegisters.hpp"

using namespace hardware::adreno_a8xx;
using drivertest::a8xx_chip;
using drivertest::FakeAdrenoA8xxBoard;
using drivertest::FakeAdrenoA8xxSnapshot;
namespace g = reg::gpu;
namespace sf = snapshot_format;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

struct Section {
  uint32_t type;
  std::vector<uint32_t> payload;
};

bool parse(ArrayView<const uint32_t> data, std::vector<Section>* out) {
  out->clear();
  size_t at = 0;
  while (at < data.size()) {
    if (data.size() - at < 2) return false;
    Section s;
    s.type = data[at];
    const uint32_t n = data[at + 1];
    if (n > data.size() - at - 2) return false;
    s.payload.assign(data.data() + at + 2, data.data() + at + 2 + n);
    out->push_back(std::move(s));
    at += 2 + n;
  }
  return true;
}

// The registers whose value depends on how the capture reads (the crash dumper's own controls and the two forms of the selection registers).
bool path_register(uint32_t reg) {
  return (reg >= g::kCpCrashDumpScriptBase && reg <= g::kCpCrashDumpStatus) || reg == g::kRbSubBlockSelCntlHost || reg == g::kRbSubBlockSelCntlCd ||
         reg == g::kCpApertureCntlHost || reg == g::kCpApertureCntlCd || reg == g::kCpApertureCntlGmu;
}

// Blanks the values of path_register()s in the ranges from `at` on.
void blank_path_registers(std::vector<uint32_t>& p, size_t at) {
  while (at + 2 <= p.size()) {
    const uint32_t first = p[at], count = p[at + 1];
    at += 2;
    if ((count & sf::kUnreadable) != 0) continue;
    for (uint32_t i = 0; i < count && at < p.size(); ++i, ++at)
      if (path_register(first + i)) p[at] = 0;
  }
}

// The sections without what differs between a crash-dumper and an AHB capture (the source, the aperture value, the end flags, the registers of
// path_register()).
std::vector<Section> normalized(const std::vector<Section>& in) {
  std::vector<Section> out = in;
  for (Section& s : out) {
    if (s.type == sf::kRegisters && s.payload.size() >= 6) {
      blank_path_registers(s.payload, 6);
      s.payload.erase(s.payload.begin() + 3, s.payload.begin() + 5);
    } else if ((s.type == sf::kSpRegisters || s.type == sf::kShaderMemory) && s.payload.size() >= 5) {
      s.payload.erase(s.payload.begin() + 4);
    } else if (s.type == sf::kEnd && s.payload.size() == 2) {
      s.payload.pop_back();
    }
  }
  return out;
}

uint32_t pipe_id(Pipe pipe) { return static_cast<uint32_t>(pipe); }

// A register the model answers with something other than the plain pattern.
bool special(uint32_t reg, const snapshot::FamilyTables& family) {
  if ((reg >= 0x600 && reg < 0x700) || (reg >= 0x18400 && reg < 0x18500) || (reg >= 0x840 && reg < 0x846)) return true;
  if (reg >= FakeAdrenoA8xxSnapshot::kSpWindow && reg < FakeAdrenoA8xxSnapshot::kSpWindow + FakeAdrenoA8xxSnapshot::kSpWindowDwords) return true;
  if (reg == g::kSpReadSel || reg == g::kRbSubBlockSelCntlHost || reg == g::kRbSubBlockSelCntlCd || reg == g::kCpChickenDbgPipe ||
      reg == g::kCpSliceChickenDbgPipe || reg == g::kRbbmSnapshotStatus || reg == g::kCpApertureCntlHost || reg == g::kCpApertureCntlCd)
    return true;
  for (const auto& e : family.indexed)
    if (reg == e.data || reg == e.addr) return true;
  for (const auto& e : family.mem_pool)
    if (reg == e.data || reg == e.addr) return true;
  return false;
}

struct Checked {
  uint32_t values = 0, wrong = 0, unreadable = 0;
};

// Walks register ranges in `p` from `at`; `expect(reg)` gives the value or returns false for "not checked".
template <typename F>
void check_ranges(const std::vector<uint32_t>& p, size_t at, Checked* c, F expect) {
  while (at + 2 <= p.size()) {
    const uint32_t first = p[at], count = p[at + 1];
    at += 2;
    if ((count & sf::kUnreadable) != 0) {
      c->unreadable += count & ~sf::kUnreadable;
      continue;
    }
    for (uint32_t i = 0; i < count && at < p.size(); ++i, ++at) {
      uint32_t want = 0;
      if (!expect(first + i, &want)) continue;
      ++c->values;
      if (p[at] != want) {
        if (c->wrong < 5) printf("  register 0x%x: 0x%08x, expected 0x%08x\n", first + i, p[at], want);
        ++c->wrong;
      }
    }
  }
}

// Checks every section of a capture of `family` against the model's patterns.
void check_values(const std::vector<Section>& sections, const snapshot::FamilyTables& family, uint32_t slices, Checked* c) {
  uint32_t sub = 0;   // RB_SUB_BLOCK_SEL as the capture left it
  for (const Section& s : sections) {
    const std::vector<uint32_t>& p = s.payload;
    if (s.type == sf::kRegisters) {
      const uint32_t kind = p[0], index = p[1], slice = p[2] == sf::kUnslice ? 0 : p[2];
      if (p[5] != sf::kNone) sub = p[5];
      uint32_t pipe = 0, cluster = 0, context = 0;
      if (kind == sf::kCpPipe || kind == sf::kCluster) {
        const snapshot::ClusterEntry& e = kind == sf::kCpPipe ? family.cp_pipe[index] : family.cluster[index];
        pipe = pipe_id(e.pipe);
        cluster = static_cast<uint32_t>(e.cluster);
        context = static_cast<uint32_t>(e.context);
      } else if (kind != sf::kPlain && kind != sf::kPreCrashDumper) {
        continue;   // the GMU-side lists: through the GMU region
      }
      check_ranges(p, 6, c, [&](uint32_t reg, uint32_t* want) {
        if (special(reg, family) || reg >= 0x1a000) return false;
        *want = FakeAdrenoA8xxSnapshot::pattern(reg, pipe, slice, cluster, context, sub);
        return true;
      });
    } else if (s.type == sf::kIndexed) {
      const snapshot::IndexedEntry& e = p[0] == 0 ? family.indexed[p[1]] : family.mem_pool[p[1]];
      const uint32_t slice = p[2] == sf::kUnslice ? 0 : p[2];
      for (uint32_t i = 0; i < p[3]; ++i) {
        ++c->values;
        if (p[4 + i] != FakeAdrenoA8xxSnapshot::index_pattern(e.data, pipe_id(e.pipe), slice, i)) ++c->wrong;
      }
    } else if (s.type == sf::kSpRegisters) {
      const snapshot::SpRegisterEntry& e = family.sp_registers[p[0]];
      const uint32_t select = p[5];
      const uint32_t slice = p[1] == sf::kUnslice ? 0 : p[1];
      ++c->values;
      if (select != sp_read_select(e.context, slice, e.location, e.pipe, e.state_type, p[3], p[2])) ++c->wrong;
      check_ranges(p, 6, c, [&](uint32_t reg, uint32_t* want) {
        *want = FakeAdrenoA8xxSnapshot::sp_pattern(select, reg - e.base);
        return true;
      });
    } else if (s.type == sf::kShaderMemory) {
      const snapshot::ShaderMemoryEntry& e = family.shader_memory[p[0]];
      const uint32_t select = p[5];
      ++c->values;
      if (p[6] != e.size) ++c->wrong;
      for (uint32_t i = 0; i < p[6]; ++i) {
        ++c->values;
        if (p[7 + i] != FakeAdrenoA8xxSnapshot::sp_pattern(select, i)) ++c->wrong;
      }
    } else if (s.type == sf::kDebugBus) {
      const uint32_t bus = p[0], block = p[1];
      ++c->values;
      if (p.size() != 2 + sf::kDebugBusIndices * 3) {
        ++c->wrong;
        continue;
      }
      for (uint32_t i = 0; i < sf::kDebugBusIndices; ++i) {
        const bool block3 = bus == 1 && block == snapshot::kCxBlockCx;
        const uint32_t a = FakeAdrenoA8xxSnapshot::bus_pattern(bus, block, i, block3 ? 0x31 : 0x30);
        const uint32_t b = FakeAdrenoA8xxSnapshot::bus_pattern(bus, block, i, block3 ? 0x32 : 0x2f);
        c->values += 3;
        c->wrong += (p[2 + i * 3] != a) + (p[3 + i * 3] != b) + (p[4 + i * 3] != FakeAdrenoA8xxSnapshot::bus_side(bus, block, i));
      }
    }
  }
  (void)slices;
}

uint32_t count_type(const std::vector<Section>& sections, uint32_t type) {
  uint32_t n = 0;
  for (const Section& s : sections) n += s.type == type;
  return n;
}

// One board with the snapshot object and its crash-dumper buffer.
struct Capture {
  explicit Capture(Chip chip) : board(a8xx_chip(chip)), family(snapshot_family(board.rig.chip)), model(board, family), snapshot(board.arena) {
    prepared = board.space_ok && snapshot.prepare(board.memory);
    device.chip = &board.rig.chip;
    device.chip_id = board.rig.chip.chip_id;
    device.aperture = &board.rig.aperture;
    device.map = &board.rig.map;
    device.time = &board.rig.time;
    device.oob = &board.oob;
    device.windows.cx_mem = &board.rig.cx_misc;
  }
  SnapshotReport run(const SnapshotRequest& request) {
    const SnapshotReport report = snapshot.capture(device, request);
    ok_parse = parse(snapshot.data(), &sections);
    return report;
  }

  FakeAdrenoA8xxBoard board;
  const snapshot::FamilyTables& family;
  FakeAdrenoA8xxSnapshot model;
  AdrenoA8xxSnapshot snapshot;
  SnapshotDevice device;
  std::vector<Section> sections;
  bool prepared = false, ok_parse = false;
};

// ------------------------------------------------------------------------------------------------------------------------------------ tables

void test_tables() {
  CHECK(&snapshot_family(a8xx_chip(Chip::A830)) == &snapshot::kFamily80);
  CHECK(&snapshot_family(a8xx_chip(Chip::A840)) == &snapshot::kFamily82);
  CHECK(&snapshot_family(a8xx_chip(Chip::A810)) == &snapshot::kFamily83);
  CHECK(&snapshot_family(a8xx_chip(Chip::A845)) == &snapshot::kFamily82);   // no KGSL tables: 8.2's (status file)
  // SP_READ_SEL packing (section 15).
  CHECK(sp_read_select(1, 2, snapshot::Location::Usptp, Pipe::Bv, 0x1a, 1, 3) == (1u << 26 | 2u << 21 | 3u << 18 | 2u << 16 | 0x1au << 8 | 1u << 4 | 3u));
  CHECK(sp_read_select(0x1f, 0x1f, snapshot::Location::HlsqDpStr, Pipe::Lpac, 0xff, 0xf, 0xf) == (0x7fffffffu & ~(3u << 18)));
  // The aperture value from the generated fields (minor defect: no literal shifts).
  CHECK(aperture_value(Pipe::Bv, 3, true, 5, 2) == (2u << 4 | 5u << 8 | 2u << 12 | 3u << 16 | 1u << 23));
  CHECK(aperture_value(Pipe::Lpac, 0, false) == 3u << 12);
  // The tables hold what the generator asserted, and every list is sane.
  for (const snapshot::FamilyTables* f : {&snapshot::kFamily80, &snapshot::kFamily82, &snapshot::kFamily83}) {
    CHECK(f->indexed.size() > 0 && f->mem_pool.size() == 4 && f->cluster.size() > 0 && f->sp_registers.size() > 0);
    CHECK(f->shader_memory.size() > 0 && f->debug_bus.size() > 0);
    for (const auto& e : f->cluster) {
      uint32_t registers = 0;
      for (const snapshot::Range& r : e.list->ranges) {
        CHECK(r.first <= r.last);
        registers += r.count();
      }
      CHECK(registers == e.list->registers);
      CHECK(e.sub_block >= -1 && e.sub_block < 0x100);
    }
    for (const auto& e : f->sp_registers)
      for (const snapshot::Range& r : e.list->ranges) CHECK(r.first >= e.base && r.last - e.base < FakeAdrenoA8xxSnapshot::kSpWindowDwords);
    for (const auto& e : f->shader_memory) CHECK(e.size > 0 && e.size <= AdrenoA8xxCrashDumper::kDataDwords && e.sps > 0 && e.contexts > 0);
  }
}

// ------------------------------------------------------------------------------------------------------------------------------------ dumper

void test_crash_dumper() {
  FakeAdrenoA8xxBoard board(a8xx_chip(Chip::A830));
  FakeAdrenoA8xxSnapshot model(board, snapshot::kFamily80);
  AdrenoA8xxCrashDumper cd;
  uint32_t index = 0;
  CHECK(!cd.allocated());
  CHECK(cd.add_read(0x100, 1, &index) == AdrenoA8xxCrashDumper::Status::NotAllocated);
  CHECK(cd.allocate(board.memory) == AdrenoA8xxCrashDumper::Status::Ok);
  CHECK(cd.allocated() && (cd.gpu_address() & 0xf) == 0);
  cd.begin_capture();
  CHECK(cd.usable());

  // A script: the aperture for BR slice 1 cluster 4 context 1, a read of 3 dwords, a read of 2.
  cd.begin_script();
  const uint32_t ap = aperture_value(Pipe::Br, 1, true, 4, 1);
  CHECK(cd.add_write(g::kCpApertureCntlCd, ap) == AdrenoA8xxCrashDumper::Status::Ok);
  uint32_t first = 99, second = 99;
  CHECK(cd.add_read(0x9100, 3, &first) == AdrenoA8xxCrashDumper::Status::Ok && first == 0);
  CHECK(cd.add_read(0x9200, 2, &second) == AdrenoA8xxCrashDumper::Status::Ok && second == 3);
  CHECK(cd.entries() == 3 && cd.data_dwords() == 5);
  // The entries in memory.
  const uint8_t* script = board.resolve(cd.gpu_address(), 64);
  CHECK(script != nullptr);
  if (script) {
    uint64_t q[6];
    memcpy(q, script, sizeof(q));
    CHECK(q[0] == ap && q[1] == (uint64_t{g::kCpApertureCntlCd} << 44 | 1u << 21 | 1));
    CHECK(q[2] == cd.gpu_address() + AdrenoA8xxCrashDumper::kDataOffset && q[3] == (uint64_t{0x9100} << 44 | 3));
    CHECK(q[4] == cd.gpu_address() + AdrenoA8xxCrashDumper::kDataOffset + 12 && q[5] == (uint64_t{0x9200} << 44 | 2));
  }
  const size_t writes_before = board.rig.gpu.register_writes().size();
  CHECK(cd.run(board.rig.gpu, board.rig.time) == AdrenoA8xxCrashDumper::Status::Ok);
  CHECK(cd.last_status() == 2 && cd.runs() == 1 && model.scripts == 1 && model.script_reads == 5);
  // The end entry, then the run's register writes in order: SCRIPT_BASE low, high, CNTL = 1, CNTL = 0.
  if (script) {
    uint64_t q[8];
    memcpy(q, script, sizeof(q));
    CHECK(q[6] == cd.sentinel_address() && q[7] == (uint64_t{g::kCpCrashDumpStatus} << 44 | 1));
  }
  const std::vector<drivertest::FakeAdrenoA8xxGpu::Access> writes = board.rig.gpu.register_writes();
  CHECK(writes.size() == writes_before + 4);
  if (writes.size() == writes_before + 4) {
    CHECK(writes[writes_before].reg == g::kCpCrashDumpScriptBase && writes[writes_before].value == static_cast<uint32_t>(cd.gpu_address()));
    CHECK(writes[writes_before + 1].reg == g::kCpCrashDumpScriptBase + 1 && writes[writes_before + 1].value == static_cast<uint32_t>(cd.gpu_address() >> 32));
    CHECK(writes[writes_before + 2].reg == g::kCpCrashDumpCntl && writes[writes_before + 2].value == 1);
    CHECK(writes[writes_before + 3].reg == g::kCpCrashDumpCntl && writes[writes_before + 3].value == 0);
  }
  for (uint32_t i = 0; i < 5; ++i) {
    uint32_t v = 0;
    CHECK(cd.data(i, &v));
    const uint32_t reg = i < 3 ? 0x9100 + i : 0x9200 + (i - 3);
    CHECK(v == FakeAdrenoA8xxSnapshot::pattern(reg, 1, 1, 4, 1, 0));
  }
  uint32_t v = 0;
  CHECK(!cd.data(5, &v));

  // Builder limits.
  cd.begin_script();
  CHECK(cd.add_read(0x100, 0, &index) == AdrenoA8xxCrashDumper::Status::BadCount);
  CHECK(cd.add_read(AdrenoA8xxCrashDumper::kMaxRegister + 1, 1, &index) == AdrenoA8xxCrashDumper::Status::BadRegister);
  CHECK(cd.add_read(AdrenoA8xxCrashDumper::kMaxRegister, 2, &index) == AdrenoA8xxCrashDumper::Status::BadRegister);
  CHECK(cd.add_write(AdrenoA8xxCrashDumper::kMaxRegister + 1, 0) == AdrenoA8xxCrashDumper::Status::BadRegister);
  CHECK(cd.add_read(0x100, AdrenoA8xxCrashDumper::kDataDwords + 1, &index) == AdrenoA8xxCrashDumper::Status::DataFull);
  CHECK(cd.add_read(0x100, AdrenoA8xxCrashDumper::kDataDwords, &index) == AdrenoA8xxCrashDumper::Status::Ok);
  CHECK(cd.add_read(0x100, 1, &index) == AdrenoA8xxCrashDumper::Status::DataFull);
  CHECK(!cd.fits(1, 1));
  cd.begin_script();
  uint32_t added = 0;
  while (cd.add_write(0x100, added) == AdrenoA8xxCrashDumper::Status::Ok) ++added;
  CHECK(added == AdrenoA8xxCrashDumper::kMaxEntries - 2);
  CHECK(cd.add_write(0x100, 0) == AdrenoA8xxCrashDumper::Status::ScriptFull);
  CHECK(cd.run(board.rig.gpu, board.rig.time) == AdrenoA8xxCrashDumper::Status::Ok);   // a full script still runs (room for the end kept)

  // A dumper that ends without bit 1: Incomplete, and not used again in this capture.
  model.cd_mode = FakeAdrenoA8xxSnapshot::CdMode::Incomplete;
  cd.begin_script();
  CHECK(cd.add_read(0x100, 1, &index) == AdrenoA8xxCrashDumper::Status::Ok);
  CHECK(cd.run(board.rig.gpu, board.rig.time) == AdrenoA8xxCrashDumper::Status::Incomplete);
  CHECK(!cd.usable());
  CHECK(cd.run(board.rig.gpu, board.rig.time) == AdrenoA8xxCrashDumper::Status::NotUsable);
  CHECK(!cd.data(0, &v));
  // A hang: the sentinel never changes; 500 ms of polling, then Timeout.
  cd.begin_capture();
  model.cd_mode = FakeAdrenoA8xxSnapshot::CdMode::Hang;
  cd.begin_script();
  CHECK(cd.add_read(0x100, 1, &index) == AdrenoA8xxCrashDumper::Status::Ok);
  const uint64_t t0 = board.rig.time.now_us();
  CHECK(cd.run(board.rig.gpu, board.rig.time) == AdrenoA8xxCrashDumper::Status::Timeout);
  CHECK(board.rig.time.now_us() - t0 >= AdrenoA8xxCrashDumper::kTimeoutUs);
  CHECK(board.rig.gpu.peek(g::kCpCrashDumpCntl) == 0);
  CHECK(!cd.usable());
  cd.release(board.memory);
  CHECK(!cd.allocated());
  // Allocation failure.
  board.arena.fail_after(0, true);
  CHECK(cd.allocate(board.memory) == AdrenoA8xxCrashDumper::Status::NoMemory);
  CHECK(!cd.allocated());
  board.arena.fail_after(~0u);
}

// ------------------------------------------------------------------------------------------------------------------------------------ captures

void test_whole_capture(Chip chip) {
  Capture cd(chip), ahb(chip);
  CHECK(cd.prepared && ahb.prepared);
  const uint32_t slices = all_slices(cd.board.rig.chip);
  SnapshotRequest request;
  const SnapshotReport a = cd.run(request);
  request.use_crash_dumper = false;
  const SnapshotReport b = ahb.run(request);
  CHECK(a.ok() && b.ok());
  CHECK(cd.ok_parse && ahb.ok_parse);
  CHECK(a.scripts > 0 && !a.crash_dumper_failed && b.scripts == 0 && ahb.model.scripts == 0);
  CHECK(cd.model.scripts == a.scripts);
  printf("  %s (%s): %u sections, %llu dwords, %u scripts, %u AHB groups, %u debug-bus blocks, %u unreadable\n", cd.board.rig.chip.name,
         cd.family.name, a.sections, static_cast<unsigned long long>(a.dwords), a.scripts, a.ahb_groups, a.debug_bus_blocks, a.unreadable);
  // Identical apart from the source.
  const std::vector<Section> na = normalized(cd.sections), nb = normalized(ahb.sections);
  CHECK(na.size() == nb.size());
  uint32_t differ = 0;
  for (size_t i = 0; i < na.size() && i < nb.size(); ++i) {
    if (na[i].type != nb[i].type || na[i].payload != nb[i].payload) {
      if (differ < 3) {
        printf("  section %zu (type %u) differs: kind %u index %u slice 0x%x sizes %zu %zu\n", i, na[i].type, na[i].payload[0], na[i].payload[1],
               na[i].payload[2], na[i].payload.size(), nb[i].payload.size());
        for (size_t k = 0; k < na[i].payload.size() && k < nb[i].payload.size(); ++k)
          if (na[i].payload[k] != nb[i].payload[k]) {
            uint32_t reg = 0;
            for (size_t at = 4; at + 2 <= na[i].payload.size();) {
              const uint32_t first = na[i].payload[at], count = na[i].payload[at + 1] & ~sf::kUnreadable;
              const bool unreadable = (na[i].payload[at + 1] & sf::kUnreadable) != 0;
              at += 2;
              if (!unreadable && k >= at && k < at + count) reg = first + static_cast<uint32_t>(k - at);
              if (!unreadable) at += count;
            }
            printf("    at %zu (register 0x%x): 0x%x vs 0x%x\n", k, reg, na[i].payload[k], nb[i].payload[k]);
            break;
          }
      }
      ++differ;
    }
  }
  CHECK(differ == 0);
  // Every value as the model's patterns say.
  for (const Capture* c : {&cd, &ahb}) {
    Checked checked;
    check_values(c->sections, c->family, slices, &checked);
    CHECK(checked.values > 10000 && checked.wrong == 0);
    if (checked.wrong) printf("  %u of %u values wrong\n", checked.wrong, checked.values);
    CHECK(c->model.unstable_pool_reads == 0);
    CHECK(c->model.bad_selects == 0);
  }
  // Header and end.
  const std::vector<Section>& s = ahb.sections;
  CHECK(!s.empty() && s.front().type == sf::kHeader && s.back().type == sf::kEnd);
  if (!s.empty()) {
    CHECK(s.front().payload.size() == 7 && s.front().payload[0] == sf::kVersion && s.front().payload[2] == slices);
    CHECK(s.front().payload[3] == cd.board.rig.chip.kgsl_minor && s.front().payload[4] == kSnapshotAll);
    CHECK(s.back().payload[0] == b.sections - 1);
    CHECK((cd.sections.back().payload[1] & sf::kFlagCrashDumperUsed) != 0 && (s.back().payload[1] & sf::kFlagCrashDumperUsed) == 0);
  }
  // Each part is there: indexed state, the four pools per slice, the shader memories, every debug-bus block of an enabled slice.
  CHECK(count_type(s, sf::kIndexed) >= ahb.family.indexed.size());
  uint32_t gx_blocks = 0;
  for (const snapshot::DebugBusBlock& block : ahb.family.debug_bus) {
    const bool enabled = block.id < 128 || (((block.id - 128u) / 128u) < 8 && (slices & (1u << ((block.id - 128u) / 128u))) != 0);
    gx_blocks += enabled;
    if (enabled) CHECK(ahb.model.blocks_read[0].count(block.id) == 1);
  }
  CHECK(ahb.model.blocks_read[0].count(snapshot::kGxBlockGbif) == 1);
  CHECK(ahb.model.blocks_read[1].size() == 3);
  CHECK(b.debug_bus_blocks == gx_blocks + 1 + 3);
  CHECK(b.cx_dbgc);
  CHECK(count_type(s, sf::kTraceBuffer) == 1);
  // RBBM_SNAPSHOT_STATUS: bits 0 and 1 and the slices at the start, 0 at the end.
  std::vector<uint32_t> status_writes;
  for (const auto& w : ahb.board.rig.gpu.register_writes())
    if (w.reg == g::kRbbmSnapshotStatus) status_writes.push_back(w.value);
  CHECK(status_writes.size() == 2 && status_writes[0] == (3u | slices << 4) && status_writes[1] == 0);
  // The stabilise bits are clear again.
  CHECK((ahb.board.rig.gpu.peek(g::kCpChickenDbgPipe, pipe_id(Pipe::Br)) & 4) == 0);
  CHECK((ahb.board.rig.gpu.peek(g::kCpSliceChickenDbgPipe, pipe_id(Pipe::Br), 0) & 4) == 0);
  // The host view is global at the end, and the GPU vote was given back.
  CHECK(ahb.board.rig.gpu.aperture() == aperture_value(Pipe::None, 0, false));
  CHECK(cd.snapshot.captures() == 1);
}

void test_smmu_stalled() {
  Capture c(Chip::A830);
  SnapshotRequest request;
  request.smmu_stalled = true;
  request.parts = kSnapshotPlain | kSnapshotCluster | kSnapshotSpRegisters;
  const SnapshotReport r = c.run(request);
  CHECK(r.ok() && r.scripts == 0 && c.model.scripts == 0 && r.ahb_groups > 0);
  CHECK(c.board.rig.gpu.peek(g::kCpCrashDumpCntl) == 0 && !c.board.rig.gpu.written(g::kCpCrashDumpCntl));
  CHECK(!c.sections.empty() && (c.sections.front().payload[5] & sf::kFlagSmmuStalled) != 0);
  CHECK((c.sections.back().payload[1] & sf::kFlagSmmuStalled) != 0);
}

// A dumper that hangs at its first run: the rest of the capture goes over AHB, and the result equals an AHB-only capture.
void test_dumper_hangs() {
  Capture c(Chip::A840), ahb(Chip::A840);
  c.model.cd_mode = FakeAdrenoA8xxSnapshot::CdMode::Hang;
  SnapshotRequest request;
  request.parts = kSnapshotPlain | kSnapshotCpPipe | kSnapshotCluster | kSnapshotSpRegisters | kSnapshotShaderMemory;
  const SnapshotReport r = c.run(request);
  CHECK(r.ok() && r.crash_dumper_failed && r.crash_dumper_status == AdrenoA8xxCrashDumper::Status::Timeout && r.scripts == 0);
  CHECK((c.sections.back().payload[1] & sf::kFlagCrashDumperFailed) != 0);
  // One run only: CNTL = 1 written once.
  uint32_t starts = 0;
  for (const auto& w : c.board.rig.gpu.register_writes()) starts += w.reg == g::kCpCrashDumpCntl && w.value == 1;
  CHECK(starts == 1);
  request.use_crash_dumper = false;
  const SnapshotReport rb = ahb.run(request);
  CHECK(rb.ok());
  const std::vector<Section> na = normalized(c.sections), nb = normalized(ahb.sections);
  CHECK(na.size() == nb.size());
  bool same = na.size() == nb.size();
  for (size_t i = 0; same && i < na.size(); ++i) same = na[i].type == nb[i].type && na[i].payload == nb[i].payload;
  CHECK(same);
  // The next capture tries the dumper again.
  c.model.cd_mode = FakeAdrenoA8xxSnapshot::CdMode::Run;
  request.use_crash_dumper = true;
  const SnapshotReport again = c.run(request);
  CHECK(again.ok() && again.scripts > 0 && !again.crash_dumper_failed);
  // Incomplete status: same fallback.
  c.model.cd_mode = FakeAdrenoA8xxSnapshot::CdMode::Incomplete;
  const SnapshotReport inc = c.run(request);
  CHECK(inc.ok() && inc.crash_dumper_failed && inc.crash_dumper_status == AdrenoA8xxCrashDumper::Status::Incomplete && inc.scripts == 0);
}

void test_cx_dbgc_window() {
  Capture c(Chip::A830);
  c.model.cx_in_gpu_block = false;
  c.device.windows.cx_dbgc = &c.model.cx_dbgc_space();
  c.device.windows.cx_dbgc_offset = uint64_t{kCxDbgcFirstRegister} * 4;
  SnapshotRequest request;
  request.parts = kSnapshotDebugBus;
  const SnapshotReport r = c.run(request);
  CHECK(r.ok() && r.cx_dbgc && c.model.blocks_read[1].size() == 3 && c.model.bad_selects == 0);
  Checked checked;
  check_values(c.sections, c.family, 1, &checked);
  CHECK(checked.wrong == 0 && checked.values > 3 * 256 * 3);
  // A GPU block too short to reach CX_DBGC and no cx_dbgc window: the CX blocks are left out and the end flags say so.
  Capture d(Chip::A830);
  drivertest::FakeAdrenoA8xxGpu small(0x18000 * 4);
  AdrenoA8xxAperture aperture(small);
  (void)aperture.set_slice_mask(all_slices(d.board.rig.chip));
  d.device.aperture = &aperture;
  const SnapshotReport rd = d.run(request);
  CHECK(rd.ok() && !rd.cx_dbgc && (d.sections.back().payload[1] & sf::kFlagNoCxDbgc) != 0);
}

void test_trace_buffer() {
  Capture c(Chip::A830);
  SnapshotRequest request;
  request.parts = kSnapshotTraceBuffer;
  // Empty.
  c.model.trace_status = 0;
  CHECK(c.run(request).ok());
  CHECK(c.sections.size() == 3 && c.sections[1].type == sf::kTraceBuffer && c.sections[1].payload.size() == 2 && c.sections[1].payload[1] == 0);
  // No wrap, write pointer 5: entries 0-4.
  c.model.trace_status = 5;
  CHECK(c.run(request).ok());
  if (c.sections.size() == 3) {
    const std::vector<uint32_t>& p = c.sections[1].payload;
    CHECK(p[0] == 5 && p[1] == 5 && p.size() == 7);
    for (uint32_t i = 0; i < 5 && i + 2 < p.size(); ++i) CHECK(p[2 + i] == FakeAdrenoA8xxSnapshot::trace_pattern(i));
  }
  // Wrapped twice, write pointer 10: 512 entries from 11.
  c.model.trace_status = 2u << 12 | 10;
  CHECK(c.run(request).ok());
  if (c.sections.size() == 3) {
    const std::vector<uint32_t>& p = c.sections[1].payload;
    CHECK(p[1] == 512 && p.size() == 514);
    for (uint32_t i = 0; i < 512 && i + 2 < p.size(); ++i) CHECK(p[2 + i] == FakeAdrenoA8xxSnapshot::trace_pattern((11 + i) % 512));
  }
}

void test_record() {
  Capture c(Chip::A830);
  std::vector<uint8_t> record(200 * 1024);
  for (size_t i = 0; i < record.size(); ++i) record[i] = static_cast<uint8_t>(i * 7);
  SnapshotRequest request;
  request.parts = kSnapshotRecord;
  request.record = ConstByteView(record.data(), record.size());
  request.record_address = 0x1'0000'4000ull;
  request.aqe_bytes = 24 * 1024;
  request.ring = 2;
  CHECK(c.run(request).ok());
  CHECK(c.sections.size() == 4);
  if (c.sections.size() == 4) {
    const std::vector<uint32_t>& cp = c.sections[1].payload;
    CHECK(cp[0] == 0 && cp[1] == 2 && cp[2] == 0x4000 && cp[3] == 1 && cp[4] == 128 * 1024 && cp.size() == 5 + 32 * 1024);
    uint32_t w;
    memcpy(&w, record.data() + 400, 4);
    CHECK(cp[5 + 100] == w);
    const std::vector<uint32_t>& aqe = c.sections[2].payload;
    const uint64_t aqe_at = record.size() - 24 * 1024;
    CHECK(aqe[0] == 1 && aqe[4] == 16 * 1024 && aqe.size() == 5 + 4 * 1024);
    CHECK((uint64_t{aqe[3]} << 32 | aqe[2]) == request.record_address + aqe_at);
    memcpy(&w, record.data() + aqe_at, 4);
    CHECK(aqe[5] == w);
  }
  // An AQE part larger than the record is refused (nothing copied).
  request.aqe_bytes = record.size() + 1;
  CHECK(c.run(request).ok() && c.sections.size() == 2);
}

void test_truncated() {
  Capture c(Chip::A830);
  SnapshotRequest request;
  request.parts = kSnapshotIndexed | kSnapshotDebugBus;
  request.max_dwords = 5000;
  const SnapshotReport r = c.run(request);
  CHECK(r.status == SnapshotStatus::Truncated);
  CHECK(c.ok_parse && c.snapshot.data().size() <= 5000 && r.dwords == c.snapshot.data().size());
  CHECK(!c.sections.empty() && c.sections.back().type != sf::kEnd);
  // Whole sections only.
  for (const Section& s : c.sections)
    if (s.type == sf::kDebugBus) CHECK(s.payload.size() == 2 + 3 * sf::kDebugBusIndices);
  // The RBBM snapshot status is cleared all the same, and the vote given back.
  CHECK(c.board.rig.gpu.peek(g::kRbbmSnapshotStatus) == 0);
}

void test_out_of_memory() {
  // Every allocation the output makes fails in turn: the capture says Truncated, keeps whole sections, and never crashes.
  uint32_t ok_at = 0;
  for (uint32_t n = 0; n < 64; ++n) {
    Capture c(Chip::A830);
    SnapshotRequest request;
    request.parts = kSnapshotIndexed | kSnapshotTraceBuffer;
    c.model.trace_status = 3;
    c.board.arena.fail_after(n);
    const SnapshotReport r = c.run(request);
    c.board.arena.fail_after(~0u);
    CHECK(c.ok_parse);
    if (r.ok()) {
      ok_at = n;
      CHECK(c.sections.back().type == sf::kEnd);
      break;
    }
    CHECK(r.status == SnapshotStatus::Truncated);
  }
  CHECK(ok_at > 0);
  // The dumper's buffer cannot be had: prepare() fails, and a capture without it reads over AHB.
  Capture d(Chip::A830);
  AdrenoA8xxSnapshot none(d.board.arena);
  d.board.arena.fail_after(0, true);
  CHECK(!none.prepare(d.board.memory) && !none.prepared());
  d.board.arena.fail_after(~0u);
  SnapshotRequest request;
  request.parts = kSnapshotPlain;
  const SnapshotReport r = none.capture(d.device, request);
  CHECK(r.ok() && r.scripts == 0 && r.ahb_groups > 0);
}

void test_refusals() {
  Capture c(Chip::A830);
  SnapshotDevice empty;
  CHECK(c.snapshot.capture(empty, SnapshotRequest()).status == SnapshotStatus::BadInput);
  // GX off: nothing of the GPU block is touched.
  c.board.rig.gmu_poke(g::kGmuPwrClkStatus, 1);
  const size_t before = c.board.rig.gpu.accesses().size();
  CHECK(c.snapshot.capture(c.device, SnapshotRequest()).status == SnapshotStatus::GxOff);
  CHECK(c.board.rig.gpu.accesses().size() == before);
  // The vote was taken and given back.
  const std::vector<uint64_t> votes = c.board.rig.gmu_writes(hardware::adreno_gmu::reg::gmu::kGmuHost2gmuIntrSet);
  CHECK(!votes.empty() && (votes.back() & FakeAdrenoA8xxBoard::kOobGpuSet) == 0);
  c.board.rig.gmu_poke(g::kGmuPwrClkStatus, 0);
  // The GMU does not grant the vote.
  c.board.oob_answers = false;
  c.board.rig.gmu_poke(hardware::adreno_gmu::reg::gmu::kGmuGmu2hostIntrInfo, 0);   // the last vote's acknowledgement is gone
  CHECK(c.snapshot.capture(c.device, SnapshotRequest()).status == SnapshotStatus::NoVote);
  CHECK(c.board.rig.gpu.accesses().size() == before);
  CHECK(c.snapshot.captures() == 0);
  CHECK(snapshot_status_name(SnapshotStatus::NoVote)[0] != '?');
}

}  // namespace

int main() {
  test_tables();
  test_crash_dumper();
  test_whole_capture(Chip::A830);
  test_whole_capture(Chip::A840);
  test_whole_capture(Chip::A810);
  test_whole_capture(Chip::A845);
  test_smmu_stalled();
  test_dumper_hangs();
  test_cx_dbgc_window();
  test_trace_buffer();
  test_record();
  test_truncated();
  test_out_of_memory();
  test_refusals();
  if (g_failed) {
    printf("AdrenoA8xxSnapshotTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA8xxSnapshotTest: all passed\n");
  return 0;
}
