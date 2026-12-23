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

// FWSEC, the generic falcon bootloader and the Booter (Falcon.md 8.12, GspRm.md 8.2/8.3; checklist items L4 and L5) against falcon models
// of tests/FakeNvFalcon.hpp. The "firmware" of each model checks what the real one would find: the Turing generic bootloader reads its
// flcn_bl_dmem_desc_v2 and DMAs FWSEC from the mirror image it points at; the GA102 boot ROM checks the BROM parameters and the fused
// signature; FWSEC itself reads the DMEMMAPPER's init_cmd and its command, then writes its status and WPR2 as the hardware would. The
// VBIOS descriptors, the TLV files and the command layout are built from the documents' tables. Every parser also gets every truncation
// and every single-bit flip.
#include <stdio.h>
#include <string.h>
#include <functional>
#include <memory>
#include <string>
#include <vector>
#include "FakeNvFalcon.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconGspBoot.hpp"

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
  void put16(size_t at, uint16_t v) {
    if (bytes.size() < at + 2) bytes.resize(at + 2, 0);
    bytes[at] = static_cast<uint8_t>(v);
    bytes[at + 1] = static_cast<uint8_t>(v >> 8);
  }
  void fill(size_t at, size_t n, uint8_t seed) {
    if (bytes.size() < at + n) bytes.resize(at + n, 0);
    for (size_t i = 0; i < n; ++i) bytes[at + i] = static_cast<uint8_t>(seed + i);
  }
  ConstByteView view() const { return ConstByteView(bytes.data(), bytes.size()); }
};

uint32_t le32(const uint8_t* p) { return uint32_t{p[0]} | (uint32_t{p[1]} << 8) | (uint32_t{p[2]} << 16) | (uint32_t{p[3]} << 24); }
uint32_t le32(const std::vector<uint8_t>& b, size_t at) { return le32(b.data() + at); }
uint64_t le64(const uint8_t* p) { return le32(p) | (uint64_t{le32(p + 4)} << 32); }

void fuzz(const File& file, const std::function<NvFalconStatus(ConstByteView)>& parse, bool last_byte_needed = true) {
  size_t ok_prefixes = 0;
  for (size_t n = 0; n < file.bytes.size(); ++n) {
    std::vector<uint8_t> prefix(file.bytes.begin(), file.bytes.begin() + n);
    prefix.shrink_to_fit();
    ok_prefixes += parse(ConstByteView(prefix.data(), prefix.size())) == NvFalconStatus::Ok;
  }
  if (last_byte_needed) CHECK(ok_prefixes == 0);
  std::vector<uint8_t> copy = file.bytes;
  for (size_t i = 0; i < copy.size(); ++i) {
    for (int bit = 0; bit < 8; ++bit) {
      copy[i] ^= static_cast<uint8_t>(1u << bit);
      const NvFalconStatus status = parse(ConstByteView(copy.data(), copy.size()));
      CHECK(status == NvFalconStatus::Ok || status == NvFalconStatus::BadImage || status == NvFalconStatus::Unsupported);
      copy[i] ^= static_cast<uint8_t>(1u << bit);
    }
  }
}

NvFalconChip chip_of(uint32_t chipset) {
  NvFalconChip chip;
  (void)nv_falcon_chip(chipset, &chip);
  return chip;
}

bool clean(const FakeNvFalcon& f) {
  const auto list = f.violations();
  for (const auto& v : list) printf("  violation: %s\n", v.c_str());
  return list.empty();
}

// The DMEM image of a FWSEC: the interface table at 0 ({1, 4, 8, 2}: an unrelated entry, then DMEMMAPPER at 0x40), the mapper's input
// buffer at `cmd_at` of `cmd_size` bytes.
void fwsec_dmem(File& f, size_t at, uint32_t cmd_at, uint32_t cmd_size) {
  f.put32(at + 0x00, 0x02080401);
  f.put32(at + 0x04, 1);
  f.put32(at + 0x08, 0x80);
  f.put32(at + 0x0c, kFwsecDmemMapperId);
  f.put32(at + 0x10, 0x40);
  f.put32(at + 0x40, 0x50414d44);   // (a signature value; the host does not check it)
  f.put32(at + 0x48, cmd_at);
  f.put32(at + 0x4c, cmd_size);
  f.put32(at + 0x6c, 0xdead);       // init_cmd before the patch
}

