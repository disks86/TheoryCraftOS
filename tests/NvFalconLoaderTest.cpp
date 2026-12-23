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

// The firmware file names (Falcon.md 8.1) and the HS image loaders (7.3, 7.4) of the NvFalcon unit against the falcon model of
// tests/FakeNvFalcon.hpp. The "firmware" of the model checks what an HS bootloader or the GA102 boot ROM would check (the descriptor in DMEM,
// the patched signature, the boot ROM parameters) and halts with the MAILBOX0 value the real one reports, so that a wrong signature index
// fails the way it does on hardware (checklist item 9: L2).
#include <stdio.h>
#include <string.h>
#include <memory>
#include <vector>
#include "FakeNvFalcon.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconFirmwareNames.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconHsLoader.hpp"

using namespace hardware::nv_falcon;
using drivertest::FakeNvFalcon;
using drivertest::FakeNvGpu;

static int g_failed;
#define CHECK(cond)                                                    \
  do {                                                                 \
    if (!(cond)) {                                                     \
      printf("FAILED line %d: %s\n", __LINE__, #cond);                 \
      ++g_failed;                                                      \
    }                                                                  \
  } while (0)

namespace {

struct File {
  std::vector<uint8_t> bytes;
  void put32(size_t at, uint32_t v) {
    if (bytes.size() < at + 4) bytes.resize(at + 4, 0);
    for (int i = 0; i < 4; ++i) bytes[at + i] = static_cast<uint8_t>(v >> (8 * i));
  }
  void fill(size_t at, size_t n, uint8_t seed) {
    if (bytes.size() < at + n) bytes.resize(at + n, 0);
    for (size_t i = 0; i < n; ++i) bytes[at + i] = static_cast<uint8_t>(seed + i);
  }
  ConstByteView view() const { return ConstByteView(bytes.data(), bytes.size()); }
};

uint32_t le32(const std::vector<uint8_t>& b, size_t at) {
  return uint32_t{b[at]} | (uint32_t{b[at + 1]} << 8) | (uint32_t{b[at + 2]} << 16) | (uint32_t{b[at + 3]} << 24);
}
uint64_t le64(const std::vector<uint8_t>& b, size_t at) { return le32(b, at) | (uint64_t{le32(b, at + 4)} << 32); }

bool no_violations(const FakeNvFalcon& falcon) {
  const auto list = falcon.violations();
  for (const auto& v : list) printf("  violation: %s\n", v.c_str());
  return list.empty();
}

NvFalconChip chip_of(uint32_t chipset) {
  NvFalconChip chip;
  (void)nv_falcon_chip(chipset, &chip);
  return chip;
}
NvFalconConfig config_for(uint32_t chipset, NvFalconEngine engine, NvFalconEngineSpec spec = {}) {
  NvFalconConfig config;
  if (nv_falcon_config(chip_of(chipset), engine, spec, &config) != NvFalconStatus::Ok) return NvFalconConfig{};
  return config;
}

// An HS v1 file (magic 0x10de): image at 0x100: non-secure 0..0x100, app 0 at 0x100 size 0x200, data at 0x400 size 0x100, signature at
// image 0x410 (DMEM 0x10); debug signature bytes 0xd0.., production 0xa0...
File hs_v1() {
  File f;
  f.put32(0x00, kBinMagicIndirect);
  f.put32(0x04, 1);
  f.put32(0x08, 0x600);
  f.put32(0x0c, 0x20);
  f.put32(0x10, 0x100);
  f.put32(0x14, 0x500);
  f.put32(0x20, 0x80);
  f.put32(0x24, 0x10);
  f.put32(0x28, 0x90);
  f.put32(0x2c, 0x10);
  f.put32(0x30, 0xa0);
  f.put32(0x34, 0xa4);
  f.put32(0x38, 0x40);
  f.put32(0x3c, 0x24);
  f.put32(0x40, 0);
  f.put32(0x44, 0x100);
  f.put32(0x48, 0x400);
  f.put32(0x4c, 0x100);
  f.put32(0x50, 2);
  f.put32(0x54, 0x100);
  f.put32(0x58, 0x300);
  f.put32(0x5c, 0x200);
  f.put32(0x60, 0x100);
  f.fill(0x80, 0x10, 0xd0);
  f.fill(0x90, 0x10, 0xa0);
  f.put32(0xa0, 0x410);
  f.put32(0xa4, 0);
  f.fill(0x100, 0x500, 0x01);
  return f;
}

// An HS v2 file: three 0x20-byte signatures (0x10.., 0x30.., 0x50..), metadata {fuse 5, engine SEC2, ucode 3}, image at 0x200: OS code
// 0..0x100, app 0 at 0x100 size 0x100, data at 0x200 size 0x100, signature at image 0x210 (DMEM 0x10).
File hs_v2() {
  File f;
  f.put32(0x00, kBinMagicIndirect);
  f.put32(0x04, 2);
  f.put32(0x08, 0x500);
  f.put32(0x0c, 0x20);
  f.put32(0x10, 0x200);
  f.put32(0x14, 0x300);
  f.put32(0x20, 0x100);
  f.put32(0x24, 0x60);
  f.put32(0x28, 0xc0);
  f.put32(0x2c, 0xc4);
  f.put32(0x30, 0xd0);
  f.put32(0x34, 12);
  f.put32(0x38, 0xc8);
  f.put32(0x3c, 0x60);
  f.put32(0x40, 0x24);
  f.put32(0x60, 0);
  f.put32(0x64, 0x100);
  f.put32(0x68, 0x200);
  f.put32(0x6c, 0x100);
  f.put32(0x70, 1);
  f.put32(0x74, 0x100);
  f.put32(0x78, 0x100);
  f.put32(0xc0, 0x210);
  f.put32(0xc4, 0);
  f.put32(0xc8, 3);
  f.put32(0xd0, 5);
  f.put32(0xd4, 1);
  f.put32(0xd8, 3);
  f.fill(0x100, 0x20, 0x10);
  f.fill(0x120, 0x20, 0x30);
  f.fill(0x140, 0x20, 0x50);
  f.fill(0x200, 0x300, 0x80);
  return f;
}

// --- Names (8.1)

void test_names() {
  NvFalconFirmwareNames names;
  CHECK(nv_falcon_firmware_names(chip_of(0x120), NvFalconFirmwareFile::AcrBootloader, &names) == NvFalconStatus::Ok);
  CHECK(names.count == 1 && names.names[0].equals("nvidia/gm200/acr/bl.bin"));
  CHECK(nv_falcon_firmware_names(chip_of(0x132), NvFalconFirmwareFile::Sec2Image, &names) == NvFalconStatus::Ok);
  CHECK(names.count == 2 && names.names[0].equals("nvidia/gp102/sec2/image-1.bin") && names.names[1].equals("nvidia/gp102/sec2/image.bin"));
  CHECK(nv_falcon_firmware_names(chip_of(0x137), NvFalconFirmwareFile::Sec2Sig, &names) == NvFalconStatus::Ok && names.count == 2);
  CHECK(nv_falcon_firmware_names(chip_of(0x138), NvFalconFirmwareFile::Sec2Desc, &names) == NvFalconStatus::Ok);
  CHECK(names.count == 1 && names.names[0].equals("nvidia/gp108/sec2/desc.bin"));
  CHECK(nv_falcon_firmware_names(chip_of(0x12b), NvFalconFirmwareFile::GpccsBootloader, &names) == NvFalconStatus::Unsupported && names.count == 0);
  CHECK(nv_falcon_firmware_names(chip_of(0x12b), NvFalconFirmwareFile::PmuImage, &names) == NvFalconStatus::Ok);
  CHECK(names.names[0].equals("nvidia/gm20b/pmu/image.bin"));
  CHECK(nv_falcon_firmware_names(chip_of(0x12b), NvFalconFirmwareFile::AcrUnload, &names) == NvFalconStatus::Unsupported);   // Tegra: none
  CHECK(nv_falcon_firmware_names(chip_of(0x130), NvFalconFirmwareFile::AcrUnload, &names) == NvFalconStatus::Ok);
  CHECK(nv_falcon_firmware_names(chip_of(0x0e4), NvFalconFirmwareFile::AcrLoad, &names) == NvFalconStatus::Unsupported);
  CHECK(nv_falcon_firmware_names(chip_of(0x162), NvFalconFirmwareFile::AcrLoad, &names) == NvFalconStatus::Unsupported);
  CHECK(nv_falcon_firmware_names(chip_of(0x162), NvFalconFirmwareFile::AcrAhesasc, &names) == NvFalconStatus::Ok);
  CHECK(names.names[0].equals("nvidia/tu102/acr/ucode_ahesasc.bin"));
  CHECK(nv_falcon_firmware_names(chip_of(0x172), NvFalconFirmwareFile::AcrBootloader, &names) == NvFalconStatus::Unsupported);
  CHECK(nv_falcon_firmware_names(chip_of(0x172), NvFalconFirmwareFile::FecsInst, &names) == NvFalconStatus::Unsupported);
  CHECK(nv_falcon_firmware_names(chip_of(0x174), NvFalconFirmwareFile::GrNetlist, &names) == NvFalconStatus::Ok);
  CHECK(names.names[0].equals("nvidia/ga104/gr/NET_img.bin"));
  CHECK(nv_falcon_firmware_names(chip_of(0x176), NvFalconFirmwareFile::Sec2HsBootloaderSig, &names) == NvFalconStatus::Ok);
  CHECK(nv_falcon_firmware_names(chip_of(0x166), NvFalconFirmwareFile::Sec2HsBootloaderSig, &names) == NvFalconStatus::Unsupported);
  CHECK(nv_falcon_firmware_names(chip_of(0x136), NvFalconFirmwareFile::NvdecScrubber, &names) == NvFalconStatus::Ok);
  CHECK(nv_falcon_firmware_names(chip_of(0x130), NvFalconFirmwareFile::NvdecScrubber, &names) == NvFalconStatus::Unsupported);
  CHECK(nv_falcon_firmware_names(chip_of(0x170), NvFalconFirmwareFile::Sec2Image, &names) == NvFalconStatus::Unsupported);   // GSP-RM only
  CHECK(nv_falcon_firmware_names(NvFalconChip{}, NvFalconFirmwareFile::AcrLoad, &names) == NvFalconStatus::BadArgument);
  CHECK(nv_falcon_firmware_names(chip_of(0x120), static_cast<NvFalconFirmwareFile>(200), &names) == NvFalconStatus::BadArgument);
  CHECK(nv_falcon_firmware_names(chip_of(0x120), NvFalconFirmwareFile::AcrLoad, nullptr) == NvFalconStatus::BadArgument);
  // The external (non-LS) GR images of the unsecured chips.
  CHECK(nv_falcon_external_gr_names(chip_of(0x0f1), NvFalconFirmwareFile::GpccsData, &names) == NvFalconStatus::Ok);
  CHECK(names.names[0].equals("nvidia/gk110b/gr/gpccs_data.bin"));
  CHECK(nv_falcon_external_gr_names(chip_of(0x120), NvFalconFirmwareFile::FecsInst, &names) == NvFalconStatus::Unsupported);
  CHECK(nv_falcon_external_gr_names(chip_of(0x0a3), NvFalconFirmwareFile::FecsInst, &names) == NvFalconStatus::Unsupported);
  CHECK(nv_falcon_external_gr_names(chip_of(0x0e4), NvFalconFirmwareFile::FecsBootloader, &names) == NvFalconStatus::BadArgument);
  // Every chip of the table has a code name.
  for (uint32_t c = 0; c < 0x200; ++c) {
    NvFalconChip chip;
    if (nv_falcon_chip(c, &chip)) CHECK(chip.name != nullptr && chip.name[0] != 0);
  }

  // Reading: the newer `-1` file first, the plain one otherwise.
  drivertest::DmaArena arena;
  ByteBuffer out(arena);
  const uint8_t a[4] = {1, 2, 3, 4}, b[2] = {9, 9};
  {
    const hardware::driver::MemoryFirmwareSource::Image files[] = {{"nvidia/gp104/sec2/desc.bin", ConstByteView(b, 2)},
                                                                   {"nvidia/gp104/sec2/desc-1.bin", ConstByteView(a, 4)}};
    hardware::driver::MemoryFirmwareSource source(files);
    uint32_t variant = 9;
    CHECK(nv_falcon_read_firmware(&source, chip_of(0x134), NvFalconFirmwareFile::Sec2Desc, out, &variant) == NvFalconStatus::Ok);
    CHECK(variant == 0 && out.size() == 4);
  }
  {
    const hardware::driver::MemoryFirmwareSource::Image files[] = {{"nvidia/gp104/sec2/desc.bin", ConstByteView(b, 2)}};
    hardware::driver::MemoryFirmwareSource source(files);
    uint32_t variant = 9;
    CHECK(nv_falcon_read_firmware(&source, chip_of(0x134), NvFalconFirmwareFile::Sec2Desc, out, &variant) == NvFalconStatus::Ok);
    CHECK(variant == 1 && out.size() == 2);
    CHECK(nv_falcon_read_firmware(&source, chip_of(0x134), NvFalconFirmwareFile::Sec2Image, out) == NvFalconStatus::NoFirmware);
    CHECK(nv_falcon_read_firmware(&source, chip_of(0x0e4), NvFalconFirmwareFile::Sec2Image, out) == NvFalconStatus::Unsupported);
  }
  CHECK(nv_falcon_read_firmware(nullptr, chip_of(0x134), NvFalconFirmwareFile::Sec2Desc, out) == NvFalconStatus::NoFirmware);
}

// --- BL DMEM descriptors

void test_bl_descriptors() {
  CHECK(nv_falcon_bl_desc_kind(chip_of(0x12b)) == NvFalconBlDescKind::Original);
  CHECK(nv_falcon_bl_desc_kind(chip_of(0x13b)) == NvFalconBlDescKind::Original);
  CHECK(nv_falcon_bl_desc_kind(chip_of(0x120)) == NvFalconBlDescKind::V1);
  CHECK(nv_falcon_bl_desc_kind(chip_of(0x137)) == NvFalconBlDescKind::V1);
  CHECK(nv_falcon_bl_desc_kind(chip_of(0x138)) == NvFalconBlDescKind::V2);
  CHECK(nv_falcon_bl_desc_kind(chip_of(0x140)) == NvFalconBlDescKind::V2);
  CHECK(nv_falcon_bl_desc_kind(chip_of(0x166)) == NvFalconBlDescKind::V2);
  NvFalconBlDesc d;
  d.ctx_dma = 1;
  d.code_dma_base = 0x123456789a00ull;
  d.non_sec_code_off = 0x11;
  d.non_sec_code_size = 0x22;
  d.sec_code_off = 0x33;
  d.sec_code_size = 0x44;
  d.code_entry_point = 0x55;
  d.data_dma_base = 0x123456789b00ull;
  d.data_size = 0x66;
  d.argc = 1;
  d.argv = 0x01000000;
  std::vector<uint8_t> out(100, 0xee);
  ByteView view(out.data(), out.size());
  CHECK(nv_falcon_encode_bl_desc(NvFalconBlDescKind::V1, d, view) == 76);
  CHECK(le32(out, 0x20) == 1 && le64(out, 0x24) == 0x123456789a00ull && le32(out, 0x2c) == 0x11 && le32(out, 0x30) == 0x22);
  CHECK(le32(out, 0x34) == 0x33 && le32(out, 0x38) == 0x44 && le32(out, 0x3c) == 0x55 && le64(out, 0x40) == 0x123456789b00ull);
  CHECK(le32(out, 0x48) == 0x66 && le32(out, 0) == 0 && out[76] == 0xee);
  CHECK(nv_falcon_encode_bl_desc(NvFalconBlDescKind::V2, d, view) == 84);
  CHECK(le32(out, 0x4c) == 1 && le32(out, 0x50) == 0x01000000 && le32(out, 0x48) == 0x66);
  CHECK(nv_falcon_encode_bl_desc(NvFalconBlDescKind::Original, d, view) == 76);
  CHECK(le32(out, 0x24) == 0x3456789a && le32(out, 0x44) == 0x12 && le32(out, 0x3c) == 0x3456789b && le32(out, 0x48) == 0x12);
  CHECK(le32(out, 0x28) == 0x11 && le32(out, 0x38) == 0x55 && le32(out, 0x40) == 0x66);
  d.data_dma_base += 4;
  CHECK(nv_falcon_encode_bl_desc(NvFalconBlDescKind::Original, d, view) == 0);   // not 256-byte aligned
  CHECK(nv_falcon_encode_bl_desc(NvFalconBlDescKind::V2, d, view.first(83)) == 0);
  CHECK(nv_falcon_encode_bl_desc(static_cast<NvFalconBlDescKind>(9), d, view) == 0);
}

// --- 7.3: HS v1 on a GP102-class SEC2

struct V1Rig {
  FakeNvGpu gpu{0x13200000};
  NvFalconConfig config;
  std::unique_ptr<FakeNvFalcon> model;
  std::unique_ptr<NvFalcon> falcon;
  File file = hs_v1();
  NvFalconHsImage image;
  explicit V1Rig(bool debug) {
    NvFalconEngineSpec spec;
    spec.ptop_base = 0x087000;
    config = config_for(0x132, NvFalconEngine::Sec2, spec);
    FakeNvFalcon::Options o;
    o.base = config.base;
    o.engine_reset = true;
    o.imem_bytes = 0x8000;
    o.dmem_bytes = 0x4000;
    o.debug_register = config.debug_register;
    o.debug_value = debug ? (1u << 20) : 0;
    model = std::make_unique<FakeNvFalcon>(gpu, o);
    falcon = std::make_unique<NvFalcon>(gpu.bar, gpu.time, config);
    (void)nv_falcon_parse_hs_v1(file.view(), &image);
  }
};

void test_hs_v1_direct() {
  V1Rig rig(true);
  std::vector<uint8_t> copy(rig.image.image.data(), rig.image.image.data() + rig.image.image.size());
  NvFalconHsV1Run run;
  run.image = &rig.image;
  run.image_bytes = ByteView(copy.data(), copy.size());
  run.boot.check_mailbox0 = true;
  run.boot.expected_mailbox0 = 0;
  run.boot.irqsclr = 0x10;
  FakeNvFalcon* model = rig.model.get();
  rig.model->on_start = [model](FakeNvFalcon& f) {
    // The HS code runs from what was loaded: non-secure at 0 (tag 0), secure at 0x100 (tag 1, secure), data with the debug signature.
    const bool ok = f.boot_vector_at_start() == 0 && f.imem_tag(0) == 0 && !f.imem_secure(0) && f.imem_tag(1) == 1 && f.imem_secure(1) &&
                    f.imem_secure(2) && f.dmem(0x10, 1)[0] == 0xd0 && f.dmem(0, 1)[0] == 0x01 + 0x00 && f.mailbox0_at_start() == kMailboxSentinel;
    (void)model;
    f.halt(ok ? 0 : 0xbad);
  };
  NvFalconBootResult result;
  CHECK(nv_falcon_run_hs_v1(*rig.falcon, run, &result) == NvFalconStatus::Ok && result.mailbox0 == 0);
  CHECK(copy[0x410] == 0xd0 && copy[0x41f] == 0xdf);   // the debug signature, patched into the copy
  CHECK(rig.model->imem(0, 0x100) == std::vector<uint8_t>(copy.begin(), copy.begin() + 0x100));
  CHECK(rig.model->imem(0x100, 0x200) == std::vector<uint8_t>(copy.begin() + 0x100, copy.begin() + 0x300));
  CHECK(rig.model->dmem(0, 0x100) == std::vector<uint8_t>(copy.begin() + 0x400, copy.begin() + 0x500));
  CHECK(rig.gpu.bar.writes_to(rig.config.base + 0x004).back() == 0x10);
  CHECK(rig.model->resets() >= 1 && no_violations(*rig.model));

  // The firmware reports a failure; then it never halts.
  rig.model->on_start = [](FakeNvFalcon& f) { f.halt(0x1d); };
  CHECK(nv_falcon_run_hs_v1(*rig.falcon, run, &result) == NvFalconStatus::FirmwareError && result.mailbox0 == 0x1d);
  run.boot.expected_mailbox0 = 0x1d;   // (the GP10x unload image's success value, 8.4)
  CHECK(nv_falcon_run_hs_v1(*rig.falcon, run, &result) == NvFalconStatus::Ok);
  rig.model->on_start = nullptr;
  CHECK(nv_falcon_run_hs_v1(*rig.falcon, run, &result) == NvFalconStatus::Timeout);

  // The production signature when forced; argument errors.
  run.force_production_signature = true;
  rig.model->on_start = [](FakeNvFalcon& f) { f.halt(f.dmem(0x10, 1)[0] == 0xa0 ? 0x1d : 0xbad); };
  CHECK(nv_falcon_run_hs_v1(*rig.falcon, run, &result) == NvFalconStatus::Ok && copy[0x410] == 0xa0);
  run.force_debug_signature = true;
  CHECK(nv_falcon_run_hs_v1(*rig.falcon, run, &result) == NvFalconStatus::BadArgument);
  run.force_debug_signature = false;
  run.image_bytes = ByteView(copy.data(), copy.size() - 1);
  CHECK(nv_falcon_run_hs_v1(*rig.falcon, run, &result) == NvFalconStatus::BadArgument);
  run.image = nullptr;
  CHECK(nv_falcon_run_hs_v1(*rig.falcon, run, &result) == NvFalconStatus::BadArgument);
  // A non-secure section that does not start on a block boundary cannot be tagged.
  NvFalconHsImage odd = rig.image;
  odd.non_secure.offset = 0x10;
  run.image = &odd;
  run.image_bytes = ByteView(copy.data(), copy.size());
  CHECK(nv_falcon_run_hs_v1(*rig.falcon, run, &result) == NvFalconStatus::BadImage);
  // A reset that fails stops the run before anything is loaded.
  run.image = &rig.image;
  rig.gpu.bar.set_dead(true);
  CHECK(nv_falcon_run_hs_v1(*rig.falcon, run, &result) != NvFalconStatus::Ok);
}

void test_hs_v1_bootloader() {
  V1Rig rig(false);
  hardware::driver::DmaBuffer buffer;
  CHECK(buffer.allocate(rig.gpu.arena, rig.image.image.size(), 4096, hardware::driver::DmaZone::Below4G));
  (void)buffer.view().first(rig.image.image.size()).copy_from(rig.image.image);
  std::vector<uint8_t> bl_code(0x180);
  for (size_t i = 0; i < bl_code.size(); ++i) bl_code[i] = static_cast<uint8_t>(0x40 + i);
  NvFalconHsBootloader bl;
  bl.start_tag = 0x7e;
  bl.code = ConstByteView(bl_code.data(), bl_code.size());
  NvFalconHsV1Run run;
  run.image = &rig.image;
  run.image_bytes = buffer.view();
  run.bootloader = &bl;
  run.desc_kind = NvFalconBlDescKind::V1;
  run.image_address = buffer.bus();
  run.boot.check_mailbox0 = true;
  const uint64_t address = buffer.bus();
  rig.model->on_start = [address](FakeNvFalcon& f) {
    // The HS bootloader: it finds its descriptor at DMEM 0 and DMAs the image itself.
    const std::vector<uint8_t> d = f.dmem(0, 76);
    bool ok = f.boot_vector_at_start() == 0x7e00 && f.imem_tag(0x7e00 / 256) == 0x7e && f.imem_tag(0x7f00 / 256) == 0x7f;
    ok &= le32(d, 0x20) == 1 && le64(d, 0x24) == address && le32(d, 0x2c) == 0 && le32(d, 0x30) == 0x100 && le32(d, 0x34) == 0x100;
    ok &= le32(d, 0x38) == 0x200 && le32(d, 0x3c) == 0 && le64(d, 0x40) == address + 0x400 && le32(d, 0x48) == 0x100;
    const uint8_t* image = reinterpret_cast<const uint8_t*>(le64(d, 0x24));
    ok &= image[0x410] == 0xa0 && image[0x41f] == 0xaf;   // production signature in memory
    f.halt(ok ? 0 : 0xbad);
  };
  NvFalconBootResult result;
  CHECK(nv_falcon_run_hs_v1(*rig.falcon, run, &result) == NvFalconStatus::Ok);
  CHECK(rig.model->imem(0x8000 - 0x200, 0x180) == bl_code && rig.model->imem(0x8000 - 0x80, 0x80) == std::vector<uint8_t>(0x80, 0));
  // Physical DMA through the descriptor's index 1: FBIF_CTL bit 7, DMACTL 0, TRANSCFG(1) = physical | coherent.
  CHECK((rig.gpu.bar.peek(rig.config.base + 0x624) & 0x80) && rig.gpu.bar.peek(rig.config.base + 0x604) == 5);
  CHECK(no_violations(*rig.model));

  // Through the ACR instance block instead.
  run.bind = true;
  run.instance_target = NvFalconInstanceTarget::Vram;
  run.instance_address = 0x5000;
  CHECK(nv_falcon_run_hs_v1(*rig.falcon, run, &result) == NvFalconStatus::Ok);
  CHECK((rig.model->bound_instance() & 0x0fffffff) == 0x5 && no_violations(*rig.model));
  run.instance_address = 0x5010;   // not 4 KiB aligned
  CHECK(nv_falcon_run_hs_v1(*rig.falcon, run, &result) == NvFalconStatus::BadArgument);
  run.bind = false;

  // GM20B / GP10B descriptors need 256-byte aligned addresses.
  run.desc_kind = NvFalconBlDescKind::Original;
  rig.model->on_start = [](FakeNvFalcon& f) { f.halt(0); };
  CHECK(nv_falcon_run_hs_v1(*rig.falcon, run, &result) == NvFalconStatus::Ok);
  const std::vector<uint8_t> d = rig.model->dmem(0, 76);
  CHECK(le32(d, 0x24) == static_cast<uint32_t>(address >> 8) && le32(d, 0x3c) == static_cast<uint32_t>((address + 0x400) >> 8));
  run.image_address = address + 0x10;
  CHECK(nv_falcon_run_hs_v1(*rig.falcon, run, &result) == NvFalconStatus::BadArgument);
  run.image_address = address;

  // A bootloader larger than IMEM, an empty one.
  std::vector<uint8_t> huge(0x8001);
  NvFalconHsBootloader big;
  big.start_tag = 0;
  big.code = ConstByteView(huge.data(), huge.size());
  run.bootloader = &big;
  CHECK(nv_falcon_run_hs_v1(*rig.falcon, run, &result) == NvFalconStatus::OutOfRange);
  NvFalconHsBootloader empty;
  run.bootloader = &empty;
  CHECK(nv_falcon_run_hs_v1(*rig.falcon, run, &result) == NvFalconStatus::BadImage);
}

// --- 7.4: HS v2 on a GA102 SEC2, with a boot ROM model

struct V2Rig {
  FakeNvGpu gpu{0x17200000};
  NvFalconConfig config;
  std::unique_ptr<FakeNvFalcon> model;
  std::unique_ptr<NvFalcon> falcon;
  File file = hs_v2();
  NvFalconHsImage image;
  hardware::driver::DmaBuffer buffer;
  V2Rig() {
    NvFalconEngineSpec spec;
    spec.enable_mask = 1u << 22;
    config = config_for(0x172, NvFalconEngine::Sec2, spec);
    FakeNvFalcon::Options o;
    o.base = config.base;
    o.falcon2 = config.falcon2;
    o.pmc_mask = spec.enable_mask;
    o.engine_reset = true;
    o.scrub = FakeNvFalcon::Scrub::Hwcfg2;
    o.ga102 = true;
    o.riscv = true;
    o.emem_bytes = 0x2000;
    o.security = 2;
    model = std::make_unique<FakeNvFalcon>(gpu, o);
    falcon = std::make_unique<NvFalcon>(gpu.bar, gpu.time, config);
    (void)nv_falcon_parse_hs_v2(file.view(), &image);
    (void)buffer.allocate(gpu.arena, 0x300, 4096, hardware::driver::DmaZone::Below4G);
    (void)buffer.view().first(image.image.size()).copy_from(image.image);
    // The boot ROM: the parameters in PFALCON2, then the signature at BROM_PARAADDR must be the one for the fused version (index 1 for fuse
    // version 4 of a version-5 image: bytes 0x30..).
    const uint32_t p2 = config.base + config.falcon2;
    drivertest::RegisterModel* bar = &gpu.bar;
    model->on_start = [this, p2, bar](FakeNvFalcon& f) {
      bool ok = bar->peek(p2 + 0x180) == 1 && bar->peek(p2 + 0x19c) == 1 && bar->peek(p2 + 0x198) == 3 && bar->peek(p2 + 0x210) == 0x10;
      ok &= f.boot_vector_at_start() == 0x100 && f.imem_tag(0) == 1 && f.imem_secure(0);
      const std::vector<uint8_t> sig = f.dmem(static_cast<uint32_t>(bar->peek(p2 + 0x210)), 0x20);
      ok &= sig.size() == 0x20 && sig[0] == expected_first && sig[0x1f] == static_cast<uint8_t>(expected_first + 0x1f);
      ok &= f.imem(0, 0x100) == std::vector<uint8_t>(file.bytes.begin() + 0x300, file.bytes.begin() + 0x400);
      f.halt(ok ? 0 : 0x0bad0001);
    };
  }
  uint8_t expected_first = 0x30;
};

void test_hs_v2() {
  V2Rig rig;
  rig.gpu.bar.poke(0x824148, 0x000f);   // SEC2 ucode 3: fuse version 4
  NvFalconHsV2Run run;
  run.image = &rig.image;
  run.image_bytes = rig.buffer.view();
  run.boot.check_mailbox0 = true;
  NvFalconBootResult result;
  CHECK(nv_falcon_run_hs_v2(*rig.falcon, run, &result) == NvFalconStatus::Ok && result.mailbox0 == 0);
  CHECK(rig.gpu.bar.read_count(0x824148) == 1);
  CHECK((rig.gpu.bar.peek(rig.config.base + 0x624) & 0x80) && rig.gpu.bar.peek(rig.config.base + 0x600) == 5);
  const uint32_t p2 = rig.config.base + rig.config.falcon2;
  using W = drivertest::RegisterModel::Write;
  CHECK(rig.gpu.bar.wrote_in_order({W{p2 + 0x210, 0x10}, W{p2 + 0x19c, 1}, W{p2 + 0x198, 3}, W{p2 + 0x180, 1}, W{rig.config.base + 0x104, 0x100}}));
  CHECK(no_violations(*rig.model));

  // L2: a signature the fuse does not select fails in the boot ROM with a nonzero MAILBOX0.
  run.fuse_version_known = true;
  run.fuse_version = 3;   // index 2: bytes 0x50..
  CHECK(nv_falcon_run_hs_v2(*rig.falcon, run, &result) == NvFalconStatus::FirmwareError && result.mailbox0 == 0x0bad0001);
  rig.expected_first = 0x50;
  CHECK(nv_falcon_run_hs_v2(*rig.falcon, run, &result) == NvFalconStatus::Ok);
  // Fuse version 0: the last signature.
  run.fuse_version = 0;
  CHECK(nv_falcon_run_hs_v2(*rig.falcon, run, &result) == NvFalconStatus::Ok);
  // A fuse newer than the image: no signature, nothing started.
  const uint32_t starts = rig.model->starts();
  run.fuse_version = 6;
  CHECK(nv_falcon_run_hs_v2(*rig.falcon, run, &result) == NvFalconStatus::NoSignature && rig.model->starts() == starts);
  run.fuse_version = 1;   // index 4 of 3
  CHECK(nv_falcon_run_hs_v2(*rig.falcon, run, &result) == NvFalconStatus::NoSignature);
  run.fuse_version_known = false;
  rig.gpu.bar.poke(0x824148, 0xbadf1100);   // the fuse read is blocked
  CHECK(nv_falcon_run_hs_v2(*rig.falcon, run, &result) == NvFalconStatus::PrivBlocked);
  run.fuse_version_known = true;
  run.fuse_version = 4;

  // Argument and image errors.
  run.image_bytes = rig.buffer.view().first(0x2ff);
  CHECK(nv_falcon_run_hs_v2(*rig.falcon, run, &result) == NvFalconStatus::BadArgument);
  run.image_bytes = rig.buffer.view();
  NvFalconHsImage odd = rig.image;
  odd.data.offset = 0x210;
  run.image = &odd;
  CHECK(nv_falcon_run_hs_v2(*rig.falcon, run, &result) == NvFalconStatus::BadImage);
  NvFalconHsImage v1 = rig.image;
  v1.version = 1;
  run.image = &v1;
  CHECK(nv_falcon_run_hs_v2(*rig.falcon, run, &result) == NvFalconStatus::BadArgument);
  run.image = &rig.image;
  // A falcon without a PFALCON2 window has no boot ROM parameters.
  NvFalconConfig plain = rig.config;
  plain.falcon2 = 0;
  NvFalcon no_p2(rig.gpu.bar, rig.gpu.time, plain);
  CHECK(nv_falcon_run_hs_v2(no_p2, run, &result) == NvFalconStatus::Unsupported);
  // The boot ROM never halts.
  rig.model->on_start = nullptr;
  CHECK(nv_falcon_run_hs_v2(*rig.falcon, run, &result) == NvFalconStatus::Timeout);
}

}  // namespace

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  test_names();
  test_bl_descriptors();
  test_hs_v1_direct();
  test_hs_v1_bootloader();
  test_hs_v2();
  if (g_failed) {
    printf("NvFalconLoaderTest: %d failed\n", g_failed);
    return 1;
  }
  printf("NvFalconLoaderTest: all passed\n");
  return 0;
}
