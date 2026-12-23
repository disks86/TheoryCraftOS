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

// The ACR of the NvFalcon unit (Falcon.md 8.4 to 8.6): the chip table, the WPR image byte for byte in every format (offsets worked out
// here from the document's alignment rules and Falcon.Structures.md, not from the builder), the ACR descriptor, the allocation and the
// location check, and the HS load and unload runs against the falcon model of tests/FakeNvFalcon.hpp. The model's "HS ACR" reads the ACR
// descriptor where the real one does (in the data the bootloader DMAs, or in DMEM after the GA102 DMA) and programs the memory
// controller's WPR registers from it, so a descriptor in the wrong place, a wrong region or a failed step shows up as the hardware
// would show it.
#include <stdio.h>
#include <string.h>
#include <memory>
#include <vector>
#include "FakeNvFalcon.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconAcr.hpp"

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

uint32_t le32(const uint8_t* b) { return uint32_t{b[0]} | (uint32_t{b[1]} << 8) | (uint32_t{b[2]} << 16) | (uint32_t{b[3]} << 24); }
uint32_t le32(const std::vector<uint8_t>& b, size_t at) { return le32(b.data() + at); }
uint16_t le16(const std::vector<uint8_t>& b, size_t at) { return static_cast<uint16_t>(b[at] | (b[at + 1] << 8)); }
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
NvFalconAcrChip acr_of(uint32_t chipset) {
  NvFalconAcrChip acr;
  (void)nv_falcon_acr_chip(chip_of(chipset), &acr);
  return acr;
}
NvFalconConfig config_for(uint32_t chipset, NvFalconEngine engine, NvFalconEngineSpec spec = {}) {
  NvFalconConfig config;
  if (nv_falcon_config(chip_of(chipset), engine, spec, &config) != NvFalconStatus::Ok) return NvFalconConfig{};
  return config;
}

// --- LS images

// An LS image of 0x1800 bytes: bootloader 0..0x100, app at 0x100 (0x1000 bytes: resident code 0..0x800, resident data 0x800..0xc00).
struct LsFirmware {
  std::vector<uint8_t> image;
  std::vector<uint8_t> signature;
  std::vector<uint8_t> pkc;
  NvFalconLsImage ls;
  LsFirmware(uint32_t falcon_id, uint8_t signature_version, NvFalconLsLoader loader, uint8_t seed) {
    image.resize(0x1800);
    for (size_t i = 0; i < image.size(); ++i) image[i] = static_cast<uint8_t>(seed + i);
    const size_t sizes[3] = {76, 192, 2248};
    signature.assign(sizes[signature_version], 0);
    for (size_t i = 0; i < 0x20; ++i) signature[i] = static_cast<uint8_t>(0xa0 + seed + i);   // the keys
    if (signature_version == 2) {
      for (size_t i = 0x08; i < 0x10; ++i) signature[i] = 0;
      signature[0x08] = static_cast<uint8_t>(falcon_id);
      signature[0x0c] = 1;
      signature[0x880] = 0x31;   // ls_ucode_version
    } else {
      signature[0x40] = 1;
      signature[0x48] = static_cast<uint8_t>(falcon_id);
      if (signature_version == 1) signature[0x50] = 0x21;   // version
    }
    ls.falcon_id = falcon_id;
    ls.loader = loader;
    (void)nv_falcon_parse_lsf_signature(ConstByteView(signature.data(), signature.size()), &ls.signature);
    NvFalconLsDesc& d = ls.desc;
    d.bootloader_start_offset = 0;
    d.bootloader_size = 0xe0;
    d.bootloader_size_aligned = 0x100;
    d.bootloader_imem_offset = 0xfd00;
    d.app_start_offset = 0x100;
    d.app_size = 0x1000;
    d.app_imem_entry = 0x40;
    d.app_resident_code_offset = 0;
    d.app_resident_code_size = 0x7f0;
    d.app_resident_data_offset = 0x800;
    d.app_resident_data_size = 0x3f8;
    d.app_imem_offset = 0x0;
    d.app_dmem_offset = 0x0;
    d.ucode_size = 0x900;
    d.data_size = 0x400;
    ls.image = ConstByteView(image.data(), image.size());
  }
};

// --- The chip table (8.4)

