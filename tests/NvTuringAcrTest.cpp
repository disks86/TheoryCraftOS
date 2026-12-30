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

// NvTuringAcr (docs/Hardware/Nvidia/TuringAndLater.md 7.2 step 7, 7.3; Falcon.md 7.9, 8.4 to 8.8, 8.11) on TU104 without GSP-RM, against
// the falcon models of the Falcon unit's tests (SEC2 with its LS RTOS, GSP, the PMU, FECS and GPCCS on one FakeNvGpu) and the VRAM and MMU
// of FakeNvTuringHost behind one BAR0: the HS ACR model checks its descriptor (reached through the ACR instance block and the VER2 walk
// of the ACR address space) and the WPR image in VRAM, then sets the memory controller's bounds; SEC2's RTOS answers BOOTSTRAP_FALCON and
// UNLOAD; FECS and GPCCS start as NVIDIA's firmware does. Then every refusal and failure, each with everything undone, every allocation
// failure, the GR re-bootstrap and stop and boot again (resume). The same chain on GA102, GA104 and GA107: HS v2 images loaded by the boot
// ROM by physical DMA (the AHESASC model finds its descriptor in DMEM and the v2 WPR image in VRAM), the SEC2 LS image with its secure
// bootloader and the PKC signature of hs_bl_sig.bin, FECS and GPCCS code and data from NET_img.bin behind the 0x10de bootloaders,
// BOOTSTRAP_FALCON _v1, the unload image on SEC2; its own missing files, truncations, bit flips, failures and allocation failures.
#include <string.h>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>
#include "FakeNvFalcon.hpp"
#include "FakeNvFalconGr.hpp"
#include "FakeNvFalconRtos.hpp"
#include "FakeNvTuringCheck.hpp"
#include "FakeNvTuringHost.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconStructures.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringAcr.hpp"

using namespace hardware::nv_turing;
using namespace hardware::nv_falcon;
using drivertest::FakeNvFalcon;
using drivertest::FakeNvFalconGr;
using drivertest::FakeNvFalconRtos;
using drivertest::FakeNvGpu;
using nvturingtest::FakeNvTuringHost;
namespace mf = hardware::nv_memfifo;
using R = NvTuringFirmwareRole;
using Bytes = std::vector<uint8_t>;

