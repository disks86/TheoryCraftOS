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

// VF migration on the PF (GuCHuC/IntelUcPfMigration, docs/Hardware/Intel/GuCHuC.SrIov.md 9) against the CT GuC model: the exact
// PF2GUC_SAVE_RESTORE_VF messages (size query, save into a zeroed buffer, restore of the same blob), the order of 9.1 (GuC state, GGTT,
// VF_SW_FLAG registers through the VF's window, local memory in 512 MiB chunks) and of 9.2 (pause and "pause done", GGTT, registers,
// memory, GuC state, resume), the 5 s chunk and 20 s restore time-outs, the 70.25 firmware floor, the media GT's registers, and every way
// the GuC's answer can be wrong.
#include <stdint.h>
#include <stdio.h>
#include <functional>
#include <mutex>
#include <string>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeIntelUcCtGuc.hpp"
#include "FakeIntelUcGgtt.hpp"
#include "FakeIntelUcGuc.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcPfMigration.hpp"

using namespace hardware::intel_uc;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

using Message = FakeIntelUcCtGuc::Message;
constexpr uint64_t MiB = 1ull << 20;

UcPlatform platform(UcPlatformId id, uint16_t graphics, bool media_gt = false) {
  UcPlatform p;
  p.platform = id;
  p.graphics_ip = graphics;
  p.media_ip = media_gt ? 1300 : graphics;
  p.media_gt = media_gt;
  p.discrete = true;
  return p;
}
UcPlatform bmg(bool media = false) { return platform(UcPlatformId::Battlemage, 2001, media); }

struct ControlOwner final : IUcPfControlOwner {
  int fixups = 0;
  void flr_requested(uint32_t) override {}
  void vfs_enabled() override {}
  void fixup_done(uint32_t) override { ++fixups; }
  bool flr_cleanup(uint32_t) override { return true; }
};

struct Listener final : IUcCtListener {
  UcPfVfControl* control = nullptr;
  void on_event(uint16_t action, uint32_t data0, ArrayView<const uint32_t> payload) override {
    if (control) (void)control->on_event(action, data0, payload);
  }
  void on_fast_request_failed(uint16_t, uint16_t, uint16_t, uint16_t) override {}
  void on_broken(UcCtBreak) override {}
};

struct MigrationOwner final : IUcPfMigrationOwner {
  std::vector<std::string>* order = nullptr;
  bool ggtt_ok = true, copy_ok = true;
  std::function<void(uint64_t offset)> on_copy;   // time passing during a chunk
  std::vector<std::pair<uint64_t, uint64_t>> chunks;
  bool save_ggtt(uint32_t vfid) override {
    order->push_back("save ggtt " + std::to_string(vfid));
    return ggtt_ok;
  }
  bool restore_ggtt(uint32_t vfid) override {
    order->push_back("restore ggtt " + std::to_string(vfid));
    return ggtt_ok;
  }
  bool copy_lmem(uint32_t vfid, bool restore, uint64_t offset, uint64_t bytes) override {
    order->push_back(std::string(restore ? "restore" : "save") + " lmem " + std::to_string(vfid));
    chunks.push_back({offset, bytes});
    if (on_copy) on_copy(offset);
    return copy_ok;
  }
};

struct Rig {
  FakeDriverTime time;
  FakeIntelUcGuc guc;
  FakeIntelUcGgtt ggtt;
  FakeIntelUcCtGuc model;
  UcPlatform p;
  UcMmioTransport mmio;
  UcCtChannel ct;
  ControlOwner control_owner;
  Listener listener;
  UcPfVfControl control;
  MigrationOwner owner;
  UcPfMigration migration;
  std::vector<std::string> order;
  // The GuC's VF state: what a save writes, what a restore must find.
  std::vector<uint32_t> state = {0x11111111, 0x22222222, 0x33333333, 0x44444444, 0x55555555};
  std::vector<uint32_t> restored;
  std::vector<std::vector<uint32_t>> save_restore;   // the 0x550B messages
  // Overrides of the GuC's answer to 0x550B: null = the model's own.
  std::function<std::vector<Message>(const Message&)> answer;
  bool zeroed = true;   // every save buffer was zero when the GuC got it