void test_chip_table() {
  NvFalconAcrChip a;
  CHECK(nv_falcon_acr_chip(chip_of(0x120), &a) == NvFalconStatus::Ok);
  CHECK(a.format == NvFalconWprFormat::V0 && a.load_steps == 1 && a.load[0].falcon == NvFalconEngine::Pmu && a.load[0].has_bootloader);
  CHECK(a.load[0].bootloader == NvFalconFirmwareFile::AcrBootloader && a.load[0].image == NvFalconFirmwareFile::AcrLoad && a.load[0].mailbox0_ok == 0);
  CHECK(a.load[0].irqsclr == 0x10 && a.has_unload && a.unload.image == NvFalconFirmwareFile::AcrUnload && a.unload.irqsclr == 0x10);
  CHECK(a.bootstrap_owner == kLsfPmu && !a.lazy_bootstrap && a.direct_gr_boot && !a.tegra && !a.shadow && !a.acr_desc_v1);
  CHECK(nv_falcon_acr_chip(chip_of(0x130), &a) == NvFalconStatus::Ok && a.direct_gr_boot);   // GP100
  CHECK(nv_falcon_acr_chip(chip_of(0x12b), &a) == NvFalconStatus::Ok && a.tegra && !a.has_unload && !a.direct_gr_boot && a.load[0].irqsclr == 0x10);
  CHECK(nv_falcon_acr_chip(chip_of(0x13b), &a) == NvFalconStatus::Ok && a.tegra && a.format == NvFalconWprFormat::V0);
  CHECK(nv_falcon_acr_chip(chip_of(0x134), &a) == NvFalconStatus::Ok);
  CHECK(a.format == NvFalconWprFormat::V1 && a.load[0].falcon == NvFalconEngine::Sec2 && a.load[0].irqsclr == 0x10 && a.bootstrap_owner == kLsfSec2);
  CHECK(a.unload.falcon == NvFalconEngine::Pmu && a.unload.bootloader == NvFalconFirmwareFile::AcrUnloadBootloader && a.unload.mailbox0_ok == 0x1d);
  CHECK(a.unload.irqsclr == 0x10 && a.shadow && a.acr_desc_v1 && !a.lazy_bootstrap);
  CHECK(nv_falcon_acr_chip(chip_of(0x138), &a) == NvFalconStatus::Ok && a.unload.mailbox0_ok == 0x1d);   // GP108: same table
  CHECK(nv_falcon_acr_chip(chip_of(0x140), &a) == NvFalconStatus::Ok && a.unload.mailbox0_ok == 0 && a.unload.irqsclr == 0 && a.load[0].irqsclr == 0x10);
  CHECK(nv_falcon_acr_chip(chip_of(0x168), &a) == NvFalconStatus::Ok);
  CHECK(a.load_steps == 2 && a.load[0].falcon == NvFalconEngine::Sec2 && a.load[0].image == NvFalconFirmwareFile::AcrAhesasc);
  CHECK(a.load[1].falcon == NvFalconEngine::Gsp && a.load[1].image == NvFalconFirmwareFile::AcrAsb && a.load[1].has_bootloader && !a.load[1].hs_v2);
  CHECK(a.load[0].irqsclr == 0 && a.unload.falcon == NvFalconEngine::Pmu && a.bootstrap_owner == kLsfGspLite && a.lazy_bootstrap);
  CHECK(nv_falcon_acr_chip(chip_of(0x174), &a) == NvFalconStatus::Ok);
  CHECK(a.format == NvFalconWprFormat::V2 && a.load_steps == 2 && a.load[0].hs_v2 && !a.load[0].has_bootloader && a.load[1].hs_v2);
  CHECK(a.unload.falcon == NvFalconEngine::Sec2 && a.unload.hs_v2 && a.wpr2_registers && a.lazy_bootstrap);
  CHECK(nv_falcon_acr_chip(chip_of(0x117), &a) == NvFalconStatus::Unsupported);
  CHECK(nv_falcon_acr_chip(chip_of(0x170), &a) == NvFalconStatus::Unsupported);
  CHECK(nv_falcon_acr_chip(chip_of(0x180), &a) == NvFalconStatus::Unsupported);
  CHECK(nv_falcon_acr_chip(NvFalconChip{}, &a) == NvFalconStatus::BadArgument);

  NvFalconLsLoader l;
  CHECK(nv_falcon_ls_loader(chip_of(0x120), kLsfFecs, 0, &l) == NvFalconStatus::Ok && l == NvFalconLsLoader::GrBlDmemV1);
  CHECK(nv_falcon_ls_loader(chip_of(0x12b), kLsfGpccs, 0, &l) == NvFalconStatus::Ok && l == NvFalconLsLoader::GrBlDmemOriginal);
  CHECK(nv_falcon_ls_loader(chip_of(0x12b), kLsfPmu, 0, &l) == NvFalconStatus::Ok && l == NvFalconLsLoader::PmuLoaderConfig);
  CHECK(nv_falcon_ls_loader(chip_of(0x120), kLsfPmu, 0, &l) == NvFalconStatus::Unsupported);
  CHECK(nv_falcon_ls_loader(chip_of(0x138), kLsfFecs, 0, &l) == NvFalconStatus::Ok && l == NvFalconLsLoader::GrBlDmemV2);
  CHECK(nv_falcon_ls_loader(chip_of(0x132), kLsfSec2, 1, &l) == NvFalconStatus::Ok && l == NvFalconLsLoader::Sec2LoaderConfigV1);
  CHECK(nv_falcon_ls_loader(chip_of(0x132), kLsfSec2, 0, &l) == NvFalconStatus::Ok && l == NvFalconLsLoader::Sec2BlDmemV2);
  CHECK(nv_falcon_ls_loader(chip_of(0x138), kLsfSec2, 1, &l) == NvFalconStatus::Ok && l == NvFalconLsLoader::Sec2BlDmemV2);
  CHECK(nv_falcon_ls_loader(chip_of(0x120), kLsfSec2, 0, &l) == NvFalconStatus::Unsupported);
  CHECK(nv_falcon_ls_loader(chip_of(0x172), kLsfNvdec, 0, &l) == NvFalconStatus::Unsupported);
  CHECK(nv_falcon_ls_loader(chip_of(0x0e4), kLsfFecs, 0, &l) == NvFalconStatus::Unsupported);
  CHECK(nv_falcon_lsb_flags(chip_of(0x120), kLsfFecs) == 0 && nv_falcon_lsb_flags(chip_of(0x120), kLsfGpccs) == kLsbForcePrivLoad);
  CHECK(nv_falcon_lsb_flags(chip_of(0x12b), kLsfPmu) == kLsbDmactlReqCtx && nv_falcon_lsb_flags(chip_of(0x172), kLsfSec2) == 0);
}

// --- The WPR image (8.5)

// Checks the LSB tail of a V0/V1 header at `lsb` (signature of `sig_bytes` first).
void check_tail(const std::vector<uint8_t>& b, uint32_t lsb, uint32_t sig_bytes, const LsFirmware& f, uint32_t img, uint32_t bld, uint32_t flags) {
  const uint32_t t = lsb + sig_bytes;
  CHECK(std::vector<uint8_t>(b.begin() + lsb, b.begin() + lsb + sig_bytes) == f.signature);
  CHECK(le32(b, t + 0x00) == img && le32(b, t + 0x04) == 0x900 && le32(b, t + 0x08) == 0x400 && le32(b, t + 0x0c) == 0x100);
  CHECK(le32(b, t + 0x10) == 0xfd00 && le32(b, t + 0x14) == bld && le32(b, t + 0x18) == 0x100 && le32(b, t + 0x1c) == 0x100);
  CHECK(le32(b, t + 0x20) == 0x7f0 && le32(b, t + 0x24) == 0x900 && le32(b, t + 0x28) == 0x3f8 && le32(b, t + 0x2c) == flags);
  CHECK(std::vector<uint8_t>(b.begin() + img, b.begin() + img + 0x1800) == f.image);
}

void test_wpr_v0_gm200() {
  LsFirmware fecs(kLsfFecs, 0, NvFalconLsLoader::GrBlDmemV1, 0x10);
  LsFirmware gpccs(kLsfGpccs, 0, NvFalconLsLoader::GrBlDmemV1, 0x20);
  gpccs.ls.flags = kLsbForcePrivLoad;
  NvFalconWprBuilder w;
  CHECK(w.add(fecs.ls) == NvFalconStatus::BadArgument);   // before begin()
  CHECK(w.begin(chip_of(0x120)) == NvFalconStatus::Ok);
  CHECK(w.add(fecs.ls) == NvFalconStatus::Ok && w.add(gpccs.ls) == NvFalconStatus::Ok);
  uint32_t size = 0;
  CHECK(w.layout(&size) == NvFalconStatus::Ok);
  // 11 x 20 = 220 -> 0x100; FECS: LSB 0x100 (124 bytes), image 0x1000 (0x1800), descriptor 0x2800 (76 -> 0x100); GPCCS: LSB 0x2900, image
  // 0x3000, descriptor 0x4800; end 0x4900.
  CHECK(size == 0x4900 && w.lsb_offset(0) == 0x100 && w.image_offset(0) == 0x1000 && w.descriptor_offset(0) == 0x2800);
  CHECK(w.lsb_offset(1) == 0x2900 && w.image_offset(1) == 0x3000 && w.descriptor_offset(1) == 0x4800);
  std::vector<uint8_t> b(size, 0xee);
  CHECK(w.write(ByteView(b.data(), b.size())) == NvFalconStatus::Ok);
  CHECK(le32(b, 0) == kLsfFecs && le32(b, 4) == 0x100 && le32(b, 8) == kLsfPmu && le32(b, 12) == 0 && le32(b, 16) == 1);
  CHECK(le32(b, 20) == kLsfGpccs && le32(b, 24) == 0x2900 && le32(b, 36) == 1);
  CHECK(le32(b, 40) == 0xffffffffu && le32(b, 44) == 0 && b[0xff] == 0);
  check_tail(b, 0x100, 76, fecs, 0x1000, 0x2800, 0);
  check_tail(b, 0x2900, 76, gpccs, 0x3000, 0x4800, kLsbForcePrivLoad);
  // flcn_bl_dmem_desc_v1 with WPR-relative byte addresses: code = image + app start + resident code offset, data likewise.
  CHECK(le32(b, 0x2800 + 0x20) == 0 && le64(b, 0x2800 + 0x24) == 0x1100 && le32(b, 0x2800 + 0x2c) == 0 && le32(b, 0x2800 + 0x30) == 0x7f0);
  CHECK(le32(b, 0x2800 + 0x3c) == 0x40 && le64(b, 0x2800 + 0x40) == 0x1900 && le32(b, 0x2800 + 0x48) == 0x3f8 && b[0x2800 + 0x4c] == 0);
  // Patched by the WPR start once it is known.
  CHECK(w.patch(ByteView(b.data(), b.size()), 0x80000000ull) == NvFalconStatus::Ok);
  CHECK(le64(b, 0x2800 + 0x24) == 0x80001100ull && le64(b, 0x2800 + 0x40) == 0x80001900ull && le64(b, 0x4800 + 0x24) == 0x80003100ull);
  CHECK(le32(b, 0x100 + 76) == 0x1000);   // (the LSB offsets stay blob-relative)

  // Errors: a repeated falcon, a wrong signature version, an app outside its image, a blob too small, before layout.
  CHECK(w.add(fecs.ls) == NvFalconStatus::BadArgument);
  LsFirmware v1sig(kLsfNvdec, 1, NvFalconLsLoader::GrBlDmemV1, 0);
  CHECK(w.add(v1sig.ls) == NvFalconStatus::BadImage);
  LsFirmware outside(kLsfNvdec, 0, NvFalconLsLoader::GrBlDmemV1, 0);
  outside.ls.desc.app_size = 0x1701;
  CHECK(w.add(outside.ls) == NvFalconStatus::BadImage);
  LsFirmware mismatch(kLsfNvdec, 0, NvFalconLsLoader::GrBlDmemV1, 0);
  mismatch.ls.falcon_id = kLsfNvenc0;   // the signature names NVDEC
  CHECK(w.add(mismatch.ls) == NvFalconStatus::BadImage);
  LsFirmware invalid(kLsfIdEnd, 0, NvFalconLsLoader::GrBlDmemV1, 0);
  CHECK(w.add(invalid.ls) == NvFalconStatus::BadArgument);
  CHECK(w.write(ByteView(b.data(), size - 1)) == NvFalconStatus::OutOfRange);
  NvFalconWprBuilder fresh;
  CHECK(fresh.begin(chip_of(0x120)) == NvFalconStatus::Ok && fresh.write(ByteView(b.data(), b.size())) == NvFalconStatus::BadArgument);
  CHECK(fresh.begin(chip_of(0x0e4)) == NvFalconStatus::Unsupported);
  // Ten images fill the eleven header slots (the eleventh is the terminator).
  NvFalconWprBuilder full;
  CHECK(full.begin(chip_of(0x120)) == NvFalconStatus::Ok);
  std::vector<std::unique_ptr<LsFirmware>> many;
  for (uint32_t id = 0; id < 11; ++id) {
    many.push_back(std::make_unique<LsFirmware>(id, 0, NvFalconLsLoader::GrBlDmemV1, static_cast<uint8_t>(id)));
    CHECK(full.add(many.back()->ls) == (id < 10 ? NvFalconStatus::Ok : NvFalconStatus::OutOfRange));
  }
  CHECK(full.count() == 10);
}