namespace {

void put32(Bytes& b, size_t at, uint32_t v) {
  if (b.size() < at + 4) b.resize(at + 4, 0);
  for (int i = 0; i < 4; ++i) b[at + i] = static_cast<uint8_t>(v >> (8 * i));
}
void fill(Bytes& b, size_t at, size_t n, uint8_t seed) {
  if (b.size() < at + n) b.resize(at + n, 0);
  for (size_t i = 0; i < n; ++i) b[at + i] = static_cast<uint8_t>(seed + i);
}
uint32_t le32(const uint8_t* p) { return uint32_t{p[0]} | uint32_t{p[1]} << 8 | uint32_t{p[2]} << 16 | uint32_t{p[3]} << 24; }
uint32_t le32(const Bytes& b, size_t at) { return le32(b.data() + at); }
uint64_t le64(const Bytes& b, size_t at) { return le32(b, at) | uint64_t{le32(b, at + 4)} << 32; }

// ---- The firmware files (Falcon.Structures.md layouts) ----

// An HS v1 file: nvfw_bin_hdr, nvfw_hs_header at 0x20, the load header at 0x40 (non-secure 0..0x100, apps at 0x100 and 0x700, data at
// 0x400, 0x300 bytes), debug and production signatures, the signature patched at image 0x410; the image (0x800 bytes) at file 0x100.
Bytes hs_v1(uint8_t seed) {
  Bytes f;
  put32(f, 0x00, kBinMagicIndirect);
  put32(f, 0x04, 1);
  put32(f, 0x08, 0x900);
  put32(f, 0x0c, 0x20);
  put32(f, 0x10, 0x100);
  put32(f, 0x14, 0x800);
  put32(f, 0x20, 0x80);   // sig_dbg
  put32(f, 0x24, 0x10);
  put32(f, 0x28, 0x90);   // sig_prod
  put32(f, 0x2c, 0x10);
  put32(f, 0x30, 0xa0);   // patch_loc -> 0x410
  put32(f, 0x34, 0xa4);   // patch_sig -> 0
  put32(f, 0x38, 0x40);
  put32(f, 0x3c, 0x24);
  put32(f, 0x40, 0);
  put32(f, 0x44, 0x100);
  put32(f, 0x48, 0x400);
  put32(f, 0x4c, 0x300);
  put32(f, 0x50, 2);
  put32(f, 0x54, 0x100);
  put32(f, 0x58, 0x700);
  put32(f, 0x5c, 0x200);
  put32(f, 0x60, 0x100);
  fill(f, 0x80, 0x10, 0xd0);
  fill(f, 0x90, 0x10, 0xa0);
  put32(f, 0xa0, 0x410);
  put32(f, 0xa4, 0);
  fill(f, 0x100, 0x800, seed);
  return f;
}

// An HS bootloader file (nvfw_bin_hdr + nvfw_bl_desc at 0x18): `code` bytes of code at data 0, start tag `tag`.
Bytes bootloader(uint32_t tag, uint32_t code, uint8_t seed) {
  Bytes f;
  put32(f, 0x00, kBinMagicIndirect);
  put32(f, 0x04, 1);
  put32(f, 0x08, 0x40 + code);
  put32(f, 0x0c, 0x18);
  put32(f, 0x10, 0x40);
  put32(f, 0x14, code);
  put32(f, 0x18, tag);
  put32(f, 0x1c, 0);
  put32(f, 0x20, 0);
  put32(f, 0x24, code);
  put32(f, 0x28, code);
  put32(f, 0x2c, 0);
  fill(f, 0x40, code, seed);
  return f;
}

// lsf_signature_v1 (192 bytes) of falcon `id`.
Bytes signature(uint32_t id, uint8_t seed) {
  Bytes s(192, 0);
  fill(s, 0, 0x20, seed);
  put32(s, 0x40, 1);
  put32(s, 0x48, id);
  put32(s, 0x4c, 1);
  put32(s, 0x50, 0x21);
  return s;
}

// nvfw_ls_desc_v1 (656 bytes) for a SEC2 image of 0x1100 bytes: bootloader 0..0xe0 at IMEM 0xfd00, app 0x100..0x1100 (resident code
// 0..0x7f0, data 0x800..0xbf8).
Bytes sec2_desc() {
  Bytes d(656, 0);
  put32(d, 0x00, 656);
  put32(d, 0x04, 0x1100);
  put32(d, 0x50, 0);
  put32(d, 0x54, 0xe0);
  put32(d, 0x58, 0xfd00);
  put32(d, 0x5c, 0xfd00);
  put32(d, 0x60, 0x100);
  put32(d, 0x64, 0x1000);
  put32(d, 0x68, 0);
  put32(d, 0x6c, 0x40);
  put32(d, 0x70, 0);
  put32(d, 0x74, 0);
  put32(d, 0x78, 0x7f0);
  put32(d, 0x7c, 0x800);
  put32(d, 0x80, 0x3f8);
  return d;
}

// ---- The GA10x files (Falcon.Structures.md layouts; 7.3 for NET_img.bin) ----

// An HS v2 file: nvfw_bin_hdr, nvfw_hs_header_v2 at 0x20, three 0x20-byte production signatures at 0x100, the load header at 0x60 (OS
// 0..0x100, app 0 at 0x100 of 0x100 bytes, data at 0x200 of 0x300 bytes), the signature patched at image 0x210 (DMEM 0x10), metadata
// {fuse 5, `engine`, ucode 3}; the image (0x600 bytes) at file 0x200 filled from `seed`, so DMEM 0x100 of a loaded copy reads `seed`.
Bytes hs_v2(uint8_t seed, uint32_t engine) {
  Bytes f;
  put32(f, 0x00, kBinMagicIndirect);
  put32(f, 0x04, 2);
  put32(f, 0x08, 0x800);
  put32(f, 0x0c, 0x20);
  put32(f, 0x10, 0x200);
  put32(f, 0x14, 0x600);
  put32(f, 0x20, 0x100);
  put32(f, 0x24, 0x60);
  put32(f, 0x28, 0xc0);
  put32(f, 0x2c, 0xc4);
  put32(f, 0x30, 0xd0);
  put32(f, 0x34, 12);
  put32(f, 0x38, 0xc8);
  put32(f, 0x3c, 0x60);
  put32(f, 0x40, 0x24);
  put32(f, 0x60, 0);
  put32(f, 0x64, 0x100);
  put32(f, 0x68, 0x200);
  put32(f, 0x6c, 0x300);
  put32(f, 0x70, 1);
  put32(f, 0x74, 0x100);
  put32(f, 0x78, 0x100);
  put32(f, 0xc0, 0x210);
  put32(f, 0xc4, 0);
  put32(f, 0xc8, 3);
  put32(f, 0xd0, 5);
  put32(f, 0xd4, engine);
  put32(f, 0xd8, 3);
  fill(f, 0x100, 0x60, 0x10);
  fill(f, 0x200, 0x600, seed);
  return f;
}

// The GA10x gr/*_bl.bin: the 0x10de header (size, code offset, code size) and `code` bytes of code at 0x20.
Bytes net_bootloader(uint32_t code, uint8_t seed) {
  Bytes f;
  put32(f, 0x00, 0x10de);
  put32(f, 0x04, 1);
  put32(f, 0x08, 0x20 + code);
  put32(f, 0x0c, 0x20);
  put32(f, 0x10, code);
  fill(f, 0x20, code, seed);
  return f;
}

// lsf_signature_v2 (2248 bytes) of falcon `id`: falcon_id at 0x08, production present.
Bytes signature_v2(uint32_t id, uint8_t seed) {
  Bytes s(2248, 0);
  put32(s, 0x08, id);
  s[0x0c] = 1;
  fill(s, 0x14, 0x40, seed);
  return s;
}

// nvfw_ls_desc_v2 (656 bytes) for a SEC2 image of 0x1100 bytes with a secure bootloader: the v1 head shifted by secure_bootloader at 0x50.
Bytes sec2_desc_v2() {
  Bytes d(656, 0);
  put32(d, 0x00, 656);
  put32(d, 0x04, 0x1100);
  put32(d, 0x50, 1);
  put32(d, 0x54, 0);
  put32(d, 0x58, 0xe0);
  put32(d, 0x5c, 0xfd00);
  put32(d, 0x60, 0xfd00);
  put32(d, 0x64, 0x100);
  put32(d, 0x68, 0x1000);
  put32(d, 0x70, 0x40);
  put32(d, 0x7c, 0x7f0);
  put32(d, 0x80, 0x800);
  put32(d, 0x84, 0x3f8);
  return d;
}

// hs_bl_sig.bin: nvfw_bin_hdr, the hsbl header at 0x10, two 0x20-byte signatures at 0x80, the metadata {fuse 1, SEC2, ucode 1} at 0x40.
Bytes hsbl_signature() {
  Bytes h;
  put32(h, 0x00, kBinMagicIndirect);
  put32(h, 0x0c, 0x10);
  put32(h, 0x10, 0x80);
  put32(h, 0x14, 0x40);
  put32(h, 0x18, 0x30);
  put32(h, 0x1c, 0x34);
  put32(h, 0x20, 0x40);
  put32(h, 0x24, 12);
  put32(h, 0x28, 0x38);
  put32(h, 0x30, 0x100);
  put32(h, 0x34, 0);
  put32(h, 0x38, 2);
  put32(h, 0x40, 1);
  put32(h, 0x44, 1);
  put32(h, 0x48, 1);
  fill(h, 0x80, 0x40, 0x60);
  return h;
}

// NET_img.bin with every region 7.3 needs: FECS data (0) and code (1), GPCCS data (2) and code (3), and the lists.
Bytes net_image() {
  struct Region {
    uint32_t id;
    Bytes bytes;
  };
  auto pairs = [](std::initializer_list<std::pair<uint32_t, uint32_t>> entries) {
    Bytes out;
    for (const auto& e : entries) {
      put32(out, out.size(), e.first);
      put32(out, out.size(), e.second);
    }
    return out;
  };
  Bytes fecs_code, fecs_data, gpccs_code, gpccs_data, b64, ctx;
  fill(fecs_code, 0, 0x1234, 0x21);
  fill(fecs_data, 0, 0x345, 0x61);
  fill(gpccs_code, 0, 0x900, 0x22);
  fill(gpccs_data, 0, 0x100, 0x62);
  for (uint32_t v : {0x5bc0u, 1u, 2u}) put32(b64, b64.size(), v);
  for (uint32_t v : {0x419f78u, 0u, 0x10bebu, 0x418800u, 0u, 5u}) put32(ctx, ctx.size(), v);
  const std::vector<Region> regions = {
      {0, fecs_data}, {1, fecs_code}, {2, gpccs_data}, {3, gpccs_code},
      {4, pairs({{0xe100, 0}, {0x5bd0, 3}})}, {5, ctx}, {7, pairs({{(0x0123u << 16) | 0xc797, 9}})}, {28, pairs({{0x6000, 1}})}, {34, b64},
      {48, pairs({{0x400500, 1}})}, {49, pairs({{0x418000, 3}})}, {50, pairs({})}, {51, pairs({{0x41a000, 4}})},
  };
  Bytes out;
  put32(out, 0, 1);
  put32(out, 4, static_cast<uint32_t>(regions.size()));
  uint32_t offset = 8 + 12 * static_cast<uint32_t>(regions.size());
  for (const Region& r : regions) {
    put32(out, out.size(), r.id);
    put32(out, out.size(), static_cast<uint32_t>(r.bytes.size()));
    put32(out, out.size(), offset);
    offset += static_cast<uint32_t>(r.bytes.size());
  }
  for (const Region& r : regions) out.insert(out.end(), r.bytes.begin(), r.bytes.end());
  return out;
}

class Firmware final : public hardware::driver::IFirmwareSource {
 public:
  std::map<std::string, Bytes> files;
  bool read(StringView name, ByteBuffer& out) override {
    const auto it = files.find(std::string(name.data(), name.size()));
    if (it == files.end()) return false;
    out.clear();
    return out.append(ConstByteView(it->second.data(), it->second.size()));
  }
};

std::string name_of(const NvTuringFirmwareList& list, R role) {
  const NvTuringFirmwareFile* f = list.find(role);
  return f ? std::string(f->name.c_str()) : std::string();
}

// ---- BAR0: the falcons' registers on the FakeNvGpu, PRAMIN and the MMU on FakeNvTuringHost ----

class Bar0 final : public hardware::driver::IRegisterSpace {
 public:
  Bar0(FakeNvGpu& gpu, FakeNvTuringHost& host) : gpu_(gpu), host_(host) {}
  uint64_t read(uint64_t offset, uint8_t bytes) override { return host_side(offset) ? host_.bar0.read(offset, bytes) : gpu_.bar.read(offset, bytes); }
  void write(uint64_t offset, uint8_t bytes, uint64_t value) override {
    if (host_side(offset)) host_.bar0.write(offset, bytes, value);
    else gpu_.bar.write(offset, bytes, value);
  }
  uint64_t length() const override { return 0x1000000; }

