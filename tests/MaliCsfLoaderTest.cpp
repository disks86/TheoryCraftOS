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

// The firmware loader (MaliCsfFirmwareLoader, docs/Hardware/Arm/MaliValhallCsf.md 8.2, 8.3) and the interface helpers (MaliCsfInterface: the
// window, the layout checks of 8.4 step 5 and 8.5, the request / acknowledge rules of 6) against tests/FakeMaliCsfFirmwareImage.hpp: every
// section mapped with its attributes and contents, PROT sections skipped, overrides kept over a reload, the error rules, an allocation failure at
// every index with nothing leaked, truncated and bit-flipped images, and every layout rule broken once.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <memory>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeMaliCsfFirmwareImage.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfInterface.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfLoader.hpp"

using namespace hardware;
using namespace hardware::mali_csf;
using namespace drivertest;
namespace img = drivertest::mali_csf_image;

static std::atomic<int> g_failed{0};
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

ConstByteView view(const std::vector<uint8_t>& bytes) { return ConstByteView(bytes.data(), bytes.size()); }

uint64_t leaf(const MaliCsfVm& vm, uint64_t va) {
  uint64_t entry = 0;
  uint32_t level = 0;
  return vm.entry_for(va, &entry, &level) ? entry : 0;
}

void test_load() {
  DmaArena arena;
  {
    MaliCsfVm vm(arena, false);
    CHECK(vm.initialize_mcu(48) == Status::Ok);
    MaliCsfFirmwareLoader loader(arena);
    const std::vector<uint8_t> file = img::image();
    FirmwareError error = FirmwareError::None;
    uint32_t word = 0;
    CHECK(!loader.read_word(img::kVerbosityVa, &word) && loader.shared_view().empty() && loader.reload() == Status::InvalidArgument);
    CHECK(loader.load(view(file), vm, &error) == Status::Ok && error == FirmwareError::None && loader.loaded());
    CHECK(loader.loaded_sections() == 7 && loader.skipped_protected() == 1);
    // Mappings and attributes.
    CHECK(vm.translate(img::kProtVa).has_value() == false);
    CHECK(leaf(vm, img::kCodeVa) && (leaf(vm, img::kCodeVa) & ~pte::kAddressMask & ~uint64_t{3}) == leaf_attributes(kMapReadOnly));
    CHECK((leaf(vm, img::kDataVa) & ~pte::kAddressMask & ~uint64_t{3}) == leaf_attributes(kMapReadOnly | kMapNoExec));
    CHECK((leaf(vm, img::kBssVa) & ~pte::kAddressMask & ~uint64_t{3}) == leaf_attributes(kMapNoExec));
    CHECK((leaf(vm, img::kSharedVa) & ~pte::kAddressMask & ~uint64_t{3}) == leaf_attributes(kMapNoExec | kMapUncached));
    CHECK(vm.translate(img::kSharedVa + 0xFFFF).has_value() && !vm.translate(img::kSharedVa + 0x10000).has_value());
    CHECK(loader.bus_address(img::kSharedVa) == *vm.translate(img::kSharedVa) && loader.bus_address(img::kProtVa) == 0);
    // Contents: file data, then zeros for ZERO sections.
    const ByteView data = loader.host_view(img::kDataVa, img::kDataBytes);
    CHECK(data.size() == img::kDataBytes && data[0] == img::pattern(img::kDataVa, 0) && data[0xFFF] == img::pattern(img::kDataVa, 0xFFF));
    const ByteView alias = loader.host_view(img::kAliasVa, img::kAliasBytes);
    CHECK(alias.size() == img::kAliasBytes && alias[5] == img::pattern(img::kDataVa, 5) && alias.data() != data.data());
    const ByteView bss = loader.host_view(img::kBssVa, img::kBssBytes);
    CHECK(bss.size() == img::kBssBytes && bss[img::kBssData - 1] == img::pattern(img::kBssVa, img::kBssData - 1) && bss[img::kBssData] == 0 &&
          bss[img::kBssBytes - 1] == 0);
    const ByteView shared = loader.shared_view();
    CHECK(shared.size() == 0x10000 && shared.data() == loader.host_view(img::kSharedVa, 4).data());
    bool zero = true;
    for (uint8_t b : shared) zero &= b == 0;
    CHECK(zero);
    CHECK(loader.host_view(img::kCodeVa + img::kCodeBytes - 4, 8).empty() && loader.host_view(img::kProtVa, 4).empty());
    // Words, overrides and reload.
    CHECK(loader.read_word(img::kVerbosityVa, &word) && word == img::kVerbosityInitial);
    CHECK(loader.set_override(img::kWaCfgVa, 0x99) == Status::Ok && loader.read_word(img::kWaCfgVa, &word) && word == 0x99);
    CHECK(loader.set_override(img::kWaCfgVa, 0x9A) == Status::Ok && loader.override_count() == 1);   // (the same word: replaced)
    CHECK(loader.set_override(img::kProtVa, 1) == Status::InvalidArgument && loader.set_override(0x0500'0000, 1) == Status::InvalidArgument);
    CHECK(loader.write_word(img::kVerbosityVa, 3) && loader.read_word(img::kVerbosityVa, &word) && word == 3);
    CHECK(!loader.write_word(img::kCodeVa + img::kCodeBytes - 2, 3));
    data[7] = 0xEE;
    bss[img::kBssData + 1] = 0xEE;
    shared[0x100] = 0xEE;
    CHECK(loader.reload() == Status::Ok && loader.reloads() == 1);
    CHECK(data[7] == img::pattern(img::kDataVa, 7) && bss[img::kBssData + 1] == 0 && shared[0x100] == 0);
    CHECK(loader.read_word(img::kVerbosityVa, &word) && word == img::kVerbosityInitial);
    CHECK(loader.read_word(img::kWaCfgVa, &word) && word == 0x9A);
    // The override table is bounded.
    for (uint32_t i = 1; i < MaliCsfFirmwareLoader::kMaxOverrides; ++i) CHECK(loader.set_override(img::kBssVa + 0x1000 + 4 * i, i) == Status::Ok);
    CHECK(loader.set_override(img::kBssVa + 0x2000, 1) == Status::OutOfMemory && loader.override_count() == MaliCsfFirmwareLoader::kMaxOverrides);
    // Busy rules.
    MaliCsfVm other(arena, false);
    CHECK(other.initialize_mcu(48) == Status::Ok);
    CHECK(loader.load(view(file), other, &error) == Status::Busy);
    CHECK(loader.unload(vm) == Status::Ok && !loader.loaded() && loader.override_count() == 0 && !vm.translate(img::kCodeVa).has_value());
    CHECK(loader.load(view(file), other, &error) == Status::Ok && loader.loaded_sections() == 7);
    CHECK(loader.unload(other) == Status::Ok);
  }
  CHECK(arena.live_device_allocations() == 0 && arena.live_heap_allocations() == 0);
}

void test_load_errors() {
  DmaArena arena;
  {
    MaliCsfFirmwareLoader loader(arena);
    FirmwareError error = FirmwareError::None;
    const std::vector<uint8_t> file = img::image();
    MaliCsfVm raw(arena, false);
    CHECK(loader.load(view(file), raw, &error) == Status::InvalidArgument);
    MaliCsfVm user(arena, false);
    CHECK(user.initialize_user(48, 0, 0) == Status::Ok && loader.load(view(file), user, &error) == Status::InvalidArgument);
    MaliCsfVm vm(arena, false);
    CHECK(vm.initialize_mcu(48) == Status::Ok);
    std::vector<uint8_t> bad = file;
    bad[0] ^= 1;
    CHECK(loader.load(view(bad), vm, &error) == Status::BadFirmware && error == FirmwareError::BadMagic && !loader.loaded());
    bad = file;
    bad[5] = 1;
    CHECK(loader.load(view(bad), vm, &error) == Status::BadFirmware && error == FirmwareError::UnsupportedVersion);
    CHECK(loader.load(ConstByteView(file.data(), 10), vm, &error) == Status::BadFirmware && error == FirmwareError::Truncated);
    // After the failures the loader takes a good image.
    CHECK(loader.load(view(file), vm, &error) == Status::Ok);
    CHECK(loader.unload(vm) == Status::Ok);
  }
  CHECK(arena.live_device_allocations() == 0 && arena.live_heap_allocations() == 0);
}

// An allocation failure at every index of load(): OutOfMemory, nothing left loaded; with the VM gone, nothing left allocated.
void test_load_allocation_failures() {
  const std::vector<uint8_t> file = img::image();
  bool reached_ok = false;
  for (uint32_t n = 0; n < 200 && !reached_ok; ++n) {
    DmaArena arena;
    {
      MaliCsfVm vm(arena, false);
      CHECK(vm.initialize_mcu(48) == Status::Ok);
      MaliCsfFirmwareLoader loader(arena);
      FirmwareError error = FirmwareError::None;
      arena.fail_after(n);
      const Status s = loader.load(view(file), vm, &error);
      arena.clear_failures();
      if (s == Status::Ok) {
        reached_ok = true;
        CHECK(loader.loaded_sections() == 7);
      } else {
        CHECK(s == Status::OutOfMemory && !loader.loaded() && !vm.translate(img::kCodeVa).has_value() && loader.shared_view().empty());
        // A second attempt works.
        CHECK(loader.load(view(file), vm, &error) == Status::Ok);
      }
    }
    CHECK(arena.live_device_allocations() == 0 && arena.live_heap_allocations() == 0);
  }
  CHECK(reached_ok);
}

// Truncated images and every bit of the header and entries flipped: never a crash; a failure leaves nothing loaded or mapped.
void test_load_truncated_and_flipped() {
  const std::vector<uint8_t> file = img::image();
  DmaArena arena;
  for (size_t cut = 0; cut < file.size(); cut += (cut < 0x300 ? 1 : 0x100)) {
    MaliCsfVm vm(arena, false);
    CHECK(vm.initialize_mcu(48) == Status::Ok);
    MaliCsfFirmwareLoader loader(arena);
    FirmwareError error = FirmwareError::None;
    const Status s = loader.load(ConstByteView(file.data(), cut), vm, &error);
    CHECK(s != Status::Ok || loader.loaded());
    if (s != Status::Ok) CHECK(!loader.loaded() && !vm.translate(img::kSharedVa).has_value());
    else CHECK(loader.unload(vm) == Status::Ok);
  }
  uint32_t header_bytes = 0;
  memcpy(&header_bytes, &file[0x10], 4);
  uint32_t ok = 0, failed = 0;
  for (uint32_t byte = 0; byte < header_bytes; ++byte) {
    for (uint32_t bit = 0; bit < 8; ++bit) {
      std::vector<uint8_t> flipped = file;
      flipped[byte] ^= static_cast<uint8_t>(1u << bit);
      MaliCsfVm vm(arena, false);
      CHECK(vm.initialize_mcu(48) == Status::Ok);
      MaliCsfFirmwareLoader loader(arena);
      FirmwareError error = FirmwareError::None;
      const Status s = loader.load(view(flipped), vm, &error);
      if (s == Status::Ok) {
        ++ok;
        CHECK(loader.loaded() && loader.unload(vm) == Status::Ok);
      } else {
        ++failed;
        CHECK(!loader.loaded() && (s == Status::BadFirmware || s == Status::InvalidArgument || s == Status::OutOfMemory));
        CHECK(s != Status::BadFirmware || error != FirmwareError::None);
      }
    }
  }
  CHECK(ok > 0 && failed > 0);
  CHECK(arena.live_device_allocations() == 0);
}

// --- The interface helpers.

struct Memory {
  alignas(4096) uint8_t bytes[0x10000] = {};
  ByteView view() { return ByteView(bytes, sizeof(bytes)); }
  void put(uint32_t offset, uint32_t value) { memcpy(&bytes[offset], &value, 4); }
  uint32_t get(uint32_t offset) const {
    uint32_t v;
    memcpy(&v, &bytes[offset], 4);
    return v;
  }
};

void test_window() {
  auto memory = std::make_unique<Memory>();
  MaliCsfInterfaceWindow window(memory->view());
  CHECK(window.valid() && window.length() == 0x10000 && !MaliCsfInterfaceWindow().valid());
  memory->put(0x20, 0x11223344);
  memory->put(0x24, 0x55667788);
  CHECK(window.read32(0x20) == 0x11223344 && window.read(0x20, 8) == 0x5566778811223344ull && window.read64_split(0x20) == 0x5566778811223344ull);
  CHECK(window.read(0x22, 4) == 0xFFFFFFFFull && window.read(0x24, 8) == ~uint64_t{0} && window.read(0x20, 2) == 0xFFFF && window.read(0x20, 1) == 0xFF);
  window.write32(0x30, 0xCAFE);
  window.write(0x31, 4, 0xBAD);   // misaligned: dropped
  window.write(0x34, 2, 0xBAD);   // wrong width: dropped
  window.write(0x38, 8, 0x0102030405060708ull);
  CHECK(memory->get(0x30) == 0xCAFE && memory->get(0x34) == 0 && memory->get(0x38) == 0x05060708 && memory->get(0x3C) == 0x01020304);
  window.write64_split(0x40, 0xAABBCCDD'00112233ull);
  CHECK(memory->get(0x40) == 0x00112233 && memory->get(0x44) == 0xAABBCCDD);
}

void test_requests() {
  auto memory = std::make_unique<Memory>();
  MaliCsfInterfaceWindow w(memory->view());
  const uint32_t req = 0x100, ack = 0x200;
  memory->put(req, 0xF0F0'0000);
  memory->put(ack, 0x0000'0005);
  request_toggle(w, req, ack, 0x7);   // bits 0..2 become ~ack
  CHECK(memory->get(req) == (0xF0F0'0000u | 0x2));
  CHECK(pending_bits(w, req, ack, 0x7) == 0x7 && pending_bits(w, req, ack, 0x0F00'0000) == 0);
  request_config(w, req, 0x7000, 0x1000);
  CHECK(memory->get(req) == (0xF0F0'0000u | 0x2 | 0x1000));
  request_config(w, req, 0x7000, 0);
  CHECK(memory->get(req) == (0xF0F0'0000u | 0x2));
  // Firmware events: ack differs from req in bit 26; acknowledge copies it.
  memory->put(ack, 0x0400'0005);
  CHECK(pending_bits(w, req, ack, 0x0400'0000) == 0x0400'0000);
  acknowledge(w, req, ack, 0x0400'0000);
  CHECK(memory->get(req) == (0xF4F0'0000u | 0x2) && pending_bits(w, req, ack, 0x0400'0000) == 0);
  // wait_ack: the ack comes after 300 us, first in the 10 us steps and then the 100 us ones.
  FakeDriverTime time;
  memory->put(req, 0x1);
  memory->put(ack, 0x0);
  const uint64_t t0 = time.now_us();
  time.at(300, [&] { memory->put(ack, 0x1); });
  uint32_t hooks = 0;
  WaitHook hook{[](void* c) { ++*static_cast<uint32_t*>(c); }, &hooks};
  const Status waited = wait_ack(w, req, ack, 0x1, time, kAckTimeoutUs, hook);
  CHECK(waited == Status::Ok && time.now_us() - t0 >= 300 && time.now_us() - t0 < 500 && hooks >= 10);
  // Never: Timeout after 100 ms.
  memory->put(req, 0x3);
  const uint64_t start = time.now_us();
  CHECK(wait_ack(w, req, ack, 0x2, time) == Status::Timeout && time.now_us() - start >= kAckTimeoutUs && time.now_us() - start < kAckTimeoutUs + 200);
  // A late ack seen by the last look.
  memory->put(req, 0x0);
  memory->put(ack, 0x4);
  time.at(kAckTimeoutUs, [&] { memory->put(ack, 0x0); });
  CHECK(wait_ack(w, req, ack, 0x4, time) == Status::Ok);
  // All-ones in both words: the memory is gone.
  memory->put(req, 0xFFFFFFFF);
  memory->put(ack, 0xFFFFFFFF);
  CHECK(wait_ack(w, req, ack, 0x1, time) == Status::NotResponding);
}

// A layout as 8.5 describes it, written into `m`: GLB at 0x3000 / 0x4000, `groups` CSGs of `streams` CSs.
constexpr uint32_t kVa = 0x0400'0000;
void write_layout(Memory& m, uint32_t groups = 3, uint32_t streams = 8, uint32_t version = 0x0401'0002) {
  m.put(0x00, version);
  m.put(0x04, 0x3);
  m.put(0x08, kVa + 0x3000);
  m.put(0x0C, kVa + 0x4000);
  m.put(0x10, groups);
  m.put(0x14, 0x200);
  m.put(0x18, 0x1234);
  m.put(0x1C, 0x5678);
  m.put(0x20, 0x9);
  for (uint32_t i = 0; i < groups; ++i) {
    const uint32_t at = 0x1000 + i * 0x200;
    m.put(at + 0x00, 0x11);
    m.put(at + 0x04, kVa + 0x5000 + i * 0x80);
    m.put(at + 0x08, kVa + 0x6000 + i * 0x20);
    m.put(at + 0x0C, 0x8000);
    m.put(at + 0x10, 0x2000);
    m.put(at + 0x14, streams);
    m.put(at + 0x18, 0xC);
    for (uint32_t j = 0; j < streams; ++j) {
      const uint32_t cs = at + 0x40 + j * 0xC;
      m.put(cs + 0x00, 95u | 8u << 8 | 7u << 16);
      m.put(cs + 0x04, kVa + 0x7000 + (i * 32 + j) * 0x58);
      m.put(cs + 0x08, kVa + 0xA000 + (i * 32 + j) * 0xD8);
    }
  }
}

void test_layout() {
  auto m = std::make_unique<Memory>();
  MaliCsfInterfaceWindow w(m->view());
  InterfaceLayout l;
  write_layout(*m);
  CHECK(parse_interface(w, kVa, &l) == InterfaceError::None);
  CHECK(l.version == 0x0401'0002 && l.state_field() && l.endpoint_req2() && l.glb_input == 0x3000 && l.glb_output == 0x4000);
  CHECK(l.group_num == 3 && l.group_stride == 0x200 && l.perfcnt_size == 0x1234 && l.instr_features == 0x5678 && l.prfcnt_features == 0x9);
  CHECK(l.groups[2].input == 0x5100 && l.groups[2].output == 0x6040 && l.groups[1].suspend_size == 0x8000 && l.groups[1].stream_num == 8);
  const CsInterface& cs = l.stream(2, 7);
  CHECK(cs.input == 0x7000 + (64 + 7) * 0x58 && cs.output == 0xA000 + (64 + 7) * 0xD8);
  CHECK(cs.work_registers() == 96 && cs.scoreboards() == 8 && cs.compute() && cs.fragment() && cs.tiler());
  // 31 groups of 32 streams fit too (strides within the section).
  write_layout(*m, 31, 8);
  CHECK(parse_interface(w, kVa, &l) == InterfaceError::BlockOutside);   // (31 * 0x200 overruns: the CS outputs pass 0x10000)
  // Old interfaces: no instr_features before 1.1, HALT bit before 4.1.
  write_layout(*m, 3, 8, 0x0100'0000);
  CHECK(parse_interface(w, kVa, &l) == InterfaceError::None && l.instr_features == 0 && !l.state_field() && !l.endpoint_req2());
  // Every rule broken once.
  struct Case {
    void (*apply)(Memory&);
    InterfaceError want;
  };
  const Case cases[] = {
      {[](Memory& x) { x.put(0x00, 0); }, InterfaceError::NoVersion},
      {[](Memory& x) { x.put(0x08, kVa - 4); }, InterfaceError::BlockOutside},
      {[](Memory& x) { x.put(0x08, kVa + 0xF800); }, InterfaceError::BlockOutside},          // no room for the whole GLB input
      {[](Memory& x) { x.put(0x0C, kVa + 0x4002); }, InterfaceError::BlockOutside},          // misaligned
      {[](Memory& x) { x.put(0x0C, 0xFFFF'F000); }, InterfaceError::BlockOutside},
      {[](Memory& x) { x.put(0x10, 2); }, InterfaceError::BadGroupCount},
      {[](Memory& x) { x.put(0x10, 32); }, InterfaceError::BadGroupCount},
      {[](Memory& x) { x.put(0x14, 0x8000'0000); }, InterfaceError::BlockOutside},          // the stride takes CSG 1 out of the section
      {[](Memory& x) { x.put(0x1000 + 0x200 + 0x14, 7); }, InterfaceError::BadStreamCount},
      {[](Memory& x) { x.put(0x1000 + 0x14, 33); }, InterfaceError::BadStreamCount},
      {[](Memory& x) { x.put(0x1000 + 0x400 + 0x00, 0x12); }, InterfaceError::GroupMismatch},
      {[](Memory& x) { x.put(0x1000 + 0x200 + 0x0C, 0x8001); }, InterfaceError::GroupMismatch},
      {[](Memory& x) { x.put(0x1000 + 0x200 + 0x10, 0); }, InterfaceError::GroupMismatch},
      {[](Memory& x) { x.put(0x1000 + 0x200 + 0x14, 9); }, InterfaceError::GroupMismatch},
      {[](Memory& x) { x.put(0x1000 + 0x400 + 0x40 + 3 * 0xC, 1); }, InterfaceError::StreamMismatch},
      {[](Memory& x) { x.put(0x1000 + 0x40 + 0x08, kVa + 0xFFF0); }, InterfaceError::BlockOutside},   // CS output without room
      {[](Memory& x) { x.put(0x1000 + 0x04, kVa + 0xFFA0); }, InterfaceError::BlockOutside},          // CSG input without room
      {[](Memory& x) { x.put(0x1000 + 0x18, 0x8000'0000); }, InterfaceError::BlockOutside},          // CS stride out of the section
  };
  for (const Case& c : cases) {
    m = std::make_unique<Memory>();
    MaliCsfInterfaceWindow wc(m->view());
    write_layout(*m);
    c.apply(*m);
    const InterfaceError e = parse_interface(wc, kVa, &l);
    CHECK(e == c.want);
    if (e != c.want) printf("  got %s, wanted %s\n", interface_error_name(e), interface_error_name(c.want));
  }
  // A window too small for even the control block.
  uint8_t tiny[16] = {};
  MaliCsfInterfaceWindow small(ByteView(tiny, sizeof(tiny)));
  CHECK(parse_interface(small, kVa, &l) == InterfaceError::BlockOutside);
  // Bit flips over a good layout: never a crash, never an out-of-window offset accepted.
  write_layout(*m);
  for (uint32_t offset = 0; offset < 0x1000 + 3 * 0x200; offset += 4) {
    for (uint32_t bit = 0; bit < 32; bit += 3) {
      auto f = std::make_unique<Memory>();
      write_layout(*f);
      f->put(offset, f->get(offset) ^ (1u << bit));
      MaliCsfInterfaceWindow wf(f->view());
      if (parse_interface(wf, kVa, &l) != InterfaceError::None) continue;
      CHECK(l.glb_input + kGlbInputBytes <= 0x10000 && l.glb_output + kGlbOutputBytes <= 0x10000);
      for (uint32_t i = 0; i < l.group_num; ++i) {
        CHECK(l.groups[i].input + kCsgInputBytes <= 0x10000 && l.groups[i].output + kCsgOutputBytes <= 0x10000);
        for (uint32_t j = 0; j < l.groups[i].stream_num; ++j)
          CHECK(l.groups[i].streams[j].input + kCsInputBytes <= 0x10000 && l.groups[i].streams[j].output + kCsOutputBytes <= 0x10000);
      }
    }
  }
  CHECK(interface_version(4, 1, 0) == 0x0401'0000 && interface_at_least(0x0401'0000, 4, 1) && !interface_at_least(0x0400'FFFF, 4, 1));
}

}  // namespace

int main() {
  test_load();
  test_load_errors();
  test_load_allocation_failures();
  test_load_truncated_and_flipped();
  test_window();
  test_requests();
  test_layout();
  if (g_failed) {
    printf("MaliCsfLoaderTest: %d failures\n", g_failed.load());
    return 1;
  }
  printf("MaliCsfLoaderTest: all passed\n");
  return 0;
}
