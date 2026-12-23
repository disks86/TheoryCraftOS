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

// Host test of the SVM attribute ranges of a KFD process (AmdgpuCore.md 17.2.6, 9.12): SET splitting ranges and filling gaps, every
// attribute, PREFETCH_LOC migrating, mapping up front without XNACK and on fault with it, unmapping lost access, GET's intersection
// rules, SET_XNACK_MODE, the ioctl argument checks (with every truncation and bit flip of a request), the CPU unmap, the fault path's
// lookups, allocation failure at every index, and lookups from several threads against a writer.
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <mutex>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreSvm.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreUapi.hpp"

using namespace hardware::amd_core;
namespace a = hardware::amd_core::uapi::kfd::kfd_ioctl_svm_attr_type;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kGpuA = 0x1111, kGpuB = 0x2222, kGpuOld = 0x3333;
constexpr uint32_t kUndef = kSvmLocationUndefined;

struct Call {
  char kind;   // 'm' migrate, 'p' map, 'u' unmap
  uint64_t id, first, last, arg;
  uint32_t flags;
};

struct Memory : ISvmMemory {
  std::vector<Call> calls;
  bool valid = true;
  int migrate_result = 0, map_result = 0;
  std::mutex m;
  bool cpu_range_valid(uint64_t, uint64_t) override { return valid; }
  int migrate(uint64_t id, uint64_t f, uint64_t l, uint32_t loc) override {
    std::lock_guard<std::mutex> g(m);
    calls.push_back({'m', id, f, l, loc, 0});
    return migrate_result;
  }
  int map(uint64_t id, uint64_t f, uint64_t l, uint64_t gpus, uint32_t flags) override {
    std::lock_guard<std::mutex> g(m);
    calls.push_back({'p', id, f, l, gpus, flags});
    return map_result;
  }
  void unmap(uint64_t id, uint64_t f, uint64_t l, uint64_t gpus) override {
    std::lock_guard<std::mutex> g(m);
    calls.push_back({'u', id, f, l, gpus, 0});
  }
  size_t count(char kind) const {
    size_t n = 0;
    for (const Call& c : calls) n += c.kind == kind;
    return n;
  }
};

std::vector<SvmProcessGpu> two_gpus(bool noretry = true) {
  SvmProcessGpu x;
  x.gpu_id = kGpuA;
  x.gc = IpVersion{9, 4, 2};
  x.noretry = noretry;
  SvmProcessGpu y;
  y.gpu_id = kGpuB;
  y.gc = IpVersion{9, 4, 2};
  y.noretry = noretry;
  return {x, y};
}

struct Fixture {
  drivertest::DmaArena arena;
  Memory memory;
  std::vector<SvmProcessGpu> gpus;
  AmdCoreSvmRanges svm;
  explicit Fixture(std::vector<SvmProcessGpu> g = two_gpus(), bool disabled = false)
      : gpus(g), svm(arena, memory, ArrayView<const SvmProcessGpu>(gpus.data(), gpus.size()), 12, 9, disabled) {}
  int set(uint64_t first, uint64_t pages, std::vector<SvmAttribute> attrs) {
    return svm.set_attributes(first, pages, ArrayView<const SvmAttribute>(attrs.data(), attrs.size()));
  }
  int get(uint64_t first, uint64_t pages, std::vector<SvmAttribute>& attrs) {
    return svm.get_attributes(first, pages, ArrayView<SvmAttribute>(attrs.data(), attrs.size()));
  }
};