 private:
  static bool host_side(uint64_t offset) {
    return offset == 0x1700 || (offset >= 0x700000 && offset < 0x800000) || (offset >= 0xb80000 && offset < 0xb84000) ||
           (offset >= 0x100c00 && offset < 0x100d00 && offset != 0x100cd4);
  }
  FakeNvGpu& gpu_;
  FakeNvTuringHost& host_;
};

FakeNvFalcon::Options falcon_options(const NvFalconConfig& c, uint32_t emem, bool ga102) {
  FakeNvFalcon::Options o;
  o.base = c.base;
  o.falcon2 = c.falcon2;
  o.pmc_mask = c.pmc_enable;
  o.engine_reset = c.engine_reset;
  o.riscv = c.riscv;
  o.fbif = c.fbif;
  o.pmu_bind = c.pmu_bind;
  o.icd_state = c.bind_state == NvFalconBindState::Icd;
  o.imem_bytes = 0x10000;
  o.dmem_bytes = 0x4000;
  o.emem_bytes = emem;
  if (ga102) {
    // GA102 falcons (Falcon.md 7.1, 7.4): HWCFG2 scrubbing, the RISC-V core beside the falcon, the boot ROM with security level 2.
    o.scrub = FakeNvFalcon::Scrub::Hwcfg2;
    o.ga102 = true;
    o.riscv = true;
    o.security = 2;
  }
  return o;
}

NvFalconConfig config_of(uint32_t chipset, NvFalconEngine engine) {
  NvFalconChip chip;
  NvFalconConfig c;
  if (!nv_falcon_chip(chipset, &chip) || nv_falcon_config(chip, engine, NvFalconEngineSpec{}, &c) != NvFalconStatus::Ok) return NvFalconConfig{};
  return c;
}

// The seeds of the HS images (a loaded copy's DMEM 0x100 reads its seed: how the models tell the images apart).
constexpr uint8_t kAhesascSeed = 0x01, kAsbSeed = 0x41, kUnloadSeed = 0x81;

// The whole board of this test: TU104 (0x164) by default, or a GA10x chip.
struct Board {
  const uint16_t chipset;
  const bool ga10x = chipset >= 0x172;
  FakeNvGpu gpu{uint32_t{chipset} << 20};
  FakeNvTuringHost host{chipset};
  Bar0 bar{gpu, host};
  const NvTuringChip& chip = *nv_turing_find_chip(chipset);
  NvFalconAcrChip acr_chip;
  NvFalconConfig sec2_config = config_of(chipset, NvFalconEngine::Sec2);
  NvFalconConfig gsp_config = config_of(chipset, NvFalconEngine::Gsp);
  NvFalconConfig pmu_config = config_of(chipset, NvFalconEngine::Pmu);
  FakeNvFalcon sec2{gpu, falcon_options(sec2_config, 0x2000, ga10x)};
  FakeNvFalcon gsp{gpu, falcon_options(gsp_config, 0, ga10x)};
  // The unload falcon of Turing (GA10x unloads on SEC2 and has no PMU falcon in the Falcon unit's table).
  std::unique_ptr<FakeNvFalcon> pmu = ga10x ? nullptr : std::make_unique<FakeNvFalcon>(gpu, falcon_options(pmu_config, 0, false));
  FakeNvFalconRtos rtos{gpu, sec2, rtos_options()};
  FakeNvFalconGr gr{gpu, FakeNvFalconGr::Firmware::External};
  NvTuringInstmem instmem{host.arena};
  NvTuringGrFirmware grfw{host.arena};
  Firmware firmware;
  NvTuringFirmwareList list;
  // The allocator of the chain's own buffers (files, HS copies): on GA10x the falcon models' physical DMA reads them, so they come from
  // the arena those models check device addresses against.
  drivertest::DmaArena& arena = ga10x ? gpu.arena : host.arena;
  NvTuringAcr acr{arena};

  // What the HS ACR model saw and did.
  uint64_t wpr_start = 0, wpr_end = 0;   // the bounds the memory controller reports
  bool hs_next = true;                   // the next SEC2 start runs the HS image (otherwise the LS RTOS)
  uint32_t ahesasc_runs = 0, asb_runs = 0, unload_runs = 0, rtos_starts = 0;
  uint32_t ahesasc_result = 0, asb_result = 0;
  bool descriptor_ok = false, wpr_ok = false, bootloader_ok = false, gpccs_priv = false;
  uint32_t bootstrap_error = 0, bootstrap_error_id = 0;
  std::vector<uint32_t> bootstrapped;
  bool unload_halts = true;

  explicit Board(uint16_t c = 0x164) : chipset(c) {
    (void)nv_falcon_acr_chip(chip_of(), &acr_chip);
    // 7.2 step 1: VRAM, then instance memory through PRAMIN.
    mf::NvMemFifoVram vram;
    CHECK(nv_turing_detect_vram(chip, host.bar0, &vram) == NvTuringBringUpStatus::Ok);
    CHECK(instmem.init(chip, bar, vram) == NvTuringMemStatus::Ok);
    rtos.auto_init = false;
    rtos.on_start = [this]() { sec2_start(); };
    rtos.on_command = [this](const Bytes& c) { return command(c); };
    gsp.on_start = [this](FakeNvFalcon& f) { asb(f); };
    CHECK(nv_turing_firmware_files(chip, NvTuringFirmwarePath::NonGsp, hardware::nv_gsp::NvGspVersion::R570, &list) == NvTuringFirmwareStatus::Ok);
    Bytes image;
    fill(image, 0, 0x1100, 0x31);
    put(R::Sec2Image, image);
    if (ga10x) {
      ga10x_files();
      return;
    }
    // The memory controller's WPR query (Falcon.md 8.4: 0x100cd4 = 2 / 3).
    drivertest::RegisterModel* regs = &gpu.bar;
    gpu.bar.define(0x100cd4).on_write([this, regs](uint64_t v) {
      if (v == 2) regs->poke(0x100cd4, static_cast<uint32_t>(wpr_start >> 8) | 0x2);
      if (v == 3) regs->poke(0x100cd4, static_cast<uint32_t>((wpr_end - 0x20000) >> 8) | 0x3);
    });
    // GP102..TU1xx PMU: it binds through PMU_NEW_INSTBLK but reports the bind state in its own 0x0dc (Falcon unit status: settled from
    // nouveau); the falcon model reads the ICD there for every PMU, so the generic register is modelled here from its state.
    FakeNvFalcon* p = pmu.get();
    gpu.bar.define(pmu_config.base + 0x0dc).on_read([p](uint64_t) { return uint64_t{p->bind_state()} << 12; });
    pmu->on_start = [this](FakeNvFalcon& f) {
      ++unload_runs;
      wpr_start = wpr_end = 0;   // the unload takes the protection away
      if (unload_halts) f.halt(acr_chip.unload.mailbox0_ok);
    };
    put(R::Sec2Desc, sec2_desc());
    put(R::Sec2Sig, signature(kLsfSec2, 0x50));
    put(R::AcrBootloader, bootloader(0xfd, 0x100, 0x5a));
    put(R::AcrAhesasc, hs_v1(kAhesascSeed));
    put(R::AcrAsb, hs_v1(kAsbSeed));
    put(R::AcrUnloadBootloader, bootloader(0xfd, 0x100, 0x6a));
    put(R::AcrUnload, hs_v1(kUnloadSeed));
    put(R::FecsBootloader, bootloader(0x7e, 0x200, 0x11));
    Bytes inst, data;
    fill(inst, 0, 0x1234, 0x21);
    fill(data, 0, 0x345, 0x61);
    put(R::FecsInst, inst);
    put(R::FecsData, data);
    put(R::FecsSig, signature(kLsfFecs, 0x70));
    put(R::GpccsBootloader, bootloader(0x34, 0x180, 0x12));
    fill(inst, 0, 0x900, 0x22);
    fill(data, 0, 0x100, 0x62);
    put(R::GpccsInst, Bytes(inst.begin(), inst.begin() + 0x900));
    put(R::GpccsData, Bytes(data.begin(), data.begin() + 0x100));
    put(R::GpccsSig, signature(kLsfGpccs, 0x90));
  }

