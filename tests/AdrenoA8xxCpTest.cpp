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

// The probe-time GPU buffers and the whole hw_init (AdrenoA8xx.md section 7 "Probe" and "hw_init" steps 1-31, section 10 preemption init)
// against the banked GPU model, the GMU register model and the CP model of tests/FakeAdrenoA8xxCp.hpp, with GPU memory in a DmaArena mapped through
// a real kernel address space: the GPU-buffer allocator (flags, slots, failure at every allocation), the microcode copy without its header, the
// ring, memptrs, record and SMMU-info layouts, the exact register order of steps 22-25 and 27-28, the CP_ME_INIT stream, both secure-mode exits,
// the power-up list filled once, the preemption start with the A8xx postamble and system profiling, and every failure (no OOB acknowledgement, a
// CP that never runs, a GMU that stays busy, a dropped doorbell, a failed or not-yet-available zap shader) with the SQE halted and the vote
// cleared.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <memory>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAdrenoA8xxCp.hpp"
#include "FakeAdrenoA8xxRig.hpp"
#include "FakeAdrenoGmuSecureWorld.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxCp.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxZap.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuRegisters.hpp"

using namespace hardware::adreno_a8xx;
using drivertest::a8xx_chip;
using drivertest::FakeAdrenoA8xxCp;
using drivertest::FakeAdrenoA8xxRig;
namespace g = reg::gpu;
namespace cs = hardware::adreno_cs;
namespace gmu = hardware::adreno_gmu;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kOobGpuSet = 1u << 30, kOobGpuAck = 1u << 31;

uint32_t le32(const uint8_t* p) {
  uint32_t v;
  memcpy(&v, p, 4);
  return v;
}
uint64_t le64(const uint8_t* p) {
  uint64_t v;
  memcpy(&v, p, 8);
  return v;
}

// One GPU with its memory: the arena, the kernel address space, the allocator, the register rig, the CP model, the OOB handshake.
struct Board {
  explicit Board(const ChipInfo& chip_info, uint64_t arena_bytes = 128ull << 20)
      : arena(arena_bytes), space(arena, cs::SpaceKind::Kernel, 48, true), memory(arena, space), rig(chip_info) {
    space_ok = space.initialize();
    cp = std::make_unique<FakeAdrenoA8xxCp>(rig.gpu, [this](uint64_t address, uint64_t bytes) { return resolve(address, bytes); });
    rig.gmu_define(gmu::reg::gmu::kGmuHost2gmuIntrSet).on_write([this](uint64_t value) {
      if ((value & kOobGpuSet) != 0 && oob_answers) rig.gmu_poke(gmu::reg::gmu::kGmuGmu2hostIntrInfo, kOobGpuAck);
    });
    oob.bind(rig.map, rig.time, gmu::PowerControl::Gmu);
    (void)rig.aperture.set_slice_mask(all_slices(chip_info));
  }
  uint8_t* resolve(uint64_t address, uint64_t bytes) {
    const Optional<uint64_t> first = space.translate(address);
    const Optional<uint64_t> last = space.translate(address + bytes - 1);
    if (!first.has_value() || !last.has_value() || last.value() - first.value() != bytes - 1) return nullptr;
    return reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(first.value()));
  }
  std::vector<uint8_t> sqe_file() const {
    std::vector<uint8_t> file(64);
    for (size_t i = 0; i < file.size(); ++i) file[i] = static_cast<uint8_t>(i + 1);
    return file;
  }
  bool prepare(uint32_t rings, bool aqe = false, bool sysprof = false) {
    BufferConfig config;
    config.rings = rings;
    config.record_bytes = 64 * 1024;   // small records: the tests check the header, not the CP's save area
    config.aqe_record_bytes = aqe ? 16 * 1024 : 0;
    config.sysprof = sysprof;
    if (buffers.allocate(memory, config) != BufferStatus::Ok) return false;
    const std::vector<uint8_t> sqe = sqe_file();
    std::vector<uint8_t> aqe_image(aqe ? 16 : 0, 0xa5);
    if (buffers.load_microcode(memory, ConstByteView(sqe.data(), sqe.size()), ConstByteView(aqe_image.data(), aqe_image.size())) !=
        BufferStatus::Ok)
      return false;
    return power_up_list.allocate(memory) == gmu::AdrenoGmuPowerUpList::Status::Ok;
  }
  CpStartInput input() {
    CpStartInput in;
    in.chip = &rig.chip;
    in.buffers = &buffers;
    in.power_up_list = &power_up_list;
    in.global_ttbr0 = space.ttbr();
    return in;
  }

  drivertest::DmaArena arena;
  cs::AdrenoCsAddressSpace space;
  AdrenoA8xxGpuMemory memory;
  FakeAdrenoA8xxRig rig;
  std::unique_ptr<FakeAdrenoA8xxCp> cp;
  gmu::AdrenoGmuOob oob;
  AdrenoA8xxBuffers buffers;
  gmu::AdrenoGmuPowerUpList power_up_list;
  bool space_ok = false;
  bool oob_answers = true;
};

