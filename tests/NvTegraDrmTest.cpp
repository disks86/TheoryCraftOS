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

// Host test of the Tegra DRM user interface (Tegra.md 9.1, 10.7, 10.8, 17.1, 17.2): the ioctl numbers and the DRM core's argument sizing; the
// layout helpers; the format modifiers and tiling modes (every bit flip of every valid modifier); GEM objects; the legacy channel ioctls with the
// host1x firewall and its relocations; the syncpoint ioctls; the new channel interface with the Tegra DRM firewall, buffer relocations, in- and
// out-fences, engine power and the error code of every refusal. Against the host1x model of tests/FakeNvTegraHost1x.hpp, pumped (no threads).
//
// Run: tests/run_host_tests.sh NvTegraDrmTest
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <map>
#include <string>
#include <vector>
#include "FakeNvTegraHost1x.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraDrm.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraModifiers.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraUapi.hpp"

using namespace hardware;
using namespace hardware::nv_tegra;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

namespace E = uapi_err;

// A process's memory: a few regions at made-up addresses.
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
    ++reads;
    for (const auto& [start, bytes] : regions_) {
      if (address >= start && address - start <= bytes.size() && out.size() <= bytes.size() - (address - start)) {
        for (uint64_t i = 0; i < out.size(); ++i) out[i] = bytes[address - start + i];
        return true;
      }
    }
    return false;
  }
  uint32_t reads = 0;

 private:
  std::map<uint64_t, std::vector<uint8_t>> regions_;
  uint64_t next_ = 0x7000'0000'0000ull;
};

class FakeSyncobjs final : public INvTegraSyncobjs {
 public:
  int in_fences(uint32_t handle, ArrayView<NvTegraFence> out, uint32_t* count) override {
    *count = 0;
    auto it = objects.find(handle);
    if (it == objects.end()) return E::kEnoent;
    if (it->second.empty()) return E::kEinval;
    for (const NvTegraFence& f : it->second) out[(*count)++] = f;
    return 0;
  }
  bool exists(uint32_t handle) override { return objects.count(handle) != 0; }
  void set_fence(uint32_t handle, const NvTegraFence& fence) override { objects[handle] = {fence}; }
  std::map<uint32_t, std::vector<NvTegraFence>> objects;
};

class FakeEngine final : public INvTegraEngine {
 public:
  int get() override {
    if (refuse) return E::kEnodev;
    ++references;
    return 0;
  }
  void put() override { --references; }
  int references = 0;
  bool refuse = false;
};

// An argument buffer of one ioctl, filled through the layout offsets.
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
  uint64_t get64(uint32_t offset) { return uapi_get64(view(), offset); }
};

struct Rig {
  FakeNvTegraBoard board;
  NvTegraHost1x host1x;
  NvTegraDrmDevice device;
  FakeUser user;
  FakeSyncobjs syncobjs;
  bool ok = false;
  explicit Rig(NvTegraSoc soc) : board(soc) {
    if (host1x.start(board.config(true)) != NvTegraHost1x::StartError::None) return;
    NvTegraDrmDevice::Config c;
    c.host1x = &host1x;
    c.allocator = &board.arena;
    c.time = &board.time;
    ok = device.initialize(c);
  }
  ~Rig() {
    device.shutdown();
    host1x.stop();
  }
  const NvTegraSocInfo& soc() { return board.host1x.info(); }
  uint32_t incr(uint32_t id) {
    const NvTegraHost1xLayout l = host1x_layout(soc());
    return op::incr_syncpt(id, syncpt_cond::kOpDone, l.incr_cond_shift, l.incr_index_mask);
  }
};

uint32_t gem_create(NvTegraDrmFile& file, uint64_t size, uint32_t flags = 0, int* error = nullptr) {
  Arg a(gem_create::kSize);
  a.u64(gem_create::kSizeField, size).u32(gem_create::kFlags, flags);
  const int e = file.ioctl(ioctl_nr::kGemCreate, a.view());
  if (error) *error = e;
  return e == 0 ? a.get32(gem_create::kHandle) : 0;
}

// --------------------------------------------------------------------------------------------------------------------------- UAPI and modifiers

void test_ioctl_numbers() {
  // tegra_drm.h: DRM_IOWR(DRM_COMMAND_BASE + n, struct).
  CHECK(ioctl_request_of(*find_ioctl(ioctl_nr::kGemCreate)) == 0xC0106440u);
  CHECK(ioctl_request_of(*find_ioctl(ioctl_nr::kSubmit)) == 0xC0586448u);
  CHECK(ioctl_request_of(*find_ioctl(ioctl_nr::kChannelOpen)) == 0xC0186450u);
  CHECK(ioctl_request_of(*find_ioctl(ioctl_nr::kChannelSubmit)) == 0xC0406454u);
  CHECK(ioctl_request_of(*find_ioctl(ioctl_nr::kSyncpointWait)) == 0xC0186462u);
  CHECK(ioctl_request_of(*find_ioctl(ioctl_nr::kGemGetFlags)) == 0xC008644Du);
  uint32_t count = 0;
  for (uint32_t nr = 0; nr < 0x60; ++nr) count += find_ioctl(nr) != nullptr;
  CHECK(count == 22);

  NvTegraIoctlPlan plan;
  CHECK(ioctl_plan(ioctl_request(3, 16, 'e', 0x40), &plan) == E::kEnotty);
  CHECK(ioctl_plan(ioctl_request(3, 16, 'd', 0x02), &plan) == kDrmCoreIoctl);
  CHECK(ioctl_plan(ioctl_request(3, 16, 'd', 0x4e), &plan) == E::kEinval);   // 0x0e: no ioctl
  CHECK(ioctl_plan(ioctl_request(3, 16, 'd', 0xA0), &plan) == E::kEinval);
  // The full request.
  CHECK(ioctl_plan(0xC0406454u, &plan) == 0 && plan.ioctl->nr == ioctl_nr::kChannelSubmit && plan.in_bytes == 64 && plan.out_bytes == 64 &&
        plan.kernel_bytes == 64);
  // An older, shorter structure: only its bytes are copied, the rest of the kernel's is zero.
  CHECK(ioctl_plan(ioctl_request(3, 48, 'd', 0x54), &plan) == 0 && plan.in_bytes == 48 && plan.kernel_bytes == 64);
  std::vector<uint8_t> user(48, 0xAB), kernel(64, 0xCD);
  CHECK(ioctl_prepare_argument(plan, ConstByteView(user.data(), user.size()), ByteView(kernel.data(), kernel.size())) == 0);
  CHECK(kernel[47] == 0xAB && kernel[48] == 0 && kernel[63] == 0);
  CHECK(ioctl_result_bytes(plan, ConstByteView(kernel.data(), kernel.size())).size() == 48);
  // A write-only request copies nothing back; a read-only one copies nothing in.
  CHECK(ioctl_plan(ioctl_request(kIocWrite, 16, 'd', 0x40), &plan) == 0 && plan.in_bytes == 16 && plan.out_bytes == 0);
  CHECK(ioctl_plan(ioctl_request(kIocRead, 16, 'd', 0x40), &plan) == 0 && plan.in_bytes == 0 && plan.out_bytes == 16 && plan.kernel_bytes == 16);
  CHECK(ioctl_plan(ioctl_request(0, 0, 'd', 0x40), &plan) == 0 && plan.kernel_bytes == 16);
  // A longer structure than the kernel's: the buffer grows to it.
  CHECK(ioctl_plan(ioctl_request(3, 40, 'd', 0x40), &plan) == 0 && plan.kernel_bytes == 40);
  // Truncated input and a short kernel buffer.
  CHECK(ioctl_plan(0xC0406454u, &plan) == 0);
  CHECK(ioctl_prepare_argument(plan, ConstByteView(user.data(), 48), ByteView(kernel.data(), 64)) == E::kEfault);
  CHECK(ioctl_prepare_argument(plan, ConstByteView(user.data(), 48), ByteView(kernel.data(), 63)) == E::kEinval);
  CHECK(ioctl_result_bytes(plan, ConstByteView(kernel.data(), 10)).size() == 0);
}

