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

// Host test of the GFX9 VM fault path (docs/Hardware/AMD/Vega.md 9.7, 14.1, 18 step 13; the order of AmdgpuCore.md 9.12) against the
// register BAR model (the hubs' fault status and control registers) and a doorbell model, with a model of the VM owner:
//   - Vega 20 (the retry CAM of the Vega 20 IH): a ring-0 retry fault is copied to the soft ring and resolved by drain() (compute VM:
//     SVM restore), then the CAM index (src_data[2] & 0x3FF) is written to doorbell dword (ih + 3) << 1; a ring-1 retry fault is
//     resolved where it is read; an unresolved one is reported (GFXHUB status with the dummy read, cleared) and the CAM still written;
//     a graphics VM gets the resolution PTE;
//   - Vega 10 (no CAM): the filter drops the same fault within 5000 ticks and a stale one, lets it through after expire() (queued and
//     applied on the next entry, at the IH's last written timestamp: no IH here, so expire() does nothing) and after the window;
//   - non-retry faults: the hub the client names (UTCL2 GFXHUB, VMC MMHUB0, Arcturus VMC1 MMHUB1), the report to the compute side with
//     the KFD exception data, the fast path (a process's later faults from ring 1 / the soft ring dropped unless traps are on);
//   - no owner: nothing resolved, every fault reported; entries that are not faults are refused; a lost device counts a status error;
//   - two threads: the IH thread delegating while the worker drains, every fault resolved once.
#include <stdio.h>
#include <atomic>
#include <thread>
#include <vector>
#include "FakeAmdGfx9Gpu.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Faults.hpp"
#include "RegisterModel.hpp"

using namespace hardware::amd_gfx9;
using amdgfx9test::FakeAmdGfx9Gpu;
namespace core = hardware::amd_core;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

class FakeOwner final : public IAmdGfx9VmOwner {
 public:
  core::VmKind vm_kind(uint16_t pasid) override { return pasid == compute_pasid ? core::VmKind::kCompute : pasid == gfx_pasid ? core::VmKind::kGraphics : core::VmKind::kNone; }
  int svm_restore(const core::VmFault& fault, const core::IvEntry&, core::FaultSource source) override {
    ++restores;
    last_restore_address = fault.address;
    last_source = source;
    return restore_result;
  }
  bool write_resolution_pte(uint16_t pasid, uint64_t address, core::VmKind kind) override {
    ++ptes;
    last_pte_pasid = pasid;
    last_pte_address = address;
    last_pte_kind = kind;
    return pte_result;
  }
  bool kfd_process(uint16_t pasid) override { return pasid == compute_pasid; }
  bool test_and_set_faulted(uint16_t) override {
    const bool was = faulted;
    faulted = true;
    return was;
  }
  bool debugger_traps(uint16_t) override { return traps; }
  void clean_queues(uint16_t) override { ++cleans; }
  void report_compute(uint16_t pasid, const core::KfdMemoryException& e) override {
    ++reports;
    last_report_pasid = pasid;
    last_exception = e;
  }

  uint16_t compute_pasid = 0x42, gfx_pasid = 0x43;
  int restore_result = 0;
  bool pte_result = true;
  bool faulted = false, traps = false;
  std::atomic<uint32_t> restores{0};
  uint32_t ptes = 0, cleans = 0, reports = 0;
  uint64_t last_restore_address = 0, last_pte_address = 0;
  uint16_t last_pte_pasid = 0, last_report_pasid = 0;
  core::VmKind last_pte_kind = core::VmKind::kNone;
  core::FaultSource last_source = core::FaultSource::kRing0;
  core::KfdMemoryException last_exception{};
};

struct Rig {
  explicit Rig(Chip c, bool with_owner = true)
      : chip(c),
        mmio(gpu.bar, time),
        gmc(mmio, c, 0, bases(c), false),
        doorbells("doorbells", 0x2000),
        faults(c, gmc, &doorbells, config(), with_owner ? &owner : nullptr) {}

