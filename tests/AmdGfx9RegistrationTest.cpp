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

// Host test of the AmdGfx9 registration and the probe instance (docs/Hardware/DriverArchitecture.md, Vega.md 1.1, 1.2, 4.1, 5.3,
// 7.1a, 7.2): the description (one pattern per device ID, display class), the factory's refusals, start() on a Vega 10, a Raven that the
// strap turns into a Raven2, a Vega 20 and an Aldebaran (strap at their own NBIO index), and the failure paths: no services, no BAR, an
// unmapped BAR, every allocation failing in turn, a dead device at start and at resume. Then 18 steps 1-2 and the probe: the apertures
// (BAR 0 at its Resizable BAR size, BAR 2), the pre-OS display through DisplayCore's map (VGA mode, the DCE 12 surface, the DCN viewport),
// the 9.9 reservation, the GART table in VRAM through the aperture and through MM_INDEX, the GTT and the firmware device's buffers, the
// 15.7 temperature, resume after VRAM was lost, Aldebaran without an MMHUB layout, and the Renoir discovery check (a good table, a base
// that differs, no table).
#include <stdio.h>
#include <string.h>
#include "FakeAmdGfx9Discovery.hpp"
#include "FakeAmdGfx9Gpu.hpp"
#include "FakeAmdGfx9Vbios.hpp"
#include "FakeAmdGfx9Vram.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayRegisterMap.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayVersion.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Device.hpp"

using namespace hardware;
using namespace hardware::amd_gfx9;
using amdgfx9test::FakeAmdGfx9Gpu;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kBarBase = 0xFE000000;
constexpr uint64_t kVramBarBase = 0xC0000000;
constexpr uint64_t kDoorbellBase = 0xFD000000;
constexpr uint64_t kApertureBytes = 256ull << 20;

class FakePci final : public IPciBus {
 public:
  const char* name() const override { return "fake amdgfx9 pci"; }
  bool initialize() override { return true; }
  void shutdown() override {}
  uint32_t device_count() const override { return 1; }
  bool pci_device(uint32_t index, PciDeviceInfo* out) const override {
    if (index != 0) return false;
    *out = info;
    return true;
  }
  uint32_t read32(PciAddress, uint16_t offset) const override {
    if (offset == 0x08) return 0x03800000u | revision;
    if (offset == 0x2C) return subsystem;
    if (!rebar) return 0;
    if (offset == 0x100) return 0x00010015;                    // Resizable BAR, the only extended capability
    if (offset == 0x108) return (8u << 8) | (1u << 5) | 0;     // BAR 0 at 256 MiB, one BAR listed
    return 0;
  }
  void write32(PciAddress, uint16_t, uint32_t) const override {}
  uint64_t memory_bar(PciAddress, uint8_t index) const override {
    return index == 5 ? bar_base : index == 0 ? vram_base : index == 2 ? doorbell_base : 0;
  }
  uint16_t find_capability(PciAddress, uint8_t) const override { return 0; }

  PciDeviceInfo info{{3, 0, 0}, 0x1002, 0, 0x03, 0x00, 0x00};
  uint8_t revision = 0;
  uint32_t subsystem = 0;
  uint64_t bar_base = kBarBase;
  uint64_t vram_base = kVramBarBase;
  uint64_t doorbell_base = kDoorbellBase;
  bool rebar = true;
};

class Spaces final : public driver::IRegisterSpaceSource {
 public:
  Spaces(driver::IRegisterSpace* space, driver::IRegisterSpace* vram, driver::IRegisterSpace* doorbells)
      : space_(space), vram_(vram), doorbells_(doorbells) {}
  driver::IRegisterSpace* open(uint64_t physical, uint64_t bytes) override {
    if (physical == kVramBarBase) {
      vram_bytes = bytes;
      return bytes <= vram_->length() ? vram_ : nullptr;
    }
    if (physical == kDoorbellBase) {
      doorbell_bytes = bytes;
      return bytes <= doorbells_->length() ? doorbells_ : nullptr;
    }
    last_bytes = bytes;
    return physical == kBarBase && bytes <= amdgfx9test::kBarBytes ? space_ : nullptr;
  }
  uint64_t last_bytes = 0, vram_bytes = 0, doorbell_bytes = 0;

