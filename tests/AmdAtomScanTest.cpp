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

// Host test of AmdAtomScan, and the image scan tool of AtomBios.md section 19.
//
// Without arguments: the self test. Synthetic images whose tables use every instruction form (each operand type and alignment, MASK's
// immediate, SWITCH case lists, every jump, CTB_DS, the one-byte PCI/SYSIO selects, the opcodes with no defined length) are decoded and the
// counts compared with what the encoding of 8.5 gives by hand; control flow is followed (code after an unconditional jump is reached only
// through a target, data after EOT is not decoded, two paths into one instruction count it once); every path end is exercised; a table
// cut at every length and every bit flip of a table must decode without reading outside the image (ASan).
//
// With arguments: `AmdAtomScanTest <image>...` opens each file as an ATOM image (sysfs `rom`, a VFCT dump, a ROM collection), decodes
// every command table without executing it and prints, per image and summed over all of them, the counts section 19 asks for.
#include <stdio.h>
#include <memory>
#include <vector>
#include "FakeAmdAtomImage.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomScan.hpp"

using namespace hardware::amd_atom;
using namespace amdatomtest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kStopEot = 0, kStopInvalid = 1, kStopUndefined = 2, kStopOutside = 3, kStopJumpOutside = 4, kStopBadCase = 5;

struct Scanned {
  std::vector<uint8_t> bytes;
  AmdAtomImage image;
  std::unique_ptr<AmdAtomScanner> scanner = std::make_unique<AmdAtomScanner>();
  std::unique_ptr<AtomImageScan> scan = std::make_unique<AtomImageScan>();
  bool run(ImageBuilder& b) {
    bytes = b.build();
    if (image.open(ConstByteView(bytes.data(), bytes.size())) != AtomError::None) return false;
    return scanner->scan(image, scan.get()) == AtomError::None;
  }
};

