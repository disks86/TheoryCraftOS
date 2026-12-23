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

// GEM_PUSHBUF against docs/Hardware/Nvidia/MemoryAndFifo.md 17.3, on a fake GEM layer: the limits at and past their edge, every check
// that refuses a list before anything is placed (with the buffers left untouched), placement with the presumed-offset update, the
// relocation words (LOW, HIGH, OR with VRAM and GART, skipped for valid presumed placements) as little-endian words in the buffers, a
// failing placement and an unmappable buffer; the submission as GPFIFO entries (Pascal), as CALLs on an NV40 ring and as JUMPs on an NV17
// ring with the return JUMP patched (and left alone when it is already there), the JUMP reach, a full ring that times out with the ring
// untouched, a dead GPU, and the reply suffixes of each mode.
#include <map>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeNvMemFifoCheck.hpp"
#include "RegisterModel.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoUapiPushbuf.hpp"

using namespace hardware::nv_memfifo;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;
using E = NvMemFifoErrno;

namespace {

constexpr uint32_t V = kNvmfDomainVram;
constexpr uint32_t G = kNvmfDomainGart;

struct FakeBuffer {
  uint64_t size = 0x1000;
  uint32_t domains = V | G;
  NvMemFifoUapiPlacement placement;
  std::vector<uint8_t> bytes;
  bool mappable = true;
  E fail = E::Ok;
  uint32_t placed_in = 0;   // the domains place() was asked for
};

class FakeGem final : public INvMemFifoUapiPushbufBuffers {
 public:
  FakeBuffer& add(uint32_t handle, uint64_t size, uint32_t domains, uint32_t place_domain, uint64_t offset) {
    FakeBuffer& b = buffers[handle];
    b.size = size;
    b.domains = domains;
    b.placement = {place_domain, offset};
    b.bytes.assign(size, 0xcc);
    return b;
  }
  Optional<NvMemFifoUapiPushbufBuffer> lookup(uint32_t handle) override {
    auto it = buffers.find(handle);
    if (it == buffers.end()) return {};
    return Optional<NvMemFifoUapiPushbufBuffer>(NvMemFifoUapiPushbufBuffer{it->second.size, it->second.domains});
  }
  NvMemFifoErrno place(uint32_t handle, uint32_t domains, NvMemFifoUapiPlacement* out) override {
    FakeBuffer& b = buffers[handle];
    ++places;
    b.placed_in = domains;
    if (b.fail != E::Ok) return b.fail;
    *out = b.placement;
    return E::Ok;
  }
  ByteView cpu_view(uint32_t handle) override {
    FakeBuffer& b = buffers[handle];
    if (!b.mappable) return ByteView();
    return ByteView(b.bytes.data(), b.bytes.size());
  }
  uint32_t word(uint32_t handle, uint64_t offset) {
    const std::vector<uint8_t>& v = buffers[handle].bytes;
    return uint32_t{v[offset]} | uint32_t{v[offset + 1]} << 8 | uint32_t{v[offset + 2]} << 16 | uint32_t{v[offset + 3]} << 24;
  }
  std::map<uint32_t, FakeBuffer> buffers;
  int places = 0;
};

NvMemFifoUapiPushbufBo bo(uint32_t handle, uint32_t valid = V | G, uint32_t presumed_domain = 0, uint64_t presumed_offset = 0,
                          uint32_t presumed_valid = 0) {
  NvMemFifoUapiPushbufBo b{};
  b.user_priv = 0x1234;
  b.handle = handle;
  b.read_domains = valid;
  b.valid_domains = valid;
  b.presumed = {presumed_valid, presumed_domain, presumed_offset};
  return b;
}

NvMemFifoUapiGemPushbuf request(uint32_t buffers, uint32_t relocs, uint32_t pushes) {
  NvMemFifoUapiGemPushbuf r{};
  r.channel = 2;
  r.nr_buffers = buffers;
  r.nr_relocs = relocs;
  r.nr_push = pushes;
  return r;
}

template <class T>
ArrayView<const T> cv(const std::vector<T>& v) { return ArrayView<const T>(v.data(), v.size()); }
template <class T>
ArrayView<T> mv(std::vector<T>& v) { return ArrayView<T>(v.data(), v.size()); }

NvMemFifoUapiClient legacy_client(const NvMemFifoChip& chip) {
  NvMemFifoUapiClient c(chip);
  c.channel_created();
  return c;
}

void limits_and_checks() {
  const NvMemFifoChip pascal = nvmftest::chip(0x134);
  const NvMemFifoUapiClient client = legacy_client(pascal);
  FakeGem gem;
  std::vector<NvMemFifoUapiPlacement> placements(kNvmfPushbufMaxBuffers + 1);
  NvMemFifoUapiPushbuf pb(pascal, gem, mv(placements));
  std::vector<NvMemFifoUapiPushbufBo> bos;
  for (uint32_t i = 0; i < 1025; ++i) {
    gem.add(i + 1, 0x1000, V | G, V, 0x10'0000 + i * 0x1000);
    bos.push_back(bo(i + 1));
  }
  std::vector<NvMemFifoUapiPushbufReloc> relocs(1025, NvMemFifoUapiPushbufReloc{0, 0, 0, kNvmfRelocLow, 0, 0, 0});
  std::vector<NvMemFifoUapiPushbufPush> pushes(513, NvMemFifoUapiPushbufPush{0, 0, 0, 0x100});
  auto first = [](const auto& v, uint64_t n) { return ArrayView<const typename std::decay_t<decltype(v)>::value_type>(v.data(), n); };

  CHECK(pb.check(client, request(1024, 1024, 512), first(bos, 1024), first(relocs, 1024), first(pushes, 512)) == E::Ok);
  CHECK(pb.check(client, request(1025, 0, 0), first(bos, 1025), first(relocs, 0), first(pushes, 0)) == E::Einval);
  CHECK(pb.check(client, request(1, 1025, 0), first(bos, 1), first(relocs, 1025), first(pushes, 0)) == E::Einval);
  CHECK(pb.check(client, request(1, 0, 513), first(bos, 1), first(relocs, 0), first(pushes, 513)) == E::Einval);
  CHECK(pb.check(client, request(2, 0, 0), first(bos, 1), first(relocs, 0), first(pushes, 0)) == E::Einval);   // list shorter than the count
  CHECK(gem.places == 0);
  {
    std::vector<NvMemFifoUapiPlacement> few(1);
    NvMemFifoUapiPushbuf small(pascal, gem, mv(few));
    CHECK(small.check(client, request(2, 0, 0), first(bos, 2), first(relocs, 0), first(pushes, 0)) == E::Einval);
  }
  NvMemFifoUapiClient vm(pascal);
  CHECK(vm.vm_init({0, 0x1000'0000}) == E::Ok);
  CHECK(pb.check(vm, request(1, 0, 0), first(bos, 1), first(relocs, 0), first(pushes, 0)) == E::Enosys);

  // Buffers: listed twice, unknown, nowhere to place.
  std::vector<NvMemFifoUapiPushbufBo> twice = {bo(1), bo(2), bo(1)};
  CHECK(pb.check(client, request(3, 0, 0), cv(twice), first(relocs, 0), first(pushes, 0)) == E::Einval);
  std::vector<NvMemFifoUapiPushbufBo> unknown = {bo(1), bo(5000)};
  CHECK(pb.check(client, request(2, 0, 0), cv(unknown), first(relocs, 0), first(pushes, 0)) == E::Enoent);
  std::vector<NvMemFifoUapiPushbufBo> cpu_only = {bo(1, kNvmfDomainCpu)};
  CHECK(pb.check(client, request(1, 0, 0), cv(cpu_only), first(relocs, 0), first(pushes, 0)) == E::Einval);
  gem.add(2000, 0x1000, V, V, 0x9000);
  std::vector<NvMemFifoUapiPushbufBo> vram_only = {bo(2000, G)};
  CHECK(pb.check(client, request(1, 0, 0), cv(vram_only), first(relocs, 0), first(pushes, 0)) == E::Einval);
  gem.add(2001, 0x1000, kNvmfDomainCpu, G, 0x9000);
  std::vector<NvMemFifoUapiPushbufBo> cpu_buffer = {bo(2001, G)};
  CHECK(pb.check(client, request(1, 0, 0), cv(cpu_buffer), first(relocs, 0), first(pushes, 0)) == E::Ok);   // CPU memory goes to GART

  // Relocations.
  std::vector<NvMemFifoUapiPushbufBo> two = {bo(1), bo(2)};
  auto reloc_ok = [&](NvMemFifoUapiPushbufReloc r) {
    std::vector<NvMemFifoUapiPushbufReloc> one = {r};
    return pb.check(client, request(2, 1, 0), cv(two), cv(one), first(pushes, 0));
  };
  CHECK(reloc_ok({1, 0xffc, 0, kNvmfRelocLow, 0, 0, 0}) == E::Ok);
  CHECK(reloc_ok({1, 0x1000, 0, kNvmfRelocLow, 0, 0, 0}) == E::Einval);
  CHECK(reloc_ok({1, 0xffe, 0, kNvmfRelocLow, 0, 0, 0}) == E::Einval);
  CHECK(reloc_ok({1, 0x2, 0, kNvmfRelocLow, 0, 0, 0}) == E::Einval);
  CHECK(reloc_ok({2, 0, 0, kNvmfRelocLow, 0, 0, 0}) == E::Einval);
  CHECK(reloc_ok({0, 0, 2, kNvmfRelocLow, 0, 0, 0}) == E::Einval);
  CHECK(reloc_ok({0, 0, 1, kNvmfRelocLow | kNvmfRelocHigh, 0, 0, 0}) == E::Einval);
  CHECK(reloc_ok({0, 0, 1, 0x8, 0, 0, 0}) == E::Einval);
  CHECK(reloc_ok({0, 0, 1, 0, 0, 0, 0}) == E::Ok);
  CHECK(reloc_ok({0, 0xfffffffc, 1, kNvmfRelocOr, 0, 0, 0}) == E::Einval);

  // Pushes (GPFIFO lengths: bit 23 is NO_PREFETCH, nothing above it).
  auto push_ok = [&](const NvMemFifoChip& chip, NvMemFifoUapiPushbufPush p) {
    NvMemFifoUapiPushbuf q(chip, gem, mv(placements));
    std::vector<NvMemFifoUapiPushbufPush> one = {p};
    const NvMemFifoUapiClient c = legacy_client(chip);
    return q.check(c, request(2, 0, 1), cv(two), first(relocs, 0), cv(one));
  };
  CHECK(push_ok(pascal, {0, 0, 0, 0x1000}) == E::Ok);
  CHECK(push_ok(pascal, {0, 0, 0xf00, 0x100}) == E::Ok);
  CHECK(push_ok(pascal, {0, 0, 0xf04, 0x100}) == E::Einval);
  CHECK(push_ok(pascal, {0, 0, 0, 0x1004}) == E::Einval);
  CHECK(push_ok(pascal, {0, 0, 0, 0x100 | kNvmfPushNoPrefetch}) == E::Ok);
  CHECK(push_ok(pascal, {0, 0, 0, 0x100 | (1ull << 24)}) == E::Einval);
  CHECK(push_ok(pascal, {0, 0, 0, kNvmfPushNoPrefetch}) == E::Einval);
  CHECK(push_ok(pascal, {0, 0, 0, 0}) == E::Einval);
  CHECK(push_ok(pascal, {0, 0, 2, 0x10}) == E::Einval);
  CHECK(push_ok(pascal, {0, 0, 0, 0x12}) == E::Einval);
  CHECK(push_ok(pascal, {2, 0, 0, 0x10}) == E::Einval);
  CHECK(push_ok(pascal, {0, 0, ~0ull - 3, 0x10}) == E::Einval);
  CHECK(push_ok(nvmftest::chip(0x17), {0, 0, 0, 4}) == E::Einval);    // JUMP: room for the return JUMP
  CHECK(push_ok(nvmftest::chip(0x17), {0, 0, 0, 8}) == E::Ok);
  CHECK(push_ok(nvmftest::chip(0x40), {0, 0, 0, 4}) == E::Ok);        // CALL
  CHECK(push_ok(nvmftest::chip(0x40), {0, 0, 0, 0x100 | kNvmfPushNoPrefetch}) == E::Einval);   // past the buffer: no flag before NV50
  CHECK(gem.places == 0);
}

void placement_and_relocations() {
  const NvMemFifoChip pascal = nvmftest::chip(0x134);
  const NvMemFifoUapiClient client = legacy_client(pascal);
  FakeGem gem;
  gem.add(10, 0x2000, V | G, V, 0x1'2345'6000ull);   // VRAM
  gem.add(11, 0x1000, V | G, G, 0x0'8000'0000ull);   // GART
  gem.add(12, 0x1000, V | G, V, 0x40'0000);          // as presumed
  std::vector<NvMemFifoUapiPlacement> placements(3);
  NvMemFifoUapiPushbuf pb(pascal, gem, mv(placements));
  std::vector<NvMemFifoUapiPushbufBo> bos = {bo(10, V | G, V, 0x1'2345'6000ull, 0),   // right, but not marked valid
                                              bo(11, G, V, 0x1000, 1),                 // wrong
                                              bo(12, V, V, 0x40'0000, 1)};             // right and valid
  std::vector<NvMemFifoUapiPushbufReloc> relocs = {
      {0, 0x0, 0, kNvmfRelocLow, 0x10, 0, 0},                       // low(0x1'2345'6010)
      {0, 0x4, 0, kNvmfRelocHigh, 0x10, 0, 0},                      // high: 1
      {0, 0x8, 1, kNvmfRelocLow | kNvmfRelocOr, 0x4, 0xa, 0xb0},    // GART: | tor
      {0, 0xc, 0, kNvmfRelocOr, 0x100, 0x0a000000, 0x0b000000},     // data | vor
      {1, 0x0, 2, kNvmfRelocLow, 0, 0, 0},                          // presumed valid: skipped
      {0, 0x1ffc, 1, kNvmfRelocHigh, 0xffffffff, 0, 0},             // high(0x8000'0000 + 0xffffffff) = 1
  };
  CHECK(pb.check(client, request(3, 6, 0), cv(bos), cv(relocs), ArrayView<const NvMemFifoUapiPushbufPush>()) == E::Ok);
  CHECK(pb.place_and_relocate(mv(bos), cv(relocs)) == E::Ok);
  CHECK(gem.buffers[10].placed_in == (V | G) && gem.buffers[11].placed_in == G && gem.buffers[12].placed_in == V);
  CHECK(bos[0].presumed.valid == 0 && bos[0].presumed.domain == V && bos[0].presumed.offset == 0x1'2345'6000ull);
  CHECK(bos[1].presumed.valid == 0 && bos[1].presumed.domain == G && bos[1].presumed.offset == 0x8000'0000);
  CHECK(bos[2].presumed.valid == 1 && bos[2].presumed.offset == 0x40'0000);
  CHECK(bos[0].user_priv == 0x1234);
  CHECK(pb.presumed_updated() == 2 && pb.relocations_applied() == 5);
  CHECK(gem.word(10, 0x0) == 0x2345'6010u);
  CHECK(gem.word(10, 0x4) == 0x1);
  CHECK(gem.word(10, 0x8) == (0x8000'0004u | 0xb0));
  CHECK(gem.word(10, 0xc) == (0x100u | 0x0a000000));
  CHECK(gem.word(11, 0x0) == 0xcccccccc);   // skipped
  CHECK(gem.word(10, 0x1ffc) == 0x1);
  CHECK(gem.buffers[10].bytes[0] == 0x10 && gem.buffers[10].bytes[3] == 0x23);   // little-endian

  CHECK(nvmf_uapi_reloc_value({0, 0, 0, 0, 0x55, 0x1, 0x2}, {V, 0x1000}) == 0x55);
  CHECK(nvmf_uapi_reloc_value({0, 0, 0, kNvmfRelocOr, 0x50, 0x1, 0x2}, {V, 0x1000}) == 0x51);
  CHECK(nvmf_uapi_reloc_value({0, 0, 0, kNvmfRelocOr, 0x50, 0x1, 0x2}, {G, 0x1000}) == 0x52);

  // Failures: before check(), a placement that fails, a placement in a domain that was not asked for, a buffer that cannot be mapped.
  {
    NvMemFifoUapiPushbuf fresh(pascal, gem, mv(placements));
    CHECK(fresh.place_and_relocate(mv(bos), cv(relocs)) == E::Einval);
  }
  gem.buffers[11].fail = E::Enomem;
  CHECK(pb.check(client, request(3, 6, 0), cv(bos), cv(relocs), ArrayView<const NvMemFifoUapiPushbufPush>()) == E::Ok);
  CHECK(pb.place_and_relocate(mv(bos), cv(relocs)) == E::Enomem);
  gem.buffers[11].fail = E::Ok;
  gem.buffers[11].placement = {V, 0x5000};   // asked for GART only
  CHECK(pb.check(client, request(3, 6, 0), cv(bos), cv(relocs), ArrayView<const NvMemFifoUapiPushbufPush>()) == E::Ok);
  CHECK(pb.place_and_relocate(mv(bos), cv(relocs)) == E::Einval);
  gem.buffers[11].placement = {G, 0x6000};
  gem.buffers[10].mappable = false;
  CHECK(pb.check(client, request(3, 6, 0), cv(bos), cv(relocs), ArrayView<const NvMemFifoUapiPushbufPush>()) == E::Ok);
  CHECK(pb.place_and_relocate(mv(bos), cv(relocs)) == E::Enomem);
  CHECK(pb.place_and_relocate(mv(bos).first(2), cv(relocs)) == E::Einval);   // not the lists check() saw
}

void gpfifo_submission() {
  const NvMemFifoChip pascal = nvmftest::chip(0x134);
  const NvMemFifoUapiClient client = legacy_client(pascal);
  FakeGem gem;
  gem.add(1, 0x10000, V | G, V, 0x20'0000'0000ull);
  gem.add(2, 0x10000, V | G, G, 0x1000'0000);
  std::vector<NvMemFifoUapiPlacement> placements(2);
  NvMemFifoUapiPushbuf pb(pascal, gem, mv(placements));
  std::vector<NvMemFifoUapiPushbufBo> bos = {bo(1), bo(2)};
  std::vector<NvMemFifoUapiPushbufPush> pushes = {{0, 0, 0x100, 0x400}, {1, 0, 0x8000, 0x40 | kNvmfPushNoPrefetch}};
  std::vector<NvMemFifoGpEntry> entries(NvMemFifoUapiGpBuilder::worst_case(2));
  uint64_t n = 0;
  CHECK(pb.check(client, request(2, 0, 2), cv(bos), ArrayView<const NvMemFifoUapiPushbufReloc>(), cv(pushes)) == E::Ok);
  CHECK(pb.gp_entries(cv(pushes), mv(entries), &n) == E::Einval);   // not placed yet
  CHECK(pb.place_and_relocate(mv(bos), ArrayView<const NvMemFifoUapiPushbufReloc>()) == E::Ok);
  CHECK(pb.gp_entries(cv(pushes), mv(entries), &n) == E::Ok && n == 2);
  CHECK(entries[0].address == 0x20'0000'0100ull && entries[0].length_words == 0x100 && !entries[0].sync);
  CHECK(entries[1].address == 0x1000'8000 && entries[1].length_words == 0x10 && entries[1].sync);

  // Into the GPFIFO ring.
  std::vector<uint32_t> ring(16, 0xdeadbeef);
  NvMemFifoGpfifoRing gp(pascal, ArrayView<uint32_t>(ring.data(), ring.size()), 8);
  CHECK(gp.init());
  RegisterModel userd("userd", 0x200);
  FakeDriverTime time;
  CHECK(nvmf_uapi_submit_gp(gp, userd, time, ArrayView<const NvMemFifoGpEntry>(entries.data(), n)) == E::Ok);
  CHECK(gp.current() == 2);
  uint32_t w0 = 0, w1 = 0;
  CHECK(nvmf_encode_gp_entry(pascal, entries[1], &w0, &w1) == NvMemFifoGpError::None && ring[2] == w0 && ring[3] == w1);
  CHECK(nvmf_uapi_submit_gp(gp, userd, time, ArrayView<const NvMemFifoGpEntry>()) == E::Ok);
  std::vector<NvMemFifoGpEntry> eight(8, entries[0]);
  CHECK(nvmf_uapi_submit_gp(gp, userd, time, cv(eight)) == E::Einval);          // more than the ring holds
  userd.poke(0x88, 2);
  std::vector<NvMemFifoGpEntry> six(6, entries[0]);
  CHECK(nvmf_uapi_submit_gp(gp, userd, time, cv(six)) == E::Ok);
  const std::vector<NvMemFifoGpEntry> one(1, entries[0]);
  CHECK(nvmf_uapi_submit_gp(gp, userd, time, cv(one)) == E::Ok);   // the last free entry
  const uint64_t before = time.total_delay_us();
  CHECK(nvmf_uapi_submit_gp(gp, userd, time, cv(one)) == E::Ebusy);   // GP_GET stuck: 2000 ms
  CHECK(time.total_delay_us() - before >= 2'000'000);
  CHECK(gp.current() == 1);

  NvMemFifoUapiGemPushbuf reply = request(2, 0, 2);
  reply.vram_available = kNvmfPushbufSync;
  CHECK(nvmf_uapi_pushbuf_sync(reply));
  nvmf_uapi_pushbuf_reply(pascal, 0, 0, 0x1'0000'0000ull, 0x2000'0000, &reply);
  CHECK(reply.suffix0 == 0 && reply.suffix1 == 0 && reply.vram_available == 0x1'0000'0000ull && reply.gart_available == 0x2000'0000);
  CHECK(nvmf_uapi_pushbuf_mode(pascal) == NvMemFifoPushbufMode::Gpfifo && nvmf_uapi_pushbuf_mode(nvmftest::chip(0x50)) == NvMemFifoPushbufMode::Gpfifo);
}

constexpr uint32_t kRingAddress = 0x10000;   // the ring's offset in its DMA object

void call_submission() {
  const NvMemFifoChip nv40 = nvmftest::chip(0x40);
  CHECK(nvmf_uapi_pushbuf_mode(nv40) == NvMemFifoPushbufMode::Call);
  CHECK(nvmf_uapi_pushbuf_mode(nvmftest::chip(0x25)) == NvMemFifoPushbufMode::Call);
  const NvMemFifoUapiClient client = legacy_client(nv40);
  FakeGem gem;
  gem.add(1, 0x4000, V | G, G, 0x20'0000);
  std::vector<NvMemFifoUapiPlacement> placements(1);
  NvMemFifoUapiPushbuf pb(nv40, gem, mv(placements));
  std::vector<NvMemFifoUapiPushbufBo> bos = {bo(1)};
  std::vector<NvMemFifoUapiPushbufPush> pushes = {{0, 0, 0x100, 0x80}, {0, 0, 0x2000, 0x40}};
  CHECK(pb.check(client, request(1, 0, 2), cv(bos), ArrayView<const NvMemFifoUapiPushbufReloc>(), cv(pushes)) == E::Ok);
  CHECK(pb.place_and_relocate(mv(bos), ArrayView<const NvMemFifoUapiPushbufReloc>()) == E::Ok);
  std::vector<uint32_t> ring(0x400, 0xdeadbeef);
  NvMemFifoDmaRing r(nv40, ArrayView<uint32_t>(ring.data(), ring.size()), kRingAddress);
  CHECK(r.init());
  RegisterModel userd("userd", 0x200);
  FakeDriverTime time;
  CHECK(pb.submit_legacy(r, kRingAddress, userd, time, cv(bos), cv(pushes)) == E::Ok);
  CHECK(ring[32] == (0x20'0100u | 2) && ring[33] == (0x20'2000u | 2) && ring[34] == 0xdeadbeef);
  CHECK(r.current() == 34);
  CHECK(gem.word(1, 0x100 + 0x80 - 8) == 0xcccccccc);   // CALL mode patches nothing
  std::vector<NvMemFifoGpEntry> none(3);
  uint64_t n = 0;
  CHECK(pb.gp_entries(cv(pushes), mv(none), &n) == E::Einval);
  NvMemFifoUapiGemPushbuf reply = request(1, 0, 2);
  nvmf_uapi_pushbuf_reply(nv40, kRingAddress, r.current(), 1, 2, &reply);
  CHECK(reply.suffix0 == 0x00020000u && reply.suffix1 == 0);
}

void jump_submission() {
  const NvMemFifoChip nv17 = nvmftest::chip(0x17);
  CHECK(nvmf_uapi_pushbuf_mode(nv17) == NvMemFifoPushbufMode::Jump);
  const NvMemFifoUapiClient client = legacy_client(nv17);
  FakeGem gem;
  gem.add(1, 0x4000, V | G, V, 0x30'0000);
  gem.add(2, 0x1000, V | G, G, 0x1fff'f000);
  std::vector<NvMemFifoUapiPlacement> placements(2);
  NvMemFifoUapiPushbuf pb(nv17, gem, mv(placements));
  std::vector<NvMemFifoUapiPushbufBo> bos = {bo(1), bo(2)};
  std::vector<NvMemFifoUapiPushbufPush> pushes = {{0, 0, 0x100, 0x80}, {0, 0, 0x2000, 0x10}};
  std::vector<uint32_t> ring(0x400, 0xdeadbeef);
  NvMemFifoDmaRing r(nv17, ArrayView<uint32_t>(ring.data(), ring.size()), kRingAddress);
  CHECK(r.init());
  RegisterModel userd("userd", 0x200);
  FakeDriverTime time;
  // The second push already ends with its return JUMP: it is left as it is.
  const uint32_t second_back = 0x20000000u | (kRingAddress + (32 + 4) * 4);
  for (uint32_t i = 0; i < 4; ++i) gem.buffers[1].bytes[0x2000 + 0x10 - 8 + i] = static_cast<uint8_t>(second_back >> (8 * i));
  CHECK(pb.check(client, request(2, 0, 2), cv(bos), ArrayView<const NvMemFifoUapiPushbufReloc>(), cv(pushes)) == E::Ok);
  CHECK(pb.submit_legacy(r, kRingAddress, userd, time, cv(bos), cv(pushes)) == E::Einval);   // not placed
  CHECK(pb.place_and_relocate(mv(bos), ArrayView<const NvMemFifoUapiPushbufReloc>()) == E::Ok);
  CHECK(pb.submit_legacy(r, kRingAddress, userd, time, cv(bos), cv(pushes)) == E::Ok);
  CHECK(ring[32] == (0x20000000u | 0x30'0100) && ring[33] == 0 && ring[34] == (0x20000000u | 0x30'2000) && ring[35] == 0);
  CHECK(ring[36] == 0xdeadbeef && r.current() == 36);
  CHECK(gem.word(1, 0x100 + 0x80 - 8) == (0x20000000u | (kRingAddress + 34 * 4)));
  CHECK(gem.word(1, 0x100 + 0x80 - 4) == 0xcccccccc);
  CHECK(gem.word(1, 0x2000 + 0x10 - 8) == second_back);
  NvMemFifoUapiGemPushbuf reply = request(2, 0, 2);
  nvmf_uapi_pushbuf_reply(nv17, kRingAddress, r.current(), 1, 2, &reply);
  CHECK(reply.suffix0 == (0x20000000u | (kRingAddress + (36 + 2) * 4)) && reply.suffix1 == 0);

  // Out of the JUMP's reach: nothing written, the ring where it was.
  std::vector<NvMemFifoUapiPushbufPush> far = {{1, 0, 0xff8, 0x8}};
  gem.buffers[2].placement = {G, 0x1fff'f000};
  NvMemFifoUapiPushbuf pb2(nv17, gem, mv(placements));
  CHECK(pb2.check(client, request(2, 0, 1), cv(bos), ArrayView<const NvMemFifoUapiPushbufReloc>(), cv(far)) == E::Ok);
  CHECK(pb2.place_and_relocate(mv(bos), ArrayView<const NvMemFifoUapiPushbufReloc>()) == E::Ok);
  CHECK(pb2.submit_legacy(r, kRingAddress, userd, time, cv(bos), cv(far)) == E::Ok);   // 0x1fff'fff8 is still inside
  const uint32_t at = r.current();
  gem.buffers[2].placement = {G, 0x2000'0000};
  CHECK(pb2.check(client, request(2, 0, 1), cv(bos), ArrayView<const NvMemFifoUapiPushbufReloc>(), cv(far)) == E::Ok);
  CHECK(pb2.place_and_relocate(mv(bos), ArrayView<const NvMemFifoUapiPushbufReloc>()) == E::Ok);
  CHECK(pb2.submit_legacy(r, kRingAddress, userd, time, cv(bos), cv(far)) == E::Einval);
  CHECK(r.current() == at && ring[at] == 0xdeadbeef);

  // An unmappable push cannot get its return JUMP.
  gem.buffers[2].placement = {G, 0x1000'0000};
  gem.buffers[2].mappable = false;
  CHECK(pb2.check(client, request(2, 0, 1), cv(bos), ArrayView<const NvMemFifoUapiPushbufReloc>(), cv(far)) == E::Ok);
  CHECK(pb2.place_and_relocate(mv(bos), ArrayView<const NvMemFifoUapiPushbufReloc>()) == E::Ok);
  CHECK(pb2.submit_legacy(r, kRingAddress, userd, time, cv(bos), cv(far)) == E::Enomem);
  CHECK(r.current() == at && ring[at] == 0xdeadbeef);
  gem.buffers[2].mappable = true;

  // A full ring: the fetcher sits at the start, so the wrap cannot be made; after 2000 ms nothing of the submission is written.
  std::vector<uint32_t> small(0x40, 0xdeadbeef);
  NvMemFifoDmaRing full(nv17, ArrayView<uint32_t>(small.data(), small.size()), kRingAddress);
  CHECK(full.init());
  CHECK(full.advance(full.free()));
  full.kick(userd);
  userd.poke(0x44, kRingAddress + 32 * 4);
  const uint64_t before = time.total_delay_us();
  CHECK(pb2.submit_legacy(full, kRingAddress, userd, time, cv(bos), cv(far)) == E::Ebusy);
  CHECK(time.total_delay_us() - before >= 2'000'000);
  CHECK(small[32] == 0xdeadbeef && small[33] == 0xdeadbeef);
  CHECK(gem.word(2, 0xff8) == (0x20000000u | (kRingAddress + at * 4)));   // still the return JUMP of the last submission that went in
}

}  // namespace

int main() {
  limits_and_checks();
  placement_and_relocations();
  gpfifo_submission();
  call_submission();
  jump_submission();
  return nvmftest::report("NvMemFifoUapiPushbufTest");
}