 private:
  driver::IRegisterSpace* space_;
  driver::IRegisterSpace* vram_;
  driver::IRegisterSpace* doorbells_;
};

constexpr uint64_t nbio2_byte(uint32_t index) { return 4ull * (0x0D20 + index); }

// The writes the probe made besides SMUIO ROM_INDEX (AtomBios.md 7.1.2: the VBIOS read through the ROM port points it at the flash).
uint64_t writes_besides_rom_index(const drivertest::RegisterModel& bar, uint32_t rom_index_dword) {
  uint64_t n = 0;
  for (const auto& w : bar.writes()) n += w.offset != 4ull * rom_index_dword;
  return n;
}

struct Rig {
  Rig(uint16_t device, uint32_t strap_index, uint8_t rev_id)
      : vram(8192ull << 20, kApertureBytes), doorbells("bar2", 0x200000), spaces(&gpu.bar, &vram.aperture, &doorbells) {
    vram.logging = false;
    vram.attach_index(gpu.bar);
    pci.info.device_id = device;
    context.services.allocator = &allocator;
    context.services.time = &time;
    context.services.pci = &pci;
    context.services.register_spaces = &spaces;
    context.pci_device = pci.info;
    gpu.bar.poke(nbio2_byte(strap_index), uint32_t{rev_id} << 24 | device);
    gpu.bar.poke(nbio2_byte(0xC3), 8192);   // 8 GiB
  }
  FakeAmdGfx9Gpu gpu;
  amdgfx9test::FakeAmdGfx9Vram vram;
  drivertest::RegisterModel doorbells;
  drivertest::FakeDriverTime time;
  amdgfx9test::TestAllocator allocator;
  FakePci pci;
  Spaces spaces;
  driver::DriverBindContext context;
};

void test_description() {
  driver::DriverRegistry registry;
  register_amd_gfx9(registry);
  CHECK_EQ(registry.count(), 1);
  const driver::DriverDescription* d = registry.at(0);
  CHECK(d != nullptr);
  if (!d) return;
  CHECK(strcmp(d->name, "amd-gfx9") == 0);
  CHECK(d->kind == driver::DriverKind::Gpu);
  CHECK_EQ(d->pci.size(), 41);
  CHECK(d->create == &create_amd_gfx9);
  CHECK_EQ(d->priority, 1);
  for (uint32_t i = 0; i < d->pci.size(); ++i) {
    PciDeviceInfo info{{0, 0, 0}, 0x1002, kPciDeviceIds[i], 0x03, 0x80, 0};
    CHECK(d->pci[i].matches(info));
    info.subclass = 0x00;
    CHECK(d->pci[i].matches(info));
    info.class_code = 0x04;
    CHECK(!d->pci[i].matches(info));
  }
}

void test_factory() {
  Rig rig(0x6860, 0x0F, 0);
  CHECK(create_amd_gfx9(rig.context));
  driver::DriverBindContext other = rig.context;
  other.pci_device.device_id = 0x6865;   // not in 1.1
  CHECK(!create_amd_gfx9(other));
  other = rig.context;
  other.pci_device.vendor_id = 0x10DE;
  CHECK(!create_amd_gfx9(other));
  other = rig.context;
  other.services.pci = nullptr;
  CHECK(!create_amd_gfx9(other));
  other = rig.context;
  other.services.allocator = nullptr;
  CHECK(!create_amd_gfx9(other));
}