void test_instruction_forms() {
  ImageBuilder b;
  // Table 0: straight-line code with each form; byte counts noted per instruction.
  std::vector<uint8_t> code = {
      kMove + kDReg, attr(kSImm), 0x10, 0x00, 1, 2, 3, 4,              // 8: REG dst (2), IMM dword (4)
      kMove + kDPs, attr(kSImm, 1), 0, 0x34, 0x12,                     // 5: PS dst, IMM word
      kMove + kDWs, attr(kSImm, 4), 0, 0x55,                           // 4: WS dst, IMM byte
      kAnd + kDFb, attr(kSId), 0, 0x08, 0x00,                          // 5: FB dst, ID src (2)
      kOr + kDPll, attr(kSPll, 4), 1, 2,                               // 4: PLL dst and src
      kAdd + kDMc, attr(kSMc, 0), 3, 4,                                // 4: MC dst and src
      kMask + kDReg, attr(kSImm, 1), 0x20, 0x00, 0xFF, 0x00, 0x01, 0x00,   // 8: REG, mask word, IMM word
      kShiftLeft + kDWs, attr(0, 4), 1, 3,                             // 4: WS dst, shift count
      kClear + kDPs, attr(0, 0), 2,                                    // 3
      kShl + kDReg, attr(kSImm, 4), 0x30, 0x00, 4,                     // 5
      kCompare + kDWs, attr(kSFb), 0, 1,                               // 4
      kTest + kDPll, attr(kSImm, 4), 1, 0x80,                          // 4
      kMul32Ps, attr(kSWs), 0, 1,                                      // 4
      kSetAtiPort, 0x00, 0x00,                                         // 3
      kSetRegBlock, 0x00, 0x01,                                        // 3
      kSetFbBase, attr(kSMc), 9,                                       // 3
      kSetPciPort,                                                     // 1
      kSetSysioPort,                                                   // 1
      kDelayMs, 1, kDelayUs, 2, kPostCard, 3, kDebug, 4, kSetDataBlock, 5, kCallTable, 1, kCallTable, 7, kCallTable, 200,   // 2 each
      kNop,                                                            // 1
      kCtbDs, 3, 0, 0xEE, 0xEE, 0xEE,                                  // 6 (3 data bytes)
      kEot,
      0xFF, 0xFF,                                                      // after EOT: never decoded
  };
  b.command(0, code, 4, 8, 1, 2);
  b.command(1, {kEot}, 0, 0, 2, 3);
  Scanned s;
  CHECK(s.run(b));
  const AtomScanCounts& c = s.scan->counts;
  CHECK(c.images == 1 && c.tables_present == 2 && c.tables_absent == command::kCount - 2 && c.tables_malformed == 0);
  CHECK(c.instructions == 29 + 1);
  CHECK(c.opcode[kMove + kDReg] == 1 && c.opcode[kMove + kDPs] == 1 && c.opcode[kEot] == 2 && c.opcode[kCallTable] == 3 && c.opcode[0xFF] == 0);
  CHECK(c.destination_space[bytecode::kReg] == 3 && c.destination_space[bytecode::kPs] == 3 && c.destination_space[bytecode::kWs] == 3 &&
        c.destination_space[bytecode::kFb] == 1 && c.destination_space[bytecode::kPll] == 2 && c.destination_space[bytecode::kMc] == 1);
  CHECK(c.source_space[bytecode::kImm] == 6 && c.source_space[bytecode::kId] == 1 && c.source_space[bytecode::kPll] == 1 &&
        c.source_space[bytecode::kMc] == 2 && c.source_space[bytecode::kFb] == 1 && c.source_space[bytecode::kWs] == 1);
  CHECK(c.pll_operands() == 3 && c.mc_operands() == 3 && c.pci_or_sysio_selects() == 2 && c.undefined_opcodes() == 0);
  CHECK(c.call_absent_table == 1 && c.call_out_of_range == 1 && c.ctb_ds_bytes == 3);
  CHECK(c.stops[kStopEot] == 2 && c.stops[kStopInvalid] == 0 && c.stops[kStopOutside] == 0);
  CHECK(c.undecoded_bytes == 2);
  const AtomScanTable& t0 = s.scan->command[0];
  CHECK(t0.error == AtomError::None && t0.frev == 1 && t0.crev == 2 && t0.ws_size == 4 && t0.ps_bytes == 8 && t0.size == 6 + code.size());
  CHECK(t0.uses_pll && t0.uses_mc && t0.uses_pci_or_sysio && t0.uses_ctb_ds && t0.first_undefined == 0 && t0.instructions == 29);
  CHECK(s.scan->command[1].frev == 2 && s.scan->command[1].crev == 3 && !s.scan->command[1].uses_pll);
  CHECK(s.scan->command[2].error == AtomError::TableMissing);
}

void test_control_flow() {
  ImageBuilder b;
  // 0x06: SWITCH on PS[0] (byte): case 1 -> 0x16, case 2 -> 0x19, end; 0x13: JUMP 0x1A; 0x16: JUMP_EQUAL 0x19 (falls through to it);
  // 0x19: NOP; 0x1A: EOT. Every path after the first falls into an instruction already decoded.
  std::vector<uint8_t> code = {
      kSwitch, attr(kSPs, 4), 0, 0x63, 1, 0x16, 0x00, 0x63, 2, 0x19, 0x00, 0x5A, 0x5A,   // 0x06-0x12
      kJump, 0x1A, 0x00,                                                                 // 0x13-0x15
      kJumpEqual, 0x19, 0x00,                                                            // 0x16-0x18
      kNop,                                                                              // 0x19
      kEot,                                                                              // 0x1A
  };
  b.command(0, code);
  Scanned s;
  CHECK(s.run(b));
  const AtomScanCounts& c = s.scan->counts;
  CHECK(c.instructions == 5 && c.opcode[kSwitch] == 1 && c.opcode[kJump] == 1 && c.opcode[kJumpEqual] == 1 && c.opcode[kNop] == 1 && c.opcode[kEot] == 1);
  CHECK(c.stops[kStopEot] == 1 && c.source_space[bytecode::kPs] == 1 && c.undecoded_bytes == 0);

  // Code after an unconditional jump is reached only through a target; an undefined opcode there would show if decoded.
  ImageBuilder b2;
  b2.command(0, {kJump, 0x0A, 0x00, kRepeat, kEot});
  Scanned s2;
  CHECK(s2.run(b2));
  CHECK(s2.scan->counts.undefined_opcodes() == 0 && s2.scan->counts.instructions == 2 && s2.scan->counts.undecoded_bytes == 1);
}

