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

// Host test of the Adreno CP firmware code (AdrenoCsFirmware) against docs/Hardware/Qualcomm/AdrenoCommandStream.md 8: the container, the version
// words, the acceptance rules of every image kind, the A8xx preemption-record table (with the sizes the document quotes from linux-firmware,
// truncation and bit flips), the upload-port sequences of A2xx-A4xx on a register model, the A3xx bootstrap and jump-table paths, the instruction-base
// registers of A5xx and later, and the qcom/ name lookup. The images are synthetic: only the dwords the rules read are meaningful.
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsFirmware.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::adreno_cs;
using drivertest::DmaArena;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

std::vector<uint8_t> bytes_of(const std::vector<uint32_t>& dwords) {
  std::vector<uint8_t> out(dwords.size() * 4);
  for (size_t i = 0; i < dwords.size(); ++i) {
    for (int b = 0; b < 4; ++b) out[i * 4 + b] = static_cast<uint8_t>(dwords[i] >> (8 * b));
  }
  return out;
}

ConstByteView view(const std::vector<uint8_t>& bytes) { return ConstByteView(bytes.data(), bytes.size()); }

// A file whose dword i (header = 0) is `fill(i)`.
std::vector<uint32_t> file(uint32_t dwords, uint32_t base = 0x1000) {
  std::vector<uint32_t> out(dwords);
  for (uint32_t i = 0; i < dwords; ++i) out[i] = base + i;
  return out;
}

void test_container() {
  FirmwareImage image;
  std::vector<uint8_t> raw;
  CHECK(!image.parse(view(raw)) && image.error() == ImageError::Empty);
  raw = bytes_of({0});
  CHECK(!image.parse(view(raw)) && image.error() == ImageError::Empty);   // header only
  raw = bytes_of({0, 1});
  raw.push_back(9);
  CHECK(!image.parse(view(raw)) && image.error() == ImageError::NotDwords);
  std::vector<uint8_t> huge(kMaxImageBytes + 4);
  CHECK(!image.parse(view(huge)) && image.error() == ImageError::TooLarge);
  raw = bytes_of({0xAAAAAAAA, 0x016ee207, 2, 3, 4, 0x330020});
  CHECK(image.parse(view(raw)) && image.file_dwords() == 6 && image.loaded_dwords() == 5 && image.loaded_bytes().size() == 20);
  CHECK(*image.loaded_dword(0) == 0x016ee207 && !image.loaded_dword(5) && !image.file_dword(6));
  CHECK(*pm4_version(image) == 0x016ee207 && *pfp_version(image) == 0x330020);
  CHECK(*ucode_version(image) == 0x016ee207);
  // Patched form: dword 1 bits 3:0 = 0xa: bits 11:0 from dword 3 bits 23:12.
  raw = bytes_of({0, 0x0123456a, 0, 0x00abc000});
  CHECK(image.parse(view(raw)) && *ucode_version(image) == 0x01234abc);
  raw = bytes_of({0, 0x0123456a, 0});
  CHECK(image.parse(view(raw)) && !ucode_version(image));
  raw = bytes_of({0, 1, 2, 3, 4});
  CHECK(image.parse(view(raw)) && !pfp_version(image));
}