void test_start_vega10() {
  Rig rig(0x687F, 0x0F, 1);
  rig.pci.revision = 0xC1;
  rig.pci.subsystem = 0x0B361002;
  // The posted VBIOS left its image at VRAM offset 0 (9.8, AtomBios.md 7.1.1); BIOS_SCRATCH_4 selects VRAM module 0.
  amdgfx9test::VbiosSpec vbios;
  vbios.modules = {amdgfx9test::VbiosModule{0x60, 16, 7, 1}};
  amdgfx9test::place_vbios(rig.vram, amdgfx9test::build_vbios(vbios));
  AmdGfx9Device device(rig.context);
  CHECK(device.probe() == nullptr);
  CHECK(device.start());
  CHECK(device.facts().vbios_tried);
  CHECK(device.facts().vbios_read);
  CHECK(device.facts().vbios_source == amd_atom::AtomSource::VramBar);
  CHECK(device.vbios() != nullptr);
  CHECK_EQ(device.facts().vbios.scratch_base, vbios.scratch_base);
  CHECK_EQ(device.facts().vbios.boot_sclk_10khz, vbios.sclk_10khz);
  CHECK_EQ(device.facts().vram_width.bits, 2048);
  CHECK(device.facts().vram_width.source == VramWidthSource::kVbios);
  CHECK(strcmp(device.status(), "identified") == 0);
  CHECK(strcmp(device.name(), "AMD Vega 10 (GFX9)") == 0);
  CHECK(device.probe() == &device);
  CHECK(device.facts().identity.chip == Chip::kVega10);
  CHECK_EQ(device.facts().identity.pci_revision, 0xC1);
  CHECK_EQ(device.facts().identity.subsystem_vendor, 0x1002);
  CHECK_EQ(device.facts().identity.subsystem_device, 0x0B36);
  CHECK(vega10_acg(device.facts().identity));
  CHECK_EQ(device.facts().external_revision, 0x01);
  CHECK_EQ(device.facts().gb_addr_config, 0x2A114042u);
  CHECK_EQ(device.vram_bytes(), 8192ull << 20);
  CHECK_EQ(device.temperature_millicelsius(), 0);   // CTF_TEMP reads 0 in the model
  CHECK_EQ(rig.spaces.last_bytes, kRegisterBarBytes);
  CHECK(device.gc() != nullptr);
  // The probe writes no register (the GART table is cleared through the aperture).
  CHECK_EQ(rig.gpu.bar.write_count(), 0);
  // 18 steps 3-10 are not started while a hook the GMC needs must refuse (here: no firmware source, then G-VGAREG); nothing written.
  CHECK(device.facts().engines_tried);
  CHECK(!device.facts().engines_running);
  CHECK(device.facts().engine_blocker != nullptr);
  CHECK(device.engines() == nullptr);
  CHECK_EQ(device.facts().gc_config.shader_engines, 0);   // not derived: the bring-up never started
  // 15.6: no engines, so no PSP to reset through: refused before anything is touched.
  {
    rig.gpu.bar.clear_log();
    ResetReport report;
    CHECK(device.reset_asic(ResetRequest(), &report) == ResetStatus::kNotRunning);
    CHECK(report.status == ResetStatus::kNotRunning && report.method == ResetMethod::kNone);
    CHECK_EQ(rig.gpu.bar.write_count(), 0);
    CHECK_EQ(device.vram_lost_count(), 0);
  }
  CHECK(device.suspend());
  CHECK(device.resume());
  device.stop();
  CHECK(strcmp(device.status(), "stopped") == 0);
  CHECK(device.probe() == nullptr);
  CHECK(!device.resume());
}

void test_start_others() {
  {
    Rig rig(0x15DD, 0x0F, 8);   // a Raven device ID with strap revision 8: Raven2
    AmdGfx9Device device(rig.context);
    CHECK(device.start());
    CHECK(device.facts().identity.chip == Chip::kRaven2);
    CHECK_EQ(device.facts().external_revision, 0x81);
    CHECK_EQ(device.facts().gb_addr_config, 0x26013041u);
    CHECK(strcmp(device.name(), "AMD Raven2 (GFX9)") == 0);
  }
  {
    Rig rig(0x66AF, 0x11, 2);
    rig.gpu.bar.poke(amdgfx9test::gc_byte(reg::gc::kGbAddrConfig), 0x04080000);
    // No image in VRAM; the flash behind the SMUIO 11.0.2 ROM port holds one whose VRAM_Info has no width. 9.8: the width comes
    // from DF 3.6's IntLvNumChan (encoding 7: 16 channels) x 128 bits.
    amdgfx9test::VbiosSpec vbios;
    vbios.modules = {amdgfx9test::VbiosModule{0x60, 0, 7, 1}};
    amdgfx9test::FakeAmdGfx9RomPort port(rig.gpu.bar, 0x16800 + 0xE4, 0x16800 + 0xE5, amdgfx9test::build_vbios(vbios));
    rig.gpu.bar.poke(4ull * (0x7000 + 0x44), 7u << 2);
    AmdGfx9Device device(rig.context);
    CHECK(device.start());
    CHECK(device.facts().identity.chip == Chip::kVega20);
    CHECK_EQ(device.facts().external_revision, 0x2A);
    CHECK_EQ(device.facts().gb_addr_config, 0x26094042u);
    CHECK(device.facts().vbios_read);
    CHECK(device.facts().vbios_source == amd_atom::AtomSource::RomPort);
    CHECK(device.facts().vbios.memory_present);
    CHECK_EQ(device.facts().vram_width.bits, 2048);
    CHECK(device.facts().vram_width.source == VramWidthSource::kDataFabric);
    CHECK_EQ(writes_besides_rom_index(rig.gpu.bar, 0x16800 + 0xE4), 0);
  }
  {
    // Aldebaran places no VRAM (G-MMHUB17): the VBIOS is still read, through the ROM port (SMUIO 13.0.2).
    Rig rig(0x740C, 0x15, 1);
    amdgfx9test::FakeAmdGfx9RomPort port(rig.gpu.bar, 0x16800 + 0xE5, 0x16800 + 0xE6, amdgfx9test::build_vbios(amdgfx9test::VbiosSpec{}));
    AmdGfx9Device device(rig.context);
    CHECK(device.start());
    CHECK(device.facts().vbios_tried && device.facts().vbios_read);
    CHECK(device.facts().vbios_source == amd_atom::AtomSource::RomPort);
    CHECK(device.facts().identity.chip == Chip::kAldebaran);
    CHECK_EQ(device.facts().external_revision, 0x3D);
    CHECK_EQ(device.facts().identity.rev_id, 1);
  }
}