void test_xnack_rules() {
  SvmProcessGpu g;
  g.gc = IpVersion{8, 0, 3};
  CHECK(!svm_gpu_considered(g.gc));
  CHECK(svm_gpu_allows_xnack(g, true));
  g.gc = IpVersion{9, 4, 2};
  CHECK(svm_gpu_allows_xnack(g, true));        // per-process choice
  g.gc = IpVersion{9, 5, 0};
  CHECK(svm_gpu_allows_xnack(g, true));
  g.gc = IpVersion{10, 1, 1};
  g.noretry = false;
  CHECK(!svm_gpu_allows_xnack(g, true));
  CHECK(svm_gpu_allows_xnack(g, false));
  g.gc = IpVersion{10, 1, 0};
  CHECK(svm_gpu_allows_xnack(g, true));
  g.noretry = true;
  CHECK(!svm_gpu_allows_xnack(g, true));
  g.gc = IpVersion{9, 0, 1};
  CHECK(!svm_gpu_allows_xnack(g, true));
  g.noretry = false;
  CHECK(svm_gpu_allows_xnack(g, true));

  std::vector<SvmProcessGpu> list = two_gpus(false);
  CHECK(svm_default_xnack(ArrayView<const SvmProcessGpu>(list.data(), list.size())));
  list[1].noretry = true;
  CHECK(!svm_default_xnack(ArrayView<const SvmProcessGpu>(list.data(), list.size())));
  list[1].gc = IpVersion{8, 0, 0};   // not considered
  CHECK(svm_default_xnack(ArrayView<const SvmProcessGpu>(list.data(), list.size())));
  list[0].gc = IpVersion{11, 0, 0};
  CHECK(!svm_default_xnack(ArrayView<const SvmProcessGpu>(list.data(), list.size())));
}

void test_set_mode() {
  Fixture f;
  CHECK(!f.svm.xnack_enabled());   // noretry everywhere
  int32_t current = -5;
  CHECK(f.svm.set_xnack_mode(-1, true, &current) == 0 && current == 0);
  CHECK(f.svm.set_xnack_mode(1, true, &current) == uapi_err::kEbusy);
  CHECK(f.svm.set_xnack_mode(1, false, &current) == 0 && current == 1);
  CHECK(f.svm.xnack_enabled());
  CHECK(f.svm.set_xnack_mode(0, false, &current) == 0 && current == 0);

  std::vector<SvmProcessGpu> gpus = two_gpus();
  gpus[1].gc = IpVersion{11, 0, 0};
  Fixture g(gpus);
  CHECK(g.svm.set_xnack_mode(1, false, &current) == uapi_err::kEperm);
  CHECK(!g.svm.xnack_enabled());
  CHECK(g.svm.set_xnack_mode(0, true, &current) == uapi_err::kEbusy);   // even an unchanged mode while queues exist

  // Through the ioctl: a query writes the mode back, a set leaves the argument alone.
  uint8_t args[4];
  int32_t q = -1;
  memcpy(args, &q, 4);
  CHECK(f.svm.ioctl_set_xnack_mode(ByteView(args, 4), false) == 0);
  int32_t back;
  memcpy(&back, args, 4);
  CHECK(back == 0);
  q = 1;
  memcpy(args, &q, 4);
  CHECK(f.svm.ioctl_set_xnack_mode(ByteView(args, 4), false) == 0);
  memcpy(&back, args, 4);
  CHECK(back == 1 && f.svm.xnack_enabled());
  CHECK(f.svm.ioctl_set_xnack_mode(ByteView(args, 3), false) == uapi_err::kEinval);
}

void test_set_split_and_gaps() {
  Fixture f;
  // [100, 199] preferred A, then [150, 249] access B: three ranges.
  CHECK(f.set(100, 100, {{a::kKfdIoctlSvmAttrPreferredLoc, kGpuA}}) == 0);
  CHECK(f.svm.count() == 1);
  CHECK(f.memory.calls.empty());   // nothing to map, nothing to migrate
  CHECK(f.set(150, 100, {{a::kKfdIoctlSvmAttrAccess, kGpuB}}) == 0);
  CHECK(f.svm.count() == 3);
  Optional<SvmRange> r1 = f.svm.range_at(120), r2 = f.svm.range_at(160), r3 = f.svm.range_at(230);
  CHECK(r1 && r1.value().first_page == 100 && r1.value().last_page == 149 && r1.value().preferred == kGpuA && r1.value().access == 0);
  CHECK(r2 && r2.value().first_page == 150 && r2.value().last_page == 199 && r2.value().preferred == kGpuA &&
        r2.value().access == 2);
  CHECK(r3 && r3.value().first_page == 200 && r3.value().last_page == 249 && r3.value().preferred == kUndef &&
        r3.value().access == 2 && r3.value().flags == kSvmDefaultFlags && r3.value().granularity == 9);
  CHECK(r1.value().id != r2.value().id && r2.value().id != r3.value().id);
  // Without XNACK the GPUs that gained access are mapped up front, once per range.
  CHECK(f.memory.count('p') == 2);
  CHECK(f.memory.calls[0].first == 150 && f.memory.calls[0].last == 199 && f.memory.calls[0].arg == 2);
  CHECK(f.memory.calls[1].first == 200 && f.memory.calls[1].last == 249);
  CHECK(!f.svm.range_at(99).has_value());
  CHECK(!f.svm.range_at(250).has_value());

  // A request spanning a hole between ranges fills it.
  CHECK(f.set(300, 10, {}) == 0);
  CHECK(f.set(240, 80, {{a::kKfdIoctlSvmAttrGranularity, 4}}) == 0);
  CHECK(f.svm.count() == 7);   // 100-149, 150-199, 200-239, 240-249, 250-299, 300-309, 310-319
  CHECK(f.svm.range_at(275).value().granularity == 4);
  CHECK(f.svm.range_at(239).value().granularity == 9);
  CHECK(f.set(240, 1, {{a::kKfdIoctlSvmAttrGranularity, 200}}) == 0);
  CHECK(f.svm.range_at(240).value().granularity == 0x3F);
}