void test_path_ends() {
  struct Case {
    std::vector<uint8_t> code;
    uint32_t stop;
    uint64_t instructions;
  };
  const Case cases[] = {
      {{kNop, 0x00}, kStopInvalid, 1},                         // opcode 0
      {{kNop, 0x7F}, kStopInvalid, 1},                         // opcode 127
      {{kRepeat}, kStopUndefined, 0},
      {{kBeep}, kStopUndefined, 0},
      {{kSaveReg}, kStopUndefined, 0},
      {{kRestoreReg}, kStopUndefined, 0},
      {{kNop}, kStopOutside, 1},                               // runs off the end without EOT
      {{kMove + kDReg, attr(kSImm), 0x10, 0x00, 1, 2}, kStopOutside, 0},   // immediate cut by the table end
      {{kCtbDs, 0x10, 0x00, kEot}, kStopOutside, 0},           // CTB_DS longer than the table
      {{kJump, 0x00, 0x01}, kStopJumpOutside, 1},              // target past the table
      {{kJumpEqual, 0x02, 0x00, kEot}, kStopJumpOutside, 2},   // target inside the header
      {{kSwitch, attr(kSImm, 4), 1, 0x11, kEot}, kStopBadCase, 0},
      {{kSwitch, attr(kSImm, 4), 1, 0x63, 1}, kStopOutside, 0},
      {{kSwitch, attr(kSImm, 4), 1, 0x63, 1, 0x40, 0x00, 0x5A, 0x5A, kEot}, kStopJumpOutside, 2},
  };
  for (const Case& k : cases) {
    ImageBuilder b;
    b.command(0, k.code);
    Scanned s;
    CHECK(s.run(b));
    const AtomScanCounts& c = s.scan->counts;
    CHECK(c.stops[k.stop] == 1 && c.instructions == k.instructions);
    uint64_t total = 0;
    for (uint64_t v : c.stops) total += v;
    CHECK(total == 1 + (k.stop == kStopJumpOutside && k.code.back() == kEot ? 1 : 0));
    if (k.stop == kStopInvalid || k.stop == kStopUndefined) CHECK(s.scan->command[0].first_undefined != 0);
  }
  // The undefined-opcode shorthand counts each of the four.
  ImageBuilder b;
  b.command(0, {kRepeat});
  b.command(1, {kBeep});
  b.command(2, {kSaveReg});
  b.command(3, {kRestoreReg});
  Scanned s;
  CHECK(s.run(b) && s.scan->counts.undefined_opcodes() == 4 && s.scan->counts.stops[kStopUndefined] == 4);
  // A table no longer than its header: one OutsideTable stop.
  ImageBuilder e;
  e.command(0, {});
  Scanned se;
  CHECK(se.run(e) && se.scan->counts.stops[kStopOutside] == 1 && se.scan->counts.instructions == 0 && se.scan->counts.undecoded_bytes == 0);
}

