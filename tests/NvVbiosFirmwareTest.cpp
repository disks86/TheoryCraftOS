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

// NvVbiosFirmware: the falcon application table read through the FWSEC relocation, the PMU application descriptors and the devinit run
// on a PMU model (IMEM and DMEM upload with tags and padding, the argument slots, the mailbox, PRE_OS), the FWSEC choice, descriptors v2
// and v3, the load layout, the signature choice, the DMEM image for FRTS and SB, and the checks after FWSEC
// (docs/Hardware/Nvidia/VideoBios.md sections 5, 7 and 8). Truncation and bit flips for every parser.
#include <stdio.h>
#include <algorithm>
#include <string>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeNvVbiosImage.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosFirmware.hpp"
#include "RegisterModel.hpp"

using namespace hardware::nv_vbios;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;
using nvvbiostest::VbiosBuilder;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

// Image chain: PC-AT (0x1000), EFI (0x400), FWSEC (0x6000) at 0x1400. Logical addresses at or past 0x1000 read 0x400 further on.
constexpr uint32_t kGap = 0x400;
uint32_t phys(uint32_t logical) { return logical >= 0x1000 ? logical + kGap : logical; }

constexpr uint32_t kFalcon = 0x1100, kDevinit = 0x1200, kPreOs = 0x1400, kTables = 0x1600, kScripts = 0x1700, kFwsec = 0x2000;

struct Image {
  VbiosBuilder b{0x1000 + kGap + 0x6000};
  Image() {
    b.image(0, 8, kImageTypePcAt, false);
    b.image(0x1000, 2, kImageTypeEfi, false);
    b.image(0x1000 + kGap, 48, kImageTypeFwsec, true);
  }
  void u8(uint32_t at, uint8_t v) { b.u8(phys(at), v); }
  void u16(uint32_t at, uint16_t v) { b.u16(phys(at), v); }
  void u32(uint32_t at, uint32_t v) { b.u32(phys(at), v); }
  void fill(uint32_t at, uint32_t n, uint8_t v) {
    for (uint32_t i = 0; i < n; ++i) b.u8(phys(at) + i, v);
  }
};

void falcon_entry(Image& im, uint32_t index, uint8_t type, uint32_t descriptor) {
  const uint32_t at = kFalcon + 6 + 6 * index;
  im.u8(at, type);
  im.u8(at + 1, 0);
  im.u32(at + 2, descriptor);
}

void pmu_descriptor(Image& im, uint32_t at, uint32_t init, uint32_t args, uint32_t imem_base, uint8_t seed) {
  im.u32(at + 0x08, init);
  im.u32(at + 0x0c, args);
  im.u32(at + 0x10, imem_base);
  im.u32(at + 0x18, 0);
  im.u32(at + 0x1c, 0x40);
  im.u32(at + 0x20, 0x84);     // code: 0x84 bytes (padded to 0x100 in IMEM)
  im.u32(at + 0x24, 0xc4);
  im.u32(at + 0x28, 0x400);
  im.u32(at + 0x2c, 0x0e);     // data: 14 bytes (the last word zero-padded)
  for (uint32_t i = 0; i < 0xd2; ++i) im.u8(at + 0x30 + i, static_cast<uint8_t>(seed + i));
}

// FWSEC v3 at kFwsec: two signatures (versions 1 and 3), IMEM 0x200, DMEM 0x300 with the interface table at 0x10, the mapper at 0x60,
// the command-in buffer at 0x100 (size `command_size`), the signature slot at 0x180.
constexpr uint32_t kV3Size = kFwsecV3Bytes + 2 * kFwsecSignatureBytes;
void fwsec_v3(Image& im, uint32_t command_size = 0x40) {
  im.u32(kFwsec, 1u | (3u << 8) | (kV3Size << 16));
  im.u32(kFwsec + 0x04, 0x500);
  im.u32(kFwsec + 0x08, 0x180);
  im.u32(kFwsec + 0x0c, 0x10);
  im.u32(kFwsec + 0x10, 0x0);
  im.u32(kFwsec + 0x14, 0x200);
  im.u32(kFwsec + 0x18, 0x0);
  im.u32(kFwsec + 0x1c, 0x0);
  im.u32(kFwsec + 0x20, 0x300);
  im.u16(kFwsec + 0x24, 0x0400);
  im.u8(kFwsec + 0x26, 0x07);
  im.u8(kFwsec + 0x27, 2);
  im.u16(kFwsec + 0x28, 0x000a);
  im.fill(kFwsec + kFwsecV3Bytes, kFwsecSignatureBytes, 0xa1);
  im.fill(kFwsec + kFwsecV3Bytes + kFwsecSignatureBytes, kFwsecSignatureBytes, 0xb2);
  const uint32_t image = kFwsec + kV3Size;
  im.fill(image, 0x200, 0xcc);
  const uint32_t dmem = image + 0x200;
  im.fill(dmem, 0x300, 0x00);
  im.u8(dmem + 0x10, 1);
  im.u8(dmem + 0x11, 4);
  im.u8(dmem + 0x12, 8);
  im.u8(dmem + 0x13, 2);
  im.u32(dmem + 0x14, 1);
  im.u32(dmem + 0x18, 0x40);
  im.u32(dmem + 0x1c, kFwsecMapperId);
  im.u32(dmem + 0x20, 0x60);
  im.u32(dmem + 0x60 + 8, 0x100);
  im.u32(dmem + 0x60 + 12, command_size);
  im.u32(dmem + 0x2f0, 0x5a5a5a5a);
}