void test_failures() {
  {
    Rig rig(0x6860, 0x0F, 0);
    rig.context.services.time = nullptr;
    AmdGfx9Device device(rig.context);
    CHECK(!device.start());
    CHECK(strcmp(device.status(), "missing services") == 0);
  }
  {
    Rig rig(0x6860, 0x0F, 0);
    rig.pci.bar_base = 0;
    AmdGfx9Device device(rig.context);
    CHECK(!device.start());
    CHECK(strcmp(device.status(), "no register BAR") == 0);
  }
  {
    Rig rig(0x6860, 0x0F, 0);
    rig.pci.bar_base = 0xB0000000;   // nothing lends that window and there is no mapper
    AmdGfx9Device device(rig.context);
    CHECK(!device.start());
    CHECK(strcmp(device.status(), "cannot map the registers") == 0);
  }
  {
    Rig rig(0x6860, 0x0F, 0);
    rig.context.pci_device.device_id = 0x6865;
    AmdGfx9Device device(rig.context);
    CHECK(!device.start());
    CHECK(strcmp(device.status(), "not a GFX9 device") == 0);
  }
  // Every allocation of start() failing in turn: "out of memory", nothing left behind, until one past the last succeeds.
  int64_t fail = 0;
  for (; fail < 32; ++fail) {
    Rig rig(0x6860, 0x0F, 0);
    rig.allocator.fail_at = fail;
    AmdGfx9Device device(rig.context);
    if (device.start()) break;
    CHECK(strcmp(device.status(), "out of memory") == 0);
    CHECK(device.probe() == nullptr);
  }
  CHECK(fail >= 8 && fail < 32);
  {
    Rig rig(0x6860, 0x0F, 0);
    rig.gpu.bar.set_dead(true);
    AmdGfx9Device device(rig.context);
    CHECK(!device.start());
    CHECK(strcmp(device.status(), "not answering") == 0);
  }
  {
    Rig rig(0x6860, 0x0F, 0);
    AmdGfx9Device device(rig.context);
    CHECK(device.start());
    rig.gpu.bar.set_dead(true);
    CHECK(!device.resume());
    CHECK(strcmp(device.status(), "not answering") == 0);
    rig.gpu.bar.set_dead(false);
    CHECK(device.resume());
    CHECK(strcmp(device.status(), "identified") == 0);
  }
}

// Sets a DisplayCore field in the model the way the firmware left it.
void set_display(Rig& rig, amd_display::AmdDisplayVersion version, uint16_t family, uint8_t external_rev, amd_display::AmdDisplayField f,
                 uint32_t instance, uint32_t value) {
  amd_display::AmdDisplayIdentity id = amd_display::amd_display_identify_by_family(family, external_rev, rig.pci.info.device_id);
  CHECK(id.version == version);
  amd_display::AmdDisplayRegisterMap map(rig.gpu.bar, amd_display::amd_display_register_table(version),
                                         amd_display::amd_display_default_segments(id));
  CHECK(map.update_field(f, instance, value));
}