  explicit Rig(UcPlatform platform_, UcVersion version = UcVersion{70, 44, 1, 0})
      : guc(time, false, platform_.media_gt), model(guc, ggtt), p(platform_), mmio(guc.gt, time, p), ct(mmio, ggtt, time, p, 0x200000, 0xFEE00000),
        control(ct, time, guc.gt, control_owner, p, 8),
        migration(UcPfMigrationResources{&ct, &ggtt, 0x200000, 0xFEE00000, &time, &guc.gt, &control}, owner, p, version) {
    listener.control = &control;
    ct.set_listener(&listener);
    owner.order = &order;
    model.on_message = [this](const Message& m) -> std::vector<Message> {
      const uint32_t action = m.hxg[0] & 0xFFFF;
      if (action == 0x5506 && m.hxg.size() == 3) {
        order.push_back("control " + std::to_string(m.hxg[2]));
        std::vector<Message> out = {FakeIntelUcCtGuc::reply_success(m.fence, 0)};
        if (m.hxg[2] == 1) out.push_back(FakeIntelUcCtGuc::event(0x5106, {m.hxg[1], 3}));   // pause done
        return out;
      }
      if (action == 0x550B) {
        save_restore.push_back(m.hxg);
        order.push_back(std::string((m.hxg[0] >> 16 & 0xFFF) == 0 ? "guc save" : "guc restore"));
        if (answer) return answer(m);
        return {FakeIntelUcCtGuc::reply_success(m.fence, model_answer(m))};
      }
      return {FakeIntelUcCtGuc::reply_success(m.fence, 0)};
    };
    CHECK(ct.enable() == UcCtStatus::Ok);
  }
  uint32_t model_answer(const Message& m) {
    const uint32_t opcode = m.hxg[0] >> 16 & 0xFFF;
    const uint64_t address = m.hxg[2] | uint64_t{m.hxg[3]} << 32;
    const uint32_t size = m.hxg[4] & 0x0FFFFFFF;
    if (opcode == 0) {
      if (address == 0 && size == 0) return static_cast<uint32_t>(state.size());
      uint8_t* p = ggtt.at(address, uint64_t{size} * 4);
      if (!p || size < state.size()) return 0;
      for (uint64_t i = 0; i < uint64_t{size} * 4; ++i) zeroed = zeroed && p[i] == 0;
      for (size_t i = 0; i < state.size(); ++i) {
        for (int b = 0; b < 4; ++b) p[4 * i + b] = static_cast<uint8_t>(state[i] >> (8 * b));
      }
      return static_cast<uint32_t>(state.size());
    }
    const uint8_t* p = ggtt.at(address, uint64_t{size} * 4);
    if (!p) return 0;
    restored.clear();
    for (uint32_t i = 0; i < size; ++i) restored.push_back(uint32_t{p[4 * i]} | uint32_t{p[4 * i + 1]} << 8 | uint32_t{p[4 * i + 2]} << 16 | uint32_t{p[4 * i + 3]} << 24);
    return size;
  }
  void pause(uint32_t vfid) { CHECK(control.pause(vfid) == UcVfControlStatus::Ok); }
};

using Order = std::vector<std::string>;