  static FaultsConfig config() {
    FaultsConfig f;
    f.ih_doorbell_index = 0x178;   // 4.3 (Vega 20 layout)
    f.gpu_id = 0x1234;
    return f;
  }
  uint64_t hub_byte(HubId id, hardware::amd_core::reg::Reg r) const {
    const Bases b = bases(chip);
    const uint32_t* base = id == HubId::kGfx ? b.gc : b.mmhub;
    const uint32_t stride = id == HubId::kMm1 ? 0x3000 : 0;
    return 4ull * (uint64_t{base[r.segment]} + r.offset + stride);
  }
  // CAM doorbell writes: the values written to dword (ih + 3) << 1.
  std::vector<uint64_t> cam_writes() {
    std::vector<uint64_t> out;
    const uint64_t at = 4ull * ih_retry_cam_doorbell_dword(0x178);
    for (const auto& w : doorbells.writes()) {
      if (w.offset == at) out.push_back(w.value);
    }
    return out;
  }

  Chip chip;
  FakeAmdGfx9Gpu gpu;
  drivertest::FakeDriverTime time;
  core::AmdCoreMmio mmio;
  AmdGfx9Gmc gmc;
  drivertest::RegisterModel doorbells;
  FakeOwner owner;
  AmdGfx9Faults faults;
};

// A VM fault IV (9.7): client, the page and the access bits of src_data[1], the CAM entry in src_data[2].
core::IvEntry fault_iv(uint8_t client, uint64_t address, bool retry, bool write, uint16_t pasid, uint16_t cam, uint64_t timestamp) {
  core::IvEntry iv;
  iv.client = client;
  iv.source = 0;
  iv.pasid = pasid;
  iv.vmid = 3;
  iv.timestamp = timestamp;
  iv.data[0] = static_cast<uint32_t>(address >> 12);
  iv.data[1] = static_cast<uint32_t>((address >> 44) & 0xF) | (retry ? 0x80u : 0u) | (write ? 0x20u : 0x40u);
  iv.data[2] = cam;
  return iv;
}

constexpr uint64_t kAddress = 0x0000123456789000ull;

void test_vega20_cam_ring0_delegates_and_drain_resolves() {
  Rig rig(Chip::kVega20);
  CHECK(rig.faults.retry_cam());
  const core::IvEntry iv = fault_iv(kClientUtcl2, kAddress, true, true, rig.owner.compute_pasid, 0x1A5 | 0xC00, 100);
  CHECK(rig.faults.fault_entry(iv, 0, 0));
  CHECK_EQ(rig.faults.soft_ring_entries(), 1);
  CHECK_EQ(rig.owner.restores.load(), 0);   // ring 0 never resolves
  CHECK(rig.cam_writes().empty());
  CHECK_EQ(rig.faults.counts().delegated, 1);
  CHECK_EQ(rig.faults.drain(), 1);
  CHECK_EQ(rig.owner.restores.load(), 1);
  CHECK_EQ(rig.owner.last_restore_address, kAddress);
  CHECK(rig.owner.last_source == core::FaultSource::kSoftRing);
  const auto cam = rig.cam_writes();
  CHECK_EQ(cam.size(), 1);
  if (!cam.empty()) CHECK_EQ(cam[0], 0x1A5);   // src_data[2] & 0x3FF
  CHECK_EQ(rig.faults.counts().resolved, 1);
  CHECK_EQ(rig.faults.counts().cam_writes, 1);
  CHECK(!rig.faults.last_fault().valid);   // nothing reported
}