void test_attributes() {
  Fixture f;
  CHECK(f.set(0x1000, 16, {{a::kKfdIoctlSvmAttrAccessInPlace, kGpuA}, {a::kKfdIoctlSvmAttrSetFlags, 0x18}}) == 0);
  SvmRange r = f.svm.range_at(0x1000).value();
  CHECK(r.access == 0 && r.access_in_place == 1 && r.flags == (kSvmDefaultFlags | 0x18));
  CHECK(f.memory.calls.back().kind == 'p' && f.memory.calls.back().arg == 1 && f.memory.calls.back().flags == r.flags);
  CHECK(f.set(0x1000, 16, {{a::kKfdIoctlSvmAttrAccess, kGpuA}, {a::kKfdIoctlSvmAttrClrFlags, 0x8}}) == 0);
  r = f.svm.range_at(0x1000).value();
  CHECK(r.access == 1 && r.access_in_place == 0 && r.flags == (kSvmDefaultFlags | 0x10));
  // Losing access unmaps.
  f.memory.calls.clear();
  CHECK(f.set(0x1000, 16, {{a::kKfdIoctlSvmAttrNoAccess, kGpuA}}) == 0);
  CHECK(f.memory.calls.size() == 1 && f.memory.calls[0].kind == 'u' && f.memory.calls[0].arg == 1);
  // Later attributes win: ACCESS then NO_ACCESS of the same GPU.
  CHECK(f.set(0x1000, 16, {{a::kKfdIoctlSvmAttrAccess, kGpuB}, {a::kKfdIoctlSvmAttrNoAccess, kGpuB}}) == 0);
  CHECK(f.svm.range_at(0x1000).value().access == 0);

  // PREFETCH_LOC migrates once; the next SET does not migrate again.
  f.memory.calls.clear();
  CHECK(f.set(0x1000, 16, {{a::kKfdIoctlSvmAttrPrefetchLoc, kGpuB}}) == 0);
  CHECK(f.memory.count('m') == 1 && f.memory.calls[0].arg == kGpuB);
  CHECK(f.svm.range_at(0x1000).value().actual == kGpuB);
  CHECK(f.set(0x1000, 16, {{a::kKfdIoctlSvmAttrPrefetchLoc, kGpuB}}) == 0);
  CHECK(f.memory.count('m') == 1);
  CHECK(f.set(0x1000, 16, {{a::kKfdIoctlSvmAttrPrefetchLoc, kSvmLocationSystem}}) == 0);
  CHECK(f.memory.count('m') == 2 && f.svm.range_at(0x1000).value().actual == kSvmLocationSystem);
  // A failed migration is returned and the location stays.
  f.memory.migrate_result = -12;
  CHECK(f.set(0x1000, 16, {{a::kKfdIoctlSvmAttrPrefetchLoc, kGpuA}}) == -12);
  CHECK(f.svm.range_at(0x1000).value().actual == kSvmLocationSystem);
  f.memory.migrate_result = 0;
  f.memory.map_result = -14;
  CHECK(f.set(0x1000, 16, {{a::kKfdIoctlSvmAttrAccess, kGpuA}}) == -14);
  CHECK(f.svm.range_at(0x1000).value().access == 1);   // the attribute stays applied

  // Refusals: unknown attribute, unknown GPU, SYSMEM/UNDEFINED as locations are fine.
  size_t before = f.svm.count();
  CHECK(f.set(0x5000, 1, {{8, 0}}) == uapi_err::kEinval);
  CHECK(f.set(0x5000, 1, {{a::kKfdIoctlSvmAttrAccess, 0x9999}}) == uapi_err::kEinval);
  CHECK(f.set(0x5000, 1, {{a::kKfdIoctlSvmAttrPreferredLoc, 0x9999}}) == uapi_err::kEinval);
  CHECK(f.set(0x5000, 1, {{a::kKfdIoctlSvmAttrPreferredLoc, kUndef}, {a::kKfdIoctlSvmAttrPrefetchLoc, kUndef}}) == 0);
  CHECK(f.svm.count() == before + 1);
  CHECK(f.set(0x6000, 0, {}) == uapi_err::kEinval);
  CHECK(f.set(1ull << 52, 1, {}) == uapi_err::kEinval);
  CHECK(f.set((1ull << 52) - 1, 2, {}) == uapi_err::kEinval);
  f.memory.valid = false;
  CHECK(f.set(0x7000, 1, {}) == uapi_err::kEfault);
  CHECK(f.svm.count() == before + 1);

  // A GPU without SVM support cannot be given access.
  std::vector<SvmProcessGpu> gpus = two_gpus();
  gpus[1].svm_supported = false;
  Fixture g(gpus);
  CHECK(g.set(0, 1, {{a::kKfdIoctlSvmAttrAccess, kGpuB}}) == uapi_err::kEinval);
  CHECK(g.set(0, 1, {{a::kKfdIoctlSvmAttrAccess, kGpuA}}) == 0);

  Fixture d(two_gpus(), true);
  CHECK(d.set(0, 1, {}) == uapi_err::kEperm);
  std::vector<SvmAttribute> q = {{a::kKfdIoctlSvmAttrGranularity, 0}};
  CHECK(d.get(0, 1, q) == uapi_err::kEperm);
}

