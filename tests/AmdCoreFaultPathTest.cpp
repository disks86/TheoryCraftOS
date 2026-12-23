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

// Host test of the amdgpu core's demand-paging path (AmdgpuCore.md 9.12): the soft IH ring (capacity, order, one producer and one
// consumer thread), step 3's filter (stale entries, the 5000-tick window, expiry, a full fault ring, the 48-bit wrap, bit-flipped
// keys), the hub and the KFD exception data of a fault, steps 1 to 5 for retry faults with and without a retry CAM from every source,
// the resolution (SVM restore, the resolution PTE, graphics VMs, no VM), the fast path of GC 9 / GC 12.1 against GC 10 to 12.0, the
// module option and the GPR cleaner, a full soft ring, and the SVM restore of one page with every rule of its seven steps.
#include <stdio.h>
#include <atomic>
#include <map>
#include <string>
#include <thread>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreFaultPath.hpp"

using namespace hardware::amd_core;
using namespace hardware::amd_core::fault_err;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint8_t kVmcClient = 0x12, kUtcl2Client = 0x1B, kVmc1Client = 0x06;

IpVersion gc(uint8_t major, uint8_t minor, uint8_t revision) { return IpVersion{major, minor, revision, 0, 0}; }

// A VM fault IV: page number `page` (36 bits), retry bit, write (ring-ID bit 5 for the KFD data and data1 bit 5 for the access).
IvEntry fault_iv(uint64_t page, bool retry, uint16_t pasid, uint64_t timestamp, uint8_t client = kUtcl2Client, uint16_t cam = 0) {
  IvEntry iv;
  iv.client = client;
  iv.source = 0;
  iv.pasid = pasid;
  iv.timestamp = timestamp;
  iv.data[0] = static_cast<uint32_t>(page);
  iv.data[1] = static_cast<uint32_t>((page >> 32) & 0xF) | (retry ? 0x80u : 0u);
  iv.data[2] = cam;
  return iv;
}

void test_soft_ring() {
  AmdCoreSoftIhRing ring;
  CHECK(AmdCoreSoftIhRing::kEntries == 512 && ring.size() == 0 && !ring.pop());
  IvEntry iv;
  for (uint32_t i = 0; i < 512; ++i) {
    iv.data[0] = i;
    CHECK(ring.push(iv));
  }
  CHECK(!ring.push(iv) && ring.size() == 512);
  for (uint32_t i = 0; i < 512; ++i) CHECK(ring.pop()->data[0] == i);
  CHECK(!ring.pop());
  // One producer, one consumer.
  constexpr uint32_t kCount = 200000;
  std::atomic<bool> ordered{true};
  std::thread consumer([&] {
    uint32_t expect = 0;
    while (expect < kCount) {
      const Optional<IvEntry> got = ring.pop();
      if (!got) continue;
      if (got->data[0] != expect || got->data[1] != ~expect) ordered = false;
      ++expect;
    }
  });
  for (uint32_t i = 0; i < kCount;) {
    IvEntry e;
    e.data[0] = i;
    e.data[1] = ~i;
    if (ring.push(e)) ++i;
  }
  consumer.join();
  CHECK(ordered && ring.size() == 0);
}