Image firmware_image() {
  Image im;
  im.b.bytes(phys(kFalcon), {1, 6, 6, 4, 2, 0x3c});
  falcon_entry(im, 0, kFalconAppDevinit, kDevinit);
  falcon_entry(im, 1, kFalconAppPreOs, kPreOs);
  falcon_entry(im, 2, kFalconAppFwsecDebug, kFwsec + 0x800);
  falcon_entry(im, 3, kFalconAppFwsecProduction, kFwsec);
  pmu_descriptor(im, kDevinit, 0x100, 0x800, 0x0, 0x10);
  pmu_descriptor(im, kPreOs, 0x200, 0x900, 0x1000, 0x80);
  for (uint32_t i = 0; i < 0x20; ++i) im.u8(kTables + i, static_cast<uint8_t>(0xe0 + i));
  for (uint32_t i = 0; i < 0x10; ++i) im.u8(kScripts + i, static_cast<uint8_t>(0x30 + i));
  fwsec_v3(im);
  return im;
}

NvVbiosInitTable init_table() {
  NvVbiosInitTable t;
  t.source = NvVbiosInitTable::Source::BitI;
  t.has_pmu_images = true;
  t.devinit_image = {true, kTables};
  t.devinit_image_size = {true, 0x20};
  t.boot_scripts = {true, kScripts};
  t.boot_scripts_size = {true, 0x10};
  return t;
}

// A PMU: DMEM behind 0x10a1c0/0x10a1c4 (auto-increment with bit 24), IMEM writes logged by the model; bit 13 of the mailbox set when
// the CPU is started (`completes`).
class FakePmu final : public RegisterModel {
 public:
  FakePmu() : RegisterModel("bar0", 0x1000000), dmem(0x10000, 0) {}
  std::vector<uint8_t> dmem;
  bool completes = true;
  uint32_t starts = 0;
  uint32_t word(uint32_t at) const {
    return uint32_t{dmem[at]} | uint32_t{dmem[at + 1]} << 8 | uint32_t{dmem[at + 2]} << 16 | uint32_t{dmem[at + 3]} << 24;
  }
  void set_word(uint32_t at, uint32_t v) {
    for (uint32_t i = 0; i < 4; ++i) dmem[at + i] = static_cast<uint8_t>(v >> (8 * i));
  }
  uint64_t read(uint64_t offset, uint8_t bytes) override {
    if (offset == kPmuDmemData) {
      const uint32_t v = word(address_ & 0xfffc);
      if (increment_) address_ += 4;
      return v;
    }
    return RegisterModel::read(offset, bytes);
  }
  void write(uint64_t offset, uint8_t bytes, uint64_t value) override {
    RegisterModel::write(offset, bytes, value);
    if (offset == kPmuDmemCtl) {
      address_ = static_cast<uint32_t>(value & 0xfffc);
      increment_ = (value & 0x01000000) != 0;
    } else if (offset == kPmuDmemData) {
      set_word(address_ & 0xfffc, static_cast<uint32_t>(value));
      if (increment_) address_ += 4;
    } else if (offset == kPmuCpuCtl && value == 2) {
      ++starts;
      if (completes) poke(kPmuMailbox, peek(kPmuMailbox) | kPmuDevinitDone);
    }
  }

 private:
  uint32_t address_ = 0;
  bool increment_ = false;
};

class FakeFalcon final : public INvVbiosFalconControl {
 public:
  uint32_t resets = 0;
  bool fail = false;
  bool reset_pmu() override {
    ++resets;
    return !fail;
  }
};

bool open_rom(const Image& im, NvVbiosRom* rom) { return rom->open(im.b.view()) == NvVbiosRomStatus::Ok; }