// V3 (GA102+): descriptor 0x2c + 2 signatures; image: IMEM 0x200 bytes, DMEM 0x300 bytes (signature at 0x100, command buffer at 0x2a0).
File fwsec_v3() {
  File f;
  const uint32_t desc = 0x2c + 2 * 384;
  f.put32(0x00, (desc << 16) | (3u << 8) | 1);
  f.put32(0x04, 0x500);
  f.put32(0x08, 0x100);    // pkc_data_offset
  f.put32(0x0c, 0x000);    // interface_offset
  f.put32(0x10, 0);        // imem_phys_base
  f.put32(0x14, 0x200);    // imem_load_size
  f.put32(0x18, 0);        // imem_virt_base
  f.put32(0x1c, 0);        // dmem_phys_base
  f.put32(0x20, 0x300);    // dmem_load_size
  f.put16(0x24, 0x400);    // GSP
  f.bytes.resize(0x2c, 0);
  f.bytes[0x26] = 2;       // ucode ID
  f.bytes[0x27] = 2;       // signatures
  f.put16(0x28, 0b0110);   // fuse versions 1 and 2
  f.fill(0x2c, 384, 0x40);
  f.fill(0x2c + 384, 384, 0x80);
  f.fill(desc, 0x200, 0x11);   // code
  f.fill(desc + 0x200, 0x300, 0);
  for (size_t i = 0; i < 0x300; ++i) f.bytes[desc + 0x200 + i] = 0;
  fwsec_dmem(f, desc + 0x200, 0x2a0, 0x40);
  f.bytes.resize(desc + 0x500 + 0x40, 0xee);   // the rest of the VBIOS
  return f;
}

// V2 (Turing): image: non-secure 0x100 bytes to IMEM 0, secure 0x200 bytes to IMEM 0x200, DMEM 0x200 bytes (command buffer at 0x180).
File fwsec_v2() {
  File f;
  f.put32(0x00, (60u << 16) | (2u << 8) | 1);
  f.put32(0x04, 0x500);    // stored_size
  f.put32(0x08, 0x500);
  f.put32(0x0c, 0);
  f.put32(0x10, 0x000);    // interface_offset
  f.put32(0x14, 0x000);    // imem_phys_base
  f.put32(0x18, 0x300);    // imem_load_size
  f.put32(0x1c, 0);
  f.put32(0x20, 0x200);    // imem_sec_base
  f.put32(0x24, 0x200);    // imem_sec_size
  f.put32(0x28, 0x300);    // dmem_offset
  f.put32(0x2c, 0);
  f.put32(0x30, 0x200);    // dmem_load_size
  f.put32(0x34, 0);
  f.put32(0x38, 0);
  f.fill(60, 0x100, 0x21);        // non-secure
  f.fill(60 + 0x100, 0x200, 0x61);   // secure
  f.bytes.resize(60 + 0x500, 0);
  fwsec_dmem(f, 60 + 0x300, 0x180, 0x40);
  return f;
}

// --- Parsing and patching

void test_fwsec_parse() {
  File v3 = fwsec_v3();
  NvFalconFwsec fw;
  CHECK(nv_falcon_parse_fwsec(v3.view(), &fw) == NvFalconStatus::Ok);
  CHECK(fw.desc.version == 3 && fw.image.size() == 0x500 && fw.signatures.size() == 768 && fw.signatures[384] == 0x80 && fw.dmem_offset == 0x200);
  CHECK(fw.image[0] == 0x11);
  fuzz(v3, [](ConstByteView v) { NvFalconFwsec x; return nv_falcon_parse_fwsec(v, &x); }, false);
  // Truncated inside the image.
  CHECK(nv_falcon_parse_fwsec(v3.view().first(0x2c + 768 + 0x4ff), &fw) == NvFalconStatus::BadImage);
  // A descriptor too small for its signatures, a signature location outside DMEM, the valid flag clear.
  File small = v3;
  small.bytes[0x27] = 3;
  CHECK(nv_falcon_parse_fwsec(small.view(), &fw) == NvFalconStatus::BadImage);
  File pkc = v3;
  pkc.put32(0x08, 0x200);
  CHECK(nv_falcon_parse_fwsec(pkc.view(), &fw) == NvFalconStatus::BadImage);

  File v2 = fwsec_v2();
  CHECK(nv_falcon_parse_fwsec(v2.view(), &fw) == NvFalconStatus::Ok);
  CHECK(fw.desc.version == 2 && fw.secure_offset == 0x100 && fw.dmem_offset == 0x300 && fw.signatures.empty());
  fuzz(v2, [](ConstByteView v) { NvFalconFwsec x; return nv_falcon_parse_fwsec(v, &x); });
  File sec = v2;
  sec.put32(0x24, 0x400);   // more secure code than code
  CHECK(nv_falcon_parse_fwsec(sec.view(), &fw) == NvFalconStatus::BadImage);
  File dm = v2;
  dm.put32(0x30, 0x300);    // DMEM past the stored image
  CHECK(nv_falcon_parse_fwsec(dm.view(), &fw) == NvFalconStatus::BadImage);
}

