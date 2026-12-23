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

// The Radeon GEM buffer requests (RadeonKmsCore/AmdRadeonGem) against docs/Hardware/AMD/RadeonKmsCore.md section 17 and the Uapi
// companion's layouts: GEM_INFO; GEM_CREATE's size and alignment rounding, size limit, VRAM-to-GTT retry, flag masking and lockup
// handling; GEM_USERPTR's checks and call order; GEM_MMAP; GEM_SET_DOMAIN and GEM_WAIT_IDLE with their waits, time-outs and signals;
// GEM_BUSY; the tiling requests with the Evergreen field checks; GEM_OP; the requests without a function; handles (lowest free from 1,
// per client, closing, a client going away with many handles); allocation failure; and eight threads creating, using and closing
// buffers while another closes a handle under a running wait.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonGem.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonUapi.hpp"

using namespace hardware;
using namespace hardware::amd_radeon;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

class FakeBackend final : public IAmdRadeonGemBackend {
 public:
  GemMemoryState state{1ull << 30, 16ull << 20, 2ull << 30, 256ull << 20, 32ull << 20};
  std::vector<int32_t> create_results;    // consumed one per create() (empty: 0)
  int32_t userptr_result = 0, notifier_result = 0, validate_result = 0, reset_result = 0;
  int64_t wait_result = 1;
  bool idle = true, prime = false, has_hdp = true;
  uint32_t current_domain = gem::kDomainVram;
  std::atomic<int> hdp_flushes{0}, resets{0};
  std::atomic<uint64_t> next_backing{100};
  // Blocking waits for the concurrency case.
  bool block_waits = false;
  std::mutex mutex;
  std::condition_variable wake;
  bool released_waiters = false;
  std::atomic<int> waiting{0};

  std::mutex log_mutex;
  std::string log;
  std::vector<uint64_t> live;   // backings not yet released

  void note(const std::string& line) {
    std::lock_guard<std::mutex> guard(log_mutex);
    log += line;
    log += ';';
  }
  std::string take_log() {
    std::lock_guard<std::mutex> guard(log_mutex);
    std::string copy = log;
    log.clear();
    return copy;
  }
  size_t live_count() {
    std::lock_guard<std::mutex> guard(log_mutex);
    return live.size();
  }

  GemMemoryState memory_state() override { return state; }
  int32_t create(uint64_t size, uint64_t alignment, uint32_t domain, uint32_t flags, uint64_t* backing) override {
    int32_t result = 0;
    {
      std::lock_guard<std::mutex> guard(log_mutex);
      if (!create_results.empty()) {
        result = create_results.front();
        create_results.erase(create_results.begin());
      }
    }
    char line[96];
    snprintf(line, sizeof line, "create %llu %llu %u %u", (unsigned long long)size, (unsigned long long)alignment, domain, flags);
    note(line);
    if (result != 0) return result;
    *backing = next_backing++;
    std::lock_guard<std::mutex> guard(log_mutex);
    live.push_back(*backing);
    return 0;
  }
  int32_t set_userptr(uint64_t, uint64_t address, uint32_t flags) override {
    char line[64];
    snprintf(line, sizeof line, "userptr %llx %u", (unsigned long long)address, flags);
    note(line);
    return userptr_result;
  }
  int32_t register_notifier(uint64_t, uint64_t) override { note("notifier"); return notifier_result; }
  int32_t validate(uint64_t, uint32_t domain) override { note("validate " + std::to_string(domain)); return validate_result; }
  void release(uint64_t backing) override {
    note("release " + std::to_string(backing));
    std::lock_guard<std::mutex> guard(log_mutex);
    for (size_t i = 0; i < live.size(); ++i) {
      if (live[i] == backing) {
        live.erase(live.begin() + static_cast<long>(i));
        return;
      }
    }
    printf("FAILED: released %llu twice or never made\n", (unsigned long long)backing);
    ++g_failed;
  }
  uint64_t mmap_offset(uint64_t backing) override { return backing << 20; }
  uint32_t placement(uint64_t) override { return current_domain; }
  int64_t wait(uint64_t, GemFenceUsage usage, uint32_t timeout_ms) override {
    note(std::string(usage == GemFenceUsage::All ? "wait all " : "wait read ") + std::to_string(timeout_ms));
    if (block_waits) {
      ++waiting;
      std::unique_lock<std::mutex> lock(mutex);
      wake.wait(lock, [this] { return released_waiters; });
    }
    return wait_result;
  }
  bool signaled(uint64_t, GemFenceUsage usage) override {
    note(usage == GemFenceUsage::Read ? "signaled read" : "signaled all");
    return idle;
  }
  bool prime_shared(uint64_t) override { return prime; }
  bool hdp_flush() override {
    ++hdp_flushes;
    return has_hdp;
  }
  int32_t gpu_reset() override {
    ++resets;
    note("reset");
    return reset_result;
  }
};