void test_falcon_table() {
  Image im = firmware_image();
  NvVbiosRom rom;
  CHECK(open_rom(im, &rom) && rom.fwsec_address() == 0x1400 && rom.image0_size() == 0x1000);
  NvVbiosFalconTable t;
  CHECK(parse_falcon_table(rom, kFalcon, &t) == NvVbiosTableStatus::Ok && t.entry_count == 4 && t.has_descriptor_info &&
        t.descriptor_version == 2 && t.descriptor_size == 0x3c);
  NvVbiosFalconApp a;
  CHECK(read_falcon_app(rom, t, 1, &a) == NvVbiosTableStatus::Ok && a.type == kFalconAppPreOs && a.descriptor == kPreOs);
  CHECK(read_falcon_app(rom, t, 4, &a) == NvVbiosTableStatus::Absent);
  CHECK(find_falcon_app(rom, t, kFalconAppDevinit, &a) == NvVbiosTableStatus::Ok && a.index == 0 && a.descriptor == kDevinit);
  CHECK(find_falcon_app(rom, t, 0x02, &a) == NvVbiosTableStatus::Absent);
  // Inside the PC-AT image on an image with FWSEC: refused.
  CHECK(parse_falcon_table(rom, 0x0800, &t) == NvVbiosTableStatus::Invalid);
  CHECK(parse_falcon_table(rom, 0, &t) == NvVbiosTableStatus::Absent);
  im.b.bytes(phys(kFalcon), {1, 4, 6, 4});
  CHECK(open_rom(im, &rom) && parse_falcon_table(rom, kFalcon, &t) == NvVbiosTableStatus::Ok && !t.has_descriptor_info);
  im.b.bytes(phys(kFalcon), {1, 3, 6, 4});
  CHECK(open_rom(im, &rom) && parse_falcon_table(rom, kFalcon, &t) == NvVbiosTableStatus::Invalid);
  im.b.bytes(phys(kFalcon), {1, 6, 5, 4});
  CHECK(open_rom(im, &rom) && parse_falcon_table(rom, kFalcon, &t) == NvVbiosTableStatus::Invalid);
  // The FWSEC choice.
  im = firmware_image();
  CHECK(open_rom(im, &rom) && parse_falcon_table(rom, kFalcon, &t) == NvVbiosTableStatus::Ok);
  CHECK(find_fwsec_app(rom, t, true, &a) == NvVbiosTableStatus::Ok && a.index == 2);
  CHECK(find_fwsec_app(rom, t, false, &a) == NvVbiosTableStatus::Ok && a.index == 3);
  falcon_entry(im, 1, kFalconAppFwsecLic, kFwsec);
  CHECK(open_rom(im, &rom) && find_fwsec_app(rom, t, false, &a) == NvVbiosTableStatus::Ok && a.index == 1);
  falcon_entry(im, 1, kFalconAppFwsecLic, 0x800);
  CHECK(open_rom(im, &rom) && find_fwsec_app(rom, t, false, &a) == NvVbiosTableStatus::Invalid);
  RegisterModel bar0("bar0", 0x1000000);
  CHECK(!fwsec_debug_mode(bar0, 0x140) && fwsec_debug_mode(bar0, 0x162) && fwsec_debug_mode(bar0, 0x172));
  bar0.poke(kFuseGspDebugDisTu10x, 1);
  CHECK(!fwsec_debug_mode(bar0, 0x162) && fwsec_debug_mode(bar0, 0x172));
  bar0.poke(kFuseGspDebugDisGa100, 1);
  CHECK(!fwsec_debug_mode(bar0, 0x194));
}