void test_wpr_v0_tegra() {
  LsFirmware pmu(kLsfPmu, 0, NvFalconLsLoader::PmuLoaderConfig, 0x30);
  pmu.ls.flags = kLsbDmactlReqCtx;
  pmu.ls.dmem_bytes = 0x10000;
  LsFirmware fecs(kLsfFecs, 0, NvFalconLsLoader::GrBlDmemOriginal, 0x40);
  NvFalconWprBuilder w;
  CHECK(w.begin(chip_of(0x12b)) == NvFalconStatus::Ok && w.add(pmu.ls) == NvFalconStatus::Ok && w.add(fecs.ls) == NvFalconStatus::Ok);
  uint32_t size = 0;
  CHECK(w.layout(&size) == NvFalconStatus::Ok && size == 0x4900);
  std::vector<uint8_t> b(size);
  const uint64_t start = 0x12345600000ull;   // above 2^40: the *1 words carry bits 63:40
  CHECK(w.write(ByteView(b.data(), b.size()), start) == NvFalconStatus::Ok);
  CHECK(le32(b, 0) == kLsfPmu && le32(b, 8) == kLsfPmu && le32(b, 20) == kLsfFecs);
  check_tail(b, 0x100, 76, pmu, 0x1000, 0x2800, kLsbDmactlReqCtx);
  // loader_config: bases are (address >> 8), argv = DMEM size - 44, argc 1, overlay = code.
  const uint64_t code = (start + 0x1100) >> 8, data = (start + 0x1900) >> 8;
  const uint32_t d = 0x2800;
  CHECK(le32(b, d + 0x00) == 0 && le32(b, d + 0x04) == static_cast<uint32_t>(code) && le32(b, d + 0x08) == 0x1000 && le32(b, d + 0x0c) == 0x7f0);
  CHECK(le32(b, d + 0x10) == 0x40 && le32(b, d + 0x14) == static_cast<uint32_t>(data) && le32(b, d + 0x18) == 0x3f8);
  CHECK(le32(b, d + 0x1c) == static_cast<uint32_t>(code) && le32(b, d + 0x20) == 1 && le32(b, d + 0x24) == 0x10000 - 44);
  CHECK(le32(b, d + 0x28) == static_cast<uint32_t>(code >> 32) && le32(b, d + 0x2c) == static_cast<uint32_t>(data >> 32) && le32(b, d + 0x30) == 1);
  CHECK(code >> 32 == 1);   // bits 63:40 of 0x123456xxxxx
  // FECS: the original flcn_bl_dmem_desc.
  CHECK(le32(b, 0x4800 + 0x24) == static_cast<uint32_t>((start + 0x3100) >> 8) && le32(b, 0x4800 + 0x44) == 1);
  // A base that is not 256-byte aligned cannot be written as address >> 8.
  CHECK(w.patch(ByteView(b.data(), b.size()), start + 0x10) == NvFalconStatus::BadImage);
  LsFirmware tiny(kLsfGpccs, 0, NvFalconLsLoader::PmuLoaderConfig, 0);
  tiny.ls.dmem_bytes = 40;
  CHECK(w.add(tiny.ls) == NvFalconStatus::BadArgument);
}