// The global-view GPU writes from the first write of `first` on, as (register, value).
std::vector<std::pair<uint32_t, uint32_t>> writes_from(const FakeAdrenoA8xxRig& rig, uint32_t first) {
  std::vector<std::pair<uint32_t, uint32_t>> out;
  bool on = false;
  for (const auto& a : rig.gpu.register_writes()) {
    on |= a.reg == first;
    if (on) out.push_back({a.reg, a.value});
  }
  return out;
}
size_t index_of(const std::vector<std::pair<uint32_t, uint32_t>>& writes, uint32_t reg, size_t from = 0) {
  for (size_t i = from; i < writes.size(); ++i)
    if (writes[i].first == reg) return i;
  return SIZE_MAX;
}

void test_gpu_memory() {
  Board b(a8xx_chip(Chip::A830));
  CHECK(b.space_ok);
  gmu::GpuBuffer ro, priv, plain;
  CHECK(b.memory.allocate(1, cs::kMapReadOnly, &ro) == GpuMemoryStatus::Ok);
  CHECK(ro.host.size() == 4096 && ro.gpu_address != 0);
  CHECK(b.memory.allocate_writable(8192, true, &priv) && priv.host.size() == 8192);
  CHECK(b.memory.allocate_writable(4096, false, &plain));
  uint64_t entry = 0;
  uint32_t level = 0;
  CHECK(b.space.entry_for(ro.gpu_address, &entry, &level) && (entry & cs::pte::kApReadOnly) != 0 && (entry & cs::pte::kApUnprivileged) != 0);
  CHECK(b.space.entry_for(priv.gpu_address + 4096, &entry, &level) && (entry & cs::pte::kApReadOnly) == 0 && (entry & cs::pte::kApUnprivileged) == 0);
  CHECK(b.space.entry_for(plain.gpu_address, &entry, &level) && (entry & cs::pte::kApUnprivileged) != 0);
  // The GPU address reaches the host view.
  CHECK(b.resolve(priv.gpu_address + 4100, 4) == priv.host.data() + 4100);
  CHECK(b.memory.live() == 3);
  // Refusals.
  gmu::GpuBuffer bad;
  CHECK(b.memory.allocate(0, 0, &bad) == GpuMemoryStatus::BadArgument && bad.gpu_address == 0);
  CHECK(b.memory.allocate(4096, 1u << 7, &bad) == GpuMemoryStatus::BadArgument);
  gmu::GpuBuffer stranger{ro.host, ro.gpu_address + 4096};
  CHECK(b.memory.free(stranger) == GpuMemoryStatus::BadArgument);
  CHECK(b.memory.free(ro) == GpuMemoryStatus::Ok && b.memory.free(ro) == GpuMemoryStatus::BadArgument);
  CHECK(!b.space.translate(ro.gpu_address).has_value());   // unmapped before the memory went back
  // Slots run out.
  std::vector<gmu::GpuBuffer> many;
  for (;;) {
    gmu::GpuBuffer x;
    const GpuMemoryStatus status = b.memory.allocate(4096, 0, &x);
    if (status != GpuMemoryStatus::Ok) {
      CHECK(status == GpuMemoryStatus::NoSlot);
      break;
    }
    many.push_back(x);
  }
  CHECK(b.memory.live() == AdrenoA8xxGpuMemory::kMaxBuffers);
  // Device memory running out.
  b.memory.release_all();
  CHECK(b.memory.live() == 0);
  const uint64_t device_before = b.arena.live_device_allocations();
  b.arena.fail_after(0, true);
  CHECK(b.memory.allocate(4096, 0, &bad) == GpuMemoryStatus::OutOfMemory && b.memory.live() == 0);
  b.arena.clear_failures();
  CHECK(b.arena.live_device_allocations() == device_before);
}

