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

// NvFermiFecs against a BAR0 register model with a FECS that answers its host interface as 8.2 and 8.3 describe: the falcon port
// uploads (tags, padding, the zero fill, the limits), the csdata packing (runs, the 32-register limit, strides, the start/end words; the
// real golden lists decoded back to their registers), both load paths with their failures, every NVIDIA command with its completion,
// failure and timeout, the built-in commands with the error report, the nested pause, the FECS reset, load detection, NVIDIA's file
// names, and the PGRAPH reset recovery of 7.7 for both firmware kinds.
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeNvFermiCheck.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiFecs.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiGrTopology.hpp"
#include "RegisterModel.hpp"

using namespace hardware::nv_fermi;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;
namespace drv = hardware::driver;

namespace {

constexpr uint64_t kBar0 = 16u << 20;
constexpr uint32_t kHwcfg = 0x00010040;   // 16 KiB code, 32 KiB data

std::vector<uint8_t> bytes(uint32_t n, uint8_t seed) {
  std::vector<uint8_t> v(n);
  for (uint32_t i = 0; i < n; ++i) v[i] = static_cast<uint8_t>(seed + i * 7);
  return v;
}
ConstByteView view(const std::vector<uint8_t>& v) { return ConstByteView(v.data(), v.size()); }

// A FECS that answers: `nvidia` selects which host interface. `ctx` is the context size it reports.
struct Fecs {
  bool nvidia = false;
  uint32_t ctx = 0x5000;
  bool answer = true;        // completes commands
  bool halt_answers = true;
  uint32_t fail = 0;         // a command that reports failure
  std::vector<uint32_t> commands;
};
void attach(RegisterModel& b, Fecs& f) {
  b.poke(0x409108, kHwcfg);
  b.poke(0x41a108, kHwcfg);
  // The csdata tables of the image: start and end words at 0x100 (whatever DMEM held last in the model).
  b.define(0x4091c4).on_read([](uint64_t) { return uint64_t{0x100}; });
  b.define(0x41a1c4).on_read([](uint64_t) { return uint64_t{0x100}; });
  b.define(0x409100).on_write([&b, &f](uint64_t v) {
    if (v != 2 || !f.answer) return;
    if (f.nvidia) {
      b.poke(0x409800, 1);
    } else {
      b.poke(0x409800, 0x80000000u);
      b.poke(0x409804, f.ctx);
    }
  });
  b.define(0x409504).on_write([&b, &f](uint64_t v) {
    const uint32_t cmd = static_cast<uint32_t>(v);
    f.commands.push_back(cmd);
    if (!f.answer) return;
    const bool failing = f.fail == cmd;
    if (!f.nvidia) {
      if (cmd == 1 || cmd == 2) {
        b.poke(0x409800, b.peek(0x409800) | 0x80000000u);
      } else {
        b.poke(0x409814, cmd << 16 | 1);   // E_BAD_COMMAND, no completion
      }
      return;
    }
    switch (cmd) {
      case 0x03: b.poke(0x409800, b.peek(0x409800) | (failing ? 0x20u : 0x10u)); break;
      case 0x09: b.poke(0x409800, b.peek(0x409800) | (failing ? 0x2u : 0x1u)); break;
      case 0x04:
        if (f.halt_answers) b.poke(0x409804, failing ? 2 : 1);
        break;
      case 0x38:
      case 0x39: b.poke(0x409804, failing ? 2 : 1); break;
      case 0x10: b.poke(0x409800, f.ctx); break;
      case 0x16: b.poke(0x409800, 0x800); break;
      case 0x25: b.poke(0x409800, 0x400); break;
      case 0x30: b.poke(0x409800, b.peek(0x409500) == 1 ? 0x300 : 0); break;
      case 0x31:
      case 0x32: b.poke(0x409800, 1); break;
      default: break;
    }
  });
}

void ports() {
  RegisterModel bar0("bar0", kBar0);
  bar0.poke(0x409108, kHwcfg);
  const NvFermiFalconLimits l = nvf_falcon_limits(bar0, kNvfFecsBase);
  CHECK(l.code_bytes == 0x4000 && l.data_bytes == 0x8000);
  // 65 words and one byte: tags at words 0 and 64, the last word padded.
  std::vector<uint8_t> code = bytes(261, 3);
  CHECK(nvf_falcon_upload_code(bar0, kNvfFecsBase, view(code)) == NvFermiStatus::Ok);
  const std::vector<uint64_t> words = bar0.writes_to(0x409184);
  CHECK(words.size() == 66 && words[0] == (uint32_t{code[0]} | uint32_t{code[1]} << 8 | uint32_t{code[2]} << 16 | uint32_t{code[3]} << 24));
  CHECK(words[65] == code[260]);
  CHECK(bar0.writes_to(0x409188) == (std::vector<uint64_t>{0, 1}) && bar0.writes_to(0x409180) == (std::vector<uint64_t>{0x01000000}));
  const std::vector<drivertest::RegisterModel::Write> all = bar0.writes();
  CHECK(all[0].offset == 0x409180 && all[1].offset == 0x409188 && all[2].offset == 0x409184);
  // Data with the zero fill up to a 256-byte limit (hwcfg bits 17:9 = 1).
  RegisterModel b2("bar0", kBar0);
  b2.poke(0x10a108, 0x00000240);
  std::vector<uint8_t> data = bytes(8, 9);
  CHECK(nvf_falcon_upload_data(b2, 0x10a000, view(data), true) == NvFermiStatus::Ok);
  const std::vector<uint64_t> d = b2.writes_to(0x10a1c4);
  CHECK(d.size() == 64 && d[2] == 0 && d[63] == 0 && d[1] != 0);
  CHECK(nvf_falcon_upload_data(b2, 0x10a000, view(data), false) == NvFermiStatus::Ok && b2.writes_to(0x10a1c4).size() == 66);
  // Limits and empty images: nothing written.
  RegisterModel b3("bar0", kBar0);
  b3.poke(0x409108, 0x00000201);   // 256 bytes of code, 256 of data
  std::vector<uint8_t> big = bytes(257, 1);
  CHECK(nvf_falcon_upload_code(b3, kNvfFecsBase, view(big)) == NvFermiStatus::NoSpace);
  CHECK(nvf_falcon_upload_data(b3, kNvfFecsBase, view(big), true) == NvFermiStatus::NoSpace);
  CHECK(nvf_falcon_upload_code(b3, kNvfFecsBase, ConstByteView()) == NvFermiStatus::BadArgument);
  CHECK(nvf_falcon_upload_data(b3, kNvfFecsBase, ConstByteView(), false) == NvFermiStatus::BadArgument);
  CHECK(b3.write_count() == 0);
  std::vector<uint8_t> exact = bytes(256, 1);
  CHECK(nvf_falcon_upload_code(b3, kNvfFecsBase, view(exact)) == NvFermiStatus::Ok);
}

void csdata() {
  namespace t = hardware::nv_fermi::tables;
  // 0, 4, 8 + 0xc: one run of 4; 0x100 and 0x108 (stride 8): two runs; 40 at 0x200: 32 + 8.
  const t::Row rows_a[] = {{0x418000, 3, 4, 0}, {0x41800c, 1, 4, 0}, {0x418100, 2, 8, 0}};
  const t::Row rows_b[] = {{0x418200, 40, 4, 0}};
  const t::List a{"test.a", rows_a, 6}, b{"test.b", rows_b, 40};
  const t::List* const lists[] = {&a, &b};
  RegisterModel bar0("bar0", kBar0);
  bar0.poke(0x41a108, kHwcfg);
  bar0.define(0x41a1c4).script({0x40, 0x60});
  CHECK(nvf_csdata_upload(bar0, kNvfGpccsBroadcastBase, 0x004, 0x418000, lists) == NvFermiStatus::Ok);
  CHECK(bar0.wrote_exactly({{0x41a1c0, 0x02000004},
                            {0x41a1c0, 0x01000060},
                            {0x41a1c4, 3u << 26 | 0x000},
                            {0x41a1c4, 0u << 26 | 0x100},
                            {0x41a1c4, 0u << 26 | 0x108},
                            {0x41a1c4, 31u << 26 | 0x200},
                            {0x41a1c4, 7u << 26 | 0x280},
                            {0x41a1c0, 0x01000008},
                            {0x41a1c4, 0x60 + 4 * 4 + 4}}));
  // The start word may be the larger one.
  RegisterModel b2("bar0", kBar0);
  b2.poke(0x409108, kHwcfg);
  b2.define(0x4091c4).script({0x80, 0x10});
  const t::List* const one[] = {&a};
  CHECK(nvf_csdata_upload(b2, kNvfFecsBase, 0, 0x418000, one) == NvFermiStatus::Ok);
  CHECK(b2.writes_to(0x4091c0) == (std::vector<uint64_t>{0x02000000, 0x01000080, 0x01000004}));
  CHECK(b2.writes_to(0x4091c4).back() == 0x80 + 2 * 4 + 4);
  // A register below the base or 2^26 above it, and an empty list: nothing written.
  RegisterModel b3("bar0", kBar0);
  CHECK(nvf_csdata_upload(b3, kNvfFecsBase, 0, 0x419000, one) == NvFermiStatus::BadArgument);
  const t::Row far_rows[] = {{0x4418000, 1, 4, 0}};
  const t::List far{"test.far", far_rows, 1};
  const t::List* const far_list[] = {&far};
  CHECK(nvf_csdata_upload(b3, kNvfFecsBase, 0, 0x418000, far_list) == NvFermiStatus::BadArgument);
  const t::List empty{"test.empty", ArrayView<const t::Row>(), 0};
  const t::List* const empty_list[] = {&empty};
  CHECK(nvf_csdata_upload(b3, kNvfFecsBase, 0, 0, empty_list) == NvFermiStatus::Ok && b3.write_count() == 0);
  // A table end that is unaligned or outside DMEM, and words that do not fit: only the table read happened.
  for (uint32_t end : {0x102u, 0x9000u}) {
    RegisterModel m("bar0", kBar0);
    m.poke(0x409108, kHwcfg);
    m.define(0x4091c4).script({0, end});
    CHECK(nvf_csdata_upload(m, kNvfFecsBase, 0, 0x418000, one) == NvFermiStatus::DeviceError);
    CHECK(m.writes_to(0x4091c4).empty() && m.writes_to(0x4091c0) == (std::vector<uint64_t>{0x02000000}));
  }
  {
    RegisterModel m("bar0", kBar0);
    m.poke(0x409108, kHwcfg);
    m.define(0x4091c4).script({0, 0x8000 - 8});   // room for 2 words, the list needs 3
    CHECK(nvf_csdata_upload(m, kNvfFecsBase, 0, 0x418000, one) == NvFermiStatus::NoSpace && m.writes_to(0x4091c4).empty());
    m.define(0x4091c4).script({0, 0x8000 - 12});
    CHECK(nvf_csdata_upload(m, kNvfFecsBase, 0, 0x418000, one) == NvFermiStatus::Ok);
  }

  // Every chip's real golden lists: the words decode back to exactly the registers of the lists, in order.
  for (uint16_t chipset : {0xc0, 0xc1, 0xc3, 0xc4, 0xc8, 0xce, 0xcf, 0xd7, 0xd9}) {
    const NvFermiChip chip = nvfermitest::chip(chipset);
    struct Case {
      uint32_t index, base;
    };
    for (const Case c : {Case{0, 0}, Case{1, 0x418000}, Case{3, 0x418000}, Case{4, 0x419800}, Case{5, 0x41be00}}) {
      const t::Lists ls = chip.lists->golden[c.index];
      std::vector<uint32_t> expected;
      for (const t::List* list : ls)
        for (const t::Row& row : list->rows)
          for (uint32_t i = 0; i < row.count; ++i) expected.push_back(row.address + i * row.stride);
      RegisterModel m("bar0", kBar0);
      m.poke(0x409108, kHwcfg);
      CHECK(nvf_csdata_upload(m, kNvfFecsBase, 0, c.base, ls) == NvFermiStatus::Ok);
      std::vector<uint64_t> w = m.writes_to(0x4091c4);
      if (expected.empty()) {
        CHECK(w.empty() && (chipset != 0xd7 || c.index != 5));
        continue;
      }
      CHECK(!w.empty());
      if (w.empty()) continue;
      const uint64_t end = w.back();
      w.pop_back();
      CHECK(end == 4 * w.size());   // star started at 0: it advanced for every word but the last, plus 4
      std::vector<uint32_t> decoded;
      for (uint64_t word : w) {
        const uint32_t length = static_cast<uint32_t>(word >> 26) + 1;
        CHECK(length <= 32);
        for (uint32_t i = 0; i < length; ++i) decoded.push_back(c.base + static_cast<uint32_t>(word & 0x03ffffffu) + i * 4);
      }
      CHECK(decoded == expected);
    }
  }
}

void load_builtin() {
  const std::vector<uint8_t> fc = bytes(512, 1), fd = bytes(128, 2), gc = bytes(256, 3), gd = bytes(64, 4);
  const NvFermiCtxImages images{view(fc), view(fd), view(gc), view(gd)};
  for (uint16_t chipset : {0xc0, 0xd7}) {
    const NvFermiChip chip = nvfermitest::chip(chipset);
    RegisterModel bar0("bar0", kBar0);
    FakeDriverTime time;
    Fecs f;
    attach(bar0, f);
    NvFermiCtxInfo info;
    CHECK(nvf_ctx_load(chip, NvFermiCtxFirmware::BuiltIn, images, bar0, time, &info) == NvFermiStatus::Ok);
    CHECK(info.context_bytes == 0x5000 && info.firmware == NvFermiCtxFirmware::BuiltIn);
    CHECK(bar0.wrote_in_order({{0x000260, 0}, {0x4091c0, 0x01000000}, {0x409180, 0x01000000}, {0x41a1c0, 0x01000000},
                               {0x41a180, 0x01000000}, {0x000260, 1}, {0x4091c0, 0x02000000}, {0x41a1c0, 0x02000000},
                               {0x41a1c0, 0x02000004}, {0x40910c, 0}, {0x409100, 2}}));
    CHECK(bar0.writes_to(0x409184).size() == 128 && bar0.writes_to(0x41a1c4).size() > 16);
    // The ppc table (0x008) only on GF117.
    bool ppc = false;
    for (uint64_t v : bar0.writes_to(0x41a1c0)) ppc |= v == 0x02000008;
    CHECK(ppc == (chipset == 0xd7));
    CHECK(f.commands.empty());
  }
  const NvFermiChip gf100 = nvfermitest::chip(0xc0);
  // The firmware never comes up; a context size of 0; a missing image; an image above the limit; no lists.
  {
    RegisterModel bar0("bar0", kBar0);
    FakeDriverTime time;
    Fecs f;
    f.answer = false;
    attach(bar0, f);
    NvFermiCtxInfo info;
    CHECK(nvf_ctx_load(gf100, NvFermiCtxFirmware::BuiltIn, images, bar0, time, &info) == NvFermiStatus::Timeout);
    CHECK(time.total_delay_us() >= kNvfWaitUs);
    f.answer = true;
    f.ctx = 0;
    CHECK(nvf_ctx_load(gf100, NvFermiCtxFirmware::BuiltIn, images, bar0, time, &info) == NvFermiStatus::DeviceError);
  }
  {
    RegisterModel bar0("bar0", kBar0);
    FakeDriverTime time;
    Fecs f;
    attach(bar0, f);
    bar0.clear_log();
    NvFermiCtxInfo info;
    NvFermiCtxImages missing = images;
    missing.gpccs_data = ConstByteView();
    CHECK(nvf_ctx_load(gf100, NvFermiCtxFirmware::BuiltIn, missing, bar0, time, &info) == NvFermiStatus::BadArgument);
    const std::vector<uint8_t> huge = bytes(0x4004, 5);
    NvFermiCtxImages big = images;
    big.gpccs_code = view(huge);
    CHECK(nvf_ctx_load(gf100, NvFermiCtxFirmware::BuiltIn, big, bar0, time, &info) == NvFermiStatus::NoSpace);
    NvFermiChip no_lists = gf100;
    no_lists.lists = nullptr;
    CHECK(nvf_ctx_load(no_lists, NvFermiCtxFirmware::BuiltIn, images, bar0, time, &info) == NvFermiStatus::BadArgument);
    CHECK(bar0.write_count() == 0);
  }
}

void load_nvidia() {
  const NvFermiChip gf100 = nvfermitest::chip(0xc0);
  const std::vector<uint8_t> fc = bytes(512, 1), fd = bytes(128, 2), gc = bytes(256, 3), gd = bytes(64, 4);
  const NvFermiCtxImages images{view(fc), view(fd), view(gc), view(gd)};
  RegisterModel bar0("bar0", kBar0);
  FakeDriverTime time;
  Fecs f;
  f.nvidia = true;
  f.ctx = 0x6000;
  attach(bar0, f);
  bar0.poke(0x41a100, 0x40);   // GPCCS: CPUCTL_ALIAS in use
  NvFermiCtxInfo info;
  CHECK(nvf_ctx_load(gf100, NvFermiCtxFirmware::Nvidia, images, bar0, time, &info) == NvFermiStatus::Ok);
  CHECK(info.context_bytes == 0x6000 && info.zcull_bytes == 0x800 && info.pm_bytes == 0x400);
  CHECK(bar0.wrote_in_order({{0x000260, 0}, {0x000260, 1}, {0x409800, 0}, {0x41a10c, 0}, {0x40910c, 0}, {0x41a130, 2}, {0x409100, 2},
                             {0x409500, 0x7fffffff}, {0x409504, 0x21}, {0x409800, 0}, {0x409500, 0}, {0x409504, 0x10},
                             {0x409504, 0x16}, {0x409504, 0x25}}));
  CHECK(bar0.writes_to(0x41a100).empty() && bar0.writes_to(0x4091c0).size() == 1);   // no csdata with NVIDIA's firmware
  CHECK(f.commands == (std::vector<uint32_t>{0x21, 0x10, 0x16, 0x25}));
  // FECS never sets bit 0.
  RegisterModel b2("bar0", kBar0);
  Fecs f2;
  f2.nvidia = true;
  f2.answer = false;
  attach(b2, f2);
  CHECK(nvf_ctx_load(gf100, NvFermiCtxFirmware::Nvidia, images, b2, time, &info) == NvFermiStatus::Timeout);

  // The file names, with the fallback without the prefix, and the missing report.
  drivertest::DmaArena arena;
  const uint8_t one[] = {1, 2, 3, 4};
  const drv::MemoryFirmwareSource::Image files[] = {{"nouveau/nvc1_fuc409c", one}, {"nouveau/nvc1_fuc409d", one},
                                                    {"nouveau/fuc41ac", one}, {"nouveau/nvc1_fuc41ad", one}};
  drv::MemoryFirmwareSource source(files);
  NvFermiNvidiaFirmware fw(arena);
  FixedString<64> missing;
  CHECK(nvf_ctx_read_nvidia_firmware(source, 0xc1, &fw, &missing) == NvFermiStatus::Ok);
  CHECK(fw.gpccs_code.size() == 4 && fw.fecs_data.size() == 4 && fw.images().gpccs_data.size() == 4);
  CHECK(nvf_ctx_read_nvidia_firmware(source, 0xd9, &fw, &missing) == NvFermiStatus::NoFirmware);
  CHECK(missing.view().equals("nouveau/nvd9_fuc409c"));
  const drv::MemoryFirmwareSource::Image partial[] = {{"nouveau/nvc0_fuc409c", one}, {"nouveau/nvc0_fuc409d", one}};
  drv::MemoryFirmwareSource partial_source(partial);
  CHECK(nvf_ctx_read_nvidia_firmware(partial_source, 0xc0, &fw, &missing) == NvFermiStatus::NoFirmware);
  CHECK(missing.view().equals("nouveau/nvc0_fuc41ac"));
}

void builtin_interface() {
  RegisterModel bar0("bar0", kBar0);
  FakeDriverTime time;
  Fecs f;
  attach(bar0, f);
  NvFermiFecs fecs(bar0, time, NvFermiCtxFirmware::BuiltIn);
  CHECK(fecs.bind_channel(0x12345000) == NvFermiStatus::Ok);
  CHECK(bar0.wrote_exactly({{0x409840, 0x80000000u}, {0x409500, 0x80000000u | 0x12345}, {0x409504, 1}}));
  CHECK(fecs.bind_channel(0x12345800) == NvFermiStatus::BadArgument && fecs.bind_channel(uint64_t{1} << 40) == NvFermiStatus::BadArgument);
  CHECK(fecs.builtin_command(NvFermiFecsCommand::SaveChannel, 7) == NvFermiStatus::Ok);
  // NVIDIA commands and the pause are refused: the built-in firmware does not know them.
  bar0.clear_log();
  CHECK(fecs.halt_pipeline() == NvFermiStatus::Unsupported && fecs.pause_ctxsw() == NvFermiStatus::Unsupported);
  CHECK(fecs.resume_ctxsw() == NvFermiStatus::Unsupported && fecs.golden_save(0x1000) == NvFermiStatus::Unsupported);
  CHECK(fecs.builtin_command(NvFermiFecsCommand::HaltPipeline, 0) == NvFermiStatus::Unsupported);
  CHECK(bar0.write_count() == 0);
  // No completion and no error: Timeout. An error code: DeviceError with it.
  f.answer = false;
  NvFermiFecsError error = NvFermiFecsError::None;
  bar0.poke(0x409800, 0);
  CHECK(fecs.builtin_command(NvFermiFecsCommand::SaveChannel, 0, &error) == NvFermiStatus::Timeout && error == NvFermiFecsError::None);
  bar0.define(0x409504).on_write([&bar0](uint64_t v) { bar0.poke(0x409814, static_cast<uint32_t>(v) << 16 | 2); });
  CHECK(fecs.builtin_command(NvFermiFecsCommand::SaveChannel, 0, &error) == NvFermiStatus::DeviceError &&
        error == NvFermiFecsError::CommandOverflow);
  uint32_t command = 0;
  CHECK(fecs.last_error(&command) == NvFermiFecsError::CommandOverflow && command == 2);
  bar0.poke(0x409814, 3);
  CHECK(fecs.last_error() == NvFermiFecsError::BadFirmwareMethod);
  bar0.poke(0x409814, 0x00010001);
  CHECK(fecs.last_error(&command) == NvFermiFecsError::BadCommand && command == 1);
  // Load detection: 0x40981c bit 6.
  bar0.poke(0x40981c, 0x40);
  bar0.poke(0x409808, 0);
  CHECK(fecs.load_in_progress());
  bar0.poke(0x40981c, 0);
  bar0.poke(0x409808, 0x00080000);
  CHECK(!fecs.load_in_progress());
  // The FECS reset.
  RegisterModel b2("bar0", kBar0);
  FakeDriverTime t2;
  NvFermiFecs r(b2, t2, NvFermiCtxFirmware::BuiltIn);
  r.reset();
  CHECK(b2.wrote_exactly({{0x409614, 0x70}, {0x409614, 0x770}}) && t2.total_delay_us() >= 20 && b2.read_count(0x409614) == 2);
}

void nvidia_interface() {
  RegisterModel bar0("bar0", kBar0);
  FakeDriverTime time;
  Fecs f;
  f.nvidia = true;
  attach(bar0, f);
  NvFermiFecs fecs(bar0, time, NvFermiCtxFirmware::Nvidia);
  bar0.poke(0x409800, 0x33);
  CHECK(fecs.bind_channel(0x00200000) == NvFermiStatus::Ok);
  CHECK(bar0.wrote_exactly({{0x409800, 0x03}, {0x409500, 0x80000200u}, {0x409504, 0x03}}));
  f.fail = 0x03;
  CHECK(fecs.bind_channel(0x00200000) == NvFermiStatus::DeviceError);
  f.fail = 0;
  // HALT_PIPELINE: 0x409804 = all-ones, 0x409800 = 0, then 1 = done / 2 = failed.
  bar0.clear_log();
  CHECK(fecs.halt_pipeline() == NvFermiStatus::Ok);
  CHECK(bar0.wrote_exactly({{0x409804, 0xffffffffu}, {0x409800, 0}, {0x409500, 0xffffffffu}, {0x409504, 0x04}}));
  f.fail = 0x04;
  CHECK(fecs.halt_pipeline() == NvFermiStatus::DeviceError);
  f.fail = 0;
  // WFI_GOLDEN_SAVE.
  bar0.poke(0x409800, 0x13);
  bar0.clear_log();
  CHECK(fecs.golden_save(0x00300000) == NvFermiStatus::Ok);
  CHECK(bar0.wrote_exactly({{0x409800, 0x10}, {0x409500, 0x80000300u}, {0x409504, 0x09}}));
  f.fail = 0x09;
  CHECK(fecs.golden_save(0x00300000) == NvFermiStatus::DeviceError);
  f.fail = 0;
  CHECK(fecs.golden_save(0x00300800) == NvFermiStatus::BadArgument);
  // The size queries and the reglist commands.
  uint32_t size = 0;
  CHECK(fecs.nvidia_command(NvFermiFecsCommand::DiscoverReglistImageSize, 0, &size) == NvFermiStatus::Ok && size == 0x300);
  CHECK(fecs.nvidia_command(NvFermiFecsCommand::DiscoverImageSize, 0, &size) == NvFermiStatus::Ok && size == f.ctx);
  bar0.clear_log();
  CHECK(fecs.set_reglist_bind_instance(0x4567) == NvFermiStatus::Ok);
  CHECK(bar0.wrote_exactly({{0x409810, 0x4567}, {0x409800, 0}, {0x409500, 1}, {0x409504, 0x31}}));
  bar0.clear_log();
  CHECK(fecs.set_reglist_virtual_address(0x123456700) == NvFermiStatus::Ok);
  CHECK(bar0.wrote_exactly({{0x409810, 0x1234567}, {0x409800, 0}, {0x409500, 1}, {0x409504, 0x32}}));
  CHECK(fecs.set_reglist_virtual_address(0x123456780) == NvFermiStatus::BadArgument);
  CHECK(fecs.set_reglist_virtual_address(uint64_t{1} << 40) == NvFermiStatus::BadArgument);
  // Built-in commands are refused under NVIDIA's firmware, and vice versa.
  CHECK(fecs.builtin_command(NvFermiFecsCommand::BindChannel, 0) == NvFermiStatus::Unsupported);
  CHECK(fecs.nvidia_command(NvFermiFecsCommand::SaveChannel, 0) == NvFermiStatus::BadArgument);
  // The nested pause: one STOP_CTXSW, one START_CTXSW.
  f.commands.clear();
  CHECK(fecs.resume_ctxsw() == NvFermiStatus::BadArgument);
  CHECK(fecs.pause_ctxsw() == NvFermiStatus::Ok && fecs.pause_ctxsw() == NvFermiStatus::Ok && fecs.pause_depth() == 2);
  CHECK(fecs.resume_ctxsw() == NvFermiStatus::Ok && fecs.pause_depth() == 1);
  CHECK(fecs.resume_ctxsw() == NvFermiStatus::Ok && fecs.pause_depth() == 0);
  CHECK(f.commands == (std::vector<uint32_t>{0x38, 0x39}));
  // A failing STOP leaves the depth at 0.
  f.fail = 0x38;
  CHECK(fecs.pause_ctxsw() == NvFermiStatus::DeviceError && fecs.pause_depth() == 0);
  f.fail = 0;
  // Timeouts.
  f.answer = false;
  CHECK(fecs.halt_pipeline() == NvFermiStatus::Timeout);
  CHECK(fecs.bind_channel(0x1000) == NvFermiStatus::Timeout);
  bar0.poke(0x409800, 0);
  CHECK(fecs.nvidia_command(NvFermiFecsCommand::DiscoverPmImageSize, 0, &size) == NvFermiStatus::Timeout && size == 0);
  CHECK(fecs.set_reglist_bind_instance(1) == NvFermiStatus::Timeout);
  // The watchdog has no completion.
  bar0.clear_log();
  CHECK(fecs.set_watchdog(0x7fffffff) == NvFermiStatus::Ok && bar0.wrote_exactly({{0x409500, 0x7fffffff}, {0x409504, 0x21}}));
  // Load detection: 0x409808 bit 19.
  bar0.poke(0x409808, 0x00080000);
  bar0.poke(0x40981c, 0);
  CHECK(fecs.load_in_progress());
}

void recovery() {
  const NvFermiChip chip = nvfermitest::chip(0xc1);
  const std::vector<uint8_t> fc = bytes(512, 1), fd = bytes(128, 2), gc = bytes(256, 3), gd = bytes(64, 4);
  for (bool nvidia : {false, true}) {
    RegisterModel bar0("bar0", kBar0);
    FakeDriverTime time;
    Fecs f;
    f.nvidia = nvidia;
    attach(bar0, f);
    bar0.poke(0x000200, 0xffffffffu);
    bar0.poke(0x409604, 0x00010001);
    bar0.poke(nvf_gpc_unit(0, 0x2608), 2);
    bar0.poke(0x400500, 0x00010001);
    bar0.poke(0x409048, 3);
    NvFermiGrTopology topology;
    CHECK(nvf_gr_read_topology(chip, bar0, &topology) == NvFermiStatus::Ok);
    NvFermiZbc zbc;
    zbc.set_defaults();
    NvFermiGrRecovery r;
    r.topology = &topology;
    r.zbc = &zbc;
    r.init.mmu_wr = 0x10000;
    r.init.mmu_rd = 0x20000;
    r.init.firmware = nvidia ? NvFermiCtxFirmware::Nvidia : NvFermiCtxFirmware::BuiltIn;
    r.images = {view(fc), view(fd), view(gc), view(gd)};
    r.context_bytes = f.ctx;
    bar0.clear_log();
    NvFermiCtxInfo info;
    bool halt_failed = true;
    CHECK(nvf_gr_reset_recover(chip, r, bar0, time, &info, &halt_failed) == NvFermiStatus::Ok);
    CHECK(!halt_failed && info.context_bytes == f.ctx);
    const std::vector<drivertest::RegisterModel::Write> w = bar0.writes();
    CHECK(!w.empty() && w[0].offset == 0x400500 && w[0].value == 0x00010000);
    CHECK(bar0.wrote_in_order({{0x409048, 0}, {0x409014, 0xffffffffu}, {0x409004, 0xffffffffu}, {0x41a048, 0}, {0x41a014, 0xffffffffu},
                               {0x41a004, 0xffffffffu}, {0x400100, 0xffffffffu}, {0x409c20, 0xffffffffu},
                               {0x000200, 0xffffefffu}, {0x000200, 0xffffffffu}, {0x400500, 0x00010001}, {0x000260, 0},
                               {0x000260, 1}, {0x409100, 2}}));
    // HALT_PIPELINE only with NVIDIA's firmware, before anything else but the front end.
    if (nvidia) {
      CHECK(w.size() > 4 && w[4].offset == 0x409504 && w[4].value == 0x04);
    } else {
      for (uint32_t c : f.commands) CHECK(c != 0x04);
    }
    // The golden image no longer fits: another context size.
    f.ctx = 0x5100;
    CHECK(nvf_gr_reset_recover(chip, r, bar0, time, &info) == NvFermiStatus::DeviceError);
    f.ctx = r.context_bytes;
    // A halt that never completes is reported and the reset goes on.
    if (nvidia) {
      f.halt_answers = false;
      CHECK(nvf_gr_reset_recover(chip, r, bar0, time, &info, &halt_failed) == NvFermiStatus::Ok && halt_failed);
    }
  }
  NvFermiGrRecovery none;
  NvFermiCtxInfo info;
  RegisterModel bar0("bar0", kBar0);
  FakeDriverTime time;
  CHECK(nvf_gr_reset_recover(chip, none, bar0, time, &info) == NvFermiStatus::BadArgument && bar0.write_count() == 0);
}

}  // namespace

int main() {
  ports();
  csdata();
  load_builtin();
  load_nvidia();
  builtin_interface();
  nvidia_interface();
  recovery();
  return nvfermitest::report("NvFermiFecsTest");
}
