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

// Host test of the RLC resume and the direct microcode loads of docs/Hardware/AMD/Vega.md 7.7, 7.10 and 7.11, against FakeAmdGfx9Gpu:
//   - the gfx v1.0 and RLC v2.0 / v2.1 header parsers on built files, every truncation of them and a bit flip of every header bit (each
//     must parse to views inside the file or be refused; ASan checks the reads);
//   - the save/restore plan (start offsets, distinct indirect registers) and its refusals (11 blocks, 9 registers, a cut triple, a
//     missing marker), and the exact register writes of 7.10 steps 2-6;
//   - the RLC, PFP / CE / ME and MEC loads (address, data words, version; IC base and jump table) and their refusals;
//   - the whole 7.7 resume on Vega 12 (save/restore list, SRM, no LBPW), on Raven (power gating, LBPW on by default, RLC load without the
//     PSP), on Vega 20 (LBPW only when asked), on a VF (CSB only) and the inputs refused before any write.
#include <stdio.h>
#include <string.h>
#include <vector>
#include "FakeAmdGfx9Gpu.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreSriov.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Rlc.hpp"

using namespace hardware::amd_gfx9;
using amdgfx9test::FakeAmdGfx9Gpu;
using amdgfx9test::gc_byte;
namespace gcr = hardware::amd_gfx9::reg::gc;
namespace core = hardware::amd_core;
using W = drivertest::RegisterModel::Write;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

struct Rig {
  explicit Rig(Chip chip = Chip::kVega10) : mmio(gpu.bar, time), gc(mmio, chip, bases(chip)), power(gc), rlc(gc, power) {}
  FakeAmdGfx9Gpu gpu;
  drivertest::FakeDriverTime time;
  core::AmdCoreMmio mmio;
  AmdGfx9Gc gc;
  AmdGfx9GfxPower power;
  AmdGfx9Rlc rlc;
};

W w(hardware::amd_gfx9::reg::Reg r, uint64_t v) { return {gc_byte(r), v}; }

void put32(std::vector<uint8_t>& file, size_t at, uint32_t value) {
  if (file.size() < at + 4) file.resize(at + 4, 0);
  for (int i = 0; i < 4; ++i) file[at + i] = static_cast<uint8_t>(value >> (8 * i));
}
void put16(std::vector<uint8_t>& file, size_t at, uint16_t value) {
  file[at] = static_cast<uint8_t>(value);
  file[at + 1] = static_cast<uint8_t>(value >> 8);
}
// The common header: size, header size, major, minor, version, payload size and offset.
void common(std::vector<uint8_t>& file, uint32_t header_bytes, uint16_t major, uint16_t minor, uint32_t version, uint32_t payload_offset,
            uint32_t payload_bytes) {
  put32(file, 4, header_bytes);
  put16(file, 8, major);
  put16(file, 10, minor);
  put32(file, 16, version);
  put32(file, 20, payload_bytes);
  put32(file, 24, payload_offset);
  put32(file, 0, static_cast<uint32_t>(file.size()));
}

std::vector<uint8_t> gfx_file(const std::vector<uint32_t>& payload, uint32_t version, uint32_t jt_offset, uint32_t jt_size) {
  std::vector<uint8_t> file(64, 0);
  put32(file, 32, 50);   // feature version
  put32(file, 36, jt_offset);
  put32(file, 40, jt_size);
  for (size_t i = 0; i < payload.size(); ++i) put32(file, 64 + 4 * i, payload[i]);
  common(file, kGfxHeaderV1Bytes, 1, 0, version, 64, static_cast<uint32_t>(payload.size() * 4));
  return file;
}

struct RlcLayout {
  std::vector<uint32_t> ucode, format, list;
  uint32_t direct = 0;
  uint16_t minor = 1;
};
std::vector<uint8_t> rlc_file(const RlcLayout& l, uint32_t version) {
  std::vector<uint8_t> file(128, 0);
  const uint32_t ucode_at = 128;
  const uint32_t format_at = ucode_at + static_cast<uint32_t>(l.ucode.size() * 4);
  const uint32_t list_at = format_at + static_cast<uint32_t>(l.format.size() * 4);
  put32(file, 32, 1);                 // feature
  put32(file, 56, 0x40);              // reg_restore_list_size location
  put32(file, 60, 0x50);              // reg_list_format_start
  put32(file, 68, 0x60);              // starting_offsets_start
  put32(file, 72, static_cast<uint32_t>(l.format.size() * 4));
  put32(file, 76, format_at);
  put32(file, 80, static_cast<uint32_t>(l.list.size() * 4));
  put32(file, 84, list_at);
  put32(file, 104, l.direct);
  for (size_t i = 0; i < l.ucode.size(); ++i) put32(file, ucode_at + 4 * i, l.ucode[i]);
  for (size_t i = 0; i < l.format.size(); ++i) put32(file, format_at + 4 * i, l.format[i]);
  for (size_t i = 0; i < l.list.size(); ++i) put32(file, list_at + 4 * i, l.list[i]);
  if (file.size() < list_at) file.resize(list_at, 0);
  common(file, l.minor >= 1 ? kRlcHeaderV21Bytes : kRlcHeaderV20Bytes, 2, l.minor, version, ucode_at,
         static_cast<uint32_t>(l.ucode.size() * 4));
  return file;
}