void test_xnack_mapping() {
  Fixture f(two_gpus(false));
  CHECK(f.svm.xnack_enabled());
  // With XNACK new ranges give every supported GPU access, and nothing is mapped up front.
  CHECK(f.set(0, 8, {{a::kKfdIoctlSvmAttrSetFlags, 0x10}}) == 0);
  CHECK(f.svm.range_at(0).value().access == 3);
  CHECK(f.memory.count('p') == 0);
  // GPU_ALWAYS_MAPPED maps even with XNACK.
  CHECK(f.set(0, 8, {{a::kKfdIoctlSvmAttrSetFlags, uapi::kfd::kKfdIoctlSvmFlagGpuAlwaysMapped}}) == 0);
  CHECK(f.memory.count('p') == 1 && f.memory.calls.back().arg == 3);
}

void test_get() {
  Fixture f;
  std::vector<SvmAttribute> q = {{a::kKfdIoctlSvmAttrPreferredLoc, 0}, {a::kKfdIoctlSvmAttrPrefetchLoc, 0},
                                 {a::kKfdIoctlSvmAttrAccess, kGpuA},     {a::kKfdIoctlSvmAttrNoAccess, kGpuB},
                                 {a::kKfdIoctlSvmAttrSetFlags, 0},       {a::kKfdIoctlSvmAttrClrFlags, 0},
                                 {a::kKfdIoctlSvmAttrGranularity, 0}};
  // No range: the defaults.
  CHECK(f.get(0, 4, q) == 0);
  CHECK(q[0].value == kUndef && q[1].value == kUndef);
  CHECK(q[2].type == a::kKfdIoctlSvmAttrNoAccess && q[3].type == a::kKfdIoctlSvmAttrNoAccess);
  CHECK(q[4].value == kSvmDefaultFlags && q[5].value == ~kSvmDefaultFlags && q[6].value == 9);

  CHECK(f.set(0, 4, {{a::kKfdIoctlSvmAttrPreferredLoc, kGpuA}, {a::kKfdIoctlSvmAttrAccess, kGpuA},
                     {a::kKfdIoctlSvmAttrAccessInPlace, kGpuB}, {a::kKfdIoctlSvmAttrSetFlags, 0x20},
                     {a::kKfdIoctlSvmAttrGranularity, 6}}) == 0);
  CHECK(f.set(4, 4, {{a::kKfdIoctlSvmAttrPreferredLoc, kGpuA}, {a::kKfdIoctlSvmAttrAccess, kGpuA},
                     {a::kKfdIoctlSvmAttrAccess, kGpuB}, {a::kKfdIoctlSvmAttrSetFlags, 0x40},
                     {a::kKfdIoctlSvmAttrGranularity, 3}}) == 0);
  q[2] = {a::kKfdIoctlSvmAttrAccess, kGpuA};
  q[3] = {a::kKfdIoctlSvmAttrAccess, kGpuB};
  CHECK(f.get(0, 8, q) == 0);
  CHECK(q[0].value == kGpuA);                                  // the same everywhere
  CHECK(q[1].value == kUndef);
  CHECK(q[2].type == a::kKfdIoctlSvmAttrAccess);              // ACCESS on both
  CHECK(q[3].type == a::kKfdIoctlSvmAttrNoAccess);            // in place on one, access on the other: neither on all
  CHECK(q[4].value == kSvmDefaultFlags);                       // AND
  CHECK(q[5].value == ~(kSvmDefaultFlags | 0x60u));            // NOR
  CHECK(q[6].value == 3);                                      // the smallest
  q[3] = {a::kKfdIoctlSvmAttrAccess, kGpuB};
  CHECK(f.get(0, 4, q) == 0);
  CHECK(q[3].type == a::kKfdIoctlSvmAttrAccessInPlace);
  // Locations that differ, or an undefined one in between, give undefined.
  CHECK(f.set(4, 4, {{a::kKfdIoctlSvmAttrPreferredLoc, kGpuB}}) == 0);
  CHECK(f.get(0, 8, q) == 0 && q[0].value == kUndef);
  CHECK(f.set(4, 4, {{a::kKfdIoctlSvmAttrPreferredLoc, kUndef}}) == 0);
  CHECK(f.set(8, 4, {{a::kKfdIoctlSvmAttrPreferredLoc, kGpuA}}) == 0);
  CHECK(f.get(0, 12, q) == 0 && q[0].value == kUndef);
  // Refusals before anything is written.
  std::vector<SvmAttribute> bad = {{a::kKfdIoctlSvmAttrGranularity, 77}, {9, 0}};
  CHECK(f.get(0, 1, bad) == uapi_err::kEinval && bad[0].value == 77);
  bad = {{a::kKfdIoctlSvmAttrGranularity, 77}, {a::kKfdIoctlSvmAttrAccess, 0x9999}};
  CHECK(f.get(0, 1, bad) == uapi_err::kEinval && bad[0].value == 77);
  f.memory.valid = false;
  CHECK(f.get(0, 1, q) == uapi_err::kEfault);
  CHECK(f.get(0, 0, q) == uapi_err::kEinval);
}