void test_pmu_app_and_uploads() {
  Image im = firmware_image();
  NvVbiosRom rom;
  CHECK(open_rom(im, &rom));
  NvVbiosPmuApp app;
  CHECK(read_pmu_app(rom, kDevinit, &app) == NvVbiosTableStatus::Ok);
  CHECK(app.init_address == 0x100 && app.args_address == 0x800 && app.boot.size() == 0x40 && app.code.size() == 0x84 &&
        app.data.size() == 0x0e && app.boot_imem == 0 && app.code_imem == 0x40);
  CHECK(app.boot[0] == 0x10 && app.code[0] == 0x50 && app.data[0] == static_cast<uint8_t>(0x10 + 0xc4));
  CHECK(read_pmu_app(rom, 0, &app) == NvVbiosTableStatus::Absent);
  im.u32(kDevinit + 0x1c, 0);   // boot end before start
  im.u32(kDevinit + 0x18, 4);
  CHECK(open_rom(im, &rom) && read_pmu_app(rom, kDevinit, &app) == NvVbiosTableStatus::Invalid);
  im = firmware_image();
  im.u32(kDevinit + 0x20, 0x100000);   // code past the image
  CHECK(open_rom(im, &rom) && read_pmu_app(rom, kDevinit, &app) == NvVbiosTableStatus::Truncated);
  im = firmware_image();
  im.u32(kDevinit + 0x10, 0xffffffc0);   // IMEM base + boot wraps
  im.u32(kDevinit + 0x18, 0x40);
  im.u32(kDevinit + 0x1c, 0x80);
  CHECK(open_rom(im, &rom) && read_pmu_app(rom, kDevinit, &app) == NvVbiosTableStatus::Invalid);

  FakePmu pmu;
  const uint8_t bytes[6] = {1, 2, 3, 4, 5, 6};
  pmu_imem_upload(pmu, 0x300, ConstByteView(bytes, 6), true);
  const auto w = pmu.writes();
  CHECK(w.size() == 2 + 64 && w[0].offset == kPmuImemCtl && w[0].value == 0x11000300u && w[1].offset == kPmuImemTag && w[1].value == 3);
  CHECK(w[2].offset == kPmuImemData && w[2].value == 0x04030201u && w[3].value == 0x0605u && w.back().value == 0);
  pmu.clear_log();
  std::vector<uint8_t> big(0x104, 0x11);
  pmu_imem_upload(pmu, 0, ConstByteView(big.data(), big.size()), false);
  CHECK(pmu.writes_to(kPmuImemTag).size() == 2 && pmu.writes_to(kPmuImemTag)[1] == 1 && pmu.writes_to(kPmuImemData).size() == 128);
  CHECK(pmu.writes_to(kPmuImemCtl)[0] == 0x01000000u);
  pmu_dmem_upload(pmu, 0x400, ConstByteView(bytes, 6));
  CHECK(pmu.word(0x400) == 0x04030201u && pmu.word(0x404) == 0x0605u && pmu.writes_to(kPmuDmemData).size() == 2);
}

void test_devinit_run() {
  Image im = firmware_image();
  NvVbiosRom rom;
  NvVbiosFalconTable t;
  CHECK(open_rom(im, &rom) && parse_falcon_table(rom, kFalcon, &t) == NvVbiosTableStatus::Ok);
  const NvVbiosInitTable init = init_table();
  {
    FakePmu pmu;
    FakeDriverTime time;
    FakeFalcon falcon;
    pmu.set_word(0x808, 0x900);
    pmu.set_word(0x908, 0xa00);
    pmu.set_word(0x910, 0xb00);
    const NvVbiosDevinitResult r = run_pmu_devinit(rom, init, t, pmu, time, falcon, true);
    CHECK(r.status == NvVbiosDevinitStatus::Done && r.pre_os_started && r.opcode_tables_dmem == 0xa00 && r.boot_scripts_dmem == 0xb00);
    CHECK(pmu.word(0xa00) == 0xe3e2e1e0u && pmu.word(0xa1c) == 0xfffefdfcu && pmu.word(0xb0c) == 0x3f3e3d3cu);
    CHECK(falcon.resets == 2 && pmu.starts == 2);
    CHECK(pmu.writes_to(kPmuBootVector).size() == 2 && pmu.writes_to(kPmuBootVector)[0] == 0x100 && pmu.writes_to(kPmuBootVector)[1] == 0x200);
    CHECK(pmu.writes_to(kPmuMailbox).size() == 1 && pmu.writes_to(kPmuMailbox)[0] == 0x5000);
    CHECK(pmu.writes_to(kPmuDmaCtl).size() == 2);
    // DEVINIT: boot at 0 (non-secure), code at 0x40 (secure); PRE_OS: boot at 0x1000.
    const auto ctl = pmu.writes_to(kPmuImemCtl);
    CHECK(ctl.size() == 4 && ctl[0] == 0x01000000u && ctl[1] == 0x11000040u && ctl[2] == 0x01001000u && ctl[3] == 0x11001040u);
    // The mailbox written before the start, the start before the wait.
    CHECK(pmu.wrote_in_order({{kPmuMailbox, 0x5000}, {kPmuBootVector, 0x100}, {kPmuDmaCtl, 0}, {kPmuCpuCtl, 2}}));
  }
  {
    FakePmu pmu;
    FakeDriverTime time;
    FakeFalcon falcon;
    pmu.completes = false;
    const NvVbiosDevinitResult r = run_pmu_devinit(rom, init, t, pmu, time, falcon, true);
    // The PMU is reset again after the time-out, so the unfinished devinit program does not keep running.
    CHECK(r.status == NvVbiosDevinitStatus::Timeout && !r.pre_os_started && falcon.resets == 2 && time.total_delay_us() >= 2000000);
    CHECK(std::string(devinit_status_name(r.status)) == "timed out");
  }
  {
    FakePmu pmu;
    FakeDriverTime time;
    FakeFalcon falcon;
    falcon.fail = true;
    CHECK(run_pmu_devinit(rom, init, t, pmu, time, falcon, false).status == NvVbiosDevinitStatus::ResetFailed && pmu.writes().empty());
    falcon.fail = false;
    NvVbiosInitTable none = init;
    none.has_pmu_images = false;
    CHECK(run_pmu_devinit(rom, none, t, pmu, time, falcon, false).status == NvVbiosDevinitStatus::NoInitTable);
    NvVbiosInitTable long_scripts = init;
    long_scripts.boot_scripts_size = {true, 0xff00};
    CHECK(run_pmu_devinit(rom, long_scripts, t, pmu, time, falcon, false).status == NvVbiosDevinitStatus::Truncated);
    CHECK(falcon.resets == 1 && pmu.writes().empty());   // only the failed reset above
  }
  {
    // No PRE_OS entry: the devinit still counts; no DEVINIT entry: no application.
    Image without = firmware_image();
    falcon_entry(without, 1, 0x02, kPreOs);
    NvVbiosRom rom2;
    CHECK(open_rom(without, &rom2));
    FakePmu pmu;
    FakeDriverTime time;
    FakeFalcon falcon;
    NvVbiosDevinitResult r = run_pmu_devinit(rom2, init, t, pmu, time, falcon, true);
    CHECK(r.status == NvVbiosDevinitStatus::Done && !r.pre_os_started && falcon.resets == 1);
    falcon_entry(without, 0, 0x02, kDevinit);
    CHECK(open_rom(without, &rom2));
    r = run_pmu_devinit(rom2, init, t, pmu, time, falcon, true);
    CHECK(r.status == NvVbiosDevinitStatus::NoApplication);
    // A broken PRE_OS descriptor is reported after the devinit.
    Image broken = firmware_image();
    broken.u32(kPreOs + 0x20, 0x100000);
    CHECK(open_rom(broken, &rom2));
    FakePmu pmu2;
    r = run_pmu_devinit(rom2, init, t, pmu2, time, falcon, true);
    CHECK(r.status == NvVbiosDevinitStatus::Truncated && !r.pre_os_started && pmu2.starts == 1);
  }
}