constexpr uint32_t M = kRlcFormatMarker;
// Direct part of 2 words, then two blocks: {a, b, R1, a, b, R2, M}, {a, b, R1, M}.
RlcLayout sample_rlc() {
  RlcLayout l;
  l.ucode = {0x11, 0x22, 0x33};
  l.direct = 2;
  l.format = {0xD0, 0xD1, 0xA0, 0xB0, 0x00340012, 0xA1, 0xB1, 0x00500034, M, 0xA2, 0xB2, 0x00340012, M};
  l.list = {0x1000, 0x1, 0x2000, 0x2};
  return l;
}

bool view_inside(ConstByteView view, const std::vector<uint8_t>& file) {
  return view.empty() || (view.data() >= file.data() && view.data() + view.size() <= file.data() + file.size());
}

void test_parsers() {
  const std::vector<uint8_t> gfx = gfx_file({1, 2, 3, 4, 5, 6}, 0x99, 2, 3);
  GfxFirmware g;
  CHECK(parse_gfx_firmware(ConstByteView(gfx.data(), gfx.size()), &g) == FirmwareImageError::kNone);
  CHECK_EQ(g.version, 0x99);
  CHECK_EQ(g.feature_version, 50);
  CHECK_EQ(g.jt_offset, 2);
  CHECK_EQ(g.jt_size, 3);
  CHECK_EQ(g.words(), 6);
  // A jump table past the payload, a payload past the file, an odd payload, a wrong major.
  std::vector<uint8_t> bad = gfx_file({1, 2, 3}, 1, 2, 2);
  CHECK(parse_gfx_firmware(ConstByteView(bad.data(), bad.size()), &g) == FirmwareImageError::kBadSection);
  bad = gfx;
  put32(bad, 20, 28);
  CHECK(parse_gfx_firmware(ConstByteView(bad.data(), bad.size()), &g) == FirmwareImageError::kBadSection);
  bad = gfx;
  put32(bad, 20, 6);
  CHECK(parse_gfx_firmware(ConstByteView(bad.data(), bad.size()), &g) == FirmwareImageError::kBadSection);
  bad = gfx;
  put16(bad, 8, 2);
  CHECK(parse_gfx_firmware(ConstByteView(bad.data(), bad.size()), &g) == FirmwareImageError::kBadHeader);

  const std::vector<uint8_t> rlc = rlc_file(sample_rlc(), 0x123);
  RlcFirmware r;
  CHECK(parse_rlc_firmware(ConstByteView(rlc.data(), rlc.size()), &r) == FirmwareImageError::kNone);
  CHECK(r.v2_1());
  CHECK_EQ(r.version, 0x123);
  CHECK_EQ(r.words(), 3);
  CHECK_EQ(r.reg_restore_list_size, 0x40);
  CHECK_EQ(r.reg_list_format_start, 0x50);
  CHECK_EQ(r.starting_offsets_start, 0x60);
  CHECK_EQ(r.reg_list_format.size(), 13 * 4);
  CHECK_EQ(r.reg_list.size(), 4 * 4);
  CHECK_EQ(r.direct_reg_list_length, 2);
  RlcLayout odd = sample_rlc();
  odd.list = {0x1000, 0x1, 0x2000};
  bad = rlc_file(odd, 1);
  CHECK(parse_rlc_firmware(ConstByteView(bad.data(), bad.size()), &r) == FirmwareImageError::kBadSection);
  RlcLayout long_direct = sample_rlc();
  long_direct.direct = 14;
  bad = rlc_file(long_direct, 1);
  CHECK(parse_rlc_firmware(ConstByteView(bad.data(), bad.size()), &r) == FirmwareImageError::kBadSection);
  RlcLayout v20 = sample_rlc();
  v20.minor = 0;
  bad = rlc_file(v20, 1);
  CHECK(parse_rlc_firmware(ConstByteView(bad.data(), bad.size()), &r) == FirmwareImageError::kNone);
  CHECK(!r.v2_1());
  CHECK_EQ(r.direct_reg_list_length, 0);
  bad = rlc;
  put32(bad, 4, kRlcHeaderV20Bytes);   // a v2.1 file whose header is too short
  CHECK(parse_rlc_firmware(ConstByteView(bad.data(), bad.size()), &r) == FirmwareImageError::kBadHeader);

  // Every truncation is refused; every single-bit flip of the header gives views inside the file or a refusal.
  for (const std::vector<uint8_t>* file : {&gfx, &rlc}) {
    for (size_t n = 0; n < file->size(); ++n) {
      std::vector<uint8_t> cut(file->begin(), file->begin() + n);
      GfxFirmware gg;
      RlcFirmware rr;
      CHECK(parse_gfx_firmware(ConstByteView(cut.data(), cut.size()), &gg) != FirmwareImageError::kNone);
      CHECK(parse_rlc_firmware(ConstByteView(cut.data(), cut.size()), &rr) != FirmwareImageError::kNone);
    }
    const size_t header = file == &gfx ? kGfxHeaderV1Bytes : kRlcHeaderV21Bytes;
    for (size_t bit = 0; bit < header * 8; ++bit) {
      std::vector<uint8_t> flipped = *file;
      flipped[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
      const ConstByteView view(flipped.data(), flipped.size());
      GfxFirmware gg;
      if (parse_gfx_firmware(view, &gg) == FirmwareImageError::kNone) {
        CHECK(view_inside(gg.ucode, flipped));
        CHECK(gg.jt_offset + uint64_t{gg.jt_size} <= gg.words());
      }
      RlcFirmware rr;
      if (parse_rlc_firmware(view, &rr) == FirmwareImageError::kNone) {
        CHECK(view_inside(rr.ucode, flipped) && view_inside(rr.reg_list, flipped) && view_inside(rr.reg_list_format, flipped));
        CHECK(rr.direct_reg_list_length <= rr.reg_list_format.size() / 4);
        SaveRestorePlan plan;
        (void)plan_save_restore(rr, &plan);   // must stay in bounds whatever it decides
      }
    }
  }
}

RlcFirmware parsed(const std::vector<uint8_t>& file) {
  RlcFirmware r;
  if (parse_rlc_firmware(ConstByteView(file.data(), file.size()), &r) != FirmwareImageError::kNone) printf("parse failed\n");
  return r;
}

void test_plan() {
  const std::vector<uint8_t> file = rlc_file(sample_rlc(), 1);
  const RlcFirmware r = parsed(file);
  SaveRestorePlan plan;
  CHECK(plan_save_restore(r, &plan));
  CHECK_EQ(plan.start_count, 2);
  CHECK_EQ(plan.start_offsets[0], 2);
  CHECK_EQ(plan.start_offsets[1], 9);
  CHECK_EQ(plan.indirect_count, 2);
  CHECK_EQ(plan.indirect[0], 0x00340012);
  CHECK_EQ(plan.indirect[1], 0x00500034);
  // Refusals.
  auto refused = [](RlcLayout l) {
    const std::vector<uint8_t> f = rlc_file(l, 1);
    SaveRestorePlan p;
    return !plan_save_restore(parsed(f), &p);
  };
  RlcLayout l = sample_rlc();
  l.format = {0xD0, 0xD1};
  for (int i = 0; i < 11; ++i) l.format.push_back(M);   // 11 empty blocks
  CHECK(refused(l));
  l.format.pop_back();                                   // 10 are fine
  CHECK(!refused(l));
  l = sample_rlc();
  l.format = {0xD0, 0xD1};
  for (uint32_t i = 0; i < 9; ++i) {
    l.format.push_back(0xA);
    l.format.push_back(0xB);
    l.format.push_back(0x100 + i);
  }
  l.format.push_back(M);
  CHECK(refused(l));                                     // 9 distinct registers
  l.format.erase(l.format.end() - 4, l.format.end() - 1);
  CHECK(!refused(l));                                    // 8
  l = sample_rlc();
  l.format = {0xD0, 0xD1, 0xA0, 0xB0};                   // a triple cut short
  CHECK(refused(l));
  l.format = {0xD0, 0xD1, 0xA0, 0xB0, 0x12};             // no marker
  CHECK(refused(l));
  l.format = {0xD0, 0xD1};                               // no indirect part at all: nothing to plan, accepted
  CHECK(!refused(l));
}

void test_save_restore_writes() {
  Rig rig(Chip::kVega12);
  const std::vector<uint8_t> file = rlc_file(sample_rlc(), 1);
  const RlcFirmware r = parsed(file);
  rig.gpu.bar.clear_log();
  CHECK(rig.rlc.load_save_restore_list(r) == RlcStatus::kOk);
  const std::vector<W> expected = {
      w(gcr::kRlcSrmCntl, 2),
      w(gcr::kRlcSrmAramAddr, 0),
      w(gcr::kRlcSrmAramData, 0x1000), w(gcr::kRlcSrmAramData, 0x1), w(gcr::kRlcSrmAramData, 0x2000), w(gcr::kRlcSrmAramData, 0x2),
      w(gcr::kRlcGpmScratchAddr, 0x50),
      w(gcr::kRlcGpmScratchData, 0xD0), w(gcr::kRlcGpmScratchData, 0xD1),
      w(gcr::kRlcGpmScratchData, 0xA0), w(gcr::kRlcGpmScratchData, 0xB0), w(gcr::kRlcGpmScratchData, 0),
      w(gcr::kRlcGpmScratchData, 0xA1), w(gcr::kRlcGpmScratchData, 0xB1), w(gcr::kRlcGpmScratchData, 1),
      w(gcr::kRlcGpmScratchData, M),
      w(gcr::kRlcGpmScratchData, 0xA2), w(gcr::kRlcGpmScratchData, 0xB2), w(gcr::kRlcGpmScratchData, 0),
      w(gcr::kRlcGpmScratchData, M),
      w(gcr::kRlcGpmScratchAddr, 0x40),
      w(gcr::kRlcGpmScratchData, 2),
      w(gcr::kRlcGpmScratchAddr, 0x60),
      w(gcr::kRlcGpmScratchData, 2), w(gcr::kRlcGpmScratchData, 9), w(gcr::kRlcGpmScratchData, 0), w(gcr::kRlcGpmScratchData, 0),
      w(gcr::kRlcGpmScratchData, 0), w(gcr::kRlcGpmScratchData, 0), w(gcr::kRlcGpmScratchData, 0), w(gcr::kRlcGpmScratchData, 0),
      w(gcr::kRlcGpmScratchData, 0), w(gcr::kRlcGpmScratchData, 0),
      w(gcr::kRlcSrmIndexCntlAddr0, 0x00340012 & 0x3FFFF), w(gcr::kRlcSrmIndexCntlData0, 0x00340012 >> 20),
      w(gcr::kRlcSrmIndexCntlAddr1, 0x00500034 & 0x3FFFF), w(gcr::kRlcSrmIndexCntlData1, 0x00500034 >> 20),
  };
  const bool exact = rig.gpu.bar.wrote_exactly(expected);
  if (!exact) rig.gpu.bar.dump_writes();
  CHECK(exact);
  // A list the plan refuses writes nothing.
  RlcLayout broken = sample_rlc();
  broken.format.pop_back();
  const std::vector<uint8_t> bad = rlc_file(broken, 1);
  rig.gpu.bar.clear_log();
  CHECK(rig.rlc.load_save_restore_list(parsed(bad)) == RlcStatus::kBadFirmware);
  CHECK_EQ(rig.gpu.bar.write_count(), 0);
}

void test_microcode() {
  Rig rig;
  const std::vector<uint8_t> rlc = rlc_file(sample_rlc(), 0x321);
  rig.gpu.bar.clear_log();
  CHECK(rig.rlc.load_rlc_microcode(parsed(rlc)) == RlcStatus::kOk);
  CHECK(rig.gpu.bar.wrote_exactly({w(gcr::kRlcGpmUcodeAddr, 0x2000), w(gcr::kRlcGpmUcodeData, 0x11), w(gcr::kRlcGpmUcodeData, 0x22),
                                   w(gcr::kRlcGpmUcodeData, 0x33), w(gcr::kRlcGpmUcodeAddr, 0x321)}));
  // PFP, CE, ME after the halt.
  const std::vector<uint8_t> pfp = gfx_file({0xA1, 0xA2}, 0x10, 0, 0), ce = gfx_file({0xB1}, 0x20, 0, 0), me = gfx_file({0xC1, 0xC2, 0xC3}, 0x30, 0, 0);
  GfxFirmware fp, fc, fm;
  CHECK(parse_gfx_firmware(ConstByteView(pfp.data(), pfp.size()), &fp) == FirmwareImageError::kNone);
  CHECK(parse_gfx_firmware(ConstByteView(ce.data(), ce.size()), &fc) == FirmwareImageError::kNone);
  CHECK(parse_gfx_firmware(ConstByteView(me.data(), me.size()), &fm) == FirmwareImageError::kNone);
  rig.gpu.bar.clear_log();
  CHECK(rig.rlc.load_gfx_microcode(fp, fc, fm) == RlcStatus::kOk);
  std::vector<W> writes = rig.gpu.bar.writes();
  CHECK(!writes.empty() && writes[0].offset == gc_byte(gcr::kCpMeCntl) && (writes[0].value & 0x15000000) == 0x15000000);
  writes.erase(writes.begin());
  const std::vector<W> loads = {
      w(gcr::kCpPfpUcodeAddr, 0), w(gcr::kCpPfpUcodeData, 0xA1), w(gcr::kCpPfpUcodeData, 0xA2), w(gcr::kCpPfpUcodeAddr, 0x10),
      w(gcr::kCpCeUcodeAddr, 0),  w(gcr::kCpCeUcodeData, 0xB1),  w(gcr::kCpCeUcodeAddr, 0x20),
      w(gcr::kCpMeRamWaddr, 0),   w(gcr::kCpMeRamData, 0xC1),    w(gcr::kCpMeRamData, 0xC2),    w(gcr::kCpMeRamData, 0xC3),
      w(gcr::kCpMeRamWaddr, 0x30),
  };
  bool same = writes.size() == loads.size();
  for (size_t i = 0; same && i < loads.size(); ++i) same = writes[i].offset == loads[i].offset && writes[i].value == loads[i].value;
  CHECK(same);
  // MEC: halted, IC base, then the jump table (dwords 2..4) at its offset, then the version.
  const std::vector<uint8_t> mec = gfx_file({0, 0, 0xE2, 0xE3, 0xE4, 0}, 0x1D4, 2, 3);
  GfxFirmware fmec;
  CHECK(parse_gfx_firmware(ConstByteView(mec.data(), mec.size()), &fmec) == FirmwareImageError::kNone);
  rig.gpu.bar.clear_log();
  CHECK(rig.rlc.load_mec_microcode(fmec, 0x0000123456789000ull) == RlcStatus::kOk);
  CHECK(rig.gpu.bar.wrote_in_order({w(gcr::kCpCpcIcBaseCntl, 0), w(gcr::kCpCpcIcBaseLo, 0x56789000), w(gcr::kCpCpcIcBaseHi, 0x1234),
                                    w(gcr::kCpMecMe1UcodeAddr, 2), w(gcr::kCpMecMe1UcodeData, 0xE2), w(gcr::kCpMecMe1UcodeData, 0xE3),
                                    w(gcr::kCpMecMe1UcodeData, 0xE4), w(gcr::kCpMecMe1UcodeAddr, 0x1D4)}));
  CHECK(rig.gpu.bar.writes()[0].offset == gc_byte(gcr::kCpMecCntl));   // halted first (both MEs)
  CHECK_EQ(rig.gpu.bar.writes()[0].value & 0x50000000u, 0x50000000u);
  CHECK_EQ(rig.gpu.bar.writes_to(gc_byte(gcr::kCpMecMe1UcodeData)).size(), 3);
  // Refusals write nothing.
  rig.gpu.bar.clear_log();
  CHECK(rig.rlc.load_mec_microcode(fmec, 0x1000800) == RlcStatus::kBadArgument);           // not 4 KiB aligned
  CHECK(rig.rlc.load_mec_microcode(fmec, 1ull << 48) == RlcStatus::kBadArgument);          // too high
  GfxFirmware lying = fmec;
  lying.jt_size = 5;
  CHECK(rig.rlc.load_mec_microcode(lying, 0x1000) == RlcStatus::kBadFirmware);
  GfxFirmware empty;
  CHECK(rig.rlc.load_gfx_microcode(fp, empty, fm) == RlcStatus::kBadFirmware);
  CHECK_EQ(rig.gpu.bar.write_count(), 0);
  Rig arcturus(Chip::kArcturus);
  arcturus.gpu.bar.clear_log();
  CHECK(arcturus.rlc.load_gfx_microcode(fp, fc, fm) == RlcStatus::kBadArgument);
  CHECK_EQ(arcturus.gpu.bar.write_count(), 0);
}

GcConfig small_config() {
  GcConfig c;
  c.shader_engines = 1;
  c.sh_per_se = 1;
  c.cu_per_sh = 4;
  c.rb_per_se = 1;
  return c;
}

void test_resume_vega12() {
  Rig rig(Chip::kVega12);
  const std::vector<uint8_t> file = rlc_file(sample_rlc(), 7);
  const RlcFirmware r = parsed(file);
  RlcResumeParams p;
  p.config = small_config();
  p.csb_address = 0x0000004500001000ull;
  p.csb_bytes = 3616;
  p.firmware = &r;
  p.psp_loaded = true;
  rig.gpu.bar.poke(gc_byte(gcr::kRlcCntl), 1);
  rig.gpu.bar.poke(gc_byte(gcr::kRlcSpmMcCntl), 0x30);
  rig.gpu.bar.clear_log();
  const RlcResumeResult result = rig.rlc.resume(p);
  CHECK(result.status == RlcStatus::kOk);
  CHECK(!result.serdes_timeout);
  // The order of 7.7: stop, CGCG off, CSB, save/restore list, SRM, SPM VMID, start (discrete: GUI-idle interrupts on).
  CHECK(rig.gpu.bar.wrote_in_order({w(gcr::kRlcCntl, 0), w(gcr::kRlcCgcgCglsCtrl, 0), w(gcr::kRlcCsibAddrHi, 0x45),
                                    w(gcr::kRlcCsibAddrLo, 0x1000), w(gcr::kRlcCsibLength, 3616), w(gcr::kRlcSrmCntl, 2),
                                    w(gcr::kRlcSrmIndexCntlData1, 0x5), w(gcr::kRlcSrmCntl, 3), w(gcr::kRlcSpmMcCntl, 0x3F),
                                    w(gcr::kRlcCntl, 1)}));
  CHECK(rig.gpu.bar.writes_to(gc_byte(gcr::kRlcGpmUcodeData)).empty());   // the PSP loaded the RLC
  CHECK(rig.gpu.bar.writes_to(gc_byte(gcr::kRlcLbCntl)).empty());         // no LBPW on GC 9.2.1
  CHECK(rig.gpu.bar.writes_to(gc_byte(gcr::kRlcJumpTableRestore)).empty());
  CHECK_EQ(rig.gpu.bar.peek(gc_byte(gcr::kRlcCntl)) & 1, 1);
  // Vega 10 has an RLC v2.1 file too: SRM enabled, but no list.
  Rig vega10;
  vega10.gpu.bar.clear_log();
  CHECK(vega10.rlc.resume(p).status == RlcStatus::kOk);
  CHECK(vega10.gpu.bar.writes_to(gc_byte(gcr::kRlcSrmAramData)).empty());
  CHECK_EQ(vega10.gpu.bar.peek(gc_byte(gcr::kRlcSrmCntl)) & 1, 1);
  // A v2.0 file: no SRM at all.
  RlcLayout v20 = sample_rlc();
  v20.minor = 0;
  const std::vector<uint8_t> f20 = rlc_file(v20, 7);
  const RlcFirmware r20 = parsed(f20);
  p.firmware = &r20;
  Rig old(Chip::kVega12);
  old.gpu.bar.clear_log();
  CHECK(old.rlc.resume(p).status == RlcStatus::kOk);
  CHECK(old.gpu.bar.writes_to(gc_byte(gcr::kRlcSrmCntl)).empty());
}

void test_resume_raven() {
  Rig rig(Chip::kRaven);
  const std::vector<uint8_t> file = rlc_file(sample_rlc(), 0x99);
  const RlcFirmware r = parsed(file);
  CuInfo cus;
  cus.bitmap[0][0] = 0xF;
  cus.active_cus = 4;
  RlcResumeParams p;
  p.config = small_config();
  p.csb_address = 0x1000;
  p.csb_bytes = 3616;
  p.firmware = &r;
  p.psp_loaded = false;
  p.pg_flags = kPgCp;          // jump table only
  p.cp_table_address = 0x2000;
  p.cus = &cus;
  rig.gpu.bar.clear_log();
  const RlcResumeResult result = rig.rlc.resume(p);
  CHECK(result.status == RlcStatus::kOk);
  CHECK(rig.gpu.bar.wrote_in_order({w(gcr::kRlcCsibLength, 3616), w(gcr::kRlcJumpTableRestore, 0x20), w(gcr::kRlcGpmUcodeAddr, 0x2000),
                                    w(gcr::kRlcGpmUcodeAddr, 0x99), w(gcr::kRlcLbThrConfig1, lbpw_values(Chip::kRaven).value().thr_config_1)}));
  CHECK(rig.gpu.bar.writes_to(gc_byte(gcr::kRlcSrmCntl)).empty() == false);   // v2.1 file: SRM on (no list on GC 9.1.0)
  CHECK(rig.gpu.bar.writes_to(gc_byte(gcr::kRlcSrmAramData)).empty());
  CHECK((rig.gpu.bar.peek(gc_byte(gcr::kRlcLbCntl)) & gcr::kRlcLbCntl_LoadBalanceEnable.mask()) != 0);   // on by default on APUs
  // GUI-idle interrupts stay off on an APU.
  CHECK_EQ(rig.gpu.bar.peek(gc_byte(gcr::kCpIntCntlRing0)) & 0x00180000u, 0);
  // LBPW option off.
  Rig off(Chip::kRaven);
  p.lbpw = LbpwOption::kOff;
  CHECK(off.rlc.resume(p).status == RlcStatus::kOk);
  CHECK((off.gpu.bar.peek(gc_byte(gcr::kRlcLbCntl)) & gcr::kRlcLbCntl_LoadBalanceEnable.mask()) == 0);
  // Vega 20: LBPW only when asked.
  for (LbpwOption option : {LbpwOption::kDefault, LbpwOption::kOn}) {
    Rig v20(Chip::kVega20);
    p.lbpw = option;
    p.psp_loaded = true;
    p.pg_flags = 0;
    CHECK(v20.rlc.resume(p).status == RlcStatus::kOk);
    const bool on = (v20.gpu.bar.peek(gc_byte(gcr::kRlcLbCntl)) & gcr::kRlcLbCntl_LoadBalanceEnable.mask()) != 0;
    CHECK(on == (option == LbpwOption::kOn));
  }
}

void test_resume_refusals() {
  const std::vector<uint8_t> file = rlc_file(sample_rlc(), 1);
  const RlcFirmware r = parsed(file);
  CuInfo cus;
  RlcResumeParams good;
  good.config = small_config();
  good.csb_address = 0x1000;
  good.csb_bytes = 3616;
  good.firmware = &r;
  good.cus = &cus;
  struct Case {
    const char* what;
    Chip chip;
    RlcResumeParams p;
    RlcStatus expected;
  };
  std::vector<Case> cases;
  Case c{"no firmware", Chip::kVega10, good, RlcStatus::kBadArgument};
  c.p.firmware = nullptr;
  cases.push_back(c);
  c = {"unaligned CSB", Chip::kVega10, good, RlcStatus::kBadArgument};
  c.p.csb_address = 0x1002;
  cases.push_back(c);
  c = {"empty CSB", Chip::kVega10, good, RlcStatus::kBadArgument};
  c.p.csb_bytes = 0;
  cases.push_back(c);
  c = {"LBPW without CUs", Chip::kRaven, good, RlcStatus::kBadArgument};
  c.p.cus = nullptr;
  cases.push_back(c);
  c = {"unaligned CP table", Chip::kRaven, good, RlcStatus::kBadArgument};
  c.p.pg_flags = kPgGfx;
  c.p.cp_table_address = 0x2010;
  cases.push_back(c);
  RlcLayout broken = sample_rlc();
  broken.format.pop_back();
  const std::vector<uint8_t> bad = rlc_file(broken, 1);
  const RlcFirmware rb = parsed(bad);
  c = {"broken list on Raven2", Chip::kRaven2, good, RlcStatus::kBadFirmware};
  c.p.firmware = &rb;
  cases.push_back(c);
  RlcFirmware no_ucode = r;
  no_ucode.ucode = ConstByteView();
  c = {"no microcode without the PSP", Chip::kVega10, good, RlcStatus::kBadFirmware};
  c.p.firmware = &no_ucode;
  c.p.psp_loaded = false;
  cases.push_back(c);
  for (const Case& k : cases) {
    Rig rig(k.chip);
    rig.gpu.bar.clear_log();
    const RlcResumeResult result = rig.rlc.resume(k.p);
    if (result.status != k.expected || rig.gpu.bar.write_count() != 0) printf("case: %s\n", k.what);
    CHECK(result.status == k.expected);
    CHECK_EQ(rig.gpu.bar.write_count(), 0);
  }
  // A broken list is fine where no list is loaded (Vega 10 only enables SRM).
  Rig vega10;
  RlcResumeParams p = good;
  p.firmware = &rb;
  CHECK(vega10.rlc.resume(p).status == RlcStatus::kOk);
}

void test_resume_vf_and_serdes() {
  // A VF: only the CSB address, through the RLC path.
  {
    FakeAmdGfx9Gpu gpu;
    drivertest::FakeDriverTime time;
    core::AmdCoreMmio mmio(gpu.bar, time);
    const Bases b = bases(Chip::kVega10);
    core::RlcgRegisters regs;
    CHECK(core::rlcg_registers(core::IpVersion{9, 0, 1, 0, 0}, ArrayView<const uint32_t>(b.gc, 2), &regs));
    const uint64_t scratch1 = 4ull * regs.scratch1;
    std::vector<uint32_t> through_rlc;
    gpu.bar.define(4ull * regs.spare_int).on_write([&](uint64_t) {
      through_rlc.push_back(static_cast<uint32_t>(gpu.bar.peek(scratch1) & 0xFFFFF));
      gpu.bar.poke(scratch1, gpu.bar.peek(scratch1) & ~0xFFFFFull);
    });
    core::AmdCoreRlcg rlcg(mmio, regs);
    AmdGfx9Gc gc(mmio, Chip::kVega10, b, &rlcg);
    AmdGfx9GfxPower power(gc);
    AmdGfx9Rlc rlc(gc, power);
    RlcResumeParams p;
    p.csb_address = 0x0000000100002000ull;
    p.csb_bytes = 3616;
    gpu.bar.clear_log();
    const RlcResumeResult result = rlc.resume(p);
    CHECK(result.status == RlcStatus::kOk);
    uint32_t hi = 0, lo = 0, length = 0;
    CHECK(gc.gc_word(gcr::kRlcCsibAddrHi, &hi) && gc.gc_word(gcr::kRlcCsibAddrLo, &lo) && gc.gc_word(gcr::kRlcCsibLength, &length));
    CHECK(through_rlc == std::vector<uint32_t>({hi, lo, length}));   // the three CSB writes, through the RLC path
    CHECK(gpu.bar.writes_to(gc_byte(gcr::kRlcCntl)).empty());
    CHECK(gpu.bar.writes_to(gc_byte(gcr::kRlcCgcgCglsCtrl)).empty());
    const std::vector<uint8_t> file = rlc_file(sample_rlc(), 1);
    CHECK(rlc.load_rlc_microcode(parsed(file)) == RlcStatus::kBadArgument);
    CHECK(rlc.load_save_restore_list(parsed(file)) == RlcStatus::kBadArgument);
  }
  // A busy serdes is reported, and the resume goes on.
  Rig rig;
  rig.gpu.set_serdes_busy(0, 0, 1);
  const std::vector<uint8_t> file = rlc_file(sample_rlc(), 1);
  const RlcFirmware r = parsed(file);
  RlcResumeParams p;
  p.config = small_config();
  p.csb_address = 0x1000;
  p.csb_bytes = 3616;
  p.firmware = &r;
  const RlcResumeResult result = rig.rlc.resume(p);
  CHECK(result.status == RlcStatus::kOk);
  CHECK(result.serdes_timeout);
  CHECK_EQ(rig.gpu.bar.peek(gc_byte(gcr::kRlcCntl)) & 1, 1);
}

}  // namespace