void test_fwsec_patch() {
  File v2 = fwsec_v2();
  NvFalconFwsec fw;
  CHECK(nv_falcon_parse_fwsec(v2.view(), &fw) == NvFalconStatus::Ok);
  std::vector<uint8_t> dmem(fw.image.data() + 0x300, fw.image.data() + 0x500);
  ByteView view(dmem.data(), dmem.size());
  CHECK(nv_falcon_fwsec_patch_command(fw, view, NvFalconFwsecCommand::Frts, 0x7fe00000, 0x100000) == NvFalconStatus::Ok);
  CHECK(le32(dmem, 0x6c) == 0x15);
  const uint32_t frts[] = {1, 24, 0, 0, 0, 2, 1, 20, 0x7fe00, 0x100, 2};
  for (uint32_t i = 0; i < 11; ++i) CHECK(le32(dmem, 0x180 + 4 * i) == frts[i]);
  CHECK(le32(dmem, 0x180 + 44) == 0);   // nothing past the command
  // SB: only the READ_VBIOS record.
  std::vector<uint8_t> sb(fw.image.data() + 0x300, fw.image.data() + 0x500);
  CHECK(nv_falcon_fwsec_patch_command(fw, ByteView(sb.data(), sb.size()), NvFalconFwsecCommand::Sb, 0, 0) == NvFalconStatus::Ok);
  CHECK(le32(sb, 0x6c) == 0x19 && le32(sb, 0x180 + 0x14) == 2 && le32(sb, 0x180 + 0x18) == 0);
  // FRTS regions that cannot be encoded.
  CHECK(nv_falcon_fwsec_patch_command(fw, view, NvFalconFwsecCommand::Frts, 0x7fe00800, 0x100000) == NvFalconStatus::BadArgument);
  CHECK(nv_falcon_fwsec_patch_command(fw, view, NvFalconFwsecCommand::Frts, 0x7fe00000, 0) == NvFalconStatus::BadArgument);
  CHECK(nv_falcon_fwsec_patch_command(fw, view, NvFalconFwsecCommand::Frts, uint64_t{1} << 44, 0x1000) == NvFalconStatus::BadArgument);
  CHECK(nv_falcon_fwsec_patch_command(fw, view.first(0x100), NvFalconFwsecCommand::Sb, 0, 0) == NvFalconStatus::BadArgument);
  // A table of another version, no DMEMMAPPER, an input buffer too small for FRTS (SB still fits), a buffer outside DMEM.
  auto with = [&](size_t at, uint32_t value) {
    std::vector<uint8_t> copy(fw.image.data() + 0x300, fw.image.data() + 0x500);
    for (int i = 0; i < 4; ++i) copy[at + i] = static_cast<uint8_t>(value >> (8 * i));
    return copy;
  };
  auto patch = [&](std::vector<uint8_t> copy, NvFalconFwsecCommand cmd) {
    return nv_falcon_fwsec_patch_command(fw, ByteView(copy.data(), copy.size()), cmd, 0x100000, 0x100000);
  };
  CHECK(patch(with(0x00, 0x02080402), NvFalconFwsecCommand::Frts) == NvFalconStatus::BadImage);
  CHECK(patch(with(0x0c, 5), NvFalconFwsecCommand::Frts) == NvFalconStatus::BadImage);
  CHECK(patch(with(0x00, 0x02040401), NvFalconFwsecCommand::Frts) == NvFalconStatus::BadImage);   // entry size 4
  {  // no DMEMMAPPER among entries that run past DMEM
    std::vector<uint8_t> copy = with(0x00, 0xff080401);
    copy[0x0c] = 5;
    CHECK(patch(copy, NvFalconFwsecCommand::Frts) == NvFalconStatus::BadImage);
  }
  CHECK(patch(with(0x4c, 0x20), NvFalconFwsecCommand::Frts) == NvFalconStatus::OutOfRange);
  CHECK(patch(with(0x4c, 0x20), NvFalconFwsecCommand::Sb) == NvFalconStatus::Ok);
  CHECK(patch(with(0x48, 0x1f0), NvFalconFwsecCommand::Frts) == NvFalconStatus::BadImage);
  CHECK(patch(with(0x10, 0x1e0), NvFalconFwsecCommand::Frts) == NvFalconStatus::BadImage);         // mapper past DMEM
}

// --- Runs

struct GspRig {
  explicit GspRig(uint32_t chipset) : gpu(chipset << 20), chip(chip_of(chipset)) {
    if (nv_falcon_config(chip, NvFalconEngine::Gsp, {}, &config) != NvFalconStatus::Ok) printf("  no GSP config\n");
    FakeNvFalcon::Options o;
    o.base = config.base;
    o.falcon2 = config.falcon2;
    o.engine_reset = true;
    o.imem_bytes = 0x10000;
    o.dmem_bytes = 0x10000;
    if (chip.ga102_or_later) {
      o.scrub = FakeNvFalcon::Scrub::Hwcfg2;
      o.ga102 = true;
      o.riscv = true;
      o.security = 2;
    }
    model = std::make_unique<FakeNvFalcon>(gpu, o);
    falcon = std::make_unique<NvFalcon>(gpu.bar, gpu.time, config);
  }
  // What FWSEC does when its command is accepted: the status word and, for FRTS, WPR2 at the region it was given.
  void succeed(uint32_t init_cmd, uint32_t frts_field) {
    if (init_cmd == 0x15) {
      gpu.bar.poke(kFwsecFrtsStatus, 0x0000abcd);   // (bits 15:0 are not FRTS's)
      gpu.bar.poke(kWpr2Lower, frts_field << 4);
      gpu.bar.poke(kWpr2Upper, (frts_field + 0x100) << 4);
    } else {
      gpu.bar.poke(kFwsecSbStatus, 0xabcd0000);
    }
  }
  FakeNvGpu gpu;
  NvFalconChip chip;
  NvFalconConfig config;
  std::unique_ptr<FakeNvFalcon> model;
  std::unique_ptr<NvFalcon> falcon;
};

