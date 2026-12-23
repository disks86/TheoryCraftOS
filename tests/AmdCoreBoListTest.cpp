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

// Host test of the render-node BO_LIST ioctl (AmdgpuCore.md 17.1): the argument checks (count limit, entry size, EFAULT), the
// lookups (ENOENT, EPERM for another process's user memory, every reference given back on an error), the order (a stable sort by
// capped priority, then the user-pointer buffers last given first), GDS/GWS/OA and the total size, CREATE with the lowest free
// handle, UPDATE (ENOENT, the old list kept alive by a holder), DESTROY (unknown handles too), the cleared argument, every operation
// value, out of memory at every allocation, bit flips of the entry array, and several threads.
#include <stdio.h>
#include <atomic>
#include <map>
#include <mutex>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreBoList.hpp"

using namespace hardware::amd_core;
namespace d = hardware::amd_core::uapi::drm;
namespace f = d::drm_amdgpu_bo_list;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kUserBase = 0x10000;

struct File final : IAmdBoFile {
  std::mutex m;
  std::map<uint32_t, AmdBoRef> handles;
  std::map<uint64_t, int> refs;   // bo -> references taken and not given back
  std::vector<uint8_t> user;      // the caller's memory at kUserBase
  bool copy_from_user(uint64_t address, ByteView out) override {
    if (address < kUserBase || address - kUserBase > user.size() || out.size() > user.size() - (address - kUserBase)) return false;
    for (uint64_t i = 0; i < out.size(); ++i) out[i] = user[address - kUserBase + i];
    return true;
  }
  Optional<AmdBoRef> get_bo(uint32_t handle) override {
    std::lock_guard<std::mutex> g(m);
    auto it = handles.find(handle);
    if (it == handles.end()) return {};
    ++refs[it->second.bo];
    return it->second;
  }
  void put_bo(uint64_t bo) override {
    std::lock_guard<std::mutex> g(m);
    --refs[bo];
  }
  int outstanding() {
    std::lock_guard<std::mutex> g(m);
    int n = 0;
    for (auto& [bo, r] : refs) n += r;
    return n;
  }
  void add(uint32_t handle, uint64_t bo, uint32_t domains = d::kAmdgpuGemDomainVram, uint64_t size = 4096, bool userptr = false,
           bool own = true) {
    AmdBoRef r;
    r.bo = bo;
    r.preferred_domains = domains;
    r.size = size;
    r.userptr = userptr;
    r.userptr_of_caller = own;
    handles[handle] = r;
  }
  // Writes the entries at kUserBase.
  void entries(const std::vector<std::pair<uint32_t, uint32_t>>& e) {
    user.assign(e.size() * 8, 0);
    for (size_t i = 0; i < e.size(); ++i) {
      for (int b = 0; b < 4; ++b) {
        user[i * 8 + b] = static_cast<uint8_t>(e[i].first >> (8 * b));
        user[i * 8 + 4 + b] = static_cast<uint8_t>(e[i].second >> (8 * b));
      }
    }
  }
};

struct Args {
  uint8_t b[24] = {};
  ByteView view() { return ByteView(b, 24); }
  uint64_t get(const uapi::UapiField& fld) const { return *uapi_get(ConstByteView(b, 24), fld); }
};

int call(AmdCoreBoListManager& m, uint32_t op, uint32_t handle, uint32_t number, uint32_t entry_size = 8,
         uint64_t ptr = kUserBase, Args* out = nullptr) {
  Args local;
  Args& a = out ? *out : local;
  (void)uapi_put(a.view(), f::in_operation, op);
  (void)uapi_put(a.view(), f::in_list_handle, handle);
  (void)uapi_put(a.view(), f::in_bo_number, number);
  (void)uapi_put(a.view(), f::in_bo_info_size, entry_size);
  (void)uapi_put(a.view(), f::in_bo_info_ptr, ptr);
  return m.ioctl(a.view());
}