void test_guc_state() {
  Rig rig(bmg());
  uint32_t size = 0;
  CHECK(rig.migration.supported());
  CHECK(rig.migration.guc_state_size(3, &size) == UcMigrationStatus::Ok && size == 5);
  CHECK(rig.save_restore.size() == 1 && rig.save_restore[0] == std::vector<uint32_t>({0x0000550B, 3, 0, 0, 0}));
  uint32_t buffer[8] = {};
  uint32_t used = 0;
  CHECK(rig.migration.save_guc_state(3, ArrayView<uint32_t>(buffer, 8), &used) == UcMigrationStatus::Ok && used == 5);
  CHECK(buffer[0] == 0x11111111 && buffer[4] == 0x55555555 && buffer[5] == 0 && rig.zeroed);
  const std::vector<uint32_t>& save = rig.save_restore[1];
  CHECK(save.size() == 5 && save[0] == 0x0000550B && save[1] == 3 && save[4] == 8);
  CHECK((save[2] | uint64_t{save[3]} << 32) >= 0x200000 && rig.ggtt.live() == 2);   // (the CT rings; the transfer buffer was given back)
  // Restore: the same dwords reach the GuC, opcode 1.
  CHECK(rig.migration.restore_guc_state(4, ArrayView<const uint32_t>(buffer, 5), &used) == UcMigrationStatus::Ok && used == 5);
  CHECK(rig.save_restore[2][0] == 0x0001550B && rig.save_restore[2][1] == 4 && rig.save_restore[2][4] == 5);
  CHECK(rig.restored == std::vector<uint32_t>(buffer, buffer + 5));
  // Wrong answers: 0 dwords, more than the buffer, a failure.
  rig.answer = [](const Message& m) { return std::vector<Message>{FakeIntelUcCtGuc::reply_success(m.fence, 0)}; };
  CHECK(rig.migration.guc_state_size(3, &size) == UcMigrationStatus::NoData);
  CHECK(rig.migration.save_guc_state(3, ArrayView<uint32_t>(buffer, 8), &used) == UcMigrationStatus::NoData);
  CHECK(rig.migration.restore_guc_state(3, ArrayView<const uint32_t>(buffer, 5), &used) == UcMigrationStatus::NoData);
  rig.answer = [](const Message& m) { return std::vector<Message>{FakeIntelUcCtGuc::reply_success(m.fence, 9)}; };
  CHECK(rig.migration.save_guc_state(3, ArrayView<uint32_t>(buffer, 8), &used) == UcMigrationStatus::ProtocolError);
  CHECK(rig.migration.restore_guc_state(3, ArrayView<const uint32_t>(buffer, 5), &used) == UcMigrationStatus::ProtocolError);
  rig.answer = [](const Message& m) { return std::vector<Message>{FakeIntelUcCtGuc::reply_failure(m.fence, 0x30, 7)}; };
  CHECK(rig.migration.guc_state_size(3, &size) == UcMigrationStatus::Rejected);
  CHECK(rig.migration.failure().error == 0x30 && rig.migration.failure().hint == 7 && rig.migration.failure().ct == UcCtStatus::Failure);
  rig.answer = nullptr;
  // Arguments, memory.
  CHECK(rig.migration.guc_state_size(0, &size) == UcMigrationStatus::BadVf && rig.migration.guc_state_size(64, &size) == UcMigrationStatus::BadVf);
  CHECK(rig.migration.save_guc_state(3, ArrayView<uint32_t>(), &used) == UcMigrationStatus::TooSmall);
  CHECK(rig.migration.restore_guc_state(3, ArrayView<const uint32_t>(), &used) == UcMigrationStatus::NoData);
  rig.ggtt.fail_after(0);
  CHECK(rig.migration.save_guc_state(3, ArrayView<uint32_t>(buffer, 8), &used) == UcMigrationStatus::OutOfMemory);
  CHECK(rig.migration.restore_guc_state(3, ArrayView<const uint32_t>(buffer, 5), &used) == UcMigrationStatus::OutOfMemory);
  rig.ggtt.fail_after(-1);
  CHECK(rig.model.violations().empty() && rig.ggtt.violations().empty());
  // Firmware before 70.25: nothing is sent.
  Rig old(bmg(), UcVersion{70, 24, 9, 0});
  CHECK(!old.migration.supported() && old.migration.guc_state_size(1, &size) == UcMigrationStatus::NotSupported);
  CHECK(old.migration.save_guc_state(1, ArrayView<uint32_t>(buffer, 8), &used) == UcMigrationStatus::NotSupported);
  CHECK(old.save_restore.empty());
  Rig floor(bmg(), UcVersion{70, 25, 0, 0});
  CHECK(floor.migration.supported());
}