void test_fwsec_turing() {
  GspRig rig(0x162);
  File file = fwsec_v2();
  NvFalconFwsec fw;
  CHECK(nv_falcon_parse_fwsec(file.view(), &fw) == NvFalconStatus::Ok);
  CHECK(nv_falcon_fwsec_dma_bytes(fw, rig.chip) == 0x600);   // code to 0x400, DMEM at 0x400
  CHECK(nv_falcon_fwsec_dma_bytes(fw, chip_of(0x172)) == 0);   // V2 is not the GA102 form
  hardware::driver::DmaBuffer dma;
  CHECK(dma.allocate(rig.gpu.arena, 0x1000, 4096, hardware::driver::DmaZone::Below4G));
  std::vector<uint8_t> bl_code(0x100);
  for (size_t i = 0; i < bl_code.size(); ++i) bl_code[i] = static_cast<uint8_t>(0xb0 + i);
  NvFalconHsBootloader bl;
  bl.start_tag = 0xfd;
  bl.boot_address = 0xfd00;
  bl.code = ConstByteView(bl_code.data(), bl_code.size());

  // The generic bootloader as the falcon runs it: its descriptor, TRANSCFG(4), then the mirror image it DMAs.
  const uint32_t base = rig.config.base;
  GspRig* r = &rig;
  const std::vector<uint8_t> image(fw.image.data(), fw.image.data() + fw.image.size());
  rig.model->on_start = [r, base, image, bl_code](FakeNvFalcon& f) {
    // The bootloader sits in the last IMEM block (64 KiB - 256), tagged start_tag, which is its boot address.
    bool ok = f.boot_vector_at_start() == 0xfd00 && f.imem_tag(0xff) == 0xfd && f.imem(0xff00, 0x100) == bl_code && f.mailbox0_at_start() == 0;
    ok &= (r->gpu.bar.peek(base + 0x600 + 4 * 4) & 7) == 5;
    const std::vector<uint8_t> desc = f.dmem(0, 0x54);
    ok &= le32(desc, 0x20) == 4 && le32(desc, 0x2c) == 0 && le32(desc, 0x30) == 0x100 && le32(desc, 0x34) == 0x200 && le32(desc, 0x38) == 0x200;
    ok &= le32(desc, 0x3c) == 0 && le32(desc, 0x48) == 0x200;
    const uint8_t* mirror = hardware::driver::dma_pointer(le64(desc.data() + 0x24));
    const uint8_t* data = hardware::driver::dma_pointer(le64(desc.data() + 0x40));
    ok &= data == mirror + 0x400;
    ok &= memcmp(mirror, image.data(), 0x100) == 0 && memcmp(mirror + 0x200, image.data() + 0x100, 0x200) == 0;
    ok &= mirror[0x100] == 0 && mirror[0x1ff] == 0;   // the gap between the parts
    ok &= le32(data + 0x6c) == 0x15 && le32(data + 0x180) == 1 && le32(data + 0x1a0) == 0x7fe00;
    if (ok) r->succeed(0x15, 0x7fe00);
    f.halt(ok ? 0 : 0xbad);
  };
  NvFalconFwsecRun run;
  run.fwsec = &fw;
  run.frts_address = 0x7fe00000;
  run.frts_bytes = 0x100000;
  run.dma = dma.view();
  run.bootloader = &bl;
  NvFalconFwsecResult result;
  const NvFalconStatus first = nv_falcon_run_fwsec(*rig.falcon, rig.chip, run, &result);
  if (first != NvFalconStatus::Ok) printf("  turing fwsec: %s mailbox0 %x\n", nv_falcon_status_name(first), result.mailbox0);
  CHECK(first == NvFalconStatus::Ok);
  CHECK(result.mailbox0 == 0 && result.error == 0);
  CHECK(clean(*rig.model));
  // The original image is untouched: the patch went into the DMA copy.
  CHECK(fw.image[0x300 + 0x6c] == 0xad);

  // FWSEC reports an FRTS error; WPR2 elsewhere; the falcon answers with a nonzero MAILBOX0.
  rig.model->on_start = [r](FakeNvFalcon& f) {
    r->gpu.bar.poke(kFwsecFrtsStatus, 0x00030000);
    f.halt(0);
  };
  CHECK(nv_falcon_run_fwsec(*rig.falcon, rig.chip, run, &result) == NvFalconStatus::FirmwareError && result.error == 3);
  rig.model->on_start = [r](FakeNvFalcon& f) {
    r->succeed(0x15, 0x7ff00);
    f.halt(0);
  };
  CHECK(nv_falcon_run_fwsec(*rig.falcon, rig.chip, run, &result) == NvFalconStatus::FirmwareError && result.error == 0);
  rig.model->on_start = [](FakeNvFalcon& f) { f.halt(0x55); };
  rig.gpu.bar.poke(kFwsecFrtsStatus, 0);
  CHECK(nv_falcon_run_fwsec(*rig.falcon, rig.chip, run, &result) == NvFalconStatus::FirmwareError && result.mailbox0 == 0x55);
  // SB: its own status register.
  run.command = NvFalconFwsecCommand::Sb;
  rig.model->on_start = [r](FakeNvFalcon& f) {
    r->succeed(0x19, 0);
    f.halt(0);
  };
  CHECK(nv_falcon_run_fwsec(*rig.falcon, rig.chip, run, &result) == NvFalconStatus::Ok);
  rig.gpu.bar.poke(kFwsecSbStatus, 0x7);
  rig.model->on_start = [](FakeNvFalcon& f) { f.halt(0); };
  CHECK(nv_falcon_run_fwsec(*rig.falcon, rig.chip, run, &result) == NvFalconStatus::FirmwareError && result.error == 7);
  // Arguments: no bootloader, too little DMA memory, a falcon that is not GSP, a chip without FWSEC.
  run.bootloader = nullptr;
  CHECK(nv_falcon_run_fwsec(*rig.falcon, rig.chip, run, &result) == NvFalconStatus::BadArgument);
  run.bootloader = &bl;
  run.dma = dma.view().first(0x5ff);
  CHECK(nv_falcon_run_fwsec(*rig.falcon, rig.chip, run, &result) == NvFalconStatus::BadArgument);
  run.dma = dma.view();
  CHECK(nv_falcon_run_fwsec(*rig.falcon, chip_of(0x140), run, &result) == NvFalconStatus::Unsupported);   // GV100
  CHECK(nv_falcon_run_fwsec(*rig.falcon, chip_of(0x172), run, &result) == NvFalconStatus::BadImage);      // V2 on GA102
  // Overlapping code parts cannot be mirrored.
  File overlap = fwsec_v2();
  overlap.put32(0x20, 0x080);
  NvFalconFwsec bad;
  CHECK(nv_falcon_parse_fwsec(overlap.view(), &bad) == NvFalconStatus::Ok);
  CHECK(nv_falcon_fwsec_dma_bytes(bad, rig.chip) == 0);
}