void test_fwsec_v3() {
  Image im = firmware_image();
  NvVbiosRom rom;
  CHECK(open_rom(im, &rom));
  NvVbiosFwsecDescriptor d;
  CHECK(parse_fwsec_descriptor(rom, kFwsec, &d) == NvVbiosTableStatus::Ok);
  CHECK(d.version == 3 && d.size == kV3Size && !d.encrypted && d.stored_size == 0x500 && d.pkc_data_offset == 0x180 &&
        d.interface_offset == 0x10 && d.imem_load_size == 0x200 && d.dmem_load_size == 0x300 && d.engine_id_mask == 0x400 &&
        d.ucode_id == 7 && d.signature_count == 2 && d.signature_versions == 0x0a);
  NvVbiosFwsecLoad l;
  CHECK(fwsec_load_layout(rom, d, &l) == NvVbiosTableStatus::Ok);
  CHECK(l.image.size() == 0x500 && l.imem.bytes == 0x200 && l.dmem.image_offset == 0x200 && l.dmem.bytes == 0x300 &&
        l.dmem_padded == 0x300 && l.boot_address == 0 && l.imem_secure.bytes == 0 && l.image[0] == 0xcc);
  uint32_t index = 9;
  ConstByteView sig;
  CHECK(fwsec_signature(rom, d, 3, &index, &sig) == NvVbiosTableStatus::Ok && index == 1 && sig.size() == 384 && sig[0] == 0xb2);
  CHECK(fwsec_signature(rom, d, 1, &index, &sig) == NvVbiosTableStatus::Ok && index == 0 && sig[383] == 0xa1);
  CHECK(fwsec_signature(rom, d, 2, &index, &sig) == NvVbiosTableStatus::Invalid);
  CHECK(fwsec_signature(rom, d, 16, &index, &sig) == NvVbiosTableStatus::Invalid);

  std::vector<uint8_t> dmem(0x400, 0xee);
  NvVbiosFwsecDmem out;
  CHECK(prepare_fwsec_dmem(rom, d, l, 3, kFwsecCommandFrts, 0xff00000, kFrtsDefaultBytes, ByteView(dmem.data(), dmem.size()), &out) ==
        NvVbiosTableStatus::Ok);
  CHECK(out.bytes == 0x300 && out.mapper_offset == 0x60 && out.command_in_offset == 0x100 && out.command_in_size == 0x40 &&
        out.signature_patched && out.signature_index == 1);
  auto w32 = [&](uint32_t at) {
    return uint32_t{dmem[at]} | uint32_t{dmem[at + 1]} << 8 | uint32_t{dmem[at + 2]} << 16 | uint32_t{dmem[at + 3]} << 24;
  };
  CHECK(w32(0x60 + 44) == kFwsecCommandFrts && dmem[0x180] == 0xb2 && dmem[0x2ff] == 0xb2 && w32(0x2f0) != 0x5a5a5a5a);
  const uint32_t expect[11] = {1, 24, 0, 0, 0, 2, 1, 20, 0xff00, 0x100, 2};
  bool same = true;
  for (uint32_t i = 0; i < 11; ++i) same = same && w32(0x100 + 4 * i) == expect[i];
  CHECK(same && dmem[0x300] == 0xee);
  // SB: only read_vbios; no signature for a fuse version 0 that the descriptor does not carry -> invalid.
  std::fill(dmem.begin(), dmem.end(), 0xee);
  CHECK(prepare_fwsec_dmem(rom, d, l, 1, kFwsecCommandSb, 0, 0, ByteView(dmem.data(), dmem.size()), &out) == NvVbiosTableStatus::Ok);
  CHECK(w32(0x60 + 44) == kFwsecCommandSb && w32(0x100 + 20) == 2 && w32(0x100 + 24) == 0 && dmem[0x180] == 0xa1);
  CHECK(prepare_fwsec_dmem(rom, d, l, 0, kFwsecCommandSb, 0, 0, ByteView(dmem.data(), dmem.size()), &out) == NvVbiosTableStatus::Invalid);
  // Bad requests.
  CHECK(prepare_fwsec_dmem(rom, d, l, 3, 0x16, 0, 0, ByteView(dmem.data(), dmem.size()), &out) == NvVbiosTableStatus::Invalid);
  CHECK(prepare_fwsec_dmem(rom, d, l, 3, kFwsecCommandFrts, 0xff00800, kFrtsDefaultBytes, ByteView(dmem.data(), dmem.size()), &out) ==
        NvVbiosTableStatus::Invalid);
  CHECK(prepare_fwsec_dmem(rom, d, l, 3, kFwsecCommandFrts, 0xff00000, 0, ByteView(dmem.data(), dmem.size()), &out) ==
        NvVbiosTableStatus::Invalid);
  CHECK(prepare_fwsec_dmem(rom, d, l, 3, kFwsecCommandSb, 0, 0, ByteView(dmem.data(), 0x2ff), &out) == NvVbiosTableStatus::Invalid);
  // A command buffer of 24 bytes serves SB but not FRTS.
  Image small = firmware_image();
  fwsec_v3(small, 24);
  CHECK(open_rom(small, &rom) && parse_fwsec_descriptor(rom, kFwsec, &d) == NvVbiosTableStatus::Ok &&
        fwsec_load_layout(rom, d, &l) == NvVbiosTableStatus::Ok);
  CHECK(prepare_fwsec_dmem(rom, d, l, 3, kFwsecCommandSb, 0, 0, ByteView(dmem.data(), dmem.size()), &out) == NvVbiosTableStatus::Ok);
  CHECK(prepare_fwsec_dmem(rom, d, l, 3, kFwsecCommandFrts, 0, kFrtsDefaultBytes, ByteView(dmem.data(), dmem.size()), &out) ==
        NvVbiosTableStatus::Invalid);
  // Interface table faults: version, entry count, no mapper.
  const uint32_t idmem = kFwsec + kV3Size + 0x200;
  for (int fault = 0; fault < 3; ++fault) {
    Image f = firmware_image();
    if (fault == 0) f.u8(idmem + 0x10, 2);
    if (fault == 1) f.u8(idmem + 0x13, 1);
    if (fault == 2) f.u32(idmem + 0x1c, 5);
    CHECK(open_rom(f, &rom) && parse_fwsec_descriptor(rom, kFwsec, &d) == NvVbiosTableStatus::Ok &&
          fwsec_load_layout(rom, d, &l) == NvVbiosTableStatus::Ok);
    CHECK(prepare_fwsec_dmem(rom, d, l, 3, kFwsecCommandSb, 0, 0, ByteView(dmem.data(), dmem.size()), &out) == NvVbiosTableStatus::Invalid);
  }
  // Descriptor faults.
  Image f = firmware_image();
  f.u32(kFwsec + 0x04, 0x4ff);   // the image is larger than the stored size
  CHECK(open_rom(f, &rom) && parse_fwsec_descriptor(rom, kFwsec, &d) == NvVbiosTableStatus::Ok &&
        fwsec_load_layout(rom, d, &l) == NvVbiosTableStatus::Invalid);
  f = firmware_image();
  f.u8(kFwsec + 0x27, 3);        // three signatures do not fit in the descriptor
  CHECK(open_rom(f, &rom) && parse_fwsec_descriptor(rom, kFwsec, &d) == NvVbiosTableStatus::Invalid);
  f = firmware_image();
  f.u32(kFwsec, (3u << 8) | (kV3Size << 16));   // version not valid
  CHECK(open_rom(f, &rom) && parse_fwsec_descriptor(rom, kFwsec, &d) == NvVbiosTableStatus::Invalid);
  f.u32(kFwsec, 1u | (4u << 8) | (kV3Size << 16));
  CHECK(open_rom(f, &rom) && parse_fwsec_descriptor(rom, kFwsec, &d) == NvVbiosTableStatus::UnknownVersion);
  f.u32(kFwsec, 1u | (3u << 8) | (0x2bu << 16));
  CHECK(open_rom(f, &rom) && parse_fwsec_descriptor(rom, kFwsec, &d) == NvVbiosTableStatus::Invalid);
  f = firmware_image();
  f.u32(kFwsec + 0x0c, 0x300);   // interface table outside DMEM
  CHECK(open_rom(f, &rom) && parse_fwsec_descriptor(rom, kFwsec, &d) == NvVbiosTableStatus::Ok &&
        fwsec_load_layout(rom, d, &l) == NvVbiosTableStatus::Invalid);
}

