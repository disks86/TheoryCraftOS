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

// The GSP-RM path of 7.4 (NvTuringGsp): the FWSEC inputs taken out of a VBIOS image (type 0xE0 images concatenated past the EFI image,
// the PC-AT length, BIT 'p' +0) with every refusal and truncation and bit-flip cases; the VBIOS shadowed from the PROM window of BAR0;
// GspSystemInfo from the BARs and the configuration space; and the device driven through the GspRm unit against its whole-GPU model
// (tests/FakeNvGspFirmware.hpp): a cold boot on Turing (FWSEC v2, from a VBIOS in BAR0), GA10x (v3) and GH100 (FSP), the GSP vector on the
// interrupt path with SWGEN0 drained by the deferred work and the events counted, a failed boot given back or reset, a missing vector,
// suspend and resume, and out of memory at every allocation of the start.
#include <string.h>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "FakeNvGspFiles.hpp"
#include "FakeNvGspFirmware.hpp"
#include "FakeNvGspImages.hpp"
#include "FakeNvTuringCheck.hpp"
#include "FakeNvVbiosImage.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspRpcNumbers.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringGsp.hpp"
#include "RegisterModel.hpp"

using namespace hardware::nv_turing;
using drivertest::DmaArena;
using drivertest::FakeNvGspGpu;
using drivertest::NvGspFiles;
using drivertest::NvGspImages;
using drivertest::RegisterModel;
using hardware::nv_gsp::NvGspVersion;
using nvvbiostest::Token;
using nvvbiostest::VbiosBuilder;