void test_fields() {
  uint8_t b[12] = {};
  ByteView v(b, sizeof b);
  uapi_put64(v, 4, 0x1122334455667788ull);
  CHECK(b[4] == 0x88 && b[11] == 0x11 && uapi_get32(v, 4) == 0x55667788u && uapi_get64(v, 4) == 0x1122334455667788ull);
  // Past the end: read 0, write nothing.
  uapi_put32(v, 9, 0xFFFFFFFFu);
  uapi_put64(v, 5, 0);
  uapi_put32(v, 0xFFFFFFFFu, 1);
  CHECK(b[9] == 0x33 && uapi_get32(v, 9) == 0 && uapi_get64(v, 5) == 0 && uapi_get32(v, 0xFFFFFFFEu) == 0 && uapi_get32(v, 8) == 0x11223344u);
}

void test_modifiers() {
  const NvTegraSocInfo& t210 = *soc_info(NvTegraSoc::Tegra210);
  const NvTegraSocInfo& t194 = *soc_info(NvTegraSoc::Tegra194);
  CHECK(kModifierTegraTiled == 0x0300000000000001ull && modifier_16bx2_block(0) == 0x0300000000000010ull && modifier_16bx2_block(5) == 0x0300000000000015ull);
  std::vector<uint64_t> valid = {kModifierLinear, kModifierTegraTiled};
  for (uint32_t h = 0; h <= kMaxBlockHeightLog2; ++h) valid.push_back(modifier_16bx2_block(h));
  for (const uint64_t m : valid) {
    const Optional<NvTegraTiling> t = tiling_of_modifier(m, t210);
    CHECK(t.has_value() && modifier_of_tiling(*t) == m);
  }
  CHECK(tiling_of_modifier(modifier_16bx2_block(6), t210).has_value() == false);
  // The sector-layout bit: only on Tegra194, and only with block-linear.
  const uint64_t sector = modifier_16bx2_block(4) | kModifierSectorLayoutBit;
  CHECK(!tiling_of_modifier(sector, t210).has_value());
  const Optional<NvTegraTiling> s = tiling_of_modifier(sector, t194);
  CHECK(s.has_value() && s->mode == NvTegraTilingMode::Block && s->value == 4 && s->gpu_sector_layout && modifier_of_tiling(*s) == sector);
  CHECK(!tiling_of_modifier(kModifierTegraTiled | kModifierSectorLayoutBit, t194).has_value());
  // Every single-bit flip of every valid modifier: refused, or a valid modifier that maps back to itself.
  uint32_t accepted = 0;
  for (const uint64_t m : valid) {
    for (uint32_t bit = 0; bit < 64; ++bit) {
      const uint64_t flipped = m ^ (1ull << bit);
      for (const NvTegraSocInfo* soc : {&t210, &t194}) {
        const Optional<NvTegraTiling> t = tiling_of_modifier(flipped, *soc);
        if (!t.has_value()) continue;
        ++accepted;
        CHECK(modifier_of_tiling(*t) == flipped);
      }
    }
  }
  CHECK(accepted > 0);
  // SET_TILING's modes.
  CHECK(tiling_of_mode(0, 0).has_value() && !tiling_of_mode(0, 1).has_value());
  CHECK(tiling_of_mode(1, 0).has_value() && !tiling_of_mode(1, 2).has_value());
  CHECK(tiling_of_mode(2, 5).has_value() && tiling_of_mode(2, 5)->value == 5 && !tiling_of_mode(2, 6).has_value());
  CHECK(!tiling_of_mode(3, 0).has_value() && !tiling_of_mode(0xFFFFFFFFu, 0).has_value());
  CHECK(engine_version(NvTegraSoc::Tegra194, host1x_class::kVic).has_value() && *engine_version(NvTegraSoc::Tegra194, host1x_class::kVic) == 0x19u);
  CHECK(!engine_version(NvTegraSoc::Tegra20, host1x_class::kVic).has_value());
}

// ---------------------------------------------------------------------------------------------------------------------------------- GEM

void test_gem() {
  Rig rig(NvTegraSoc::Tegra210);
  CHECK(rig.ok);
  NvTegraDrmFile file(rig.device, rig.user);
  int error = 0;
  CHECK(gem_create(file, 0, 0, &error) == 0 && error == E::kEinval);
  CHECK(gem_create(file, ~uint64_t{0}, 0, &error) == 0 && error == E::kEinval);
  const uint32_t a = gem_create(file, 1);
  const uint32_t b = gem_create(file, 0x2001, kGemCreateTiled | kGemCreateBottomUp | 0x80);   // unknown bits ignored
  CHECK(a == 1 && b == 2);
  CHECK(file.buffer(a)->size() == 0x1000 && file.buffer(b)->size() == 0x3000);
  CHECK(file.buffer(a)->bus() < (1ull << 32));   // Tegra210 host1x: 32-bit DMA... (Below4G for pre-HW06 chips)
  Arg m(gem_mmap::kSize);
  m.u32(gem_mmap::kHandle, a);
  CHECK(file.ioctl(ioctl_nr::kGemMmap, m.view()) == 0);
  const uint64_t offset_a = m.get64(gem_mmap::kOffset);
  m.u32(gem_mmap::kHandle, b);
  CHECK(file.ioctl(ioctl_nr::kGemMmap, m.view()) == 0);
  const uint64_t offset_b = m.get64(gem_mmap::kOffset);
  CHECK(offset_a >= kGemMmapOffsetStart && offset_b >= offset_a + 0x1000);
  CHECK(file.mmap_buffer(offset_b, 0x3000) == file.buffer(b) && !file.mmap_buffer(offset_b, 0x3001) && !file.mmap_buffer(offset_b + 1, 1));
  m.u32(gem_mmap::kHandle, 77);
  CHECK(file.ioctl(ioctl_nr::kGemMmap, m.view()) == E::kEinval);
  // Tiling and flags.
  Arg t(gem_tiling::kSize);
  t.u32(gem_tiling::kHandle, b);
  CHECK(file.ioctl(ioctl_nr::kGemGetTiling, t.view()) == 0 && t.get32(gem_tiling::kMode) == 1 && t.get32(gem_tiling::kValue) == 0);
  Arg f(gem_flags::kSize);
  f.u32(gem_flags::kHandle, b);
  CHECK(file.ioctl(ioctl_nr::kGemGetFlags, f.view()) == 0 && f.get32(gem_flags::kFlags) == kGemBottomUp);
  t.u32(gem_tiling::kHandle, a).u32(gem_tiling::kMode, 2).u32(gem_tiling::kValue, 5);
  CHECK(file.ioctl(ioctl_nr::kGemSetTiling, t.view()) == 0);
  t.u32(gem_tiling::kMode, 0).u32(gem_tiling::kValue, 0);
  CHECK(file.ioctl(ioctl_nr::kGemGetTiling, t.view()) == 0 && t.get32(gem_tiling::kMode) == 2 && t.get32(gem_tiling::kValue) == 5);
  t.u32(gem_tiling::kMode, 2).u32(gem_tiling::kValue, 6);
  CHECK(file.ioctl(ioctl_nr::kGemSetTiling, t.view()) == E::kEinval);
  t.u32(gem_tiling::kMode, 0).u32(gem_tiling::kValue, 1);
  CHECK(file.ioctl(ioctl_nr::kGemSetTiling, t.view()) == E::kEinval);
  t.u32(gem_tiling::kMode, 3).u32(gem_tiling::kValue, 0);
  CHECK(file.ioctl(ioctl_nr::kGemSetTiling, t.view()) == E::kEinval);
  t.u32(gem_tiling::kHandle, 9).u32(gem_tiling::kMode, 0);
  CHECK(file.ioctl(ioctl_nr::kGemSetTiling, t.view()) == E::kEnoent && file.ioctl(ioctl_nr::kGemGetTiling, t.view()) == E::kEnoent);
  f.u32(gem_flags::kHandle, a).u32(gem_flags::kFlags, 2);
  CHECK(file.ioctl(ioctl_nr::kGemSetFlags, f.view()) == E::kEinval);
  f.u32(gem_flags::kFlags, kGemBottomUp);
  CHECK(file.ioctl(ioctl_nr::kGemSetFlags, f.view()) == 0 && file.buffer(a)->flags() == kGemBottomUp);
  f.u32(gem_flags::kHandle, 9);
  CHECK(file.ioctl(ioctl_nr::kGemSetFlags, f.view()) == E::kEnoent && file.ioctl(ioctl_nr::kGemGetFlags, f.view()) == E::kEnoent);
  // Handles: closed, reused lowest first; an import shares the object.
  CHECK(file.gem_close(a) == 0 && file.gem_close(a) == E::kEinval && !file.buffer(a));
  CHECK(gem_create(file, 0x1000) == 1);
  NvTegraDrmFile other(rig.device, rig.user);
  uint32_t imported = 0;
  CHECK(other.gem_open(file.buffer(b), &imported) == 0 && imported == 1 && other.buffer(1) == file.buffer(b));
  CHECK(other.gem_open(SharedPointer<NvTegraBuffer>(), &imported) == E::kEinval);
  // Short arguments and unknown numbers.
  uint8_t small[8] = {};
  CHECK(file.ioctl(ioctl_nr::kGemCreate, ByteView(small, 8)) == E::kEinval && file.ioctl(0x0e, ByteView(small, 8)) == E::kEinval);
  file.close();
  CHECK(!file.buffer(b) && file.ioctl(ioctl_nr::kGemCreate, Arg(16).view()) == E::kEnodev);
  CHECK(other.buffer(1));   // the import keeps it
}