void test_fwsec_v2() {
  Image im = firmware_image();
  const uint32_t at = kFwsec + 0x800;
  const uint32_t f[15] = {1u | (2u << 8) | (60u << 16), 0x400, 0x400, 0x1234, 0x10, 0x0, 0x300, 0x1000, 0x1200, 0x100, 0x300, 0x0, 0x100,
                          0, 0};
  for (uint32_t i = 0; i < 15; ++i) im.u32(at + 4 * i, f[i]);
  for (uint32_t i = 0; i < 0x400; ++i) im.u8(at + 60 + i, static_cast<uint8_t>(i >> 8));
  NvVbiosRom rom;
  NvVbiosFwsecDescriptor d;
  NvVbiosFwsecLoad l;
  CHECK(open_rom(im, &rom) && parse_fwsec_descriptor(rom, at, &d) == NvVbiosTableStatus::Ok);
  CHECK(d.version == 2 && d.virtual_entry == 0x1234 && d.imem_sec_base == 0x1200 && d.imem_sec_size == 0x100 && d.dmem_offset == 0x300);
  CHECK(fwsec_load_layout(rom, d, &l) == NvVbiosTableStatus::Ok);
  CHECK(l.imem.bytes == 0x200 && l.imem_secure.image_offset == 0x200 && l.imem_secure.bytes == 0x100 && l.imem_secure.destination == 0x200 &&
        l.imem_secure_padded == 0x100 && l.dmem.image_offset == 0x300 && l.dmem_padded == 0x100 && l.boot_address == 0x1234 &&
        l.image.size() == 0x400 && l.image[0x300] == 3);
  uint32_t index = 0;
  ConstByteView sig;
  CHECK(fwsec_signature(rom, d, 3, &index, &sig) == NvVbiosTableStatus::Absent);
  im.u32(at + 4 * 8, 0x0f00);   // secure base below the virtual base
  CHECK(open_rom(im, &rom) && parse_fwsec_descriptor(rom, at, &d) == NvVbiosTableStatus::Ok &&
        fwsec_load_layout(rom, d, &l) == NvVbiosTableStatus::Invalid);
  im.u32(at + 4 * 8, 0x1280);   // secure part runs past the IMEM load size
  CHECK(open_rom(im, &rom) && parse_fwsec_descriptor(rom, at, &d) == NvVbiosTableStatus::Ok &&
        fwsec_load_layout(rom, d, &l) == NvVbiosTableStatus::Invalid);
  im.u32(at + 4 * 8, 0x1200);
  im.u32(at + 4 * 9, 0x400);    // secure size above the load size
  CHECK(open_rom(im, &rom) && parse_fwsec_descriptor(rom, at, &d) == NvVbiosTableStatus::Ok &&
        fwsec_load_layout(rom, d, &l) == NvVbiosTableStatus::Invalid);
  im.u32(at + 4 * 9, 0x100);
  im.u32(at + 4 * 10, 0x7000);  // DMEM past the image
  CHECK(open_rom(im, &rom) && parse_fwsec_descriptor(rom, at, &d) == NvVbiosTableStatus::Ok &&
        fwsec_load_layout(rom, d, &l) == NvVbiosTableStatus::Truncated);
  im.u32(at, 1u | (2u << 8) | (59u << 16));
  CHECK(open_rom(im, &rom) && parse_fwsec_descriptor(rom, at, &d) == NvVbiosTableStatus::Invalid);
}