drivertest::DmaArena& arena() {
  static drivertest::DmaArena a(8ull << 20);
  return a;
}

struct Rig {
  explicit Rig(Family family = Family::Cedar, uint32_t flags = flag::kPcie, GemPlatform platform = GemPlatform())
      : gem(arena(), AmdRadeonChip(family, flags, 0x6898), platform, backend) {}
  FakeBackend backend;
  AmdRadeonGem gem;
};

struct Args {
  uint8_t bytes[32] = {};
  ByteView view(uint32_t size) { return ByteView(bytes, size); }
  void set32(uint32_t offset, uint32_t value) { memcpy(bytes + offset, &value, 4); }
  void set64(uint32_t offset, uint64_t value) { memcpy(bytes + offset, &value, 8); }
  uint32_t get32(uint32_t offset) const {
    uint32_t v;
    memcpy(&v, bytes + offset, 4);
    return v;
  }
  uint64_t get64(uint32_t offset) const {
    uint64_t v;
    memcpy(&v, bytes + offset, 8);
    return v;
  }
};

using CreateL = uapi::GemCreateLayout;

int32_t create(AmdRadeonGem& gem, uint64_t client, uint64_t size, uint32_t domain, uint32_t flags = 0, uint64_t alignment = 0,
               uint32_t* handle = nullptr, uint64_t* rounded = nullptr) {
  Args a;
  a.set64(CreateL::kSizeOffset, size);
  a.set64(CreateL::kAlignmentOffset, alignment);
  a.set32(CreateL::kInitialDomainOffset, domain);
  a.set32(CreateL::kFlagsOffset, flags);
  const int32_t r = gem.request(uapi::kDrmRadeonGemCreate, a.view(CreateL::kStructBytes), client);
  if (handle) *handle = a.get32(CreateL::kHandleOffset);
  if (rounded) *rounded = a.get64(CreateL::kSizeOffset);
  return r;
}

void info() {
  Rig rig;
  Args a;
  CHECK(rig.gem.request(uapi::kDrmRadeonGemInfo, a.view(24), 1) == 0);
  CHECK(a.get64(0) == (1ull << 30) - (16ull << 20));            // GTT minus what is pinned in it
  CHECK(a.get64(8) == 2ull << 30);                              // the VRAM manager's size
  CHECK(a.get64(16) == (256ull << 20) - (32ull << 20));         // visible VRAM minus the pinned VRAM
  CHECK(rig.gem.request(uapi::kDrmRadeonGemInfo, a.view(23), 1) == gem::kEINVAL);
}