// ---------------------------------------------------------------------------------------------------------------------------------- legacy

struct LegacyRig : Rig {
  FakeEngine engine;
  explicit LegacyRig(NvTegraSoc soc = NvTegraSoc::Tegra114) : Rig(soc) {
    NvTegraEngineClient c;
    c.host1x_class = host1x_class::kGr2d;
    c.version = 0x35;
    c.classes[0] = host1x_class::kGr2dSb;
    c.syncpoint_base = true;
    c.engine = &engine;
    ok = ok && device.add_client(c);
    NvTegraEngineClient g3;
    g3.host1x_class = host1x_class::kGr3d;
    ok = ok && device.add_client(g3);
  }
};

uint64_t open_channel(NvTegraDrmFile& file, uint32_t cls, int* error = nullptr) {
  Arg a(open_channel::kSize);
  a.u32(open_channel::kClient, cls);
  const int e = file.ioctl(ioctl_nr::kOpenChannel, a.view());
  if (error) *error = e;
  return e == 0 ? a.get64(open_channel::kContext) : 0;
}

void put_words(NvTegraBuffer& buffer, uint64_t byte_offset, const std::vector<uint32_t>& words) {
  ByteView v = buffer.view();
  for (size_t i = 0; i < words.size(); ++i) uapi_put32(v, static_cast<uint32_t>(byte_offset + i * 4), words[i]);
}

void test_legacy_contexts() {
  LegacyRig rig;
  CHECK(rig.ok);
  CHECK(!rig.device.add_client(NvTegraEngineClient{}));
  NvTegraEngineClient dup;
  dup.host1x_class = host1x_class::kGr2d;
  CHECK(!rig.device.add_client(dup));
  NvTegraDrmFile file(rig.device, rig.user);
  int error = 0;
  CHECK(open_channel(file, host1x_class::kVic, &error) == 0 && error == E::kEnodev);
  const uint64_t context = open_channel(file, host1x_class::kGr2d);
  CHECK(context == 1 && rig.engine.references == 1);
  CHECK(open_channel(file, host1x_class::kGr2d) == 2 && rig.engine.references == 2);
  Arg g(get_syncpt::kSize);
  g.u64(get_syncpt::kContext, context);
  CHECK(file.ioctl(ioctl_nr::kGetSyncpt, g.view()) == 0);
  const uint32_t id = g.get32(get_syncpt::kId);
  CHECK(rig.host1x.syncpoints().allocated(id));
  g.u32(get_syncpt::kIndex, 1);
  CHECK(file.ioctl(ioctl_nr::kGetSyncpt, g.view()) == E::kEinval);
  g.u64(get_syncpt::kContext, 99).u32(get_syncpt::kIndex, 0);
  CHECK(file.ioctl(ioctl_nr::kGetSyncpt, g.view()) == E::kEnodev);
  g.u64(get_syncpt::kContext, 0x100000001ull);
  CHECK(file.ioctl(ioctl_nr::kGetSyncpt, g.view()) == E::kEnodev);
  Arg base(get_syncpt_base::kSize);
  base.u64(get_syncpt_base::kContext, context);
  CHECK(file.ioctl(ioctl_nr::kGetSyncptBase, base.view()) == 0 && base.get32(get_syncpt_base::kId) < rig.soc().syncpoint_bases);
  base.u32(get_syncpt_base::kSyncpt, 1);
  CHECK(file.ioctl(ioctl_nr::kGetSyncptBase, base.view()) == E::kEinval);
  base.u64(get_syncpt_base::kContext, 5).u32(get_syncpt_base::kSyncpt, 0);
  CHECK(file.ioctl(ioctl_nr::kGetSyncptBase, base.view()) == E::kEnodev);
  // gr3d's client has no base.
  const uint64_t g3 = open_channel(file, host1x_class::kGr3d);
  base.u64(get_syncpt_base::kContext, g3);
  CHECK(g3 == 3 && file.ioctl(ioctl_nr::kGetSyncptBase, base.view()) == E::kEnxio);
  // Engine power refused.
  rig.engine.refuse = true;
  CHECK(open_channel(file, host1x_class::kGr2d, &error) == 0 && error == E::kEnodev);
  rig.engine.refuse = false;
  // Closing.
  Arg c(close_channel::kSize);
  c.u64(close_channel::kContext, 2);
  CHECK(file.ioctl(ioctl_nr::kCloseChannel, c.view()) == 0 && rig.engine.references == 1);
  CHECK(file.ioctl(ioctl_nr::kCloseChannel, c.view()) == E::kEinval);
  CHECK(!rig.device.remove_client(host1x_class::kGr2d));   // context 1 still open
  file.close();
  CHECK(rig.engine.references == 0 && rig.device.remove_client(host1x_class::kGr2d) && !rig.device.remove_client(host1x_class::kGr2d));
  CHECK(!rig.host1x.syncpoints().allocated(id));   // the client's syncpoint went with it
}