void test_fwsec_ga102() {
  GspRig rig(0x172);
  File file = fwsec_v3();
  NvFalconFwsec fw;
  CHECK(nv_falcon_parse_fwsec(file.view(), &fw) == NvFalconStatus::Ok);
  CHECK(nv_falcon_fwsec_dma_bytes(fw, rig.chip) == 0x500);
  hardware::driver::DmaBuffer dma;
  CHECK(dma.allocate(rig.gpu.arena, 0x1000, 4096, hardware::driver::DmaZone::Below4G));
  rig.gpu.bar.poke(0x8241c4, 0x0003);   // GSP ucode 2: fuse version 2 -> the second signature
  const uint32_t p2 = rig.config.base + rig.config.falcon2;
  GspRig* r = &rig;
  const std::vector<uint8_t> code(fw.image.data(), fw.image.data() + 0x200);
  uint8_t expected_first = 0x80;
  rig.model->on_start = [r, p2, code, &expected_first](FakeNvFalcon& f) {
    drivertest::RegisterModel& bar = r->gpu.bar;
    bool ok = bar.peek(p2 + 0x210) == 0x100 && bar.peek(p2 + 0x19c) == 0x400 && bar.peek(p2 + 0x198) == 2 && bar.peek(p2 + 0x180) == 1;
    ok &= f.boot_vector_at_start() == 0 && f.imem_secure(0) && f.imem_secure(1) && f.imem_tag(0) == 0 && f.imem(0, 0x200) == code;
    const std::vector<uint8_t> sig = f.dmem(0x100, 384);
    ok &= sig[0] == expected_first && sig[383] == static_cast<uint8_t>(expected_first + 383);
    const std::vector<uint8_t> dmem = f.dmem(0, 0x300);
    ok &= le32(dmem, 0x6c) == 0x15 && le32(dmem, 0x2a0 + 0x20) == 0x40000 && le32(dmem, 0x2a0 + 0x24) == 0x100;
    if (ok) r->succeed(0x15, 0x40000);
    f.halt(ok ? 0 : 0x0bad0001);
  };
  NvFalconFwsecRun run;
  run.fwsec = &fw;
  run.frts_address = 0x40000000;
  run.frts_bytes = 0x100000;
  run.dma = dma.view();
  NvFalconFwsecResult result;
  CHECK(nv_falcon_run_fwsec(*rig.falcon, rig.chip, run, &result) == NvFalconStatus::Ok && result.mailbox0 == 0);
  CHECK(rig.gpu.bar.read_count(0x8241c4) == 1);
  CHECK(clean(*rig.model));
  // Fuse version 1: the first signature; 3: none (nothing started); 0: version bit 0 absent.
  expected_first = 0x40;
  run.fuse_version_known = true;
  run.fuse_version = 1;
  CHECK(nv_falcon_run_fwsec(*rig.falcon, rig.chip, run, &result) == NvFalconStatus::Ok);
  const uint32_t starts = rig.model->starts();
  run.fuse_version = 3;
  CHECK(nv_falcon_run_fwsec(*rig.falcon, rig.chip, run, &result) == NvFalconStatus::NoSignature && rig.model->starts() == starts);
  run.fuse_version = 0;
  CHECK(nv_falcon_run_fwsec(*rig.falcon, rig.chip, run, &result) == NvFalconStatus::NoSignature);
  // The boot ROM refuses a wrong signature: with the fuse saying 1 while the model expects the second one.
  expected_first = 0x80;
  run.fuse_version = 1;
  CHECK(nv_falcon_run_fwsec(*rig.falcon, rig.chip, run, &result) == NvFalconStatus::FirmwareError && result.mailbox0 == 0x0bad0001);
  // V3 on Turing is refused; the fuse read blocked.
  CHECK(nv_falcon_run_fwsec(*rig.falcon, chip_of(0x162), run, &result) == NvFalconStatus::BadImage);
  run.fuse_version_known = false;
  rig.gpu.bar.poke(0x8241c4, 0xbadf1100);
  CHECK(nv_falcon_run_fwsec(*rig.falcon, rig.chip, run, &result) == NvFalconStatus::PrivBlocked);
}

