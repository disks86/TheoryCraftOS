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

// MSM PERFCNTR_CONFIG on the Adreno A6xx (AdrenoA6xxPerfcntrs; docs/Hardware/Qualcomm/AdrenoCommandStream.md 17.6):
// - the kernel's groups (no RBBM; CP and SP without counter 0) and the name lookup of 16-byte names;
// - every check of the ioctl in its order (flags, stride, group count, pointers, perfmon, period, buffer size, Busy, Fault on unreadable
//   groups and countables, pad, unknown and duplicate names, too many countables, the countables pointer rule, the one-sample buffer
//   minimum, no descriptor), short group strides, wider strides;
// - E2BIG after every group was seen, and UPDATE writing the available count back; reservations against the stream and the stream against
//   reservations; a new configuration replacing a file's reservation; release_file;
// - the select programming (type-4 writes from the group's last counters, CP_MEM_WRITE of the select fence) and samples (layout, order of the
//   ioctl, the counter registers read low/high, the fence gate, sequence numbers, a full FIFO's discontinuity, power loss), reads (contiguous
//   runs, splits, wrap-around, EAGAIN, a zero-length read, a wrong stream id), polled sampling and a blocking read, release;
// - the file's ioctl 0x0E (ENXIO without counters, a short argument, the descriptor as the value, the reservation released on close);
// - the device (AdrenoA6xxGpu on an A610 against the CP model): the selects written to the ring after start and after resume, samples once
//   the CP wrote the fence, the counters read from the GPU registers, the page-table switch keeping the counters while the stream is open;
// - truncated and bit-flipped argument structures (ASan/UBSan clean, never accepted with a bad field).
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <memory>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAdrenoA6xxFile.hpp"
#include "FakeAdrenoA6xxGpu.hpp"
#include "FakeAdrenoGmuFirmware.hpp"
#include "FakeAdrenoGmuSecureWorld.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxPerfStream.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxRegisters.hpp"
#include "RegisterModel.hpp"

using namespace fake_a6xx_file;
using drivertest::DmaArena;
using drivertest::RegisterModel;
namespace op = hardware::adreno_cs::op;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr Err kNoDevice = perfcntr::kNoDevice;
constexpr Err kAgain = perfcntr::kAgain;
// Kernel group indices (the table's order without RBBM).
constexpr uint32_t kCp = 0, kPc = 1, kTp = 8, kSp = 9, kVsc = 11, kCmp = 14;

// The device side of the counter state, as a model: the GPU registers, a clock, power.
class Device final : public IAdrenoA6xxPerfDevice {
 public:
  RegisterModel gpu{"gpu", 0x90000};
  drivertest::FakeDriverTime time;
  AdrenoA6xxPerfcntrs* counters = nullptr;
  bool powered = true;
  uint32_t fence = 0;          // memptrs.perfcntr_fence as the CP wrote it
  uint64_t timestamp = 1000;
  uint32_t reprograms = 0, samples = 0;
  void perf_reprogram() override { ++reprograms; }
  void perf_sample() override {
    ++samples;
    if (powered && counters) counters->sample_locked(gpu, timestamp++, fence);
  }
  driver::ITimeSource& perf_time() override { return time; }
};

struct GroupSpec {
  std::string name;
  uint32_t nr = 0;
  std::vector<uint32_t> countables;   // written after the groups; the pointer is left 0 when empty and `pointer` is false
  bool pointer = true;
  uint32_t pad = 0;
};

// One configuration in user memory: the group array at 0x1000 (stride `stride`), the countables from 0x8000.
struct Config {
  uint32_t flags = 0;
  uint64_t period = 0;
  uint32_t shift = 0;
  uint32_t stride = 32;
  std::vector<GroupSpec> groups;
  bool null_groups = false;
  int32_t nr_override = -1;

  static constexpr uint64_t kGroups = 0x1000, kCountables = 0x8000;
  uint64_t group_address(User& user, uint32_t i) const { return user.address(kGroups) + uint64_t{i} * stride; }

  std::vector<uint8_t> build(User& user) const {
    uint64_t next = kCountables;
    for (uint32_t i = 0; i < groups.size(); ++i) {
      const GroupSpec& g = groups[i];
      uint8_t raw[32] = {};
      memcpy(raw, g.name.data(), g.name.size() < 16 ? g.name.size() : 16);
      memcpy(raw + 16, &g.nr, 4);
      memcpy(raw + 20, &g.pad, 4);
      uint64_t pointer = 0;
      if (g.pointer && (!g.countables.empty() || g.nr != 0)) {
        pointer = user.address(next);
        for (uint32_t k = 0; k < g.countables.size(); ++k) user.put32(pointer + 4 * k, g.countables[k]);
        next += 0x100;
      }
      memcpy(raw + 24, &pointer, 8);
      memcpy(user.at(group_address(user, i)), raw, stride < 32 ? stride : 32);
    }
    std::vector<uint8_t> args(32, 0);
    const uint32_t nr = nr_override >= 0 ? static_cast<uint32_t>(nr_override) : static_cast<uint32_t>(groups.size());
    const uint64_t pointer = null_groups ? 0 : user.address(kGroups);
    memcpy(&args[0], &flags, 4);
    memcpy(&args[4], &nr, 4);
    memcpy(&args[8], &pointer, 8);
    memcpy(&args[16], &period, 8);
    memcpy(&args[24], &shift, 4);
    memcpy(&args[28], &stride, 4);
    return args;
  }
};

Config stream_config(std::vector<GroupSpec> groups, uint32_t shift = 12, uint64_t period = 1'000'000) {
  Config c;
  c.flags = perfcntr::kFlagStream;
  c.period = period;
  c.shift = shift;
  c.groups = std::move(groups);
  return c;
}

