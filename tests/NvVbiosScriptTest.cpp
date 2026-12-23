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

// NvVbiosScript: the devinit init-script interpreter of docs/Hardware/Nvidia/VideoBios.InitOpcodes.md and VideoBios.DevinitSpec.md, run
// against tests/FakeNvVbiosBar0.hpp (BAR0 with the VGA register files) and a recording host for I2C and AUX. Each test assembles a script
// from the opcode layouts of the documents and checks the register writes one by one: the execute flag (conditions, NOT, RESUME, forced
// opcodes), SUB / SUB_DIRECT saving the flag, REPEAT, the address modifiers, the VGA, I2C and AUX opcodes, the data buffer, the
// XMEMSEL rows, the time-outs, the boot-script sequence and the IED script 0 run after a POST. Failure paths: unknown opcodes, opcodes a
// driver cannot carry out, a missing host, nesting and step limits, and every truncation and single-bit flip of a script area.
#include <stdio.h>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeNvVbiosBar0.hpp"
#include "FakeNvVbiosImage.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosScript.hpp"

using namespace hardware::nv_vbios;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;
using nvvbiostest::FakeBar0;
using nvvbiostest::VbiosBuilder;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kScriptTable = 0x200, kConditions = 0x240, kIoConditions = 0x280, kMacroIndex = 0x2a0, kMacros = 0x2c0,
                   kXlatTable = 0x300, kXlatData = 0x310, kIoFlagConditions = 0x380, kIoFlagData = 0x3a0, kScripts = 0x1000;
constexpr uint32_t kCrtc = 0x6013d4;   // CRTC of head 0 (NV50 and later: the PCIO block)
constexpr uint16_t kChipset = 0xe4;

// Records the I2C and AUX traffic; reads return `i2c_value` / `aux_value`.
class RecordingHost : public INvVbiosScriptHost {
 public:
  struct Transfer {
    uint8_t bus, address;
    std::vector<uint8_t> out;
    uint32_t in_bytes;
  };
  std::vector<Transfer> transfers;
  std::vector<std::pair<uint32_t, uint8_t>> aux_writes;
  std::vector<uint8_t> i2c_value{0x5a, 0xa5};
  uint8_t aux_value = 0x01;
  NvVbiosHostStatus i2c_status = NvVbiosHostStatus::Ok, aux_status = NvVbiosHostStatus::Ok, pmu_status = NvVbiosHostStatus::Ok;
  std::vector<uint32_t> mutexes;

  NvVbiosHostStatus i2c_transfer(uint8_t bus, uint8_t address, ConstByteView out, ByteView in) override {
    Transfer t{bus, address, {}, static_cast<uint32_t>(in.size())};
    for (uint8_t b : out) t.out.push_back(b);
    transfers.push_back(t);
    for (size_t i = 0; i < in.size(); ++i) in[i] = i < i2c_value.size() ? i2c_value[i] : 0;
    return i2c_status;
  }
  NvVbiosHostStatus aux_read(const NvVbiosDcbOutput&, uint32_t, uint8_t* value) override {
    *value = aux_value;
    return aux_status;
  }
  NvVbiosHostStatus aux_write(const NvVbiosDcbOutput&, uint32_t address, uint8_t value) override {
    aux_writes.push_back({address, value});
    return aux_status;
  }
  NvVbiosHostStatus pmu_obtain_mutex(uint32_t id) override {
    mutexes.push_back(id);
    return pmu_status;
  }
  NvVbiosHostStatus pmu_release_mutex(uint32_t id) override {
    mutexes.push_back(0x80000000u | id);
    return NvVbiosHostStatus::Ok;
  }
};

// Assembles a script at `at` from bytes and little-endian words.
class Asm {
 public:
  Asm(VbiosBuilder& b, uint32_t at) : b_(b), at_(at) {}
  Asm& u8(uint8_t v) { b_.u8(at_++, v); return *this; }
  Asm& u16(uint16_t v) { b_.u16(at_, v); at_ += 2; return *this; }
  Asm& u32(uint32_t v) { b_.u32(at_, v); at_ += 4; return *this; }
  uint32_t here() const { return at_; }

 private:
  VbiosBuilder& b_;
  uint32_t at_;
};

VbiosBuilder base_image() {
  VbiosBuilder b(0x4000);
  b.image(0, 0x20, 0x00, true);
  // Condition 0: 0x001000 & 0xff == 0x42. Condition 1: 0x001004 & 1 == 1.
  b.u32(kConditions + 0, 0x001000);
  b.u32(kConditions + 4, 0xff);
  b.u32(kConditions + 8, 0x42);
  b.u32(kConditions + 12, 0x001004);
  b.u32(kConditions + 16, 1);
  b.u32(kConditions + 20, 1);
  // IO condition 0: CR 0x20 & 0x0f == 0x05.
  b.u16(kIoConditions, 0x3d4);
  b.bytes(kIoConditions + 2, {0x20, 0x0f, 0x05});
  // IO flag condition 0: CR 0x21 & 0x03 selects a byte of kIoFlagData; flag & 0x80 == 0x80.
  b.u16(kIoFlagConditions, 0x3d4);
  b.bytes(kIoFlagConditions + 2, {0x21, 0x03, 0});
  b.u16(kIoFlagConditions + 5, kIoFlagData);
  b.bytes(kIoFlagConditions + 7, {0x80, 0x80});
  b.bytes(kIoFlagData, {0x00, 0x80, 0x00, 0x80});
  // Macro 1: entries 2 and 3 of the macro table.
  b.bytes(kMacroIndex + 2, {2, 2});
  b.u32(kMacros + 16, 0x002000);
  b.u32(kMacros + 20, 0x11111111);
  b.u32(kMacros + 24, 0x002004);
  b.u32(kMacros + 28, 0x22222222);
  // XLAT table 0 at kXlatData: value -> value * 3.
  b.u16(kXlatTable, kXlatData);
  for (uint32_t i = 0; i < 16; ++i) b.u8(kXlatData + i, static_cast<uint8_t>(i * 3));
  return b;
}

struct Rig {
  VbiosBuilder& b;
  NvVbiosRom rom;
  FakeBar0 bar0;
  FakeDriverTime time;
  NvVbiosVga vga{bar0, kChipset};
  NvVbiosInitTable init;
  NvVbiosMemoryToken memory;
  NvVbiosCcbTable ccb;
  RecordingHost host;
  NvVbiosScriptEnvironment env;

  explicit Rig(VbiosBuilder& builder) : b(builder) {
    CHECK(rom.open(b.view()) == NvVbiosRomStatus::Ok);
    init.source = NvVbiosInitTable::Source::BitI;
    init.length = 0x10;
    init.script_table = {true, kScriptTable};
    init.condition_table = {true, kConditions};
    init.io_condition_table = {true, kIoConditions};
    init.io_flag_condition_table = {true, kIoFlagConditions};
    init.macro_index_table = {true, kMacroIndex};
    init.macro_table = {true, kMacros};
    init.xlat_table = {true, kXlatTable};
    memory.version = 2;
    memory.length = 3;
    memory.ramcfg_count = 2;
    ccb.entry_count = 16;
    ccb.primary = 3;
    ccb.secondary = 4;
    env.rom = &rom;
    env.bar0 = &bar0;
    env.time = &time;
    env.vga = &vga;
    env.chipset = kChipset;
    env.bios_major = 0x80;
    env.init = &init;
    env.ccb = &ccb;
    env.memory = &memory;
    env.host = &host;
  }
  void reopen() { CHECK(rom.open(b.view()) == NvVbiosRomStatus::Ok); }
  NvVbiosScriptResult run(uint32_t at, const NvVbiosScriptTarget& target = {}) {
    NvVbiosScriptInterpreter interpreter(env);
    return interpreter.run(at, target);
  }
};