// --- Booter

// nova's TLV container (GspRm.md 8.9): "NVFW", then {tag, length, payload padded to 4}.
struct Tlv {
  File f;
  Tlv() {
    f.bytes = {'N', 'V', 'F', 'W'};
    u32("VERS", 1);
  }
  void block(const char* tag, const std::vector<uint8_t>& payload) {
    for (int i = 0; i < 4; ++i) f.bytes.push_back(static_cast<uint8_t>(tag[i]));
    const size_t at = f.bytes.size();
    f.put32(at, static_cast<uint32_t>(payload.size()));
    f.bytes.insert(f.bytes.end(), payload.begin(), payload.end());
    while (f.bytes.size() % 4) f.bytes.push_back(0);
  }
  void u32(const char* tag, uint32_t v) { block(tag, {static_cast<uint8_t>(v), static_cast<uint8_t>(v >> 8), static_cast<uint8_t>(v >> 16), static_cast<uint8_t>(v >> 24)}); }
};

std::vector<uint8_t> pattern(size_t n, uint8_t seed) {
  std::vector<uint8_t> out(n);
  for (size_t i = 0; i < n; ++i) out[i] = static_cast<uint8_t>(seed + i);
  return out;
}

// A booter: image 0x300 bytes (non-secure 0..0x100, app 0 at 0x100, data at 0x200 with the signature at 0x210), three 0x20-byte
// signatures 0x10.., 0x30.., 0x50.., fuse version 5 on SEC2 ucode 3.
Tlv booter_tlv(bool metadata = true) {
  Tlv t;
  t.block("BLOB", pattern(0x300, 0x80));
  t.u32("CDOF", 0);
  t.u32("CDSZ", 0x100);
  t.u32("A0CO", 0x100);
  t.u32("A0CS", 0x100);
  t.u32("DAOF", 0x200);
  t.u32("DASZ", 0x100);
  t.u32("PLOC", 0x210);
  if (metadata) {
    t.u32("FUSE", 5);
    t.u32("ENID", 1);
    t.u32("UCID", 3);
  }
  t.u32("NSIG", 3);
  std::vector<uint8_t> sigs = pattern(0x20, 0x10);
  for (uint8_t s : pattern(0x20, 0x30)) sigs.push_back(s);
  for (uint8_t s : pattern(0x20, 0x50)) sigs.push_back(s);
  t.block("SIGN", sigs);
  return t;
}