struct World {
  DmaArena arena;
  Device device;
  User user;
  Sync sync;
  std::unique_ptr<AdrenoA6xxPerfcntrs> counters;
  World() {
    counters = std::make_unique<AdrenoA6xxPerfcntrs>(arena, device);
    device.counters = counters.get();
  }
  Err configure(const Config& c, uint32_t context = 1, bool perfmon = true, int32_t* value = nullptr, bool with_sync = true) {
    const std::vector<uint8_t> args = c.build(user);
    int32_t v = -7;
    const Err e = counters->configure(context, ConstByteView(args.data(), args.size()), perfmon, user, with_sync ? &sync : nullptr, &v);
    if (value) *value = v;
    return e;
  }
};

uint64_t le64(const uint8_t* p) {
  uint64_t v;
  memcpy(&v, p, 8);
  return v;
}
uint32_t le32(const uint8_t* p) {
  uint32_t v;
  memcpy(&v, p, 4);
  return v;
}

// Counter n of a table group, as the register model holds it (low and high dwords).
void set_counter(RegisterModel& gpu, perf::GroupId id, uint32_t n, uint64_t value) {
  const uint32_t reg = perf::kGroups[static_cast<uint32_t>(id)].counter_reg + 2 * n;
  gpu.poke(uint64_t{reg} * 4, value & 0xffffffffu);
  gpu.poke(uint64_t{reg + 1} * 4, value >> 32);
}

// --------------------------------------------------------------------------------------------------------------------------------- groups

void test_kernel_groups() {
  uint32_t total = 0;
  bool rbbm = false;
  for (uint32_t i = 0; i < perfcntr::kKernelGroups; ++i) {
    const PerfKernelGroup* g = perf_kernel_group(i);
    CHECK(g != nullptr);
    rbbm |= g->id == perf::GroupId::Rbbm;
    total += g->count;
    const perf::Group& t = perf::kGroups[static_cast<uint32_t>(g->id)];
    CHECK(uint32_t{g->first} + g->count == t.counters);
  }
  CHECK(!rbbm && perf_kernel_group(perfcntr::kKernelGroups) == nullptr);
  CHECK(total == PerfCounterAllocator::kTotalCounters - 4 - 2);   // RBBM's 4, CP 0 and SP 0
  CHECK(perf_kernel_group(kCp)->id == perf::GroupId::Cp && perf_kernel_group(kCp)->first == 1 && perf_kernel_group(kCp)->count == 13);
  CHECK(perf_kernel_group(kSp)->id == perf::GroupId::Sp && perf_kernel_group(kSp)->first == 1 && perf_kernel_group(kSp)->count == 23);
  CHECK(perf_kernel_group(kTp)->id == perf::GroupId::Tp && perf_kernel_group(kTp)->first == 0 && perf_kernel_group(kTp)->count == 12);
  CHECK(perf_kernel_group(kCmp)->id == perf::GroupId::Cmp && perf_kernel_group(kVsc)->count == 2);
  const auto lookup = [](const char* bytes, uint64_t n) { return perf_kernel_group_by_name(ArrayView<const char>(bytes, n)); };
  char name[16] = {'C', 'P'};
  CHECK(lookup(name, 16) && *lookup(name, 16) == kCp);
  memcpy(name, "PC\0garbage_here", 16);   // (bytes after the NUL do not count)
  CHECK(lookup(name, 16) && *lookup(name, 16) == kPc);
  CHECK(!lookup("RBBM", 5) && !lookup("cp", 3) && !lookup("CPX", 4) && !lookup("", 1) && !lookup("C", 2));
  memcpy(name, "CPCPCPCPCPCPCPCP", 16);    // (16 bytes without a NUL)
  CHECK(!lookup(name, 16));
}

// --------------------------------------------------------------------------------------------------------------------------------- checks