  // GA10x (section 8): the SEC2 v2 descriptor with its secure bootloader and hs_bl_sig.bin, HS v2 ACR images without bootloaders, the GR
  // bootloaders in the 0x10de format with v2 signatures, and NET_img.bin (loaded into `grfw`, which the chain takes the code from). The
  // fuses the HS v2 loads read are 0 (the last signature of each file).
  void ga10x_files() {
    put(R::Sec2Desc, sec2_desc_v2());
    put(R::Sec2Sig, signature_v2(kLsfSec2, 0x50));
    put(R::Sec2HsBootloaderSig, hsbl_signature());
    put(R::AcrAhesasc, hs_v2(kAhesascSeed, 1));       // SEC2 (fuse engine bit 0)
    put(R::AcrAsb, hs_v2(kAsbSeed, 1u << 10));        // GSP (fuse engine bit 10)
    put(R::AcrUnload, hs_v2(kUnloadSeed, 1));
    put(R::FecsBootloader, net_bootloader(0x200, 0x11));
    put(R::FecsSig, signature_v2(kLsfFecs, 0x70));
    put(R::GpccsBootloader, net_bootloader(0x180, 0x12));
    put(R::GpccsSig, signature_v2(kLsfGpccs, 0x90));
    put(R::NetImage, net_image());
    for (const auto& [engine, ucode] : {std::pair<uint32_t, uint32_t>{1, 1}, {1, 3}, {1u << 10, 3}}) {
      uint32_t offset = 0;
      if (nv_falcon_fuse_register(engine, ucode, &offset) == NvFalconStatus::Ok) gpu.bar.define(offset).reset_value(0);
    }
    const Bytes& net = file(R::NetImage);
    CHECK(grfw.load_net_image(ConstByteView(net.data(), net.size())) == NvTuringFirmwareStatus::Ok);
  }

  NvFalconChip chip_of() const {
    NvFalconChip c;
    (void)nv_falcon_chip(chipset, &c);
    return c;
  }
  FakeNvFalconRtos::Options rtos_options() const {
    FakeNvFalconRtos::Options f;
    f.kind = ga10x ? FakeNvFalconRtos::Kind::Sec2V1 : FakeNvFalconRtos::Kind::Sec2;
    f.base = sec2_config.base;
    // TU102+ SEC2 queue registers (Falcon.Registers.md); GA102 keeps them, with the queues in EMEM.
    f.command_head = 0xc00, f.command_tail = 0xc04, f.command_stride = 8, f.message_head = 0xc80, f.message_tail = 0xc84, f.message_stride = 8;
    const uint32_t emem = ga10x ? 0x01000000u : 0;
    f.command = {emem + 0x1000, 0x100, 0};
    f.command_low = {emem + 0x1100, 0x80, 1};
    f.message = {emem + 0x1800, 0x100, 0};
    return f;
  }
  void put(R role, Bytes bytes) { firmware.files[name_of(list, role)] = std::move(bytes); }
  void drop(R role) { firmware.files.erase(name_of(list, role)); }
  Bytes& file(R role) { return firmware.files[name_of(list, role)]; }

  NvTuringAcrSetup setup() {
    NvTuringAcrSetup s;
    s.chip = &chip;
    s.bar0 = &bar;
    s.time = &gpu.time;
    s.instmem = &instmem;
    s.firmware = &firmware;
    s.gr = ga10x ? &grfw : nullptr;
    return s;
  }

  // The HS image's view of its data: the BL descriptor at DMEM 0 (flcn_bl_dmem_desc_v2-like: the data VA at 0x40), the VA translated
  // through the instance block the falcon was bound to (its 0x200/0x204 words, 9.1/9.2).
  const uint8_t* hs_data(FakeNvFalcon& f, bool* through_space) {
    const Bytes d = f.dmem(0, 0x54);
    const uint64_t va = le64(d, 0x40);
    const uint64_t block = acr.acr_instance();
    FakeNvTuringHost::Physical p;
    *through_space = block != 0 && host.translate(host.vram32(block + 0x200), host.vram32(block + 0x204), va, &p) && p.system;
    return *through_space ? static_cast<const uint8_t*>(hardware::driver::dma_pointer(p.address)) : nullptr;
  }
  uint32_t vram(uint64_t offset) { return host.vram32(acr.state().allocation + offset); }