bool gart_clear(AmdGfx9Device& d, Rig& rig) {
  const uint64_t table = d.facts().gart_table_offset;
  for (uint64_t page = 0; page < d.gart().pages(); page += 97) {
    if (rig.vram.qword(table + 8 * page) != 0) return false;
  }
  return rig.vram.qword(table + 8 * (d.gart().pages() - 1)) == 0;
}

void test_memory_vega10() {
  Rig rig(0x687F, 0x0F, 1);
  rig.vram.fill = 0xFF;   // garbage in VRAM: the GART table must be cleared
  // 15.7: CTF_TEMP = 45 C (THM 9.0: CG_MULT_THERMAL_STATUS at THM + 0x5A, bits 17:9).
  rig.gpu.bar.poke(4ull * (0x16600 + 0x5A), 45u << 9);
  AmdGfx9Device device(rig.context);
  CHECK(device.start());
  CHECK(strcmp(device.status(), "identified") == 0);
  const DeviceFacts& f = device.facts();
  CHECK_EQ(f.vram_aperture_bytes, kApertureBytes);
  CHECK_EQ(rig.spaces.vram_bytes, kApertureBytes);
  CHECK(f.doorbells_mapped);
  CHECK_EQ(rig.spaces.doorbell_bytes, kDoorbellMapBytes);
  CHECK(device.doorbells() != nullptr);
  CHECK(f.pre_os.known);
  CHECK(!f.pre_os.vga_mode);
  CHECK_EQ(f.stolen.total(), 9ull << 20);          // nothing scanned out, Vega 10 keeps 9 MiB
  CHECK(f.memory_placed);
  CHECK(f.gart_table_offset >= (9ull << 20));
  CHECK_EQ(f.gart_table_offset % 4096, 0);
  CHECK(device.gart().in_vram());
  CHECK_EQ(device.gart().pages(), f.layout.gart_bytes >> 12);
  CHECK_EQ(device.gart().pde(), (f.layout.vram_start + f.gart_table_offset) | hardware::amd_core::pte::kValid);
  CHECK(gart_clear(device, rig));
  // VRAM holds no image (garbage) and the flash answers nothing: the ROM port was tried, which writes ROM_INDEX only.
  CHECK(f.vbios_tried && !f.vbios_read);
  CHECK(device.vbios() == nullptr);
  CHECK(f.vbios_error != amd_atom::AtomError::None);
  CHECK(f.vram_width.source == VramWidthSource::kNone);   // DF 2.1: no register in a companion (G-DFCHAN)
  CHECK(rig.gpu.bar.write_count() > 0);
  CHECK_EQ(writes_besides_rom_index(rig.gpu.bar, 0x16800 + 0x28), 0);
  CHECK_EQ(device.temperature_millicelsius(), 45000);
  // The heap hands out VRAM past the reservation and the GART table.
  CHECK(device.vram_heap() != nullptr);
  const Optional<uint64_t> v = device.vram_heap()->allocate(1 << 20, 1 << 20);
  CHECK(v && *v >= (9ull << 20) && *v != f.gart_table_offset);
  // Firmware buffers: GTT and VramOrGtt from the GTT, Vram refused.
  amd_fw::IAmdFwDevice* fw = device.fw_device();
  CHECK(fw != nullptr);
  amd_fw::GpuBuffer b;
  CHECK(fw->allocate(0x40000, 0x10000, amd_fw::Placement::VramOrGtt, &b));
  CHECK(b.valid());
  CHECK(!b.in_vram);
  CHECK_EQ(b.gpu_address % 0x10000, 0);
  CHECK(b.gpu_address >= f.layout.gart_start && b.gpu_address < f.layout.gart_start + f.layout.gart_bytes);
  CHECK_EQ(b.cpu.size(), 0x40000);
  const uint64_t page = (b.gpu_address - f.layout.gart_start) >> 12;
  CHECK((device.gart().entry(page) & hardware::amd_core::pte::kValid) != 0);
  amd_fw::GpuBuffer vram_only;
  CHECK(!fw->allocate(4096, 4096, amd_fw::Placement::Vram, &vram_only));
  CHECK(!vram_only.valid());
  CHECK_EQ(fw->vram_bytes(), hardware::amd_core::user_visible_vram(8192ull << 20));
  uint32_t base = 0;
  CHECK(fw->segment_base(amd_fw::Ip::Mp0, 0, 0, &base) && base == bases(Chip::kVega10).mp0);
  CHECK(fw->segment_base(amd_fw::Ip::Nbio, 0, 2, &base) && base == bases(Chip::kVega10).nbio[2]);
  CHECK(!fw->segment_base(amd_fw::Ip::Nbio, 0, 4, &base));
  CHECK(!fw->segment_base(amd_fw::Ip::Mp0, 1, 0, &base));
  // Resume after VRAM lost its content: the table is cleared again and the live buffer bound again.
  const uint64_t entry = device.gart().entry(page);
  CHECK(device.suspend());
  rig.vram.lose_contents();
  CHECK(device.resume());
  CHECK(strcmp(device.status(), "identified") == 0);
  CHECK_EQ(device.gart().entry(page), entry);
  CHECK_EQ(device.gart().entry(device.gart().pages() - 1), 0);   // cleared again (VRAM now reads 0xFF)
  fw->release(b);
  CHECK(!b.valid());
  CHECK_EQ(device.gart().entry(page), 0);
  CHECK_EQ(device.gtt()->live(), 0);
  // A dead device reads no temperature.
  rig.gpu.bar.set_dead(true);
  CHECK_EQ(device.temperature_millicelsius(), -1);
  rig.gpu.bar.set_dead(false);
  device.stop();
  CHECK_EQ(device.temperature_millicelsius(), -1);
}