void test_buffers_layout() {
  Board b(a8xx_chip(Chip::A830));
  CHECK(b.prepare(4, true));
  CHECK(b.buffers.rings() == 4 && b.buffers.preemption());
  // The SQE and AQE images without their header dword, read-only for the GPU.
  const std::vector<uint8_t> sqe = b.sqe_file();
  const uint8_t* loaded = b.resolve(b.buffers.sqe_address(), sqe.size() - 4);
  CHECK(loaded != nullptr && memcmp(loaded, sqe.data() + 4, sqe.size() - 4) == 0);
  uint64_t entry = 0;
  uint32_t level = 0;
  CHECK(b.space.entry_for(b.buffers.sqe_address(), &entry, &level) && (entry & cs::pte::kApReadOnly) != 0);
  CHECK(b.buffers.aqe_loaded() && b.resolve(b.buffers.aqe_address(), 12) != nullptr && b.resolve(b.buffers.aqe_address(), 12)[0] == 0xa5);
  // Rings are 32 KiB; the memptrs blocks are 2080 bytes apart in one privileged buffer.
  for (uint32_t i = 0; i < 4; ++i) {
    CHECK(b.buffers.ring(i).size_dwords() == 8192);
    CHECK(b.buffers.memptrs(i).gpu_address() == b.buffers.memptrs(0).gpu_address() + uint64_t{2080} * i);
    CHECK(b.space.entry_for(b.buffers.memptrs(i).gpu_address(), &entry, &level) && (entry & cs::pte::kApUnprivileged) == 0);
    CHECK(b.buffers.record(i).size() == 80 * 1024 && b.buffers.smmu_info(i).size() == 4096);
  }
  // The postamble: CP_REG_RMW of 0x449 (AND 0, OR 1), CP_WAIT_REG_MEM on 0x19f bit 0.
  const uint8_t* post = b.resolve(b.buffers.postamble_address(), 44);
  CHECK(post != nullptr && le32(post) == cs::pkt7(cs::op::kCpRegRmw, 3) && le32(post + 4) == 0x449 && le32(post + 12) == 1);
  CHECK(post != nullptr && le32(post + 16) == cs::pkt7(cs::op::kCpWaitRegMem, 6) && le32(post + 24) == 0x19f);
  // Profiling: one CP_NOP over the same length, and back.
  CHECK(b.buffers.set_postamble(false) == BufferStatus::Ok && le32(post) == cs::pkt7(cs::op::kCpNop, 10));
  CHECK(b.buffers.set_postamble(true) == BufferStatus::Ok && le32(post) == cs::pkt7(cs::op::kCpRegRmw, 3));
  // Step 24's headers.
  CHECK(b.buffers.reset_for_init(0x123456789000ull) == BufferStatus::Ok);
  for (uint32_t i = 0; i < 4; ++i) {
    const uint8_t* r = b.buffers.record(i).data();
    CHECK(le32(r) == 0xAE399D6E && le32(r + 4) == 0 && le32(r + 16) == 0x20c && le32(r + 20) == 0 && le32(r + 24) == 0);
    CHECK(le64(r + 32) == b.buffers.memptrs(i).address_of(cs::kMemptrsRptr) && le64(r + 40) == b.buffers.ring(i).gpu_address());
    CHECK(le64(r + 48) == 0 && le64(r + 56) == b.buffers.memptrs(i).address_of(cs::kMemptrsBvRptr));
    const uint8_t* s = b.buffers.smmu_info(i).data();
    CHECK(le32(s) == 0x241350d5 && le64(s + 8) == 0x123456789000ull && le32(s + 16) == 0xdecafbad && le32(s + 20) == 0 && le32(s + 24) == 0);
  }
  // A fence survives the reset; the read pointers do not.
  b.buffers.memptrs(1).set_fence(77);
  b.buffers.memptrs(1).set_rptr(5);
  CHECK(b.buffers.reset_for_init(0) == BufferStatus::Ok && b.buffers.memptrs(1).fence() == 77 && b.buffers.memptrs(1).rptr() == 0);
  b.buffers.release(b.memory);
  b.power_up_list.release(b.memory);
  CHECK(b.memory.live() == 0 && !b.buffers.allocated());
}