void test_vega20_cam_ring1_resolves_in_place() {
  Rig rig(Chip::kVega20);
  // Ring 1: resolved where it is read, CAM written; a failed SVM restore gets the no-retry resolution PTE.
  rig.owner.restore_result = core::fault_err::kEfault;
  CHECK(rig.faults.fault_entry(fault_iv(kClientUtcl2, kAddress, true, false, rig.owner.compute_pasid, 7, 100), 1, 0));
  CHECK_EQ(rig.owner.restores.load(), 1);
  CHECK_EQ(rig.owner.ptes, 1);
  CHECK(rig.owner.last_pte_kind == core::VmKind::kCompute);
  CHECK_EQ(rig.owner.last_pte_address, kAddress);
  CHECK_EQ(rig.cam_writes().size(), 1);
  CHECK_EQ(rig.faults.counts().resolved, 1);
  // A graphics VM: the resolution PTE without an SVM restore.
  CHECK(rig.faults.fault_entry(fault_iv(kClientUtcl2, kAddress, true, false, rig.owner.gfx_pasid, 8, 101), 1, 0));
  CHECK_EQ(rig.owner.restores.load(), 1);
  CHECK_EQ(rig.owner.ptes, 2);
  CHECK(rig.owner.last_pte_kind == core::VmKind::kGraphics);
  CHECK_EQ(rig.cam_writes().size(), 2);
  // An unknown PASID is not resolved: reported (GFXHUB status read with its dummy read, then cleared), the CAM still written.
  const hub::Layout* G = hub_layout(Chip::kVega20, HubId::kGfx);
  CHECK(G != nullptr);
  if (G == nullptr) return;
  const uint32_t raw = (1u << 18) | (0x1Bu << 9) | (3u << 20);
  rig.gpu.bar.poke(rig.hub_byte(HubId::kGfx, G->fault_status), raw);
  CHECK(rig.faults.fault_entry(fault_iv(kClientUtcl2, kAddress, true, false, 0x99, 9, 102), 1, 0));
  CHECK_EQ(rig.cam_writes().size(), 3);
  CHECK_EQ(rig.faults.counts().reported, 1);
  CHECK_EQ(rig.gpu.bar.read_count(rig.hub_byte(HubId::kGfx, G->fault_status)), 2);   // the dummy read first (GC 9.4.0)
  CHECK_EQ(rig.gpu.bar.peek(rig.hub_byte(HubId::kGfx, G->fault_cntl)) & 1, 1);        // cleared
  const LastFault last = rig.faults.last_fault();
  CHECK(last.valid && last.hub == HubId::kGfx);
  CHECK_EQ(last.status.cid, 0x1B);
  CHECK_EQ(last.status.vmid, 3);
  CHECK(last.status.write);
  CHECK_EQ(rig.owner.reports, 0);   // not a KFD process
}

void test_vega10_filter_and_expire() {
  Rig rig(Chip::kVega10);
  CHECK(!rig.faults.retry_cam());
  const uint16_t p = rig.owner.compute_pasid;
  // Ring 1 entries (where Vega 10's retry faults arrive): filtered, then resolved in place.
  CHECK(rig.faults.fault_entry(fault_iv(kClientUtcl2, kAddress, true, false, p, 0, 10000), 1, 0));
  CHECK_EQ(rig.faults.counts().resolved, 1);
  // The same address within 5000 ticks: dropped.
  CHECK(rig.faults.fault_entry(fault_iv(kClientUtcl2, kAddress, true, false, p, 0, 12000), 1, 0));
  CHECK_EQ(rig.faults.counts().filtered, 1);
  CHECK_EQ(rig.owner.restores.load(), 1);
  // Older than what the ring already processed: stale.
  CHECK(rig.faults.fault_entry(fault_iv(kClientUtcl2, kAddress + 0x1000, true, false, p, 0, 9000), 1, 9500));
  CHECK_EQ(rig.faults.counts().filtered, 2);
  // Another PASID at the same address is another key.
  rig.owner.compute_pasid = 0x44;
  CHECK(rig.faults.fault_entry(fault_iv(kClientUtcl2, kAddress, true, false, 0x44, 0, 12100), 1, 0));
  CHECK_EQ(rig.faults.counts().resolved, 2);
  rig.owner.compute_pasid = p;
  // After the window it passes again.
  CHECK(rig.faults.fault_entry(fault_iv(kClientUtcl2, kAddress, true, false, p, 0, 16000), 1, 0));
  CHECK_EQ(rig.faults.counts().resolved, 3);
  // No retry CAM: no doorbell write ever.
  CHECK(rig.cam_writes().empty());
  CHECK(rig.doorbells.writes().empty());
  // expire() without an IH has no timestamp to expire at: nothing queued, the fault stays filtered.
  rig.faults.expire(kAddress, p);
  CHECK(rig.faults.fault_entry(fault_iv(kClientUtcl2, kAddress, true, false, p, 0, 16100), 1, 0));
  CHECK_EQ(rig.faults.counts().filtered, 3);
  // A ring-0 retry fault is filtered first, then delegated.
  CHECK(rig.faults.fault_entry(fault_iv(kClientUtcl2, kAddress + 0x2000, true, false, p, 0, 16200), 0, 0));
  CHECK_EQ(rig.faults.counts().delegated, 1);
  CHECK_EQ(rig.faults.drain(), 1);
  CHECK_EQ(rig.faults.counts().resolved, 4);
}