void test_checks() {
  RegisterModel bar0("bar0", 0x1000000);
  bar0.poke(kWpr2Low, (0xff00000u >> 12) << 4);
  bar0.poke(kWpr2High, (0xfffff00u >> 12) << 4);
  NvVbiosFwsecStatus s = check_fwsec_frts(bar0, 0xff00000);
  CHECK(s.check == NvVbiosFwsecCheck::Ok && s.wpr2_low == 0xff00000 && s.wpr2_high == 0xffff000);
  CHECK(check_fwsec_frts(bar0, 0xfe00000).check == NvVbiosFwsecCheck::Wpr2Mismatch);
  bar0.poke(kSwScratch + 0x38, 0x00070000);
  s = check_fwsec_frts(bar0, 0xff00000);
  CHECK(s.check == NvVbiosFwsecCheck::CommandError && s.error == 7);
  bar0.poke(kSwScratch + 0x38, 0x0000ffff);
  bar0.poke(kWpr2High, 0);
  CHECK(check_fwsec_frts(bar0, 0xff00000).check == NvVbiosFwsecCheck::NoWpr2);
  CHECK(check_fwsec_sb(bar0).check == NvVbiosFwsecCheck::BootIncomplete);
  bar0.poke(0x118234, 0x3ff);
  CHECK(check_fwsec_sb(bar0).check == NvVbiosFwsecCheck::Ok);
  bar0.poke(kSwScratch + 0x54, 0x00010003);
  s = check_fwsec_sb(bar0);
  CHECK(s.check == NvVbiosFwsecCheck::CommandError && s.error == 3);
  CHECK(std::string(fwsec_check_name(NvVbiosFwsecCheck::NoWpr2)) == "no WPR2");
}