void test_buffers_failures() {
  {
    Board b(a8xx_chip(Chip::A830));
    AdrenoA8xxBuffers buffers;
    BufferConfig config;
    config.rings = 0;
    CHECK(buffers.allocate(b.memory, config) == BufferStatus::BadConfig);
    config.rings = 5;
    CHECK(buffers.allocate(b.memory, config) == BufferStatus::BadConfig);
    config.rings = 2;
    CHECK(buffers.allocate(b.memory, config) == BufferStatus::BadConfig);   // preemption without a record size
    CHECK(buffers.reset_for_init(0) == BufferStatus::NotAllocated && buffers.set_postamble(true) == BufferStatus::NotAllocated);
    // Damaged microcode: empty, header only, not whole dwords.
    const uint8_t header_only[4] = {1, 2, 3, 4}, ragged[6] = {};
    CHECK(buffers.load_microcode(b.memory, ConstByteView(), ConstByteView()) == BufferStatus::BadImage);
    CHECK(buffers.load_microcode(b.memory, ConstByteView(header_only, 4), ConstByteView()) == BufferStatus::BadImage);
    CHECK(buffers.load_microcode(b.memory, ConstByteView(ragged, 6), ConstByteView()) == BufferStatus::BadImage);
    const std::vector<uint8_t> sqe = b.sqe_file();
    CHECK(buffers.load_microcode(b.memory, ConstByteView(sqe.data(), sqe.size()), ConstByteView(ragged, 6)) == BufferStatus::BadImage);
    CHECK(buffers.sqe_address() == 0 && b.memory.live() == 0);
  }
  // Device memory failing at every allocation of a four-ring set-up, then of the microcode.
  for (uint32_t n = 0;; ++n) {
    Board b(a8xx_chip(Chip::A830));
    BufferConfig config;
    config.rings = 4;
    config.record_bytes = 64 * 1024;
    b.arena.fail_after(n, true);
    AdrenoA8xxBuffers buffers;
    const BufferStatus status = buffers.allocate(b.memory, config);
    b.arena.clear_failures();
    if (status == BufferStatus::Ok) {
      CHECK(n > 10);
      buffers.release(b.memory);
      CHECK(b.memory.live() == 0);
      break;
    }
    CHECK(status == BufferStatus::NoMemory && b.memory.live() == 0 && !buffers.allocated());
  }
  for (uint32_t n = 0; n < 2; ++n) {
    Board b(a8xx_chip(Chip::A830));
    AdrenoA8xxBuffers buffers;
    const std::vector<uint8_t> sqe = b.sqe_file();
    b.arena.fail_after(n, true);
    CHECK(buffers.load_microcode(b.memory, ConstByteView(sqe.data(), sqe.size()), ConstByteView(sqe.data(), sqe.size())) == BufferStatus::NoMemory);
    b.arena.clear_failures();
    CHECK(b.memory.live() == 0 && buffers.sqe_address() == 0 && !buffers.aqe_loaded());
  }
}

