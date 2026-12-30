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

// Host test of the host1x clients' address spaces (Tegra.md 9.1, 10.6, 7.5) against the IOMMU model of tests/FakeNvTegraSmmu.hpp: the IOVA ranges
// (page rounding, alignment, refusals undone, unknown unmaps); the usable range (aperture cut to the DMA mask); the shared domain's layout with the
// top-64-MiB carveout and its counted attaches; the `iommu-map` parser with truncation, bit flips and every malformed form; the memory-context pool
// (one context per process, EBUSY, a fresh domain per owner, every failure undone); Tegra DRM with the shared domain (GEM objects mapped, relocations
// carrying IOVAs) and with memory contexts (CHANNEL_MAP into the process's own domain, the job's SETSTRMID, mappings kept until the last job is done);
// an engine whose firmware is mapped into the carveout and fetched through the IOMMU; and the host1x instance setting all of it up from the bus.
//
// Run: tests/run_host_tests.sh NvTegraIommuTest
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <map>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "DriverEventLog.hpp"
#include "FakeDriverTime.hpp"
#include "FakeNvTegraEngine.hpp"
#include "FakeNvTegraFirmware.hpp"
#include "FakeNvTegraHost1x.hpp"
#include "FakeNvTegraSmmu.hpp"
#include "FakePlatformBus.hpp"
#include "FakeResourceControl.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraDrm.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraEngine.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraIommu.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraRegistration.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraUapi.hpp"

using namespace hardware;
using namespace hardware::nv_tegra;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

namespace E = uapi_err;
using RefKind = driver::PlatformReferenceKind;

constexpr uint32_t kSmmu = 9;          // the IOMMU's phandle in these tests
constexpr uint64_t kMiB = 1ull << 20;

std::vector<uint8_t> be32s(std::initializer_list<uint32_t> cells) {
  std::vector<uint8_t> out;
  for (uint32_t v : cells) {
    for (int s = 24; s >= 0; s -= 8) out.push_back(static_cast<uint8_t>(v >> s));
  }
  return out;
}

// ---------------------------------------------------------------------------------------------------------------------------------- ranges