void test_checks() {
  World w;
  const GroupSpec cp2{"CP", 2, {1, 2}};
  // Header checks.
  {
    Config c = stream_config({cp2});
    c.flags |= 4;
    CHECK(w.configure(c) == Err::Inval);
  }
  {
    Config c = stream_config({cp2});
    c.stride = 0;
    CHECK(w.configure(c) == Err::Inval);
  }
  {
    Config c = stream_config({cp2});
    c.nr_override = perfcntr::kKernelGroups + 1;
    CHECK(w.configure(c) == Err::Inval);
  }
  {
    Config c = stream_config({cp2});
    c.null_groups = true;
    CHECK(w.configure(c) == Err::Inval);
  }
  CHECK(w.configure(stream_config({cp2}), 1, false) == Err::Perm);
  CHECK(w.configure(stream_config({})) == Err::Inval);                  // a stream of no group
  CHECK(w.configure(stream_config({cp2}, 12, 0)) == Err::Inval);        // no period
  CHECK(w.configure(stream_config({cp2}, 28)) == Err::Inval);           // 256 MiB
  {
    Config c;
    c.period = 5;
    CHECK(w.configure(c) == Err::Inval);
    c.period = 0;
    c.shift = 4;
    CHECK(w.configure(c) == Err::Inval);
    c.shift = 0;
    CHECK(w.configure(c) == Err::Ok);   // no group, no stream: a reservation of nothing
  }
  // Group checks.
  {
    Config c = stream_config({cp2});
    c.groups[0].pad = 1;
    CHECK(w.configure(c) == Err::Inval);
  }
  CHECK(w.configure(stream_config({{"RBBM", 1, {0}}})) == Err::Inval);
  CHECK(w.configure(stream_config({{"XYZ", 1, {0}}})) == Err::Inval);
  CHECK(w.configure(stream_config({cp2, {"TP", 1, {3}}, {"CP", 1, {4}}})) == Err::Inval);     // CP twice
  CHECK(w.configure(stream_config({{"CP", 0, {}, false}, {"CP", 0, {}, false}})) == Err::Inval);   // twice, even with no countables
  CHECK(w.configure(stream_config({{"CP", 14, std::vector<uint32_t>(14, 1)}})) == Err::Inval);   // CP has 13 for the kernel
  CHECK(w.configure(stream_config({{"VSC", 3, {0, 1, 2}}})) == Err::Inval);
  CHECK(w.configure(stream_config({{"CP", 2, {}, false}})) == Err::Inval);    // STREAM: countables without a pointer
  {
    Config c;
    c.groups = {{"CP", 2, {1, 2}}};   // without STREAM a countables pointer is refused
    CHECK(w.configure(c) == Err::Inval);
  }
  // Unreadable groups and countables: Fault.
  {
    Config c = stream_config({cp2});
    const std::vector<uint8_t> args = c.build(w.user);
    std::vector<uint8_t> bad = args;
    const uint64_t far = 0x10;   // below the user window
    memcpy(&bad[8], &far, 8);
    int32_t v = 0;
    CHECK(w.counters->configure(1, ConstByteView(bad.data(), bad.size()), true, w.user, &w.sync, &v) == Err::Fault);
    // The countables pointer outside the process.
    const uint64_t outside = 0x20;
    memcpy(w.user.at(c.group_address(w.user, 0) + 24), &outside, 8);
    CHECK(w.counters->configure(1, ConstByteView(args.data(), args.size()), true, w.user, &w.sync, &v) == Err::Fault);
    // A group array that wraps the address space.
    const uint64_t top = ~uint64_t{0} - 8;
    memcpy(&bad[8], &top, 8);
    const uint32_t two = 2;
    memcpy(&bad[4], &two, 4);
    CHECK(w.counters->configure(1, ConstByteView(bad.data(), bad.size()), true, w.user, &w.sync, &v) == Err::Fault);
  }
  // A short argument structure.
  {
    const std::vector<uint8_t> args = stream_config({cp2}).build(w.user);
    int32_t v = 0;
    CHECK(w.counters->configure(1, ConstByteView(args.data(), 31), true, w.user, &w.sync, &v) == Err::Inval);
  }
  // The buffer must hold one sample with a byte to spare: 16 + 8 * 2 = 32 needs 64 bytes.
  CHECK(w.configure(stream_config({cp2}, 5)) == Err::Inval);
  CHECK(w.counters->stream_id() == 0 && w.sync.streams.empty());
  // No descriptor: EMFILE; the descriptor layer's own error passes up. Nothing stays.
  CHECK(w.configure(stream_config({cp2}, 6), 1, true, nullptr, false) == msm_errno::kMFile);
  w.sync.stream_error = Err::NoMem;
  CHECK(w.configure(stream_config({cp2}, 6)) == Err::NoMem);
  w.sync.stream_error = Err::Ok;
  CHECK(w.counters->stream_id() == 0 && w.counters->stream_counters(kCp) == 0);
  // The smallest buffer that fits.
  int32_t fd = -1;
  CHECK(w.configure(stream_config({cp2}, 6), 1, true, &fd) == Err::Ok && fd == 40);
  CHECK(w.sync.streams.size() == 1 && w.sync.streams[0].first == w.counters.get() && w.sync.streams[0].second == w.counters->stream_id());
  CHECK(w.counters->stream_counters(kCp) == 2 && w.counters->keep_counters() && w.device.reprograms == 1);
  // One stream at a time.
  CHECK(w.configure(stream_config({{"TP", 1, {1}}})) == Err::Busy);
  w.counters->stream_release(w.counters->stream_id());
  CHECK(w.counters->stream_id() == 0 && !w.counters->keep_counters() && w.counters->stream_counters(kCp) == 0);
  w.counters->stream_release(12345);   // (a stream that is not open: nothing)
}

void test_strides() {
  World w;
  // A stride below the structure: the missing bytes read as zero (here the countables pointer, so the stream refuses the group).
  {
    Config c = stream_config({{"CP", 1, {5}}});
    c.stride = 24;
    CHECK(w.configure(c) == Err::Inval);
    Config local;
    local.stride = 24;
    local.groups = {{"TP", 3, {}, false}, {"SP", 4, {}, false}};
    CHECK(w.configure(local) == Err::Ok && w.counters->reserved_counters(kTp) == 3 && w.counters->reserved_counters(kSp) == 4);
  }
  // A wider stride (a newer user space): only the first 32 bytes are read.
  {
    Config c = stream_config({{"PC", 1, {7}}, {"TP", 2, {8, 9}}});
    c.stride = 48;
    CHECK(w.configure(c) == Err::Ok && w.counters->stream_counters(kPc) == 1 && w.counters->stream_counters(kTp) == 2);
    w.counters->stream_release(w.counters->stream_id());
  }
}

// --------------------------------------------------------------------------------------------------------------------------- reservations