using W = RegisterModel::Write;

// --- Register opcodes --------------------------------------------------------------------------------------------------------------------

void test_register_opcodes() {
  VbiosBuilder b = base_image();
  Asm a(b, kScripts);
  a.u8(0x7a).u32(0x000200).u32(0x10);                         // ZM_REG to PMC_ENABLE keeps bit 0
  a.u8(0x7a).u32(0x003000).u32(0xdeadbeef);
  a.u8(0x6e).u32(0x003004).u32(0xffff0000).u32(0x00001234);   // NV_REG: (0xabcdef01 & mask) | value
  a.u8(0x58).u32(0x003010).u8(2).u32(7).u32(8);               // ZM_REG_SEQUENCE
  a.u8(0x47).u32(0x003020).u32(0x0000000f);                   // ANDN_REG
  a.u8(0x48).u32(0x003024).u32(0x00000f00);                   // OR_REG
  a.u8(0x77).u32(0x003028).u16(0xbeef);                       // ZM_REG16
  a.u8(0x97).u32(0x00302c).u32(0xffff0000).u32(0x00000010);   // ZM_MASK_ADD: the low half gets +0x10, the high half stays
  a.u8(0x90).u32(0x003030).u32(0x003034);                     // COPY_ZM_REG
  a.u8(0x91).u32(0x003038).u8(2).u32(1).u32(2);               // ZM_REG_GROUP: same register twice
  a.u8(0x5f).u32(0x003040).u8(4).u32(0xff).u32(0x01).u32(0x003044).u32(0xffffff00);   // COPY_NV_REG
  a.u8(0x6f).u8(1);                                           // MACRO 1
  a.u8(0x71);                                                 // DONE
  a.u8(0x7a).u32(0x003ffc).u32(1);                            // never reached
  Rig rig(b);
  rig.bar0.poke(0x003004, 0xabcdef01);
  rig.bar0.poke(0x003020, 0x000000ff);
  rig.bar0.poke(0x003024, 0x00000001);
  rig.bar0.poke(0x00302c, 0x1234fff8);
  rig.bar0.poke(0x003030, 0x55aa55aa);
  rig.bar0.poke(0x003040, 0x00000ab0);
  rig.bar0.poke(0x003044, 0x12345678);
  const NvVbiosScriptResult r = rig.run(kScripts);
  CHECK(r.ok() && r.opcodes == 13 && r.warnings == 0);
  CHECK(rig.bar0.wrote_exactly({{0x000200, 0x11},
                                {0x003000, 0xdeadbeef},
                                {0x003004, 0xabcd1234},
                                {0x003010, 7},
                                {0x003014, 8},
                                {0x003020, 0xf0},
                                {0x003024, 0xf01},
                                {0x003028, 0xbeef},
                                {0x00302c, 0x12340008},
                                {0x003034, 0x55aa55aa},
                                {0x003038, 1},
                                {0x003038, 2},
                                {0x003044, 0x123456aa},
                                {0x002000, 0x11111111},
                                {0x002004, 0x22222222}}));
}

// --- The execute flag --------------------------------------------------------------------------------------------------------------------

void test_conditions() {
  VbiosBuilder b = base_image();
  Asm a(b, kScripts);
  a.u8(0x75).u8(0);                                           // CONDITION 0: false (0x001000 reads 0x41)
  a.u8(0x7a).u32(0x003000).u32(1);                            //   skipped
  a.u8(0x38);                                                 // NOT: true again
  a.u8(0x7a).u32(0x003004).u32(2);                            //   written
  a.u8(0x75).u8(1);                                           // CONDITION 1: true, flag unchanged
  a.u8(0x7a).u32(0x003008).u32(3);                            //   written
  a.u8(0x73).u32(0x0000003c).u32(0x00000008);                 // STRAP_CONDITION: (strap 0x0c & 0x3c) != 0x08 -> false
  a.u8(0x7a).u32(0x00300c).u32(4);                            //   skipped
  a.u8(0x72);                                                 // RESUME
  a.u8(0x6d).u8(0x0f).u8(0x03);                               // RAM_CONDITION: PFB_BOOT 0x03 & 0x0f == 3 -> true
  a.u8(0x7a).u32(0x003010).u32(5);                            //   written
  a.u8(0xac).u32(0x001008).u32(0xf0).u32(0x10);               // NV_REG_CONDITION_DIRECT: 0x20 & 0xf0 != 0x10 -> false
  a.u8(0x2c).u32(0x001008).u8(0);                             // NV_REG_READ is forced while running: buffer[0] = 0x20
  a.u8(0x72);
  a.u8(0x21).u32(0x003014).u8(0);                             // ZM_NV_REG_UNCOUPLED from buffer[0]
  a.u8(0x76).u8(0);                                           // IO_CONDITION 0: CR20 = 0x35 & 0x0f == 5 -> true
  a.u8(0x39).u8(0);                                           // IO_FLAG_CONDITION 0: CR21 = 1 selects 0x80 -> true
  a.u8(0x7a).u32(0x003018).u32(6);
  a.u8(0x71);
  Rig rig(b);
  rig.bar0.poke(0x001000, 0x41);
  rig.bar0.poke(0x001004, 0x01);
  rig.bar0.poke(0x101000, 0x0c);
  rig.bar0.poke(0x100000, 0x03);
  rig.bar0.poke(0x001008, 0x20);
  rig.bar0.set_crtc(0x20, 0x35);
  rig.bar0.set_crtc(0x21, 0x01);
  const NvVbiosScriptResult r = rig.run(kScripts);
  CHECK(r.ok());
  CHECK(rig.bar0.wrote_exactly({{0x003004, 2}, {0x003008, 3}, {0x003010, 5}, {0x003014, 0x20}, {0x003018, 6}}));

  // The same script with condition 0 met and the IO condition failing.
  Rig rig2(b);
  rig2.bar0.poke(0x001000, 0x42);
  rig2.bar0.poke(0x001004, 0x00);   // condition 1 fails
  rig2.bar0.set_crtc(0x20, 0x34);
  CHECK(rig2.run(kScripts).ok());
  const std::vector<uint64_t> w = rig2.bar0.writes_to(0x003000);
  CHECK(w.size() == 1 && w[0] == 1);
  CHECK(rig2.bar0.writes_to(0x003008).empty() && rig2.bar0.writes_to(0x003018).empty());
}