void test_hub_per_client_and_report() {
  // Arcturus: VMC1 is MMHUB1 (+0x3000 dwords), VMC MMHUB0, UTCL2 GFXHUB.
  Rig rig(Chip::kArcturus);
  const hub::Layout* M = hub_layout(Chip::kArcturus, HubId::kMm0);
  CHECK(M != nullptr);
  if (M == nullptr) return;
  rig.gpu.bar.poke(rig.hub_byte(HubId::kMm1, M->fault_status), (5u << 20));
  CHECK(rig.faults.fault_entry(fault_iv(kClientVmc1, kAddress, false, true, rig.owner.compute_pasid, 0, 50), 0, 0));
  LastFault last = rig.faults.last_fault();
  CHECK(last.valid && last.hub == HubId::kMm1);
  CHECK_EQ(last.status.vmid, 5);
  CHECK_EQ(rig.gpu.bar.peek(rig.hub_byte(HubId::kMm1, M->fault_cntl)) & 1, 1);
  CHECK_EQ(rig.gpu.bar.peek(rig.hub_byte(HubId::kMm0, M->fault_cntl)) & 1, 0);
  // The KFD report: VA = page << 12, the GPU ID, ReadOnly for a write.
  CHECK_EQ(rig.owner.reports, 1);
  CHECK_EQ(rig.owner.last_report_pasid, rig.owner.compute_pasid);
  CHECK_EQ(rig.owner.last_exception.va, kAddress);
  CHECK_EQ(rig.owner.last_exception.gpu_id, 0x1234);
  CHECK_EQ(rig.owner.cleans, 0);   // the GPR cleaner is GC 9.4.2 and later
  rig.gpu.bar.poke(rig.hub_byte(HubId::kMm0, M->fault_status), (6u << 20));
  CHECK(rig.faults.fault_entry(fault_iv(kClientVmc, kAddress, false, false, 0x77, 0, 51), 0, 0));
  last = rig.faults.last_fault();
  CHECK(last.hub == HubId::kMm0);
  CHECK_EQ(last.status.vmid, 6);
  CHECK_EQ(rig.owner.reports, 1);   // not a KFD process: status only
  // Vega 10 has no MMHUB1: a VMC1 entry is not a fault of this chip's hubs (the status cannot be read).
  Rig v10(Chip::kVega10);
  (void)v10.faults.fault_entry(fault_iv(kClientVmc1, kAddress, false, false, 0x77, 0, 52), 0, 0);
  CHECK(!v10.faults.last_fault().valid);
}

void test_fast_path() {
  Rig rig(Chip::kVega10);
  const uint16_t p = rig.owner.compute_pasid;
  rig.owner.restore_result = core::fault_err::kEfault;
  rig.owner.pte_result = false;   // the resolution cannot be written either: reported
  CHECK(rig.faults.fault_entry(fault_iv(kClientUtcl2, kAddress, true, false, p, 0, 100), 1, 0));
  CHECK_EQ(rig.faults.counts().reported, 1);
  CHECK_EQ(rig.owner.reports, 1);
  // The next fault of the same process from ring 1 is dropped (it already faulted)...
  CHECK(rig.faults.fault_entry(fault_iv(kClientUtcl2, kAddress + 0x10000, true, false, p, 0, 200), 1, 0));
  CHECK_EQ(rig.faults.counts().dropped, 1);
  CHECK_EQ(rig.owner.reports, 1);
  // ...unless a debugger has traps on it.
  rig.owner.traps = true;
  CHECK(rig.faults.fault_entry(fault_iv(kClientUtcl2, kAddress + 0x20000, true, false, p, 0, 300), 1, 0));
  CHECK_EQ(rig.owner.reports, 2);
  // A non-retry fault from ring 0 is always reported.
  rig.owner.traps = false;
  CHECK(rig.faults.fault_entry(fault_iv(kClientUtcl2, kAddress, false, false, p, 0, 400), 0, 0));
  CHECK_EQ(rig.owner.reports, 3);
}