void test_wpr_v1() {
  // GP102 with the original SEC2 images: loader_config_v1; FECS flcn_bl_dmem_desc_v1.
  LsFirmware sec2(kLsfSec2, 1, NvFalconLsLoader::Sec2LoaderConfigV1, 0x50);
  LsFirmware fecs(kLsfFecs, 1, NvFalconLsLoader::GrBlDmemV1, 0x60);
  NvFalconWprBuilder w;
  CHECK(w.begin(chip_of(0x132)) == NvFalconStatus::Ok && w.add(sec2.ls) == NvFalconStatus::Ok && w.add(fecs.ls) == NvFalconStatus::Ok);
  uint32_t size = 0;
  // 11 x 24 = 264 -> 0x200, sub-WPR 0x100 -> 0x300; SEC2: LSB 0x300 (240), image 0x1000, descriptor 0x2800 (56 -> 0x100); FECS: LSB
  // 0x2900, image 0x3000, descriptor 0x4800.
  CHECK(w.layout(&size) == NvFalconStatus::Ok && size == 0x4900 && w.lsb_offset(0) == 0x300 && w.lsb_offset(1) == 0x2900);
  std::vector<uint8_t> b(size, 0xee);
  CHECK(w.write(ByteView(b.data(), b.size()), 0x200000000ull) == NvFalconStatus::Ok);
  CHECK(le32(b, 0) == kLsfSec2 && le32(b, 4) == 0x300 && le32(b, 8) == kLsfSec2 && le32(b, 12) == 0 && le32(b, 16) == 0x21 && le32(b, 20) == 1);
  CHECK(le32(b, 24) == kLsfFecs && le32(b, 48) == 0xffffffffu);
  CHECK(le32(b, 0x200) == 0);   // GP102 leaves the sub-WPR area empty
  check_tail(b, 0x300, 192, sec2, 0x1000, 0x2800, 0);
  const uint32_t d = 0x2800;
  CHECK(le32(b, d + 0x04) == 6 && le64(b, d + 0x08) == 0x200001100ull && le32(b, d + 0x10) == 0x1000 && le32(b, d + 0x14) == 0x7f0);
  CHECK(le32(b, d + 0x18) == 0x40 && le64(b, d + 0x1c) == 0x200001900ull && le32(b, d + 0x24) == 0x3f8 && le64(b, d + 0x28) == 0x200001100ull);
  CHECK(le32(b, d + 0x30) == 1 && le32(b, d + 0x34) == 0x01000000);
  CHECK(le64(b, 0x4800 + 0x24) == 0x200003100ull);

  // TU102: GSP-lite owns every falcon lazily, the sub-WPR list is terminated, SEC2 takes flcn_bl_dmem_desc_v2.
  LsFirmware sec2b(kLsfSec2, 1, NvFalconLsLoader::Sec2BlDmemV2, 0x70);
  LsFirmware gpccs(kLsfGpccs, 1, NvFalconLsLoader::GrBlDmemV2, 0x80);
  gpccs.ls.flags = kLsbForcePrivLoad;
  NvFalconWprBuilder t;
  CHECK(t.begin(chip_of(0x162)) == NvFalconStatus::Ok && t.add(sec2b.ls) == NvFalconStatus::Ok && t.add(gpccs.ls) == NvFalconStatus::Ok);
  CHECK(t.layout(&size) == NvFalconStatus::Ok && size == 0x4900);
  std::vector<uint8_t> c(size);
  CHECK(t.write(ByteView(c.data(), c.size())) == NvFalconStatus::Ok);
  CHECK(le32(c, 8) == kLsfGspLite && le32(c, 12) == 1 && le32(c, 32) == kLsfGspLite && le32(c, 36) == 1 && le32(c, 0x200) == 0xffffffffu);
  CHECK(le32(c, 0x2800 + 0x20) == 6 && le64(c, 0x2800 + 0x24) == 0x1100 && le32(c, 0x2800 + 0x2c) == 0 && le32(c, 0x2800 + 0x30) == 0x7f0);
  CHECK(le32(c, 0x2800 + 0x3c) == 0x40 && le64(c, 0x2800 + 0x40) == 0x1900 && le32(c, 0x2800 + 0x4c) == 1 && le32(c, 0x2800 + 0x50) == 0x01000000);
  CHECK(le32(c, 0x4800 + 0x20) == 0 && le32(c, 0x4800 + 0x4c) == 0 && le32(c, 0x4800 + 0x50) == 0);   // GR: argc/argv 0
  check_tail(c, 0x2900, 192, gpccs, 0x3000, 0x4800, kLsbForcePrivLoad);
}

void test_wpr_v2() {
  LsFirmware sec2(kLsfSec2, 2, NvFalconLsLoader::Sec2BlDmemV2, 0x90);
  sec2.ls.desc.secure_bootloader = 1;
  sec2.ls.desc.app_imem_offset = 0x300;
  sec2.ls.desc.app_dmem_offset = 0x500;
  sec2.pkc.assign(384, 0);
  for (size_t i = 0; i < sec2.pkc.size(); ++i) sec2.pkc[i] = static_cast<uint8_t>(i * 3);
  sec2.ls.engid_mask = 1;
  sec2.ls.ucode_id = 2;
  sec2.ls.fuse_version = 3;
  LsFirmware fecs(kLsfFecs, 2, NvFalconLsLoader::GrBlDmemV2, 0xa0);
  NvFalconWprBuilder w;
  CHECK(w.begin(chip_of(0x172)) == NvFalconStatus::Ok);
  CHECK(w.add(sec2.ls) == NvFalconStatus::BadImage);   // a secure bootloader needs its PKC signature
  sec2.ls.pkc_signature = ConstByteView(sec2.pkc.data(), sec2.pkc.size());
  CHECK(w.add(sec2.ls) == NvFalconStatus::Ok && w.add(fecs.ls) == NvFalconStatus::Ok);
  uint32_t size = 0;
  // 21 x 32 = 672 -> 0x300, sub-WPR 0x100 -> 0x400; SEC2: LSB 0x400 (4944 -> 0x1750), image 0x2000, descriptor 0x3800; FECS: LSB 0x3900,
  // image 0x6000 (0x3900 + 0x1350 = 0x4c50 -> 0x5000), ...
  CHECK(w.layout(&size) == NvFalconStatus::Ok && w.lsb_offset(0) == 0x400 && w.image_offset(0) == 0x2000 && w.descriptor_offset(0) == 0x3800);
  CHECK(w.lsb_offset(1) == 0x3900 && w.image_offset(1) == 0x5000 && w.descriptor_offset(1) == 0x6800 && size == 0x6900);
  if (size != 0x6900) {
    printf("  v2 size 0x%x lsb1 0x%x img1 0x%x\n", size, w.lsb_offset(1), w.image_offset(1));
    return;
  }
  std::vector<uint8_t> b(size, 0xee);
  CHECK(w.write(ByteView(b.data(), b.size())) == NvFalconStatus::Ok);
  // wpr_header_v2: generic {2, 2, 32}, then the v1 body; the terminator is a whole header.
  CHECK(le16(b, 0) == 2 && le16(b, 2) == 2 && le32(b, 4) == 32 && le32(b, 8) == kLsfSec2 && le32(b, 12) == 0x400 && le32(b, 16) == kLsfGspLite);
  CHECK(le32(b, 20) == 1 && le32(b, 24) == 0x31 && le32(b, 28) == 1);
  CHECK(le16(b, 64) == 2 && le16(b, 66) == 2 && le32(b, 68) == 32 && le32(b, 72) == 0xffffffffu && le32(b, 76) == 0);
  CHECK(le32(b, 0x300) == 0x20003 && le32(b, 0x304) == 0x14 && le32(b, 0x308) == 0xffffffffu && le32(b, 0x30c) == 0 && le32(b, 0x310) == 0);
  // lsb_header_v2.
  const uint32_t h = 0x400;
  CHECK(le16(b, h) == 4 && le16(b, h + 2) == 2 && le32(b, h + 4) == 4944);
  CHECK(std::vector<uint8_t>(b.begin() + h + 8, b.begin() + h + 8 + 2248) == sec2.signature);
  CHECK(le32(b, h + 0x8d0) == 0x2000 && le32(b, h + 0x8d4) == 0x900 && le32(b, h + 0x8d8) == 0x400 && le32(b, h + 0x8dc) == 0x100);
  CHECK(le32(b, h + 0x8e0) == 0xfd00 && le32(b, h + 0x8e4) == 0x3800 && le32(b, h + 0x8e8) == 0x100 && le32(b, h + 0x8f0) == 0x100);
  CHECK(le32(b, h + 0x8f4) == 0x800 && le32(b, h + 0x8f8) == 0x900 && le32(b, h + 0x8fc) == 0x400);   // sizes aligned to 256
  CHECK(le32(b, h + 0x900) == 0x300 && le32(b, h + 0x904) == 0x500 && le32(b, h + 0x908) == 0);
  CHECK(b[h + 0x918] == 1 && le16(b, h + 0x91c) == 0 && le16(b, h + 0x91e) == 1 && le32(b, h + 0x920) == 1 && le32(b, h + 0x924) == 2);
  CHECK(le32(b, h + 0x928) == 3 && std::vector<uint8_t>(b.begin() + h + 0x92c, b.begin() + h + 0x92c + 384) == sec2.pkc);
  CHECK(b[h + 0x92c + 384] == 0);
  CHECK(b[0x3900 + 0x918] == 0);   // FECS has no secure bootloader: no hs_fmc_params

  // The signature for the fuse from hs_bl_sig.bin (8.3).
  std::vector<uint8_t> sigs(3 * 16);
  for (size_t i = 0; i < sigs.size(); ++i) sigs[i] = static_cast<uint8_t>(i);
  NvFalconHsblSignature file;
  file.signature_size = 16;
  file.signature_count = 3;
  file.fuse_version = 5;
  file.production = ConstByteView(sigs.data(), sigs.size());
  ConstByteView chosen;
  CHECK(nv_falcon_select_hsbl_signature(file, 4, &chosen) == NvFalconStatus::Ok && chosen.size() == 16 && chosen[0] == 16);
  CHECK(nv_falcon_select_hsbl_signature(file, 0, &chosen) == NvFalconStatus::Ok && chosen[0] == 32);
  CHECK(nv_falcon_select_hsbl_signature(file, 6, &chosen) == NvFalconStatus::NoSignature);
  file.production = ConstByteView(sigs.data(), 40);   // shorter than the count says
  CHECK(nv_falcon_select_hsbl_signature(file, 0, &chosen) == NvFalconStatus::BadImage);
}