void test_sub_and_flow() {
  VbiosBuilder b = base_image();
  // Script table: 0 -> kScripts + 0x100 (sets "skip" and writes nothing), 1 -> kScripts + 0x200.
  b.u16(kScriptTable, kScripts + 0x100);
  b.u16(kScriptTable + 2, kScripts + 0x200);
  Asm sub0(b, kScripts + 0x100);
  sub0.u8(0x75).u8(0).u8(0x7a).u32(0x004000).u32(1).u8(0x71);
  Asm sub1(b, kScripts + 0x200);
  sub1.u8(0x7a).u32(0x004004).u32(2).u8(0x71);
  Asm a(b, kScripts);
  a.u8(0x6b).u8(0);                                           // SUB 0: the flag it sets is restored afterwards
  a.u8(0x7a).u32(0x004008).u32(3);
  a.u8(0x5b).u16(kScripts + 0x200);                           // SUB_DIRECT
  a.u8(0x33).u8(3);                                           // REPEAT 3
  a.u8(0x97).u32(0x00400c).u32(0).u32(1);                     //   +1
  a.u8(0x36);                                                 // END_REPEAT
  a.u8(0x5c).u16(kScripts + 0x80);                            // JUMP
  a.u8(0x7a).u32(0x004010).u32(4);                            //   jumped over
  Asm tail(b, kScripts + 0x80);
  tail.u8(0x89).u8(5);                                        // JUMP_REL +5: past the next opcode (5 bytes)
  tail.u8(0x7a).u32(0x004014);                                //   (a truncated-looking ZM_REG that is never parsed... is 9 bytes)
  Rig rig(b);
  // JUMP_REL lands 2 + 5 bytes after itself; put a DONE there.
  b.u8(kScripts + 0x80 + 7, 0x71);
  rig.reopen();
  rig.bar0.poke(0x001000, 0x41);
  const NvVbiosScriptResult r = rig.run(kScripts);
  CHECK(r.ok());
  CHECK(rig.bar0.wrote_exactly({{0x004008, 3}, {0x004004, 2}, {0x00400c, 1}, {0x00400c, 2}, {0x00400c, 3}}));

  // REPEAT 0: the body runs once at the outer level, END_REPEAT there is ignored.
  VbiosBuilder c = base_image();
  Asm z(c, kScripts);
  z.u8(0x33).u8(0).u8(0x97).u32(0x00400c).u32(0).u32(1).u8(0x36).u8(0x71);
  Rig rz(c);
  CHECK(rz.run(kScripts).ok() && rz.bar0.writes_to(0x00400c).size() == 1);

  // SUB_DIRECT to itself: nesting stops at kMaxNesting.
  VbiosBuilder d = base_image();
  Asm loop(d, kScripts);
  loop.u8(0x5b).u16(kScripts);
  Rig rd(d);
  const NvVbiosScriptResult deep = rd.run(kScripts);
  CHECK(deep.status == NvVbiosScriptStatus::TooDeep && deep.offset == kScripts && deep.opcode == 0x5b);

  // JUMP to itself: the step limit.
  VbiosBuilder e = base_image();
  Asm spin(e, kScripts);
  spin.u8(0x5c).u16(kScripts);
  Rig re(e);
  CHECK(re.run(kScripts).status == NvVbiosScriptStatus::TooLong);

  // A skipped JUMP is not taken; a skipped SUB is not entered.
  VbiosBuilder f = base_image();
  f.u16(kScriptTable, kScripts + 0x100);
  Asm s1(f, kScripts + 0x100);
  s1.u8(0x7a).u32(0x004020).u32(1).u8(0x71);
  Asm s(f, kScripts);
  s.u8(0x75).u8(0).u8(0x6b).u8(0).u8(0x5c).u16(kScripts + 0x80).u8(0x72).u8(0x7a).u32(0x004024).u32(2).u8(0x71);
  Rig rf(f);
  rf.bar0.poke(0x001000, 0x41);
  CHECK(rf.run(kScripts).ok() && rf.bar0.wrote_exactly({{0x004024, 2}}));
}

// --- Address modifiers -------------------------------------------------------------------------------------------------------------------

void test_address_modifiers() {
  VbiosBuilder b = base_image();
  Asm a(b, kScripts);
  a.u8(0x7a).u32(0x80610000).u32(1);   // head
  a.u8(0x7a).u32(0x40610004).u32(2);   // OR
  a.u8(0x7a).u32(0x20610008).u32(3);   // link
  a.u8(0x7a).u32(0x0061000e).u32(4);   // low bits dropped
  a.u8(0x71);
  Rig rig(b);
  NvVbiosScriptTarget t;
  t.head = 1;
  t.or_index = 2;
  t.link = 2;
  NvVbiosScriptResult r = rig.run(kScripts, t);
  CHECK(r.ok() && r.warnings == 0);
  CHECK(rig.bar0.wrote_exactly({{0x610800, 1}, {0x611004, 2}, {0x610088, 3}, {0x61000c, 4}}));

  Rig none(b);
  r = none.run(kScripts);
  CHECK(r.ok() && (r.warnings & (kScriptWarnNoHead | kScriptWarnNoOr | kScriptWarnNoLink)) ==
                      (kScriptWarnNoHead | kScriptWarnNoOr | kScriptWarnNoLink));
  CHECK(none.bar0.wrote_exactly({{0x610000, 1}, {0x610004, 2}, {0x610008, 3}, {0x61000c, 4}}));

  // GT215: registers of a partition the chip does not have are not written.
  VbiosBuilder g = base_image();
  Asm p(g, kScripts);
  p.u8(0x7a).u32(0x100720).u32(1).u8(0x7a).u32(0x10073c).u32(2).u8(0x7a).u32(0x200000).u32(3).u8(0x71);
  Rig gt(g);
  gt.env.chipset = 0xa3;
  gt.bar0.poke(0x001540, 0x00070000);   // three partitions
  CHECK(gt.run(kScripts).ok());
  // 0x100720 / 4 & 7 = 0 (present); 0x10073c / 4 & 7 = 7 (absent).
  CHECK(gt.bar0.wrote_exactly({{0x100720, 1}, {0x200000, 3}}));

  // A register beyond 24 bits is flagged.
  VbiosBuilder s = base_image();
  Asm q(s, kScripts);
  q.u8(0x7a).u32(0x01000000).u32(1).u8(0x71);
  Rig rs(s);
  rs.env.chipset = 0x40;
  CHECK((rs.run(kScripts).warnings & kScriptWarnSuspiciousAddress) != 0);
}

// --- VGA ---------------------------------------------------------------------------------------------------------------------------------

void test_vga_opcodes() {
  VbiosBuilder b = base_image();
  Asm a(b, kScripts);
  a.u8(0x52).u8(0x30).u8(0xf0).u8(0x05);               // CR: (0xab & 0xf0) | 5
  a.u8(0x53).u8(0x31).u8(0x77);                        // ZM_CR
  a.u8(0x54).u8(2).u8(0x32).u8(0x01).u8(0x33).u8(0x02);   // ZM_CR_GROUP
  a.u8(0x78).u16(0x3c4).u8(0x01).u8(0x0f).u8(0x20);    // INDEX_IO on the sequencer
  a.u8(0x62).u16(0x3d4).u8(0x34).u8(0x99);             // ZM_INDEX_IO
  a.u8(0x83).u8(0x30).u8(0x01);                        // RESETBITS_CRTC
  a.u8(0x84).u8(0x31).u8(0x80);                        // SETBITS_CRTC
  a.u8(0x51).u8(0x40).u8(0x41).u8(0x10).u8(2).u8(0xaa).u8(0xbb);   // CR_INDEX_ADDRESS_LATCHED
  a.u8(0x37).u32(0x001000).u8(0x04).u8(0x0f).u16(0x3d4).u8(0x35).u8(0xf0);   // COPY: (0x1230 >> 4) & 0x0f into CR35 low nibble
  a.u8(0x71);
  Rig rig(b);
  rig.bar0.set_crtc(0x30, 0xab);
  rig.bar0.set_crtc(0x40, 0x5e);
  rig.bar0.set_crtc(0x35, 0x90);
  rig.bar0.reg(0x6013c4, 0x01) = 0x13;
  rig.bar0.poke(0x001000, 0x1230);
  CHECK(rig.run(kScripts).ok());
  CHECK(rig.bar0.crtc(0x30) == 0xa4 && rig.bar0.crtc(0x31) == 0xf7 && rig.bar0.crtc(0x32) == 1 && rig.bar0.crtc(0x33) == 2);
  CHECK(rig.bar0.reg(0x6013c4, 0x01) == 0x23 && rig.bar0.crtc(0x34) == 0x99 && rig.bar0.crtc(0x35) == 0x93);
  CHECK(rig.bar0.crtc(0x40) == 0x5e && rig.bar0.crtc(0x41) == 0xbb);
  const auto cr = rig.bar0.writes_to_block(kCrtc);
  // CR_INDEX_ADDRESS_LATCHED: 0x10, 0xaa, 0x11, 0xbb, then CR40 back to 0x5e.
  using Pair = std::pair<uint8_t, uint8_t>;
  const std::vector<Pair> wanted = {{0x40, 0x10}, {0x41, 0xaa}, {0x40, 0x11}, {0x41, 0xbb}, {0x40, 0x5e}};
  bool latched = false;
  for (size_t i = 0; i + wanted.size() <= cr.size(); ++i) latched |= std::vector<Pair>(cr.begin() + i, cr.begin() + i + 5) == wanted;
  CHECK(latched);

  // Monochrome: with misc bit 0 clear a CR opcode goes to 0x3b4.
  Rig mono(b);
  mono.bar0.misc = 0x00;
  CHECK(mono.run(kScripts).ok() && mono.bar0.reg(0x6013b4, 0x31) == 0xf7 && mono.bar0.crtc(0x31) == 0);

  // Before NV50 a CR44 write of 3 moves the script to head 1.
  VbiosBuilder h = base_image();
  Asm o(h, kScripts);
  o.u8(0x53).u8(0x44).u8(0x03).u8(0x53).u8(0x31).u8(0x66).u8(0x53).u8(0x44).u8(0x00).u8(0x53).u8(0x32).u8(0x67).u8(0x71);
  Rig nv40(h);
  nv40.env.chipset = 0x40;
  NvVbiosVga vga40(nv40.bar0, 0x40);
  nv40.env.vga = &vga40;
  CHECK(nv40.run(kScripts).ok());
  CHECK(nv40.bar0.crtc(0x31, 1) == 0x66 && nv40.bar0.crtc(0x31, 0) == 0 && nv40.bar0.crtc(0x32, 0) == 0x67);
}