struct LegacySubmit {
  Arg args{submit::kSize};
  std::vector<uint8_t> cmdbufs, relocs, syncpt;
  LegacySubmit& cmdbuf(uint32_t handle, uint32_t offset, uint32_t words) {
    std::vector<uint8_t> e(submit_cmdbuf::kSize);
    ByteView v(e.data(), e.size());
    uapi_put32(v, submit_cmdbuf::kHandle, handle);
    uapi_put32(v, submit_cmdbuf::kOffset, offset);
    uapi_put32(v, submit_cmdbuf::kWords, words);
    cmdbufs.insert(cmdbufs.end(), e.begin(), e.end());
    return *this;
  }
  LegacySubmit& reloc(uint32_t cmdbuf, uint32_t cmdbuf_offset, uint32_t target, uint32_t target_offset, uint32_t shift = 0) {
    std::vector<uint8_t> e(submit_reloc::kSize);
    ByteView v(e.data(), e.size());
    uapi_put32(v, submit_reloc::kCmdbufHandle, cmdbuf);
    uapi_put32(v, submit_reloc::kCmdbufOffset, cmdbuf_offset);
    uapi_put32(v, submit_reloc::kTargetHandle, target);
    uapi_put32(v, submit_reloc::kTargetOffset, target_offset);
    uapi_put32(v, submit_reloc::kShift, shift);
    relocs.insert(relocs.end(), e.begin(), e.end());
    return *this;
  }
  int run(NvTegraDrmFile& file, FakeUser& user, uint64_t context, uint32_t id, uint32_t incrs) {
    syncpt.assign(8, 0);
    uapi_put32(ByteView(syncpt.data(), 8), 0, id);
    uapi_put32(ByteView(syncpt.data(), 8), 4, incrs);
    if (!args.get32(submit::kNumSyncpts)) args.u32(submit::kNumSyncpts, 1);
    args.u64(submit::kContext, context);
    if (!args.get32(submit::kNumCmdbufs)) args.u32(submit::kNumCmdbufs, static_cast<uint32_t>(cmdbufs.size() / 16));
    if (!args.get32(submit::kNumRelocs)) args.u32(submit::kNumRelocs, static_cast<uint32_t>(relocs.size() / 24));
    if (!args.get64(submit::kSyncpts)) args.u64(submit::kSyncpts, user.add(syncpt));
    if (!args.get64(submit::kCmdbufs)) args.u64(submit::kCmdbufs, cmdbufs.empty() ? 0 : user.add(cmdbufs));
    if (!args.get64(submit::kRelocs)) args.u64(submit::kRelocs, relocs.empty() ? 0 : user.add(relocs));
    return file.ioctl(ioctl_nr::kSubmit, args.view());
  }
};

void test_legacy_submit() {
  LegacyRig rig;
  CHECK(rig.ok);
  NvTegraDrmFile file(rig.device, rig.user);
  const uint64_t context = open_channel(file, host1x_class::kGr2d);
  Arg g(get_syncpt::kSize);
  g.u64(get_syncpt::kContext, context);
  CHECK(file.ioctl(ioctl_nr::kGetSyncpt, g.view()) == 0);
  const uint32_t id = g.get32(get_syncpt::kId);
  const uint32_t cmd = gem_create(file, 0x1000), target = gem_create(file, 0x1000);
  // At byte 0x40: SETCLASS gr2d; INCR 0x2b (an address register, placeholder); INCR_SYNCPT.
  const std::vector<uint32_t> words = {op::setclass(0, host1x_class::kGr2d, 0), op::incr(0x2b, 1), 0xDEAD0000u, op::nonincr(0, 1), rig.incr(id)};
  put_words(*file.buffer(cmd), 0x40, words);
  const uint64_t expected = file.buffer(target)->bus() + 0x100;
  {
    LegacySubmit s;
    s.cmdbuf(cmd, 0x40, 5).reloc(cmd, 0x48, target, 0x100);
    s.args.u32(submit::kTimeout, 500);
    CHECK(s.run(file, rig.user, context, id, 1) == 0);
    const uint32_t fence = s.args.get32(submit::kFence);
    CHECK(fence == rig.host1x.syncpoints().max(id));
    Arg w(syncpt_wait::kSize);
    w.u32(syncpt_wait::kId, id).u32(syncpt_wait::kThresh, fence).u32(syncpt_wait::kTimeout, kSyncptWaitInfinite);
    CHECK(file.ioctl(ioctl_nr::kSyncptWait, w.view()) == 0 && w.get32(syncpt_wait::kValue) == fence);
    const std::vector<uint32_t> seen = rig.board.host1x.engine_values(host1x_class::kGr2d, 0x2b);
    CHECK(seen.size() == 1 && seen[0] == static_cast<uint32_t>(expected));
    CHECK(uapi_get32(file.buffer(cmd)->view(), 0x48) == 0xDEAD0000u);   // the user's buffer is not patched
    CHECK(file.jobs_in_flight() == 0 && rig.engine.references == 1);
  }
  auto refused = [&](int expected_error, auto&& build) {
    LegacySubmit s;
    s.cmdbuf(cmd, 0x40, 5).reloc(cmd, 0x48, target, 0x100);
    build(s);
    const int e = s.run(file, rig.user, s.args.get64(submit::kContext) ? s.args.get64(submit::kContext) : context, id, 1);
    if (e != expected_error) printf("  legacy submit: got %d, expected %d\n", e, expected_error);
    return e == expected_error;
  };
  CHECK(refused(E::kEnodev, [](LegacySubmit& s) { s.args.u64(submit::kContext, 9); }));
  CHECK(refused(E::kEinval, [](LegacySubmit& s) { s.args.u32(submit::kNumSyncpts, 2); }));
  CHECK(refused(E::kEinval, [](LegacySubmit& s) { s.args.u32(submit::kNumWaitchks, 1); }));
  CHECK(refused(E::kEinval, [&](LegacySubmit& s) { s.cmdbufs.clear(); s.cmdbuf(cmd, 0x40, 16384); }));
  CHECK(refused(E::kEnoent, [&](LegacySubmit& s) { s.cmdbufs.clear(); s.cmdbuf(77, 0x40, 5); }));
  CHECK(refused(E::kEinval, [&](LegacySubmit& s) { s.cmdbufs.clear(); s.cmdbuf(cmd, 0x1000 - 16, 5); }));   // past the object
  CHECK(refused(E::kEinval, [&](LegacySubmit& s) { s.cmdbufs.clear(); s.cmdbuf(cmd, 0x42, 5); }));          // not word aligned
  CHECK(refused(E::kEinval, [&](LegacySubmit& s) { s.cmdbufs.clear(); s.relocs.clear(); }));                // no gather
  CHECK(refused(E::kEnoent, [&](LegacySubmit& s) { s.relocs.clear(); s.reloc(cmd, 0x48, 55, 0); }));
  CHECK(refused(E::kEnoent, [&](LegacySubmit& s) { s.relocs.clear(); s.reloc(55, 0x48, target, 0); }));
  CHECK(refused(E::kEinval, [&](LegacySubmit& s) { s.relocs.clear(); s.reloc(cmd, 0x49, target, 0); }));
  CHECK(refused(E::kEinval, [&](LegacySubmit& s) { s.relocs.clear(); s.reloc(cmd, 0x1000, target, 0); }));
  CHECK(refused(E::kEinval, [&](LegacySubmit& s) { s.relocs.clear(); s.reloc(cmd, 0x48, target, 0x1000); }));
  CHECK(refused(E::kEinval, [&](LegacySubmit& s) { s.relocs.clear(); }));                                   // the firewall: an address without one
  CHECK(refused(E::kEinval, [&](LegacySubmit& s) { s.relocs.clear(); s.reloc(cmd, 0x4c, target, 0); }));     // at a non-address word
  CHECK(refused(E::kEinval, [&](LegacySubmit& s) { s.relocs.clear(); s.reloc(cmd, 0x48, target, 0, 8); }));  // a shift on gr2d
  CHECK(refused(E::kEinval, [&](LegacySubmit& s) { s.reloc(cmd, 0x20, target, 0); }));                       // patches no gather
  CHECK(refused(E::kEfault, [&](LegacySubmit& s) { s.args.u64(submit::kRelocs, 0x10); }));
  CHECK(refused(E::kEfault, [&](LegacySubmit& s) { s.args.u64(submit::kCmdbufs, 0x10); }));
  CHECK(refused(E::kEfault, [&](LegacySubmit& s) { s.args.u64(submit::kSyncpts, 0x10); }));
  CHECK(refused(E::kEinval, [&](LegacySubmit& s) { s.args.u32(submit::kNumRelocs, 5000); }));
  {
    LegacySubmit s;
    s.cmdbuf(cmd, 0x40, 5).reloc(cmd, 0x48, target, 0x100);
    CHECK(s.run(file, rig.user, context, rig.soc().syncpoints - 1, 1) == E::kEnoent);   // not allocated
    Optional<uint32_t> foreign = rig.host1x.allocate_syncpoint();
    LegacySubmit t;
    t.cmdbuf(cmd, 0x40, 5).reloc(cmd, 0x48, target, 0x100);
    CHECK(foreign.has_value() && t.run(file, rig.user, context, *foreign, 1) == E::kEinval);   // another's
    rig.host1x.free_syncpoint(*foreign);
  }
  // A class the client may not select.
  put_words(*file.buffer(cmd), 0x40, {op::setclass(0, host1x_class::kVic, 0)});
  CHECK(refused(E::kEinval, [](LegacySubmit&) {}));
  CHECK(file.jobs_in_flight() == 0 && rig.engine.references == 1);

  CHECK(rig.board.violations().empty());
}