// --- The ACR descriptor (8.4)

void test_acr_desc() {
  std::vector<uint8_t> d(0x300, 0xcc);
  NvFalconAcrRegion r;
  r.wpr_start = 0x80000000ull;
  r.wpr_end = 0x80040000ull;
  CHECK(nv_falcon_write_acr_desc(acr_of(0x120), r, ByteView(d.data(), d.size())) == NvFalconStatus::Ok);
  CHECK(d[0] == 0xcc && d[0x1ff] == 0xcc);   // the reserved area (and its signatures) untouched
  CHECK(le32(d, 0x200) == 1 && le32(d, 0x204) == 0 && le32(d, 0x20c) == 2 && le32(d, 0x210) == 0x800000 && le32(d, 0x214) == 0x800400);
  CHECK(le32(d, 0x218) == 1 && le32(d, 0x21c) == 0xf && le32(d, 0x220) == 0xc && le32(d, 0x224) == 0x2);
  CHECK(nv_falcon_write_acr_desc(acr_of(0x120), r, ByteView(d.data(), 607)) == NvFalconStatus::BadArgument);
  // v1 (GP102+): the regions start at 0x220, the shadow copy's start follows the masks.
  std::vector<uint8_t> v(0x300, 0);
  r.shadow_start = 0x7ff80000ull;
  CHECK(nv_falcon_write_acr_desc(acr_of(0x134), r, ByteView(v.data(), v.size())) == NvFalconStatus::Ok);
  CHECK(le32(v, 0x210) == 1 && le32(v, 0x21c) == 2 && le32(v, 0x220) == 0x800000 && le32(v, 0x224) == 0x800400 && le32(v, 0x228) == 1);
  CHECK(le32(v, 0x22c) == 0xf && le32(v, 0x230) == 0xc && le32(v, 0x234) == 2 && le32(v, 0x238) == 0x7ff800);
  CHECK(nv_falcon_write_acr_desc(acr_of(0x134), r, ByteView(v.data(), 631)) == NvFalconStatus::BadArgument);
  // Tegra: the blob's address and size only.
  std::vector<uint8_t> t(0x300, 0);
  NvFalconAcrRegion blob;
  blob.blob_base = 0x123456789000ull;
  blob.blob_size = 0x4900;
  CHECK(nv_falcon_write_acr_desc(acr_of(0x12b), blob, ByteView(t.data(), t.size())) == NvFalconStatus::Ok);
  CHECK(le32(t, 0x240) == 0x4900 && le64(t, 0x248) == 0x123456789000ull && le32(t, 0x200) == 0 && le32(t, 0x210) == 0);
  // Addresses the fields cannot hold.
  NvFalconAcrRegion bad = r;
  bad.wpr_start += 0x10;
  CHECK(nv_falcon_write_acr_desc(acr_of(0x120), bad, ByteView(d.data(), d.size())) == NvFalconStatus::BadArgument);
  bad = r;
  bad.wpr_end = uint64_t{1} << 41;
  CHECK(nv_falcon_write_acr_desc(acr_of(0x120), bad, ByteView(d.data(), d.size())) == NvFalconStatus::BadArgument);
  bad = r;
  bad.wpr_end = bad.wpr_start;
  CHECK(nv_falcon_write_acr_desc(acr_of(0x120), bad, ByteView(d.data(), d.size())) == NvFalconStatus::BadArgument);
}

// --- Allocation, region, the WPR registers

// The memory controller's WPR query (0x100cd4 index 2 / 3) answering with `start` / `end`.
struct WprRegisters {
  uint64_t start = 0, end = 0;
  explicit WprRegisters(FakeNvGpu& gpu) {
    drivertest::RegisterModel* bar = &gpu.bar;
    gpu.bar.define(reg::kWprQuery).on_write([this, bar](uint64_t v) {
      if (v == 2) bar->poke(reg::kWprQuery, static_cast<uint32_t>(start >> 8) | 0x2);
      if (v == 3) bar->poke(reg::kWprQuery, static_cast<uint32_t>((end - 0x20000) >> 8) | 0x3);
    });
  }
};