void test_start_single_ring() {
  for (const ChipInfo& chip : chip_catalog()) {
    Board b(chip);
    CHECK(b.prepare(1, has_aqe(chip)));
    AdrenoA8xxCp cp(b.rig.aperture, b.rig.map, b.oob, b.rig.time, b.arena);
    const CpStartReport report = cp.start(b.input());
    CHECK(report.ok());
    if (!report.ok()) printf("  %s: %s\n", chip.name, cp_start_step_name(report.failed));
    CHECK(report.sqe_started && !report.sqe_halted && !report.preemption_started && !report.secure_mode_packet);
    CHECK(b.cp->started() && !b.cp->faulted());
    // Steps 22-25 in order, all on the global view.
    const auto w = writes_from(b.rig, g::kCpSqeInstrBase);
    const uint64_t sqe = b.buffers.sqe_address(), ring = b.buffers.ring(0).gpu_address();
    const uint64_t rptr = b.buffers.memptrs(0).address_of(cs::kMemptrsRptr), bv = b.buffers.memptrs(0).address_of(cs::kMemptrsBvRptr);
    std::vector<std::pair<uint32_t, uint32_t>> expected = {{g::kCpSqeInstrBase, uint32_t(sqe)}, {g::kCpSqeInstrBase + 1, uint32_t(sqe >> 32)}};
    if (has_aqe(chip)) {
      const uint64_t aqe = b.buffers.aqe_address();
      expected.push_back({g::kCpAqeInstrBase0, uint32_t(aqe)});
      expected.push_back({g::kCpAqeInstrBase0 + 1, uint32_t(aqe >> 32)});
    }
    const std::vector<std::pair<uint32_t, uint32_t>> rest = {
        {g::kCpRbBase, uint32_t(ring)},  {g::kCpRbBase + 1, uint32_t(ring >> 32)},  {g::kCpRbCntl, 0x20c},
        {g::kCpRbRptrAddr, uint32_t(rptr)}, {g::kCpRbRptrAddr + 1, uint32_t(rptr >> 32)}, {g::kCpRbRptrAddrBv, uint32_t(bv)},
        {g::kCpRbRptrAddrBv + 1, uint32_t(bv >> 32)}, {g::kCpContextSwitchSmmuInfo, 0}, {g::kCpContextSwitchSmmuInfo + 1, 0},
        {g::kCpSqeCntl, 1}, {g::kCpRbWptr, 8 + 2}};
    expected.insert(expected.end(), rest.begin(), rest.end());
    CHECK(w.size() > expected.size() && std::vector<std::pair<uint32_t, uint32_t>>(w.begin(), w.begin() + expected.size()) == expected);
    for (const auto& a : b.rig.gpu.register_writes())
      if (a.reg >= g::kCpSqeInstrBase && a.reg <= g::kCpSqeInstrBase + 1) CHECK(((a.aperture >> 12) & 0xf) == 0);
    // Step 26: CP_THREAD_CONTROL then CP_ME_INIT with the power-up list.
    const auto packets = b.cp->packets();
    CHECK(packets.size() == 2 && packets[0].opcode == cs::op::kCpThreadControl && packets[0].payload == std::vector<uint32_t>{0x08000000});
    const uint64_t list = b.power_up_list.gpu_address();
    CHECK(packets.size() == 2 && packets[1].opcode == cs::op::kCpMeInit &&
          packets[1].payload == std::vector<uint32_t>{0x14b, 3, 0x20000000, 2, uint32_t(list), uint32_t(list >> 32), 0x80000000});
    // Step 27 without a zap shader, then step 28 through BR, after the CP init.
    const size_t trust = index_of(w, g::kRbbmSecvidTrustCntl, index_of(w, g::kCpRbWptr));
    CHECK(trust != SIZE_MAX && w[trust].second == 0);
    if (report.hw.has_gmem_protect) {
      const auto protect = b.rig.gpu.writes_to(g::kRbGcGmemProtect);
      CHECK(protect.size() == 1 && protect[0] == std::make_pair(report.hw.gmem_protect, 1u));
      CHECK(index_of(w, g::kRbGcGmemProtect) > trust);
    }
    // Step 29 and 30.
    CHECK(b.power_up_list.filled() && report.power_up_list == gmu::AdrenoGmuPowerUpList::Status::Ok);
    CHECK(index_of(w, g::kRbbmCgcGlobalLoadCmd) > trust);
    // Step 1 first, the vote cleared last.
    const auto votes = b.rig.gmu_writes(gmu::reg::gmu::kGmuHost2gmuIntrSet);
    CHECK(votes.size() == 2 && votes[0] == kOobGpuSet && votes[1] == kOobGpuAck);
    CHECK(b.rig.aperture.cached() == aperture_value(Pipe::None, b.rig.aperture.first_slice(), false));
    CHECK(b.rig.gpu.violations().empty() && b.rig.map.bad_accesses() == 0);

    // A second init (resume): the list is not filled again, the ring starts over.
    b.cp->clear_packets();
    b.rig.gpu.clear_log();
    const CpStartReport again = cp.start(b.input());
    CHECK(again.ok() && b.cp->packets().size() == 2 && b.buffers.ring(0).committed() == 10);
  }
}