  void sec2_start() {
    if (!hs_next) {
      ++rtos_starts;
      hs_next = true;
      return;
    }
    rtos.auto_init = false;
    if (ga10x) {
      ga10x_sec2_hs();
      return;
    }
    // AHESASC (8.4): the flcn_acr_desc_v1 in its data, the WPR image in the shadow half of VRAM, then the region protected.
    ++ahesasc_runs;
    bool mapped = false;
    const uint8_t* data = hs_data(sec2, &mapped);
    const uint64_t shadow = acr.state().allocation;
    const uint64_t start = shadow + acr.state().allocation_bytes / 2;
    const uint64_t end = shadow + acr.state().allocation_bytes;
    descriptor_ok = mapped && le32(data + 0x210) == 1 && le32(data + 0x220) == uint32_t(start >> 8) && le32(data + 0x224) == uint32_t(end >> 8) &&
                    le32(data + 0x238) == uint32_t(shadow >> 8);
    bootloader_ok = sec2.boot_vector_at_start() == 0xfd00;
    // wpr_header_v1 x 3 + terminator; GSP-lite owns them, lazily (TU102+).
    wpr_ok = vram(0) == kLsfSec2 && vram(8) == kLsfGspLite && vram(12) == 1 && vram(24) == kLsfFecs && vram(48) == kLsfGpccs &&
             vram(72) == kLsfInvalid;
    // The LSB headers (lsb_header_v1: signature 192 bytes, then the tail): GPCCS carries FORCE_PRIV_LOAD, FECS nothing; FECS's bootloader
    // at its start tag 0x7e00.
    const uint32_t fecs_lsb = vram(24 + 4), gpccs_lsb = vram(48 + 4);
    gpccs_priv = vram(gpccs_lsb + 192 + 0x2c) == kLsbForcePrivLoad && vram(fecs_lsb + 192 + 0x2c) == 0 && vram(fecs_lsb + 192 + 0x10) == 0x7e00 &&
                 vram(gpccs_lsb + 192 + 0x10) == 0x3400;
    if (ahesasc_result == 0) {
      wpr_start = start;
      wpr_end = end;
    }
    sec2.halt(descriptor_ok && wpr_ok ? ahesasc_result : 0xbad);
  }
  // A GA10x HS start on SEC2 (Falcon.md 7.4, 8.4): the boot ROM put the image's data at DMEM 0. AHESASC carries flcn_acr_desc_v1 there
  // (the WPR region at 0x220/0x224, the shadow at 0x238), checks the WPR image (wpr_header_v2, lsb_header_v2) and protects the region in
  // the WPR2 registers; the unload image takes the protection away.
  void ga10x_sec2_hs() {
    namespace reg = hardware::nv_falcon::reg;
    namespace lsb = hardware::nv_falcon::layout::LsbHeaderV2;
    const Bytes d = sec2.dmem(0, 0x300);
    if (d[0x100] == kUnloadSeed) {
      ++unload_runs;
      wpr_start = wpr_end = 0;
      gpu.bar.poke(reg::kWpr2Start, 0);
      gpu.bar.poke(reg::kWpr2End, 0);
      if (unload_halts) sec2.halt(acr_chip.unload.mailbox0_ok);
      return;
    }
    ++ahesasc_runs;
    const uint64_t shadow = acr.state().allocation;
    const uint64_t start = shadow + acr.state().allocation_bytes / 2;
    const uint64_t end = shadow + acr.state().allocation_bytes;
    descriptor_ok = d[0x100] == kAhesascSeed && le32(d, 0x210) == 1 && le32(d, 0x220) == uint32_t(start >> 8) && le32(d, 0x224) == uint32_t(end >> 8) &&
                    le32(d, 0x238) == uint32_t(shadow >> 8);
    // wpr_header_v2 (32 bytes: the generic {2, 2, 32} header, then the v1 body) x 3 + terminator; GSP-lite owns them, lazily.
    wpr_ok = (vram(0) & 0xffff) == 2 && vram(8) == kLsfSec2 && vram(16) == kLsfGspLite && vram(20) == 1 && vram(40) == kLsfFecs &&
             vram(72) == kLsfGpccs && vram(104) == kLsfInvalid;
    const uint32_t fecs_lsb = vram(40 + 4), gpccs_lsb = vram(72 + 4);
    gpccs_priv = vram(gpccs_lsb + lsb::kFlags) == kLsbForcePrivLoad && vram(fecs_lsb + lsb::kFlags) == 0 &&
                 vram(fecs_lsb + lsb::kBlImemOff) == 0x7e00 && vram(gpccs_lsb + lsb::kBlImemOff) == 0x3400;
    // The SEC2 LS image has a secure bootloader: its hs_fmc_params carry one of hs_bl_sig.bin's signatures (0x60.. or 0x80..).
    const uint32_t sec2_lsb = vram(8 + 4);
    const uint32_t pkc = vram(sec2_lsb + lsb::kHsFmcParamsPkcSignature) & 0xff;
    bootloader_ok = (vram(sec2_lsb + 0x918) & 0xff) == 1 && (pkc == 0x60 || pkc == 0x80);
    if (ahesasc_result == 0) {
      wpr_start = start;
      wpr_end = end;
      gpu.bar.poke(reg::kWpr2Start, static_cast<uint32_t>(start >> 8) | 0x3);
      gpu.bar.poke(reg::kWpr2End, static_cast<uint32_t>((end - 0x20000) >> 8) | 0x3);
    }
    sec2.halt(descriptor_ok && wpr_ok ? ahesasc_result : 0xbad);
  }
  void asb(FakeNvFalcon& f) {
    ++asb_runs;
    bool ok = false;
    if (ga10x) {
      ok = f.dmem(0, 0x200)[0x100] == kAsbSeed;   // ASB's own data, loaded by the boot ROM
    } else {
      bool mapped = false;
      const uint8_t* data = hs_data(f, &mapped);
      // ASB's data is the file's (no descriptor): image byte 0x610 of seed 0x41.
      ok = mapped && data[0x210] == static_cast<uint8_t>(kAsbSeed + 0x610);
    }
    if (ok && asb_result == 0) {
      hs_next = false;
      rtos.auto_init = true;
    }
    f.halt(ok ? asb_result : 0xbad);
  }
  Bytes command(const Bytes& c) {
    if (c[0] == 0x05) {   // UNLOAD (TU102+)
      if (unload_halts) sec2.halt(0);
      return Bytes{c[0], 4, 0, 0};
    }
    Bytes r(ga10x ? 20 : 16, 0);   // nv_sec2_acr_bootstrap_falcon_msg (_v1 on GA102)
    r[0] = c[0];
    const uint32_t id = FakeNvFalconRtos::get32(c, 12);
    if (c[0] == 0x07) bootstrapped.push_back(id);
    FakeNvFalconRtos::put32(r, 8, id == bootstrap_error_id ? bootstrap_error : 0);
    FakeNvFalconRtos::put32(r, 12, id);
    return r;
  }
  bool nothing_left() {
    const NvTuringInstmemCounts c = instmem.counts();
    return c.objects == 0 && c.tables == 0 && c.bytes == 0 && !acr.running() && acr.acr_instance() == 0;
  }
  bool no_violations() {
    bool ok = true;
    for (FakeNvFalcon* f : {&sec2, &gsp, pmu.get()}) {
      if (f == nullptr) continue;
      for (const auto& v : f->violations()) {
        printf("  violation: %s\n", v.c_str());
        ok = false;
      }
    }
    for (const auto& v : gr.violations()) {
      printf("  violation: %s\n", v.c_str());
      ok = false;
    }
    return ok;
  }
};

// ---- The chain ----

void boot() {
  Board b;
  CHECK(b.acr_chip.load_steps == 2 && b.acr_chip.unload.falcon == NvFalconEngine::Pmu);
  const uint32_t before = b.instmem.counts().objects;
  const NvTuringAcrResult r = b.acr.boot(b.setup());
  CHECK(r.ok() && r.status == NvFalconStatus::Ok && b.acr.running() && b.acr.state().boots == 1);
  // 8.4: AHESASC then ASB, both through the ACR space; the descriptor, the WPR image and the GR LSB headers as 7.3 wants them.
  CHECK(b.ahesasc_runs == 1 && b.asb_runs == 1 && b.descriptor_ok && b.wpr_ok && b.gpccs_priv && b.bootloader_ok);
  CHECK(b.acr.state().wpr.start == b.wpr_start && b.acr.state().wpr.end == b.wpr_end && b.wpr_start != 0);
  // 8.5 GP102+: twice the blob rounded to 0x40000, 0x40000 aligned, the WPR in the second half.
  CHECK(b.acr.state().allocation % 0x40000 == 0 && b.acr.state().allocation_bytes % 0x80000 == 0 && b.acr.state().allocation >= 0x40000);
  CHECK(b.wpr_start == b.acr.state().allocation + b.acr.state().allocation_bytes / 2);
  // The HS copies at their slots of the ACR space; the instance block in VRAM.
  CHECK(b.acr.hs_va(0) == 0x1000000 && b.acr.hs_va(1) == 0x2000000 && b.acr.hs_va(2) == 0x3000000 && (b.acr.acr_instance() & 0xfff) == 0);
  CHECK(b.instmem.counts().objects == before + 2);   // the WPR and the instance block
  // 7.9: the RTOS started once (without a reset after the HS run), then BOOTSTRAP_FALCON for FECS and then GPCCS.
  CHECK(b.rtos_starts == 1 && (b.bootstrapped == std::vector<uint32_t>{kLsfFecs, kLsfGpccs}));
  const auto commands = b.rtos.commands();
  CHECK(commands.size() == 2 && commands[0][0] == 0x07 && commands[0].size() == 16 && FakeNvFalconRtos::get32(commands[0], 8) == 0);   // flags: reset
  // 8.11: GPCCS then FECS started, the watchdog and the sizes.
  CHECK(b.gr.gpccs_started() && b.gr.fecs_started() && b.gr.watchdog() == kGrDefaultWatchdog);
  CHECK(b.acr.state().sizes.context == b.gr.context_size && b.acr.state().sizes.zcull == b.gr.zcull_size && b.acr.state().sizes.pm == b.gr.pm_size);
  CHECK(b.acr.fecs() != nullptr && b.acr.gpccs() != nullptr);
  // 7.3: the context-switch resets came before the bootstrap.
  CHECK(!b.gpu.bar.writes_to(0x409614).empty() && b.gpu.bar.writes_to(0x409614).front() == 0x70);
  // A second boot while running is refused and changes nothing.
  const NvTuringAcrResult again = b.acr.boot(b.setup());
  CHECK(!again.ok() && again.step == NvTuringAcrStep::None && again.status == NvFalconStatus::Unsupported && b.ahesasc_runs == 1);

  // After a GR engine reset: FECS and GPCCS once more, through the running RTOS.
  b.gr.clear_methods();
  CHECK(b.acr.bootstrap_gr().ok() && b.bootstrapped.size() == 4 && b.ahesasc_runs == 1 && b.rtos_starts == 1);

  // Stop (7.9 step 5, 8.4 step 4): UNLOAD to SEC2, the unload image on the PMU through the ACR space, everything given back.
  CHECK(b.acr.stop() == NvFalconStatus::Ok);
  CHECK(b.rtos.commands().back()[0] == 0x05 && b.unload_runs == 1 && b.pmu->boot_vector_at_start() == 0xfd00);
  CHECK(b.nothing_left() && b.acr.fecs() == nullptr && b.acr.hs_va(0) == 0);
  CHECK(!b.acr.bootstrap_gr().ok() && b.acr.bootstrap_gr().status == NvFalconStatus::Unsupported);
  CHECK(b.acr.stop() == NvFalconStatus::Ok && b.unload_runs == 1);   // a second stop does nothing

  // Resume: the whole chain again.
  b.bootstrapped.clear();
  CHECK(b.acr.boot(b.setup()).ok() && b.ahesasc_runs == 2 && b.rtos_starts == 2 && b.bootstrapped.size() == 2 && b.acr.state().boots == 2);
  CHECK(b.acr.stop() == NvFalconStatus::Ok && b.nothing_left());
  CHECK(b.no_violations());
  for (int s = 0; s <= static_cast<int>(NvTuringAcrStep::Done); ++s) CHECK(nv_turing_acr_step_name(static_cast<NvTuringAcrStep>(s))[0] != '?');
}

// The image views the chain built: the FECS split image at the WPR's image offset, bootloader then inst then data, 256-aligned.
void images() {
  Board b;
  CHECK(b.acr.boot(b.setup()).ok());
  const uint32_t lsb = b.vram(24 + 4);
  const uint32_t ucode_off = b.vram(lsb + 192);
  const Bytes& bl = b.file(R::FecsBootloader);
  const Bytes& inst = b.file(R::FecsInst);
  const Bytes& data = b.file(R::FecsData);
  CHECK(b.vram(ucode_off) == le32(bl, 0x40) && b.vram(ucode_off + 0x200) == le32(inst, 0) && b.vram(ucode_off + 0x200 + 0x1300) == le32(data, 0));
  CHECK(b.vram(lsb + 192 + 0x0c) == 0x200 && b.vram(lsb + 192 + 0x20) == 0x1300 && b.vram(lsb + 192 + 0x28) == 0x400);
  // The signature in the LSB header is the file's.
  CHECK(b.vram(lsb) == le32(b.file(R::FecsSig), 0) && b.vram(lsb + 0x48) == kLsfFecs);
  CHECK(b.acr.stop() == NvFalconStatus::Ok && b.nothing_left());
}

// ---- Refusals and failures, each with everything undone ----

void refusals() {
  Board b;
  NvTuringAcrSetup s = b.setup();
  s.firmware = nullptr;
  CHECK(b.acr.boot(s).status == NvFalconStatus::BadArgument);
  s = b.setup();
  s.chip = nullptr;
  CHECK(b.acr.boot(s).status == NvFalconStatus::BadArgument);
  NvTuringInstmem uninitialised(b.host.arena);
  s = b.setup();
  s.instmem = &uninitialised;
  CHECK(b.acr.boot(s).status == NvFalconStatus::BadArgument);
  // Chips nouveau drives only through GSP-RM (1.4) and GA100 (no graphics).
  for (uint16_t chipset : {0x170, 0x192, 0x180, 0x1a2}) {
    const NvTuringChip* c = nv_turing_find_chip(chipset);
    if (c == nullptr) continue;
    s = b.setup();
    s.chip = c;
    const NvTuringAcrResult r = b.acr.boot(s);
    CHECK(!r.ok() && r.step == NvTuringAcrStep::None && r.status == NvFalconStatus::Unsupported);
  }
  CHECK(b.ahesasc_runs == 0 && b.nothing_left());
}

void missing_files() {
  // Every file of the chain in turn: refused at Files, named, nothing run or allocated.
  for (R role : {R::Sec2Desc, R::Sec2Image, R::Sec2Sig, R::AcrBootloader, R::AcrAhesasc, R::AcrAsb, R::AcrUnloadBootloader, R::AcrUnload,
                 R::FecsBootloader, R::FecsInst, R::FecsData, R::FecsSig, R::GpccsBootloader, R::GpccsInst, R::GpccsData, R::GpccsSig}) {
    Board b;
    const std::string name = name_of(b.list, role);
    CHECK(!name.empty());
    b.drop(role);
    const NvTuringAcrResult r = b.acr.boot(b.setup());
    CHECK(r.step == NvTuringAcrStep::Files && r.status == NvFalconStatus::NoFirmware && name == r.missing.c_str());
    CHECK(b.ahesasc_runs == 0 && b.unload_runs == 0 && b.nothing_left());
  }
}

void bad_images() {
  struct Case {
    R role;
    NvTuringAcrStep step;
  };
  const Case cases[] = {
      {R::Sec2Desc, NvTuringAcrStep::LsImages},     // truncated descriptor
      {R::Sec2Sig, NvTuringAcrStep::LsImages},      // a signature of the wrong size
      {R::FecsBootloader, NvTuringAcrStep::LsImages},
      {R::GpccsSig, NvTuringAcrStep::LsImages},
      {R::AcrAhesasc, NvTuringAcrStep::HsImages},
      {R::AcrBootloader, NvTuringAcrStep::HsImages},
      {R::AcrUnload, NvTuringAcrStep::HsImages},
  };
  for (const Case& c : cases) {
    Board b;
    Bytes& f = b.file(c.role);
    f.resize(f.size() > 0x30 ? 0x30 : f.size() / 2);
    const NvTuringAcrResult r = b.acr.boot(b.setup());
    CHECK(r.step == c.step && r.status == NvFalconStatus::BadImage);
    CHECK(b.ahesasc_runs == 0 && b.unload_runs == 0 && b.nothing_left());
  }
  // A signature of another falcon (FECS's signature under GPCCS's name).
  {
    Board b;
    b.put(R::GpccsSig, signature(kLsfFecs, 0x90));
    const NvTuringAcrResult r = b.acr.boot(b.setup());
    CHECK(r.step == NvTuringAcrStep::LsImages && r.status == NvFalconStatus::BadImage && b.nothing_left());
  }
  // Every single-bit flip of the SEC2 descriptor's head and the FECS bootloader header: never a crash; a failure undoes everything.
  for (R role : {R::Sec2Desc, R::FecsBootloader}) {
    for (uint32_t bit = 0; bit < 0x30 * 8; ++bit) {
      Board b;
      b.file(role)[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
      const NvTuringAcrResult r = b.acr.boot(b.setup());
      if (r.ok()) CHECK(b.acr.stop() == NvFalconStatus::Ok);
      CHECK(b.nothing_left());
    }
  }
}

void failures() {
  {
    // AHESASC fails: the unload image still runs (the region may be protected), then everything is given back.
    Board b;
    b.ahesasc_result = 0x23;
    const NvTuringAcrResult r = b.acr.boot(b.setup());
    CHECK(r.step == NvTuringAcrStep::HsLoad && r.status == NvFalconStatus::FirmwareError && b.asb_runs == 0 && b.unload_runs == 1);
    CHECK(b.nothing_left() && b.rtos.commands().empty());
  }
  {
    // ASB fails.
    Board b;
    b.asb_result = 0x5;
    const NvTuringAcrResult r = b.acr.boot(b.setup());
    CHECK(r.step == NvTuringAcrStep::HsLoad && r.status == NvFalconStatus::FirmwareError && b.unload_runs == 1 && b.nothing_left());
  }
  {
    // The memory controller protects something else.
    Board b;
    b.gpu.bar.define(0x100cd4).on_write([&b](uint64_t v) { b.gpu.bar.poke(0x100cd4, v == 2 ? 0x2 : 0x3); });
    const NvTuringAcrResult r = b.acr.boot(b.setup());
    CHECK(r.step == NvTuringAcrStep::HsLoad && r.status == NvFalconStatus::FirmwareError && b.unload_runs == 1 && b.nothing_left());
  }
  {
    // The RTOS never posts its init message: Sec2 times out; no UNLOAD for an RTOS that never came up; the unload image runs.
    Board b;
    b.gsp.on_start = [&b](FakeNvFalcon& f) {
      ++b.asb_runs;
      b.hs_next = false;
      f.halt(0);
    };
    const NvTuringAcrResult r = b.acr.boot(b.setup());
    CHECK(r.step == NvTuringAcrStep::Sec2 && r.status == NvFalconStatus::Timeout && b.unload_runs == 1 && b.rtos.commands().empty());
    CHECK(b.nothing_left());
  }
  {
    // BOOTSTRAP_FALCON for FECS, then for GPCCS, answered with an error.
    for (uint32_t id : {kLsfFecs, kLsfGpccs}) {
      Board b;
      b.bootstrap_error_id = id;
      b.bootstrap_error = 0x11;
      const NvTuringAcrResult r = b.acr.boot(b.setup());
      CHECK(r.step == (id == kLsfFecs ? NvTuringAcrStep::BootstrapFecs : NvTuringAcrStep::BootstrapGpccs) && r.status == NvFalconStatus::FirmwareError);
      CHECK(b.rtos.commands().back()[0] == 0x05 && b.unload_runs == 1 && b.nothing_left());
      CHECK(!b.gr.fecs_started());
    }
  }
  {
    // FECS never reports its start.
    Board b;
    b.gr.never_starts = true;
    const NvTuringAcrResult r = b.acr.boot(b.setup());
    CHECK(r.step == NvTuringAcrStep::StartCtxsw && r.status == NvFalconStatus::Timeout && b.unload_runs == 1 && b.nothing_left());
  }
  {
    // A stop whose RTOS and unload image never halt: the first failure is returned, and everything is still given back.
    Board b;
    CHECK(b.acr.boot(b.setup()).ok());
    b.unload_halts = false;
    CHECK(b.acr.stop() == NvFalconStatus::Timeout && b.nothing_left() && b.unload_runs == 1);
  }
  {
    // A GPU off the bus during the context-switch reset.
    Board b;
    b.gpu.bar.define(0x409614).on_read([](uint64_t) { return uint64_t{0xffffffffu}; });
    const NvTuringAcrResult r = b.acr.boot(b.setup());
    CHECK(r.step == NvTuringAcrStep::CtxswReset && r.status == NvFalconStatus::DeviceLost && b.nothing_left());
  }
}

void allocation_failures() {
  // Every allocation in turn fails (system memory and VRAM bookkeeping alike): refused, nothing left, no model run past the failure.
  bool succeeded = false;
  for (uint32_t n = 0; n < 400 && !succeeded; ++n) {
    Board b;
    b.host.arena.fail_after(n);
    const NvTuringAcrResult r = b.acr.boot(b.setup());
    b.host.arena.clear_failures();
    if (r.ok()) {
      succeeded = true;
      CHECK(b.acr.stop() == NvFalconStatus::Ok);
    } else {
      CHECK(r.status == NvFalconStatus::OutOfMemory || r.status == NvFalconStatus::NoFirmware);
    }
    CHECK(b.nothing_left());
  }
  CHECK(succeeded);
}

// ---- GA10x (7.3, Falcon.md 7.4, 8.3, 8.5): HS v2 through the boot ROM, the PKC SEC2 bootloader signature, NET_img.bin code ----

void ga10x_boot() {
  for (uint16_t chipset : {0x172, 0x174, 0x177}) {
    Board b(chipset);
    CHECK(b.acr_chip.load_steps == 2 && b.acr_chip.unload.falcon == NvFalconEngine::Sec2);
    const uint32_t before = b.instmem.counts().objects;
    const NvTuringAcrResult r = b.acr.boot(b.setup());
    if (!r.ok()) {
      printf("  GA10x 0x%x boot: step %s status %s (AHESASC %u desc %d wpr %d priv %d bl %d, ASB %u, words %08x %08x %08x %08x)\n", chipset,
             nv_turing_acr_step_name(r.step), nv_falcon_status_name(r.status), b.ahesasc_runs, b.descriptor_ok, b.wpr_ok, b.gpccs_priv,
             b.bootloader_ok, b.asb_runs, b.vram(0), b.vram(8), b.vram(40), b.vram(104));
    }
    CHECK(r.ok() && b.acr.running());
    if (!r.ok()) return;
    // AHESASC on SEC2 found its descriptor and the v2 WPR image (GR LSB tails with the 7.3 entries, GPCCS FORCE_PRIV_LOAD, SEC2's
    // hs_fmc_params with a PKC signature); ASB ran on GSP from its own data.
    CHECK(b.ahesasc_runs == 1 && b.asb_runs == 1 && b.descriptor_ok && b.wpr_ok && b.gpccs_priv && b.bootloader_ok);
    CHECK(b.acr.state().wpr.start == b.wpr_start && b.acr.state().wpr.end == b.wpr_end && b.wpr_start != 0);
    // Physical DMA: no ACR address space and no instance block; only the WPR in VRAM.
    CHECK(b.acr.acr_instance() == 0 && b.acr.hs_va(0) == 0 && b.instmem.counts().objects == before + 1);
    // The HS v2 copies are below 4 GiB for the boot ROM's DMA (checked through the GSP's last load being from them: ASB ran).
    // BOOTSTRAP_FALCON _v1 (24 bytes) for FECS then GPCCS; GPCCS and FECS started.
    CHECK(b.rtos_starts == 1 && (b.bootstrapped == std::vector<uint32_t>{kLsfFecs, kLsfGpccs}));
    const auto commands = b.rtos.commands();
    CHECK(commands.size() == 2 && commands[0][0] == 0x07 && commands[0].size() == 24);
    CHECK(b.gr.gpccs_started() && b.gr.fecs_started());
    // The FECS image in WPR is NET_img.bin's region 0 behind the bootloader of gr/fecs_bl.bin (the split layout, 256-aligned).
    namespace lsb = hardware::nv_falcon::layout::LsbHeaderV2;
    const uint32_t fecs_lsb = b.vram(40 + 4);
    const uint32_t ucode = b.vram(fecs_lsb + lsb::kUcodeOff);
    const Bytes& bl = b.file(R::FecsBootloader);
    CHECK(b.vram(ucode) == le32(bl, 0x20) && b.vram(ucode + 0x200) == 0x24232221u && b.vram(fecs_lsb + lsb::kBlCodeSize) == 0x200);
    // ... and its data (region 1 is the data, after the code rounded to 256: 0x1234 -> 0x1300).
    CHECK(b.vram(ucode + 0x200 + 0x1300) == 0x64636261u && b.vram(fecs_lsb + lsb::kAppCodeOff) == 0x200);
    // Re-bootstrap after a GR reset, then stop: UNLOAD, the unload image on SEC2, everything given back.
    CHECK(b.acr.bootstrap_gr().ok() && b.bootstrapped.size() == 4);
    CHECK(b.acr.stop() == NvFalconStatus::Ok);
    CHECK(b.rtos.commands().back()[0] == 0x05 && b.unload_runs == 1 && b.wpr_start == 0 && b.nothing_left());
    // Resume: the chain again.
    CHECK(b.acr.boot(b.setup()).ok() && b.ahesasc_runs == 2 && b.acr.state().boots == 2);
    CHECK(b.acr.stop() == NvFalconStatus::Ok && b.nothing_left() && b.unload_runs == 2);
    CHECK(b.no_violations());
  }
}

void ga10x_failures() {
  const uint16_t chipset = 0x174;
  {
    // No NET_img.bin loaded: the GR images cannot be built.
    Board b(chipset);
    NvTuringAcrSetup s = b.setup();
    s.gr = nullptr;
    const NvTuringAcrResult r = b.acr.boot(s);
    CHECK(r.step == NvTuringAcrStep::LsImages && r.status == NvFalconStatus::BadArgument && b.ahesasc_runs == 0 && b.nothing_left());
  }
  // Every file of the GA10x chain missing in turn (and none of Turing's asked for).
  for (R role : {R::Sec2Desc, R::Sec2Image, R::Sec2Sig, R::Sec2HsBootloaderSig, R::AcrAhesasc, R::AcrAsb, R::AcrUnload, R::FecsBootloader, R::FecsSig,
                 R::GpccsBootloader, R::GpccsSig}) {
    Board b(chipset);
    const std::string name = name_of(b.list, role);
    CHECK(!name.empty());
    b.drop(role);
    const NvTuringAcrResult r = b.acr.boot(b.setup());
    CHECK(r.step == NvTuringAcrStep::Files && r.status == NvFalconStatus::NoFirmware && name == r.missing.c_str() && b.nothing_left());
  }
  for (R role : {R::AcrBootloader, R::AcrUnloadBootloader, R::FecsInst, R::FecsData, R::GpccsInst, R::GpccsData}) {
    Board b(chipset);
    CHECK(name_of(b.list, role).empty());
  }
  {
    // Truncated GA10x files: refused where they are parsed, nothing run.
    const struct {
      R role;
      NvTuringAcrStep step;
    } cases[] = {{R::Sec2Desc, NvTuringAcrStep::LsImages}, {R::Sec2HsBootloaderSig, NvTuringAcrStep::LsImages}, {R::FecsBootloader, NvTuringAcrStep::LsImages},
                 {R::GpccsSig, NvTuringAcrStep::LsImages}, {R::AcrAhesasc, NvTuringAcrStep::HsImages}, {R::AcrUnload, NvTuringAcrStep::HsImages}};
    for (const auto& c : cases) {
      Board b(chipset);
      Bytes& f = b.file(c.role);
      f.resize(f.size() > 0x30 ? 0x30 : f.size() / 2);
      const NvTuringAcrResult r = b.acr.boot(b.setup());
      CHECK(r.step == c.step && r.status == NvFalconStatus::BadImage && b.ahesasc_runs == 0 && b.nothing_left());
    }
  }
  // Every single-bit flip of hs_bl_sig.bin's headers and of the GA10x FECS bootloader header: never a crash; a failure undoes everything.
  for (R role : {R::Sec2HsBootloaderSig, R::FecsBootloader}) {
    for (uint32_t bit = 0; bit < 0x30 * 8; ++bit) {
      Board b(chipset);
      b.file(role)[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
      const NvTuringAcrResult r = b.acr.boot(b.setup());
      if (r.ok()) CHECK(b.acr.stop() == NvFalconStatus::Ok);
      CHECK(b.nothing_left());
    }
  }
  {
    // A Turing v1 signature where the v2 WPR wants lsf_signature_v2.
    Board b(chipset);
    b.put(R::FecsSig, signature(kLsfFecs, 0x70));
    const NvTuringAcrResult r = b.acr.boot(b.setup());
    CHECK(!r.ok() && r.status == NvFalconStatus::BadImage && b.nothing_left());
  }
  {
    // The SEC2 descriptor without its secure bootloader flag needs no hs_bl_sig, but one that has it needs the PKC signature: a fuse
    // reading as a priv error refuses it.
    Board b(chipset);
    uint32_t offset = 0;
    CHECK(nv_falcon_fuse_register(1, 1, &offset) == NvFalconStatus::Ok);
    b.gpu.bar.define(offset).reset_value(0xbadf1000u);
    const NvTuringAcrResult r = b.acr.boot(b.setup());
    CHECK(r.step == NvTuringAcrStep::LsImages && r.status == NvFalconStatus::PrivBlocked && b.nothing_left());
  }
  {
    // AHESASC fails: the unload image runs on SEC2, everything given back.
    Board b(chipset);
    b.ahesasc_result = 0x23;
    const NvTuringAcrResult r = b.acr.boot(b.setup());
    CHECK(r.step == NvTuringAcrStep::HsLoad && r.status == NvFalconStatus::FirmwareError && b.asb_runs == 0 && b.unload_runs == 1 && b.nothing_left());
  }
  {
    // BOOTSTRAP_FALCON _v1 answered with an error for GPCCS.
    Board b(chipset);
    b.bootstrap_error_id = kLsfGpccs;
    b.bootstrap_error = 0x11;
    const NvTuringAcrResult r = b.acr.boot(b.setup());
    CHECK(r.step == NvTuringAcrStep::BootstrapGpccs && r.status == NvFalconStatus::FirmwareError && b.unload_runs == 1 && b.nothing_left());
  }
  // Every allocation in turn fails.
  bool succeeded = false;
  for (uint32_t n = 0; n < 400 && !succeeded; ++n) {
    Board b(chipset);
    b.arena.fail_after(n);
    const NvTuringAcrResult r = b.acr.boot(b.setup());
    b.arena.clear_failures();
    if (r.ok()) {
      succeeded = true;
      CHECK(b.acr.stop() == NvFalconStatus::Ok);
    } else {
      CHECK(r.status == NvFalconStatus::OutOfMemory || r.status == NvFalconStatus::NoFirmware);
    }
    CHECK(b.nothing_left());
  }
  CHECK(succeeded);
}

}  // namespace

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  ga10x_boot();
  ga10x_failures();
  boot();
  images();
  refusals();
  missing_files();
  bad_images();
  failures();
  allocation_failures();
  return nvturingtest::report("NvTuringAcrTest");
}