// --- I2C and AUX -------------------------------------------------------------------------------------------------------------------------

void test_i2c() {
  VbiosBuilder b = base_image();
  Asm a(b, kScripts);
  a.u8(0x4e).u8(0x05).u8(0xa0).u8(2).u8(0x10).u8(0x20);   // ZM_I2C on bus 5, 8-bit address 0xa0 -> 0x50
  a.u8(0x4d).u8(0x80).u8(0x42).u8(1).u8(0x07).u8(0x08);   // ZM_I2C_BYTE on the primary bus (3)
  a.u8(0x4c).u8(0x81).u8(0x42).u8(1).u8(0x09).u8(0xf0).u8(0x03);   // I2C_BYTE on the secondary bus (4): (0x5a & 0xf0) | 3
  a.u8(0x5e).u8(0x05).u8(0xa0).u8(0x11).u8(0xff).u8(0x5a);   // I2C_IF: 0x5a == 0x5a -> stays true
  a.u8(0x9a).u8(0x05).u8(0xa0).u8(0x12).u8(0x34).u8(0xff).u8(0x00);   // I2C_LONG_IF: 0x5a != 0 -> false
  a.u8(0x7a).u32(0x003000).u32(1);                          //   skipped
  a.u8(0x4e).u8(0x05).u8(0xa0).u8(1).u8(0x55);              //   skipped: no traffic
  a.u8(0x72);
  a.u8(0xb4).u8(0x05).u8(0xa0).u8(0x13).u16(0xffff).u16(0x5aa5);   // I2C_WORD_CONDITION: high byte first -> 0x5aa5, true
  a.u8(0xb3).u8(0x05).u8(0xa0).u8(1).u8(0x14).u16(0x1234);   // ZM_ALTERNATING16_I2CREG: {0x14, 0x12, 0x34}
  a.u8(0x7a).u32(0x003004).u32(2);
  a.u8(0x71);
  Rig rig(b);
  CHECK(rig.run(kScripts).ok());
  const std::vector<RecordingHost::Transfer>& t = rig.host.transfers;
  CHECK(t.size() == 8);
  if (t.size() == 8) {
    CHECK(t[0].bus == 5 && t[0].address == 0x50 && t[0].out == std::vector<uint8_t>({0x10, 0x20}) && t[0].in_bytes == 0);
    CHECK(t[1].bus == 3 && t[1].address == 0x21 && t[1].out == std::vector<uint8_t>({0x07, 0x08}));
    CHECK(t[2].bus == 4 && t[2].out == std::vector<uint8_t>({0x09}) && t[2].in_bytes == 1);
    CHECK(t[3].bus == 4 && t[3].out == std::vector<uint8_t>({0x09, 0x53}));
    CHECK(t[4].out == std::vector<uint8_t>({0x11}) && t[4].in_bytes == 1);
    CHECK(t[5].out == std::vector<uint8_t>({0x34, 0x12}) && t[5].in_bytes == 1);
    CHECK(t[6].out == std::vector<uint8_t>({0x13}) && t[6].in_bytes == 2);
    CHECK(t[7].out == std::vector<uint8_t>({0x14, 0x12, 0x34}));
  }
  CHECK(rig.bar0.wrote_exactly({{0x003004, 2}}));

  // A NACK on I2C_IF sets "skip"; a NACK on a plain write is ignored.
  Rig nack(b);
  nack.host.i2c_status = NvVbiosHostStatus::Failed;
  // I2C_IF sets "skip"; after RESUME the failed I2C_WORD_CONDITION sets it again, so nothing is written.
  CHECK(nack.run(kScripts).ok() && nack.bar0.write_count() == 0);

  // Without a host the first I2C opcode stops the script.
  Rig nohost(b);
  nohost.env.host = nullptr;
  const NvVbiosScriptResult r = nohost.run(kScripts);
  CHECK(r.status == NvVbiosScriptStatus::Unsupported && r.offset == kScripts && r.opcode == 0x4e);

  // Bus 0xfe without an output: nothing sent, a warning; an index of 0x90 is a bad operand.
  VbiosBuilder c = base_image();
  Asm o(c, kScripts);
  o.u8(0x4e).u8(0xfe).u8(0xa0).u8(1).u8(0x01).u8(0x71);
  Rig fe(c);
  const NvVbiosScriptResult rf = fe.run(kScripts);
  CHECK(rf.ok() && (rf.warnings & kScriptWarnNoOutput) && fe.host.transfers.empty());
  c.u8(kScripts + 1, 0x90);
  fe.reopen();
  CHECK(fe.run(kScripts).status == NvVbiosScriptStatus::BadOperand);

  // With an output, 0xfe is the output's bus and 0xff its default (upper -> secondary).
  NvVbiosDcbOutput out;
  out.i2c_index = 7;
  out.i2c_upper_default = true;
  NvVbiosScriptTarget target;
  target.output = &out;
  c.u8(kScripts + 1, 0xfe);
  fe.reopen();
  CHECK(fe.run(kScripts, target).ok() && fe.host.transfers.size() == 1 && fe.host.transfers[0].bus == 7);
  c.u8(kScripts + 1, 0xff);
  fe.reopen();
  CHECK(fe.run(kScripts, target).ok() && fe.host.transfers.size() == 2 && fe.host.transfers[1].bus == 4);
}