std::vector<uint8_t> svm_request(uint64_t start, uint64_t size, uint32_t op, std::vector<SvmAttribute> attrs) {
  std::vector<uint8_t> b(24 + 8 * attrs.size());
  uint32_t n = uint32_t(attrs.size());
  memcpy(&b[0], &start, 8);
  memcpy(&b[8], &size, 8);
  memcpy(&b[16], &op, 4);
  memcpy(&b[20], &n, 4);
  for (size_t i = 0; i < attrs.size(); ++i) {
    memcpy(&b[24 + 8 * i], &attrs[i].type, 4);
    memcpy(&b[28 + 8 * i], &attrs[i].value, 4);
  }
  return b;
}

void test_ioctl() {
  Fixture f;
  std::vector<uint8_t> set = svm_request(0x100000, 0x4000, 0, {{a::kKfdIoctlSvmAttrPreferredLoc, kGpuB}});
  CHECK(f.svm.ioctl_svm(ByteView(set.data(), set.size())) == 0);
  SvmRange r = f.svm.range_at(0x100).value();
  CHECK(r.first_page == 0x100 && r.last_page == 0x103 && r.preferred == kGpuB);
  std::vector<uint8_t> get = svm_request(0x100000, 0x4000, 1, {{a::kKfdIoctlSvmAttrPreferredLoc, 0}, {a::kKfdIoctlSvmAttrAccess, kGpuA}});
  CHECK(f.svm.ioctl_svm(ByteView(get.data(), get.size())) == 0);
  uint32_t v;
  memcpy(&v, &get[28], 4);
  CHECK(v == kGpuB);
  memcpy(&v, &get[32], 4);
  CHECK(v == a::kKfdIoctlSvmAttrNoAccess);

  std::vector<uint8_t> b = svm_request(0x100001, 0x4000, 0, {});
  CHECK(f.svm.ioctl_svm(ByteView(b.data(), b.size())) == uapi_err::kEinval);   // unaligned start
  b = svm_request(0x100000, 0x4001, 0, {});
  CHECK(f.svm.ioctl_svm(ByteView(b.data(), b.size())) == uapi_err::kEinval);
  b = svm_request(0x100000, 0, 0, {});
  CHECK(f.svm.ioctl_svm(ByteView(b.data(), b.size())) == uapi_err::kEinval);
  b = svm_request(0xFFFFFFFFFFFFF000ull, 0x2000, 0, {});
  CHECK(f.svm.ioctl_svm(ByteView(b.data(), b.size())) == uapi_err::kEinval);
  b = svm_request(0x100000, 0x1000, 2, {});
  CHECK(f.svm.ioctl_svm(ByteView(b.data(), b.size())) == uapi_err::kEinval);   // unknown op
  b = svm_request(0x100000, 0x1000, 0, {{a::kKfdIoctlSvmAttrGranularity, 1}});
  b[20] = 2;                                                                     // more attributes than were copied
  CHECK(f.svm.ioctl_svm(ByteView(b.data(), b.size())) == uapi_err::kEinval);

  // Every truncation and every bit flip of a GET request: no crash, no read or write outside the buffer.
  std::vector<uint8_t> base = svm_request(0x100000, 0x8000, 1, {{a::kKfdIoctlSvmAttrPreferredLoc, 0}, {a::kKfdIoctlSvmAttrAccess, kGpuA},
                                                                {a::kKfdIoctlSvmAttrGranularity, 0}});
  for (size_t n = 0; n < base.size(); ++n) {
    std::vector<uint8_t> t(base.begin(), base.begin() + n);
    CHECK(f.svm.ioctl_svm(ByteView(t.data(), t.size())) != 0);
  }
  for (size_t bit = 0; bit < base.size() * 8; ++bit) {
    std::vector<uint8_t> t = base;
    t[bit / 8] ^= uint8_t(1u << (bit % 8));
    (void)f.svm.ioctl_svm(ByteView(t.data(), t.size()));
  }
}