// 16, debug RLC microcode: with the option on, a debug build (RLC_GPM_GENERAL_6 = 0x108) gets its timers after the start; a release
// build, or the option off, gets no write to them.
void test_resume_debug_rlc() {
  const std::vector<uint8_t> file = rlc_file(sample_rlc(), 7);
  const RlcFirmware r = parsed(file);
  RlcResumeParams p;
  p.config = small_config();
  p.csb_address = 0x0000004500001000ull;
  p.csb_bytes = 3616;
  p.firmware = &r;
  p.psp_loaded = true;
  for (int c = 0; c < 3; ++c) {
    const bool option = c != 2;
    const bool debug_build = c != 1;
    Rig rig(Chip::kVega12);
    rig.gpu.bar.poke(gc_byte(gcr::kRlcGpmGeneral6), debug_build ? 0x108 : 0x107);
    rig.gpu.bar.clear_log();
    p.debug_rlc = option;
    const RlcResumeResult result = rig.rlc.resume(p);
    CHECK(result.status == RlcStatus::kOk);
    CHECK_EQ(result.debug_rlc_build, option && debug_build);
    if (option && debug_build) {
      CHECK(rig.gpu.bar.wrote_in_order({w(gcr::kRlcCntl, 1), w(gcr::kRlcGpmTimerInt3, 0x9C4), w(gcr::kRlcGpmGeneral12, 0x100)}));
    } else {
      CHECK(rig.gpu.bar.writes_to(gc_byte(gcr::kRlcGpmTimerInt3)).empty());
      CHECK(rig.gpu.bar.writes_to(gc_byte(gcr::kRlcGpmGeneral12)).empty());
    }
  }
}

int main() {
  test_parsers();
  test_plan();
  test_save_restore_writes();
  test_microcode();
  test_resume_vega12();
  test_resume_raven();
  test_resume_refusals();
  test_resume_vf_and_serdes();
  test_resume_debug_rlc();
  if (g_failed) {
    printf("AmdGfx9RlcTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("AmdGfx9RlcTest: all passed\n");
  return 0;
}