namespace {

using Bytes = std::vector<uint8_t>;
using S = NvTuringGspStatus;

// --- a VBIOS around a FWSEC section

constexpr uint32_t kPcat = NvGspImages::Fwsec::kPcat;   // 0x9800: 76 units of 512 bytes
constexpr uint32_t kBitAt = 0x200, kPTokenData = 0x300;

// The PC-AT image (BIT with token 'p' -> `pointer`), an EFI image, then `fwsec` split into images of the given byte counts (each a
// multiple of 512; the first 0x40 bytes of each image carry its ROM header and PCIR, so the section's data must not start there).
Bytes build_rom(const std::vector<Bytes>& fwsec_images, uint32_t pointer, bool with_p = true, uint16_t p_length = 4) {
  VbiosBuilder b(kPcat);
  b.image(0, kPcat / 512, 0x00, false);
  std::vector<Token> tokens = {{'I', 1, 4, 0x280}};
  if (with_p) tokens.push_back({'p', 2, p_length, kPTokenData});
  b.bit(kBitAt, tokens);
  b.u32(kPTokenData, pointer);
  b.fix_checksum(0, kPcat, kPcat - 1);
  size_t at = kPcat;
  b.image(at, 1, 0x03, false);   // the EFI image between the PC-AT and the FWSEC images
  at += 512;
  for (size_t i = 0; i < fwsec_images.size(); ++i) {
    const Bytes& image = fwsec_images[i];
    for (size_t k = 0; k < image.size(); ++k) b.u8(at + k, image[k]);
    // Header and PCIR in the first 0x34 bytes (PCIR at +0x1c).
    b.image(at, static_cast<uint16_t>(image.size() / 512), 0xE0, i + 1 == fwsec_images.size(), 0x1c);
    at += image.size();
  }
  return b.rom;
}

// The FWSEC section of tests/FakeNvGspImages.hpp padded to whole images, as one image.
Bytes fwsec_image(const NvGspImages::Fwsec& fwsec) {
  Bytes image = fwsec.section;
  image.resize((image.size() + 511) & ~size_t{511}, 0);
  return image;
}

ConstByteView view(const Bytes& b) { return ConstByteView(b.data(), b.size()); }

void test_fwsec_inputs() {
  DmaArena arena;
  {  // Two FWSEC images with the EFI image between the PC-AT and them: concatenated in order, headers included.
    Bytes a(1024), c(512);
    for (size_t i = 0x40; i < a.size(); ++i) a[i] = uint8_t(i * 3);
    for (size_t i = 0x40; i < c.size(); ++i) c[i] = uint8_t(i * 5 + 1);
    const Bytes rom = build_rom({a, c}, kPcat + 0x40);
    ByteBuffer section(arena);
    NvTuringFwsecInputs in;
    CHECK(nv_turing_fwsec_inputs(view(rom), section, &in) == S::Ok);
    CHECK(in.fwsec_images == 2 && in.pcat_length == kPcat && in.table_pointer == kPcat + 0x40);
    CHECK(section.size() == 1536);
    // The section is the two images as they lie in the ROM (after the 512-byte EFI image).
    CHECK(memcmp(section.view().data(), rom.data() + kPcat + 512, 1536) == 0);
    CHECK(section.view()[0] == 0x55 && section.view()[1] == 0xaa && section.view()[1024] == 0x55);
  }
  ByteBuffer section(arena);
  NvTuringFwsecInputs in;
  const Bytes one(512, 0);
  {  // No FWSEC image.
    const Bytes rom = build_rom({}, kPcat);
    CHECK(nv_turing_fwsec_inputs(view(rom), section, &in) == S::NoFwsec && section.size() == 0);
  }
  {  // No BIT 'p' token, or one too short for its +0 pointer.
    CHECK(nv_turing_fwsec_inputs(view(build_rom({one}, kPcat, false)), section, &in) == S::NoFwsec && section.size() == 0);
    CHECK(nv_turing_fwsec_inputs(view(build_rom({one}, kPcat, true, 2)), section, &in) == S::NoFwsec);
    CHECK(in.table_pointer == 0 && in.pcat_length == 0);
  }
  {  // Not a VBIOS: empty, no signature, or an EFI image first.
    CHECK(nv_turing_fwsec_inputs(ConstByteView(), section, &in) == S::NoVbios);
    Bytes junk(4096, 0x11);
    CHECK(nv_turing_fwsec_inputs(view(junk), section, &in) == S::NoVbios);
    VbiosBuilder efi(512);
    efi.image(0, 1, 0x03, true);
    CHECK(nv_turing_fwsec_inputs(efi.view(), section, &in) == S::NoVbios);
  }
  {  // Truncation: at every 0x80 bytes the call refuses or succeeds without reading outside the view (ASan), never with a short section.
    const Bytes rom = build_rom({Bytes(1024, 0)}, kPcat + 0x40);
    for (size_t cut = 0; cut < rom.size(); cut += 0x80) {
      const Bytes part(rom.begin(), rom.begin() + static_cast<long>(cut));
      const S s = nv_turing_fwsec_inputs(view(part), section, &in);
      CHECK(s == S::NoVbios || s == S::NoFwsec);
    }
    // Bit flips over the headers, the BIT and the token: any result, but a success always carries the whole section.
    for (size_t at : {size_t{0}, size_t{0x18}, size_t{0x40}, size_t{0x50}, size_t{kBitAt}, size_t{kBitAt + 9}, size_t{kBitAt + 12},
                      size_t{kBitAt + 18}, size_t{kPcat}, size_t{kPcat + 0x18}, size_t{kPcat + 512}, size_t{kPcat + 512 + 0x1c + 0x10},
                      size_t{kPcat + 512 + 0x1c + 0x15}}) {
      for (int bitno = 0; bitno < 8; ++bitno) {
        Bytes flipped = rom;
        flipped[at] ^= uint8_t(1u << bitno);
        const S s = nv_turing_fwsec_inputs(view(flipped), section, &in);
        CHECK(s == S::Ok || s == S::NoVbios || s == S::NoFwsec);
        if (s == S::Ok) CHECK(section.size() % 512 == 0 && section.size() != 0);
      }
    }
  }
  {  // Out of memory for the section.
    DmaArena tight;
    ByteBuffer small(tight);
    tight.fail_after(0);
    CHECK(nv_turing_fwsec_inputs(view(build_rom({one}, kPcat)), small, &in) == S::OutOfMemory && small.size() == 0);
  }
}

// The VBIOS placed in the PROM window of BAR0 (VideoBios.md 6: no IFR header, so word 0 is the ROM itself).
void put_prom(RegisterModel& bar0, const Bytes& rom) {
  for (size_t i = 0; i + 4 <= rom.size(); i += 4) {
    uint32_t w = 0;
    memcpy(&w, rom.data() + i, 4);
    bar0.poke(0x300000 + i, w);
  }
}

void test_shadow() {
  DmaArena arena;
  const Bytes rom = build_rom({Bytes(1024, 0)}, kPcat + 0x40);
  {
    RegisterModel bar0("bar0", 16u << 20);
    put_prom(bar0, rom);
    ByteBuffer copy(arena);
    CHECK(nv_turing_shadow_vbios(bar0, 0x164, arena, copy) == S::Ok);
    CHECK(copy.size() == rom.size() && memcmp(copy.view().data(), rom.data(), rom.size()) == 0);
  }
  {  // Nothing in either window.
    RegisterModel bar0("bar0", 16u << 20);
    ByteBuffer copy(arena);
    CHECK(nv_turing_shadow_vbios(bar0, 0x164, arena, copy) == S::NoVbios && copy.size() == 0);
  }
  {  // No memory for the working copies.
    RegisterModel bar0("bar0", 16u << 20);
    put_prom(bar0, rom);
    DmaArena tight;
    ByteBuffer copy(tight);
    tight.fail_after(1);
    CHECK(nv_turing_shadow_vbios(bar0, 0x164, tight, copy) == S::OutOfMemory);
  }
  CHECK(arena.live_heap_allocations() == 0);
}

// --- GspSystemInfo

void test_system_info() {
  RegisterModel config("pci", 4096);
  config.poke(0x08, 0x030000a1);
  config.poke(0x2c, 0x87c11043u);   // subsystem device 0x87c1, vendor 0x1043
  NvTuringPciBars bars;
  bars.bar0.base = 0xf6000000;
  bars.bar1.base = 0xe0000000;
  bars.bar2.base = 0xf0000000;
  hardware::PciDeviceInfo device{};
  device.address = {0x2b, 0, 0};
  device.vendor_id = 0x10de;
  device.device_id = 0x2484;
  device.class_code = 0x03;
  device.subclass = 0x00;
  hardware::nv_gsp::NvGspSystemInfoInput info;
  CHECK(nv_turing_gsp_system_info(bars, device, config, 0x0007, &info));
  CHECK(info.bar0 == 0xf6000000 && info.bar1 == 0xe0000000 && info.instance_bar == 0xf0000000);
  CHECK(info.pci_domain == 0 && info.pci_bus == 0x2b && info.pci_device == 0 && info.pci_function == 0);
  CHECK(info.vendor_id == 0x10de && info.device_id == 0x2484 && info.revision == 0xa1);
  CHECK(info.subsystem_vendor_id == 0x1043 && info.subsystem_id == 0x87c1);
  CHECK(info.max_user_va == (uint64_t{1} << 47) && info.primary);
  // Not decoding I/O, or a 3D controller (GA100, GH100: class 0x0302): not the boot VGA device.
  CHECK(nv_turing_gsp_system_info(bars, device, config, 0x0006, &info) && !info.primary);
  device.subclass = 0x02;
  CHECK(nv_turing_gsp_system_info(bars, device, config, 0x0007, &info) && !info.primary);
  // A device number NVIDIA's encoding cannot carry.
  device.address.device = 32;
  CHECK(!nv_turing_gsp_system_info(bars, device, config, 0x0007, &info));
}

// --- the device against the whole-GPU model

struct Target {
  uint16_t chip_id;   // BOOT_42 chipset
  int family;         // FakeNvGspGpu's numbering
};
constexpr Target kTu104{0x164, 0}, kGa104{0x174, 3}, kGh100{0x180, 5};

struct Files {
  std::vector<std::string> names;
  std::vector<Bytes> bytes;
  void add(const hardware::nv_gsp::NvGspChip& chip, NvGspVersion version, hardware::nv_gsp::NvGspImage image, Bytes file) {
    hardware::nv_gsp::NvGspFirmwareName name;
    if (!hardware::nv_gsp::nv_gsp_firmware_name(chip, version, image, &name)) return;
    names.emplace_back(name.text, name.length);
    bytes.push_back(std::move(file));
  }
  void version(const hardware::nv_gsp::NvGspChip& chip, NvGspVersion version, int family) {
    using hardware::nv_gsp::NvGspImage;
    add(chip, version, NvGspImage::Gsp, NvGspFiles::rm_file(version == NvGspVersion::R570 ? "570.144" : "535.113.01", NvGspFiles::fill(0x5000, 0x17)));
    add(chip, version, NvGspImage::Bootloader, NvGspFiles::bootloader_file(NvGspFiles::fill(0x3000, 5)));
    if (family <= 4) {
      add(chip, version, NvGspImage::BooterLoad, NvGspFiles::hs_file(NvGspFiles::kTagBooterLoad));
      add(chip, version, NvGspImage::BooterUnload, NvGspFiles::hs_file(NvGspFiles::kTagBooterUnload));
      add(chip, version, NvGspImage::GenericBootloader570, NvGspFiles::generic_bootloader_file());
      if (version == NvGspVersion::R535) add(chip, version, NvGspImage::GenericBootloaderAcr, NvGspFiles::generic_bootloader_file());
      add(chip, version, NvGspImage::Scrubber, NvGspFiles::hs_file(NvGspFiles::kTagScrubber));
    } else {
      add(chip, version, NvGspImage::Fmc, NvGspFiles::fmc_file(family == 5 ? 1 : 2));
    }
  }
};

class Source final : public hardware::driver::IFirmwareSource {
 public:
  explicit Source(const Files& files) : files_(files) {}
  bool read(StringView name, ByteBuffer& out) override {
    for (size_t i = 0; i < files_.names.size(); ++i) {
      if (!name.equals(StringView(files_.names[i].data(), files_.names[i].size()))) continue;
      out.clear();
      return out.append(ConstByteView(files_.bytes[i].data(), files_.bytes[i].size()));
    }
    return false;
  }