void test_remove_and_fault_path() {
  Fixture f;
  CHECK(f.set(100, 100, {{a::kKfdIoctlSvmAttrAccess, kGpuA}}) == 0);
  f.memory.calls.clear();
  CHECK(f.svm.remove(120, 129) == 0);
  CHECK(f.svm.count() == 2);
  CHECK(f.memory.calls.size() == 1 && f.memory.calls[0].kind == 'u' && f.memory.calls[0].first == 120 &&
        f.memory.calls[0].last == 129 && f.memory.calls[0].arg == 1);
  CHECK(!f.svm.range_at(125).has_value());
  CHECK(f.svm.range_at(119).value().last_page == 119 && f.svm.range_at(130).value().first_page == 130);
  CHECK(f.svm.remove(0, 1000) == 0 && f.svm.count() == 0);
  CHECK(f.svm.remove(5, 4) == uapi_err::kEinval);

  CHECK(f.set(100, 10, {{a::kKfdIoctlSvmAttrAccessInPlace, kGpuB}, {a::kKfdIoctlSvmAttrPreferredLoc, kGpuA}}) == 0);
  SvmRangeInfo info;
  CHECK(f.svm.find(105, kGpuB, &info));
  CHECK(info.first_page == 100 && info.last_page == 109 && !info.access && info.access_in_place && info.preferred == kGpuA);
  CHECK(f.svm.find(105, kGpuA, &info) && !info.access && !info.access_in_place);
  CHECK(!f.svm.find(110, kGpuA, &info));
  f.svm.set_actual(info.id, kGpuB);
  f.svm.set_validated(info.id, 1234);
  f.svm.set_skip_recovery(info.id, true);
  CHECK(f.svm.find(100, kGpuB, &info) && info.actual == kGpuB && info.validated_us == 1234 && info.skip_recovery);
  f.svm.set_actual(999999, 0);   // unknown IDs are ignored

  // An unregistered range over the CPU mapping, clipped to its neighbours.
  CHECK(f.set(200, 10, {}) == 0);
  CHECK(f.svm.create_unregistered(50, 300, 150, kGpuA, &info) == 0);
  CHECK(info.first_page == 110 && info.last_page == 199 && info.granularity == 9 && info.preferred == kUndef);
  CHECK(f.svm.create_unregistered(50, 300, 150, kGpuA, &info) == uapi_err::kEexist);
  CHECK(f.svm.create_unregistered(50, 60, 70, kGpuA, &info) == uapi_err::kEinval);
  CHECK(f.svm.create_unregistered(60, 50, 55, kGpuA, &info) == uapi_err::kEinval);
  CHECK(f.svm.create_unregistered(0, 1000, 20, kGpuA, &info) == 0 && info.first_page == 0 && info.last_page == 99);
}