void test_range() {
  FakeNvTegraSmmu iommu;
  INvTegraIommuDomain* domain = iommu.create_domain(kSmmu);
  NvTegraIovaRange range;
  CHECK(!range.initialize(*domain, 0x1000, 0));                 // empty
  CHECK(!range.initialize(*domain, 0x1800, 0x10000));           // misaligned start
  CHECK(!range.initialize(*domain, 0x1000, 0x10800));           // misaligned size
  CHECK(range.initialize(*domain, 0x100000, 0x40000) && range.page_bytes() == 4096);
  uint64_t iova = 0;
  CHECK(!range.map(0x8000'0800, 0x1000, kIommuRead, &iova));     // physical not on a page
  CHECK(!range.map(0x8000'0000, 0, kIommuRead, &iova));          // nothing
  CHECK(!range.map(0x8000'0000, 0x1000, 0, &iova));              // no access
  CHECK(!range.map(0x8000'0000, 0x1000, 4, &iova));              // an unknown access bit
  CHECK(!range.map(0x8000'0000, ~uint64_t{0} - 10, kIommuRead, &iova));   // rounding would wrap
  CHECK(range.mappings() == 0 && iommu.map_calls == 0);
  // Rounded up to whole pages, page-aligned, inside the range.
  CHECK(range.map(0x8000'0000, 0x1001, kIommuReadWrite, &iova) && iova == 0x100000);
  FakeNvTegraSmmu::Domain* d = iommu.domain(0);
  CHECK(d->maps.size() == 1 && d->maps[0x100000].bytes == 0x2000 && d->maps[0x100000].physical == 0x8000'0000 && d->maps[0x100000].access == 3);
  uint64_t second = 0;
  CHECK(range.map(0x9000'0000, 0x3000, kIommuRead, &second) && second == 0x102000);
  // No room: the domain is not asked.
  const uint32_t calls = iommu.map_calls;
  CHECK(!range.map(0xA000'0000, 0x40000, kIommuRead, &iova) && iommu.map_calls == calls);
  // The domain refuses: the IOVA is given back.
  iommu.refuse_maps = true;
  const uint64_t free_before = range.free_bytes();
  CHECK(!range.map(0xA000'0000, 0x1000, kIommuRead, &iova) && range.free_bytes() == free_before && range.mappings() == 2);
  iommu.refuse_maps = false;
  // Unmap: only the start of a mapping; then the IOVA is free again (lowest first).
  CHECK(!range.unmap(0x101000) && !range.unmap(0x200000));
  CHECK(range.unmap(0x100000) && !range.unmap(0x100000) && d->maps.size() == 1 && iommu.tlb_flushes == 1);
  CHECK(range.map(0xB000'0000, 0x2000, kIommuWrite, &iova) && iova == 0x100000);
  // The RAII mapping unmaps when it goes, and moves.
  {
    NvTegraIovaMapping m;
    CHECK(!m.mapped() && m.map(range, 0xC000'0000, 0x1000, kIommuRead) && m.mapped());
    const uint64_t at = m.iova();
    NvTegraIovaMapping moved(static_cast<NvTegraIovaMapping&&>(m));
    CHECK(!m.mapped() && moved.mapped() && moved.iova() == at && range.mappings() == 3);
    NvTegraIovaMapping other;
    other = static_cast<NvTegraIovaMapping&&>(moved);
    CHECK(!moved.mapped() && other.iova() == at);
    // A failed map leaves nothing behind (and drops what was held).
    iommu.refuse_maps = true;
    CHECK(!other.map(range, 0xC000'0000, 0x1000, kIommuRead) && !other.mapped() && range.mappings() == 2);
    iommu.refuse_maps = false;
  }
  CHECK(range.mappings() == 2);
  CHECK(range.unmap(second) && range.unmap(0x100000) && range.mappings() == 0 && d->maps.empty());
  // A larger IOMMU page: alignment and rounding follow it.
  FakeNvTegraSmmu big;
  big.page_bytes = 64 * 1024;
  INvTegraIommuDomain* bd = big.create_domain(kSmmu);
  NvTegraIovaRange br;
  CHECK(!br.initialize(*bd, 0x1000, 0x100000) && br.initialize(*bd, 0x10000, 0x100000));
  CHECK(!br.map(0x8000'1000, 0x1000, kIommuRead, &iova));
  CHECK(br.map(0x8001'0000, 0x1000, kIommuRead, &iova) && iova == 0x10000 && big.domain(0)->maps[0x10000].bytes == 0x10000);
  CHECK(br.unmap(iova));
  // A domain with a page size that is not a power of two (or below 4 KiB) is refused.
  FakeNvTegraSmmu odd;
  odd.page_bytes = 3000;
  NvTegraIovaRange orange;
  CHECK(!orange.initialize(*odd.create_domain(kSmmu), 0, 0x100000));
  iommu.destroy_domain(domain);
  big.destroy_domain(bd);
  CHECK(iommu.violations.empty() && big.violations.empty());
}

void test_usable_range() {
  FakeNvTegraSmmu iommu;
  INvTegraIommuDomain* d = iommu.create_domain(kSmmu);
  uint64_t start = 0, bytes = 0;
  // Aperture [0, 2^40) cut to a 32-bit DMA mask.
  CHECK(iova_usable_range(*d, 32, &start, &bytes) && start == 0 && bytes == 1ull << 32);
  CHECK(iova_usable_range(*d, 39, &start, &bytes) && bytes == 1ull << 39);
  CHECK(iova_usable_range(*d, 64, &start, &bytes) && bytes == 1ull << 40);
  CHECK(!iova_usable_range(*d, 0, &start, &bytes));
  // An aperture that does not start on a page, and one that ends inside a page.
  iommu.aperture_start = 0x1234;
  iommu.aperture_last = 0x10'0fff + 0x800;
  CHECK(iova_usable_range(*d, 64, &start, &bytes) && start == 0x2000 && start + bytes == 0x10'1000);
  // An aperture above the DMA mask: nothing usable.
  iommu.aperture_start = 1ull << 33;
  iommu.aperture_last = (1ull << 34) - 1;
  CHECK(!iova_usable_range(*d, 32, &start, &bytes));
  // The whole 64-bit space: the last page is left out (no exclusive end).
  iommu.aperture_start = 0;
  iommu.aperture_last = ~uint64_t{0};
  CHECK(iova_usable_range(*d, 64, &start, &bytes) && start == 0 && bytes == ~uint64_t{0} - 4095);
  iommu.destroy_domain(d);
}

void test_space() {
  {
    FakeNvTegraSmmu iommu;
    iommu.refuse_create = true;
    NvTegraIovaSpace space;
    CHECK(space.initialize(iommu, kSmmu, 32) == NvTegraIovaSpace::Error::NoDomain && !space.ready());
  }
  {
    // 64 MiB of aperture is no larger than the carveout.
    FakeNvTegraSmmu iommu;
    iommu.aperture_last = 64 * kMiB - 1;
    NvTegraIovaSpace space;
    CHECK(space.initialize(iommu, kSmmu, 32) == NvTegraIovaSpace::Error::TooSmall && !space.ready() && iommu.live_domains() == 0);
    iommu.aperture_start = 1ull << 40;
    iommu.aperture_last = (1ull << 41) - 1;
    CHECK(space.initialize(iommu, kSmmu, 32) == NvTegraIovaSpace::Error::Range && iommu.live_domains() == 0);
  }
  FakeNvTegraSmmu iommu;
  NvTegraIovaSpace space;
  CHECK(space.initialize(iommu, kSmmu, 32) == NvTegraIovaSpace::Error::None && space.ready() && space.provider() == kSmmu);
  // 9.1: the range is the aperture masked to the DMA mask; the top 64 MiB is the carveout, the rest the GEM objects'.
  NvTegraIovaRange& buffers = space.region(NvTegraIovaSpace::Region::Buffers);
  NvTegraIovaRange& carveout = space.region(NvTegraIovaSpace::Region::Carveout);
  CHECK(buffers.start() == 0 && buffers.bytes() == (1ull << 32) - 64 * kMiB);
  CHECK(carveout.start() == (1ull << 32) - 64 * kMiB && carveout.bytes() == 64 * kMiB);
  NvTegraIovaMapping a, b;
  CHECK(space.map(NvTegraIovaSpace::Region::Carveout, a, 0x8000'0000, 0x5000, kIommuRead) && a.iova() == carveout.start());
  CHECK(space.map(NvTegraIovaSpace::Region::Buffers, b, 0x9000'0000, 0x1000, kIommuReadWrite) && b.iova() == 0);
  // More than the carveout holds.
  NvTegraIovaMapping c;
  CHECK(!space.map(NvTegraIovaSpace::Region::Carveout, c, 0xA000'0000, 64 * kMiB, kIommuRead) && !c.mapped());
  // Attaches: of this IOMMU only, counted per master.
  const driver::PlatformReference vic = nv_tegra_smmu_reference(kSmmu, 0x14), other = nv_tegra_smmu_reference(kSmmu + 1, 0x14);
  CHECK(!space.attach(other));
  driver::PlatformReference not_iommu = vic;
  not_iommu.kind = RefKind::Clock;
  CHECK(!space.attach(not_iommu));
  CHECK(space.attach(vic) && space.attach(vic) && space.attached() == 1 && iommu.domain_of(0x14) == iommu.domain(0));
  space.detach(vic);
  CHECK(iommu.domain_of(0x14) != nullptr);   // one client still behind it
  space.detach(vic);
  CHECK(iommu.domain_of(0x14) == nullptr && space.attached() == 0);
  space.detach(vic);   // (not attached: nothing)
  iommu.refuse_attach = true;
  CHECK(!space.attach(vic) && space.attached() == 0);
  iommu.refuse_attach = false;
  // The table holds kMaxAttached masters.
  for (uint32_t i = 0; i < NvTegraIovaSpace::kMaxAttached; ++i) CHECK(space.attach(nv_tegra_smmu_reference(kSmmu, 0x100 + i)));
  CHECK(!space.attach(nv_tegra_smmu_reference(kSmmu, 0x200)));
  a.reset();
  b.reset();
  // Shutdown detaches everyone and destroys the domain.
  space.shutdown();
  CHECK(!space.ready() && iommu.live_domains() == 0 && iommu.destroyed == 1);
  CHECK(iommu.violations.empty());
  // A 40-bit host1x (Tegra186+) gets the whole aperture.
  NvTegraIovaSpace wide;
  CHECK(wide.initialize(iommu, kSmmu, 40) == NvTegraIovaSpace::Error::None);
  CHECK(wide.region(NvTegraIovaSpace::Region::Carveout).start() == (1ull << 40) - 64 * kMiB);
}

// ---------------------------------------------------------------------------------------------------------------------------------- iommu-map

void test_iommu_map() {
  NvTegraContextDevice out[kMaxContextDevices];
  ArrayView<NvTegraContextDevice> view(out, kMaxContextDevices);
  uint32_t count = 0;
  // Tegra234-style: one entry per context device.
  std::vector<uint8_t> map = be32s({0, kSmmu, 0x40, 1, 1, kSmmu, 0x41, 1, 2, kSmmu, 0x42, 1});
  CHECK(parse_iommu_map(ConstByteView(map.data(), map.size()), view, &count) && count == 3);
  CHECK(out[0].provider == kSmmu && out[0].stream_id == 0x40 && out[2].stream_id == 0x42);
  // An entry of several ids: one device per id.
  map = be32s({0, kSmmu, 0x60, 4, 8, kSmmu + 1, 0x70, 2});
  CHECK(parse_iommu_map(ConstByteView(map.data(), map.size()), view, &count) && count == 6);
  CHECK(out[3].stream_id == 0x63 && out[4].provider == kSmmu + 1 && out[5].stream_id == 0x71);
  // Malformed: empty, not whole entries, zero count, no phandle, ids or stream IDs past 0xffff, overlapping ids, too many devices.
  auto bad = [&](const std::vector<uint8_t>& bytes) {
    count = 99;
    const bool parsed = parse_iommu_map(ConstByteView(bytes.data(), bytes.size()), view, &count);
    return !parsed && count == 0;
  };
  CHECK(bad({}));
  CHECK(bad(be32s({0, kSmmu, 0x40})));
  CHECK(bad(be32s({0, kSmmu, 0x40, 0})));
  CHECK(bad(be32s({0, 0, 0x40, 1})));
  CHECK(bad(be32s({0, kSmmu, 0xFFFF, 2})));
  CHECK(bad(be32s({0xFFFF, kSmmu, 0x40, 2})));
  CHECK(bad(be32s({0, kSmmu, 0x10000, 1})));
  CHECK(bad(be32s({0, kSmmu, 0x40, 0xFFFFFFFFu})));
  CHECK(bad(be32s({0, kSmmu, 0x40, 4, 3, kSmmu, 0x50, 1})));   // id 3 twice
  CHECK(bad(be32s({0, kSmmu, 0x40, kMaxContextDevices + 1})));
  CHECK(!parse_iommu_map(ConstByteView(map.data(), map.size()), ArrayView<NvTegraContextDevice>(out, 5), &count) && count == 0);
  // The exact limits are accepted.
  const std::vector<uint8_t> top = be32s({0xFFFF, kSmmu, 0xFFFF, 1});
  CHECK(parse_iommu_map(ConstByteView(top.data(), top.size()), view, &count) && count == 1 && out[0].stream_id == 0xFFFF);
  // Truncation of a good property at every length: only whole entries parse.
  const std::vector<uint8_t> good = be32s({0, kSmmu, 0x40, 2, 2, kSmmu, 0x50, 3});
  for (size_t n = 0; n < good.size(); ++n) {
    const bool parsed = parse_iommu_map(ConstByteView(good.data(), n), view, &count);
    CHECK(parsed == (n == 16) && (parsed ? count == 2 : count == 0));
  }
  // Every bit flip: either refused, or a list that still obeys the rules.
  for (size_t bit = 0; bit < good.size() * 8; ++bit) {
    std::vector<uint8_t> flipped = good;
    flipped[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    if (!parse_iommu_map(ConstByteView(flipped.data(), flipped.size()), view, &count)) {
      CHECK(count == 0);
      continue;
    }
    CHECK(count >= 1 && count <= kMaxContextDevices);
    for (uint32_t i = 0; i < count; ++i) CHECK(out[i].provider != 0 && out[i].stream_id <= kMaxStreamId);
  }
}

// ---------------------------------------------------------------------------------------------------------------------------------- contexts

void test_memory_contexts() {
  DmaArena arena;
  FakeNvTegraSmmu iommu;
  NvTegraMemoryContexts pool;
  const NvTegraContextDevice devices[] = {{kSmmu, 0x40}, {kSmmu, 0x41}};
  CHECK(!pool.initialize(iommu, arena, ArrayView<const NvTegraContextDevice>(), 40));
  CHECK(!pool.initialize(iommu, arena, ArrayView<const NvTegraContextDevice>(devices, 2), 0));
  SharedPointer<NvTegraMemoryContextLease> lease;
  CHECK(pool.acquire(1, &lease) == E::kEnodev && !lease);
  CHECK(pool.initialize(iommu, arena, ArrayView<const NvTegraContextDevice>(devices, 2), 40) && pool.count() == 2);
  // Process 100 gets device 0 with a domain of its own, attached by the stream ID; a second hold of 100 shares it.
  SharedPointer<NvTegraMemoryContextLease> a1, a2, b, c;
  CHECK(pool.acquire(100, &a1) == 0 && a1->stream_id() == 0x40 && iommu.live_domains() == 1 && iommu.domain_of(0x40) != nullptr);
  CHECK(pool.acquire(100, &a2) == 0 && &a2->context() == &a1->context() && iommu.live_domains() == 1);
  CHECK(a1->context().owner() == 100 && a1->context().range().start() == 0 && a1->context().range().bytes() == 1ull << 40);
  CHECK(pool.acquire(200, &b) == 0 && b->stream_id() == 0x41 && iommu.live_domains() == 2 && iommu.domain_of(0x41) != iommu.domain_of(0x40));
  // Every device held by another process.
  CHECK(pool.acquire(300, &c) == E::kEbusy && !c && pool.in_use() == 2);
  // A mapping in a context holds it; the context's domain goes with the last hold.
  {
    SharedPointer<NvTegraContextMapping> m = SharedPointer<NvTegraContextMapping>::make(arena);
    m->lease = b;
    CHECK(m->mapping.map(b->context().range(), 0x8000'0000, 0x1000, kIommuRead));
    uint64_t bus = 0;
    CHECK(iommu.translate(0x41, m->mapping.iova(), &bus) && bus == 0x8000'0000);
    CHECK(!iommu.translate(0x40, m->mapping.iova(), &bus));   // process 100 does not see it
    b = SharedPointer<NvTegraMemoryContextLease>();
    CHECK(pool.in_use() == 2 && iommu.domain_of(0x41) != nullptr);
  }
  CHECK(pool.in_use() == 1 && iommu.domain_of(0x41) == nullptr && iommu.live_domains() == 1);
  // Process 300 now gets device 1, with a new (empty) domain.
  const uint32_t created = iommu.created;
  CHECK(pool.acquire(300, &c) == 0 && c->stream_id() == 0x41 && iommu.created == created + 1 && iommu.domain_of(0x41)->maps.empty());
  c = SharedPointer<NvTegraMemoryContextLease>();
  a1 = SharedPointer<NvTegraMemoryContextLease>();
  CHECK(pool.in_use() == 1);
  a2 = SharedPointer<NvTegraMemoryContextLease>();
  CHECK(pool.in_use() == 0 && iommu.live_domains() == 0);
  // Failures, each leaving nothing: no domain, the IOMMU refusing the stream ID, an unusable aperture.
  iommu.refuse_create = true;
  CHECK(pool.acquire(400, &c) == E::kEnomem && !c);
  iommu.refuse_create = false;
  iommu.refuse_attach = true;
  CHECK(pool.acquire(400, &c) == E::kEnomem && !c && iommu.live_domains() == 0);
  iommu.refuse_attach = false;
  iommu.aperture_start = 1ull << 41;
  iommu.aperture_last = (1ull << 42) - 1;
  CHECK(pool.acquire(400, &c) == E::kEnomem && iommu.live_domains() == 0);
  iommu.aperture_start = 0;
  iommu.aperture_last = (1ull << 40) - 1;
  // Out of memory for the context or the lease.
  for (uint32_t n = 0; n < 4; ++n) {
    arena.fail_after(n);
    const int e = pool.acquire(500, &c);
    arena.clear_failures();
    if (e == 0) {
      CHECK(c && iommu.live_domains() == 1);
      c = SharedPointer<NvTegraMemoryContextLease>();
      break;
    }
    CHECK(e == E::kEnomem && !c && iommu.live_domains() == 0 && pool.in_use() == 0);
  }
  CHECK(iommu.live_domains() == 0);
  pool.shutdown();
  CHECK(pool.count() == 0 && iommu.violations.empty());
}

// ---------------------------------------------------------------------------------------------------------------------------------- Tegra DRM

class FakeUser final : public INvTegraUserMemory {
 public:
  uint64_t add(const std::vector<uint8_t>& bytes) {
    const uint64_t address = next_;
    regions_[address] = bytes;
    next_ += (bytes.size() + 0xFFF) / 0x1000 * 0x1000 + 0x1000;
    return address;
  }
  uint64_t add_words(const std::vector<uint32_t>& words) {
    std::vector<uint8_t> bytes(words.size() * 4);
    for (size_t i = 0; i < words.size(); ++i) for (int b = 0; b < 4; ++b) bytes[i * 4 + b] = static_cast<uint8_t>(words[i] >> (8 * b));
    return add(bytes);
  }
  bool read(uint64_t address, ByteView out) override {
    for (const auto& [start, bytes] : regions_) {
      if (address >= start && address - start <= bytes.size() && out.size() <= bytes.size() - (address - start)) {
        for (uint64_t i = 0; i < out.size(); ++i) out[i] = bytes[address - start + i];
        return true;
      }
    }
    return false;
  }

 private:
  std::map<uint64_t, std::vector<uint8_t>> regions_;
  uint64_t next_ = 0x7000'0000'0000ull;
};

class FakeEngine final : public INvTegraEngine {
 public:
  int get() override {
    ++references;
    return 0;
  }
  void put() override { --references; }
  bool memory_contexts() const override { return isolates; }
  int references = 0;
  bool isolates = false;
};

struct Arg {
  std::vector<uint8_t> bytes;
  explicit Arg(uint32_t size) : bytes(size) {}
  ByteView view() { return ByteView(bytes.data(), bytes.size()); }
  Arg& u32(uint32_t offset, uint32_t value) {
    uapi_put32(view(), offset, value);
    return *this;
  }
  Arg& u64(uint32_t offset, uint64_t value) {
    uapi_put64(view(), offset, value);
    return *this;
  }
  uint32_t get32(uint32_t offset) { return uapi_get32(view(), offset); }
};

struct DrmRig {
  FakeNvTegraBoard board;
  FakeNvTegraSmmu iommu;
  NvTegraIovaSpace shared;
  NvTegraMemoryContexts contexts;
  NvTegraHost1x host1x;
  NvTegraDrmDevice device;
  FakeUser user;
  FakeEngine engine;
  bool ok = false;
  // `with_shared`: the shared domain; `context_devices`: that many context devices (stream IDs 0x40...); `attached`: the client is in the shared domain.
  DrmRig(NvTegraSoc soc, bool with_shared, uint32_t context_devices, bool attached) : board(soc) {
    if (host1x.start(board.config(true)) != NvTegraHost1x::StartError::None) return;
    NvTegraDrmDevice::Config c;
    c.host1x = &host1x;
    c.allocator = &board.arena;
    c.time = &board.time;
    if (with_shared) {
      if (shared.initialize(iommu, kSmmu, board.host1x.info().dma_bits) != NvTegraIovaSpace::Error::None) return;
      c.shared = &shared;
      if (attached && !shared.attach(nv_tegra_smmu_reference(kSmmu, 0x14))) return;
    }
    if (context_devices) {
      std::vector<NvTegraContextDevice> d;
      for (uint32_t i = 0; i < context_devices; ++i) d.push_back({kSmmu, 0x40 + i});
      if (!contexts.initialize(iommu, board.arena, ArrayView<const NvTegraContextDevice>(d.data(), d.size()), board.host1x.info().dma_bits)) return;
      c.contexts = &contexts;
    }
    if (!device.initialize(c)) return;
    NvTegraEngineClient client;
    client.host1x_class = host1x_class::kVic;
    client.version = 0x19;
    client.fallback_stream_id = 0x14;
    client.shared_domain = with_shared && attached;
    client.engine = &engine;
    ok = device.add_client(client);
  }
  ~DrmRig() {
    device.shutdown();
    host1x.stop();
    contexts.shutdown();
    if (shared.ready()) shared.detach(nv_tegra_smmu_reference(kSmmu, 0x14));
    shared.shutdown();
  }
  uint32_t incr(uint32_t id) {
    const NvTegraHost1xLayout l = host1x_layout(board.host1x.info());
    return op::incr_syncpt(id, syncpt_cond::kOpDone, l.incr_cond_shift, l.incr_index_mask);
  }
};

uint32_t gem_create(NvTegraDrmFile& file, uint64_t size, int* error = nullptr) {
  Arg a(gem_create::kSize);
  a.u64(gem_create::kSizeField, size);
  const int e = file.ioctl(ioctl_nr::kGemCreate, a.view());
  if (error) *error = e;
  return e == 0 ? a.get32(gem_create::kHandle) : 0;
}

uint32_t channel_open(NvTegraDrmFile& file, int* error = nullptr) {
  Arg a(channel_open::kSize);
  a.u32(channel_open::kHost1xClass, host1x_class::kVic);
  const int e = file.ioctl(ioctl_nr::kChannelOpen, a.view());
  if (error) *error = e;
  return e == 0 ? a.get32(channel_open::kContext) : 0;
}

uint32_t channel_map(NvTegraDrmFile& file, uint32_t context, uint32_t handle, uint32_t flags, int* error = nullptr) {
  Arg a(channel_map::kSize);
  a.u32(channel_map::kContext, context).u32(channel_map::kHandle, handle).u32(channel_map::kFlags, flags);
  const int e = file.ioctl(ioctl_nr::kChannelMap, a.view());
  if (error) *error = e;
  return e == 0 ? a.get32(channel_map::kMapping) : 0;
}

int channel_unmap(NvTegraDrmFile& file, uint32_t context, uint32_t mapping) {
  Arg a(channel_unmap::kSize);
  a.u32(channel_unmap::kContext, context).u32(channel_unmap::kMapping, mapping);
  return file.ioctl(ioctl_nr::kChannelUnmap, a.view());
}

uint32_t syncpoint_allocate(NvTegraDrmFile& file) {
  Arg a(syncpoint_allocate::kSize);
  return file.ioctl(ioctl_nr::kSyncpointAllocate, a.view()) == 0 ? a.get32(syncpoint_allocate::kId) : 0;
}

// One job: method 0x40 gets (mapping + 0x100) >> 8, then the syncpoint increment.
int submit(DrmRig& rig, NvTegraDrmFile& file, uint32_t context, uint32_t mapping, uint32_t id) {
  const std::vector<uint32_t> data = {op::nonincr(0x40, 1), 0, op::nonincr(0, 1), rig.incr(id)};
  std::vector<uint8_t> buf(submit_buf::kSize), cmd(submit_cmd::kSize);
  uapi_put32(ByteView(buf.data(), buf.size()), submit_buf::kMapping, mapping);
  uapi_put64(ByteView(buf.data(), buf.size()), submit_buf::kTargetOffset, 0x100);
  uapi_put32(ByteView(buf.data(), buf.size()), submit_buf::kGatherOffsetWords, 1);
  uapi_put32(ByteView(buf.data(), buf.size()), submit_buf::kShift, 8);
  uapi_put32(ByteView(cmd.data(), cmd.size()), submit_cmd::kType, kSubmitCmdGatherUptr);
  uapi_put32(ByteView(cmd.data(), cmd.size()), 8, static_cast<uint32_t>(data.size()));
  Arg a(channel_submit::kSize);
  a.u32(channel_submit::kContext, context).u32(channel_submit::kSyncptId, id).u32(channel_submit::kSyncptIncrements, 1);
  a.u32(channel_submit::kNumBufs, 1).u32(channel_submit::kNumCmds, 1).u32(channel_submit::kGatherDataWords, static_cast<uint32_t>(data.size()));
  a.u64(channel_submit::kGatherDataPtr, rig.user.add_words(data)).u64(channel_submit::kBufsPtr, rig.user.add(buf)).u64(channel_submit::kCmdsPtr, rig.user.add(cmd));
  return file.ioctl(ioctl_nr::kChannelSubmit, a.view());
}

bool streamed(DrmRig& rig, uint32_t stream_id) {
  for (const auto& [offset, payload] : rig.board.host1x.stream_ids(host1x_class::kVic)) {
    if (payload == stream_id && offset == kThiStreamId0 / 4) return true;
  }
  return false;
}

void test_drm_shared_domain() {
  DrmRig rig(NvTegraSoc::Tegra194, true, 0, true);
  CHECK(rig.ok);
  if (!rig.ok) return;
  {
    NvTegraDrmFile file(rig.device, rig.user);
    const uint32_t handle = gem_create(file, 0x3000);
    SharedPointer<NvTegraBuffer> buffer = file.buffer(handle);
    // 9.1: the GEM object is mapped among the buffers (below the carveout) for as long as it lives.
    CHECK(buffer && buffer->in_shared_domain() && buffer->shared_iova() < rig.shared.region(NvTegraIovaSpace::Region::Carveout).start());
    uint64_t bus = 0;
    CHECK(rig.iommu.translate(0x14, buffer->shared_iova(), &bus) && bus == buffer->bus());
    CHECK(buffer->device_address(true) == buffer->shared_iova() && buffer->device_address(false) == buffer->bus());
    const uint32_t context = channel_open(file);
    const uint32_t mapping = channel_map(file, context, handle, kChannelMapReadWrite);
    const uint32_t id = syncpoint_allocate(file);
    CHECK(context && mapping && id);
    CHECK(submit(rig, file, context, mapping, id) == 0);
    CHECK(file.jobs_in_flight() == 0);
    // The relocation carries the IOVA, and the engine runs on its own stream ID (no memory contexts).
    const std::vector<uint32_t> v = rig.board.host1x.engine_values(host1x_class::kVic, 0x40);
    CHECK(v.size() == 1 && v[0] == static_cast<uint32_t>((buffer->shared_iova() + 0x100) >> 8));
    CHECK(streamed(rig, 0x14));
    CHECK(rig.iommu.mapping_count() == 1);
    buffer = SharedPointer<NvTegraBuffer>();
  }
  // Everything the file had is gone, and so are its mappings.
  CHECK(rig.iommu.mapping_count() == 0 && rig.iommu.violations.empty());
  // No room in the shared range: GEM_CREATE is ENOMEM and nothing is left allocated.
  {
    NvTegraDrmFile file(rig.device, rig.user);
    rig.iommu.refuse_maps = true;
    int error = 0;
    CHECK(gem_create(file, 0x1000, &error) == 0 && error == E::kEnomem && rig.iommu.mapping_count() == 0);
    rig.iommu.refuse_maps = false;
  }
}

void test_drm_client_outside() {
  // A client that is not attached to the shared domain sees bus addresses (and the DMA-mask check applies to them).
  DrmRig rig(NvTegraSoc::Tegra194, true, 0, false);
  CHECK(rig.ok);
  if (!rig.ok) return;
  NvTegraDrmFile file(rig.device, rig.user);
  const uint32_t handle = gem_create(file, 0x1000);
  SharedPointer<NvTegraBuffer> buffer = file.buffer(handle);
  const uint32_t context = channel_open(file);
  const uint32_t mapping = channel_map(file, context, handle, kChannelMapRead);
  const uint32_t id = syncpoint_allocate(file);
  CHECK(submit(rig, file, context, mapping, id) == 0 && file.jobs_in_flight() == 0);
  const std::vector<uint32_t> v = rig.board.host1x.engine_values(host1x_class::kVic, 0x40);
  CHECK(v.size() == 1 && v[0] == static_cast<uint32_t>((buffer->bus() + 0x100) >> 8));
}

void test_drm_memory_contexts() {
  DrmRig rig(NvTegraSoc::Tegra194, true, 2, true);
  CHECK(rig.ok);
  if (!rig.ok) return;
  rig.engine.isolates = true;
  {
    NvTegraDrmFile a(rig.device, rig.user, nullptr, 100), a2(rig.device, rig.user, nullptr, 100), b(rig.device, rig.user, nullptr, 200);
    const uint32_t ca = channel_open(a);
    const uint32_t ca2 = channel_open(a2);
    const uint32_t cb = channel_open(b);
    CHECK(ca && ca2 && cb && rig.contexts.in_use() == 2);
    // A third process: every context device is taken: EBUSY, and its channel context is not left open.
    {
      NvTegraDrmFile c(rig.device, rig.user, nullptr, 300);
      int error = 0;
      const int references = rig.engine.references;
      CHECK(channel_open(c, &error) == 0 && error == E::kEbusy && rig.engine.references == references);
    }
    // CHANNEL_MAP maps into the process's own domain, with the access the flags ask for.
    const uint32_t ha = gem_create(a, 0x2000);
    SharedPointer<NvTegraBuffer> buffer = a.buffer(ha);
    const uint32_t ma = channel_map(a, ca, ha, kChannelMapRead);
    CHECK(ma != 0);
    FakeNvTegraSmmu::Domain* domain_a = rig.iommu.domain_of(0x40);
    FakeNvTegraSmmu::Domain* domain_b = rig.iommu.domain_of(0x41);
    CHECK(domain_a && domain_b && domain_a != domain_b && domain_a->maps.size() == 1 && domain_b->maps.empty());
    const uint64_t iova = domain_a->maps.begin()->first;
    uint64_t bus = 0;
    uint32_t access = 0;
    CHECK(rig.iommu.translate(0x40, iova, &bus, &access) && bus == buffer->bus() && access == kIommuRead);
    CHECK(!rig.iommu.translate(0x41, iova, &bus));
    // The job runs with the context's stream ID (10.6 step 4) and the relocation carries the context's IOVA.
    const uint32_t id = syncpoint_allocate(a);
    CHECK(submit(rig, a, ca, ma, id) == 0 && a.jobs_in_flight() == 0);
    CHECK(streamed(rig, 0x40) && !streamed(rig, 0x14));
    const std::vector<uint32_t> v = rig.board.host1x.engine_values(host1x_class::kVic, 0x40);
    CHECK(v.size() == 1 && v[0] == static_cast<uint32_t>((iova + 0x100) >> 8));
    // Unmap: the mapping leaves the context's domain.
    CHECK(channel_unmap(a, ca, ma) == 0 && domain_a->maps.empty());
    // A write-only map.
    const uint32_t mw = channel_map(a, ca, ha, kChannelMapWrite);
    CHECK(mw != 0 && domain_a->maps.size() == 1 && domain_a->maps.begin()->second.access == kIommuWrite);
    // The domain refusing: ENOMEM, no mapping id handed out.
    rig.iommu.refuse_maps = true;
    int error = 0;
    CHECK(channel_map(a, ca, ha, kChannelMapRead, &error) == 0 && error == E::kEnomem && domain_a->maps.size() == 1);
    rig.iommu.refuse_maps = false;
    // Process 100's two files share one context; closing one keeps it.
    a2.close();
    CHECK(rig.contexts.in_use() == 2 && rig.iommu.domain_of(0x40) == domain_a);
    buffer = SharedPointer<NvTegraBuffer>();
    a.close();
    CHECK(rig.contexts.in_use() == 1 && rig.iommu.domain_of(0x40) == nullptr);
    // The device 100 held is free for another process now.
    NvTegraDrmFile c(rig.device, rig.user, nullptr, 300);
    CHECK(channel_open(c) != 0 && rig.contexts.in_use() == 2 && rig.iommu.domain_of(0x40) != nullptr && rig.iommu.domain_of(0x40)->maps.empty());
  }
  CHECK(rig.contexts.in_use() == 0 && rig.iommu.violations.empty());
  // An engine that cannot isolate runs every process on its own stream ID, with buffers in the shared domain.
  rig.engine.isolates = false;
  {
    NvTegraDrmFile file(rig.device, rig.user, nullptr, 100);
    CHECK(channel_open(file) != 0 && rig.contexts.in_use() == 0);
  }
}

void test_drm_contexts_before_tegra186() {
  // Tegra210 (HW05) has no stream IDs: no memory contexts even with a pool and an engine that says it could.
  DrmRig rig(NvTegraSoc::Tegra210, true, 1, true);
  CHECK(rig.ok);
  if (!rig.ok) return;
  rig.engine.isolates = true;
  NvTegraDrmFile file(rig.device, rig.user, nullptr, 100);
  CHECK(channel_open(file) != 0 && rig.contexts.in_use() == 0);
}

void test_drm_mapping_outlives_unmap() {
  // A job in flight keeps its context mapping (and the context) after CHANNEL_UNMAP and CHANNEL_CLOSE, until it is reaped.
  DrmRig rig(NvTegraSoc::Tegra194, false, 1, false);
  CHECK(rig.ok);
  if (!rig.ok) return;
  rig.engine.isolates = true;
  NvTegraDrmFile file(rig.device, rig.user, nullptr, 7);
  const uint32_t context = channel_open(file);
  const uint32_t handle = gem_create(file, 0x1000);
  const uint32_t mapping = channel_map(file, context, handle, kChannelMapReadWrite);
  const uint32_t id = syncpoint_allocate(file);
  rig.board.host1x.auto_run = false;   // the channel does not run the job yet
  CHECK(submit(rig, file, context, mapping, id) == 0);
  CHECK(channel_unmap(file, context, mapping) == 0);
  Arg close(channel_close::kSize);
  close.u32(channel_close::kContext, context);
  CHECK(file.ioctl(ioctl_nr::kChannelClose, close.view()) == 0);
  CHECK(file.jobs_in_flight() == 1 && rig.contexts.in_use() == 1 && rig.iommu.domain_of(0x40) && rig.iommu.domain_of(0x40)->maps.size() == 1);
  rig.board.host1x.auto_run = true;
  rig.board.host1x.step();
  rig.host1x.poll();
  CHECK(file.jobs_in_flight() == 0 && rig.contexts.in_use() == 0 && rig.iommu.live_domains() == 0);
  CHECK(rig.iommu.violations.empty());
}

// ---------------------------------------------------------------------------------------------------------------------------------- an engine

struct EngineRig {
  EventLog log;
  DmaArena arena;
  FakeDriverTime time{&log};
  FakeResourceControl resources{log};
  FakeNvTegraEngine model{arena, &log};
  CountingFirmware firmware;
  FakeNvTegraSmmu iommu;
  NvTegraIovaSpace shared;
  driver::PlatformDevice node;
  NvTegraEngine::Config config;
  explicit EngineRig(uint32_t sid) {
    node = FakePlatformBus::make("vic@15340000", "nvidia,tegra194-vic");
    FakePlatformBus::add_range(node, "", 0x15340000, 0x40000);
    FakePlatformBus::add_reference(node, RefKind::Clock, "vic", 1, {167});
    FakePlatformBus::add_reference(node, RefKind::Reset, "vic", 1, {167});
    if (sid) FakePlatformBus::add_reference(node, RefKind::Iommu, "", kSmmu, {sid});
    resources.observer = [this](const char* call, const driver::PlatformDevice&, const std::string&) {
      if (!strcmp(call, "clock_disable") || !strcmp(call, "reset_assert")) model.power_cycle();
    };
    config.device = &node;
    config.soc = soc_info(NvTegraSoc::Tegra194);
    config.kind = NvTegraEngineKind::Vic;
    config.registers = &model;
    config.resources = &resources;
    config.time = &time;
    config.allocator = &arena;
    config.firmware = &firmware;
    config.stream_id = sid ? sid : kStreamIdBypass;
    config.shared = &shared;
    FalconImageLayout l;
    l.fce_data = 0;   // "new" firmware: context isolation possible
    firmware.images[engine_firmware(NvTegraEngineKind::Vic, NvTegraSoc::Tegra194)] = make_falcon_image(l);
    model.translate = [this](uint64_t iova, uint64_t* bus) { return iommu.translate(0x14, iova, bus); };
  }
};

void test_engine_in_shared_domain() {
  EngineRig r(0x14);
  CHECK(r.shared.initialize(r.iommu, kSmmu, 40) == NvTegraIovaSpace::Error::None);
  {
    NvTegraEngine engine;
    CHECK(engine.initialize(r.config) && engine.in_shared_domain() && engine.client().shared_domain);
    CHECK(r.iommu.domain_of(0x14) == r.iommu.domain(0));
    CHECK(engine.get() == 0);
    // 9.1: the image is a kernel allocation, mapped into the carveout; the Falcon fetches it there through the IOMMU (8.3).
    NvTegraIovaRange& carveout = r.shared.region(NvTegraIovaSpace::Region::Carveout);
    const uint64_t iova = engine.image_iova();
    CHECK(iova >= carveout.start() && iova - carveout.start() < carveout.bytes() && carveout.mappings() == 1);
    CHECK(r.model.reg(0x1110) == static_cast<uint32_t>((iova + 0x100) >> 8));
    CHECK(r.model.falcon_started && r.model.violations.empty() && r.model.imem_chunks == 2 && r.model.dmem_chunks == 3);
    uint32_t access = 0;
    uint64_t bus = 0;
    CHECK(r.iommu.translate(0x14, iova, &bus, &access) && access == kIommuRead);
    CHECK(engine.memory_contexts());   // stream IDs and firmware without a separate FCE (7.5)
    engine.put();
    // A second power-up boots from the same mapping.
    CHECK(engine.get() == 0 && engine.image_iova() == iova && carveout.mappings() == 1);
    engine.put();
  }
  // The engine gone: its image unmapped, its master detached.
  CHECK(r.shared.region(NvTegraIovaSpace::Region::Carveout).mappings() == 0 && r.iommu.domain_of(0x14) == nullptr);
  CHECK(r.iommu.violations.empty());
}

void test_engine_carveout_full() {
  EngineRig r(0x14);
  CHECK(r.shared.initialize(r.iommu, kSmmu, 40) == NvTegraIovaSpace::Error::None);
  NvTegraEngine engine;
  CHECK(engine.initialize(r.config));
  r.iommu.refuse_maps = true;
  CHECK(engine.get() == E::kEnomem && !engine.powered() && r.resources.all_off());
  CHECK(std::string(engine.status()).find("carveout") != std::string::npos);
  r.iommu.refuse_maps = false;
  CHECK(engine.get() == 0 && engine.powered());
  engine.put();
}

void test_engine_outside() {
  // No `iommus` on the node, an attach the IOMMU refuses, or no shared domain: the engine stays outside and uses bus addresses.
  {
    EngineRig r(0);
    CHECK(r.shared.initialize(r.iommu, kSmmu, 40) == NvTegraIovaSpace::Error::None);
    r.model.translate = nullptr;
    NvTegraEngine engine;
    CHECK(engine.initialize(r.config) && !engine.in_shared_domain() && !engine.client().shared_domain);
    CHECK(engine.get() == 0 && r.arena.device_range_ok(engine.image_iova(), 0x800) && r.model.violations.empty());
    CHECK(r.shared.region(NvTegraIovaSpace::Region::Carveout).mappings() == 0);
    engine.put();
  }
  {
    EngineRig r(0x14);
    CHECK(r.shared.initialize(r.iommu, kSmmu, 40) == NvTegraIovaSpace::Error::None);
    r.iommu.refuse_attach = true;
    r.model.translate = nullptr;
    NvTegraEngine engine;
    CHECK(engine.initialize(r.config) && !engine.in_shared_domain());
    CHECK(engine.get() == 0 && r.model.violations.empty());
    engine.put();
  }
  {
    EngineRig r(0x14);
    r.model.translate = nullptr;   // (the shared domain was never set up)
    NvTegraEngine engine;
    CHECK(engine.initialize(r.config) && !engine.in_shared_domain() && engine.get() == 0 && r.model.violations.empty());
    engine.put();
  }
}

// ---------------------------------------------------------------------------------------------------------------------------------- the instance

void test_registration() {
  FakeNvTegraBoard board(NvTegraSoc::Tegra194);
  FakeNvTegraEngine vic(board.arena, &board.log);
  board.extra_spaces[0x15340000] = &vic;
  CountingFirmware firmware;
  FalconImageLayout l;
  l.fce_data = 0;
  firmware.images[engine_firmware(NvTegraEngineKind::Vic, NvTegraSoc::Tegra194)] = make_falcon_image(l);
  board.firmware = &firmware;
  FakeNvTegraSmmu iommu;
  vic.translate = [&iommu](uint64_t iova, uint64_t* bus) { return iommu.translate(0x14, iova, bus); };

  FakePlatformBus bus;
  driver::PlatformDevice host1x_node = board.device;
  const uint32_t host1x_index = bus.device_count();
  (void)bus.add(host1x_node);
  bus.set_property(host1x_index, "iommu-map", be32s({0, kSmmu, 0x40, 1, 1, kSmmu, 0x41, 1, 2, kSmmu, 0x42, 1}));
  driver::PlatformDevice vic_node = FakePlatformBus::make("vic@15340000", "nvidia,tegra194-vic");
  FakePlatformBus::add_range(vic_node, "", 0x15340000, 0x40000);
  FakePlatformBus::add_reference(vic_node, RefKind::Clock, "vic", 1, {1});
  FakePlatformBus::add_reference(vic_node, RefKind::Reset, "vic", 1, {1});
  FakePlatformBus::add_reference(vic_node, RefKind::Iommu, "", kSmmu, {0x14});
  (void)bus.add(vic_node);

  set_nv_tegra_iommu(&iommu);
  CHECK(nv_tegra_iommu() == &iommu);
  driver::DriverRegistry registry;
  register_nv_tegra(registry);
  {
    driver::DriverHost host(registry, board.services());
    CHECK(host.start_platform_devices(bus).started == 1);
    driver::IDriverInstance* instance = host.instance(0);
    CHECK(instance != nullptr);
    if (instance) {
      const std::string status = instance->status();
      CHECK(status.find(", IOMMU with 3 memory contexts") != std::string::npos);
      if (status.find(", IOMMU with 3 memory contexts") == std::string::npos) printf("  status: %s\n", status.c_str());
      NvTegraIovaSpace* shared = nv_tegra_shared_domain(*instance);
      NvTegraMemoryContexts* contexts = nv_tegra_memory_contexts(*instance);
      NvTegraEngine* engine = nv_tegra_engine(*instance, host1x_class::kVic);
      NvTegraDrmDevice* drm = nv_tegra_drm_device(*instance);
      CHECK(shared && contexts && engine && drm && contexts->count() == 3);
      if (shared && contexts && engine && drm) {
        CHECK(shared->provider() == kSmmu && engine->in_shared_domain() && iommu.domain_of(0x14) != nullptr);
        FakeUser user;
        {
          NvTegraDrmFile file(*drm, user, nullptr, 42);
          // The VIC boots (from the carveout) and, with stream IDs and new firmware, isolates: process 42 gets context device 0x40.
          CHECK(channel_open(file) != 0 && engine->powered() && vic.violations.empty() && vic.falcon_started);
          CHECK(contexts->in_use() == 1 && iommu.domain_of(0x40) != nullptr);
          const uint32_t handle = gem_create(file, 0x1000);
          CHECK(file.buffer(handle) && file.buffer(handle)->in_shared_domain());
        }
        CHECK(contexts->in_use() == 0 && iommu.domain_of(0x40) == nullptr);
      }
      instance->stop();
      CHECK(iommu.live_domains() == 0 && iommu.mapping_count() == 0);
    }
  }
  CHECK(iommu.violations.empty());
  for (const std::string& v : iommu.violations) printf("  iommu: %s\n", v.c_str());
  // A bad iommu-map: the shared domain still, no memory contexts, and the status says so.
  bus.set_property(host1x_index, "iommu-map", be32s({0, kSmmu, 0x40}));
  {
    driver::DriverHost host(registry, board.services());
    CHECK(host.start_platform_devices(bus).started == 1);
    driver::IDriverInstance* instance = host.instance(0);
    if (instance) {
      CHECK(nv_tegra_shared_domain(*instance) && !nv_tegra_memory_contexts(*instance));
      CHECK(std::string(instance->status()).find(", IOMMU") != std::string::npos);
      instance->stop();
    }
  }
  // An IOMMU that gives no domain: everything on bus addresses, and the status says why.
  iommu.refuse_create = true;
  {
    driver::DriverHost host(registry, board.services());
    CHECK(host.start_platform_devices(bus).started == 1);
    driver::IDriverInstance* instance = host.instance(0);
    if (instance) {
      CHECK(!nv_tegra_shared_domain(*instance) && std::string(instance->status()).find("no IOMMU domain") != std::string::npos);
      NvTegraEngine* engine = nv_tegra_engine(*instance, host1x_class::kVic);
      CHECK(engine && !engine->in_shared_domain());
      instance->stop();
    }
  }
  set_nv_tegra_iommu(nullptr);
  // Without the service (R5 not applied): no IOMMU at all, no note.
  {
    driver::DriverHost host(registry, board.services());
    CHECK(host.start_platform_devices(bus).started == 1);
    driver::IDriverInstance* instance = host.instance(0);
    if (instance) {
      const std::string status = instance->status();
      CHECK(!nv_tegra_shared_domain(*instance) && status.find("IOMMU") == std::string::npos);
      instance->stop();
    }
  }
}

}  // namespace

int main() {
  test_range();
  test_usable_range();
  test_space();
  test_iommu_map();
  test_memory_contexts();
  test_drm_shared_domain();
  test_drm_client_outside();
  test_drm_memory_contexts();
  test_drm_contexts_before_tegra186();
  test_drm_mapping_outlives_unmap();
  test_engine_in_shared_domain();
  test_engine_carveout_full();
  test_engine_outside();
  test_registration();
  if (g_failed) {
    printf("NvTegraIommuTest: %d failed\n", g_failed);
    return 1;
  }
  printf("NvTegraIommuTest: all passed\n");
  return 0;
}