void test_acceptance() {
  FirmwareImage image;
  // A5xx PFP: patched with CP_WHERE_AM_I, and not.
  std::vector<uint8_t> raw = bytes_of({0, 0x5a, 0, 0x01});
  CHECK(image.parse(view(raw)) && check_a5xx_pfp(image).ok() && check_a5xx_pfp(image).where_am_i);
  raw = bytes_of({0, 0x5a, 0, 0x00});
  CHECK(image.parse(view(raw)) && check_a5xx_pfp(image).ok() && !check_a5xx_pfp(image).where_am_i);
  raw = bytes_of({0, 0x5b, 0, 0x01});
  CHECK(image.parse(view(raw)) && !check_a5xx_pfp(image).where_am_i);
  raw = bytes_of({0, 0x5a});
  CHECK(image.parse(view(raw)) && !check_a5xx_pfp(image).where_am_i);   // too short for dword 2
  // a630: patched, or version >= 0x190; otherwise refused.
  raw = bytes_of({0, 0x0000a, 0, 0x1});
  CHECK(image.parse(view(raw)) && check_sqe(Generation::A6xx, "a630_sqe.fw", image).ok() && check_sqe(Generation::A6xx, "a630_sqe.fw", image).where_am_i);
  raw = bytes_of({0, 0x016ee190});
  CHECK(image.parse(view(raw)) && check_sqe(Generation::A6xx, "qcom/a630_sqe.fw", image).ok());
  raw = bytes_of({0, 0x0100018f, 0, 0});
  CHECK(image.parse(view(raw)) && !check_sqe(Generation::A6xx, "a630_sqe.fw", image).ok());
  // a650: >= 0x095.
  raw = bytes_of({0, 0x01000095});
  CHECK(image.parse(view(raw)) && check_sqe(Generation::A6xx, "a650_sqe.fw", image).ok());
  raw = bytes_of({0, 0x01000094});
  CHECK(image.parse(view(raw)) && !check_sqe(Generation::A6xx, "a650_sqe.fw", image).ok());
  // a660, a702, A7xx, A8xx: accepted; any other A6xx name refused.
  raw = bytes_of({0, 0x01000001});
  CHECK(image.parse(view(raw)) && check_sqe(Generation::A6xx, "a660_sqe.fw", image).ok());
  CHECK(check_sqe(Generation::A7xx, "a702_sqe.fw", image).ok() && check_sqe(Generation::A6xx, "a702_sqe.fw", image).ok());
  CHECK(check_sqe(Generation::A7xx, "a740_sqe.fw", image).ok() && check_sqe(Generation::A8xx, "gen80000_sqe.fw", image).ok());
  CHECK(!check_sqe(Generation::A6xx, "a615_sqe.fw", image).ok() && !check_sqe(Generation::A5xx, "a630_sqe.fw", image).ok());
  CHECK(classify_sqe(Generation::A6xx, "qcom/a650_sqe.fw") == SqeImage::A650 && classify_sqe(Generation::A6xx, "a640_sqe.fw") == SqeImage::OtherA6xx);
}

// A synthetic SQE image with a preemption table at loaded dword `at`.
std::vector<uint32_t> sqe_with_table(uint32_t at, uint32_t version, const std::vector<std::vector<uint32_t>>& entries, uint32_t per_gpu = 3) {
  std::vector<uint32_t> loaded(at, 0x11111111);
  loaded[5] = 0xFF000000u | kPreemptTableMagic;   // only bits 23:0 are the magic
  loaded[6] = 0xAB000000u | at;
  loaded.push_back(version);
  loaded.push_back((static_cast<uint32_t>(entries.size()) << 16) | per_gpu);
  loaded.push_back(0);
  loaded.push_back(0);
  for (const auto& e : entries) {
    for (uint32_t i = 0; i < per_gpu; ++i) loaded.push_back(i < e.size() ? e[i] : 0);
  }
  std::vector<uint32_t> out{0};
  out.insert(out.end(), loaded.begin(), loaded.end());
  return out;
}

uint32_t hw(uint32_t major, uint32_t minor) { return (major << 28) | (minor << 16); }