void test_reservations_and_update() {
  World w;
  // File 1 reserves 10 CP counters and 12 TP; file 2 reserves 5 CP.
  Config local;
  local.groups = {{"CP", 10, {}, false}, {"TP", 12, {}, false}};
  CHECK(w.configure(local, 1) == Err::Ok);
  Config local2;
  local2.groups = {{"CP", 5, {}, false}};
  CHECK(w.configure(local2, 2) == Err::Ok);
  CHECK(w.counters->reserved_counters(kCp) == 10 && w.counters->reserved_counters(kTp) == 12);
  // The stream sees the largest reservation: CP has 3 left, TP none. E2BIG after every group, UPDATE writes both back, PC untouched.
  Config c = stream_config({{"CP", 4, {1, 2, 3, 4}}, {"PC", 2, {1, 2}}, {"TP", 1, {1}}});
  c.flags |= perfcntr::kFlagUpdate;
  CHECK(w.configure(c) == Err::TooBig);
  CHECK(w.user.get32(c.group_address(w.user, 0) + 16) == 3);
  CHECK(w.user.get32(c.group_address(w.user, 1) + 16) == 2);
  CHECK(w.user.get32(c.group_address(w.user, 2) + 16) == 0);
  CHECK(w.counters->stream_id() == 0);
  // Without UPDATE nothing is written back.
  Config plain = stream_config({{"CP", 4, {1, 2, 3, 4}}});
  CHECK(w.configure(plain) == Err::TooBig && w.user.get32(plain.group_address(w.user, 0) + 16) == 4);
  // A stride too short to hold nr_countables: the group reads as asking for none, which fits (a stream of no counters).
  {
    Config shortc = stream_config({{"CP", 4, {1, 2, 3, 4}}});
    shortc.flags |= perfcntr::kFlagUpdate;
    shortc.stride = 8;
    CHECK(w.configure(shortc) == Err::Ok && w.counters->stream_counters(kCp) == 0 && w.counters->stream_id() != 0);
    w.counters->stream_release(w.counters->stream_id());
  }
  // A new configuration replaces file 1's reservation (TP no longer reserved by it).
  local.groups = {{"CP", 1, {}, false}};
  CHECK(w.configure(local, 1) == Err::Ok);
  CHECK(w.counters->reserved_counters(kCp) == 5 && w.counters->reserved_counters(kTp) == 0);
  // Now the stream gets 8 CP counters and 12 TP.
  Config s = stream_config({{"CP", 8, {1, 2, 3, 4, 5, 6, 7, 8}}, {"TP", 12, std::vector<uint32_t>(12, 3)}});
  CHECK(w.configure(s) == Err::Ok && w.counters->stream_counters(kCp) == 8 && w.counters->stream_counters(kTp) == 12);
  // A reservation against the stream: CP has 5 left, TP none.
  Config local3;
  local3.flags = perfcntr::kFlagUpdate;
  local3.groups = {{"CP", 6, {}, false}, {"TP", 1, {}, false}};
  CHECK(w.configure(local3, 3) == Err::TooBig);
  CHECK(w.user.get32(local3.group_address(w.user, 0) + 16) == 5 && w.user.get32(local3.group_address(w.user, 1) + 16) == 0);
  local3.groups = {{"CP", 5, {}, false}};
  CHECK(w.configure(local3, 3) == Err::Ok);
  // A failed configuration leaves the earlier reservation as it was.
  CHECK(w.counters->reserved_counters(kCp) == 5);
  w.counters->release_file(2);
  w.counters->release_file(3);
  w.counters->release_file(99);
  CHECK(w.counters->reserved_counters(kCp) == 1);
  w.counters->stream_release(w.counters->stream_id());
  w.counters->release_file(1);
  CHECK(w.counters->reserved_counters(kCp) == 0);
}

// ---------------------------------------------------------------------------------------------------------------- programming and samples

void test_programming_and_samples() {
  World w;
  // TP first, then CP: samples follow this order.
  Config s = stream_config({{"TP", 2, {0x11, 0x12}}, {"VSC", 0, {}, false}, {"CP", 3, {0x21, 0x22, 0x23}}}, 10);
  int32_t fd = 0;
  CHECK(w.configure(s, 1, true, &fd) == Err::Ok);
  const uint64_t id = w.counters->stream_id();
  // The programming: TP selects 10-11 (its last two), CP selects 11-13, then the fence.
  List<uint32_t> out(w.arena);
  CHECK(w.counters->emit_selects_locked(out, 0x1'2345'6780ull));
  std::vector<uint32_t> dw(out.view().begin(), out.view().end());
  uint32_t at = 0;
  std::vector<std::pair<uint32_t, std::vector<uint32_t>>> writes;
  uint32_t fence = 0;
  uint64_t fence_address = 0;
  while (at < dw.size()) {
    const adreno_cs::PacketHeader h = adreno_cs::decode_header(adreno_cs::Generation::A6xx, dw[at]);
    CHECK(h.ok());
    if (!h.ok()) break;
    std::vector<uint32_t> payload(dw.begin() + at + 1, dw.begin() + at + h.total_dwords());
    if (!h.is_opcode()) writes.push_back({h.reg, payload});
    if (h.is_opcode() && h.opcode == op::kCpMemWrite && payload.size() == 3) {
      fence_address = uint64_t{payload[1]} << 32 | payload[0];
      fence = payload[2];
    }
    at += h.total_dwords();
  }
  const uint32_t tp_sel = perf::kGroups[static_cast<uint32_t>(perf::GroupId::Tp)].select_reg;
  const uint32_t cp_sel = perf::kGroups[static_cast<uint32_t>(perf::GroupId::Cp)].select_reg;
  CHECK(writes.size() == 2);
  if (writes.size() == 2) {
    CHECK(writes[0].first == tp_sel + 10 && writes[0].second == std::vector<uint32_t>({0x11, 0x12}));
    CHECK(writes[1].first == cp_sel + 11 && writes[1].second == std::vector<uint32_t>({0x21, 0x22, 0x23}));
  }
  CHECK(fence_address == 0x1'2345'6780ull && fence != 0);
  // Counter values: TP 10, 11 and CP 11, 12, 13 (a value above 32 bits too).
  set_counter(w.device.gpu, perf::GroupId::Tp, 10, 100);
  set_counter(w.device.gpu, perf::GroupId::Tp, 11, 0x1'0000'0002ull);
  set_counter(w.device.gpu, perf::GroupId::Cp, 11, 300);
  set_counter(w.device.gpu, perf::GroupId::Cp, 12, 301);
  set_counter(w.device.gpu, perf::GroupId::Cp, 13, 302);
  // Before the CP ran the programming: no sample.
  w.device.fence = fence - 1;
  w.device.perf_sample();
  CHECK(!w.counters->stream_readable(id));
  w.device.fence = fence;
  w.device.timestamp = 0xabcdef;
  w.device.perf_sample();
  w.device.perf_sample();
  CHECK(w.counters->stream_readable(id) && w.counters->sequence() == 2);
  // Two samples of 16 + 5 * 8 = 56 bytes.
  uint8_t buf[256] = {};
  uint64_t got = 0;
  CHECK(w.counters->stream_read(id, ByteView(buf, sizeof(buf)), true, &got) == Err::Ok && got == 112);
  CHECK(le64(buf) == 0xabcdef && le32(buf + 8) == 0 && le32(buf + 12) == 0);
  CHECK(le64(buf + 16) == 100 && le64(buf + 24) == 0x1'0000'0002ull && le64(buf + 32) == 300 && le64(buf + 40) == 301 && le64(buf + 48) == 302);
  CHECK(le64(buf + 56) == 0xabcdf0 && le32(buf + 64) == 1);
  CHECK(w.counters->stream_read(id, ByteView(buf, sizeof(buf)), true, &got) == kAgain && got == 0);
  CHECK(!w.counters->stream_readable(id));
  CHECK(w.counters->stream_read(id + 1, ByteView(buf, sizeof(buf)), true, &got) == Err::Inval);
  // Power lost: samples stop until the programming runs again; the next sequence starts at 0.
  w.counters->power_lost_locked();
  w.device.perf_sample();
  CHECK(!w.counters->stream_readable(id) && w.counters->sequence() == 0);
  out.clear();
  CHECK(w.counters->emit_selects_locked(out, 0x1000));
  const uint32_t fence2 = out.view()[out.count() - 1];
  CHECK(fence2 != fence);
  w.device.fence = fence2;
  w.device.perf_sample();
  CHECK(w.counters->stream_read(id, ByteView(buf, sizeof(buf)), true, &got) == Err::Ok && got == 56 && le32(buf + 8) == 0);
  // A short read splits a sample; the rest follows.
  w.device.perf_sample();
  CHECK(w.counters->stream_read(id, ByteView(buf, 10), true, &got) == Err::Ok && got == 10);
  CHECK(w.counters->stream_read(id, ByteView(buf + 10, 100), true, &got) == Err::Ok && got == 46 && le32(buf + 8) == 1);
  // A zero-length read with data waiting: EAGAIN (as Linux).
  w.device.perf_sample();
  CHECK(w.counters->stream_read(id, ByteView(buf, 0), false, &got) == kAgain && got == 0);
  // Released: reads are refused, no more samples, programming emits nothing.
  w.counters->stream_release(id);
  CHECK(w.counters->stream_read(id, ByteView(buf, 8), true, &got) == Err::Inval && !w.counters->stream_readable(id));
  out.clear();
  CHECK(!w.counters->emit_selects_locked(out, 0x1000) && out.count() == 0);
  w.device.perf_sample();   // (nothing to sample)
}