void test_allocation_and_bounds() {
  NvFalconWprAllocation a;
  CHECK(nv_falcon_wpr_allocation(acr_of(0x120), 0x4900, &a) == NvFalconStatus::Ok);
  CHECK(a.video_memory && a.bytes == 0x40000 && a.alignment == 0x40000 && a.wpr_offset == 0);
  NvFalconAcrRegion r;
  CHECK(nv_falcon_acr_region(acr_of(0x120), a, 0x80000000ull, 0x4900, &r) == NvFalconStatus::Ok);
  CHECK(r.wpr_start == 0x80000000ull && r.wpr_end == 0x80040000ull && r.shadow_start == 0);
  CHECK(nv_falcon_acr_region(acr_of(0x120), a, 0x80001000ull, 0x4900, &r) == NvFalconStatus::BadArgument);   // not 0x40000 aligned
  CHECK(nv_falcon_wpr_allocation(acr_of(0x134), 0x50000, &a) == NvFalconStatus::Ok);
  CHECK(a.bytes == 0x100000 && a.wpr_offset == 0x80000);
  CHECK(nv_falcon_acr_region(acr_of(0x134), a, 0x100000000ull, 0x50000, &r) == NvFalconStatus::Ok);
  CHECK(r.shadow_start == 0x100000000ull && r.wpr_start == 0x100080000ull && r.wpr_end == 0x100100000ull);
  CHECK(nv_falcon_wpr_allocation(acr_of(0x12b), 0x4900, &a) == NvFalconStatus::Ok && !a.video_memory && a.bytes == 0x5000);
  CHECK(nv_falcon_acr_region(acr_of(0x12b), a, 0x40000000ull, 0x4900, &r) == NvFalconStatus::Ok && r.blob_base == 0x40000000ull && r.blob_size == 0x4900);
  CHECK(nv_falcon_wpr_allocation(acr_of(0x120), 0, &a) == NvFalconStatus::BadArgument);
  CHECK(nv_falcon_acr_region(acr_of(0x120), a, UINT64_MAX - 0x100, 1, &r) == NvFalconStatus::BadArgument);

  FakeNvGpu gpu(0x12000000);
  WprRegisters wpr(gpu);
  wpr.start = 0x80000000ull;
  wpr.end = 0x80040000ull;
  NvFalconWprBounds bounds;
  CHECK(nv_falcon_read_wpr_bounds(gpu.bar, acr_of(0x120), &bounds) == NvFalconStatus::Ok);
  CHECK(bounds.start == 0x80000000ull && bounds.end == 0x80040000ull);
  CHECK(gpu.bar.writes_to(reg::kWprQuery) == (std::vector<uint64_t>{2, 3}));
  gpu.bar.poke(reg::kWpr2Start, 0x00100003);
  gpu.bar.poke(reg::kWpr2End, 0x00100203);   // the low byte is not part of the address
  CHECK(nv_falcon_read_wpr_bounds(gpu.bar, acr_of(0x172), &bounds) == NvFalconStatus::Ok);
  CHECK(bounds.start == 0x10000000ull && bounds.end == 0x10040000ull);
  gpu.bar.poke(reg::kWpr2Start, 0xbadf1100);
  CHECK(nv_falcon_read_wpr_bounds(gpu.bar, acr_of(0x172), &bounds) == NvFalconStatus::PrivBlocked);
  // The Tegra carve-out against the blob.
  CHECK(nv_falcon_acr_tegra_carveout(gpu.bar, acr_of(0x12b), 0x40000, &bounds) == NvFalconStatus::Ok);
  CHECK(nv_falcon_acr_tegra_carveout(gpu.bar, acr_of(0x12b), 0x40001, &bounds) == NvFalconStatus::OutOfRange);
  CHECK(nv_falcon_acr_tegra_carveout(gpu.bar, acr_of(0x120), 1, &bounds) == NvFalconStatus::BadArgument);
  gpu.bar.set_dead(true);
  CHECK(nv_falcon_read_wpr_bounds(gpu.bar, acr_of(0x120), &bounds) == NvFalconStatus::DeviceLost);
}

// --- HS runs (8.4 steps 2 and 4)

// An HS v1 file: image 0x800 at file 0x100: non-secure 0..0x100, app 0 at 0x100 (0x200), data at 0x400 (0x300); signatures of 0x10 bytes
// (debug 0xd0.., production 0xa0..) patched at image 0x410.
File hs_v1() {
  File f;
  f.put32(0x00, kBinMagicIndirect);
  f.put32(0x04, 1);
  f.put32(0x08, 0x900);
  f.put32(0x0c, 0x20);
  f.put32(0x10, 0x100);
  f.put32(0x14, 0x800);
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
  f.put32(0x4c, 0x300);
  f.put32(0x50, 2);
  f.put32(0x54, 0x100);
  f.put32(0x58, 0x700);
  f.put32(0x5c, 0x200);
  f.put32(0x60, 0x100);
  f.fill(0x80, 0x10, 0xd0);
  f.fill(0x90, 0x10, 0xa0);
  f.put32(0xa0, 0x410);
  f.put32(0xa4, 0);
  f.fill(0x100, 0x800, 0x01);
  return f;
}

// An HS v2 file: three 0x20-byte signatures, metadata {fuse 5, SEC2, ucode 3}; image 0x600 at file 0x200: OS 0..0x100, app 0 at 0x100
// (0x100), data at 0x200 (0x300), signature at image 0x210.
File hs_v2() {
  File f;
  f.put32(0x00, kBinMagicIndirect);
  f.put32(0x04, 2);
  f.put32(0x08, 0x800);
  f.put32(0x0c, 0x20);
  f.put32(0x10, 0x200);
  f.put32(0x14, 0x600);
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
  f.put32(0x6c, 0x300);
  f.put32(0x70, 1);
  f.put32(0x74, 0x100);
  f.put32(0x78, 0x100);
  f.put32(0xc0, 0x210);
  f.put32(0xc4, 0);
  f.put32(0xc8, 3);
  f.put32(0xd0, 5);
  f.put32(0xd4, 1);
  f.put32(0xd8, 3);
  f.fill(0x100, 0x60, 0x10);
  f.fill(0x200, 0x600, 0x80);
  return f;
}

// One HS v1 image ready to run from device memory, with a bootloader.
struct HsV1 {
  File file = hs_v1();
  NvFalconHsImage image;
  hardware::driver::DmaBuffer buffer;
  std::vector<uint8_t> bl_code = std::vector<uint8_t>(0x100, 0x5a);
  NvFalconHsBootloader bl;
  NvFalconAcrHsImage run;
  explicit HsV1(drivertest::DmaArena& arena) {
    (void)nv_falcon_parse_hs_v1(file.view(), &image);
    (void)buffer.allocate(arena, 0x800, 4096, hardware::driver::DmaZone::Below4G);
    (void)buffer.view().first(image.image.size()).copy_from(image.image);
    bl.start_tag = 0x3f;
    bl.code = ConstByteView(bl_code.data(), bl_code.size());
    run.image = &image;
    run.image_bytes = buffer.view();
    run.bootloader = &bl;
    run.image_address = buffer.bus();
  }
};

// The HS ACR's view of its descriptor: the BL descriptor at DMEM 0 points at the data (v1 / v2 descriptors: u64 at 0x40; the original
// one: >> 8 at 0x3c).
const uint8_t* acr_data_of(FakeNvFalcon& f, bool original) {
  const std::vector<uint8_t> d = f.dmem(0, 84);
  const uint64_t data = original ? uint64_t{le32(d, 0x3c)} << 8 : le64(d, 0x40);
  return reinterpret_cast<const uint8_t*>(data);
}

FakeNvFalcon::Options pmu_options(const NvFalconConfig& config) {
  FakeNvFalcon::Options o;
  o.base = config.base;
  o.pmc_mask = config.pmc_enable;
  o.engine_reset = config.engine_reset;
  o.imem_bytes = 0x8000;
  o.dmem_bytes = 0x4000;
  return o;
}