void test_create_and_order() {
  drivertest::DmaArena arena;
  File file;
  file.add(1, 0x100);
  file.add(2, 0x200, d::kAmdgpuGemDomainGtt, 8192);
  file.add(3, 0x300, d::kAmdgpuGemDomainGds, 64);
  file.add(4, 0x400, d::kAmdgpuGemDomainGws, 1);
  file.add(5, 0x500, d::kAmdgpuGemDomainOa, 1);
  file.add(6, 0x600, d::kAmdgpuGemDomainGtt, 4096, true);   // user pointers
  file.add(7, 0x700, d::kAmdgpuGemDomainGtt, 4096, true);
  file.add(8, 0x800, d::kAmdgpuGemDomainGds | d::kAmdgpuGemDomainVram);   // not exactly GDS
  AmdCoreBoListManager m(arena, file);

  file.entries({{1, 5}, {6, 0}, {2, 1}, {3, 5}, {7, 9}, {4, 100}, {5, 0}, {8, 32}});
  Args a;
  CHECK(call(m, d::kAmdgpuBoListOpCreate, 0, 8, 8, kUserBase, &a) == 0);
  const uint32_t h = static_cast<uint32_t>(a.get(f::out_list_handle));
  CHECK(h == 1);
  // The argument is cleared but for the handle.
  for (int i = 4; i < 24; ++i) CHECK(a.b[i] == 0);
  const SharedPointer<AmdCoreBoList> list = m.get(h);
  CHECK(list);
  const ArrayView<const AmdBoListEntry> e = list->entries();
  CHECK(e.size() == 8 && list->first_userptr() == 6);
  // Ordinary entries by priority, equal ones in the caller's order (1 before 3 at 5; 5 at 0; 100 capped to 32 with 8 after it).
  const uint64_t order[] = {0x500, 0x200, 0x100, 0x300, 0x400, 0x800, 0x700, 0x600};
  const uint32_t prios[] = {0, 1, 5, 5, 32, 32, 9, 0};
  for (int i = 0; i < 8; ++i) CHECK(e[i].bo == order[i] && e[i].priority == prios[i]);
  CHECK(list->gds() == 0x300 && list->gws() == 0x400 && list->oa() == 0x500);
  CHECK(list->total_size() == 4096 + 8192 + 64 + 1 + 1 + 4096 + 4096 + 4096);
  CHECK(file.outstanding() == 8);

  // An empty list is a list.
  CHECK(call(m, d::kAmdgpuBoListOpCreate, 0, 0, 8, 0, &a) == 0 && a.get(f::out_list_handle) == 2);
  CHECK(m.get(2)->entries().size() == 0);
}

void test_errors() {
  drivertest::DmaArena arena;
  File file;
  file.add(1, 0x100);
  file.add(2, 0x200, d::kAmdgpuGemDomainGtt, 4096, true, false);   // another process's user memory
  file.add(3, 0x300, d::kAmdgpuGemDomainGtt, 4096, true, true);
  AmdCoreBoListManager m(arena, file);
  CHECK(m.ioctl(ByteView(Args().b, 23)) == uapi_err::kEinval);
  file.entries({{1, 0}});
  CHECK(call(m, d::kAmdgpuBoListOpCreate, 0, kBoListMaxEntries + 1) == uapi_err::kEinval);
  CHECK(call(m, d::kAmdgpuBoListOpCreate, 0, 1, 16) == uapi_err::kEinval);
  CHECK(call(m, d::kAmdgpuBoListOpCreate, 0, 1, 0) == uapi_err::kEinval);
  CHECK(call(m, d::kAmdgpuBoListOpCreate, 0, 2) == uapi_err::kEfault);       // beyond the caller's memory
  CHECK(call(m, d::kAmdgpuBoListOpCreate, 0, 1, 8, 0x8000) == uapi_err::kEfault);
  for (uint32_t op : {3u, 4u, 0x80000000u, 0xFFFFFFFFu}) CHECK(call(m, op, 0, 1) == uapi_err::kEinval);

  // Lookups: ENOENT at an unknown handle, EPERM for another process's user memory; every reference taken is given back.
  file.entries({{1, 0}, {3, 0}, {9, 0}});
  CHECK(call(m, d::kAmdgpuBoListOpCreate, 0, 3) == uapi_err::kEnoent);
  CHECK(file.outstanding() == 0);
  file.entries({{3, 0}, {1, 0}, {2, 0}});
  CHECK(call(m, d::kAmdgpuBoListOpCreate, 0, 3) == uapi_err::kEperm);
  CHECK(file.outstanding() == 0);
  CHECK(m.count() == 0);

  // Bit flips of the handle field: only handles that exist build a list, and nothing leaks.
  for (uint32_t bit = 0; bit < 32; ++bit) {
    file.entries({{1u ^ (1u << bit), 0}});
    const int r = call(m, d::kAmdgpuBoListOpCreate, 0, 1);
    CHECK(r == (file.handles.count(1u ^ (1u << bit)) ? 0 : uapi_err::kEnoent));
  }
  // Bit flips of the priority field: always accepted, capped at 32.
  for (uint32_t bit = 0; bit < 32; ++bit) {
    file.entries({{1, 1u << bit}});
    Args a;
    CHECK(call(m, d::kAmdgpuBoListOpCreate, 0, 1, 8, kUserBase, &a) == 0);
    const uint32_t p = m.get(static_cast<uint32_t>(a.get(f::out_list_handle)))->entries()[0].priority;
    CHECK(p == ((1u << bit) < 32 ? (1u << bit) : 32u));
  }

  // Out of memory at every allocation of a create: an error, no handle, nothing leaked.
  file.entries({{1, 0}, {3, 0}});
  for (uint32_t i = 0; i < 6; ++i) {
    drivertest::DmaArena failing;
    File f2;
    f2.add(1, 0x100);
    f2.add(3, 0x300, d::kAmdgpuGemDomainGtt, 4096, true, true);
    f2.user = file.user;
    {
      AmdCoreBoListManager m2(failing, f2);
      failing.fail_after(i);
      const int r = call(m2, d::kAmdgpuBoListOpCreate, 0, 2);
      CHECK(r == 0 || r == uapi_err::kEnomem);
      CHECK(m2.count() == (r == 0 ? 1u : 0u));
      if (r != 0) CHECK(f2.outstanding() == 0);
      failing.clear_failures();
    }
    CHECK(f2.outstanding() == 0);
  }
}