// Every parser over a prefix or a flipped image: a status, never a fault, and a layout that stays inside the image.
void exercise(const NvVbiosRom& rom) {
  NvVbiosFalconTable t;
  if (parse_falcon_table(rom, kFalcon, &t) != NvVbiosTableStatus::Ok) return;
  for (uint8_t type : {kFalconAppDevinit, kFalconAppPreOs}) {
    NvVbiosFalconApp a;
    NvVbiosPmuApp app;
    if (find_falcon_app(rom, t, type, &a) == NvVbiosTableStatus::Ok && read_pmu_app(rom, a.descriptor, &app) == NvVbiosTableStatus::Ok) {
      CHECK(app.boot.size() + app.code.size() + app.data.size() <= rom.data().size() * 3);
    }
  }
  NvVbiosFalconApp a;
  NvVbiosFwsecDescriptor d;
  NvVbiosFwsecLoad l;
  if (find_fwsec_app(rom, t, false, &a) == NvVbiosTableStatus::Ok && parse_fwsec_descriptor(rom, a.descriptor, &d) == NvVbiosTableStatus::Ok &&
      fwsec_load_layout(rom, d, &l) == NvVbiosTableStatus::Ok) {
    CHECK(l.image.size() <= rom.data().size());
    std::vector<uint8_t> dmem(0x1000, 0);
    NvVbiosFwsecDmem out;
    (void)prepare_fwsec_dmem(rom, d, l, 3, kFwsecCommandFrts, 0xff00000, kFrtsDefaultBytes, ByteView(dmem.data(), dmem.size()), &out);
  }
}

void test_truncation_and_flips() {
  Image im = firmware_image();
  for (size_t n = 0x1400; n <= 0x2c40; n += 0x31) {
    std::vector<uint8_t> cut(im.b.rom.begin(), im.b.rom.begin() + static_cast<long>(n));
    NvVbiosRom rom;
    if (rom.open(ConstByteView(cut.data(), cut.size())) == NvVbiosRomStatus::Ok) exercise(rom);
  }
  const uint32_t areas[][2] = {{kFalcon, 30}, {kDevinit, 0x30}, {kFwsec, kFwsecV3Bytes}, {kFwsec + kV3Size + 0x200, 0x20},
                               {kFwsec + kV3Size + 0x260, 0x10}};
  for (const auto& area : areas) {
    for (uint32_t byte = area[0]; byte < area[0] + area[1]; ++byte) {
      for (int bit = 0; bit < 8; ++bit) {
        std::vector<uint8_t> f = im.b.rom;
        f[phys(byte)] ^= static_cast<uint8_t>(1u << bit);
        NvVbiosRom rom;
        if (rom.open(ConstByteView(f.data(), f.size())) == NvVbiosRomStatus::Ok) exercise(rom);
      }
    }
  }
}

}  // namespace

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  test_falcon_table();
  test_pmu_app_and_uploads();
  test_devinit_run();
  test_fwsec_v3();
  test_fwsec_v2();
  test_checks();
  test_truncation_and_flips();
  if (g_failed != 0) {
    printf("NvVbiosFirmwareTest: %d check(s) FAILED\n", g_failed);
    return 1;
  }
  printf("NvVbiosFirmwareTest: all passed\n");
  return 0;
}