 private:
  const Files& files_;
};

// The vector tree of 14.1 over the model's BAR0: leaf pending bits write-one-to-clear, the per-leaf enables, the top register.
class Tree {
 public:
  explicit Tree(RegisterModel& bar0) : bar0_(bar0) {
    for (uint32_t leaf = 0; leaf < 8; ++leaf) {
      bar0_.define(0xb81000 + 4 * leaf).write_one_to_clear().on_write([this](uint64_t) { update(); });
      bar0_.define(0xb81200 + 4 * leaf).on_write([this, leaf](uint64_t v) { enables_[leaf] |= uint32_t(v); update(); });
      bar0_.define(0xb81400 + 4 * leaf).on_write([this, leaf](uint64_t v) { enables_[leaf] &= ~uint32_t(v); update(); });
    }
    bar0_.define(0xb81600).reset_value(0);
    bar0_.define(0xb81608);
    bar0_.define(0xb81610);
  }
  void raise(uint32_t v) {
    const uint64_t leaf = 0xb81000 + 4 * (v / 32);
    bar0_.poke(leaf, bar0_.peek(leaf) | (1u << (v % 32)));
    update();
  }
  bool enabled(uint32_t v) const { return (enables_[v / 32] >> (v % 32)) & 1; }

 private:
  void update() {
    uint32_t top = 0;
    for (uint32_t leaf = 0; leaf < 8; ++leaf)
      if ((bar0_.peek(0xb81000 + 4 * leaf) & enables_[leaf]) != 0) top |= 1u << (leaf / 2);
    bar0_.poke(0xb81600, top);
  }
  RegisterModel& bar0_;
  uint32_t enables_[8] = {};
};

struct Rig {
  Target target;
  NvGspVersion version;
  DmaArena arena;
  FakeNvGspGpu gpu;
  NvGspImages::Fwsec fwsec;
  Files files;
  Source source{files};
  Tree tree{gpu.bar0};
  RegisterModel pci{"pci", 4096};
  Bytes rom;
  NvTuringGspSetup setup;

