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

// The commit of the NvEvo unit (DisplayEvo.md 9.4, 10.3): the sync-buffer layout, the core and flip notifier formats (EVO DONE, the
// NVDisplay status field, present counts), and whole updates through FakeNvEvoDisplay with a model of the engine (written from 9.4): the
// core UPDATE with NOTIFY sets the core notifier done some time later, and a plane UPDATE sets its flip notifier to BEGUN. Checked: the
// plane channels are kicked before the core, the notifiers are reset before the update, the waits end when the engine answers and time
// out after 2 s when it does not, and bad requests are refused before anything is sent.
#include <stdio.h>
#include <vector>
#include "FakeNvEvoDisplay.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoCommit.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoPlane.hpp"

using namespace hardware::nv_evo;
using drivertest::FakeNvEvoDisplay;

static int g_failed;
#define CHECK(cond)                                                    \
  do {                                                                 \
    if (!(cond)) {                                                     \
      printf("FAILED line %d: %s\n", __LINE__, #cond);                 \
      ++g_failed;                                                      \
    }                                                                  \
  } while (0)

namespace {

NvEvoChip chip(uint32_t chipset) { return *nv_evo_identify_chipset(chipset); }

struct Channel {
  Channel(const NvEvoChip& c, FakeNvEvoDisplay& fake, NvEvoChannelKind kind, uint32_t index) : ring(1024, 0xcccccccc) {
    NvEvoChannelId id;
    ok = nv_evo_channel(c, kind, index, id) == NvEvoStatus::Ok;
    user = nv_evo_user_area(c, id);
    push.emplace_back(c, fake.bar, fake.time, user, ArrayView<uint32_t>(ring.data(), ring.size()), NvEvoMemory::SysCoherent);
    fake.attach_ring(user.offset, ArrayView<const uint32_t>(ring.data(), ring.size()));
  }
  bool ok = false;
  std::vector<uint32_t> ring;
  NvEvoUserArea user;
  std::vector<NvEvoPushBuffer> push;   // one element (the push buffer has no default constructor)
};

// The engine model: the core UPDATE (with NOTIFY on) marks the core notifier done `core_delay` later; a plane UPDATE marks the plane's
// flip notifier begun `flip_delay` later. `order` keeps the user areas in the order their UPDATE arrived.
struct Bench {
  explicit Bench(uint32_t chipset, NvEvoChannelKind plane_kind)
      : c(chip(chipset)), fake(c), core(c, fake, NvEvoChannelKind::Core, 0), plane(c, fake, plane_kind, 1), sync(0x400, 0xffffffffu) {
    nvd = c.family == NvEvoFamily::NvDisplay;
    fake.on_method = [this](uint32_t user, uint32_t method, uint32_t data) {
      if (user == core.user.offset) {
        if (method == (nvd ? 0x20cu : 0x84u)) notify = nvd ? (data >> 12 & 1u) != 0 : (data >> 31) != 0;
        if (method == (nvd ? 0x200u : 0x80u)) {
          order.push_back(user);
          core_reset_seen = sync[0] == (nvd ? 0u : 0u) && (!nvd || (sync[1] == 0 && sync[2] == 0 && sync[3] == 0));
          if (notify && core_answers) fake.time.at(core_delay, [this] { sync[0] = nvd ? 2u << 30 : 1u; });
        }
      } else if (user == plane.user.offset && method == (nvd ? 0x200u : 0x80u)) {
        order.push_back(user);
        flip_reset_seen = sync[flip_offset / 4] == 0;
        if (plane_answers) fake.time.at(flip_delay, [this] { sync[flip_offset / 4] = (finish ? 2u : 1u) << 30 | 7u; });
      }
    };
  }
  ArrayView<uint32_t> view() { return ArrayView<uint32_t>(sync.data(), sync.size()); }
  NvEvoChip c;
  FakeNvEvoDisplay fake;
  Channel core, plane;
  std::vector<uint32_t> sync;
  bool nvd = false, notify = false, core_answers = true, plane_answers = true, finish = false;
  bool core_reset_seen = false, flip_reset_seen = false;
  uint64_t core_delay = 500, flip_delay = 800;
  uint32_t flip_offset = 0;
  std::vector<uint32_t> order;
};

void layout() {
  CHECK(nv_evo_sync_slot(chip(0xd9), NvEvoChannelKind::Base, 2) == 2 && nv_evo_sync_slot(chip(0xd9), NvEvoChannelKind::Overlay, 3) == 7);
  CHECK(nv_evo_sync_slot(chip(0xd9), NvEvoChannelKind::Base, 4) == ~0u && nv_evo_sync_slot(chip(0xd9), NvEvoChannelKind::Window, 0) == ~0u);
  CHECK(nv_evo_sync_slot(chip(0x140), NvEvoChannelKind::Window, 31) == 31 && nv_evo_sync_slot(chip(0x140), NvEvoChannelKind::Base, 0) == ~0u);
  CHECK(nv_evo_sync_slot(chip(0x40), NvEvoChannelKind::Base, 0) == ~0u);
  CHECK(nv_evo_sync_semaphore_offset(0, 0) == 0x40 && nv_evo_sync_semaphore_offset(0, 1) == 0x50 && nv_evo_sync_notifier_offset(0, 0) == 0x60 &&
        nv_evo_sync_notifier_offset(0, 1) == 0x70 && nv_evo_sync_notifier_offset(31, 1) == 0x830);
}

void notifiers() {
  std::vector<uint32_t> buf(0x400, 0xffffffffu);
  const ArrayView<uint32_t> s(buf.data(), buf.size());
  // EVO core: word 0 cleared, DONE bit 0.
  CHECK(nv_evo_core_notifier_reset(chip(0xd9), s, 0) == NvEvoStatus::Ok && buf[0] == 0 && buf[1] == 0xffffffffu);
  CHECK(!nv_evo_core_notifier_done(chip(0xd9), s, 0));
  buf[0] = 1;
  CHECK(nv_evo_core_notifier_done(chip(0xd9), s, 0));
  // NVDisplay core: 4 words cleared; done only at FINISHED.
  CHECK(nv_evo_core_notifier_reset(chip(0x140), s, 0x10) == NvEvoStatus::Ok && buf[4] == 0 && buf[7] == 0 && buf[8] == 0xffffffffu);
  buf[4] = 1u << 30;
  CHECK(!nv_evo_core_notifier_done(chip(0x140), s, 0x10));
  buf[4] = 2u << 30;
  CHECK(nv_evo_core_notifier_done(chip(0x140), s, 0x10));
  // Alignment and bounds: NVDisplay 16 bytes, EVO 4; the EVO core notifier must fit (0x124 words on 887d).
  CHECK(nv_evo_core_notifier_reset(chip(0x140), s, 0x14) == NvEvoStatus::BadArgument);
  CHECK(nv_evo_core_notifier_reset(chip(0xd9), s, 0x2) == NvEvoStatus::BadArgument);
  CHECK(nv_evo_core_notifier_reset(chip(0x94), s, 0x1000 - 0x124 * 4 + 4) == NvEvoStatus::BadArgument);
  CHECK(nv_evo_core_notifier_reset(chip(0x94), s, 0x1000 - 0x124 * 4) == NvEvoStatus::Ok);
  CHECK(nv_evo_core_notifier_reset(chip(0xd9), s.first(0x10), 0) == NvEvoStatus::BadArgument);   // the view is shorter than NOTIFIER_3
  CHECK(nv_evo_core_notifier_reset(chip(0x40), s, 0) == NvEvoStatus::BadArgument && !nv_evo_core_notifier_done(chip(0x40), s, 0));
  // Flip notifiers: EVO one word (count 15:0), NVDisplay four (count 7:0); the state in 31:30.
  buf[0x18] = 0xffffffffu;
  CHECK(nv_evo_flip_notifier_reset(chip(0xe4), s, 0x60) == NvEvoStatus::Ok && buf[0x18] == 0 && buf[0x19] == 0xffffffffu);
  CHECK(nv_evo_flip_notifier_state(chip(0xe4), s, 0x60) == NvEvoNotifierState::NotBegun);
  buf[0x18] = 1u << 30 | 0x1234;
  CHECK(nv_evo_flip_notifier_state(chip(0xe4), s, 0x60) == NvEvoNotifierState::Begun && nv_evo_flip_notifier_count(chip(0xe4), s, 0x60) == 0x1234);
  CHECK(nv_evo_flip_notifier_count(chip(0x140), s, 0x60) == 0x34);
  CHECK(nv_evo_flip_notifier_reset(chip(0x140), s, 0x60) == NvEvoStatus::Ok && buf[0x1b] == 0);
  CHECK(nv_evo_flip_notifier_reset(chip(0x140), s, 0x1000) == NvEvoStatus::BadArgument);
  CHECK(nv_evo_flip_notifier_state(chip(0x140), s, 0x64) == NvEvoNotifierState::Invalid && nv_evo_flip_notifier_count(chip(0x140), s, 0x64) == 0);
  CHECK(nv_evo_flip_notifier_reset(chip(0xe4), s, 0xffc) == NvEvoStatus::Ok);
}

void commit_evo() {
  Bench b(0xd9, NvEvoChannelKind::Base);
  CHECK(b.core.ok && b.plane.ok);
  b.flip_offset = nv_evo_sync_notifier_offset(nv_evo_sync_slot(b.c, NvEvoChannelKind::Base, 1), 0);
  NvEvoBaseFlip flip;
  flip.surface.image = {0xf0000001u, 0x100000, surface_target::kVram};
  flip.surface.width = 1024;
  flip.surface.height = 768;
  flip.surface.pitch = 4096;
  flip.sync.notifier = true;
  flip.sync.notifier_offset = b.flip_offset;
  NvEvoMethodList plane;
  CHECK(nv_evo_base_flip(b.c, flip, plane) == NvEvoStatus::Ok && nv_evo_base_update(b.c, true, plane) == NvEvoStatus::Ok);
  NvEvoMethodList core;
  NvEvoCoreInterlock lock;
  lock.base_heads = 1u << 1;
  CHECK(nv_evo_core_update(b.c, lock, true, 0, core) == NvEvoStatus::Ok);
  const NvEvoCommitPlane planes[1] = {{&b.plane.push[0], &plane, true, b.flip_offset}};
  NvEvoCommit commit;
  commit.core = &core;
  commit.planes = ArrayView<const NvEvoCommitPlane>(planes);
  const uint64_t start = b.fake.time.now_us();
  CHECK(nv_evo_commit(b.c, b.core.push[0], commit, b.view(), b.fake.time) == NvEvoStatus::Ok && b.fake.decode_errors.empty());
  CHECK(b.order.size() == 2 && b.order[0] == b.plane.user.offset && b.order[1] == b.core.user.offset);
  CHECK(b.core_reset_seen && b.flip_reset_seen && b.fake.time.now_us() - start >= 800);
  // The core UPDATE carries the base-1 interlock (h*4 + 1 on 907d).
  CHECK(b.fake.method_value(b.core.user.offset, 0x80) == 1u << 5 && b.fake.method_value(b.plane.user.offset, 0x80) == 1);

  // The core never answers: Timeout after 2 s, the flip wait never starts.
  Bench t(0xd9, NvEvoChannelKind::Base);
  t.core_answers = false;
  NvEvoCommit only_core;
  only_core.core = &core;
  const uint64_t t0 = t.fake.time.now_us();
  CHECK(nv_evo_commit(t.c, t.core.push[0], only_core, t.view(), t.fake.time) == NvEvoStatus::Timeout && t.fake.time.now_us() - t0 >= kNvEvoNotifierTimeoutUs);
  // A cursor-only change: no wait, so a silent engine is fine.
  only_core.wait_core = false;
  CHECK(nv_evo_commit(t.c, t.core.push[0], only_core, t.view(), t.fake.time) == NvEvoStatus::Ok);
}

void commit_nvd() {
  Bench b(0x162, NvEvoChannelKind::Window);
  CHECK(b.core.ok && b.plane.ok);
  b.flip_offset = nv_evo_sync_notifier_offset(1, 1);
  b.finish = true;   // a finished flip has begun
  NvEvoWindowFlip flip;
  flip.surface.image = {0xf0000001u, 0x100000, surface_target::kVram};
  flip.surface.width = 1920;
  flip.surface.height = 1080;
  flip.surface.pitch = 7680;
  flip.sync.notifier = true;
  flip.sync.notifier_offset = b.flip_offset;
  NvEvoMethodList plane;
  CHECK(nv_evo_window_flip(b.c, flip, plane) == NvEvoStatus::Ok && nv_evo_window_update(b.c, true, 0, 0, false, plane) == NvEvoStatus::Ok);
  NvEvoMethodList core;
  NvEvoCoreInterlock lock;
  lock.windows = 1u << 1;
  CHECK(nv_evo_core_update(b.c, lock, true, 0, core) == NvEvoStatus::Ok);
  const NvEvoCommitPlane planes[1] = {{&b.plane.push[0], &plane, true, b.flip_offset}};
  NvEvoCommit commit;
  commit.core = &core;
  commit.planes = ArrayView<const NvEvoCommitPlane>(planes);
  CHECK(nv_evo_commit(b.c, b.core.push[0], commit, b.view(), b.fake.time) == NvEvoStatus::Ok && b.fake.decode_errors.empty());
  CHECK(b.order.size() == 2 && b.order[0] == b.plane.user.offset && b.core_reset_seen && b.flip_reset_seen);
  CHECK(b.fake.method_value(b.core.user.offset, 0x21c) == 2 && b.fake.method_value(b.plane.user.offset, 0x370) == 1);

  // The window never latches: Timeout from the flip wait after the core finished.
  Bench t(0x162, NvEvoChannelKind::Window);
  t.flip_offset = b.flip_offset;
  t.plane_answers = false;
  const NvEvoCommitPlane tp[1] = {{&t.plane.push[0], &plane, true, t.flip_offset}};
  NvEvoCommit tc;
  tc.core = &core;
  tc.planes = ArrayView<const NvEvoCommitPlane>(tp);
  CHECK(nv_evo_commit(t.c, t.core.push[0], tc, t.view(), t.fake.time) == NvEvoStatus::Timeout && t.order.size() == 2);

  // Refused before anything is sent: a null list, an unaligned flip notifier, an unaligned core notifier; NV04.
  Bench r(0x162, NvEvoChannelKind::Window);
  NvEvoCommitPlane bad[1] = {{&r.plane.push[0], nullptr, false, 0}};
  NvEvoCommit rc;
  rc.core = &core;
  rc.planes = ArrayView<const NvEvoCommitPlane>(bad);
  CHECK(nv_evo_commit(r.c, r.core.push[0], rc, r.view(), r.fake.time) == NvEvoStatus::BadArgument);
  bad[0] = {&r.plane.push[0], &plane, true, 0x68};
  CHECK(nv_evo_commit(r.c, r.core.push[0], rc, r.view(), r.fake.time) == NvEvoStatus::BadArgument);
  NvEvoCommit rc2;
  rc2.core = &core;
  rc2.core_notifier_offset = 8;
  CHECK(nv_evo_commit(r.c, r.core.push[0], rc2, r.view(), r.fake.time) == NvEvoStatus::BadArgument);
  CHECK(r.order.empty() && r.fake.methods(r.core.user.offset).empty() && r.fake.methods(r.plane.user.offset).empty());
  CHECK(nv_evo_commit(chip(0x40), r.core.push[0], rc2, r.view(), r.fake.time) == NvEvoStatus::Unsupported);
}

}  // namespace

int main() {
  layout();
  notifiers();
  commit_evo();
  commit_nvd();
  if (g_failed) {
    printf("NvEvoCommitTest: %d checks failed\n", g_failed);
    return 1;
  }
  printf("NvEvoCommitTest: all checks passed\n");
  return 0;
}