void test_syncpoint_ioctls() {
  LegacyRig rig;
  CHECK(rig.ok);
  NvTegraDrmFile file(rig.device, rig.user);
  NvTegraDrmFile other(rig.device, rig.user);
  const uint64_t context = open_channel(file, host1x_class::kGr2d);
  Arg g(get_syncpt::kSize);
  g.u64(get_syncpt::kContext, context);
  CHECK(file.ioctl(ioctl_nr::kGetSyncpt, g.view()) == 0);
  const uint32_t id = g.get32(get_syncpt::kId);
  Arg r(syncpt_read::kSize);
  r.u32(syncpt_read::kId, id);
  CHECK(file.ioctl(ioctl_nr::kSyncptRead, r.view()) == 0);
  const uint32_t before = r.get32(syncpt_read::kValue);
  Arg i(syncpt_incr::kSize);
  i.u32(syncpt_incr::kId, id);
  CHECK(file.ioctl(ioctl_nr::kSyncptIncr, i.view()) == 0);
  CHECK(other.ioctl(ioctl_nr::kSyncptIncr, i.view()) == E::kEinval);   // not the other file's
  CHECK(other.ioctl(ioctl_nr::kSyncptRead, r.view()) == 0 && r.get32(syncpt_read::kValue) == before + 1);   // reading is open to all
  r.u32(syncpt_read::kId, rig.soc().syncpoints);
  CHECK(file.ioctl(ioctl_nr::kSyncptRead, r.view()) == E::kEinval);
  Arg w(syncpt_wait::kSize);
  w.u32(syncpt_wait::kId, id).u32(syncpt_wait::kThresh, before + 2).u32(syncpt_wait::kTimeout, 0);
  CHECK(file.ioctl(ioctl_nr::kSyncptWait, w.view()) == E::kEagain && w.get32(syncpt_wait::kValue) == before + 1);
  w.u32(syncpt_wait::kTimeout, 5);
  CHECK(file.ioctl(ioctl_nr::kSyncptWait, w.view()) == E::kEagain);
  w.u32(syncpt_wait::kThresh, before + 1);
  CHECK(file.ioctl(ioctl_nr::kSyncptWait, w.view()) == 0);
  w.u32(syncpt_wait::kId, 0xFFFFu);
  CHECK(file.ioctl(ioctl_nr::kSyncptWait, w.view()) == E::kEinval);
  // New interface syncpoints.
  Arg al(syncpoint_allocate::kSize);
  al.u32(syncpoint_allocate::kId, 3);
  CHECK(file.ioctl(ioctl_nr::kSyncpointAllocate, al.view()) == E::kEinval);
  al.u32(syncpoint_allocate::kId, 0);
  CHECK(file.ioctl(ioctl_nr::kSyncpointAllocate, al.view()) == 0);
  const uint32_t own = al.get32(syncpoint_allocate::kId);
  CHECK(rig.host1x.syncpoints().allocated(own) && own != id);
  Arg sw(syncpoint_wait::kSize);
  sw.u32(syncpoint_wait::kId, own).u32(syncpoint_wait::kThreshold, rig.host1x.syncpoints().read(own) + 1);
  sw.u64(syncpoint_wait::kTimeoutNs, 5);   // long past
  CHECK(file.ioctl(ioctl_nr::kSyncpointWait, sw.view()) == E::kEagain);
  sw.u64(syncpoint_wait::kTimeoutNs, static_cast<uint64_t>(-1));   // negative: past
  CHECK(file.ioctl(ioctl_nr::kSyncpointWait, sw.view()) == E::kEagain);
  sw.u64(syncpoint_wait::kTimeoutNs, (rig.board.time.now_us() + 2000) * 1000);
  const uint64_t start = rig.board.time.now_us();
  CHECK(file.ioctl(ioctl_nr::kSyncpointWait, sw.view()) == E::kEagain && rig.board.time.now_us() - start >= 2000 - 10);
  i.u32(syncpt_incr::kId, own);
  CHECK(file.ioctl(ioctl_nr::kSyncptIncr, i.view()) == 0);
  CHECK(file.ioctl(ioctl_nr::kSyncpointWait, sw.view()) == 0 && sw.get32(syncpoint_wait::kValue) == sw.get32(syncpoint_wait::kThreshold));
  sw.u32(syncpoint_wait::kPadding, 1);
  CHECK(file.ioctl(ioctl_nr::kSyncpointWait, sw.view()) == E::kEinval);
  Arg fr(syncpoint_free::kSize);
  fr.u32(syncpoint_free::kId, own);
  CHECK(other.ioctl(ioctl_nr::kSyncpointFree, fr.view()) == E::kEinval);
  CHECK(file.ioctl(ioctl_nr::kSyncpointFree, fr.view()) == 0 && !rig.host1x.syncpoints().allocated(own));
  CHECK(file.ioctl(ioctl_nr::kSyncpointFree, fr.view()) == E::kEinval);
  // Closing a file frees what it allocated.
  CHECK(other.ioctl(ioctl_nr::kSyncpointAllocate, Arg(8).view()) == 0);
  uint32_t allocated = 0;
  for (uint32_t s = 0; s < rig.soc().syncpoints; ++s) allocated += rig.host1x.syncpoints().allocated(s);
  other.close();
  uint32_t after = 0;
  for (uint32_t s = 0; s < rig.soc().syncpoints; ++s) after += rig.host1x.syncpoints().allocated(s);
  CHECK(after + 1 == allocated);
}

// ---------------------------------------------------------------------------------------------------------------------------------- channels

struct ChannelRig : Rig {
  FakeEngine engine;
  NvTegraDrmFile file;
  explicit ChannelRig(NvTegraSoc soc, uint32_t cls, uint32_t version, bool coherent = false) : Rig(soc), file(device, user, &syncobjs) {
    NvTegraEngineClient c;
    c.host1x_class = cls;
    c.version = version;
    c.cache_coherent = coherent;
    c.fallback_stream_id = 0x09;
    c.engine = &engine;
    ok = ok && device.add_client(c);
  }
  uint32_t open(uint32_t cls, int* error = nullptr, uint32_t* version = nullptr, uint32_t* caps = nullptr) {
    Arg a(channel_open::kSize);
    a.u32(channel_open::kHost1xClass, cls);
    const int e = file.ioctl(ioctl_nr::kChannelOpen, a.view());
    if (error) *error = e;
    if (version) *version = a.get32(channel_open::kVersion);
    if (caps) *caps = a.get32(channel_open::kCapabilities);
    return e == 0 ? a.get32(channel_open::kContext) : 0;
  }
  uint32_t map(uint32_t context, uint32_t handle, uint32_t flags, int* error = nullptr) {
    Arg a(channel_map::kSize);
    a.u32(channel_map::kContext, context).u32(channel_map::kHandle, handle).u32(channel_map::kFlags, flags);
    const int e = file.ioctl(ioctl_nr::kChannelMap, a.view());
    if (error) *error = e;
    return e == 0 ? a.get32(channel_map::kMapping) : 0;
  }
  uint32_t allocate() {
    Arg a(syncpoint_allocate::kSize);
    return file.ioctl(ioctl_nr::kSyncpointAllocate, a.view()) == 0 ? a.get32(syncpoint_allocate::kId) : 0;
  }
};