void test_memory_without_aperture() {
  // No Resizable BAR capability: BAR 0's size is unknown, so VRAM is reached through MM_INDEX only.
  Rig rig(0x6860, 0x0F, 0);
  rig.pci.rebar = false;
  rig.pci.doorbell_base = 0;
  rig.vram.fill = 0xFF;
  AmdGfx9Device device(rig.context);
  CHECK(device.start());
  CHECK(strcmp(device.status(), "identified") == 0);
  CHECK_EQ(device.facts().vram_aperture_bytes, 0);
  CHECK(!device.facts().doorbells_mapped);
  CHECK(device.facts().memory_placed);
  CHECK(gart_clear(device, rig));
  CHECK(rig.gpu.bar.write_count() > 0);   // the MM_INDEX / MM_DATA pairs
}

void test_pre_os_display() {
  using amd_display::AmdDisplayField;
  using amd_display::AmdDisplayVersion;
  {
    // Vega 20 (DCE 12.1) in VGA mode: 9 MiB.
    Rig rig(0x66AF, 0x11, 2);
    set_display(rig, AmdDisplayVersion::Dce121, 141, 0x2A, AmdDisplayField::DVgaControl_DNVgaModeEnable, 1, 1);
    AmdGfx9Device device(rig.context);
    CHECK(device.start());
    CHECK(device.facts().pre_os.known && device.facts().pre_os.vga_mode);
    CHECK_EQ(device.facts().stolen.total(), 9ull << 20);
    CHECK_EQ(device.temperature_millicelsius(), 0);   // THM 11.0.2 CTF_TEMP
  }
  {
    // Vega 20 with a 1920x1080 surface (DCE: the GRPH extent): 1920 * 1080 * 4, no 9 MiB minimum.
    Rig rig(0x66AF, 0x11, 2);
    set_display(rig, AmdDisplayVersion::Dce121, 141, 0x2A, AmdDisplayField::GrphXEnd_GrphXEnd, 0, 1920);
    set_display(rig, AmdDisplayVersion::Dce121, 141, 0x2A, AmdDisplayField::GrphYEnd_GrphYEnd, 0, 1080);
    AmdGfx9Device device(rig.context);
    CHECK(device.start());
    CHECK_EQ(device.facts().pre_os.width, 1920);
    CHECK_EQ(device.facts().pre_os.height, 1080);
    CHECK_EQ(device.facts().stolen.total(), 1920ull * 1080 * 4);
    CHECK(device.facts().gart_table_offset >= 1920ull * 1080 * 4);
  }
  {
    // Raven2 (DCN 1.0.1) scanning out 3840x2160 through HUBP0: 9 MiB first, the rest after it.
    Rig rig(0x15DD, 0x0F, 8);
    set_display(rig, AmdDisplayVersion::Dcn101, 142, 0x81, AmdDisplayField::DcsurfPriViewportDimension_PriViewportWidth, 0, 3840);
    set_display(rig, AmdDisplayVersion::Dcn101, 142, 0x81, AmdDisplayField::DcsurfPriViewportDimension_PriViewportHeight, 0, 2160);
    AmdGfx9Device device(rig.context);
    CHECK(device.start());
    CHECK_EQ(device.facts().pre_os.width, 3840);
    CHECK_EQ(device.facts().stolen.first_bytes, 9ull << 20);
    CHECK_EQ(device.facts().stolen.total(), 3840ull * 2160 * 4);
    CHECK_EQ(device.temperature_millicelsius(), -1);   // Raven reads its temperature from the SMU metrics table
  }
  {
    // Aldebaran: no display, and no MMHUB 1.7 layout: the probe works without placing VRAM.
    Rig rig(0x740C, 0x15, 1);
    AmdGfx9Device device(rig.context);
    CHECK(device.start());
    CHECK(!device.facts().memory_placed);
    CHECK(strcmp(device.status(), "identified, no MMHUB layout (gap): no VRAM placed") == 0);
    CHECK(device.gtt() == nullptr);
    amd_fw::GpuBuffer b;
    CHECK(!device.fw_device()->allocate(4096, 4096, amd_fw::Placement::Gtt, &b));
    CHECK(device.suspend());
    CHECK(device.resume());
  }
}