void test_aux_and_pmu() {
  VbiosBuilder b = base_image();
  Asm a(b, kScripts);
  a.u8(0x99).u32(0x000600).u8(2).u8(0x01).u8(0x02);              // ZM_AUXCH: two bytes to 0x600
  a.u8(0x98).u32(0x000601).u8(1).u8(0xf0).u8(0x04);              // AUXCH: (0x01 & 0xf0) | 4
  a.u8(0xa7).u32(0x000602).u8(0x01).u8(0x01);                    // DPCD_CONDITION: 1 & 1 == 1 -> true
  a.u8(0x7a).u32(0x003000).u32(1);
  a.u8(0xa6).u32(0x000603).u8(0x02).u8(0x02).u8(5);             // POLL_DPCD_REG: never met, 5 ms
  a.u8(0x7a).u32(0x003004).u32(2);                               //   skipped
  a.u8(0x72);
  a.u8(0x9b).u32(0x00000003);                                    // OBTAIN_HW_MUTEX 3
  a.u8(0x9c).u32(0x00000003);                                    // RELEASE_HW_MUTEX 3
  a.u8(0x71);
  Rig rig(b);
  NvVbiosDcbOutput out;
  NvVbiosScriptTarget t;
  t.output = &out;
  const NvVbiosScriptResult r = rig.run(kScripts, t);
  CHECK(r.ok());
  CHECK(rig.host.aux_writes == std::vector<std::pair<uint32_t, uint8_t>>({{0x600, 1}, {0x600, 2}, {0x601, 4}}));
  CHECK(rig.bar0.wrote_exactly({{0x003000, 1}}));
  CHECK(rig.time.total_delay_us() >= 5000 && rig.time.total_delay_us() < 5200);
  CHECK(rig.host.mutexes == std::vector<uint32_t>({3, 0x80000003u}));

  // Without an output the AUX opcodes do nothing and say so.
  Rig none(b);
  const NvVbiosScriptResult rn = none.run(kScripts);
  CHECK(rn.ok() && (rn.warnings & kScriptWarnNoOutput) && none.host.aux_writes.empty());
}

// --- Data buffer -------------------------------------------------------------------------------------------------------------------------

void test_buffer() {
  VbiosBuilder b = base_image();
  Asm a(b, kScripts);
  a.u8(0x2c).u32(0x001000).u8(4);                 // NV_REG_READ into buf32 at 4
  a.u8(0x7b).u32(0xffff00ff).u8(4);               // AND
  a.u8(0x7c).u32(0x00000100).u8(4);               // OR
  a.u8(0x7d).u32(0x80000000).u8(4);               // XOR
  a.u8(0x7e).u8(0xfc).u8(4);                      // SHIFT left by 4
  a.u8(0x21).u32(0x003000).u8(4);                 // ZM_NV_REG_UNCOUPLED
  a.u8(0x80).u8(0x0f).u8(0);                      // OR_BYTE buffer[0] |= 0x0f
  a.u8(0x82).u8(0x01).u8(0);                      // SHIFT_BYTE right by 1 -> 0x07
  a.u8(0x26).u8(0x50).u8(0);                      // ZM_CRTC_UNCOUPLED: CR50 = 0x07
  a.u8(0x1b).u8(0x60).u8(2);                      // CRTC_READ_SPAN_STREAM: CR60, CR61 into the stream (bits 0 - 15)
  a.u8(0x1c).u8(0xf0);                            // SKIP_STREAM -16
  a.u8(0x16).u8(0x62);                            // ZM_CRTC_STREAM: CR62 = CR60's value
  a.u8(0x14).u8(0x63).u8(0xf0);                   // CRTC_STREAM: keeps the high nibble, takes 4 bits (CR61 low nibble)
  a.u8(0x71);
  Rig rig(b);
  rig.bar0.poke(0x001000, 0x12345678);
  rig.bar0.set_crtc(0x60, 0xc3);
  rig.bar0.set_crtc(0x61, 0x5a);
  rig.bar0.set_crtc(0x63, 0x90);
  CHECK(rig.run(kScripts).ok());
  // ((0x12345678 & 0xffff00ff) | 0x100) ^ 0x80000000 = 0x92340178, << 4 = 0x23401780.
  CHECK(rig.bar0.wrote_exactly({{0x003000, 0x23401780}}));
  CHECK(rig.bar0.crtc(0x50) == 0x07 && rig.bar0.crtc(0x62) == 0xc3 && rig.bar0.crtc(0x63) == 0x9a);

  // Out of the 256-byte buffer.
  VbiosBuilder c = base_image();
  Asm o(c, kScripts);
  o.u8(0x2c).u32(0x001000).u8(0xfd).u8(0x71);
  Rig over(c);
  CHECK(over.run(kScripts).status == NvVbiosScriptStatus::BadOperand);
  c.u8(kScripts, 0x1c);
  c.u8(kScripts + 1, 0x80);   // SKIP_STREAM -128 from bit 0
  over.reopen();
  CHECK(over.run(kScripts).status == NvVbiosScriptStatus::BadOperand);
}

// --- Tables: XMEMSEL, XLAT, RESTRICT -----------------------------------------------------------------------------------------------------

void test_tables() {
  VbiosBuilder b = base_image();
  Asm a(b, kScripts);
  // RAM_RESTRICT_ZM_REG_GROUP: 2 rows of 2 configurations, register +8 per row; configuration 1 from the strap.
  a.u8(0x8f).u32(0x005000).u8(8).u8(2).u32(0xa0).u32(0xa1).u32(0xb0).u32(0xb1);
  // XMEMSEL_SCREEN_ZM_NV_REG: screen bit 1 set -> value 1.
  a.u8(0x85).u32(0x005100).u8(0x02).u32(0xc0).u32(0xc1);
  // XMEMSEL_SCREEN_NV_REG with screen bit 1 clear: no write.
  a.u8(0x86).u32(0x005104).u32(0).u8(0x01).u32(0xd0).u32(0xd1);
  // XLAT: (0x1050 >> 4) & 0x0f = 5 -> table 0 gives 15, << 8, into 0x005200 & 0xffff00ff.
  a.u8(0x96).u32(0x001000).u8(4).u8(0x0f).u8(0).u32(0x005200).u32(0xffff00ff).u8(8);
  // RESTRICT_PROG: (0x001004 & 3) >> 0 = 2 selects the third value.
  a.u8(0x31).u32(0x001004).u32(3).u8(0).u8(3).u32(0x005300).u32(0x10).u32(0x20).u32(0x30);
  // IO_RESTRICT_PROG: CR70 & 0x0c >> 2 = 1.
  a.u8(0x32).u16(0x3d4).u8(0x70).u8(0x0c).u8(2).u8(2).u32(0x005304).u32(0x40).u32(0x50);
  // IO_RESTRICT_PROG with a selector past the values: a warning, no write.
  a.u8(0x32).u16(0x3d4).u8(0x71).u8(0xff).u8(0).u8(1).u32(0x005308).u32(0x60);
  a.u8(0x71);
  Rig rig(b);
  rig.bar0.poke(0x101000, 1u << 2);
  rig.bar0.poke(0x001000, 0x1050);
  rig.bar0.poke(0x001004, 0x2);
  rig.bar0.poke(0x005200, 0x12345678);
  rig.bar0.set_crtc(0x70, 0x04);
  rig.bar0.set_crtc(0x71, 0x09);
  const NvVbiosScriptResult r = rig.run(kScripts);
  CHECK(r.ok() && (r.warnings & kScriptWarnSelectorRange));
  CHECK(rig.bar0.wrote_exactly({{0x005000, 0xa1}, {0x005008, 0xb1}, {0x005100, 0xc1}, {0x005200, 0x12340f78}, {0x005300, 0x30},
                                {0x005304, 0x50}}));
  // The strap was read once (cached from BIOS 0x70).
  CHECK(rig.bar0.read_count(0x101000) == 1);

  // Configuration index past the row: bad operand. Without 'M' the XMEMSEL length is unknown.
  Rig wide(b);
  wide.bar0.poke(0x101000, 5u << 2);
  CHECK(wide.run(kScripts).status == NvVbiosScriptStatus::BadOperand);
  Rig nom(b);
  nom.env.memory = nullptr;
  const NvVbiosScriptResult rn = nom.run(kScripts);
  CHECK(rn.status == NvVbiosScriptStatus::BadOperand && rn.opcode == 0x8f);

  // XLAT with no table pointer.
  VbiosBuilder c = base_image();
  c.u16(kXlatTable, 0);
  Asm x(c, kScripts);
  x.u8(0x96).u32(0x001000).u8(0).u8(0x0f).u8(0).u32(0x005200).u32(0).u8(0).u8(0x71);
  Rig rx(c);
  CHECK(rx.run(kScripts).status == NvVbiosScriptStatus::BadOperand);
}