void creation() {
  Rig rig;
  uint32_t handle = 0;
  uint64_t rounded = 0;
  // The size is rounded to pages and written back; alignment below a page is a page.
  CHECK(create(rig.gem, 7, 5000, gem::kDomainGtt, 0, 16, &handle, &rounded) == 0 && handle == 1 && rounded == 8192);
  CHECK(rig.backend.take_log() == "create 8192 4096 2 0;");
  // Alignments: a page multiple stays, a non-multiple rounds up to pages, a negative int (low 32 bits) is a page.
  CHECK(create(rig.gem, 7, 4096, gem::kDomainGtt, 0, 65536, &handle) == 0 && handle == 2);
  CHECK(create(rig.gem, 7, 4096, gem::kDomainGtt, 0, 5000) == 0);
  CHECK(create(rig.gem, 7, 4096, gem::kDomainGtt, 0, 0xffffffffull) == 0);
  CHECK(create(rig.gem, 7, 4096, gem::kDomainGtt, 0, 0x1'0000'2000ull) == 0);   // only the low 32 bits reach the allocator
  CHECK(rig.backend.take_log() == "create 4096 65536 2 0;create 4096 8192 2 0;create 4096 4096 2 0;create 4096 8192 2 0;");
  // The limit is the unpinned GTT: equal passes, a page more fails before the backend is asked.
  const uint64_t limit = (1ull << 30) - (16ull << 20);
  CHECK(create(rig.gem, 7, limit, gem::kDomainVram) == 0);
  CHECK(create(rig.gem, 7, limit + 1, gem::kDomainVram, 0, 0, nullptr, &rounded) == gem::kENOMEM && rounded == limit + 4096);
  CHECK(create(rig.gem, 7, UINT64_MAX - 100, gem::kDomainVram) == gem::kENOMEM);
  CHECK(rig.backend.take_log() == "create 1056964608 4096 4 0;");
  // VRAM only that does not fit is retried with GTT added; a GTT or VRAM|CPU request is not; nor after a signal.
  rig.backend.create_results = {gem::kENOMEM};
  CHECK(create(rig.gem, 7, 4096, gem::kDomainVram, 0, 0, &handle) == 0);
  CHECK(rig.backend.take_log() == "create 4096 4096 4 0;create 4096 4096 6 0;");
  GemObjectView view;
  CHECK(rig.gem.describe(7, handle, &view) && view.initial_domain == gem::kDomainVram && view.size == 4096 && !view.userptr);
  rig.backend.create_results = {gem::kENOMEM, gem::kENOMEM};
  CHECK(create(rig.gem, 7, 4096, gem::kDomainVram) == gem::kENOMEM);
  rig.backend.create_results = {gem::kENOMEM};
  CHECK(create(rig.gem, 7, 4096, gem::kDomainGtt) == gem::kENOMEM);
  rig.backend.create_results = {gem::kENOMEM};
  CHECK(create(rig.gem, 7, 4096, gem::kDomainVram | gem::kDomainCpu) == gem::kENOMEM);
  rig.backend.create_results = {gem::kERESTARTSYS};
  CHECK(create(rig.gem, 7, 4096, gem::kDomainVram) == gem::kERESTARTSYS);
  CHECK(rig.backend.take_log() == "create 4096 4096 4 0;create 4096 4096 6 0;create 4096 4096 2 0;create 4096 4096 5 0;"
                                  "create 4096 4096 4 0;");
  // Unknown domain bits are not placed but the initial domain keeps the known ones.
  CHECK(create(rig.gem, 7, 4096, 0x18 | gem::kDomainGtt, 0, 0, &handle) == 0);
  CHECK(rig.gem.describe(7, handle, &view) && view.initial_domain == gem::kDomainGtt);
  CHECK(rig.backend.take_log() == "create 4096 4096 2 0;");
  // A locked-up GPU: reset, then -EAGAIN; a failed reset gives its own error.
  rig.backend.create_results = {gem::kEDEADLK, gem::kEDEADLK};
  CHECK(create(rig.gem, 7, 4096, gem::kDomainGtt) == gem::kEAGAIN && rig.backend.resets == 1);
  rig.backend.create_results = {gem::kEDEADLK};
  rig.backend.reset_result = gem::kEINVAL;
  CHECK(create(rig.gem, 7, 4096, gem::kDomainGtt) == gem::kEINVAL && rig.backend.resets == 2);
  // A short structure.
  Args a;
  CHECK(rig.gem.request(uapi::kDrmRadeonGemCreate, a.view(31), 7) == gem::kEINVAL);
}

void flags() {
  const uint32_t all = gem::kFlagGttWc | gem::kFlagGttUc | 0x18;
  GemPlatform normal;
  CHECK(gem_effective_flags(AmdRadeonChip(Family::Cedar, flag::kPcie, 0), normal, all) == all);
  CHECK(gem_effective_flags(AmdRadeonChip(Family::RV350, flag::kAgp, 0), normal, all) == 0x18);   // AGP: snooped
  CHECK(gem_effective_flags(AmdRadeonChip(Family::RS480, 0, 0), normal, all) == 0x18);           // PCI
  for (Family f : {Family::RV610, Family::RV630, Family::RV670, Family::RV620, Family::RV635}) {
    CHECK(gem_effective_flags(AmdRadeonChip(f, flag::kPcie, 0), normal, all) == 0x18);
  }
  CHECK(gem_effective_flags(AmdRadeonChip(Family::R600, flag::kPcie, 0), normal, all) == all);
  CHECK(gem_effective_flags(AmdRadeonChip(Family::RS780, flag::kPcie, 0), normal, all) == all);
  GemPlatform x86_32;
  x86_32.x86_32 = true;
  CHECK(gem_effective_flags(AmdRadeonChip(Family::Cedar, flag::kPcie, 0), x86_32, all) == 0x18);
  GemPlatform no_pat;
  no_pat.x86_without_pat = true;
  CHECK(gem_effective_flags(AmdRadeonChip(Family::Cedar, flag::kPcie, 0), no_pat, all) == 0x18);
  GemPlatform no_wc;
  no_wc.can_write_combine = false;
  CHECK(gem_effective_flags(AmdRadeonChip(Family::Cedar, flag::kPcie, 0), no_wc, all) == (all & ~gem::kFlagGttWc));
  // The object keeps the masked flags; the backend is asked with them.
  Rig rig(Family::RV630);
  uint32_t handle = 0;
  CHECK(create(rig.gem, 1, 4096, gem::kDomainGtt, gem::kFlagGttWc | 0x8, 0, &handle) == 0);
  GemObjectView view;
  CHECK(rig.gem.describe(1, handle, &view) && view.flags == 0x8);
  CHECK(rig.backend.take_log() == "create 4096 4096 2 8;");
}