struct ChannelSubmit {
  Arg args{channel_submit::kSize};
  std::vector<uint32_t> data;
  std::vector<uint8_t> bufs, cmds;
  ChannelSubmit& buf(uint32_t mapping, uint64_t target_offset, uint32_t word, uint32_t shift, uint32_t flags = 0) {
    std::vector<uint8_t> e(submit_buf::kSize);
    ByteView v(e.data(), e.size());
    uapi_put32(v, submit_buf::kMapping, mapping);
    uapi_put32(v, submit_buf::kFlags, flags);
    uapi_put64(v, submit_buf::kTargetOffset, target_offset);
    uapi_put32(v, submit_buf::kGatherOffsetWords, word);
    uapi_put32(v, submit_buf::kShift, shift);
    bufs.insert(bufs.end(), e.begin(), e.end());
    return *this;
  }
  ChannelSubmit& cmd(uint32_t type, uint32_t a, uint32_t b = 0, uint32_t flags = 0, uint32_t reserved = 0) {
    std::vector<uint8_t> e(submit_cmd::kSize);
    ByteView v(e.data(), e.size());
    uapi_put32(v, submit_cmd::kType, type);
    uapi_put32(v, submit_cmd::kFlags, flags);
    uapi_put32(v, 8, a);
    uapi_put32(v, 12, b);
    uapi_put32(v, 20, reserved);
    cmds.insert(cmds.end(), e.begin(), e.end());
    return *this;
  }
  int run(ChannelRig& rig, uint32_t context, uint32_t id, uint32_t increments) {
    args.u32(channel_submit::kContext, context).u32(channel_submit::kSyncptId, id).u32(channel_submit::kSyncptIncrements, increments);
    if (!args.get32(channel_submit::kNumBufs)) args.u32(channel_submit::kNumBufs, static_cast<uint32_t>(bufs.size() / 24));
    if (!args.get32(channel_submit::kNumCmds)) args.u32(channel_submit::kNumCmds, static_cast<uint32_t>(cmds.size() / 24));
    if (!args.get32(channel_submit::kGatherDataWords)) args.u32(channel_submit::kGatherDataWords, static_cast<uint32_t>(data.size()));
    if (!args.get64(channel_submit::kGatherDataPtr) && !data.empty()) args.u64(channel_submit::kGatherDataPtr, rig.user.add_words(data));
    if (!args.get64(channel_submit::kBufsPtr) && !bufs.empty()) args.u64(channel_submit::kBufsPtr, rig.user.add(bufs));
    if (!args.get64(channel_submit::kCmdsPtr) && !cmds.empty()) args.u64(channel_submit::kCmdsPtr, rig.user.add(cmds));
    return rig.file.ioctl(ioctl_nr::kChannelSubmit, args.view());
  }
};

void test_channel_open_map() {
  ChannelRig rig(NvTegraSoc::Tegra194, host1x_class::kVic, 0x19, true);
  CHECK(rig.ok);
  int error = 0;
  uint32_t version = 0, caps = 0;
  Arg a(channel_open::kSize);
  a.u32(channel_open::kHost1xClass, host1x_class::kVic).u32(channel_open::kFlags, 1);
  CHECK(rig.file.ioctl(ioctl_nr::kChannelOpen, a.view()) == E::kEinval);
  CHECK(rig.open(host1x_class::kNvDec, &error) == 0 && error == E::kEnodev);
  const uint32_t context = rig.open(host1x_class::kVic, &error, &version, &caps);
  CHECK(context == 1 && version == 0x19 && caps == kChannelCapCacheCoherent && rig.engine.references == 1);
  const uint32_t handle = gem_create(rig.file, 0x4000);
  CHECK(rig.map(context, handle, 4, &error) == 0 && error == E::kEinval);
  CHECK(rig.map(context, handle, 0, &error) == 0 && error == E::kEinval);
  CHECK(rig.map(9, handle, kChannelMapRead, &error) == 0 && error == E::kEinval);
  CHECK(rig.map(context, 9, kChannelMapRead, &error) == 0 && error == E::kEinval);
  CHECK(rig.map(context, handle, kChannelMapReadWrite) == 1 && rig.map(context, handle, kChannelMapWrite) == 2);
  Arg u(channel_unmap::kSize);
  u.u32(channel_unmap::kContext, context).u32(channel_unmap::kMapping, 1);
  CHECK(rig.file.ioctl(ioctl_nr::kChannelUnmap, u.view()) == 0 && rig.file.ioctl(ioctl_nr::kChannelUnmap, u.view()) == E::kEinval);
  u.u32(channel_unmap::kContext, 5).u32(channel_unmap::kMapping, 2);
  CHECK(rig.file.ioctl(ioctl_nr::kChannelUnmap, u.view()) == E::kEinval);
  CHECK(rig.map(context, handle, kChannelMapRead) == 1);   // the lowest free id again
  // Closing the GEM handle keeps the mapped object.
  SharedPointer<NvTegraBuffer> object = rig.file.buffer(handle);
  CHECK(rig.file.gem_close(handle) == 0 && object.use_count() >= 3);
  Arg c(channel_close::kSize);
  c.u32(channel_close::kContext, context);
  CHECK(rig.file.ioctl(ioctl_nr::kChannelClose, c.view()) == 0 && rig.engine.references == 0 && object.use_count() == 1);
  CHECK(rig.file.ioctl(ioctl_nr::kChannelClose, c.view()) == E::kEinval);
  // The channel is the engine's, shared by every context; when host1x has none left, EBUSY.
  ChannelRig busy(NvTegraSoc::Tegra194, host1x_class::kVic, 0x19);
  std::vector<NvTegraChannel*> taken;
  while (NvTegraChannel* ch = busy.host1x.acquire_channel()) taken.push_back(ch);
  CHECK(busy.open(host1x_class::kVic, &error) == 0 && error == E::kEbusy);
  for (NvTegraChannel* ch : taken) busy.host1x.release_channel(ch);
  CHECK(busy.open(host1x_class::kVic) == 1 && busy.open(host1x_class::kVic) == 2);
}