void test_start_zap() {
  Board b(a8xx_chip(Chip::A840));
  CHECK(b.prepare(1, true));
  AdrenoA8xxCp cp(b.rig.aperture, b.rig.map, b.oob, b.rig.time, b.arena);
  CpStartInput in = b.input();
  in.zap = cs::ZapResult::Loaded;
  const CpStartReport report = cp.start(in);
  CHECK(report.ok() && report.secure_mode_packet);
  const auto secure = b.cp->packets_with(cs::op::kCpSetSecureMode);
  CHECK(secure.size() == 1 && secure[0].payload == std::vector<uint32_t>{0});
  const auto w = writes_from(b.rig, g::kCpSqeInstrBase);
  CHECK(index_of(w, g::kRbbmSecvidTrustCntl) == SIZE_MAX);
  // RB_GC_GMEM_PROTECT comes after the second doorbell (the secure-mode packet).
  const size_t second = index_of(w, g::kCpRbWptr, index_of(w, g::kCpRbWptr) + 1);
  CHECK(second != SIZE_MAX);
  if (report.hw.has_gmem_protect) CHECK(index_of(w, g::kRbGcGmemProtect) > second);

  for (const cs::ZapResult zap : {cs::ZapResult::Failed, cs::ZapResult::PasUnavailable}) {
    Board f(a8xx_chip(Chip::A840));
    CHECK(f.prepare(1));
    AdrenoA8xxCp cpf(f.rig.aperture, f.rig.map, f.oob, f.rig.time, f.arena);
    CpStartInput fin = f.input();
    fin.zap = zap;
    const CpStartReport r = cpf.start(fin);
    CHECK(r.failed == (zap == cs::ZapResult::Failed ? CpStartStep::ZapFailed : CpStartStep::ZapRetry));
    CHECK(r.sqe_halted && f.rig.gpu.writes_to(g::kCpSqeCntl).back().first == 3);
    CHECK(f.rig.gmu_writes(gmu::reg::gmu::kGmuHost2gmuIntrSet).back() == kOobGpuAck);
    CHECK(f.rig.gpu.writes_to(g::kRbGcGmemProtect).empty() && !f.power_up_list.filled());
  }
}

void test_start_failures() {
  // Step 1 not acknowledged: nothing is written to the GPU.
  {
    Board b(a8xx_chip(Chip::A830));
    CHECK(b.prepare(1));
    b.oob_answers = false;
    AdrenoA8xxCp cp(b.rig.aperture, b.rig.map, b.oob, b.rig.time, b.arena);
    const CpStartReport r = cp.start(b.input());
    CHECK(r.failed == CpStartStep::OobSet && r.oob == gmu::OobStatus::Timeout && b.rig.gpu.register_writes().empty());
  }
  // Missing input.
  {
    Board b(a8xx_chip(Chip::A830));
    AdrenoA8xxCp cp(b.rig.aperture, b.rig.map, b.oob, b.rig.time, b.arena);
    CHECK(cp.start(b.input()).failed == CpStartStep::Input && b.rig.gmu_writes(gmu::reg::gmu::kGmuHost2gmuIntrSet).empty());
  }
  // A CP that never fetches: the ring does not drain within the second.
  {
    Board b(a8xx_chip(Chip::A830));
    CHECK(b.prepare(1));
    b.cp->broken = true;
    AdrenoA8xxCp cp(b.rig.aperture, b.rig.map, b.oob, b.rig.time, b.arena);
    const uint64_t before = b.rig.time.total_delay_us();
    const CpStartReport r = cp.start(b.input());
    CHECK(r.failed == CpStartStep::CpInitIdle && r.idle == cs::IdleStatus::RingNotDrained);
    CHECK(b.rig.time.total_delay_us() - before >= 1'000'000);
    CHECK(r.sqe_halted && b.rig.gpu.writes_to(g::kCpSqeCntl).back().first == 3);
    CHECK(b.rig.gmu_writes(gmu::reg::gmu::kGmuHost2gmuIntrSet).back() == kOobGpuAck);
    CHECK(!b.power_up_list.filled() && b.rig.gpu.writes_to(g::kRbbmSecvidTrustCntl).empty());
  }
  // The GMU reports the GPU busy for ever.
  {
    Board b(a8xx_chip(Chip::A830));
    CHECK(b.prepare(1));
    b.rig.gmu_poke(g::kGpuGmuAoGpuCxBusyStatus, 1u << 23);
    AdrenoA8xxCp cp(b.rig.aperture, b.rig.map, b.oob, b.rig.time, b.arena);
    const CpStartReport r = cp.start(b.input());
    CHECK(r.failed == CpStartStep::CpInitIdle && r.idle == cs::IdleStatus::Busy && r.sqe_halted);
  }
  // A hang reported by RBBM keeps the GPU from counting as idle.
  {
    Board b(a8xx_chip(Chip::A830));
    CHECK(b.prepare(1));
    b.rig.gpu.poke(g::kRbbmInt0Status, 1u << 23);
    AdrenoA8xxCp cp(b.rig.aperture, b.rig.map, b.oob, b.rig.time, b.arena);
    const CpStartReport r = cp.start(b.input());
    CHECK(r.failed == CpStartStep::CpInitIdle && r.rbbm_interrupt_status == (1u << 23));
  }
  // The GMU fence drops every WPTR write.
  {
    Board b(a8xx_chip(Chip::A830));
    CHECK(b.prepare(1));
    b.rig.gmu_poke(gmu::reg::gmu::kGmuAhbFenceStatus, 1);
    AdrenoA8xxCp cp(b.rig.aperture, b.rig.map, b.oob, b.rig.time, b.arena);
    const CpStartReport r = cp.start(b.input());
    CHECK(r.failed == CpStartStep::Doorbell && r.sqe_halted);
  }
}