void test_filter() {
  AmdCoreRetryFaultFilter f;
  CHECK(AmdCoreRetryFaultFilter::key(0x1234000, 7) == (0x1234000ull << 4 | 7));
  CHECK(!f.expire(0x1000, 1, 10));   // nothing recorded yet
  CHECK(!f.filter(0x1000, 1, 10000, 0));
  CHECK(f.filter(0x1000, 1, 14999, 0));    // within 5000 ticks
  CHECK(!f.filter(0x1000, 2, 11000, 0));   // another PASID
  CHECK(!f.filter(0x2000, 1, 11000, 0));   // another page
  CHECK(!f.filter(0x1000, 1, 15001, 0));   // 5001 ticks later: handled again (and recorded again)
  CHECK(f.filter(0x1000, 1, 15002, 0));
  // Stale: older than the last entry the ring processed.
  CHECK(f.filter(0x9000, 1, 20000, 20001) && !f.filter(0x9000, 1, 20001, 20001));
  // Expiry: the next fault after the IH ring's last written timestamp passes.
  CHECK(f.expire(0x9000, 1, 20500));
  CHECK(f.filter(0x9000, 1, 20400, 0));    // before the expiry point: still a duplicate
  CHECK(!f.filter(0x9000, 1, 20501, 0));
  CHECK(f.filter(0x9000, 1, 20502, 0));    // the new record has no expiry
  // A full fault ring: 256 recent faults, the next one is dropped whatever its address.
  AmdCoreRetryFaultFilter full;
  for (uint32_t i = 0; i < 256; ++i) CHECK(!full.filter(0x10'0000 + (uint64_t{i} << 12), 3, 50000 + i, 0));
  CHECK(full.filter(0x90'0000, 3, 50300, 0));
  CHECK(!full.filter(0x90'0000, 3, 55001, 0));   // once the oldest entry is 5000 ticks old, there is room again
  // Across the 48-bit wrap.
  AmdCoreRetryFaultFilter wrap;
  const uint64_t top = (1ull << 48) - 100;
  CHECK(!wrap.filter(0x5000, 9, top, 0));
  CHECK(wrap.filter(0x5000, 9, 50, 0));   // 150 ticks later, after the wrap
  CHECK(!wrap.filter(0x5000, 9, 5000, 0));   // 5100 ticks after it: handled again
  // Every bit of the key flipped: a different fault, never a false duplicate.
  AmdCoreRetryFaultFilter bits;
  const uint64_t address = 0x0000'7654'3210'0000ull;
  CHECK(!bits.filter(address, 0x1234, 60000, 0));
  for (uint32_t bit = 12; bit < 48; ++bit) CHECK(!bits.filter(address ^ (1ull << bit), 0x1234, 60000 + bit, 0));
  for (uint32_t bit = 0; bit < 16; ++bit) CHECK(!bits.filter(address, static_cast<uint16_t>(0x1234 ^ (1u << bit)), 60100 + bit, 0));
  CHECK(bits.filter(address, 0x1234, 60200, 0));
}

void test_hub_and_exception() {
  IvEntry iv = fault_iv(0x1'2345'6789ull, false, 5, 0, kVmcClient);
  iv.node = 16;
  FaultHub h = fault_hub(iv, IhClients::kSoc15, false);
  CHECK(h.mmhub && h.instance == 0);
  CHECK(fault_hub(iv, IhClients::kSoc21, true).mmhub && fault_hub(iv, IhClients::kSoc21, true).instance == 2);   // GC 12.1: node / 8
  iv.client = kVmc1Client;
  CHECK(fault_hub(iv, IhClients::kSoc15, false).mmhub && fault_hub(iv, IhClients::kSoc15, false).instance == 1);
  iv.client = kUtcl2Client;
  iv.node = 3;
  h = fault_hub(iv, IhClients::kSoc15, false);
  CHECK(!h.mmhub && h.instance == 3);
  iv.ring_id = 0x08;
  KfdMemoryException e = fault_exception(iv, 0xBEEF);
  CHECK(e.va == 0x1'2345'6789ull << 12 && e.not_present == 1 && e.read_only == 0 && e.no_execute == 0 && e.gpu_id == 0xBEEF);
  iv.ring_id = 0x20;
  e = fault_exception(iv, 1);
  CHECK(e.not_present == 0 && e.read_only == 1);

  FaultPathConfig c = fault_path_config(gc(9, 4, 3), IhClients::kSoc15, true, false);
  CHECK(c.fast_path && c.gpr_cleaner && !c.gc12_1 && c.retry_cam);
  c = fault_path_config(gc(9, 4, 1), IhClients::kSoc15, false, true);
  CHECK(c.fast_path && !c.gpr_cleaner && c.no_queue_eviction);
  CHECK(fault_path_config(gc(9, 5, 0), IhClients::kSoc15, false, false).gpr_cleaner);
  c = fault_path_config(gc(12, 1, 0), IhClients::kSoc21, false, false);
  CHECK(c.fast_path && c.gc12_1 && !c.gpr_cleaner);
  for (IpVersion v : {gc(10, 3, 0), gc(11, 0, 0), gc(12, 0, 0)}) CHECK(!fault_path_config(v, IhClients::kSoc21, false, false).fast_path);
}

struct FaultPlatform final : IFaultPlatform {
  void wake_fault_worker() override { ++wakes; }
  void write_retry_cam(uint16_t index) override { cams.push_back(index); }
  VmKind vm_kind(uint16_t pasid) override {
    auto it = kinds.find(pasid);
    return it == kinds.end() ? VmKind::kNone : it->second;
  }
  int svm_restore(const VmFault& f, const IvEntry&, FaultSource s) override {
    restores.push_back({f.address, s});
    return svm_result;
  }
  bool write_resolution_pte(uint16_t pasid, uint64_t address, VmKind kind) override {
    ptes.push_back({pasid, address});
    last_pte_kind = kind;
    return pte_ok;
  }
  bool kfd_process(uint16_t pasid) override { return kfd.count(pasid) != 0; }
  bool test_and_set_faulted(uint16_t pasid) override {
    const bool was = faulted.count(pasid) != 0;
    faulted.insert({pasid, true});
    return was;
  }
  bool debugger_traps(uint16_t) override { return traps; }
  void read_and_clear_fault_status(const FaultHub& hub) override {
    ++status_reads;
    last_hub = hub;
  }
  void clean_queues(uint16_t) override { ++cleans; }
  void report_compute(uint16_t pasid, const KfdMemoryException& e) override { reports.push_back({pasid, e}); }
  uint32_t gpu_id() override { return 0x4242; }

  std::map<uint16_t, VmKind> kinds;
  std::map<uint16_t, bool> kfd, faulted;
  std::vector<uint16_t> cams;
  std::vector<std::pair<uint64_t, FaultSource>> restores;
  std::vector<std::pair<uint16_t, uint64_t>> ptes;
  std::vector<std::pair<uint16_t, KfdMemoryException>> reports;
  VmKind last_pte_kind = VmKind::kNone;
  FaultHub last_hub;
  int wakes = 0, svm_result = 0, status_reads = 0, cleans = 0;
  bool pte_ok = true, traps = false;
};

void test_path_without_cam() {
  FaultPlatform p;
  p.kinds[5] = VmKind::kCompute;
  p.kfd[5] = true;
  AmdCoreFaultPath path(p, fault_path_config(gc(9, 4, 2), IhClients::kSoc15, false, false));
  IvEntry other;
  other.client = 0x14;
  other.source = 181;
  CHECK(path.handle(other, FaultSource::kRing0, 0) == FaultOutcome::kNotAFault);
  // Ring 0: filtered or delegated, never resolved there.
  const IvEntry a = fault_iv(0x100, true, 5, 10000);
  CHECK(path.handle(a, FaultSource::kRing0, 0) == FaultOutcome::kDelegated && p.wakes == 1 && p.restores.empty());
  CHECK(path.handle(fault_iv(0x100, true, 5, 10100), FaultSource::kRing0, 0) == FaultOutcome::kFiltered);
  // The worker resolves it through the SVM restore.
  CHECK(path.drain() == 1 && p.restores.size() == 1 && p.restores[0].first == 0x100000 && p.restores[0].second == FaultSource::kSoftRing);
  CHECK(p.ptes.empty() && p.status_reads == 0);
  // Ring 1 (dGPU): filtered, then resolved in place.
  CHECK(path.handle(fault_iv(0x200, true, 5, 20000), FaultSource::kRing1, 0) == FaultOutcome::kResolved && p.restores.size() == 2);
  CHECK(path.handle(fault_iv(0x200, true, 5, 20001), FaultSource::kRing1, 0) == FaultOutcome::kFiltered);
  // The SVM restore fails: the no-retry PTE is written.
  p.svm_result = kEacces;
  CHECK(path.handle(fault_iv(0x300, true, 5, 30000), FaultSource::kRing1, 0) == FaultOutcome::kResolved);
  CHECK(p.ptes.size() == 1 && p.ptes[0].second == 0x300000 && p.last_pte_kind == VmKind::kCompute);
  // The PTE cannot be written either: reported (GPR cleaner on 9.4.2, then the compute side).
  p.pte_ok = false;
  IvEntry b = fault_iv(0x400, true, 5, 40000);
  b.ring_id = 0x28;
  CHECK(path.handle(b, FaultSource::kRing1, 0) == FaultOutcome::kReported);
  CHECK(p.status_reads == 1 && !p.last_hub.mmhub && p.cleans == 1 && p.reports.size() == 1);
  CHECK(p.reports[0].first == 5 && p.reports[0].second.va == 0x400000 && p.reports[0].second.not_present == 1 && p.reports[0].second.read_only == 1);
  CHECK(p.reports[0].second.gpu_id == 0x4242);
  // The fast path: a later fault of the same process is dropped...
  CHECK(path.handle(fault_iv(0x500, true, 5, 50000), FaultSource::kRing1, 0) == FaultOutcome::kDropped && p.status_reads == 1);
  // ...unless a debugger enabled traps; and ring-0 non-retry faults are not on the fast path.
  p.traps = true;
  CHECK(path.handle(fault_iv(0x600, true, 5, 60000), FaultSource::kRing1, 0) == FaultOutcome::kReported && p.status_reads == 2);
  p.traps = false;
  CHECK(path.handle(fault_iv(0x700, false, 5, 70000), FaultSource::kRing0, 0) == FaultOutcome::kReported && p.status_reads == 3);
  // A graphics VM gets the resolution PTE directly; no VM: reported, not to the compute side.
  p.pte_ok = true;
  p.kinds[6] = VmKind::kGraphics;
  CHECK(path.handle(fault_iv(0x800, true, 6, 80000), FaultSource::kRing1, 0) == FaultOutcome::kResolved && p.last_pte_kind == VmKind::kGraphics);
  const size_t reports = p.reports.size();
  CHECK(path.handle(fault_iv(0x900, true, 7, 90000), FaultSource::kRing1, 0) == FaultOutcome::kReported && p.reports.size() == reports);
  // MMHUB faults read the MMHUB status.
  CHECK(path.handle(fault_iv(0xA00, false, 7, 91000, kVmc1Client), FaultSource::kRing0, 0) == FaultOutcome::kReported);
  CHECK(p.last_hub.mmhub && p.last_hub.instance == 1);
  // A full soft ring: the fault is dropped and counted.
  for (uint32_t i = 0; i < AmdCoreSoftIhRing::kEntries; ++i) CHECK(path.soft_ring().push(a));
  CHECK(path.handle(fault_iv(0xB00, true, 5, 100000), FaultSource::kRing0, 0) == FaultOutcome::kFiltered && path.overflows() == 1);
  CHECK(p.cams.empty());
}

void test_path_with_cam() {
  FaultPlatform p;
  p.kinds[5] = VmKind::kCompute;
  p.kfd[5] = true;
  AmdCoreFaultPath path(p, fault_path_config(gc(11, 0, 0), IhClients::kSoc21, true, false));
  // Ring 0 delegates without filtering; the worker resolves and writes the CAM index.
  CHECK(path.handle(fault_iv(0x100, true, 5, 10, kUtcl2Client, 0x155), FaultSource::kRing0, 0) == FaultOutcome::kDelegated);
  CHECK(path.handle(fault_iv(0x100, true, 5, 11, kUtcl2Client, 0x155), FaultSource::kRing0, 0) == FaultOutcome::kDelegated);
  CHECK(path.drain() == 2 && p.cams == std::vector<uint16_t>({0x155, 0x155}) && p.restores.size() == 2);
  // Not consumed: the CAM index is written whatever the result, then the fault is reported (GC 11 reports every fault).
  p.svm_result = kEperm;
  p.pte_ok = false;
  CHECK(path.handle(fault_iv(0x200, true, 5, 20, kUtcl2Client, 0x3FF), FaultSource::kRing1, 0) == FaultOutcome::kReported);
  CHECK(path.handle(fault_iv(0x201, true, 5, 21, kUtcl2Client, 0x001), FaultSource::kRing1, 0) == FaultOutcome::kReported);
  CHECK(p.cams.size() == 4 && p.cams[2] == 0x3FF && p.cams[3] == 0x001 && p.reports.size() == 2 && p.cleans == 0);
  // The module option keeps faults away from the compute side.
  FaultPlatform q;
  q.kfd[5] = true;
  AmdCoreFaultPath quiet(q, fault_path_config(gc(11, 0, 0), IhClients::kSoc21, true, true));
  CHECK(quiet.handle(fault_iv(0x300, false, 5, 30), FaultSource::kRing0, 0) == FaultOutcome::kReported && q.status_reads == 1 && q.reports.empty());
  // A full soft ring with a CAM: the index is written so the hardware raises the fault again.
  for (uint32_t i = 0; i < AmdCoreSoftIhRing::kEntries; ++i) CHECK(path.soft_ring().push(IvEntry()));
  CHECK(path.handle(fault_iv(0x400, true, 5, 40, kUtcl2Client, 0x77), FaultSource::kRing0, 0) == FaultOutcome::kFiltered && p.cams.back() == 0x77);
  // Ill-formed entries in the soft ring are skipped by the classification.
  CHECK(path.drain() == AmdCoreSoftIhRing::kEntries);
}

// --- the SVM restore --------------------------------------------------------------------------------------------------------------------

struct Svm final : ISvmPlatform {
  bool process_exists(uint16_t) override { return exists; }
  bool draining(uint16_t) override { return drain; }
  uint64_t checkpoint_timestamp(uint16_t) override { return checkpoint; }
  bool find_range(uint16_t, uint64_t page, SvmRangeInfo* r) override {
    if (!has_range || page < range.first_page || page > range.last_page) return false;
    *r = range;
    return true;
  }
  int create_unregistered_range(uint16_t, uint64_t page, SvmRangeInfo* r) override {
    log.push_back("create");
    if (create_error != 0) return create_error;
    SvmRangeInfo made;
    made.id = 99;
    made.first_page = page & ~0xFFull;
    made.last_page = made.first_page + 0xFF;
    made.access = true;
    *r = made;
    return 0;
  }
  bool cpu_mapping(uint16_t, uint64_t, SvmCpuMapping* m) override {
    *m = mapping;
    return has_mapping;
  }
  bool apu_prefers_gtt() override { return apu; }
  uint32_t gpu_id() override { return 10; }
  bool same_hive(uint32_t a, uint32_t b) override { return (a == 10 || a == 11) && (b == 10 || b == 11); }
  int migrate_to_vram(uint64_t r, uint64_t first, uint64_t last, uint32_t gpu) override {
    log.push_back("vram " + std::to_string(r) + " " + std::to_string(first) + "-" + std::to_string(last) + " " + std::to_string(gpu));
    return vram_error;
  }
  int migrate_to_system(uint64_t, uint64_t first, uint64_t last) override {
    log.push_back("system " + std::to_string(first) + "-" + std::to_string(last));
    return system_error;
  }
  int validate_and_map(uint64_t, uint64_t first, uint64_t last, uint32_t location) override {
    log.push_back("map " + std::to_string(first) + "-" + std::to_string(last) + " @" + std::to_string(location));
    return map_error;
  }
  void smi(SmiEvent e, uint16_t, uint64_t, uint32_t, uint32_t, bool) override { events.push_back(e); }
  void expire_fault(uint64_t address, uint16_t) override { expired.push_back(address); }
  uint64_t now_us() override { return now; }

  bool exists = true, drain = false, has_range = true, has_mapping = true, apu = false;
  uint64_t checkpoint = 0, now = 1'000'000;
  SvmRangeInfo range;
  SvmCpuMapping mapping{true, true};
  int create_error = 0, vram_error = 0, system_error = 0, map_error = 0;
  std::vector<std::string> log;
  std::vector<SmiEvent> events;
  std::vector<uint64_t> expired;
};

SvmRangeInfo range(uint64_t first, uint64_t last) {
  SvmRangeInfo r;
  r.id = 7;
  r.first_page = first;
  r.last_page = last;
  return r;
}

void test_svm_location_and_block() {
  Svm s;
  SvmRangeInfo r = range(0, 0x1000);
  CHECK(svm_best_location(r, 10, true, s).value() == kSvmLocationSystem);   // an APU that prefers GTT
  r.preferred = 10;
  CHECK(svm_best_location(r, 10, false, s).value() == 10);
  r.preferred = kSvmLocationSystem;
  CHECK(svm_best_location(r, 10, false, s).value() == kSvmLocationSystem);
  r.preferred = 11;   // in the hive
  CHECK(svm_best_location(r, 10, false, s).value() == 11);
  r.preferred = 20;   // outside the hive: the attributes decide
  CHECK(!svm_best_location(r, 10, false, s).has_value());
  r.access = true;
  CHECK(svm_best_location(r, 10, false, s).value() == 10);
  r.access = false;
  r.access_in_place = true;
  r.actual = kSvmLocationSystem;
  CHECK(svm_best_location(r, 10, false, s).value() == kSvmLocationSystem);
  r.actual = 11;
  CHECK(svm_best_location(r, 10, false, s).value() == 11);
  r.actual = 30;
  CHECK(svm_best_location(r, 10, false, s).value() == kSvmLocationSystem);

  uint64_t first = 0, last = 0;
  svm_fault_block(range(0, 0x1000), 0x345, &first, &last);
  CHECK(first == 0x200 && last == 0x3FF);
  svm_fault_block(range(0x250, 0x300), 0x2F0, &first, &last);
  CHECK(first == 0x250 && last == 0x300);
  SvmRangeInfo small = range(0, 0xFFFF);
  small.granularity = 0;
  svm_fault_block(small, 0x1234, &first, &last);
  CHECK(first == 0x1234 && last == 0x1234);
}

void test_svm_restore() {
  {
    // The usual case: the range has ACCESS for this GPU, its pages are in system memory: the 2 MiB block goes to VRAM and is mapped.
    Svm s;
    s.range = range(0x100, 0x1FFF);
    s.range.access = true;
    AmdCoreSvmRestore r(s);
    CHECK(r.restore(3, 0x345678, 500, true) == 0);
    CHECK(s.log == std::vector<std::string>({"vram 7 512-1023 10", "map 512-1023 @10"}));
    CHECK(s.events == std::vector<SmiEvent>({SmiEvent::kPageFaultStart, SmiEvent::kMigrateStart, SmiEvent::kMigrateEnd, SmiEvent::kPageFaultEnd}));
  }
  {
    // VRAM migration fails: the pages stay in system memory and are mapped there.
    Svm s;
    s.range = range(0, 0x1FFF);
    s.range.access = true;
    s.vram_error = kEnomem;
    AmdCoreSvmRestore r(s);
    CHECK(r.restore(3, 0x1000, 500, false) == 0 && s.log.back() == "map 0-511 @0" && s.log.size() == 2);
    // ...and back from another GPU's VRAM (outside the hive, ACCESS_IN_PLACE) to system memory.
    Svm t;
    t.range = range(0, 0x1FFF);
    t.range.access_in_place = true;
    t.range.actual = 30;
    AmdCoreSvmRestore rt(t);
    CHECK(rt.restore(3, 0x1000, 500, false) == 0 && t.log == std::vector<std::string>({"system 0-511", "map 0-511 @0"}));
  }
  {
    // Already where it should be: only mapped.
    Svm s;
    s.range = range(0, 0x1FFF);
    s.range.preferred = 10;
    s.range.actual = 10;
    AmdCoreSvmRestore r(s);
    CHECK(r.restore(3, 0x1000, 500, false) == 0 && s.log == std::vector<std::string>({"map 0-511 @10"}));
  }
  {
    // Step 1: no process, draining, or not after the checkpoint: dropped as handled, nothing done.
    for (int which = 0; which < 3; ++which) {
      Svm s;
      s.range = range(0, 0x1FFF);
      s.range.access = true;
      if (which == 0) s.exists = false;
      if (which == 1) s.drain = true;
      if (which == 2) s.checkpoint = 500;
      AmdCoreSvmRestore r(s);
      CHECK(r.restore(3, 0x1000, 500, false) == 0 && s.log.empty() && s.events.empty());
    }
    Svm s;
    s.range = range(0, 0x1FFF);
    s.range.access = true;
    s.checkpoint = 499;
    AmdCoreSvmRestore r(s);
    CHECK(r.restore(3, 0x1000, 500, false) == 0 && !s.log.empty());
  }
  {
    // Step 2: no range: an unregistered one around the CPU mapping; its creation can fail.
    Svm s;
    s.has_range = false;
    AmdCoreSvmRestore r(s);
    CHECK(r.restore(3, 0x123000, 500, false) == 0 && s.log[0] == "create" && s.log.back() == "map 256-511 @10");
    s.log.clear();
    s.create_error = kEfault;
    CHECK(r.restore(3, 0x123000, 500, false) == kEfault && s.log.size() == 1);
  }
  {
    // Step 3: skip recovery expires the filter entry; validated less than 2 ms ago is a duplicate.
    Svm s;
    s.range = range(0, 0x1FFF);
    s.range.access = true;
    s.range.skip_recovery = true;
    AmdCoreSvmRestore r(s);
    CHECK(r.restore(3, 0x1000, 500, false) == 0 && s.expired == std::vector<uint64_t>({0x1000}) && s.log.empty());
    s.range.skip_recovery = false;
    s.range.validated_us = s.now - 1999;
    CHECK(r.restore(3, 0x1000, 500, false) == 0 && s.log.empty());
    s.range.validated_us = s.now - 2000;
    CHECK(r.restore(3, 0x1000, 500, false) == 0 && !s.log.empty());
  }
  {
    // Step 4: the CPU mapping is gone (stale, dropped) or forbids the access (EPERM).
    Svm s;
    s.range = range(0, 0x1FFF);
    s.range.access = true;
    s.has_mapping = false;
    AmdCoreSvmRestore r(s);
    CHECK(r.restore(3, 0x1000, 500, true) == 0 && s.log.empty());
    s.has_mapping = true;
    s.mapping = SvmCpuMapping{true, false};
    CHECK(r.restore(3, 0x1000, 500, true) == kEperm && r.restore(3, 0x1000, 500, false) == 0);
    s.mapping = SvmCpuMapping{false, true};
    CHECK(r.restore(3, 0x1000, 500, false) == kEperm);
  }
  {
    // Step 5 refuses; step 6 fails with EAGAIN (the filter entry expires); a mapping error is passed up.
    Svm s;
    s.range = range(0, 0x1FFF);
    AmdCoreSvmRestore r(s);
    CHECK(r.restore(3, 0x1000, 500, false) == kEacces && s.log.empty());
    s.range.access = true;
    s.vram_error = kEagain;
    CHECK(r.restore(3, 0x1000, 500, false) == kEagain && s.expired == std::vector<uint64_t>({0x1000}) && s.log.size() == 1);
    s.vram_error = 0;
    s.map_error = kEagain;
    CHECK(r.restore(3, 0x2000, 500, false) == kEagain && s.expired.size() == 2);
    s.map_error = kEnomem;
    CHECK(r.restore(3, 0x2000, 500, false) == kEnomem && s.expired.size() == 2);
    s.range.actual = 30;
    s.range.access = false;
    s.range.access_in_place = true;
    s.map_error = 0;
    s.system_error = kEfault;
    CHECK(r.restore(3, 0x2000, 500, false) == kEfault && s.log.back() == "system 0-511");
  }
}

}  // namespace

int main() {
  test_soft_ring();
  test_filter();
  test_hub_and_exception();
  test_path_without_cam();
  test_path_with_cam();
  test_svm_location_and_block();
  test_svm_restore();
  if (g_failed) {
    printf("AmdCoreFaultPathTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdCoreFaultPathTest: all passed\n");
  return 0;
}