// --- Time --------------------------------------------------------------------------------------------------------------------------------

void test_time() {
  VbiosBuilder b = base_image();
  Asm a(b, kScripts);
  a.u8(0x74).u16(50);              // TIME 50 us
  a.u8(0x57).u16(3);               // LTIME 3 ms
  a.u8(0x56).u8(0).u8(2);          // CONDITION_TIME: condition 0 never met, 200 ms
  a.u8(0x7a).u32(0x003000).u32(1); //   skipped
  a.u8(0x74).u16(1000);            //   skipped: no delay
  a.u8(0x72);
  a.u8(0x71);
  Rig rig(b);
  CHECK(rig.run(kScripts).ok() && rig.bar0.write_count() == 0);
  const uint64_t total = rig.time.total_delay_us();
  CHECK(total >= 50 + 3000 + 200000 && total < 50 + 3000 + 202000);

  // Met after 30 ms: the wait ends then.
  Rig met(b);
  met.time.at(3050 + 30000, [&met] { met.bar0.poke(0x001000, 0x42); });
  CHECK(met.run(kScripts).ok());
  CHECK(met.time.total_delay_us() < 3050 + 32000 && met.bar0.wrote_exactly({{0x003000, 1}}));
}

// --- Failures and the opcodes a driver cannot carry out ----------------------------------------------------------------------------------

void test_failures() {
  // An opcode the specification does not define.
  VbiosBuilder b = base_image();
  b.bytes(kScripts, {0x72, 0x00});
  Rig rig(b);
  NvVbiosScriptResult r = rig.run(kScripts);
  CHECK(r.status == NvVbiosScriptStatus::UnknownOpcode && r.offset == kScripts + 1 && r.opcode == 0x00);
  CHECK(std::string(script_status_name(r.status)) == "unknown opcode");

  // FUNCTION (0x35) stops a running script but is walked over when skipped or parsed.
  VbiosBuilder c = base_image();
  Asm a(c, kScripts);
  a.u8(0x35).u8(1).u8(0x71);
  Rig f(c);
  r = f.run(kScripts);
  CHECK(r.status == NvVbiosScriptStatus::Unsupported && r.opcode == 0x35);
  NvVbiosScriptInterpreter parser(f.env);
  CHECK(parser.parse(kScripts).ok());
  VbiosBuilder d = base_image();
  Asm s(d, kScripts);
  s.u8(0x75).u8(0).u8(0x35).u8(1).u8(0x92).u8(0xaa).u8(0).u8(0).u8(0).u8(0x71);
  Rig skipped(d);
  r = skipped.run(kScripts);
  CHECK(r.ok() && r.skipped_reserved == 0);

  // SPREAD and VDT are skipped and counted when they would act.
  VbiosBuilder e = base_image();
  Asm sp(e, kScripts);
  sp.u8(0x92).u8(0xaa).u8(0).u8(0).u8(0).u8(0x71);
  Rig rs(e);
  CHECK(rs.run(kScripts).skipped_reserved == 2);

  // A script that runs off the end of the image.
  VbiosBuilder t = base_image();
  const uint32_t end = static_cast<uint32_t>(t.view().size());
  t.bytes(end - 4, {0x7a, 0x00, 0x30, 0x00});
  Rig rt(t);
  r = rt.run(end - 4);
  CHECK(r.status == NvVbiosScriptStatus::Truncated && r.offset == end - 4);

  // A missing condition table.
  VbiosBuilder g = base_image();
  g.bytes(kScripts, {0x75, 0x00, 0x71});
  Rig rg(g);
  rg.init.condition_table = {};
  CHECK(rg.run(kScripts).status == NvVbiosScriptStatus::BadOperand);

  // Parse-only: every opcode is walked, nothing touches the hardware.
  VbiosBuilder p = base_image();
  Asm q(p, kScripts);
  q.u8(0x7a).u32(0x003000).u32(1).u8(0x52).u8(0x30).u8(0).u8(1).u8(0x4e).u8(5).u8(0xa0).u8(1).u8(0).u8(0x57).u16(10).u8(0x71);
  Rig rp(p);
  NvVbiosScriptInterpreter pi(rp.env);
  r = pi.parse(kScripts);
  CHECK(r.ok() && r.opcodes == 5 && rp.bar0.write_count() == 0 && rp.bar0.vga_writes.empty() && rp.host.transfers.empty() &&
        rp.time.total_delay_us() == 0);

  // Missing environment parts.
  NvVbiosScriptEnvironment empty;
  NvVbiosScriptInterpreter bare(empty);
  CHECK(bare.run(kScripts).status == NvVbiosScriptStatus::Unsupported);
}

// --- Opcode lengths of the two disputed opcodes ------------------------------------------------------------------------------------------

void test_readings() {
  VbiosBuilder b = base_image();
  b.bytes(kScripts, {0x34, 0xd4, 0x03, 0x80, 0x03, 0x00, 0x00, 2});
  b.bytes(kScripts + 0x40, {0x59});
  Rig rig(b);
  NvVbiosScriptInterpreter mainline(rig.env);
  uint32_t length = 0;
  NvVbiosScriptStatus status = NvVbiosScriptStatus::Ok;
  CHECK(mainline.opcode_length(kScripts, &length, &status) && length == 12 + 2 * 2);
  CHECK(mainline.opcode_length(kScripts + 0x40, &length, &status) && length == 7);
  rig.env.reading_0x34 = NvVbiosOpReading::Specification;
  rig.env.reading_0x59 = NvVbiosOpReading::Specification;
  b.u8(kScripts + 0x46, 3);   // 0x59 spec: count at +6
  rig.reopen();
  NvVbiosScriptInterpreter spec(rig.env);
  CHECK(spec.opcode_length(kScripts, &length, &status) && length == 10 + 2 * 2);
  CHECK(spec.opcode_length(kScripts + 0x40, &length, &status) && length == 15 + 3 * 4);
  // The generic condition: known ids are 3 bytes, unknown ones carry a size byte.
  b.bytes(kScripts + 0x80, {0x3a, 0x06, 0x09, 0x3a, 0x09, 0x05});
  rig.reopen();
  NvVbiosScriptInterpreter g(rig.env);
  CHECK(g.opcode_length(kScripts + 0x80, &length, &status) && length == 3);
  CHECK(g.opcode_length(kScripts + 0x83, &length, &status) && length == 3 + 5);
}

// --- Boot scripts and the IED POST run ---------------------------------------------------------------------------------------------------