  Rig(Target t, NvGspVersion v, uint64_t arena_bytes = 64ull << 20)
      : target(t), version(v), arena(arena_bytes), gpu(t.chip_id, t.family, v == NvGspVersion::R570), fwsec(t.family <= 2 ? 2 : 3) {
    files.version(*hardware::nv_gsp::nv_gsp_chip_by_id(t.chip_id), v, t.family);
    pci.poke(0, 0x10de);
    setup.chip = nv_turing_find_chip(t.chip_id);
    setup.chipset = t.chip_id;
    setup.bar0 = &gpu.bar0;
    setup.time = &gpu.time;
    setup.allocator = &arena;
    setup.firmware = &source;
    setup.pci_config = &pci;
    setup.system.bar0 = 0xf0000000;
    setup.system.bar1 = 0xe0000000;
    setup.system.vendor_id = 0x10de;
    setup.system.device_id = 0x2484;
    if (t.family <= 4) rom = build_rom({fwsec_image(fwsec)}, kPcat + NvGspImages::Fwsec::kTable);
  }
  bool dma_free() const { return arena.live_device_allocations() == 0; }
};

void test_boot(Target target, NvGspVersion version, bool through_bar0) {
  Rig rig(target, version);
  if (target.family <= 4) {
    if (through_bar0) put_prom(rig.gpu.bar0, rig.rom);
    else rig.setup.vbios = view(rig.rom);
  }
  NvTuringIrq irq(rig.gpu.bar0);
  CHECK(irq.start(nullptr, nullptr, "nvturing-gsp-test") == NvTuringDelivery::Polled);
  {
    NvTuringGspVideoEngine video(*rig.setup.allocator);   // outlives the GSP object that holds a pointer to it
    NvTuringGspDisplay display;                            // so does the display
    NvTuringGsp gsp(rig.setup);
    gsp.set_video(&video);
    gsp.set_display(&display);
    const NvTuringGspResult r = gsp.start(irq);
    if (!r.ok()) printf("  start: %s (device %s)\n", nv_turing_gsp_status_name(r.status), hardware::nv_gsp::nv_gsp_device_status_name(r.device.status));
    CHECK(r.ok() && gsp.running() && gsp.attached());
    for (const std::string& v : rig.gpu.violations) printf("  violation: %s\n", v.c_str());
    CHECK(rig.gpu.violations.empty());
    if (!r.ok()) return;
    // The FWSEC inputs on booter chips (the section is the 0xE0 image as the ROM holds it), none through the FSP.
    if (target.family <= 4) {
      CHECK(gsp.fwsec().pcat_length == kPcat && gsp.fwsec().table_pointer == kPcat + NvGspImages::Fwsec::kTable && gsp.fwsec().fwsec_images == 1);
      CHECK(gsp.fwsec_section().size() == fwsec_image(rig.fwsec).size());
    } else {
      CHECK(gsp.fwsec_section().empty() && gsp.fwsec().fwsec_images == 0);
    }
    // The GSP vector of the RM interrupt table on the interrupt path, enabled in its leaf.
    CHECK(gsp.vector() == gsp.device()->info().gsp_vector && irq.registered(gsp.vector()) && rig.tree.enabled(gsp.vector()));
    CHECK(gsp.start(irq).status == S::BadArgument);   // once only
    // The kernel channels (E6) were started on the running device: this whole-GPU model answers the device information table with no
    // engines, so the host stops at its first step and GSP-RM stays up (the channels themselves: NvTuringGspHostTest). Hopper is refused
    // before any call (no host TLB invalidation, 9.5).
    CHECK(gsp.host() == nullptr && !gsp.host_result().ok());
    CHECK(gsp.host_result().step == (target.family >= 5 ? NvTuringGspHostStep::None : NvTuringGspHostStep::Engines));
    // The video engine is started only on a running host (NVDEC0 on the host: NvTuringGspHostTest video_engine).
    CHECK(!video.running() && video.video_class() == 0 && gsp.video_result() == NvTuringFifoStatus::Unsupported);
    // So is the display through GSP-RM (H3: its instance memory is the host's VRAM; the display itself: NvTuringGspDisplayTest).
    CHECK(!display.running() && gsp.display_result() == hardware::nv_evo::NvEvoStatus::Unsupported && display.block().size() == 0);
    // 15.1: unloaded, the vector taken off, every DMA buffer back.
    const NvTuringGspResult s = gsp.stop();
    CHECK(s.ok() && !gsp.running() && gsp.device() == nullptr && !gsp.attached() && !irq.registered(0x81));
    CHECK(rig.dma_free());
    CHECK(gsp.stop().ok());   // nothing left to stop
  }
  irq.stop();
}

// SWGEN0 through the tree: the fast routine claims it, the work drains the queue and the events arrive.
void test_interrupt_and_events(NvGspVersion version) {
  Rig rig(kGa104, version);
  rig.setup.vbios = view(rig.rom);
  NvTuringIrq irq(rig.gpu.bar0);
  CHECK(irq.start(nullptr, nullptr, "nvturing-gsp-test") == NvTuringDelivery::Polled);
  NvTuringGsp gsp(rig.setup);
  CHECK(gsp.start(irq).ok());
  using hardware::nv_gsp::Event;
  using hardware::nv_gsp::nv_gsp_event_number;
  Bytes rc(version == NvGspVersion::R570 ? 0x30 : 0x14, 0);
  rc[0] = 0x1;
  rc[4] = 7;
  CHECK(gsp.device()->channels().add(0xcafe0001, 0x1, 7));
  CHECK(rig.gpu.event(nv_gsp_event_number(version, Event::RcTriggered), rc));
  CHECK(rig.gpu.event(nv_gsp_event_number(version, Event::MmuFaultQueued), {}));
  Bytes log(version == NvGspVersion::R570 ? 0x110 : 0x10c, 0);
  log[0] = 79;
  CHECK(rig.gpu.event(nv_gsp_event_number(version, Event::OsErrorLog), log));
  // Nothing is drained before the interrupt.
  CHECK(gsp.os_errors() == 0 && gsp.drains() == 0);
  // GSP's SWGEN0, routed to the host (GA102 RISCV_IRQMASK / IRQDEST), and its vector pending.
  rig.gpu.bar0.poke(FakeNvGspGpu::kGsp + 0x008, 0x40);
  rig.gpu.bar0.poke(FakeNvGspGpu::kGsp2 + 0x528, 0xff);
  rig.gpu.bar0.poke(FakeNvGspGpu::kGsp2 + 0x52c, 0x40);
  rig.tree.raise(gsp.vector());
  irq.poll();
  CHECK(irq.interrupts() == 1 && irq.unknown_vectors() == 0);
  CHECK(gsp.drains() == 1 && gsp.drain_failures() == 0);
  CHECK(gsp.channel_errors() == 1 && gsp.mmu_faults() == 1 && gsp.os_errors() == 1 && gsp.last_xid() == 79);
  CHECK(gsp.device()->channels().dead(0xcafe0001));
  // A walk without SWGEN0 (the model does not clear IRQSTAT on IRQSCLR, so it is cleared here): no drain.
  rig.gpu.bar0.poke(FakeNvGspGpu::kGsp + 0x008, 0);
  rig.tree.raise(gsp.vector());
  irq.poll();
  CHECK(gsp.drains() == 1);
  CHECK(gsp.stop().ok() && rig.dma_free());
  irq.stop();
}

void test_failures() {
  {  // A missing firmware file: the device reports it and is given back; the GPU was not touched by any firmware.
    Rig rig(kGa104, NvGspVersion::R570);
    rig.setup.vbios = view(rig.rom);
    rig.files.names.erase(rig.files.names.begin());   // gsp-570.144.bin
    rig.files.bytes.erase(rig.files.bytes.begin());
    NvTuringIrq irq(rig.gpu.bar0);
    (void)irq.start(nullptr, nullptr, "t");
    NvTuringGsp gsp(rig.setup);
    const NvTuringGspResult r = gsp.start(irq);
    CHECK(r.status == S::Boot && r.device.status == hardware::nv_gsp::NvGspDeviceStatus::NoFirmware);
    CHECK(gsp.device() == nullptr && !gsp.needs_reset() && !gsp.attached() && rig.dma_free());
    irq.stop();
  }
  {  // Booter chips without a VBIOS anywhere: refused before the device exists.
    Rig rig(kTu104, NvGspVersion::R570);
    NvTuringIrq irq(rig.gpu.bar0);
    (void)irq.start(nullptr, nullptr, "t");
    NvTuringGsp gsp(rig.setup);
    CHECK(gsp.start(irq).status == S::NoVbios && gsp.device() == nullptr);
    // A VBIOS without FWSEC.
    const Bytes rom = build_rom({}, kPcat);
    rig.setup.vbios = view(rom);
    NvTuringGsp other(rig.setup);
    CHECK(other.start(irq).status == S::NoFwsec && other.device() == nullptr);
    irq.stop();
  }
  {  // The teardown cannot take WPR2 down: the device is kept (needs_reset) with its memory until the owner resets the GPU.
    Rig rig(kGa104, NvGspVersion::R570);
    rig.setup.vbios = view(rig.rom);
    rig.gpu.booter_error = 0x55;
    rig.gpu.booter_unload_keeps_wpr2 = true;
    NvTuringIrq irq(rig.gpu.bar0);
    (void)irq.start(nullptr, nullptr, "t");
    NvTuringGsp gsp(rig.setup);
    const NvTuringGspResult r = gsp.start(irq);
    CHECK(r.status == S::Boot && r.device.needs_reset && gsp.needs_reset() && gsp.device() != nullptr);
    CHECK(!rig.dma_free() && !gsp.attached());
    gsp.discard();   // (after the owner's reset)
    CHECK(gsp.device() == nullptr && rig.dma_free());
    irq.stop();
  }
  {  // The interrupt path refuses the vector (it is stopped): GSP-RM is unloaded again.
    Rig rig(kGh100, NvGspVersion::R570);
    NvTuringIrq irq(rig.gpu.bar0);
    NvTuringGsp gsp(rig.setup);
    const NvTuringGspResult r = gsp.start(irq);
    CHECK(r.status == S::NoVector && r.power.ok() && gsp.device() == nullptr && rig.dma_free() && !rig.gpu.rm_running());
  }
  {  // Missing services, and calls in the wrong state.
    Rig rig(kGh100, NvGspVersion::R570);
    NvTuringIrq irq(rig.gpu.bar0);
    NvTuringGspSetup missing = rig.setup;
    missing.firmware = nullptr;
    NvTuringGsp gsp(missing);
    CHECK(gsp.start(irq).status == S::BadArgument);
    CHECK(gsp.suspend().status == S::NotRunning && gsp.resume(irq).status == S::NotRunning);
  }
  {  // Out of memory at each of this unit's allocations of the start (the shadow's working copies, the ROM copy, the section, the
     // device object): refused cleanly with nothing left behind. The device's own allocations are NvGspDeviceTest's.
    for (uint32_t n = 0; n < 5; ++n) {
      Rig rig(kTu104, NvGspVersion::R570);
      put_prom(rig.gpu.bar0, rig.rom);
      NvTuringIrq irq(rig.gpu.bar0);
      (void)irq.start(nullptr, nullptr, "t");
      {
        NvTuringGsp gsp(rig.setup);
        rig.arena.fail_after(n);
        const NvTuringGspResult r = gsp.start(irq);
        rig.arena.clear_failures();
        if (r.status != S::OutOfMemory) printf("  allocation %u: %s\n", n, nv_turing_gsp_status_name(r.status));
        CHECK(r.status == S::OutOfMemory);
        CHECK(gsp.device() == nullptr && !gsp.attached());
      }
      CHECK(rig.dma_free());
      irq.stop();
    }
  }
}

void test_suspend_resume(Target target, NvGspVersion version) {
  Rig rig(target, version, 384ull << 20);
  if (target.family <= 4) rig.setup.vbios = view(rig.rom);
  NvTuringIrq irq(rig.gpu.bar0);
  (void)irq.start(nullptr, nullptr, "t");
  NvTuringGsp gsp(rig.setup);
  CHECK(gsp.start(irq).ok());
  const NvTuringGspResult s = gsp.suspend();
  if (!s.ok()) printf("  suspend: %s\n", hardware::nv_gsp::nv_gsp_power_status_name(s.power.status));
  CHECK(s.ok() && gsp.suspended() && !gsp.attached() && !irq.registered(0x81) && !rig.gpu.rm_running());
  CHECK(gsp.suspend().status == S::NotRunning);
  // The instance comes back with a new interrupt path.
  irq.stop();
  NvTuringIrq again(rig.gpu.bar0);
  (void)again.start(nullptr, nullptr, "t");
  const NvTuringGspResult r = gsp.resume(again);
  if (!r.ok()) printf("  resume: %s\n", hardware::nv_gsp::nv_gsp_power_status_name(r.power.status));
  CHECK(r.ok() && gsp.running() && gsp.attached() && again.registered(gsp.vector()) && rig.gpu.rm_running());
  CHECK(gsp.resume(again).status == S::NotRunning);
  CHECK(gsp.stop().ok() && rig.dma_free());
  again.stop();
}

}  // namespace

int main() {
  test_fwsec_inputs();
  test_shadow();
  test_system_info();
  test_boot(kTu104, NvGspVersion::R570, true);
  test_boot(kTu104, NvGspVersion::R535, false);
  test_boot(kGa104, NvGspVersion::R570, true);
  test_boot(kGa104, NvGspVersion::R535, false);
  test_boot(kGh100, NvGspVersion::R570, false);
  test_interrupt_and_events(NvGspVersion::R570);
  test_interrupt_and_events(NvGspVersion::R535);
  test_failures();
  test_suspend_resume(kGa104, NvGspVersion::R570);
  test_suspend_resume(kTu104, NvGspVersion::R535);
  test_suspend_resume(kGh100, NvGspVersion::R570);
  return nvturingtest::report("NvTuringGspTest");
}