void test_fifo_full_and_wrap() {
  World w;
  // One CP countable: 24-byte samples in a 64-byte FIFO (room for 63 bytes: two samples).
  Config s = stream_config({{"CP", 1, {2}}}, 6);
  CHECK(w.configure(s) == Err::Ok);
  const uint64_t id = w.counters->stream_id();
  List<uint32_t> out(w.arena);
  CHECK(w.counters->emit_selects_locked(out, 0x1000));
  w.device.fence = out.view()[out.count() - 1];
  set_counter(w.device.gpu, perf::GroupId::Cp, 13, 77);
  w.device.perf_sample();
  w.device.perf_sample();
  w.device.perf_sample();   // full: lost, and the sequence restarts
  CHECK(w.counters->sequence() == 0);
  uint8_t buf[128];
  uint64_t got = 0;
  CHECK(w.counters->stream_read(id, ByteView(buf, 24), true, &got) == Err::Ok && got == 24 && le32(buf + 8) == 0 && le64(buf + 16) == 77);
  w.device.perf_sample();   // written across the FIFO's end (48..71 mod 64), sequence 0 after the loss
  // One run reaches the FIFO's end: the second sample and the first 16 bytes of the wrapped one; the rest comes from the start.
  CHECK(w.counters->stream_read(id, ByteView(buf, 128), true, &got) == Err::Ok && got == 40 && le32(buf + 8) == 1 && le32(buf + 32) == 0);
  CHECK(w.counters->stream_read(id, ByteView(buf + 40, 88), true, &got) == Err::Ok && got == 8 && le64(buf + 40) == 77);
  // Many periods through the small FIFO: each comes out whole and in sequence.
  for (uint32_t i = 0; i < 20; ++i) {
    w.device.perf_sample();
    uint8_t sample[24];
    uint64_t have = 0;
    while (have < 24) {
      CHECK(w.counters->stream_read(id, ByteView(sample + have, 24 - have), true, &got) == Err::Ok);
      have += got;
    }
    CHECK(le32(sample + 8) == i + 1 && le64(sample + 16) == 77);
  }
  w.counters->stream_release(id);
}