void test_boot_scripts() {
  VbiosBuilder b = base_image();
  b.u16(kScriptTable, kScripts);
  b.u16(kScriptTable + 2, kScripts + 0x20);
  b.u16(kScriptTable + 4, 0);
  Asm s0(b, kScripts);
  s0.u8(0x7a).u32(0x003000).u32(1).u8(0x71);
  Asm s1(b, kScripts + 0x20);
  s1.u8(0x75).u8(0).u8(0x7a).u32(0x003004).u32(2).u8(0x71);   // a false condition does not leak into the next script
  Asm s2(b, kScripts + 0x40);
  s2.u8(0x7a).u32(0x003008).u32(3).u8(0x71);
  Rig rig(b);
  rig.init.private_boot_script = {true, kScripts + 0x40};
  NvVbiosScriptInterpreter interpreter(rig.env);
  NvVbiosScriptResult r = interpreter.run_boot_scripts();
  CHECK(r.ok() && r.opcodes == 7);
  CHECK(rig.bar0.wrote_exactly({{0x003000, 1}, {0x003008, 3}}));
  CHECK(interpreter.run_boot_scripts(true).ok() && rig.bar0.write_count() == 2);
  // The driver-unit calls.
  CHECK(interpreter.run_script_at(kScripts) && rig.bar0.write_count() == 3);
  NvVbiosDcbOutput out;
  CHECK(interpreter.run_sub(0, out, 0) && interpreter.run_script(kScripts, out, 1) && rig.bar0.write_count() == 5);
  CHECK(!interpreter.run_sub(9, out, 0) && interpreter.last_result().status == NvVbiosScriptStatus::BadOperand);
  uint16_t address = 0;
  CHECK(interpreter.script_address(1, &address) && address == kScripts + 0x20 && !interpreter.script_address(2, &address));
}

void test_ied_post() {
  constexpr uint32_t kDcb = 0x600, kIed = 0x700;
  VbiosBuilder b = base_image();
  b.u16(0x36, kDcb);
  b.bytes(kDcb, {0x40, 0x1b, 4, 8});
  b.u32(kDcb + 0x06, kDcbSignature);
  const uint32_t e = kDcb + 0x1b;
  b.u32(e + 0x00, 0x02011312);   // TMDS on chip, OR 2 (index 1), I2C 1
  b.u32(e + 0x04, 0x00000000);
  b.u32(e + 0x08, 0x01000300);   // CRT, OR 1: no IED entry
  b.u32(e + 0x0c, 0x00000028);
  b.u32(e + 0x10, 0x04002f26);   // DP, OR 4: driver skip
  b.u32(e + 0x14, 0x0f400010);
  b.u32(e + 0x18, 0x0000000e);
  Rig rig(b);
  NvVbiosDcb dcb;
  CHECK(dcb.open(rig.rom, kChipset, true, nullptr, NvVbiosPciIds{}) == NvVbiosTableStatus::Ok && dcb.output_count() == 3);
  if (dcb.output_count() != 3) return;
  const NvVbiosDcbOutput& tmds = *dcb.output(0);
  const NvVbiosDcbOutput& dp = *dcb.output(2);
  b.bytes(kIed, {0x21, 5, 2, 2, 0x0c});
  b.u16(kIed + 5, 0x740);
  b.u16(kIed + 7, 0x760);
  b.u16(0x740, tmds.hasht());
  b.u16(0x742, tmds.hashm(0x40));
  b.bytes(0x744, {0x00, 0});
  b.u16(0x746, kScripts);
  b.u16(0x760, dp.hasht());
  b.u16(0x762, dp.hashm(0x40));
  b.bytes(0x764, {kIedFlagDriverSkip, 0});
  b.u16(0x766, kScripts + 0x40);
  Asm s(b, kScripts);
  s.u8(0x7a).u32(0x40612000).u32(0x77).u8(0x71);   // the OR modifier: + 0x800 per OR index
  Asm never(b, kScripts + 0x40);
  never.u8(0x7a).u32(0x003000).u32(1).u8(0x71);
  rig.reopen();
  NvVbiosIedTable ied;
  CHECK(parse_ied_table(rig.rom, kIed, &ied) == NvVbiosTableStatus::Ok);
  NvVbiosScriptInterpreter interpreter(rig.env);
  const NvVbiosIedPostResult r = run_ied_post_scripts(interpreter, rig.rom, dcb, ied);
  CHECK(r.ok() && r.ran == 1 && r.no_entry == 1 && r.driver_skip == 1 && r.no_or == 0);
  CHECK(rig.bar0.wrote_exactly({{0x612800, 0x77}}));
}

// --- Generic condition, IO, CONFIGURE_* on an old BIOS -----------------------------------------------------------------------------------

void test_misc() {
  VbiosBuilder b = base_image();
  Asm a(b, kScripts);
  a.u8(0x3a).u8(6).u8(0);                // FINISH_VCO_CAL_IN_DEVINIT: true by default
  a.u8(0x3a).u8(7).u8(0);                // NO_PANEL_SEQ_DELAYS: false by default
  a.u8(0x7a).u32(0x003000).u32(1);       //   skipped
  a.u8(0x72);
  a.u8(0x3a).u8(0x40).u8(2).u8(0).u8(0); // unknown id with two data bytes: flag unchanged
  a.u8(0x69).u16(0x3c2).u8(0xf0).u8(0x03);   // IO (misc output write port)
  a.u8(0x61).u16(0x3c3).u8(0x01);        // ZM_IO
  a.u8(0x3c).u8(0x58);                   // IO_OR: CR58 |= 1 << OR
  a.u8(0x3b).u8(0x59);                   // IO_MASK_OR: CR59 &= ~(1 << OR)
  a.u8(0x4f).u8(0x00).u8(0x04).u8(0xf0).u8(0x01);   // TMDS 0x6808b0 register 4
  a.u8(0x50).u8(0x01).u8(1).u8(0x05).u8(0x66);      // ZM_TMDS_GROUP at 0x6808b8
  a.u8(0x49).u32(0x001100).u32(0x001104).u32(0xffff0000).u32(0x00100000).u8(1).u8(0x02).u8(0x33);   // INDEX_ADDRESS_LATCHED
  a.u8(0x5d);                            // DONE_CONDITION while running: done
  a.u8(0x7a).u32(0x003004).u32(2);
  Rig rig(b);
  rig.bar0.set_crtc(0x59, 0xff);
  rig.bar0.poke(0x6808b4, 0x000000a0);
  rig.bar0.poke(0x001100, 0x12340000);
  NvVbiosScriptTarget t;
  t.or_index = 2;
  CHECK(rig.run(kScripts, t).ok());
  CHECK(rig.bar0.crtc(0x58) == 0x04 && rig.bar0.crtc(0x59) == 0xfb);
  CHECK(rig.bar0.wrote_exactly({{0x6013c2, 0x03},   // IO: read at 0x3c2 gives 0, (0 & 0xf0) | 3
                                {0x6013c3, 0x01},
                                {0x6808b0, 0x10004},
                                {0x6808b4, 0xa1},
                                {0x6808b0, 0x04},
                                {0x6808bc, 0x66},
                                {0x6808b8, 0x05},
                                {0x001104, 0x33},
                                {0x001100, 0x12340000 | 0x00100000 | 0x02}}));
}

// --- 0x5a, RESET, POLL, CONFIGURE_*, and services the environment lacks -----------------------------------------------------------------