void test_load_gm200() {
  FakeNvGpu gpu(0x12000000);
  WprRegisters wpr(gpu);
  const NvFalconChip chip = chip_of(0x120);
  const NvFalconAcrChip acr = acr_of(0x120);
  const NvFalconConfig config = config_for(0x120, NvFalconEngine::Pmu);
  FakeNvFalcon model(gpu, pmu_options(config));
  NvFalcon pmu(gpu.bar, gpu.time, config);
  HsV1 hs(gpu.arena);
  NvFalconAcrRegion region;
  region.wpr_start = 0x80000000ull;
  region.wpr_end = 0x80040000ull;
  uint32_t seen_start = 0, seen_end = 0;
  int skew = 0;
  model.on_start = [&](FakeNvFalcon& f) {
    // The HS ACR: its descriptor at data + 0x200 (flcn_acr_desc), the region it protects, then MAILBOX0 = 0.
    const uint8_t* data = acr_data_of(f, false);
    seen_start = le32(data + 0x210);
    seen_end = le32(data + 0x214);
    const bool ok = le32(data + 0x200) == 1 && le32(data + 0x20c) == 2 && le32(data + 0x218) == 1 && le32(data + 0x21c) == 0xf &&
                    f.boot_vector_at_start() == 0x3f00;
    wpr.start = (uint64_t{seen_start} << 8) + static_cast<uint64_t>(skew);
    wpr.end = uint64_t{seen_end} << 8;
    f.halt(ok ? 0 : 0xbad);
  };
  NvFalcon* falcons[1] = {&pmu};
  NvFalconWprBounds bounds;
  CHECK(nv_falcon_acr_load(chip, acr, falcons, &hs.run, region, &bounds) == NvFalconStatus::Ok);
  CHECK(seen_start == 0x800000 && seen_end == 0x800400 && bounds.start == region.wpr_start && bounds.end == region.wpr_end);
  CHECK(gpu.bar.writes_to(config.base + 0x004).back() == 0x10 && no_violations(model));
  // The memory controller protects something else: FirmwareError.
  skew = 0x20000;
  CHECK(nv_falcon_acr_load(chip, acr, falcons, &hs.run, region, &bounds) == NvFalconStatus::FirmwareError);
  skew = 0;
  // The HS reports failure; never halts.
  model.on_start = [](FakeNvFalcon& f) { f.halt(0x1); };
  CHECK(nv_falcon_acr_load(chip, acr, falcons, &hs.run, region, &bounds) == NvFalconStatus::FirmwareError);
  model.on_start = nullptr;
  CHECK(nv_falcon_acr_load(chip, acr, falcons, &hs.run, region, &bounds) == NvFalconStatus::Timeout);
  // Arguments: no bootloader where the table has one, an HS v2 image, the wrong falcon, a region the descriptor cannot hold.
  NvFalconAcrHsImage no_bl = hs.run;
  no_bl.bootloader = nullptr;
  CHECK(nv_falcon_acr_load(chip, acr, falcons, &no_bl, region, &bounds) == NvFalconStatus::BadArgument);
  NvFalconHsImage v2 = hs.image;
  v2.version = 2;
  NvFalconAcrHsImage wrong = hs.run;
  wrong.image = &v2;
  CHECK(nv_falcon_acr_load(chip, acr, falcons, &wrong, region, &bounds) == NvFalconStatus::BadImage);
  NvFalconAcrRegion odd = region;
  odd.wpr_end += 4;
  CHECK(nv_falcon_acr_load(chip, acr, falcons, &hs.run, odd, &bounds) == NvFalconStatus::BadArgument);
  NvFalconEngineSpec spec;
  spec.ptop_base = 0x087000;
  NvFalcon sec2(gpu.bar, gpu.time, config_for(0x132, NvFalconEngine::Sec2, spec));
  NvFalcon* wrong_falcon[1] = {&sec2};
  CHECK(nv_falcon_acr_load(chip, acr, wrong_falcon, &hs.run, region, &bounds) == NvFalconStatus::BadArgument);
  NvFalcon* none[1] = {nullptr};
  CHECK(nv_falcon_acr_load(chip, acr, none, &hs.run, region, &bounds) == NvFalconStatus::BadArgument);

  // The unload image: the same falcon, no descriptor written.
  model.on_start = [](FakeNvFalcon& f) { f.halt(0); };
  CHECK(nv_falcon_acr_unload(chip, acr, pmu, hs.run) == NvFalconStatus::Ok);
}

void test_load_tegra() {
  FakeNvGpu gpu(0x12b00000);
  WprRegisters wpr(gpu);
  wpr.start = 0x40000000ull;
  wpr.end = 0x40100000ull;
  const NvFalconChip chip = chip_of(0x12b);
  const NvFalconAcrChip acr = acr_of(0x12b);
  const NvFalconConfig config = config_for(0x12b, NvFalconEngine::Pmu);
  FakeNvFalcon model(gpu, pmu_options(config));
  NvFalcon pmu(gpu.bar, gpu.time, config);
  HsV1 hs(gpu.arena);
  NvFalconAcrRegion region;
  region.blob_base = 0x90000000ull;
  region.blob_size = 0x4900;
  bool ok = false;
  model.on_start = [&](FakeNvFalcon& f) {
    const uint8_t* data = acr_data_of(f, true);   // GM20B: the original descriptor
    ok = le32(data + 0x240) == 0x4900 && le32(data + 0x248) == 0x90000000u && le32(data + 0x24c) == 0;
    f.halt(ok ? 0 : 0xbad);
  };
  NvFalcon* falcons[1] = {&pmu};
  NvFalconWprBounds bounds;
  CHECK(nv_falcon_acr_load(chip, acr, falcons, &hs.run, region, &bounds) == NvFalconStatus::Ok && ok);
  CHECK(bounds.start == 0x40000000ull && bounds.end == 0x40100000ull);
  // A blob larger than the carve-out: refused before the PMU is touched.
  const uint32_t starts = model.starts();
  region.blob_size = 0x100001;
  CHECK(nv_falcon_acr_load(chip, acr, falcons, &hs.run, region, &bounds) == NvFalconStatus::OutOfRange && model.starts() == starts);
  CHECK(nv_falcon_acr_unload(chip, acr, pmu, hs.run) == NvFalconStatus::Unsupported);
  CHECK(no_violations(model));
}

void test_unload_gp102() {
  FakeNvGpu gpu(0x13200000);
  const NvFalconChip chip = chip_of(0x132);
  const NvFalconAcrChip acr = acr_of(0x132);
  const NvFalconConfig config = config_for(0x132, NvFalconEngine::Pmu);
  FakeNvFalcon model(gpu, pmu_options(config));
  NvFalcon pmu(gpu.bar, gpu.time, config);
  HsV1 hs(gpu.arena);
  std::vector<uint8_t> before(hs.buffer.view().data() + 0x400, hs.buffer.view().data() + 0x700);
  model.on_start = [](FakeNvFalcon& f) { f.halt(0x1d); };   // the GP10x unload image's success value
  CHECK(nv_falcon_acr_unload(chip, acr, pmu, hs.run) == NvFalconStatus::Ok);
  CHECK(std::vector<uint8_t>(hs.buffer.view().data() + 0x420, hs.buffer.view().data() + 0x700) ==
        std::vector<uint8_t>(before.begin() + 0x20, before.end()));   // no ACR descriptor (only the signature at 0x410 changed)
  model.on_start = [](FakeNvFalcon& f) { f.halt(0); };
  CHECK(nv_falcon_acr_unload(chip, acr, pmu, hs.run) == NvFalconStatus::FirmwareError);
  CHECK(no_violations(model));
}