int32_t userptr(Rig& rig, uint64_t client, uint64_t address, uint64_t size, uint32_t flags, uint32_t* handle = nullptr,
                uint64_t* address_back = nullptr) {
  using L = uapi::GemUserptrLayout;
  Args a;
  a.set64(L::kAddrOffset, address);
  a.set64(L::kSizeOffset, size);
  a.set32(L::kFlagsOffset, flags);
  const int32_t r = rig.gem.request(uapi::kDrmRadeonGemUserptr, a.view(L::kStructBytes), client);
  if (handle) *handle = a.get32(L::kHandleOffset);
  if (address_back) *address_back = a.get64(L::kAddrOffset);
  return r;
}

void user_pointers() {
  constexpr uint32_t kWritable = gem::kUserptrAnononly | gem::kUserptrRegister;
  Rig rig;
  uint32_t handle = 0;
  CHECK(userptr(rig, 1, 0x10001000, 0x2000, kWritable | gem::kUserptrValidate, &handle) == 0 && handle == 1);
  CHECK(rig.backend.take_log() == "create 8192 4096 1 0;userptr 10001000 14;notifier;validate 2;");
  GemObjectView view;
  CHECK(rig.gem.describe(1, handle, &view) && view.userptr && view.initial_domain == gem::kDomainCpu);
  // Without VALIDATE and REGISTER: read-only memory needs neither.
  CHECK(userptr(rig, 1, 0x20000000, 0x1000, gem::kUserptrReadonly) == 0);
  CHECK(rig.backend.take_log() == "create 4096 4096 1 0;userptr 20000000 1;");
  // The refusals, in the reference's order, none reaching the backend.
  CHECK(userptr(rig, 1, 0x10001001, 0x1000, kWritable) == gem::kEINVAL);
  CHECK(userptr(rig, 1, 0x10001000, 0x1001, kWritable) == gem::kEINVAL);
  CHECK(userptr(rig, 1, 0x10001001, 0x1000, 0x10) == gem::kEINVAL);
  CHECK(userptr(rig, 1, 0x10001000, 0x1000, kWritable | 0x10) == gem::kEINVAL);
  CHECK(userptr(rig, 1, 0x10001000, 0x1000, gem::kUserptrAnononly) == gem::kEACCES);
  CHECK(userptr(rig, 1, 0x10001000, 0x1000, gem::kUserptrRegister) == gem::kEACCES);
  CHECK(userptr(rig, 1, 0x10001000, 0x1000, 0) == gem::kEACCES);
  CHECK(rig.backend.take_log().empty());
  Rig old(Family::RV350, flag::kAgp);
  CHECK(userptr(old, 1, 0x1000, 0x1000, gem::kUserptrReadonly) == gem::kEINVAL);
  CHECK(userptr(old, 1, 0x1000, 0x1000, kWritable) == 0);
  // A failing step releases the object; a lockup in it resets the GPU.
  for (int step = 0; step < 3; ++step) {
    Rig r;
    (step == 0 ? r.backend.userptr_result : step == 1 ? r.backend.notifier_result : r.backend.validate_result) = gem::kENOMEM;
    CHECK(userptr(r, 1, 0x1000, 0x1000, kWritable | gem::kUserptrValidate) == gem::kENOMEM);
    CHECK(r.backend.live_count() == 0 && r.gem.live_objects() == 0 && r.gem.live_handles() == 0);
  }
  Rig locked;
  locked.backend.validate_result = gem::kEDEADLK;
  CHECK(userptr(locked, 1, 0x1000, 0x1000, kWritable | gem::kUserptrValidate) == gem::kEAGAIN && locked.backend.resets == 1);
  // The size limit applies too.
  CHECK(userptr(rig, 1, 0x1000, 1ull << 30, kWritable) == gem::kENOMEM);
  // A tagged address (top-byte ignore) is untagged first and written back.
  GemPlatform tagged;
  tagged.address_tag_bits = 8;
  Rig arm(Family::Cedar, flag::kPcie, tagged);
  uint64_t back = 0;
  CHECK(userptr(arm, 1, 0x5a00'0000'1000'0000ull, 0x1000, kWritable, nullptr, &back) == 0 && back == 0x1000'0000ull);
  CHECK(arm.backend.take_log() == "create 4096 4096 1 0;userptr 10000000 10;notifier;");
}

void mmap_requests() {
  using L = uapi::GemMmapLayout;
  Rig rig;
  uint32_t handle = 0;
  CHECK(create(rig.gem, 3, 4096, gem::kDomainGtt, 0, 0, &handle) == 0);
  Args a;
  a.set32(L::kHandleOffset, handle);
  CHECK(rig.gem.request(uapi::kDrmRadeonGemMmap, a.view(L::kStructBytes), 3) == 0 && a.get64(L::kAddrPtrOffset) == 100ull << 20);
  // Another client's handle, an unknown one.
  CHECK(rig.gem.request(uapi::kDrmRadeonGemMmap, a.view(L::kStructBytes), 4) == gem::kENOENT);
  a.set32(L::kHandleOffset, 99);
  CHECK(rig.gem.request(uapi::kDrmRadeonGemMmap, a.view(L::kStructBytes), 3) == gem::kENOENT);
  uint32_t user = 0;
  CHECK(userptr(rig, 3, 0x1000, 0x1000, gem::kUserptrReadonly, &user) == 0);
  a.set32(L::kHandleOffset, user);
  a.set64(L::kAddrPtrOffset, 0);
  CHECK(rig.gem.request(uapi::kDrmRadeonGemMmap, a.view(L::kStructBytes), 3) == gem::kEPERM && a.get64(L::kAddrPtrOffset) == 0);
}

int32_t set_domain(Rig& rig, uint64_t client, uint32_t handle, uint32_t read, uint32_t write) {
  using L = uapi::GemSetDomainLayout;
  Args a;
  a.set32(L::kHandleOffset, handle);
  a.set32(L::kReadDomainsOffset, read);
  a.set32(L::kWriteDomainOffset, write);
  return rig.gem.request(uapi::kDrmRadeonGemSetDomain, a.view(L::kStructBytes), client);
}

void domains_and_waits() {
  Rig rig;
  uint32_t handle = 0;
  CHECK(create(rig.gem, 1, 4096, gem::kDomainVram, 0, 0, &handle) == 0);
  (void)rig.backend.take_log();
  // CPU: a wait on every fence for 30 s.
  CHECK(set_domain(rig, 1, handle, gem::kDomainCpu, 0) == 0);
  CHECK(rig.backend.take_log() == "wait all 30000;");
  // The write domain wins over the read domains; no domain does nothing.
  CHECK(set_domain(rig, 1, handle, gem::kDomainCpu, gem::kDomainGtt) == 0);
  CHECK(set_domain(rig, 1, handle, 0, 0) == 0);
  CHECK(rig.backend.take_log().empty());
  rig.backend.wait_result = 0;
  CHECK(set_domain(rig, 1, handle, 0, gem::kDomainCpu) == gem::kEBUSY);
  rig.backend.wait_result = gem::kEINTR;
  CHECK(set_domain(rig, 1, handle, gem::kDomainCpu, 0) == 0);
  rig.backend.wait_result = gem::kERESTARTSYS;
  CHECK(set_domain(rig, 1, handle, gem::kDomainCpu, 0) == gem::kERESTARTSYS);
  rig.backend.wait_result = gem::kEDEADLK;
  CHECK(set_domain(rig, 1, handle, gem::kDomainCpu, 0) == gem::kEAGAIN && rig.backend.resets == 1);
  rig.backend.wait_result = 1;
  // A dma-buf cannot go to VRAM.
  rig.backend.prime = true;
  CHECK(set_domain(rig, 1, handle, gem::kDomainVram, 0) == gem::kEINVAL);
  CHECK(set_domain(rig, 1, handle, gem::kDomainGtt, 0) == 0);
  rig.backend.prime = false;
  CHECK(set_domain(rig, 1, handle, gem::kDomainVram, 0) == 0);
  CHECK(set_domain(rig, 1, handle + 1, gem::kDomainVram, 0) == gem::kENOENT);

  // WAIT_IDLE: the read fences; the HDP flush for a VRAM placement whatever the wait gave.
  using W = uapi::GemWaitIdleLayout;
  Args a;
  a.set32(W::kHandleOffset, handle);
  (void)rig.backend.take_log();
  CHECK(rig.gem.request(uapi::kDrmRadeonGemWaitIdle, a.view(W::kStructBytes), 1) == 0 && rig.backend.hdp_flushes == 1);
  CHECK(rig.backend.take_log() == "wait read 30000;");
  rig.backend.wait_result = 0;
  CHECK(rig.gem.request(uapi::kDrmRadeonGemWaitIdle, a.view(W::kStructBytes), 1) == gem::kEBUSY && rig.backend.hdp_flushes == 2);
  rig.backend.wait_result = gem::kERESTARTSYS;
  CHECK(rig.gem.request(uapi::kDrmRadeonGemWaitIdle, a.view(W::kStructBytes), 1) == gem::kERESTARTSYS);
  rig.backend.wait_result = 1;
  rig.backend.current_domain = gem::kDomainGtt;
  CHECK(rig.gem.request(uapi::kDrmRadeonGemWaitIdle, a.view(W::kStructBytes), 1) == 0 && rig.backend.hdp_flushes == 3);
  a.set32(W::kHandleOffset, 77);
  CHECK(rig.gem.request(uapi::kDrmRadeonGemWaitIdle, a.view(W::kStructBytes), 1) == gem::kENOENT);

  // BUSY: the read fences without waiting, and the placement either way.
  using B = uapi::GemBusyLayout;
  Args b;
  b.set32(B::kHandleOffset, handle);
  (void)rig.backend.take_log();
  CHECK(rig.gem.request(uapi::kDrmRadeonGemBusy, b.view(B::kStructBytes), 1) == 0 && b.get32(B::kDomainOffset) == gem::kDomainGtt);
  rig.backend.idle = false;
  rig.backend.current_domain = gem::kDomainCpu;
  CHECK(rig.gem.request(uapi::kDrmRadeonGemBusy, b.view(B::kStructBytes), 1) == gem::kEBUSY && b.get32(B::kDomainOffset) == gem::kDomainCpu);
  CHECK(rig.backend.take_log() == "signaled read;signaled read;");
}

int32_t set_tiling(Rig& rig, uint32_t handle, uint32_t tiling, uint32_t pitch) {
  using L = uapi::GemSetTilingLayout;
  Args a;
  a.set32(L::kHandleOffset, handle);
  a.set32(L::kTilingFlagsOffset, tiling);
  a.set32(L::kPitchOffset, pitch);
  return rig.gem.request(uapi::kDrmRadeonGemSetTiling, a.view(L::kStructBytes), 1);
}

void tiling() {
  Rig rig;
  uint32_t handle = 0;
  CHECK(create(rig.gem, 1, 4096, gem::kDomainVram, 0, 0, &handle) == 0);
  const uint32_t good = 1u | 8u << 8 | 4u << 12 | 2u << 16 | 6u << 24 | 6u << 28;
  CHECK(set_tiling(rig, handle, good, 2048) == 0);
  using G = uapi::GemGetTilingLayout;
  Args a;
  a.set32(G::kHandleOffset, handle);
  CHECK(rig.gem.request(uapi::kDrmRadeonGemGetTiling, a.view(G::kStructBytes), 1) == 0 && a.get32(G::kTilingFlagsOffset) == good &&
        a.get32(G::kPitchOffset) == 2048);
  // Each Evergreen field out of range is refused and leaves the old values.
  for (uint32_t bad : {3u << 8, 5u << 12, 7u << 16, 7u << 24, 9u << 28, 15u << 28}) {
    CHECK(set_tiling(rig, handle, bad, 64) == gem::kEINVAL);
  }
  CHECK(rig.gem.request(uapi::kDrmRadeonGemGetTiling, a.view(G::kStructBytes), 1) == 0 && a.get32(G::kTilingFlagsOffset) == good);
  CHECK(set_tiling(rig, handle + 5, good, 0) == gem::kENOENT);
  a.set32(G::kHandleOffset, handle + 5);
  CHECK(rig.gem.request(uapi::kDrmRadeonGemGetTiling, a.view(G::kStructBytes), 1) == gem::kENOENT);
  // Before Evergreen the fields mean nothing and are kept as given.
  Rig r600(Family::RV770);
  CHECK(create(r600.gem, 1, 4096, gem::kDomainVram, 0, 0, &handle) == 0);
  CHECK(set_tiling(r600, handle, 0xffffffffu, 1) == 0);
  CHECK(gem_tiling_valid(AmdRadeonChip(Family::Mullins, flag::kPcie, 0), 7u << 28) == false);
  CHECK(gem_tiling_valid(AmdRadeonChip(Family::Mullins, flag::kPcie, 0), 0) == true);
}

void ops() {
  using L = uapi::GemOpLayout;
  Rig rig;
  uint32_t handle = 0;
  CHECK(create(rig.gem, 1, 4096, gem::kDomainVram | gem::kDomainGtt, 0, 0, &handle) == 0);
  Args a;
  a.set32(L::kHandleOffset, handle);
  a.set32(L::kOpOffset, gem::kOpGetInitialDomain);
  CHECK(rig.gem.request(uapi::kDrmRadeonGemOp, a.view(L::kStructBytes), 1) == 0 && a.get64(L::kValueOffset) == 6);
  a.set32(L::kOpOffset, gem::kOpSetInitialDomain);
  a.set64(L::kValueOffset, 0xff09);
  CHECK(rig.gem.request(uapi::kDrmRadeonGemOp, a.view(L::kStructBytes), 1) == 0);
  a.set32(L::kOpOffset, gem::kOpGetInitialDomain);
  CHECK(rig.gem.request(uapi::kDrmRadeonGemOp, a.view(L::kStructBytes), 1) == 0 && a.get64(L::kValueOffset) == 1);
  a.set32(L::kOpOffset, 2);
  CHECK(rig.gem.request(uapi::kDrmRadeonGemOp, a.view(L::kStructBytes), 1) == gem::kEINVAL);
  uint32_t user = 0;
  CHECK(userptr(rig, 1, 0x1000, 0x1000, gem::kUserptrReadonly, &user) == 0);
  a.set32(L::kHandleOffset, user);
  a.set32(L::kOpOffset, gem::kOpGetInitialDomain);
  CHECK(rig.gem.request(uapi::kDrmRadeonGemOp, a.view(L::kStructBytes), 1) == gem::kEPERM);
  a.set32(L::kHandleOffset, 50);
  CHECK(rig.gem.request(uapi::kDrmRadeonGemOp, a.view(L::kStructBytes), 1) == gem::kENOENT);
}

void no_function() {
  Rig rig;
  Args a;
  CHECK(rig.gem.request(uapi::kDrmRadeonGemPread, a.view(32), 1) == gem::kEINVAL);
  CHECK(rig.gem.request(uapi::kDrmRadeonGemPwrite, a.view(32), 1) == gem::kEINVAL);
  CHECK(rig.gem.request(uapi::kDrmRadeonGemVa, a.view(24), 1) == gem::kEINVAL);   // GEM_VA is the VM layer's (gem_va_check)
  CHECK(rig.gem.request(0x26, a.view(32), 1) == gem::kEINVAL);
  CHECK(rig.backend.take_log().empty());
  // Every request with a structure one byte short.
  const uint32_t sizes[][2] = {{0x1e, 32}, {0x23, 12}, {0x24, 8}, {0x28, 12}, {0x29, 12}, {0x2a, 8}, {0x2c, 16}, {0x2d, 24}};
  for (const auto& s : sizes) CHECK(rig.gem.request(s[0], a.view(s[1] - 1), 1) == gem::kEINVAL);
}

void handles() {
  Rig rig;
  uint32_t h[5] = {};
  for (uint32_t i = 0; i < 4; ++i) CHECK(create(rig.gem, 10, 4096, gem::kDomainGtt, 0, 0, &h[i]) == 0 && h[i] == i + 1);
  // Handles are per client.
  CHECK(create(rig.gem, 11, 4096, gem::kDomainGtt, 0, 0, &h[4]) == 0 && h[4] == 1);
  GemObjectView a, b;
  CHECK(rig.gem.describe(10, 1, &a) && rig.gem.describe(11, 1, &b) && a.backing != b.backing);
  CHECK(!rig.gem.describe(12, 1, &a));
  // Closing frees the object; the lowest free number is handed out next.
  CHECK(rig.gem.close_handle(10, 2) == 0 && rig.gem.live_objects() == 4 && rig.backend.live_count() == 4);
  CHECK(rig.gem.close_handle(10, 2) == gem::kEINVAL && rig.gem.close_handle(13, 1) == gem::kEINVAL);
  CHECK(rig.gem.close_handle(10, 3) == 0);
  uint32_t again = 0;
  CHECK(create(rig.gem, 10, 4096, gem::kDomainGtt, 0, 0, &again) == 0 && again == 2);
  CHECK(create(rig.gem, 10, 4096, gem::kDomainGtt, 0, 0, &again) == 0 && again == 3);
  CHECK(create(rig.gem, 10, 4096, gem::kDomainGtt, 0, 0, &again) == 0 && again == 5);
  // A client with more handles than one round of the close loop.
  for (int i = 0; i < 150; ++i) CHECK(create(rig.gem, 20, 4096, gem::kDomainGtt) == 0);
  CHECK(rig.gem.live_handles() == 5 + 1 + 150);
  rig.gem.forget_client(20);
  CHECK(rig.gem.live_handles() == 6 && rig.gem.live_objects() == 6 && rig.backend.live_count() == 6);
  // The client starts again from handle 1.
  CHECK(create(rig.gem, 20, 4096, gem::kDomainGtt, 0, 0, &again) == 0 && again == 1);
  rig.gem.forget_client(10);
  rig.gem.forget_client(11);
  rig.gem.forget_client(99);
  rig.gem.forget_client(20);
  CHECK(rig.gem.live_handles() == 0 && rig.gem.live_objects() == 0 && rig.backend.live_count() == 0);
}

void allocation_failure() {
  // Every allocation the object table makes fails in turn: the request fails with -ENOMEM and nothing is left behind.
  for (uint32_t n = 0; n < 6; ++n) {
    drivertest::DmaArena local(1ull << 20);
    FakeBackend backend;
    {
      AmdRadeonGem gem(local, AmdRadeonChip(Family::Cedar, flag::kPcie, 0), GemPlatform(), backend);
      local.fail_after(n);
      uint32_t handle = 0;
      const int32_t r = create(gem, 1, 4096, gem::kDomainGtt, 0, 0, &handle);
      local.clear_failures();
      if (r == 0) {
        CHECK(gem.live_objects() == 1 && gem.live_handles() == 1 && backend.live_count() == 1);
      } else {
        CHECK(r == gem::kENOMEM && gem.live_objects() == 0 && gem.live_handles() == 0 && backend.live_count() == 0);
      }
    }
    CHECK(backend.live_count() == 0);   // the destructor releases what is left
  }
}

void threads() {
  Rig rig;
  constexpr int kThreads = 8, kRounds = 200;
  std::vector<std::thread> workers;
  std::atomic<int> errors{0};
  for (int t = 0; t < kThreads; ++t) {
    workers.emplace_back([&rig, &errors, t] {
      const uint64_t client = 100 + static_cast<uint64_t>(t % 4);   // two threads per client
      for (int i = 0; i < kRounds; ++i) {
        uint32_t handle = 0;
        if (create(rig.gem, client, 4096 * static_cast<uint64_t>(1 + i % 3), gem::kDomainGtt, 0, 0, &handle) != 0) { ++errors; continue; }
        Args b;
        b.set32(uapi::GemBusyLayout::kHandleOffset, handle);
        if (rig.gem.request(uapi::kDrmRadeonGemBusy, b.view(8), client) != 0) ++errors;
        if (rig.gem.close_handle(client, handle) != 0) ++errors;
      }
    });
  }
  for (std::thread& w : workers) w.join();
  CHECK(errors == 0);
  CHECK(rig.gem.live_objects() == 0 && rig.gem.live_handles() == 0 && rig.backend.live_count() == 0);

  // A handle closed while a wait on it runs: the object lives until the wait ends.
  Rig r;
  uint32_t handle = 0;
  CHECK(create(r.gem, 1, 4096, gem::kDomainGtt, 0, 0, &handle) == 0);
  r.backend.block_waits = true;
  int32_t waited = 99;
  std::thread waiter([&] {
    Args a;
    a.set32(0, handle);
    waited = r.gem.request(uapi::kDrmRadeonGemWaitIdle, a.view(8), 1);
  });
  while (r.backend.waiting == 0) std::this_thread::yield();
  CHECK(r.gem.close_handle(1, handle) == 0);
  CHECK(r.gem.live_handles() == 0 && r.gem.live_objects() == 1 && r.backend.live_count() == 1);
  {
    std::lock_guard<std::mutex> guard(r.backend.mutex);
    r.backend.released_waiters = true;
  }
  r.backend.wake.notify_all();
  waiter.join();
  CHECK(waited == 0 && r.gem.live_objects() == 0 && r.backend.live_count() == 0);
}

}  // namespace

int main() {
  info();
  creation();
  flags();
  user_pointers();
  mmap_requests();
  domains_and_waits();
  tiling();
  ops();
  no_function();
  handles();
  allocation_failure();
  threads();
  if (g_failed != 0) {
    printf("AmdRadeonGemTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdRadeonGemTest: all passed\n");
  return 0;
}