void test_channel_submit() {
  ChannelRig rig(NvTegraSoc::Tegra194, host1x_class::kVic, 0x19);
  CHECK(rig.ok);
  const uint32_t context = rig.open(host1x_class::kVic);
  const uint32_t handle = gem_create(rig.file, 0x4000);
  const uint32_t mapping = rig.map(context, handle, kChannelMapReadWrite);
  const uint32_t id = rig.allocate();
  const uint64_t bus = rig.file.buffer(handle)->bus();
  auto good = [&](ChannelSubmit& s) {
    s.data = {op::nonincr(0x40, 1), 0, op::nonincr(0x41, 1), 0, op::nonincr(0, 1), rig.incr(id)};
    s.buf(mapping, 0x100, 1, 8).buf(mapping, 0x200, 3, 8, kSubmitRelocSectorLayout);
    s.cmd(kSubmitCmdGatherUptr, 6);
  };
  {
    ChannelSubmit s;
    good(s);
    s.args.u32(channel_submit::kSyncobjOut, 4);
    rig.syncobjs.objects[4] = {};
    CHECK(s.run(rig, context, id, 1) == 0);
    const uint32_t end = s.args.get32(channel_submit::kSyncptValue);
    CHECK(end == rig.host1x.syncpoints().max(id));
    CHECK(rig.syncobjs.objects[4].size() == 1 && rig.syncobjs.objects[4][0].syncpoint == id && rig.syncobjs.objects[4][0].threshold == end);
    Arg w(syncpoint_wait::kSize);
    w.u32(syncpoint_wait::kId, id).u32(syncpoint_wait::kThreshold, end).u64(syncpoint_wait::kTimeoutNs, (rig.board.time.now_us() + 1'000'000) * 1000);
    CHECK(rig.file.ioctl(ioctl_nr::kSyncpointWait, w.view()) == 0);
    const std::vector<uint32_t> a = rig.board.host1x.engine_values(host1x_class::kVic, 0x40);
    const std::vector<uint32_t> b = rig.board.host1x.engine_values(host1x_class::kVic, 0x41);
    CHECK(a.size() == 1 && a[0] == static_cast<uint32_t>((bus + 0x100) >> 8));
    CHECK(b.size() == 1 && b[0] == static_cast<uint32_t>(((bus + 0x200) | (1ull << 39)) >> 8));
    // The engine's fallback stream ID, written through SETSTRMID.
    bool streamed = false;
    for (const auto& [offset, payload] : rig.board.host1x.stream_ids(host1x_class::kVic)) streamed |= payload == 0x09 && offset == kThiStreamId0 / 4;
    CHECK(streamed);
    CHECK(rig.file.jobs_in_flight() == 0 && rig.engine.references == 1);
  }
  auto refused = [&](int expected_error, auto&& build) {
    ChannelSubmit s;
    good(s);
    build(s);
    const int e = s.run(rig, s.args.get32(channel_submit::kContext) ? s.args.get32(channel_submit::kContext) : context,
                        s.args.get32(channel_submit::kSyncptId) ? s.args.get32(channel_submit::kSyncptId) : id, 1);
    if (e != expected_error) printf("  channel submit: got %d, expected %d\n", e, expected_error);
    return e == expected_error;
  };
  CHECK(refused(E::kEinval, [](ChannelSubmit& s) { s.args.u32(channel_submit::kContext, 7); }));
  CHECK(refused(E::kEnoent, [](ChannelSubmit& s) { s.args.u32(channel_submit::kSyncobjIn, 99); }));
  CHECK(refused(E::kEnoent, [](ChannelSubmit& s) { s.args.u32(channel_submit::kSyncobjOut, 99); }));
  CHECK(refused(E::kEfault, [](ChannelSubmit& s) { s.args.u64(channel_submit::kGatherDataPtr, 0x10); }));
  CHECK(refused(E::kEfault, [](ChannelSubmit& s) { s.args.u64(channel_submit::kBufsPtr, 0x10); }));
  CHECK(refused(E::kEfault, [](ChannelSubmit& s) { s.args.u64(channel_submit::kCmdsPtr, 0x10); }));
  CHECK(refused(E::kE2big, [](ChannelSubmit& s) { s.args.u32(channel_submit::kNumBufs, 0x4000 / 24 + 1); }));
  CHECK(refused(E::kE2big, [](ChannelSubmit& s) { s.args.u32(channel_submit::kNumCmds, 0xFFFFFFFFu); }));
  CHECK(refused(E::kEinval, [&](ChannelSubmit& s) { s.bufs.clear(); s.buf(mapping, 0, 1, 8, 2); }));
  CHECK(refused(E::kEinval, [&](ChannelSubmit& s) { s.bufs.clear(); s.buf(mapping + 5, 0, 1, 8); }));
  CHECK(refused(E::kEinval, [&](ChannelSubmit& s) { s.bufs.clear(); s.buf(mapping, 0, 6, 8); }));
  CHECK(refused(E::kEinval, [&](ChannelSubmit& s) { s.bufs.clear(); s.buf(mapping, 0x4000, 1, 8); }));
  CHECK(refused(E::kEinval, [&](ChannelSubmit& s) { s.bufs.clear(); s.buf(mapping, 0, 1, 64); }));
  CHECK(refused(E::kEinval, [](ChannelSubmit& s) { s.args.u32(channel_submit::kSyncptFlags, 1); }));
  CHECK(refused(E::kEinval, [&](ChannelSubmit& s) { s.args.u32(channel_submit::kSyncptId, rig.soc().syncpoints - 1); }));
  CHECK(refused(E::kEinval, [&](ChannelSubmit& s) { s.cmds.clear(); s.cmd(kSubmitCmdGatherUptr, 6, 0, 1); }));
  CHECK(refused(E::kEinval, [&](ChannelSubmit& s) { s.cmds.clear(); s.cmd(kSubmitCmdGatherUptr, 6, 1); }));
  CHECK(refused(E::kEinval, [&](ChannelSubmit& s) { s.cmds.clear(); s.cmd(kSubmitCmdGatherUptr, 6, 0, 0, 1); }));
  CHECK(refused(E::kEinval, [&](ChannelSubmit& s) { s.cmds.clear(); s.cmd(kSubmitCmdGatherUptr, 7); }));
  CHECK(refused(E::kEinval, [&](ChannelSubmit& s) { s.cmds.clear(); s.cmd(kSubmitCmdGatherUptr, 16384); }));
  CHECK(refused(E::kEinval, [&](ChannelSubmit& s) { s.cmds.clear(); s.cmd(kSubmitCmdGatherUptr, 4).cmd(kSubmitCmdGatherUptr, 0xFFFFFFFFu); }));
  CHECK(refused(E::kEinval, [&](ChannelSubmit& s) { s.cmds.clear(); s.cmd(3, 0); }));
  CHECK(refused(E::kEinval, [&](ChannelSubmit& s) { s.cmds.clear(); s.cmd(kSubmitCmdWaitSyncpt, id, 1); }));   // no gather
  CHECK(refused(E::kEinval, [&](ChannelSubmit& s) { s.cmds.clear(); s.cmd(kSubmitCmdWaitSyncptRelative, id + 1, 0).cmd(kSubmitCmdGatherUptr, 6); }));
  CHECK(refused(E::kEinval, [&](ChannelSubmit& s) { s.cmds.insert(s.cmds.begin(), 24, 0); uapi_put32(ByteView(s.cmds.data(), 24), 0, 1);
                                                    uapi_put32(ByteView(s.cmds.data(), 24), 16, 1); }));   // WAIT_SYNCPT reserved
  CHECK(refused(E::kEinval, [](ChannelSubmit& s) { s.data.clear(); s.bufs.clear(); s.cmds.clear(); s.cmd(kSubmitCmdGatherUptr, 0); }));   // no data
  // The DRM firewall: an opcode it refuses.
  CHECK(refused(E::kEinval, [&](ChannelSubmit& s) { s.data[0] = op::acquire_mlock(1); }));
  CHECK(refused(E::kEinval, [&](ChannelSubmit& s) { s.data[0] = op::setclass(0, host1x_class::kGr3d, 0); }));
  // Engine power refused at submit time: the job is not pushed.
  rig.engine.refuse = true;
  CHECK(refused(E::kEnodev, [](ChannelSubmit&) {}));
  rig.engine.refuse = false;
  CHECK(rig.file.jobs_in_flight() == 0 && rig.engine.references == 1);
  CHECK(rig.board.violations().empty());
}

void test_in_fences_and_waits() {
  ChannelRig rig(NvTegraSoc::Tegra194, host1x_class::kVic, 0x19);
  CHECK(rig.ok);
  const uint32_t context = rig.open(host1x_class::kVic);
  const uint32_t id = rig.allocate(), gate = rig.allocate();
  const uint32_t gate_value = rig.host1x.syncpoints().read(gate) + 1;
  rig.host1x.syncpoints().add_to_max(gate, 1);
  rig.syncobjs.objects[1] = {NvTegraFence{gate, gate_value}};
  rig.syncobjs.objects[2] = {};
  {
    ChannelSubmit s;
    s.data = {op::nonincr(0, 1), rig.incr(id)};
    s.cmd(kSubmitCmdGatherUptr, 2);
    s.args.u32(channel_submit::kSyncobjIn, 2);
    CHECK(s.run(rig, context, id, 1) == E::kEinval);   // a syncobj without a fence
  }
  ChannelSubmit s;
  s.data = {op::nonincr(0, 1), rig.incr(id)};
  s.cmd(kSubmitCmdGatherUptr, 2);
  s.args.u32(channel_submit::kSyncobjIn, 1);
  CHECK(s.run(rig, context, id, 1) == 0);
  const uint32_t end = s.args.get32(channel_submit::kSyncptValue);
  // The job waits for the gate.
  rig.host1x.poll();
  CHECK(!rig.host1x.syncpoints().reached(id, end) && rig.file.jobs_in_flight() == 1);
  rig.host1x.syncpoints().cpu_increment_counted(gate);
  rig.host1x.poll();
  rig.board.host1x.step();
  rig.host1x.poll();
  CHECK(rig.host1x.syncpoints().reached(id, end) && rig.file.jobs_in_flight() == 0);
  // A signalled fence adds no wait: the job runs at once.
  ChannelSubmit t;
  t.data = {op::nonincr(0, 1), rig.incr(id)};
  t.cmd(kSubmitCmdWaitSyncptRelative, id, 0).cmd(kSubmitCmdGatherUptr, 2);   // (the job's start)
  t.args.u32(channel_submit::kSyncobjIn, 1);
  CHECK(t.run(rig, context, id, 1) == 0);
  rig.host1x.poll();
  CHECK(rig.host1x.syncpoints().reached(id, t.args.get32(channel_submit::kSyncptValue)));
  // Without a syncobj service, a handle is ENOENT.
  NvTegraDrmFile bare(rig.device, rig.user);
  Arg a(channel_submit::kSize);
  a.u32(channel_submit::kSyncobjIn, 1);
  CHECK(bare.ioctl(ioctl_nr::kChannelSubmit, a.view()) == E::kEinval);   // (no context comes first)
  CHECK(rig.board.violations().empty());
}