void test_more() {
  VbiosBuilder b = base_image();
  b.u32(0x400, 0xcafef00d);
  Asm a(b, kScripts);
  a.u8(0x5a).u32(0x003000).u16(0x0400);                       // bus 0x00 valid, pointer into the image: ZM_REG_INDIRECT
  a.u8(0x5a).u8(5).u8(0xa0).u8(0x10).u8(0xff).u8(0x5a).u8(0x50);   // pointer 0x505a past the image: POLL_I2C, met at once
  a.u8(0x75).u8(0);                                           // false: RESET still runs (forced)
  a.u8(0x65).u32(0x003100).u32(0x1).u32(0x0);
  a.u8(0x7a).u32(0x003104).u32(1);                            //   skipped
  a.u8(0x72);
  a.u8(0x55).u8(0).u8(1);                                     // POLL IO condition 0: met
  a.u8(0xb1).u8(1).u8(1);                                     // POLL_NV_COND condition 1: met
  a.u8(0x9e);                                                 // MEM_INFO
  a.u8(0x7a).u32(0x003108).u32(2);
  a.u8(0x66);                                                 // CONFIGURE_MEM on a BIOS above 2: the end of the script
  a.u8(0x7a).u32(0x00310c).u32(3);
  Rig rig(b);
  rig.bar0.poke(0x00184c, 0x00000f12);
  rig.bar0.poke(0x001850, 0x00000003);
  rig.bar0.poke(0x001004, 1);
  rig.bar0.set_crtc(0x20, 0x05);
  const NvVbiosScriptResult r = rig.run(kScripts);
  CHECK(r.ok() && r.zm_reg_indirect == 1 && r.poll_i2c == 1);
  CHECK(rig.host.transfers.size() == 1 && rig.host.transfers[0].address == 0x50 && rig.host.transfers[0].out == std::vector<uint8_t>({0x10}));
  CHECK(rig.bar0.wrote_exactly({{0x003000, 0xcafef00d},
                                {0x00184c, 0x00000012},
                                {0x003100, 1},
                                {0x003100, 0},
                                {0x00184c, 0x00000f12},
                                {0x001850, 0x00000002},
                                {0x003108, 2}}));
  CHECK(rig.time.total_delay_us() == 10);

  // POLL_I2C never met: "skip" after the time-out (0x50 x 10 ms).
  Rig slow(b);
  slow.host.i2c_value = {0x00};
  CHECK(slow.run(kScripts).ok() && slow.bar0.writes_to(0x003108).empty() && slow.time.total_delay_us() >= 800000);

  // CONFIGURE_PREINIT on BIOS 2: CR3C from the strap.
  VbiosBuilder c = base_image();
  Asm p(c, kScripts);
  p.u8(0x68).u8(0x71);
  Rig old(c);
  old.env.bios_major = 2;
  old.bar0.poke(0x101000, 0x7c);
  CHECK(old.run(kScripts).ok() && old.bar0.crtc(0x3c) == 0xf1);

  // Services that are not there stop the script with Unsupported where the opcode would act.
  const uint8_t unsupported[][6] = {
      {0x79, 0x00, 0x40, 0x68, 0x00},   // PLL without PLL limits (5 + 2 bytes; padded below)
      {0x8e},                           // GPIO without a GPIO table
      {0xad},                           // NV_PRIVLEVEL_DOWNGRADE: the host has no privilege control
      {0x9d, 1, 0, 0, 0},               // EXEC_PMU_ROUTINE: the host has no PMU
      {0x63},                           // COMPUTE_MEM: no framebuffer access on this host
  };
  for (const auto& op : unsupported) {
    VbiosBuilder d = base_image();
    for (uint32_t i = 0; i < 6; ++i) d.u8(kScripts + i, op[i]);
    d.u8(kScripts + 7, 0x71);
    Rig ru(d);
    ru.env.chipset = 0x10;   // COMPUTE_MEM sizes memory on NV10
    NvVbiosVga vga10(ru.bar0, 0x10);
    ru.env.vga = &vga10;
    const NvVbiosScriptResult rr = ru.run(kScripts);
    CHECK(rr.status == NvVbiosScriptStatus::Unsupported && rr.opcode == op[0]);
  }
}

// The bit-bang host: a bus index the CCB does not have is a failed transfer, and the script's I2C_IF then sets "skip".
void test_bitbang_host() {
  VbiosBuilder b = base_image();
  Asm a(b, kScripts);
  a.u8(0x5e).u8(0x09).u8(0xa0).u8(0x00).u8(0xff).u8(0x00).u8(0x7a).u32(0x003000).u32(1).u8(0x71);
  Rig rig(b);
  NvVbiosCcbTable empty;   // no CCB in the image: no entry for any bus
  NvVbiosBitBangScriptHost host(rig.rom, empty, nullptr, rig.bar0, rig.time, gpio_generation(kChipset));
  uint8_t value = 0;
  CHECK(host.i2c_transfer(9, 0x50, ConstByteView(), ByteView(&value, 1)) == NvVbiosHostStatus::Failed);
  rig.env.host = &host;
  CHECK(rig.run(kScripts).ok() && rig.bar0.write_count() == 0);
}

// --- Robustness --------------------------------------------------------------------------------------------------------------------------

// A script using most opcode families, parsed and run on every prefix of its area and with every single bit flipped.
void build_mixed(VbiosBuilder& b) {
  b.u16(kScriptTable, kScripts + 0x100);
  Asm sub(b, kScripts + 0x100);
  sub.u8(0x7a).u32(0x004000).u32(1).u8(0x71);
  Asm a(b, kScripts);
  a.u8(0x6b).u8(0).u8(0x75).u8(1).u8(0x38).u8(0x52).u8(0x30).u8(0xf0).u8(1).u8(0x33).u8(2).u8(0x97).u32(0x4004).u32(0).u32(1).u8(0x36);
  a.u8(0x4e).u8(5).u8(0xa0).u8(2).u8(1).u8(2).u8(0x2c).u32(0x1000).u8(0).u8(0x21).u32(0x4008).u8(0);
  a.u8(0x8f).u32(0x5000).u8(4).u8(1).u32(1).u32(2).u8(0x96).u32(0x1000).u8(0).u8(0x0f).u8(0).u32(0x5004).u32(0).u8(0);
  a.u8(0x56).u8(1).u8(1).u8(0x72).u8(0x3a).u8(0x50).u8(1).u8(0).u8(0x5b).u16(kScripts + 0x100).u8(0x71);
}

void test_truncation_and_flips() {
  VbiosBuilder b = base_image();
  build_mixed(b);
  {
    Rig rig(b);
    const NvVbiosScriptResult r = rig.run(kScripts);
    CHECK(r.ok());
  }
  const uint32_t area = kScripts + 0x110;
  const std::vector<uint8_t> good = b.rom;
  uint32_t opened = 0;
  for (uint32_t cut = kScripts; cut < area; ++cut) {
    NvVbiosRom rom;
    if (rom.open(ConstByteView(good.data(), cut)) != NvVbiosRomStatus::Ok) continue;
    ++opened;
    Rig rig(b);
    rig.env.rom = &rom;
    NvVbiosScriptInterpreter interpreter(rig.env);
    const bool ok = interpreter.run(kScripts).ok();
    CHECK(ok == (cut >= kScripts + 0x10a));   // the sub-script at +0x100 ends at +0x10a
    (void)interpreter.parse(kScripts);
  }
  CHECK(opened > 0x100);
  for (uint32_t at = kScripts; at < area; ++at) {
    for (uint32_t bit = 0; bit < 8; ++bit) {
      VbiosBuilder f = b;
      f.u8(at, static_cast<uint8_t>(f.view()[at] ^ (1u << bit)));
      Rig rig(f);
      NvVbiosScriptInterpreter interpreter(rig.env);
      const NvVbiosScriptResult parsed = interpreter.parse(kScripts);
      const NvVbiosScriptResult r = interpreter.run(kScripts);
      CHECK(r.opcodes <= NvVbiosScriptInterpreter::kMaxSteps + 1 && parsed.opcodes <= NvVbiosScriptInterpreter::kMaxSteps + 1);
    }
  }
}

}  // namespace

int main() {
  test_register_opcodes();
  test_conditions();
  test_sub_and_flow();
  test_address_modifiers();
  test_vga_opcodes();
  test_i2c();
  test_aux_and_pmu();
  test_buffer();
  test_tables();
  test_time();
  test_failures();
  test_readings();
  test_boot_scripts();
  test_ied_post();
  test_misc();
  test_more();
  test_bitbang_host();
  test_truncation_and_flips();
  if (g_failed) {
    printf("NvVbiosScriptTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("NvVbiosScriptTest: all passed\n");
  return 0;
}