void test_save() {
  Rig rig(bmg());
  // VF 2's VF_SW_FLAG registers in its window (stride 0x400 from graphics IP 12.50).
  for (uint32_t i = 0; i < 4; ++i) rig.guc.gt.poke(0x190240 + 4 * i + 2 * 0x400, 0xA0 + i);
  uint32_t state[16] = {};
  uint32_t used = 0;
  UcVfMigrationRegisters regs;
  CHECK(rig.migration.save(2, 1280 * MiB, ArrayView<uint32_t>(state, 16), &used, &regs) == UcMigrationStatus::WrongState);   // not paused
  CHECK(rig.save_restore.empty());
  rig.pause(2);
  rig.order.clear();
  CHECK(rig.migration.save(2, 1280 * MiB, ArrayView<uint32_t>(state, 16), &used, &regs) == UcMigrationStatus::Ok);
  CHECK(used == 5 && state[2] == 0x33333333);
  CHECK(rig.order == Order({"guc save", "guc save", "save ggtt 2", "save lmem 2", "save lmem 2", "save lmem 2"}));
  CHECK(rig.owner.chunks == (std::vector<std::pair<uint64_t, uint64_t>>{{0, 512 * MiB}, {512 * MiB, 512 * MiB}, {1024 * MiB, 256 * MiB}}));
  CHECK(regs.sw_flag[0] == 0xA0 && regs.sw_flag[3] == 0xA3);
  CHECK(rig.save_restore.size() == 2 && rig.save_restore[1][4] == 5);   // the save asks for exactly the size the GuC gave
  // A buffer shorter than the state, the owner failing, a chunk taking more than 5 s.
  CHECK(rig.migration.save(2, 0, ArrayView<uint32_t>(state, 4), &used, &regs) == UcMigrationStatus::TooSmall);
  rig.owner.ggtt_ok = false;
  CHECK(rig.migration.save(2, 0, ArrayView<uint32_t>(state, 16), &used, &regs) == UcMigrationStatus::Owner);
  rig.owner.ggtt_ok = true;
  rig.owner.chunks.clear();
  rig.owner.on_copy = [&rig](uint64_t offset) { rig.time.advance(offset == 512 * MiB ? 5'000'001 : 4'999'000); };
  CHECK(rig.migration.save(2, 1280 * MiB, ArrayView<uint32_t>(state, 16), &used, &regs) == UcMigrationStatus::Timeout);
  CHECK(rig.migration.failure().chunk_offset == 512 * MiB && rig.owner.chunks.size() == 2);
  rig.owner.on_copy = nullptr;
  rig.owner.copy_ok = false;
  CHECK(rig.migration.save(2, 1280 * MiB, ArrayView<uint32_t>(state, 16), &used, &regs) == UcMigrationStatus::Owner);
  rig.owner.copy_ok = true;
  // No local memory on this GT: no copy at all.
  rig.owner.chunks.clear();
  CHECK(rig.migration.save(2, 0, ArrayView<uint32_t>(state, 16), &used, &regs) == UcMigrationStatus::Ok && rig.owner.chunks.empty());
  CHECK(rig.migration.save(0, 0, ArrayView<uint32_t>(state, 16), &used, &regs) == UcMigrationStatus::BadVf);
  CHECK(rig.model.violations().empty() && rig.ggtt.violations().empty());
}