void test_tables_and_data() {
  ImageBuilder b;
  b.command(0, {kEot});
  // A master entry pointing past the image: malformed, counted, not fatal.
  b.command(1, {kEot});
  // firmware_info 3.5 with its two reserved dwords.
  std::vector<uint8_t> fw(0x60, 0);
  put32(fw, 0x08 - 4, 0x11223344);
  put32(fw, 0x0C - 4, 0x55667788);
  b.data(data::kfirmwareinfo, fw, 3, 5);
  b.data(2, std::vector<uint8_t>(12, 0), 2, 1);
  put16(b.bytes(), ImageBuilder::kMasterCommand + 4 + 2 * 1, 0xFFF0);
  Scanned s;
  CHECK(s.run(b));
  CHECK(s.scan->counts.tables_present == 1 && s.scan->counts.tables_malformed == 1 && s.scan->command[1].error == AtomError::TableMalformed);
  CHECK(s.scan->has_firmware_info_35 && s.scan->firmware_info_35_word08 == 0x11223344 && s.scan->firmware_info_35_word0c == 0x55667788);
  CHECK(s.scan->data[data::kfirmwareinfo].frev == 3 && s.scan->data[data::kfirmwareinfo].crev == 5 && s.scan->data[2].size == 16 &&
        s.scan->data[2].frev == 2 && s.scan->data[3].error == AtomError::TableMissing && !s.scan->atomfirmware);
  // firmware_info 3.4 has no such words.
  ImageBuilder b4;
  b4.data(data::kfirmwareinfo, fw, 3, 4);
  Scanned s4;
  CHECK(s4.run(b4) && !s4.scan->has_firmware_info_35);
  // add() sums.
  AtomScanCounts sum;
  sum.add(s.scan->counts);
  sum.add(s4.scan->counts);
  CHECK(sum.images == 2 && sum.tables_present == 1 && sum.opcode[kEot] == 1);
  // A closed image.
  AmdAtomImage closed;
  auto scanner = std::make_unique<AmdAtomScanner>();
  CHECK(scanner->scan(closed, s.scan.get()) == AtomError::NotOpen);
}

void test_fuzz() {
  std::vector<uint8_t> code = {
      kSwitch, attr(kSPs, 1), 0, 0x63, 1, 0, 0x16, 0x00, 0x5A, 0x5A, kMask + kDReg, attr(kSImm, 0), 0x20, 0x00, 1, 2, 3, 4, 5, 6, 7, 8,
      kCtbDs, 2, 0, 9, 9, kJumpBelow, 0x06, 0x00, kCallTable, 0, kEot,
  };
  for (size_t len = 0; len <= code.size(); ++len) {
    ImageBuilder b;
    b.command(0, std::vector<uint8_t>(code.begin(), code.begin() + static_cast<long>(len)));
    Scanned s;
    CHECK(s.run(b));
    uint64_t stops = 0;
    for (uint64_t v : s.scan->counts.stops) stops += v;
    CHECK(stops >= 1);
  }
  for (size_t i = 0; i < code.size() * 8; ++i) {
    std::vector<uint8_t> flipped = code;
    flipped[i / 8] ^= static_cast<uint8_t>(1u << (i % 8));
    ImageBuilder b;
    b.command(0, flipped);
    Scanned s;
    CHECK(s.run(b));
    CHECK(s.scan->counts.instructions <= code.size());
  }
  // A table of maximum size filled with NOPs and back jumps: every offset decoded once, no overflow of the work list.
  std::vector<uint8_t> big;
  while (big.size() + 3 < 65535 - 6 - 1) {
    big.push_back(kJumpEqual);
    big.push_back(0x06);
    big.push_back(0x00);
  }
  big.push_back(kEot);
  ImageBuilder bb;
  bb.command(0, big);
  Scanned sb;
  CHECK(sb.run(bb) && sb.scan->counts.instructions == big.size() / 3 + 1 && sb.scan->counts.stops[kStopEot] == 1);
}