void test_load_turing() {
  // AHESASC on SEC2, then ASB on GSP (checklist item L1), both HS v1 with bl.bin; the descriptor only in AHESASC.
  FakeNvGpu gpu(0x16200000);
  WprRegisters wpr(gpu);
  const NvFalconChip chip = chip_of(0x162);
  const NvFalconAcrChip acr = acr_of(0x162);
  const NvFalconConfig sec2_config = config_for(0x162, NvFalconEngine::Sec2);
  const NvFalconConfig gsp_config = config_for(0x162, NvFalconEngine::Gsp);
  FakeNvFalcon::Options so = pmu_options(sec2_config);
  so.falcon2 = sec2_config.falcon2;
  so.riscv = true;
  so.emem_bytes = 0x2000;
  FakeNvFalcon sec2_model(gpu, so);
  FakeNvFalcon::Options go = pmu_options(gsp_config);
  go.falcon2 = gsp_config.falcon2;
  go.riscv = true;
  FakeNvFalcon gsp_model(gpu, go);
  NvFalcon sec2(gpu.bar, gpu.time, sec2_config);
  NvFalcon gsp(gpu.bar, gpu.time, gsp_config);
  HsV1 ahesasc(gpu.arena), asb(gpu.arena);
  NvFalconAcrRegion region;
  region.shadow_start = 0x100000000ull;
  region.wpr_start = 0x100080000ull;
  region.wpr_end = 0x100100000ull;
  std::vector<int> order;
  sec2_model.on_start = [&](FakeNvFalcon& f) {
    order.push_back(1);
    const uint8_t* data = acr_data_of(f, false);
    const bool ok = le32(data + 0x210) == 1 && le32(data + 0x220) == 0x1000800 && le32(data + 0x224) == 0x1001000 && le32(data + 0x238) == 0x1000000;
    wpr.start = region.wpr_start;
    wpr.end = region.wpr_end;
    f.halt(ok ? 0 : 0xbad);
  };
  gsp_model.on_start = [&](FakeNvFalcon& f) {
    order.push_back(2);
    const uint8_t* data = acr_data_of(f, false);
    f.halt(le32(data + 0x210) == 0x14131211u ? 0 : 0xbad);   // ASB gets no descriptor: its data is still the file's (image byte 0x610)
  };
  NvFalcon* falcons[2] = {&sec2, &gsp};
  NvFalconAcrHsImage images[2] = {ahesasc.run, asb.run};
  NvFalconWprBounds bounds;
  CHECK(nv_falcon_acr_load(chip, acr, falcons, images, region, &bounds) == NvFalconStatus::Ok);
  CHECK(order == (std::vector<int>{1, 2}));
  CHECK(std::vector<uint8_t>(asb.buffer.view().data() + 0x600, asb.buffer.view().data() + 0x700) ==
        std::vector<uint8_t>(asb.file.bytes.begin() + 0x700, asb.file.bytes.begin() + 0x800));
  CHECK(gpu.bar.writes_to(sec2_config.base + 0x004).empty() || gpu.bar.writes_to(sec2_config.base + 0x004).back() != 0x10);   // irqsclr 0
  // ASB fails: the load fails after AHESASC ran.
  gsp_model.on_start = [&](FakeNvFalcon& f) {
    order.push_back(2);
    f.halt(0x5);
  };
  order.clear();
  CHECK(nv_falcon_acr_load(chip, acr, falcons, images, region, &bounds) == NvFalconStatus::FirmwareError && order == (std::vector<int>{1, 2}));
  // GSP passed in place of SEC2.
  NvFalcon* swapped[2] = {&gsp, &sec2};
  CHECK(nv_falcon_acr_load(chip, acr, swapped, images, region, &bounds) == NvFalconStatus::BadArgument);
  CHECK(no_violations(sec2_model) && no_violations(gsp_model));
}

void test_load_ga102() {
  // GA102: AHESASC on SEC2 and ASB on GSP as HS v2 images through the boot ROM; WPR read from 0x1fa81c / 0x1fa820.
  FakeNvGpu gpu(0x17200000);
  const NvFalconChip chip = chip_of(0x172);
  const NvFalconAcrChip acr = acr_of(0x172);
  NvFalconEngineSpec spec;
  spec.enable_mask = 1u << 22;
  const NvFalconConfig sec2_config = config_for(0x172, NvFalconEngine::Sec2, spec);
  const NvFalconConfig gsp_config = config_for(0x172, NvFalconEngine::Gsp);
  auto ga102_options = [](const NvFalconConfig& c, uint32_t pmc) {
    FakeNvFalcon::Options o;
    o.base = c.base;
    o.falcon2 = c.falcon2;
    o.pmc_mask = pmc;
    o.engine_reset = true;
    o.scrub = FakeNvFalcon::Scrub::Hwcfg2;
    o.ga102 = true;
    o.riscv = true;
    o.security = 2;
    return o;
  };
  FakeNvFalcon sec2_model(gpu, ga102_options(sec2_config, spec.enable_mask));
  FakeNvFalcon gsp_model(gpu, ga102_options(gsp_config, 0));
  NvFalcon sec2(gpu.bar, gpu.time, sec2_config);
  NvFalcon gsp(gpu.bar, gpu.time, gsp_config);
  File file = hs_v2();
  NvFalconHsImage image;
  CHECK(nv_falcon_parse_hs_v2(file.view(), &image) == NvFalconStatus::Ok);
  hardware::driver::DmaBuffer a, b;
  CHECK(a.allocate(gpu.arena, 0x600, 4096, hardware::driver::DmaZone::Below4G) && b.allocate(gpu.arena, 0x600, 4096, hardware::driver::DmaZone::Below4G));
  (void)a.view().first(image.image.size()).copy_from(image.image);
  (void)b.view().first(image.image.size()).copy_from(image.image);
  NvFalconAcrHsImage images[2];
  images[0].image = &image;
  images[0].image_bytes = a.view();
  images[0].fuse_version_known = true;
  images[0].fuse_version = 4;
  images[1] = images[0];
  images[1].image_bytes = b.view();
  NvFalconAcrRegion region;
  region.shadow_start = 0x200000000ull;
  region.wpr_start = 0x200080000ull;
  region.wpr_end = 0x200100000ull;
  drivertest::RegisterModel* bar = &gpu.bar;
  bool sec2_ok = false;
  sec2_model.on_start = [&](FakeNvFalcon& f) {
    // The data went to DMEM 0 by DMA: the descriptor is there, the signature selected for fuse 4 (index 1: bytes 0x30..) at 0x10.
    const std::vector<uint8_t> d = f.dmem(0, 0x300);
    sec2_ok = le32(d, 0x210) == 1 && le32(d, 0x220) == 0x2000800 && le32(d, 0x224) == 0x2001000 && le32(d, 0x238) == 0x2000000 && d[0x10] == 0x30;
    bar->poke(reg::kWpr2Start, 0x2000800 | 0x3);
    bar->poke(reg::kWpr2End, ((0x200100000ull - 0x20000) >> 8) | 0x3);
    f.halt(sec2_ok ? 0 : 0xbad);
  };
  bool gsp_ok = false;
  gsp_model.on_start = [&](FakeNvFalcon& f) {
    gsp_ok = le32(f.dmem(0, 0x300), 0x210) != 1;   // no descriptor in ASB's data
    f.halt(0);
  };
  NvFalcon* falcons[2] = {&sec2, &gsp};
  NvFalconWprBounds bounds;
  CHECK(nv_falcon_acr_load(chip, acr, falcons, images, region, &bounds) == NvFalconStatus::Ok && sec2_ok && gsp_ok);
  CHECK(bounds.start == region.wpr_start && bounds.end == region.wpr_end && gpu.bar.writes_to(reg::kWprQuery).empty());
  // The unload image on SEC2 (HS v2 as well).
  sec2_model.on_start = [](FakeNvFalcon& f) { f.halt(0); };
  CHECK(nv_falcon_acr_unload(chip, acr, sec2, images[0]) == NvFalconStatus::Ok);
  // An HS v1 image where the table wants v2.
  HsV1 v1(gpu.arena);
  CHECK(nv_falcon_acr_unload(chip, acr, sec2, v1.run) == NvFalconStatus::BadImage);
  CHECK(no_violations(sec2_model) && no_violations(gsp_model));
}

}  // namespace

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  test_chip_table();
  test_wpr_v0_gm200();
  test_wpr_v0_tegra();
  test_wpr_v1();
  test_wpr_v2();
  test_acr_desc();
  test_allocation_and_bounds();
  test_load_gm200();
  test_load_tegra();
  test_unload_gp102();
  test_load_turing();
  test_load_ga102();
  if (g_failed) {
    printf("NvFalconAcrTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("NvFalconAcrTest: all passed\n");
  return 0;
}