void test_preempt_table() {
  FirmwareImage image;
  // Version 0.1 (no GMEM added): 8.0 13536 KiB + AQE 16 KiB, 8.2 and 8.11 19708 KiB (8.2.2).
  std::vector<uint8_t> raw = bytes_of(sqe_with_table(0x40, 0x001, {{hw(8, 0), 13536, 16}, {hw(8, 2), 19708, 0}, {hw(8, 11), 19708, 0}}));
  CHECK(image.parse(view(raw)));
  PreemptTable table;
  CHECK(read_preempt_table(image, &table) == PreemptTableStatus::Found && table.count == 3 && table.version_minor == 1 && table.header_dword == 0x40);
  uint64_t record = 0, aqe = 0;
  CHECK(preempt_record_from_table(image, 8, 0, 1 << 20, &record, &aqe) == PreemptTableStatus::Found && record == 13536ull * 1024 && aqe == 16 * 1024);
  CHECK(preempt_record_from_table(image, 8, 11, 0, &record, &aqe) == PreemptTableStatus::Found && record == 19708ull * 1024 && aqe == 0);
  CHECK(preempt_record_from_table(image, 8, 3, 0, &record, &aqe) == PreemptTableStatus::NoEntry);
  // Version 0.2: GMEM added. Entries of 4 dwords (dwords_per_gpu honoured).
  raw = bytes_of(sqe_with_table(0x20, 0x002, {{hw(8, 8), 462, 0, 0xdead}, {hw(8, 0), 1248, 4, 0xbeef}}, 4));
  CHECK(image.parse(view(raw)));
  CHECK(preempt_record_from_table(image, 8, 0, 3u << 20, &record, &aqe) == PreemptTableStatus::Found && record == 1248ull * 1024 + (3u << 20) && aqe == 4096);
  CHECK(preempt_record_from_table(image, 8, 8, 0, &record, &aqe) == PreemptTableStatus::Found && record == 462ull * 1024);
  // No magic: no table (A6xx/A7xx images).
  raw = bytes_of(file(64));
  CHECK(image.parse(view(raw)) && read_preempt_table(image, &table) == PreemptTableStatus::NoTable);
  // Entries shorter than 3 dwords.
  raw = bytes_of(sqe_with_table(0x10, 1, {{hw(8, 0), 1}}, 2));
  CHECK(image.parse(view(raw)) && read_preempt_table(image, &table) == PreemptTableStatus::BadLayout);
  // Every truncation of a valid image: never a read past the end (ASan), and the full table only from the full length.
  const std::vector<uint8_t> full = bytes_of(sqe_with_table(0x10, 1, {{hw(8, 0), 100, 1}, {hw(8, 1), 200, 2}}));
  for (size_t length = 8; length <= full.size(); length += 4) {
    std::vector<uint8_t> cut(full.begin(), full.begin() + length);
    if (!image.parse(view(cut))) continue;
    const PreemptTableStatus status = read_preempt_table(image, &table);
    CHECK((status == PreemptTableStatus::Found) == (length == full.size()));
  }
  // Header offset past the end, count that would wrap.
  std::vector<uint32_t> bad = sqe_with_table(0x10, 1, {{hw(8, 0), 100, 1}});
  bad[7] = 0xFFFFFF;
  raw = bytes_of(bad);
  CHECK(image.parse(view(raw)) && read_preempt_table(image, &table) == PreemptTableStatus::Truncated);
  bad = sqe_with_table(0x10, 1, {{hw(8, 0), 100, 1}});
  bad[1 + 0x10 + 1] = 0xFFFFFFFF;
  raw = bytes_of(bad);
  CHECK(image.parse(view(raw)) && read_preempt_table(image, &table) == PreemptTableStatus::Truncated);
  // Every single-bit flip: any status, never a read outside the image.
  for (size_t bit = 0; bit < full.size() * 8; ++bit) {
    std::vector<uint8_t> flipped = full;
    flipped[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    CHECK(image.parse(view(flipped)));
    (void)preempt_record_from_table(image, 8, 1, 0, &record, &aqe);
  }
}

void test_upload_ports() {
  FirmwareImage pm4, pfp;
  const std::vector<uint8_t> pm4_raw = bytes_of(file(5, 0x100)), pfp_raw = bytes_of(file(7, 0x200));
  CHECK(pm4.parse(view(pm4_raw)) && pfp.parse(view(pfp_raw)));
  {
    RegisterModel regs("cp", 0x10000);
    CHECK(halt_me(regs, Generation::A3xx) == LoadError::None);
    CHECK(upload_through_ports(regs, Generation::A3xx, pm4, pfp) == LoadError::None);
    CHECK(start_me(regs, Generation::A3xx) == LoadError::None);
    std::vector<RegisterModel::Write> expected = {{0x1f6 * 4, kMeCntlHalt}, {0x1fc * 4, 0x0a000000}, {0x1f8 * 4, 0}};
    for (uint32_t i = 1; i < 5; ++i) expected.push_back({0x1fa * 4, 0x100 + i});
    expected.push_back({0x1c9 * 4, 0});
    for (uint32_t i = 1; i < 7; ++i) expected.push_back({0x1ca * 4, 0x200 + i});
    expected.push_back({0x1f6 * 4, 0});
    CHECK(regs.wrote_exactly(expected));
  }
  {
    RegisterModel regs("cp", 0x10000);
    CHECK(upload_through_ports(regs, Generation::A2xx, pm4, pfp) == LoadError::None);
    CHECK(regs.wrote_in_order({{0x1fc * 4, 0x02000000}, {0x1f8 * 4, 0}, {0x1fa * 4, 0x101}, {0xc0 * 4, 0}, {0xc1 * 4, 0x201}}));
  }
  {
    RegisterModel regs("cp", 0x10000);
    CHECK(upload_through_ports(regs, Generation::A4xx, pm4, pfp) == LoadError::None);
    CHECK(regs.writes_to(0x22e * 4).empty());   // no CP_DEBUG value known for A4xx
    CHECK(regs.wrote_in_order({{0x225 * 4, 0}, {0x227 * 4, 0x101}, {0x223 * 4, 0}, {0x224 * 4, 0x206}}));
    CHECK(upload_through_ports(regs, Generation::A5xx, pm4, pfp) == LoadError::NotInGeneration);
    CHECK(halt_me(regs, Generation::A6xx) == LoadError::NotInGeneration && start_me(regs, Generation::A5xx) == LoadError::NotInGeneration);
  }
}

void test_bootstrap(DmaArena& arena) {
  // PM4 of 0x8b0 file dwords, PFP of 0x210 file dwords with version 0x330020 in dword 5.
  std::vector<uint32_t> pm4_dwords = file(0x8b0, 0x400000), pfp_dwords = file(0x210, 0x500000);
  pfp_dwords[5] = 0x330020;
  const std::vector<uint8_t> pm4_raw = bytes_of(pm4_dwords), pfp_raw = bytes_of(pfp_dwords);
  FirmwareImage pm4, pfp;
  CHECK(pm4.parse(view(pm4_raw)) && pfp.parse(view(pfp_raw)));
  CHECK(bootstrap_usable(kA330Bootstrap, pm4, pfp));
  RegisterModel regs("cp", 0x10000);
  CHECK(upload_bootstrap_loaders(regs, kA330Bootstrap, pm4, pfp) == LoadError::None);
  std::vector<RegisterModel::Write> expected = {{0x1f8 * 4, 0}};
  for (uint32_t i = 1; i <= 6; ++i) expected.push_back({0x1fa * 4, pm4_dwords[i]});
  expected.push_back({0x1c9 * 4, 0});
  for (uint32_t i = 1; i <= 0x20; ++i) expected.push_back({0x1ca * 4, pfp_dwords[i]});
  expected.push_back({0x1c9 * 4, 0x200});
  expected.push_back({0x1ca * 4, 0x006f0005});
  expected.push_back({0x1f6 * 4, 0});
  CHECK(regs.wrote_exactly(expected));
  // The full-load packet.
  List<uint32_t> stream(arena);
  StreamWriter writer(Generation::A3xx, stream);
  CHECK(write_bootstrap_packet(writer, arena, kA330Bootstrap, pm4, pfp, false) == LoadError::None);
  const uint32_t pfp_n = 0x20f, pm4_n = 0x8af;
  CHECK(stream.count() == 1 + 4 + pfp_n + pm4_n && stream[0] == pkt3(op::kCpBootstrapUcode, 4 + pfp_n + pm4_n));
  CHECK(stream[1] == pfp_n && stream[2] == 0 && stream[3] == pm4_n && stream[4] == 0 && stream[5] == pfp_dwords[1] && stream[5 + pfp_n] == pm4_dwords[1] &&
        stream[stream.count() - 1] == pm4_dwords[0x8af]);
  // The jump-table packet: PFP from file index 0x201 (15 dwords) to 0x200, PM4 from 0x8ad (3 dwords) to 0x2e4.
  List<uint32_t> jt(arena);
  StreamWriter jt_writer(Generation::A3xx, jt);
  CHECK(write_bootstrap_packet(jt_writer, arena, kA330Bootstrap, pm4, pfp, true) == LoadError::None);
  CHECK(jt.count() == 1 + 4 + 15 + 3 && jt[1] == 15 && jt[2] == 0x200 && jt[3] == 3 && jt[4] == 0x2e4 && jt[5] == pfp_dwords[0x201] &&
        jt[20] == pm4_dwords[0x8ad]);
  // Warm start by MMIO.
  RegisterModel warm("cp", 0x10000);
  CHECK(upload_jump_tables(warm, kA330Bootstrap, pm4, pfp) == LoadError::None);
  CHECK(warm.writes_to(0x1fa * 4).size() == 3 && warm.writes_to(0x1ca * 4).size() == 15 && warm.writes_to(0x1f8 * 4)[0] == 0x2e4 &&
        warm.writes_to(0x1c9 * 4)[0] == 0x200);
  // Older PFP: fall back (nothing written, nothing appended).
  pfp_dwords[5] = 0x33001f;
  const std::vector<uint8_t> old_raw = bytes_of(pfp_dwords);
  FirmwareImage old_pfp;
  CHECK(old_pfp.parse(view(old_raw)) && !bootstrap_usable(kA330Bootstrap, pm4, old_pfp));
  RegisterModel none("cp", 0x10000);
  CHECK(upload_bootstrap_loaders(none, kA330Bootstrap, pm4, old_pfp) == LoadError::NotSupported && none.write_count() == 0);
  CHECK(write_bootstrap_packet(writer, arena, kA330Bootstrap, pm4, old_pfp, false) == LoadError::NotSupported);
  // An image too large for one type-3 packet.
  std::vector<uint32_t> big = file(0x4000, 0);
  const std::vector<uint8_t> big_raw = bytes_of(big);
  FirmwareImage big_pm4;
  CHECK(big_pm4.parse(view(big_raw)));
  const uint64_t before = stream.count();
  CHECK(write_bootstrap_packet(writer, arena, kA330Bootstrap, big_pm4, pfp, false) == LoadError::TooLarge && stream.count() == before);
  // Wrong generation, out of memory.
  List<uint32_t> a4(arena);
  StreamWriter a4_writer(Generation::A4xx, a4);
  CHECK(write_bootstrap_packet(a4_writer, arena, kA330Bootstrap, pm4, pfp, false) == LoadError::NotInGeneration);
  for (uint32_t n = 0; n < 3; ++n) {
    List<uint32_t> s(arena);
    StreamWriter w(Generation::A3xx, s);
    arena.fail_after(n);
    const LoadError e = write_bootstrap_packet(w, arena, kA330Bootstrap, pm4, pfp, true);
    arena.fail_after(UINT32_MAX);
    CHECK(e == LoadError::None || (e == LoadError::OutOfMemory && s.count() == 0));
  }
}

void test_gpu_memory(DmaArena& arena) {
  FirmwareImage sqe;
  const std::vector<uint8_t> raw = bytes_of(file(100, 0xabc00000));
  CHECK(sqe.parse(view(raw)));
  driver::DmaBuffer buffer;
  CHECK(copy_to_buffer(arena, sqe, buffer) == LoadError::None && buffer.size() >= 99 * 4);
  CHECK(memcmp(buffer.view().data(), raw.data() + 4, 99 * 4) == 0);
  arena.fail_after(0, true);
  driver::DmaBuffer failed;
  CHECK(copy_to_buffer(arena, sqe, failed) == LoadError::OutOfMemory);
  arena.fail_after(UINT32_MAX);
  // Instruction bases.
  RegisterModel a5("cp", 0x10000);
  CHECK(program_instruction_bases(a5, Generation::A5xx, 0x1'2345'6000ull, 0x1'0000'8000ull) == LoadError::None);
  CHECK(a5.wrote_exactly({{0x835 * 4, 0x00008000}, {0x836 * 4, 1}, {0x838 * 4, 0x23456000}, {0x839 * 4, 1}}));
  CHECK(program_instruction_bases(a5, Generation::A5xx, 0x1000, 0) == LoadError::BadImage);
  RegisterModel a6("cp", 0x10000);
  CHECK(program_instruction_bases(a6, Generation::A6xx, 0x2'0000'1000ull, 0) == LoadError::None);
  CHECK(a6.wrote_exactly({{0x830 * 4, 0x1000}, {0x831 * 4, 2}}));
  RegisterModel a8("cp", 0x10000);
  CHECK(program_instruction_bases(a8, Generation::A8xx, 0x3000, 0, 0x5'0000'4000ull) == LoadError::None);
  CHECK(a8.wrote_exactly({{0x816 * 4, 0x3000}, {0x817 * 4, 0}, {0x818 * 4, 0x4000}, {0x819 * 4, 5}}));
  RegisterModel a3("cp", 0x10000);
  CHECK(program_instruction_bases(a3, Generation::A3xx, 0x3000, 0) == LoadError::NotInGeneration);
  CHECK(program_instruction_bases(a3, Generation::A6xx, 0x3000, 0, 0x4000) == LoadError::NotInGeneration);   // A6xx has no AQE
  CHECK(a3.writes().empty());
  // A8xx with LPAC: AQE1 gets the same image; no APRIV register on A8xx.
  RegisterModel a8l("cp", 0x10000);
  CHECK(program_instruction_bases(a8l, Generation::A8xx, 0x3000, 0, 0x5'0000'4000ull, true) == LoadError::None);
  CHECK(a8l.wrote_exactly({{0x816 * 4, 0x3000}, {0x817 * 4, 0}, {0x818 * 4, 0x4000}, {0x819 * 4, 5}, {0x81a * 4, 0x4000}, {0x81b * 4, 5}}));
  // A750-class: A7xx offsets and CP_AQE_APRIV_CNTL bit 0 (other bits kept).
  RegisterModel a7("cp", 0x10000);
  a7.poke(0xb78 * 4, 0x10);
  CHECK(program_instruction_bases(a7, Generation::A7xx, 0x3000, 0, 0x6000, true) == LoadError::None);
  CHECK(a7.wrote_exactly({{cp_registers(Generation::A7xx).sqe_instr_base * 4ull, 0x3000},
                          {cp_registers(Generation::A7xx).sqe_instr_base * 4ull + 4, 0},
                          {0xb70 * 4, 0x6000}, {0xb71 * 4, 0}, {0xb72 * 4, 0x6000}, {0xb73 * 4, 0}, {0xb78 * 4, 0x11}}));
  RegisterModel a7n("cp", 0x10000);
  CHECK(program_instruction_bases(a7n, Generation::A7xx, 0x3000, 0, 0x6000) == LoadError::None && a7n.writes_to(0xb72 * 4).empty() &&
        a7n.writes_to(0xb78 * 4).size() == 1);
  // LPAC without an image, or on A5xx: refused before any write.
  RegisterModel bad("cp", 0x10000);
  CHECK(program_instruction_bases(bad, Generation::A8xx, 0x3000, 0, 0, true) == LoadError::BadImage);
  CHECK(program_instruction_bases(bad, Generation::A5xx, 0x3000, 0x2000, 0, true) == LoadError::BadImage);
  CHECK(bad.writes().empty());
}

struct FakeFirmware final : driver::IFirmwareSource {
  std::vector<std::pair<std::string, std::vector<uint8_t>>> files;
  std::vector<std::string> asked;
  bool read(StringView name, ByteBuffer& out) override {
    const std::string wanted(name.data(), name.size());
    asked.push_back(wanted);
    for (const auto& [n, data] : files) {
      if (n == wanted) {
        out.clear();
        return out.append(ConstByteView(data.data(), data.size()));
      }
    }
    return false;
  }
};

void test_lookup(DmaArena& arena) {
  FakeFirmware source;
  source.files.push_back({"a630_sqe.fw", {1, 2, 3, 4}});
  ByteBuffer out(arena);
  uint32_t used = 9;
  CHECK(read_firmware(source, "a630_sqe.fw", out, &used) && used == 1 && out.size() == 4);
  CHECK(source.asked.size() == 2 && source.asked[0] == "qcom/a630_sqe.fw" && source.asked[1] == "a630_sqe.fw");
  source.files.push_back({"qcom/a630_sqe.fw", {5, 6, 7, 8, 9, 10, 11, 12}});
  CHECK(read_firmware(source, "a630_sqe.fw", out, &used) && used == 0 && out.size() == 8);
  CHECK(!read_firmware(source, "a650_sqe.fw", out, &used));
}

}  // namespace

int main() {
  DmaArena arena;
  const uint64_t heap = arena.live_heap_allocations();
  const uint64_t device = arena.live_device_allocations();
  test_container();
  test_acceptance();
  test_preempt_table();
  test_upload_ports();
  test_bootstrap(arena);
  test_gpu_memory(arena);
  test_lookup(arena);
  CHECK(arena.live_heap_allocations() == heap && arena.live_device_allocations() == device);
  if (g_failed) {
    printf("AdrenoCsFirmwareTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoCsFirmwareTest: all passed\n");
  return 0;
}