void test_polled_sampling() {
  World w;
  // 2.5 ms period: sampled every 3 us-rounded microseconds of the fake clock (2500 us).
  Config s = stream_config({{"PC", 1, {4}}}, 10, 2'500'000);
  CHECK(w.configure(s) == Err::Ok);
  const uint64_t id = w.counters->stream_id();
  List<uint32_t> out(w.arena);
  CHECK(w.counters->emit_selects_locked(out, 0x1000));
  w.device.fence = out.view()[out.count() - 1];
  // Not due yet.
  CHECK(!w.counters->stream_readable(id) && w.device.samples == 0);
  w.device.time.advance(2500);
  CHECK(w.counters->stream_readable(id) && w.device.samples == 1);
  CHECK(!w.counters->stream_readable(id) || w.device.samples == 1);   // (no second sample in the same period)
  // Missed periods are skipped, not caught up.
  w.device.time.advance(10'000);
  uint8_t buf[256];
  uint64_t got = 0;
  CHECK(w.counters->stream_read(id, ByteView(buf, sizeof(buf)), true, &got) == Err::Ok && got == 48 && w.device.samples == 2);
  // A blocking read waits (the clock moves with delay_us) for the next period's sample.
  const uint64_t before = w.device.time.now_us();
  CHECK(w.counters->stream_read(id, ByteView(buf, sizeof(buf)), false, &got) == Err::Ok && got == 24);
  CHECK(w.device.time.now_us() - before >= 2500 && le32(buf + 8) == 2);
  // While powered off no sample comes; a non-blocking read says so.
  w.device.powered = false;
  w.device.time.advance(5000);
  CHECK(w.counters->stream_read(id, ByteView(buf, sizeof(buf)), true, &got) == kAgain);
  w.counters->stream_release(id);
  // A sub-microsecond period is sampled every microsecond.
  w.device.powered = true;
  CHECK(w.configure(stream_config({{"PC", 1, {4}}}, 10, 1)) == Err::Ok);
  out.clear();
  CHECK(w.counters->emit_selects_locked(out, 0x1000));
  w.device.fence = out.view()[out.count() - 1];
  const uint32_t samples = w.device.samples;
  w.device.time.advance(1);
  CHECK(w.counters->stream_readable(w.counters->stream_id()) && w.device.samples == samples + 1);
}

// ------------------------------------------------------------------------------------------------------------------------------ the file

void test_file_ioctl() {
  DmaArena arena;
  Host host(arena);
  User user;
  Sync sync;
  Device device;
  AdrenoA6xxPerfcntrs counters(arena, device);
  device.counters = &counters;
  AdrenoA6xxFile::OpenInfo info;
  info.context_id = 21;
  info.perfmon_capable = true;
  Config local;
  local.groups = {{"CP", 4, {}, false}};
  std::vector<uint8_t> args = local.build(user);
  {
    AdrenoA6xxFile file(arena, host, user, &sync, info);
    CHECK(file.open());
    int32_t value = -1;
    // No counter state: ENXIO.
    CHECK(file.ioctl(0x0E, ByteView(args.data(), args.size()), &value) == kNoDevice && value == 0);
    host.counters = &counters;
    CHECK(file.ioctl(0x0E, ByteView(args.data(), 31), &value) == Err::Inval);
    CHECK(file.ioctl(0x0E, ByteView(args.data(), args.size()), &value) == Err::Ok && value == 0);
    CHECK(counters.reserved_counters(kCp) == 4);
    // STREAM: the descriptor comes back as the value.
    Config s = stream_config({{"TP", 1, {3}}});
    std::vector<uint8_t> sargs = s.build(user);
    CHECK(file.ioctl(0x0E, ByteView(sargs.data(), sargs.size()), &value) == Err::Ok && value == 40 && sync.streams.size() == 1);
    // The two-argument form discards it (and a second stream is Busy).
    CHECK(file.ioctl(0x0E, ByteView(sargs.data(), sargs.size())) == Err::Busy);
    // Without perfmon capability a stream is refused; a reservation is not.
    AdrenoA6xxFile::OpenInfo plain = info;
    plain.context_id = 22;
    plain.perfmon_capable = false;
    AdrenoA6xxFile other(arena, host, user, &sync, plain);
    CHECK(other.open());
    counters.stream_release(sync.streams[0].second);
    CHECK(other.ioctl(0x0E, ByteView(sargs.data(), sargs.size()), &value) == Err::Perm);
    args = local.build(user);   // (the stream's configuration reused the group array)
    CHECK(other.ioctl(0x0E, ByteView(args.data(), args.size()), &value) == Err::Ok);
    // Other ioctls still report 0 as their value.
    value = 5;
    uint8_t param[24] = {};
    param[0] = 0x10;   // MSM_PIPE_3D0
    param[4] = 0x01;   // GPU_ID
    (void)file.ioctl(0x00, ByteView(param, sizeof(param)), &value);
    CHECK(value == 0);
    CHECK(file.ioctl(0x0F, ByteView(param, sizeof(param)), &value) == Err::Inval);
  }
  // Closing the files released their reservations.
  CHECK(counters.reserved_counters(kCp) == 0);
}

// ------------------------------------------------------------------------------------------------------------------------- parse fuzzing

void test_truncation_and_bit_flips() {
  World w;
  Config s = stream_config({{"CP", 2, {1, 2}}, {"TP", 1, {3}}}, 8);
  const std::vector<uint8_t> args = s.build(w.user);
  int32_t v = 0;
  for (uint64_t n = 0; n < 32; ++n) CHECK(w.counters->configure(1, ConstByteView(args.data(), n), true, w.user, &w.sync, &v) == Err::Inval);
  // Every single-bit flip of the arguments and of the first group: the call returns (never crashes), and a stream it makes is well formed.
  const std::vector<uint8_t> group0(w.user.at(s.group_address(w.user, 0)), w.user.at(s.group_address(w.user, 0)) + 32);
  for (uint32_t bit = 0; bit < 64 * 8; ++bit) {
    std::vector<uint8_t> a = args;
    memcpy(w.user.at(s.group_address(w.user, 0)), group0.data(), 32);
    if (bit < 32 * 8) {
      a[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    } else {
      w.user.at(s.group_address(w.user, 0))[(bit - 256) / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    }
    const Err e = w.counters->configure(1, ConstByteView(a.data(), a.size()), true, w.user, &w.sync, &v);
    if (e == Err::Ok && w.counters->stream_id() != 0) {
      List<uint32_t> out(w.arena);
      CHECK(w.counters->emit_selects_locked(out, 0x1000));
      w.device.fence = out.view()[out.count() - 1];
      w.device.perf_sample();
      uint8_t buf[512];
      uint64_t got = 0;
      (void)w.counters->stream_read(w.counters->stream_id(), ByteView(buf, sizeof(buf)), true, &got);
      w.counters->stream_release(w.counters->stream_id());
    }
    w.counters->release_file(1);
  }
}

void test_allocation_failures() {
  // Every allocation of a stream's configuration failing in turn: NoMem, nothing left behind, and the next try works.
  for (uint32_t n = 0; n < 8; ++n) {
    World w;
    const uint64_t heap = w.arena.live_heap_allocations();
    w.arena.fail_after(n);
    const Err e = w.configure(stream_config({{"CP", 2, {1, 2}}, {"TP", 1, {3}}}, 9));
    w.arena.clear_failures();
    CHECK(e == Err::NoMem || e == Err::Ok);
    if (e == Err::NoMem) {
      CHECK(w.counters->stream_id() == 0 && w.arena.live_heap_allocations() == heap && w.sync.streams.empty());
      CHECK(w.configure(stream_config({{"CP", 2, {1, 2}}}, 9)) == Err::Ok);
    }
    w.counters->stream_release(w.counters->stream_id());
    CHECK(w.arena.live_heap_allocations() == heap);
    // A reservation's one allocation.
    w.arena.fail_after(0);
    Config local;
    local.groups = {{"PC", 1, {}, false}};
    CHECK(w.configure(local, 4) == Err::NoMem && w.counters->reserved_counters(kPc) == 0);
    w.arena.clear_failures();
  }
}

// ---------------------------------------------------------------------------------------------------------------------------- the device

constexpr uint64_t kGmuOffset = 0x1a000 * 4;
uint64_t W(uint32_t reg) { return uint64_t{reg} * 4; }

struct GpuWorld {
  RegisterModel gpu{"gpu", 0x90000};
  RegisterModel gmu{"gmu", 0x30000};
  RegisterModel rscc{"rscc", 0x10000};
  drivertest::FakeDriverTime time;
  DmaArena arena;
  adreno_cs::AdrenoCsAddressSpace space{arena, adreno_cs::SpaceKind::Kernel, 48, false};
  ChipInfo chip;
  adreno_gmu::AdrenoGmuRegisterMap map;
  adreno_gmu::AdrenoGmuOob oob;
  std::unique_ptr<drivertest::FakeAdrenoGmuFirmware> firmware;
  drivertest::FakeAdrenoGmuSecureWorld secure;
  std::unique_ptr<AdrenoA6xxGpuMemory> memory;
  adreno_gmu::AdrenoGmuSqe sqe;
  drivertest::FakeA6xxFirmwareSource files;
  drivertest::FakeAdrenoA6xxPower power_ops;
  UbwcProgram ubwc;
  AdrenoA6xxGpu* device = nullptr;
  std::unique_ptr<drivertest::FakeAdrenoA6xxCp> cp;
  AdrenoA6xxGpuConfig config;
  bool ok = true;

  // The A610 (GMU wrapper): no GMU firmware model needed.
  GpuWorld() {
    StringView machine[1] = {StringView("qcom,sm6115")};
    ok &= find_chip(0x06010000, ArrayView<const StringView>(machine, 1), &chip) && space.initialize();
    if (!ok) return;
    const adreno_gmu::PowerControl power = chip.gmu->power;
    firmware = std::make_unique<drivertest::FakeAdrenoGmuFirmware>(gmu, kGmuOffset, drivertest::FakeAdrenoGmuFirmware::Scheme::V2);
    adreno_gmu::AdrenoGmuRegisterMap::Spaces spaces{&gpu, &gmu, kGmuOffset, &rscc, nullptr, nullptr, nullptr};
    ok &= map.bind(*chip.gmu, power, spaces) == adreno_gmu::AdrenoGmuRegisterMap::Status::Ok;
    oob.bind(map, time, power);
    memory = std::make_unique<AdrenoA6xxGpuMemory>(arena, space, allows_cached_coherent(*chip.entry));
    files.files[std::string("qcom/") + chip.entry->sqe_firmware] = drivertest::sqe_image(0x016ee207);
    ok &= load_sqe(&files, arena, chip, *memory, sqe).ok();
    const Optional<UbwcConfig> u = ubwc_for_machine(ArrayView<const StringView>(machine, 1));
    const Optional<UbwcProgram> program = u ? ubwc_program(*u, *chip.entry) : Optional<UbwcProgram>();
    ok &= static_cast<bool>(program);
    if (program) ubwc = *program;
    cp = std::make_unique<drivertest::FakeAdrenoA6xxCp>(
        gpu, [this]() { return device && device->ring_memory().ready() ? &device->ring_memory().ring() : nullptr; },
        [this]() { return device && device->ring_memory().ready() ? &device->ring_memory().memptrs() : nullptr; },
        has_quirk(*chip.entry, kQuirkHwApriv));
    // The CP's CP_MEM_WRITE into memptrs (the select fence).
    cp->on_mem_write = [this](uint64_t address, const std::vector<uint32_t>& data) {
      if (!device || !device->ring_memory().ready()) return;
      const adreno_gmu::GpuBuffer& b = device->ring_memory().memptrs_buffer();
      if (address < b.gpu_address || address - b.gpu_address + 4 * data.size() > b.host.size()) return;
      memcpy(b.host.data() + (address - b.gpu_address), data.data(), 4 * data.size());
    };
    gpu.define(W(reg::gpu::kRbbmGbifHalt)).on_write([this](uint64_t v) { gpu.poke(W(reg::gpu::kRbbmGbifHaltAck), v & 1); });
    gpu.define(W(reg::gpu::kGbifHalt)).on_write([this](uint64_t v) { gpu.poke(W(reg::gpu::kGbifHaltAck), v & 3); });
    config.map = &map;
    config.gmu_space = &gmu;
    config.chip = chip;
    config.power = power;
    config.oob = &oob;
    config.ubwc = &ubwc;
    config.memory = memory.get();
    config.sqe = &sqe;
    config.zap = adreno_cs::ZapResult::NoNode;
    config.secure = &secure;
    config.power_ops = &power_ops;
    config.allocator = &arena;
    config.time = &time;
  }
  ~GpuWorld() { sqe.release(*memory); }

  // The select writes of the ring since packet `from`: (register, values).
  std::vector<std::pair<uint32_t, std::vector<uint32_t>>> type4_writes(uint32_t first_reg, uint32_t last_reg, size_t from = 0) const {
    std::vector<std::pair<uint32_t, std::vector<uint32_t>>> out;
    for (size_t i = from; i < cp->packets.size(); ++i) {
      const auto& p = cp->packets[i];
      if (p.type4 && p.reg >= first_reg && p.reg <= last_reg) out.push_back({p.reg, p.payload});
    }
    return out;
  }
};

void test_device() {
  GpuWorld w;
  CHECK(w.ok);
  if (!w.ok) return;
  AdrenoA6xxGpu gpu(w.config);
  w.device = &gpu;
  CHECK(gpu.start() == GpuStatus::Ok);
  // A submit in a per-process table before any stream: the switch reinitialises the counter SRAM.
  adreno_cs::SubmitCmd cmd{0x1'0000'1000ull, 16, adreno_cs::CmdType::Buffer};
  AdrenoA6xxSubmission job;
  job.cmds = ArrayView<const adreno_cs::SubmitCmd>(&cmd, 1);
  job.context_id = 5;
  job.has_pagetable = true;
  job.ttbr0 = 0x8000'0000ull;
  uint64_t fence = 0;
  CHECK(gpu.submit(job, &fence) == GpuStatus::Ok && gpu.wait(fence, 1'000'000) == driver::FenceStatus::Done);
  CHECK(w.type4_writes(reg::gpu::kRbbmPerfctrSramInitCmd, reg::gpu::kRbbmPerfctrSramInitCmd).size() == 1);

  User user;
  Sync sync;
  Config s = stream_config({{"CP", 2, {2, 3}}, {"TP", 1, {9}}}, 10, 1'000'000);
  const std::vector<uint8_t> args = s.build(user);
  int32_t fd = 0;
  const size_t before = w.cp->packets.size();
  CHECK(gpu.perfcntrs().configure(9, ConstByteView(args.data(), args.size()), true, user, &sync, &fd) == Err::Ok && fd == 40);
  const uint64_t id = gpu.perfcntrs().stream_id();
  // The selects went to the ring (CP 12-13, TP 11) and the CP wrote the fence.
  const uint32_t cp_sel = perf::kGroups[static_cast<uint32_t>(perf::GroupId::Cp)].select_reg;
  const uint32_t tp_sel = perf::kGroups[static_cast<uint32_t>(perf::GroupId::Tp)].select_reg;
  const auto cp_writes = w.type4_writes(cp_sel, cp_sel + 13, before);
  const auto tp_writes = w.type4_writes(tp_sel, tp_sel + 11, before);
  CHECK(cp_writes.size() == 1 && cp_writes[0].first == cp_sel + 12 && cp_writes[0].second == std::vector<uint32_t>({2, 3}));
  CHECK(tp_writes.size() == 1 && tp_writes[0].first == tp_sel + 11 && tp_writes[0].second == std::vector<uint32_t>({9}));
  const uint32_t fence1 = gpu.ring_memory().perfcntr_fence();
  CHECK(fence1 != 0);
  // A sample once the period passed: the GPU's counter registers and the always-on counter.
  set_counter(w.gpu, perf::GroupId::Cp, 12, 1200);
  set_counter(w.gpu, perf::GroupId::Cp, 13, 0x5'0000'1300ull);
  set_counter(w.gpu, perf::GroupId::Tp, 11, 1100);
  w.time.advance(1000);
  CHECK(gpu.perfcntrs().stream_readable(id));
  uint8_t buf[256];
  uint64_t got = 0;
  CHECK(gpu.perfcntrs().stream_read(id, ByteView(buf, sizeof(buf)), true, &got) == Err::Ok && got == 40);
  CHECK(le32(buf + 8) == 0 && le64(buf + 16) == 1200 && le64(buf + 24) == 0x5'0000'1300ull && le64(buf + 32) == 1100);
  // While the stream is open the page-table switch keeps the counters.
  job.context_id = 6;
  job.ttbr0 = 0x9000'0000ull;
  CHECK(gpu.submit(job, &fence) == GpuStatus::Ok && gpu.wait(fence, 1'000'000) == driver::FenceStatus::Done);
  CHECK(w.type4_writes(reg::gpu::kRbbmPerfctrSramInitCmd, reg::gpu::kRbbmPerfctrSramInitCmd).size() == 1);
  // Suspend: no samples; resume programs the selects again with a new fence and a new sequence.
  CHECK(gpu.suspend() == GpuStatus::Ok);
  w.time.advance(5000);
  CHECK(!gpu.perfcntrs().stream_readable(id));
  const size_t at_resume = w.cp->packets.size();
  CHECK(gpu.resume() == GpuStatus::Ok);
  CHECK(w.type4_writes(cp_sel, cp_sel + 13, at_resume).size() == 1 && gpu.ring_memory().perfcntr_fence() != fence1);
  w.time.advance(1000);
  CHECK(gpu.perfcntrs().stream_read(id, ByteView(buf, sizeof(buf)), true, &got) == Err::Ok && got == 40 && le32(buf + 8) == 0);
  // Released: the switch resets the counters again.
  gpu.perfcntrs().stream_release(id);
  job.context_id = 7;
  job.ttbr0 = 0xa000'0000ull;
  CHECK(gpu.submit(job, &fence) == GpuStatus::Ok && gpu.wait(fence, 1'000'000) == driver::FenceStatus::Done);
  CHECK(w.type4_writes(reg::gpu::kRbbmPerfctrSramInitCmd, reg::gpu::kRbbmPerfctrSramInitCmd).size() == 2);
  // A stream opened while suspended is programmed at resume.
  CHECK(gpu.suspend() == GpuStatus::Ok);
  const size_t suspended_at = w.cp->packets.size();
  CHECK(gpu.perfcntrs().configure(9, ConstByteView(args.data(), args.size()), true, user, &sync, &fd) == Err::Ok);
  CHECK(w.cp->packets.size() == suspended_at);
  CHECK(gpu.resume() == GpuStatus::Ok && w.type4_writes(cp_sel, cp_sel + 13, suspended_at).size() == 1);
  gpu.perfcntrs().stream_release(gpu.perfcntrs().stream_id());
  gpu.stop();
  CHECK(w.gpu.violations().empty());
}

}  // namespace

int main() {
  test_kernel_groups();
  test_checks();
  test_strides();
  test_reservations_and_update();
  test_programming_and_samples();
  test_fifo_full_and_wrap();
  test_polled_sampling();
  test_file_ioctl();
  test_truncation_and_bit_flips();
  test_allocation_failures();
  test_device();
  if (g_failed) {
    printf("AdrenoA6xxPerfStreamTest: %d failures\n", g_failed);
    return 1;
  }
  printf("AdrenoA6xxPerfStreamTest: all passed\n");
  return 0;
}