void test_no_owner_and_refusals() {
  Rig rig(Chip::kVega20, false);
  // Not a fault: the IH passes it to the table.
  core::IvEntry other;
  other.client = 0x14;   // GRBM_CP
  other.source = 181;
  CHECK(!rig.faults.fault_entry(other, 0, 0));
  core::IvEntry wrong_source = fault_iv(kClientUtcl2, kAddress, false, false, 1, 0, 1);
  wrong_source.source = 2;
  CHECK(!rig.faults.fault_entry(wrong_source, 0, 0));
  // Without an owner no VM is known: a retry fault is reported, its CAM index still written.
  CHECK(rig.faults.fault_entry(fault_iv(kClientUtcl2, kAddress, true, false, 1, 3, 10), 1, 0));
  CHECK_EQ(rig.faults.counts().reported, 1);
  CHECK_EQ(rig.faults.counts().resolved, 0);
  CHECK_EQ(rig.cam_writes().size(), 1);
  // A lost device: the status read fails and is counted; nothing recorded.
  Rig dead(Chip::kVega20, false);
  dead.gpu.bar.set_dead(true);
  CHECK(dead.faults.fault_entry(fault_iv(kClientUtcl2, kAddress, false, false, 1, 0, 10), 0, 0));
  CHECK_EQ(dead.faults.counts().status_errors, 1);
  CHECK(!dead.faults.last_fault().valid);
  // No doorbell BAR: the CAM write is skipped, not faked.
  Rig nodb(Chip::kVega20);
  AmdGfx9Faults without(Chip::kVega20, nodb.gmc, nullptr, Rig::config(), &nodb.owner);
  CHECK(without.fault_entry(fault_iv(kClientUtcl2, kAddress, true, false, nodb.owner.compute_pasid, 3, 10), 1, 0));
  CHECK_EQ(without.counts().cam_writes, 0);
  CHECK_EQ(without.counts().resolved, 1);
}

void test_threads_delegate_and_drain() {
  Rig rig(Chip::kVega20);
  constexpr uint32_t kFaults = 2000;
  std::atomic<bool> done{false};
  std::atomic<uint32_t> drained{0};
  std::thread worker([&] {
    while (!done.load() || rig.faults.soft_ring_entries() != 0) drained += rig.faults.drain();
  });
  uint32_t delegated = 0;
  for (uint32_t i = 0; i < kFaults; ++i) {
    const core::IvEntry iv = fault_iv(kClientUtcl2, kAddress + (uint64_t{i} << 12), true, false, rig.owner.compute_pasid, i & 0x3FF, 100 + i);
    if (rig.faults.fault_entry(iv, 0, 0)) ++delegated;
    while (rig.faults.soft_ring_entries() > 400) std::this_thread::yield();   // the worker keeps up
  }
  done = true;
  worker.join();
  CHECK_EQ(delegated, kFaults);
  CHECK_EQ(rig.faults.counts().delegated + rig.faults.counts().filtered, kFaults);
  CHECK_EQ(drained.load(), rig.faults.counts().delegated);
  CHECK_EQ(rig.owner.restores.load(), rig.faults.counts().delegated);
  CHECK_EQ(rig.faults.counts().cam_writes, kFaults);   // every delegated fault was resolved, every dropped one released
}

}  // namespace

int main() {
  test_vega20_cam_ring0_delegates_and_drain_resolves();
  test_vega20_cam_ring1_resolves_in_place();
  test_vega10_filter_and_expire();
  test_hub_per_client_and_report();
  test_fast_path();
  test_no_owner_and_refusals();
  test_threads_delegate_and_drain();
  if (g_failed == 0) printf("AmdGfx9FaultsTest: all passed\n");
  return g_failed == 0 ? 0 : 1;
}