int scan_files(int argc, char** argv) {
  auto scanner = std::make_unique<AmdAtomScanner>();
  auto scan = std::make_unique<AtomImageScan>();
  AtomScanCounts total;
  int status = 0;
  for (int i = 1; i < argc; ++i) {
    FILE* f = fopen(argv[i], "rb");
    if (!f) {
      printf("%s: cannot open\n", argv[i]);
      status = 1;
      continue;
    }
    std::vector<uint8_t> bytes;
    uint8_t chunk[4096];
    size_t n = 0;
    while ((n = fread(chunk, 1, sizeof chunk, f)) > 0) bytes.insert(bytes.end(), chunk, chunk + n);
    fclose(f);
    AmdAtomImage image;
    const AtomError e = image.open(ConstByteView(bytes.data(), bytes.size()));
    if (e != AtomError::None || scanner->scan(image, scan.get()) != AtomError::None) {
      printf("%s: not an ATOM image (%s)\n", argv[i], atom_error_name(e));
      status = 1;
      continue;
    }
    const AtomScanCounts& c = scan->counts;
    total.add(c);
    printf("%s: %s, rom header %u.%u, %s\n", argv[i], image.strings().name, image.rom_header_frev(), image.rom_header_crev(),
           scan->atomfirmware ? "atomfirmware" : "legacy");
    printf("  tables %u present, %u malformed; %llu instructions; undefined %llu; pci/sysio %llu; pll %llu; mc %llu; ctb_ds %llu\n",
           c.tables_present, c.tables_malformed, static_cast<unsigned long long>(c.instructions),
           static_cast<unsigned long long>(c.undefined_opcodes()), static_cast<unsigned long long>(c.pci_or_sysio_selects()),
           static_cast<unsigned long long>(c.pll_operands()), static_cast<unsigned long long>(c.mc_operands()),
           static_cast<unsigned long long>(c.opcode[bytecode::kOpCtbDs]));
    for (uint32_t t = 0; t < command::kCount; ++t) {
      const AtomScanTable& st = scan->command[t];
      if (st.error == AtomError::TableMissing) continue;
      printf("  cmd %2u %-36s %u.%u size %5u ws %3u ps %3u instr %5u%s%s%s%s%s\n", t, command::kNames[t], st.frev, st.crev, st.size, st.ws_size,
             st.ps_bytes, st.instructions, st.error != AtomError::None ? " MALFORMED" : "", st.uses_pci_or_sysio ? " PCI/SYSIO" : "",
             st.uses_pll ? " PLL" : "", st.uses_mc ? " MC" : "", st.first_undefined ? " UNDEFINED-OPCODE" : "");
    }
    for (uint32_t t = 0; t < data::kCount; ++t) {
      const AtomScanDataTable& d = scan->data[t];
      if (d.error == AtomError::TableMissing) continue;
      printf("  data %2u %-36s %u.%u size %5u%s\n", t, data::kNames[t], d.frev, d.crev, d.size, d.error != AtomError::None ? " MALFORMED" : "");
    }
    if (scan->has_firmware_info_35) {
      printf("  firmware_info 3.5 bytes 0x08 0x%08x, 0x0C 0x%08x\n", scan->firmware_info_35_word08, scan->firmware_info_35_word0c);
    }
  }
  printf("total: %u images, %llu instructions\n", total.images, static_cast<unsigned long long>(total.instructions));
  for (uint32_t op = 0; op < 256; ++op) {
    if (total.opcode[op]) printf("  opcode %3u: %llu\n", op, static_cast<unsigned long long>(total.opcode[op]));
  }
  static const char* const kSpaces[] = {"REG", "PS", "WS", "FB", "ID", "IMM", "PLL", "MC"};
  for (uint32_t i = 0; i < bytecode::kOperandTypes; ++i) {
    printf("  space %-3s: source %llu, destination %llu\n", kSpaces[i], static_cast<unsigned long long>(total.source_space[i]),
           static_cast<unsigned long long>(total.destination_space[i]));
  }
  static const char* const kStops[] = {"eot", "invalid opcode", "undefined opcode", "outside table", "jump outside", "bad switch case"};
  for (uint32_t i = 0; i < kAtomScanStops; ++i) printf("  paths ending at %s: %llu\n", kStops[i], static_cast<unsigned long long>(total.stops[i]));
  printf("  calls of absent tables %llu, out of range %llu; undecoded bytes %llu\n", static_cast<unsigned long long>(total.call_absent_table),
         static_cast<unsigned long long>(total.call_out_of_range), static_cast<unsigned long long>(total.undecoded_bytes));
  return status;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc > 1) return scan_files(argc, argv);
  test_instruction_forms();
  test_control_flow();
  test_path_ends();
  test_tables_and_data();
  test_fuzz();
  if (g_failed) {
    printf("AmdAtomScanTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdAtomScanTest: all passed\n");
  return 0;
}