void test_out_of_memory() {
  for (uint32_t n = 0; n < 32; ++n) {
    Fixture f;
    CHECK(f.set(100, 10, {}) == 0);
    CHECK(f.set(300, 10, {}) == 0);
    uint64_t live = f.arena.live_heap_allocations();
    f.arena.fail_after(n);
    std::vector<uint8_t> req = svm_request(90 << 12, 300 << 12, 0, {{a::kKfdIoctlSvmAttrGranularity, 5}});
    int r = f.svm.ioctl_svm(ByteView(req.data(), req.size()));
    f.arena.clear_failures();
    if (r == 0) {
      CHECK(f.svm.count() == 5);
      CHECK(f.svm.range_at(200).value().granularity == 5);
      break;
    }
    CHECK(r == uapi_err::kEnomem);
    // Nothing changed: the same two ranges with their attributes.
    CHECK(f.svm.count() == 2);
    CHECK(f.svm.range_at(105).value().granularity == 9);
    CHECK(f.arena.live_heap_allocations() == live);
  }
}

void test_threads() {
  Fixture f;
  std::atomic<bool> stop{false};
  std::atomic<uint64_t> found{0};
  std::atomic<int> bad{0};
  std::vector<std::thread> readers;
  for (int t = 0; t < 4; ++t) {
    readers.emplace_back([&, t] {
      SvmRangeInfo info;
      while (!stop.load()) {
        for (uint64_t p = 0; p < 1024; p += 7) {
          if (f.svm.find(p + t, kGpuA, &info)) {
            if (info.first_page > p + t || info.last_page < p + t) ++bad;
            ++found;
          }
        }
      }
    });
  }
  for (int i = 0; i < 400; ++i) {
    uint64_t first = uint64_t(i * 37) % 1000;
    if (i % 3 == 2) {
      (void)f.svm.remove(first, first + 20);
    } else {
      (void)f.set(first, 24, {{a::kKfdIoctlSvmAttrGranularity, uint32_t(i % 10)}});
    }
  }
  stop = true;
  for (std::thread& t : readers) t.join();
  CHECK(found.load() > 0);
  CHECK(bad.load() == 0);
  // The list stays sorted and free of overlaps.
  uint64_t last = 0;
  bool first = true;
  for (uint64_t p = 0; p < 2048; ++p) {
    Optional<SvmRange> r = f.svm.range_at(p);
    if (!r) continue;
    CHECK(r.value().first_page <= p && r.value().last_page >= p);
    if (!first) CHECK(r.value().first_page > last || r.value().last_page == last);
    last = r.value().last_page;
    first = false;
  }
}

}  // namespace

int main() {
  test_xnack_rules();
  test_set_mode();
  test_set_split_and_gaps();
  test_attributes();
  test_xnack_mapping();
  test_get();
  test_ioctl();
  test_remove_and_fault_path();
  test_out_of_memory();
  test_threads();
  if (g_failed) {
    printf("AmdCoreSvmTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdCoreSvmTest: all passed\n");
  return 0;
}