// Renoir: the discovery binary at VRAM size - 64 KiB, the PSP's "ready" bit (C2PMSG_33 bit 31) set.
struct RenoirRig : Rig {
  explicit RenoirRig(const std::vector<uint8_t>& binary) : Rig(0x1636, 0x0F, 0) {
    gpu.bar.poke(4ull * 0x16061, 0x80000000u);
    const uint64_t at = (8192ull << 20) - 0x10000;
    std::vector<uint8_t> padded = binary;
    padded.resize((padded.size() + 3) & ~size_t{3}, 0);
    for (size_t i = 0; i < padded.size(); i += 4) {
      vram.poke(at + i, uint32_t{padded[i]} | uint32_t{padded[i + 1]} << 8 | uint32_t{padded[i + 2]} << 16 | uint32_t{padded[i + 3]} << 24);
    }
  }
};

void test_renoir_discovery() {
  {
    RenoirRig rig(amdgfx9test::build_discovery(amdgfx9test::renoir_entries(Chip::kRenoir)));
    AmdGfx9Device device(rig.context);
    CHECK(device.start());
    CHECK(device.facts().identity.chip == Chip::kRenoir);
    CHECK(device.facts().discovery_checked);
    CHECK(device.facts().discovery.ok());
    CHECK(device.discovery_table() != nullptr && device.discovery_table()->valid);
    CHECK(strcmp(device.status(), "identified") == 0);
  }
  {
    std::vector<amdgfx9test::DiscoveryEntry> entries = amdgfx9test::renoir_entries(Chip::kRenoir);
    entries[0].bases[0] += 0x100;   // GC segment 0
    RenoirRig rig(amdgfx9test::build_discovery(entries));
    AmdGfx9Device device(rig.context);
    CHECK(!device.start());
    CHECK(strcmp(device.status(), "IP discovery table does not match Vega.md 4.2") == 0);
    CHECK(device.probe() == nullptr);
  }
  {
    RenoirRig rig(std::vector<uint8_t>(64, 0x5A));
    AmdGfx9Device device(rig.context);
    CHECK(!device.start());
    CHECK(strcmp(device.status(), "IP discovery table not readable") == 0);
  }
  {
    // Vega 10 never reads a discovery table.
    Rig rig(0x6860, 0x0F, 0);
    AmdGfx9Device device(rig.context);
    CHECK(device.start());
    CHECK(!device.facts().discovery_checked);
    CHECK(device.discovery_table() == nullptr);
  }
}

}  // namespace

int main() {
  test_description();
  test_factory();
  test_start_vega10();
  test_start_others();
  test_failures();
  test_memory_vega10();
  test_memory_without_aperture();
  test_pre_os_display();
  test_renoir_discovery();
  if (g_failed) {
    printf("AmdGfx9RegistrationTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("AmdGfx9RegistrationTest: all passed\n");
  return 0;
}