void test_tlv_parsers() {
  Tlv t = booter_tlv();
  NvFalconHsImage image;
  CHECK(nv_falcon_parse_booter_tlv(t.f.view(), &image) == NvFalconStatus::Ok);
  CHECK(image.version == 2 && image.image.size() == 0x300 && image.non_secure.size == 0x100 && image.secure.offset == 0x100);
  CHECK(image.secure_imem_offset == 0x100 && image.data.offset == 0x200 && image.patch_location == 0x210 && image.signature_dmem_offset == 0x10);
  CHECK(image.signature_count == 3 && image.signature_size == 0x20 && image.production[0x20] == 0x30);
  CHECK(image.fuse_version == 5 && image.engine_id == 1 && image.ucode_id == 3);
  fuzz(t.f, [](ConstByteView v) { NvFalconHsImage x; return nv_falcon_parse_booter_tlv(v, &x); }, false);
  Tlv bare = booter_tlv(false);
  CHECK(nv_falcon_parse_booter_tlv(bare.f.view(), &image) == NvFalconStatus::Ok && image.ucode_id == 0);
  // A missing tag, no signatures, signatures that do not divide, a patch location outside the data, a range outside the blob.
  auto variant = [](const std::function<void(Tlv&)>& edit) {
    Tlv v;
    v.block("BLOB", pattern(0x300, 0x80));
    edit(v);
    NvFalconHsImage x;
    return nv_falcon_parse_booter_tlv(v.f.view(), &x);
  };
  auto common = [](Tlv& v, uint32_t nsig, size_t sign, uint32_t ploc, uint32_t a0cs) {
    v.u32("CDOF", 0);
    v.u32("CDSZ", 0x100);
    v.u32("A0CO", 0x100);
    v.u32("A0CS", a0cs);
    v.u32("DAOF", 0x200);
    v.u32("DASZ", 0x100);
    v.u32("PLOC", ploc);
    v.u32("NSIG", nsig);
    v.block("SIGN", pattern(sign, 1));
  };
  CHECK(variant([&](Tlv& v) { common(v, 3, 0x60, 0x210, 0x100); }) == NvFalconStatus::Ok);
  CHECK(variant([&](Tlv& v) { common(v, 0, 0x60, 0x210, 0x100); }) == NvFalconStatus::BadImage);
  CHECK(variant([&](Tlv& v) { common(v, 3, 0x61, 0x210, 0x100); }) == NvFalconStatus::BadImage);
  CHECK(variant([&](Tlv& v) { common(v, 3, 0x60, 0x1f0, 0x100); }) == NvFalconStatus::BadImage);
  CHECK(variant([&](Tlv& v) { common(v, 3, 0x60, 0x2f0, 0x100); }) == NvFalconStatus::BadImage);   // signature runs past the data
  CHECK(variant([&](Tlv& v) { common(v, 3, 0x60, 0x210, 0x300); }) == NvFalconStatus::BadImage);
  CHECK(variant([](Tlv& v) { v.u32("CDSZ", 0x100); }) == NvFalconStatus::BadImage);

  Tlv gen;
  gen.block("BLOB", pattern(0x300, 0x40));
  gen.u32("CDSZ", 0x200);
  gen.u32("STRT", 0xfd);
  NvFalconHsBootloader bl;
  CHECK(nv_falcon_parse_gen_bootloader_tlv(gen.f.view(), &bl) == NvFalconStatus::Ok);
  CHECK(bl.start_tag == 0xfd && bl.boot_address == 0xfd00 && bl.code.size() == 0x200 && bl.code[0] == 0x40);
  fuzz(gen.f, [](ConstByteView v) { NvFalconHsBootloader x; return nv_falcon_parse_gen_bootloader_tlv(v, &x); }, false);
  Tlv big;
  big.block("BLOB", pattern(0x100, 0));
  big.u32("CDSZ", 0x101);
  big.u32("STRT", 1);
  CHECK(nv_falcon_parse_gen_bootloader_tlv(big.f.view(), &bl) == NvFalconStatus::BadImage);
  Tlv nostart;
  nostart.block("BLOB", pattern(0x100, 0));
  nostart.u32("CDSZ", 0x100);
  CHECK(nv_falcon_parse_gen_bootloader_tlv(nostart.f.view(), &bl) == NvFalconStatus::BadImage);
}

struct Sec2Rig {
  explicit Sec2Rig(uint32_t chipset) : gpu(chipset << 20), chip(chip_of(chipset)) {
    NvFalconEngineSpec spec;
    spec.enable_mask = 1u << 22;
    if (nv_falcon_config(chip, NvFalconEngine::Sec2, spec, &config) != NvFalconStatus::Ok) printf("  no SEC2 config\n");
    FakeNvFalcon::Options o;
    o.base = config.base;
    o.falcon2 = config.falcon2;
    o.pmc_mask = spec.enable_mask;
    o.engine_reset = true;
    o.imem_bytes = 0x8000;
    o.dmem_bytes = 0x4000;
    o.emem_bytes = 0x2000;
    if (chip.ga102_or_later) {
      o.scrub = FakeNvFalcon::Scrub::Hwcfg2;
      o.ga102 = true;
      o.riscv = true;
      o.security = 2;
    }
    model = std::make_unique<FakeNvFalcon>(gpu, o);
    falcon = std::make_unique<NvFalcon>(gpu.bar, gpu.time, config);
  }
  FakeNvGpu gpu;
  NvFalconChip chip;
  NvFalconConfig config;
  std::unique_ptr<FakeNvFalcon> model;
  std::unique_ptr<NvFalcon> falcon;
};