void test_start_preemption() {
  for (const bool sysprof : {false, true}) {
    Board b(a8xx_chip(Chip::A830));
    CHECK(b.prepare(4, true, sysprof));
    b.rig.gmu_define(gmu::reg::gmu::kGmuHost2gmuIntrSet).on_write([&b](uint64_t value) {
      if ((value & kOobGpuSet) != 0) b.rig.gmu_poke(gmu::reg::gmu::kGmuGmu2hostIntrInfo, kOobGpuAck);
      if ((value & (1u << 28)) != 0) b.rig.gmu_poke(gmu::reg::gmu::kGmuGmu2hostIntrInfo, 1u << 30);   // the perf-counter vote
    });
    AdrenoA8xxCp cp(b.rig.aperture, b.rig.map, b.oob, b.rig.time, b.arena);
    CpStartInput in = b.input();
    in.sysprof = sysprof;
    const CpStartReport report = cp.start(in);
    CHECK(report.ok() && report.preemption_started);
    CHECK(report.perf_counter_vote == sysprof && b.oob.perf_counter_holders() == (sysprof ? 1u : 0u));
    CHECK(b.buffers.postamble_enabled() == !sysprof);
    // RB_CONTEXT_SWITCH_GMEM_SAVE_RESTORE_ENABLE through BR (step 19 and step 24).
    for (const auto& [value, pipe] : b.rig.gpu.writes_to(g::kRbContextSwitchGmemSaveRestoreEnable)) CHECK(value == 1 && pipe == 1);
    CHECK(b.rig.gpu.writes_to(g::kRbContextSwitchGmemSaveRestoreEnable).size() == 2);
    // Step 31: the start stream after CP init.
    const auto packets = b.cp->packets();
    CHECK(packets.size() == 6);
    if (packets.size() == 6) {
      CHECK(packets[2].opcode == cs::op::kCpSetProtectedMode && packets[2].payload == std::vector<uint32_t>{0});
      const uint64_t record = b.buffers.record_address(0), post = b.buffers.postamble_address();
      CHECK(packets[3].opcode == cs::op::kCpSetPseudoReg &&
            packets[3].payload == std::vector<uint32_t>{0, 0, 0, 1, uint32_t(record), uint32_t(record >> 32), 3, 0, 0, 4, 0, 0});
      CHECK(packets[4].opcode == cs::op::kCpSetAmble && packets[4].payload.size() == 3 && packets[4].payload[0] == uint32_t(post) &&
            packets[4].payload[1] == uint32_t(post >> 32) && (packets[4].payload[2] & 0xfffff) == 11 && (packets[4].payload[2] >> 20) == 3);
      CHECK(packets[5].opcode == cs::op::kCpContextSwitchYield && packets[5].payload == std::vector<uint32_t>{0, 0, 1, 0});
    }
    // Every ring's record and SMMU block were reset.
    for (uint32_t i = 0; i < 4; ++i) CHECK(le32(b.buffers.record(i).data()) == 0xAE399D6E && le32(b.buffers.smmu_info(i).data()) == 0x241350d5);
    CHECK(b.rig.gpu.violations().empty());
  }
}