void test_update_destroy() {
  drivertest::DmaArena arena;
  File file;
  file.add(1, 0x100);
  file.add(2, 0x200);
  AmdCoreBoListManager m(arena, file);
  file.entries({{1, 0}});
  Args a;
  CHECK(call(m, d::kAmdgpuBoListOpCreate, 0, 1, 8, kUserBase, &a) == 0 && a.get(f::out_list_handle) == 1);
  CHECK(call(m, d::kAmdgpuBoListOpCreate, 0, 1, 8, kUserBase, &a) == 0 && a.get(f::out_list_handle) == 2);
  CHECK(call(m, d::kAmdgpuBoListOpCreate, 0, 1, 8, kUserBase, &a) == 0 && a.get(f::out_list_handle) == 3);

  // A submission holds list 2 while it is replaced and destroyed.
  SharedPointer<AmdCoreBoList> held = m.get(2);
  file.entries({{2, 0}, {1, 3}});
  CHECK(call(m, d::kAmdgpuBoListOpUpdate, 2, 2, 8, kUserBase, &a) == 0 && a.get(f::out_list_handle) == 2);
  CHECK(m.get(2)->entries().size() == 2 && held->entries().size() == 1);
  CHECK(call(m, d::kAmdgpuBoListOpUpdate, 9, 2, 8, kUserBase) == uapi_err::kEnoent);
  CHECK(file.outstanding() == 3 + 2);   // lists 1 and 3, the held old one, and the new two-entry list
  CHECK(call(m, d::kAmdgpuBoListOpDestroy, 2, 0, 0, 0, &a) == 0 && a.get(f::out_list_handle) == 0);
  CHECK(!m.get(2));
  CHECK(held->entries()[0].bo == 0x100);
  CHECK(file.outstanding() == 3);
  held = SharedPointer<AmdCoreBoList>();
  CHECK(file.outstanding() == 2);
  CHECK(call(m, d::kAmdgpuBoListOpDestroy, 77, 0, 0, 0) == 0);   // unknown: not an error
  // The freed handle is used again first.
  file.entries({{1, 0}});
  CHECK(call(m, d::kAmdgpuBoListOpCreate, 0, 1, 8, kUserBase, &a) == 0 && a.get(f::out_list_handle) == 2);
  CHECK(call(m, d::kAmdgpuBoListOpCreate, 0, 1, 8, kUserBase, &a) == 0 && a.get(f::out_list_handle) == 4);
}

void test_threads() {
  drivertest::DmaArena arena;
  File file;
  file.add(1, 0x100);
  file.add(2, 0x200);
  file.entries({{1, 0}, {2, 1}});
  std::atomic<int> errors{0};
  {
    AmdCoreBoListManager m(arena, file);
    std::vector<std::thread> threads;
    for (int t = 0; t < 4; ++t) {
      threads.emplace_back([&]() {
        for (int i = 0; i < 400; ++i) {
          Args a;
          if (call(m, d::kAmdgpuBoListOpCreate, 0, 2, 8, kUserBase, &a) != 0) { ++errors; continue; }
          const uint32_t h = static_cast<uint32_t>(a.get(f::out_list_handle));
          SharedPointer<AmdCoreBoList> l = m.get(h);
          if (!l || l->entries().size() != 2) ++errors;
          if (call(m, d::kAmdgpuBoListOpUpdate, h, 2) != 0) ++errors;
          if (call(m, d::kAmdgpuBoListOpDestroy, h, 0, 0, 0) != 0) ++errors;
        }
      });
    }
    for (std::thread& th : threads) th.join();
    CHECK(m.count() == 0);
  }
  CHECK(errors == 0);
  CHECK(file.outstanding() == 0);
}

}  // namespace

int main() {
  test_create_and_order();
  test_errors();
  test_update_destroy();
  test_threads();
  if (g_failed != 0) {
    printf("AmdCoreBoListTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdCoreBoListTest: all passed\n");
  return 0;
}