void test_booter() {
  Tlv t = booter_tlv();
  NvFalconHsImage image;
  CHECK(nv_falcon_parse_booter_tlv(t.f.view(), &image) == NvFalconStatus::Ok);
  {  // Turing: PIO, the first (only) production signature
    Sec2Rig rig(0x164);
    std::vector<uint8_t> copy(image.image.data(), image.image.data() + image.image.size());
    const std::vector<uint8_t> original = copy;
    rig.model->on_start = [original](FakeNvFalcon& f) {
      bool ok = f.boot_vector_at_start() == 0 && f.mailbox0_at_start() == 0x89abc000 && f.mailbox1_at_start() == 0x12;
      ok &= f.imem_tag(0) == 0 && !f.imem_secure(0) && f.imem_tag(1) == 1 && f.imem_secure(1);
      ok &= f.imem(0, 0x200) == std::vector<uint8_t>(original.begin(), original.begin() + 0x200);
      const std::vector<uint8_t> data = f.dmem(0, 0x100);
      ok &= data[0] == original[0x200] && data[0x10] == 0x10 && data[0x2f] == 0x2f && data[0x30] == original[0x230];
      f.halt(ok ? 0 : 0x77);
    };
    NvFalconBooterRun run;
    run.image = &image;
    run.image_bytes = ByteView(copy.data(), copy.size());
    run.argument = 0x0000001289abc000ull;
    NvFalconBootResult result;
    CHECK(nv_falcon_run_booter(*rig.falcon, rig.chip, run, &result) == NvFalconStatus::Ok && result.mailbox0 == 0);
    CHECK(clean(*rig.model));
    // A booter error code; the unload argument; an image whose code part is not on a block.
    rig.model->on_start = [](FakeNvFalcon& f) { f.halt(f.mailbox0_at_start() == 0xff && f.mailbox1_at_start() == 0xff ? 0 : 0x31); };
    CHECK(nv_falcon_run_booter(*rig.falcon, rig.chip, run, &result) == NvFalconStatus::FirmwareError && result.mailbox0 == 0x31);
    run.argument = kBooterUnloadArgument;
    CHECK(nv_falcon_run_booter(*rig.falcon, rig.chip, run, &result) == NvFalconStatus::Ok);
    NvFalconHsImage odd = image;
    odd.secure_imem_offset = 0x180;
    run.image = &odd;
    CHECK(nv_falcon_run_booter(*rig.falcon, rig.chip, run, &result) == NvFalconStatus::BadImage);
    run.image = &image;
    run.image_bytes = ByteView(copy.data(), 0x2ff);
    CHECK(nv_falcon_run_booter(*rig.falcon, rig.chip, run, &result) == NvFalconStatus::BadArgument);
    run.image_bytes = ByteView(copy.data(), copy.size());
    // Before Turing, and on a falcon that is not SEC2.
    CHECK(nv_falcon_run_booter(*rig.falcon, chip_of(0x140), run, &result) == NvFalconStatus::Unsupported);
    NvFalcon gsp(rig.gpu.bar, rig.gpu.time, NvFalconConfig{});
    CHECK(nv_falcon_run_booter(gsp, rig.chip, run, &result) == NvFalconStatus::BadArgument);
  }
  {  // GA102: through the boot ROM with the fused signature (SEC2 ucode 3, fuse version 4: index 1)
    Sec2Rig rig(0x174);
    hardware::driver::DmaBuffer buffer;
    CHECK(buffer.allocate(rig.gpu.arena, 0x300, 4096, hardware::driver::DmaZone::Below4G));
    CHECK(buffer.view().first(image.image.size()).copy_from(image.image));
    rig.gpu.bar.poke(0x824148, 0x000f);
    const uint32_t p2 = rig.config.base + rig.config.falcon2;
    drivertest::RegisterModel* bar = &rig.gpu.bar;
    rig.model->on_start = [p2, bar](FakeNvFalcon& f) {
      bool ok = bar->peek(p2 + 0x210) == 0x10 && bar->peek(p2 + 0x19c) == 1 && bar->peek(p2 + 0x198) == 3 && f.boot_vector_at_start() == 0x100;
      ok &= f.mailbox0_at_start() == 0x200000 && f.mailbox1_at_start() == 0 && f.imem_secure(0) && f.dmem(0x10, 1)[0] == 0x30;
      f.halt(ok ? 0 : 0x0bad0001);
    };
    NvFalconBooterRun run;
    run.image = &image;
    run.image_bytes = buffer.view();
    run.argument = 0x200000;
    NvFalconBootResult result;
    CHECK(nv_falcon_run_booter(*rig.falcon, rig.chip, run, &result) == NvFalconStatus::Ok);
    CHECK(clean(*rig.model));
    run.fuse_version_known = true;
    run.fuse_version = 5;   // index 0: the boot ROM refuses
    CHECK(nv_falcon_run_booter(*rig.falcon, rig.chip, run, &result) == NvFalconStatus::FirmwareError && result.mailbox0 == 0x0bad0001);
  }
}

}  // namespace

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  test_fwsec_parse();
  test_fwsec_patch();
  test_fwsec_turing();
  test_fwsec_ga102();
  test_tlv_parsers();
  test_booter();
  if (g_failed) {
    printf("NvFalconGspBootTest: %d failed\n", g_failed);
    return 1;
  }
  printf("NvFalconGspBootTest: all passed\n");
  return 0;
}