void test_restore() {
  Rig rig(bmg());
  const uint32_t blob[] = {7, 8, 9};
  UcVfMigrationRegisters regs;
  for (uint32_t i = 0; i < 4; ++i) regs.sw_flag[i] = 0xB0 + i;
  CHECK(rig.migration.restore(5, 600 * MiB, ArrayView<const uint32_t>(blob, 3), regs) == UcMigrationStatus::Ok);
  CHECK(rig.order == Order({"control 1", "restore ggtt 5", "restore lmem 5", "restore lmem 5", "guc restore", "control 2"}));
  CHECK(rig.restored == std::vector<uint32_t>({7, 8, 9}) && rig.control.state(5) == UcVfState::Ready);
  for (uint32_t i = 0; i < 4; ++i) CHECK(rig.guc.gt.peek(0x190240 + 4 * i + 5 * 0x400) == 0xB0 + i);
  CHECK(rig.owner.chunks == (std::vector<std::pair<uint64_t, uint64_t>>{{0, 512 * MiB}, {512 * MiB, 88 * MiB}}));
  // The GuC reports "fix-up done" once the VF recovered: the owner hears of it through VF control.
  CHECK(rig.model.post(FakeIntelUcCtGuc::event(0x5106, {5, 4})));
  rig.ct.receive();
  CHECK(rig.control_owner.fixups == 1);

  // The restore step takes more than 20 s although no chunk takes 5 s: the VF stays paused.
  rig.order.clear();
  rig.owner.on_copy = [&rig](uint64_t) { rig.time.advance(4'900'000); };
  CHECK(rig.migration.restore(5, 2560 * MiB, ArrayView<const uint32_t>(blob, 3), regs) == UcMigrationStatus::Timeout);
  CHECK(rig.control.state(5) == UcVfState::Paused);
  CHECK(rig.order.back() == "restore lmem 5");   // no GuC restore, no resume
  rig.owner.on_copy = nullptr;
  // Not Ready (paused): the pause is refused.
  CHECK(rig.migration.restore(5, 0, ArrayView<const uint32_t>(blob, 3), regs) == UcMigrationStatus::WrongState);
  CHECK(rig.control.resume(5) == UcVfControlStatus::Ok);
  // "Pause done" never comes: Control (VF control's time-out).
  Rig quiet(bmg());
  quiet.model.on_message = [](const Message& m) { return std::vector<Message>{FakeIntelUcCtGuc::reply_success(m.fence, 0)}; };
  CHECK(quiet.migration.restore(1, 0, ArrayView<const uint32_t>(blob, 3), regs) == UcMigrationStatus::Control);
  CHECK(quiet.migration.failure().control == UcVfControlStatus::Timeout);
  // The GuC refuses the state: the VF stays paused.
  rig.answer = [](const Message& m) { return std::vector<Message>{FakeIntelUcCtGuc::reply_failure(m.fence, 0x30, 0)}; };
  CHECK(rig.migration.restore(5, 0, ArrayView<const uint32_t>(blob, 3), regs) == UcMigrationStatus::Rejected);
  CHECK(rig.control.state(5) == UcVfState::Paused);
  rig.answer = nullptr;
  CHECK(rig.control.resume(5) == UcVfControlStatus::Ok);
  rig.owner.ggtt_ok = false;
  CHECK(rig.migration.restore(5, 0, ArrayView<const uint32_t>(blob, 3), regs) == UcMigrationStatus::Owner);
  CHECK(rig.migration.restore(6, 0, ArrayView<const uint32_t>(), regs) == UcMigrationStatus::NoData);
  CHECK(rig.model.violations().empty() && rig.ggtt.violations().empty());
}

void test_media_and_tgl_windows() {
  // The media GT: MED_VF_SW_FLAG; Tiger Lake class: the window stride is 0x1000.
  Rig media(bmg(true));
  for (uint32_t i = 0; i < 4; ++i) media.guc.gt.poke(0x190310 + 4 * i + 3 * 0x400, 0xC0 + i);
  UcVfMigrationRegisters regs;
  media.migration.save_registers(3, &regs);
  CHECK(regs.sw_flag[0] == 0xC0 && regs.sw_flag[3] == 0xC3);
  regs.sw_flag[1] = 0x55;
  media.migration.restore_registers(4, regs);
  CHECK(media.guc.gt.peek(0x190314 + 4 * 0x400) == 0x55);
  Rig tgl(platform(UcPlatformId::TigerLake, 1200));
  tgl.guc.gt.poke(0x190240 + 2 * 0x1000, 0x99);
  tgl.migration.save_registers(2, &regs);
  CHECK(regs.sw_flag[0] == 0x99);
  tgl.migration.save_registers(0, &regs);   // not a VF: nothing read
  CHECK(regs.sw_flag[0] == 0x99);
}

}  // namespace

int main() {
  test_guc_state();
  test_save();
  test_restore();
  test_media_and_tgl_windows();
  if (g_failed) {
    printf("IntelUcPfMigrationTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelUcPfMigrationTest: all passed\n");
  return 0;
}