void test_zap_loader() {
  using S = gmu::SecureStatus;
  const ZapNode full{true, true, StringView("qcom/gen80000_zap.mbn")};
  const ZapNode by_catalog{true, true, StringView()};
  // Loaded once: later inits make no call.
  {
    drivertest::FakeAdrenoGmuSecureWorld secure;
    AdrenoA8xxZap zap;
    CHECK(zap.load(&secure, full, StringView("gen80000_zap.mbn")) == cs::ZapResult::Loaded && zap.loaded());
    CHECK(secure.calls == std::vector<std::string>{"pas_ready", "load 13 qcom/gen80000_zap.mbn direct"});
    CHECK(zap.load(&secure, full, StringView("gen80000_zap.mbn")) == cs::ZapResult::Loaded && secure.calls.size() == 2);
  }
  // The catalog name through the loader; no name at all fails without a load.
  {
    drivertest::FakeAdrenoGmuSecureWorld secure;
    AdrenoA8xxZap zap;
    CHECK(zap.load(&secure, by_catalog, StringView("gen80300_zap.mbn")) == cs::ZapResult::Loaded);
    CHECK(secure.calls.back() == "load 13 gen80300_zap.mbn loader");
    drivertest::FakeAdrenoGmuSecureWorld secure2;
    AdrenoA8xxZap nameless;
    CHECK(nameless.load(&secure2, by_catalog, StringView()) == cs::ZapResult::Failed && secure2.calls.size() == 1 && !nameless.loaded());
  }
  // No node, no region, no secure world: the "no zap" path for good, without asking the secure world.
  for (const ZapNode& node : {ZapNode{false, true, StringView()}, ZapNode{true, false, StringView()}}) {
    drivertest::FakeAdrenoGmuSecureWorld secure;
    AdrenoA8xxZap zap;
    CHECK(zap.load(&secure, node, StringView("x")) == cs::ZapResult::NoNode && zap.absent() && secure.calls.empty());
  }
  {
    AdrenoA8xxZap zap;
    CHECK(zap.load(nullptr, full, StringView("x")) == cs::ZapResult::NoNode);
    drivertest::FakeAdrenoGmuSecureWorld secure;
    secure.is_present = false;
    AdrenoA8xxZap zap2;
    CHECK(zap2.load(&secure, full, StringView("x")) == cs::ZapResult::NoNode && secure.calls.empty());
  }
  // PAS not up: retry later, and the next call asks again.
  {
    drivertest::FakeAdrenoGmuSecureWorld secure;
    secure.pas = S::NotReady;
    AdrenoA8xxZap zap;
    CHECK(zap.load(&secure, full, StringView()) == cs::ZapResult::PasUnavailable && !zap.loaded() && !zap.absent());
    secure.pas = S::Ok;
    CHECK(zap.load(&secure, full, StringView()) == cs::ZapResult::Loaded && secure.calls.size() == 3);
  }
  // "Not supported" from the load: no zap from now on. Other errors fail this init and are tried again.
  {
    drivertest::FakeAdrenoGmuSecureWorld secure;
    secure.load = S::NotSupported;
    AdrenoA8xxZap zap;
    CHECK(zap.load(&secure, full, StringView()) == cs::ZapResult::NoNode && zap.absent());
    CHECK(zap.load(&secure, full, StringView()) == cs::ZapResult::NoNode && secure.calls.size() == 2);
  }
  for (const S failure : {S::TooLarge, S::NoImage, S::Failed}) {
    drivertest::FakeAdrenoGmuSecureWorld secure;
    secure.load = failure;
    AdrenoA8xxZap zap;
    CHECK(zap.load(&secure, full, StringView()) == cs::ZapResult::Failed && zap.last_status() == failure && !zap.absent());
    CHECK(zap.load(&secure, full, StringView()) == cs::ZapResult::Failed && secure.calls.size() == 4);
  }
  {
    drivertest::FakeAdrenoGmuSecureWorld secure;
    secure.pas = S::Failed;
    AdrenoA8xxZap zap;
    CHECK(zap.load(&secure, full, StringView()) == cs::ZapResult::Failed && secure.calls.size() == 1);
  }
}

}  // namespace

int main() {
  test_gpu_memory();
  test_buffers_layout();
  test_buffers_failures();
  test_start_single_ring();
  test_start_zap();
  test_start_failures();
  test_start_preemption();
  test_zap_loader();
  if (g_failed) {
    printf("AdrenoA8xxCpTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA8xxCpTest: all passed\n");
  return 0;
}