void test_drm_firewall_addresses() {
  // gr2d through the new interface: address registers must point into a mapping of the context.
  ChannelRig rig(NvTegraSoc::Tegra114, host1x_class::kGr2d, 0x35);
  CHECK(rig.ok);
  const uint32_t context = rig.open(host1x_class::kGr2d);
  const uint32_t handle = gem_create(rig.file, 0x1000);
  const uint32_t mapping = rig.map(context, handle, kChannelMapRead);
  const uint32_t id = rig.allocate();
  const uint64_t bus = rig.file.buffer(handle)->bus();
  ChannelSubmit s;
  s.data = {op::setclass(0, host1x_class::kGr2d, 0), op::incr(0x2b, 1), 0x1000, op::nonincr(0, 1), rig.incr(id)};
  s.cmd(kSubmitCmdGatherUptr, 5);
  CHECK(s.run(rig, context, id, 1) == E::kEinval);   // 0x1000 is in no mapping
  ChannelSubmit t;
  t.data = s.data;
  t.buf(mapping, 0x10, 2, 0);
  t.cmd(kSubmitCmdGatherUptr, 5);
  CHECK(t.run(rig, context, id, 1) == 0);
  rig.host1x.poll();
  const std::vector<uint32_t> seen = rig.board.host1x.engine_values(host1x_class::kGr2d, 0x2b);
  CHECK(seen.size() == 1 && seen[0] == static_cast<uint32_t>(bus + 0x10));
  // The class selected in one gather holds in the next. A gr3d client that may select gr2d: 0x2b is no gr3d address register, but after a SETCLASS
  // gr2d in the first gather it is one in the second.
  NvTegraEngineClient g3;
  g3.host1x_class = host1x_class::kGr3d;
  g3.classes[0] = host1x_class::kGr2d;
  CHECK(rig.device.add_client(g3));
  const uint32_t g3_context = rig.open(host1x_class::kGr3d);
  ChannelSubmit plain;
  plain.data = {op::nonincr(0, 0), op::nonincr(0, 0), op::incr(0x2b, 1), 0x1000};
  plain.cmd(kSubmitCmdGatherUptr, 2).cmd(kSubmitCmdGatherUptr, 2);
  CHECK(plain.run(rig, g3_context, id, 0) == 0);
  ChannelSubmit u;
  u.data = {op::setclass(0, host1x_class::kGr2d, 0), op::nonincr(0, 0), op::incr(0x2b, 1), 0x1000};
  u.cmd(kSubmitCmdGatherUptr, 2).cmd(kSubmitCmdGatherUptr, 2);
  CHECK(u.run(rig, g3_context, id, 0) == E::kEinval);
  rig.host1x.poll();
  // IMM on an address register.
  ChannelSubmit v;
  v.data = {op::imm(0x2b, 1), op::nonincr(0, 1), rig.incr(id)};
  v.cmd(kSubmitCmdGatherUptr, 3);
  CHECK(v.run(rig, context, id, 1) == E::kEinval);
  CHECK(rig.board.violations().empty());
}

void test_locked_syncpoint() {
  // A job that times out without syncpoint recovery locks its syncpoint (10.3): the next submit on it is EPERM until it is freed.
  ChannelRig rig(NvTegraSoc::Tegra194, host1x_class::kVic, 0x19);
  CHECK(rig.ok);
  rig.board.host1x.auto_run = false;
  const uint32_t context = rig.open(host1x_class::kVic);
  const uint32_t id = rig.allocate();
  ChannelSubmit s;
  s.data = {op::nonincr(0, 1), rig.incr(id)};
  s.cmd(kSubmitCmdGatherUptr, 2);
  CHECK(s.run(rig, context, id, 1) == 0 && rig.file.jobs_in_flight() == 1);
  rig.board.time.advance(kDefaultJobTimeoutUs + 100'000);
  rig.host1x.poll();
  CHECK(rig.file.jobs_in_flight() == 0 && rig.engine.references == 1);
  CHECK(rig.host1x.syncpoints().locked(id));
  rig.board.host1x.auto_run = true;
  ChannelSubmit t;
  t.data = s.data;
  t.cmd(kSubmitCmdGatherUptr, 2);
  CHECK(t.run(rig, context, id, 1) == E::kEperm);
  Arg fr(syncpoint_free::kSize);
  fr.u32(syncpoint_free::kId, id);
  CHECK(rig.file.ioctl(ioctl_nr::kSyncpointFree, fr.view()) == 0);
  rig.board.host1x.clear_violations();
}

void test_close_waits() {
  ChannelRig rig(NvTegraSoc::Tegra194, host1x_class::kVic, 0x19);
  CHECK(rig.ok);
  rig.board.host1x.auto_run = false;
  const uint32_t context = rig.open(host1x_class::kVic);
  const uint32_t handle = gem_create(rig.file, 0x1000);
  const uint32_t mapping = rig.map(context, handle, kChannelMapRead);
  const uint32_t id = rig.allocate();
  SharedPointer<NvTegraBuffer> object = rig.file.buffer(handle);
  ChannelSubmit s;
  s.data = {op::nonincr(0x40, 1), 0, op::nonincr(0, 1), rig.incr(id)};
  s.buf(mapping, 0, 1, 8);
  s.cmd(kSubmitCmdGatherUptr, 4);
  CHECK(s.run(rig, context, id, 1) == 0);
  // The job holds the buffer and the engine after the mapping and the context are gone.
  Arg c(channel_close::kSize);
  c.u32(channel_close::kContext, context);
  CHECK(rig.file.ioctl(ioctl_nr::kChannelClose, c.view()) == 0 && rig.file.gem_close(handle) == 0);
  CHECK(rig.engine.references == 1 && object.use_count() == 2 && rig.file.jobs_in_flight() == 1);
  CHECK(!rig.device.remove_client(host1x_class::kVic));
  rig.board.time.at(5000, [&] { rig.board.host1x.auto_run = true; rig.board.host1x.step(); });
  rig.file.close();
  CHECK(rig.engine.references == 0 && object.use_count() == 1 && rig.host1x.syncpoints().reached(id, rig.host1x.syncpoints().max(id)));
  CHECK(rig.device.remove_client(host1x_class::kVic));
  CHECK(rig.board.violations().empty());
}

}  // namespace

int main() {
  test_ioctl_numbers();
  test_fields();
  test_modifiers();
  test_gem();
  test_legacy_contexts();
  test_legacy_submit();
  test_syncpoint_ioctls();
  test_channel_open_map();
  test_channel_submit();
  test_in_fences_and_waits();
  test_drm_firewall_addresses();
  test_locked_syncpoint();
  test_close_waits();
  if (g_failed) {
    printf("NvTegraDrmTest: %d failed\n", g_failed);
    return 1;
  }
  printf("NvTegraDrmTest: all passed\n");
  return 0;
}
