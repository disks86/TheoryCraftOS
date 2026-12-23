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

// The DMCUB (DisplayCore.md 8.1, 10): the firmware file parser on built files, truncated files and bit flips; the buffer layout; and
// the microcontroller code against a register model of DCN 3.1, 3.5 and 2.1: the exact start sequence, the ring, the outbox, GPINTs,
// the hardware lock, the bounding box, every wait that can run out, and several threads on the ring.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <thread>
#include <vector>
#include "FakeAmdDisplayDmub.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayDmub.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayDmubImage.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::amd_display;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

using R = AmdDisplayReg;
using Fd = AmdDisplayField;
using W = RegisterModel::Write;

ConstByteView view_of(const std::vector<uint8_t>& bytes) { return ConstByteView(bytes.data(), bytes.size()); }

void test_parse_layouts() {
  // bss_data present: the metadata ends 0x24 bytes before its end; the first footer (256) wins.
  {
    FakeDmubFileSpec spec;
    spec.bss_bytes = 512;
    const std::vector<uint8_t> file = fake_dmub_file(spec);
    AmdDisplayDmubImage image;
    CHECK(amd_display_parse_dmub_image(view_of(file), &image) == AmdDisplayDmubImageError::Ok);
    CHECK(image.ucode_version == 0x04003B00);
    CHECK(image.meta.found && image.meta.fw_region_size == 0x20000 && image.meta.trace_buffer_size == 0x10000);
    CHECK(image.meta.dal_fw == 1 && image.meta.shared_state_size == 0x800 && image.meta.shared_state_features == 3);
    CHECK(image.footer_bytes == 256);
    CHECK(image.inst_const.size() == spec.code_bytes && image.inst_const[0] == 0xC0);
    CHECK(image.inst_const_signed.size() == 256 + spec.code_bytes + 256);
    CHECK(image.bss_data.size() == 512 && image.bss_data[0] == 0xB0);
  }
  // No bss: the metadata at the end of inst_const, 0..15 bytes from the end, with each footer size.
  for (uint32_t footer : {256u, 512u, 1932u}) {
    for (uint32_t end = 0; end < 16; ++end) {
      FakeDmubFileSpec spec;
      spec.footer_bytes = footer;
      spec.meta_end_offset = end;
      spec.feature_bits = 0xC;
      const std::vector<uint8_t> file = fake_dmub_file(spec);
      AmdDisplayDmubImage image;
      CHECK(amd_display_parse_dmub_image(view_of(file), &image) == AmdDisplayDmubImageError::Ok);
      CHECK(image.meta.found && image.footer_bytes == footer && image.meta.feature_bits == 0xC);
      CHECK(image.inst_const.size() == spec.code_bytes);
    }
  }
  // Without metadata: footer 256 and the defaults.
  {
    FakeDmubFileSpec spec;
    spec.with_meta = false;
    spec.footer_bytes = 512;
    const std::vector<uint8_t> file = fake_dmub_file(spec);
    AmdDisplayDmubImage image;
    CHECK(amd_display_parse_dmub_image(view_of(file), &image) == AmdDisplayDmubImageError::Ok);
    CHECK(!image.meta.found && image.footer_bytes == 256 && image.inst_const.size() == spec.code_bytes + 256);
    AmdDisplayDmubLayout layout;
    CHECK(amd_display_dmub_layout(image, 0, &layout));
    CHECK(layout.trace_bytes == kDmubDefaultTraceBytes && layout.fw_state_bytes == kDmubDefaultRegionBytes);
    CHECK(layout.shared_state_bytes == kDmubSharedStateDefaultBytes);
  }
  // A metadata magic beyond 15 bytes from the end is not found.
  {
    FakeDmubFileSpec spec;
    spec.meta_end_offset = 16;
    const std::vector<uint8_t> file = fake_dmub_file(spec);
    AmdDisplayDmubImage image;
    CHECK(amd_display_parse_dmub_image(view_of(file), &image) == AmdDisplayDmubImageError::Ok && !image.meta.found);
  }
}

void test_parse_failures() {
  FakeDmubFileSpec spec;
  spec.bss_bytes = 256;
  const std::vector<uint8_t> good = fake_dmub_file(spec);
  // Every truncation is refused (the header says more than is there) and never read beyond the view.
  for (size_t length = 0; length < good.size(); ++length) {
    std::vector<uint8_t> cut(good.begin(), good.begin() + long(length));
    AmdDisplayDmubImage image;
    CHECK(amd_display_parse_dmub_image(view_of(cut), &image) != AmdDisplayDmubImageError::Ok);
  }
  // Header fields that do not add up.
  auto with = [&](size_t at, uint32_t value) {
    std::vector<uint8_t> file = good;
    fake_put32(file, at, value);
    AmdDisplayDmubImage image;
    return amd_display_parse_dmub_image(view_of(file), &image);
  };
  CHECK(with(4, 32) == AmdDisplayDmubImageError::BadHeader);                    // header without the DMCUB extension
  CHECK(with(0, uint32_t(good.size() + 1)) == AmdDisplayDmubImageError::Truncated);
  CHECK(with(24, 8) == AmdDisplayDmubImageError::BadLayout);                    // payload inside the header
  CHECK(with(24, 0xFFFFFFF0u) == AmdDisplayDmubImageError::Truncated);
  CHECK(with(32, 0xFFFFFFFFu) == AmdDisplayDmubImageError::Truncated);          // inst_const + bss would wrap in 32 bits
  CHECK(with(36, 0xFFFFFFFFu) == AmdDisplayDmubImageError::Truncated);
  CHECK(with(32, 300) == AmdDisplayDmubImageError::BadLayout);                  // smaller than PSP header + footer
  // Bit flips anywhere: never a crash, and an accepted file's views stay inside it.
  uint32_t seed = 12345;
  for (int round = 0; round < 4000; ++round) {
    std::vector<uint8_t> file = good;
    for (int flips = 0; flips < 3; ++flips) {
      seed = seed * 1103515245u + 12345u;
      const size_t at = (seed >> 8) % (round < 2000 ? 48 : file.size());
      file[at] ^= uint8_t(1u << ((seed >> 4) & 7));
    }
    AmdDisplayDmubImage image;
    if (amd_display_parse_dmub_image(view_of(file), &image) == AmdDisplayDmubImageError::Ok) {
      const uint8_t* begin = file.data();
      const uint8_t* end = file.data() + file.size();
      CHECK(image.inst_const.size() == 0 || (image.inst_const.data() >= begin && image.inst_const.data() + image.inst_const.size() <= end));
      CHECK(image.bss_data.size() == 0 || (image.bss_data.data() >= begin && image.bss_data.data() + image.bss_data.size() <= end));
      AmdDisplayDmubLayout layout;
      (void)amd_display_dmub_layout(image, 0x10000, &layout);
    }
  }
}

void test_layout() {
  FakeDmubFileSpec spec;
  spec.code_bytes = 1000 * 16;
  spec.bss_bytes = 300;
  spec.shared_state_size = 0x10000;
  const std::vector<uint8_t> file = fake_dmub_file(spec);
  AmdDisplayDmubImage image;
  CHECK(amd_display_parse_dmub_image(view_of(file), &image) == AmdDisplayDmubImageError::Ok);
  AmdDisplayDmubLayout layout;
  CHECK(amd_display_dmub_layout(image, 0x9001, &layout));
  uint64_t previous_end = 0;
  for (uint32_t i = 0; i < kDmubWindowCount; ++i) {
    CHECK(layout.window[i].offset % 256 == 0);
    CHECK(layout.window[i].size % 64 == 0);
    CHECK(layout.window[i].offset >= previous_end);
    previous_end = layout.window[i].offset + layout.window[i].size;
  }
  CHECK(layout.total_bytes % 4096 == 0 && layout.total_bytes >= previous_end && layout.total_bytes - previous_end < 4096);
  CHECK(layout.window[uint32_t(DmubWindow::InstConst)].offset == 0 && layout.window[uint32_t(DmubWindow::InstConst)].size == 16000);
  CHECK(layout.window[uint32_t(DmubWindow::Stack)].size == 640 * 1024);
  CHECK(layout.window[uint32_t(DmubWindow::BssData)].size == 320);
  CHECK(layout.window[uint32_t(DmubWindow::Vbios)].size == 0x9040);
  CHECK(layout.window[uint32_t(DmubWindow::Mailbox)].size == 16384);
  CHECK(layout.window[uint32_t(DmubWindow::TraceBuffer)].size == 0x10000);
  CHECK(layout.window[uint32_t(DmubWindow::FirmwareState)].size == 0x20000);
  CHECK(layout.window[uint32_t(DmubWindow::Scratch)].size == 1024);
  CHECK(layout.window[uint32_t(DmubWindow::SharedState)].size == 0x10000);   // the metadata's, larger than the default
  CHECK(layout.window[uint32_t(DmubWindow::CursorOffload)].size == 14272);
  CHECK(layout.vbios_bytes == 0x9001 && layout.inst_const_bytes == 16000 && layout.bss_bytes == 300);
  // A VBIOS size whose rounding overflows 32 bits is refused.
  CHECK(!amd_display_dmub_layout(image, 0xFFFFFFF0u, &layout));
}

// One DMCUB on a register model, with its buffer.
struct Rig {
  RegisterModel mmio{"dcn", 0x100000};
  FakeDriverTime time;
  AmdDisplayIdentity identity;
  AmdDisplayRegisterMap map;
  FakeAmdDisplayDmub fake;
  AmdDisplayDmub dmub;
  std::vector<uint8_t> file;
  AmdDisplayDmubImage image;
  AmdDisplayDmubLayout layout;
  std::vector<uint8_t> memory;
  std::vector<uint8_t> vbios = std::vector<uint8_t>(0x800, 0xAB);
  DmubStartParams params;

  explicit Rig(AmdDisplayIdentity id, FakeDmubFileSpec spec = {})
      : identity(id), map(mmio, amd_display_register_table(id.version), amd_display_default_segments(id)), fake(mmio, map),
        dmub(map, time, id.version) {
    file = fake_dmub_file(spec);
    if (amd_display_parse_dmub_image(view_of(file), &image) != AmdDisplayDmubImageError::Ok) printf("rig: bad image\n");
    if (!amd_display_dmub_layout(image, uint32_t(vbios.size()), &layout)) printf("rig: bad layout\n");
    memory.assign(layout.total_bytes, 0xEE);
    uint64_t cc = 0;
    if (map.offset(R::CcDcPipeDis, 0, &cc)) mmio.poke(cc, map.field(Fd::CcDcPipeDis_DcDmcubEnable).mask());
    fake.install();
    fake.mailbox = memory.data() + layout.window[uint32_t(DmubWindow::Mailbox)].offset;
    params.image = &image;
    params.layout = &layout;
    params.memory = ByteView(memory.data(), memory.size());
    params.gpu_address = 0x0000008000100000ull;
    params.vbios = ConstByteView(vbios.data(), vbios.size());
    params.psp_version = 0xFFFFFFFF;
    params.boot_options = kDmubOptionZ10Disable | kDmubOptionPowerOptimization;
  }
  uint64_t at(R reg, uint32_t instance = 0) const { return fake.at(reg, instance); }
};

void test_start_backdoor_dcn31() {
  Rig rig(amd_display_identify_by_ip(3, 1, 4, uint16_t(AmdGpuFamily::Gc1101), 1, 0x15BF));
  rig.params.psp_loaded = false;
  rig.params.fb_base = 0x0000008000000000ull;
  rig.params.fb_offset = 0x0000000000400000ull;
  CHECK(rig.dmub.start(rig.params) == DmubStatus::Ok);
  CHECK(rig.dmub.started());
  CHECK((rig.dmub.boot_status() & 3) == 3);
  // The stop request went out first (the soft reset read 0): STOP_FW with the pending status.
  CHECK(!rig.fake.gpint_log.empty() && rig.fake.gpint_log[0] == (1u << 28 | 2u << 16));
  // Buffer contents: code, bss (none), VBIOS copied; mailbox and the state windows zeroed.
  const AmdDisplayDmubLayout& l = rig.layout;
  CHECK(memcmp(rig.memory.data() + l.window[0].offset, rig.image.inst_const.data(), rig.image.inst_const.size()) == 0);
  CHECK(rig.memory[l.window[uint32_t(DmubWindow::Vbios)].offset] == 0xAB);
  CHECK(rig.memory[l.window[uint32_t(DmubWindow::Mailbox)].offset + 100] == 0);
  CHECK(rig.memory[l.window[uint32_t(DmubWindow::FirmwareState)].offset + 5] == 0);
  CHECK(rig.memory[l.window[uint32_t(DmubWindow::Stack)].offset] == 0xEE);   // the stack is the firmware's
  // CW0 translated to a framebuffer offset, top = base + size - 1.
  const uint64_t cw0 = rig.params.gpu_address - rig.params.fb_base + rig.params.fb_offset;
  CHECK(rig.mmio.peek(rig.at(R::DmcubRegion3CwOffset, 0)) == uint32_t(cw0));
  CHECK(rig.mmio.peek(rig.at(R::DmcubRegion3CwOffsetHigh, 0)) == uint32_t(cw0 >> 32));
  CHECK(rig.mmio.peek(rig.at(R::DmcubRegion3CwBaseAddress, 0)) == 0x60000000);
  const uint32_t top_mask = rig.map.field(Fd::DmcubRegion3CwTopAddress_DmcubRegion3CwNTopAddress).mask();
  const uint32_t enable_bit = rig.map.field(Fd::DmcubRegion3CwTopAddress_DmcubRegion3CwNEnable).mask();
  CHECK(rig.mmio.peek(rig.at(R::DmcubRegion3CwTopAddress, 0)) == (((0x60000000u + 4096 - 1) & top_mask) | enable_bit));
  CHECK(rig.mmio.peek(rig.at(R::DmcubRegion3CwBaseAddress, 1)) == 0x61000000);
  // CW3..CW6: GPU addresses, top = base + size.
  const uint64_t vbios_address = rig.params.gpu_address + l.window[uint32_t(DmubWindow::Vbios)].offset;
  CHECK(rig.mmio.peek(rig.at(R::DmcubRegion3CwOffset, 3)) == uint32_t(vbios_address));
  CHECK(rig.mmio.peek(rig.at(R::DmcubRegion3CwTopAddress, 3)) == (((0x63000000u + 0x800) & top_mask) | enable_bit));
  CHECK(rig.mmio.peek(rig.at(R::DmcubRegion3CwTopAddress, 4)) == (((0x64000000u + 16384) & top_mask) | enable_bit));
  CHECK(rig.mmio.peek(rig.at(R::DmcubRegion3CwTopAddress, 5)) == (((0x65000000u + 0x10000) & top_mask) | enable_bit));
  CHECK(rig.mmio.peek(rig.at(R::DmcubRegion3CwTopAddress, 6)) == (((0x66000000u + 0x20000) & top_mask) | enable_bit));
  // REGION5 = the trace buffer, size - 1; no REGION6 before DCN 3.5.
  const uint64_t trace = rig.params.gpu_address + l.window[uint32_t(DmubWindow::TraceBuffer)].offset;
  CHECK(rig.mmio.peek(rig.at(R::DmcubRegionOffset, 5)) == uint32_t(trace));
  CHECK(rig.mmio.peek(rig.at(R::DmcubRegionTopAddress, 5)) ==
        ((0xFFFFu & rig.map.field(Fd::DmcubRegionTopAddress_DmcubRegionNTopAddress).mask()) | rig.map.field(Fd::DmcubRegionTopAddress_DmcubRegionNEnable).mask()));
  CHECK(rig.mmio.writes_to(rig.at(R::DmcubRegionTopAddress, 6)).empty());
  // Mailboxes, boot options, PSP version.
  CHECK(rig.mmio.peek(rig.at(R::DmcubInboxBaseAddress, 1)) == 0x64000000 && rig.mmio.peek(rig.at(R::DmcubInboxSize, 1)) == 8192);
  CHECK(rig.mmio.peek(rig.at(R::DmcubOutboxBaseAddress, 1)) == 0x64002000 && rig.mmio.peek(rig.at(R::DmcubOutboxSize, 1)) == 8192);
  CHECK(rig.mmio.peek(rig.at(R::DmcubOutboxBaseAddress, 0)) == 0xA0000010 && rig.mmio.peek(rig.at(R::DmcubOutboxSize, 0)) == 0x10000 - 16);
  CHECK(rig.mmio.peek(rig.at(R::DmcubScratch, 14)) == (kDmubOptionZ10Disable | kDmubOptionPowerOptimization));
  CHECK(rig.mmio.peek(rig.at(R::DmcubScratch, 15)) == 0x001100FF);
  // Backdoor: SEC_RESET set, then released with MEM_UNIT_ID 0x20, all before the CNTL enable.
  const uint32_t sec_reset = rig.map.field(Fd::DmcubSecCntl_DmcubSecReset).mask();
  const uint32_t unit_id = rig.map.field(Fd::DmcubSecCntl_DmcubMemUnitId).place(0x20);
  const uint32_t enable = rig.map.field(Fd::DmcubCntl_DmcubEnable).mask() | rig.map.field(Fd::DmcubCntl_DmcubTraceportEn).mask();
  const uint32_t pwait = rig.map.field(Fd::DmcubCntl_DmcubPwaitModeStatus).mask();
  CHECK(rig.mmio.wrote_in_order({W{rig.at(R::DmcubSecCntl), sec_reset}, W{rig.at(R::DmcubRegion3CwOffset, 0), uint32_t(cw0)},
                                 W{rig.at(R::DmcubSecCntl), unit_id}, W{rig.at(R::DmcubRegion3CwOffset, 3), uint32_t(vbios_address)},
                                 W{rig.at(R::DmcubScratch, 14), rig.params.boot_options}, W{rig.at(R::DmcubCntl), enable | pwait},
                                 W{rig.at(R::DmcubCntl2), 0}}));
  CHECK(rig.mmio.violations().empty());
}

void test_start_psp_dcn35_region6() {
  Rig rig(amd_display_identify_by_ip(3, 5, 0, uint16_t(AmdGpuFamily::Gc1150), 1, 0x1900));
  CHECK(rig.dmub.start(rig.params) == DmubStatus::Ok);
  // The PSP loaded: no SEC_CNTL and no CW0/CW1 writes, inst_const not copied.
  CHECK(rig.mmio.writes_to(rig.at(R::DmcubSecCntl)).empty());
  CHECK(rig.mmio.writes_to(rig.at(R::DmcubRegion3CwOffset, 0)).empty());
  CHECK(rig.memory[rig.layout.window[0].offset] == 0xEE);
  // REGION6 for the shared state.
  const uint64_t shared = rig.params.gpu_address + rig.layout.window[uint32_t(DmubWindow::SharedState)].offset;
  CHECK(rig.mmio.peek(rig.at(R::DmcubRegionOffset, 6)) == uint32_t(shared));
  CHECK((rig.mmio.peek(rig.at(R::DmcubRegionTopAddress, 6)) & 0xFFFF) == (rig.layout.shared_state_bytes - 1));
  // DCN 3.5 also waits for hw_power_init_done.
  Rig slow(amd_display_identify_by_ip(3, 5, 0, uint16_t(AmdGpuFamily::Gc1150), 1, 0x1900));
  slow.fake.boot_bits = 0x3;
  CHECK(slow.dmub.start(slow.params) == DmubStatus::Timeout);
  CHECK(!slow.dmub.started() && slow.dmub.boot_status() == 3);
}

void test_start_dcn21_no_cntl2() {
  Rig rig(amd_display_identify_by_family(uint16_t(AmdGpuFamily::Rv), 0x91, 0x1636));
  CHECK(!rig.map.has(R::DmcubCntl2));
  CHECK(rig.dmub.start(rig.params) == DmubStatus::Ok);
  // The soft reset is DMCUB_CNTL.DMCUB_SOFT_RESET: released at the end.
  CHECK((rig.mmio.peek(rig.at(R::DmcubCntl)) & rig.map.field(Fd::DmcubCntl_DmcubSoftReset).mask()) == 0);
}

void test_start_failures() {
  const AmdDisplayIdentity dcn31 = amd_display_identify_by_ip(3, 1, 4, 0, 0, 0);
  {
    Rig rig(dcn31);
    rig.mmio.poke(rig.at(R::CcDcPipeDis), 0);   // DC_DMCUB_ENABLE = 0
    CHECK(rig.dmub.start(rig.params) == DmubStatus::NotSupported);
    CHECK(rig.mmio.writes().empty());
  }
  {
    Rig rig(dcn31);
    rig.fake.boot = false;
    CHECK(rig.dmub.start(rig.params) == DmubStatus::Timeout);
    CHECK(rig.time.total_delay_us() >= 100'000);
    // The firmware that never booted is not left running: DMCUB disabled and held in soft reset.
    CHECK((rig.mmio.peek(rig.at(R::DmcubCntl)) & rig.map.field(Fd::DmcubCntl_DmcubEnable).mask()) == 0);
    CHECK((rig.mmio.peek(rig.at(R::DmcubCntl2)) & rig.map.field(Fd::DmcubCntl2_DmcubSoftReset).mask()) != 0);
    CHECK(!rig.dmub.started());
  }
  {
    // A firmware that never answers STOP_FW is still reset (the soft reset does not depend on it).
    Rig rig(dcn31);
    rig.fake.ack_gpint = false;
    rig.mmio.poke(rig.at(R::DmcubCntl), rig.map.field(Fd::DmcubCntl_DmcubEnable).mask());
    CHECK(rig.dmub.reset() == DmubStatus::Ok);
    CHECK((rig.mmio.peek(rig.at(R::DmcubCntl2)) & rig.map.field(Fd::DmcubCntl2_DmcubSoftReset).mask()) != 0);
    CHECK((rig.mmio.peek(rig.at(R::DmcubCntl)) & rig.map.field(Fd::DmcubCntl_DmcubEnable).mask()) == 0);
    CHECK((rig.mmio.peek(rig.at(R::MmhubbubSoftReset)) & rig.map.field(Fd::MmhubbubSoftReset_DmuifSoftReset).mask()) != 0);
  }
  {
    Rig rig(dcn31);
    DmubStartParams p = rig.params;
    p.memory = p.memory.subview(0, p.memory.size() - 1);
    CHECK(rig.dmub.start(p) == DmubStatus::BadArgument);
    p = rig.params;
    p.gpu_address |= 0x80;
    CHECK(rig.dmub.start(p) == DmubStatus::BadArgument);
    p = rig.params;
    p.vbios = p.vbios.subview(0, 16);
    CHECK(rig.dmub.start(p) == DmubStatus::BadArgument);
    p = rig.params;
    p.psp_loaded = false;
    p.fb_base = p.gpu_address + 0x1000;
    CHECK(rig.dmub.start(p) == DmubStatus::BadArgument);
    p.image = nullptr;
    CHECK(rig.dmub.start(p) == DmubStatus::BadArgument);
    CHECK(rig.mmio.writes().empty());
  }
  {
    // A version without a DMCUB.
    Rig rig(amd_display_identify_by_family(uint16_t(AmdGpuFamily::Nv), 0, 0x731F));
    CHECK(rig.dmub.start(rig.params) == DmubStatus::NotSupported);
  }
}

void test_gpint_and_bounding_box() {
  Rig rig(amd_display_identify_by_ip(4, 1, 0, uint16_t(AmdGpuFamily::Gc1200), 0x50, 0x7550));
  rig.mmio.poke(rig.at(R::DmcubScratch, 7), 0x1234);
  uint32_t response = 0;
  CHECK(rig.dmub.gpint(kDmubGpintGetFwVersion, 0, 1000, &response) == DmubStatus::Ok && response == 0x1234);
  CHECK(rig.mmio.peek(0xDAE0) == (1u << 16));   // DATAIN1 at byte 0xDAE0, status cleared by the firmware
  rig.fake.gpint_log.clear();
  CHECK(rig.dmub.copy_bounding_box(0x0000123456789A00ull) == DmubStatus::Ok);
  CHECK(rig.fake.gpint_log.size() == 5);
  if (rig.fake.gpint_log.size() == 5) {
    CHECK(rig.fake.gpint_log[0] == (1u << 28 | 100u << 16 | 0x9A00));
    CHECK(rig.fake.gpint_log[1] == (1u << 28 | 99u << 16 | 0x5678));
    CHECK(rig.fake.gpint_log[2] == (1u << 28 | 98u << 16 | 0x1234));
    CHECK(rig.fake.gpint_log[3] == (1u << 28 | 97u << 16 | 0x0000));
    CHECK(rig.fake.gpint_log[4] == (1u << 28 | 96u << 16 | 1));
  }
  rig.fake.ack_gpint = false;
  const uint64_t before = rig.time.total_delay_us();
  CHECK(rig.dmub.copy_bounding_box(0x1000) == DmubStatus::Timeout);
  CHECK(rig.time.total_delay_us() - before >= 30'000 && rig.time.total_delay_us() - before < 40'000);   // the first word's 30 ms
  CHECK(rig.dmub.gpint(kDmubGpintGetFwVersion, 0, 500) == DmubStatus::Timeout);
}

void test_ring() {
  Rig rig(amd_display_identify_by_ip(3, 1, 4, 0, 0, 0));
  uint8_t command[64] = {};
  const ConstByteView one(command, 64);
  CHECK(rig.dmub.execute(one) == DmubStatus::NotStarted);
  CHECK(rig.dmub.start(rig.params) == DmubStatus::Ok);
  CHECK(rig.dmub.execute(ConstByteView(command, 63)) == DmubStatus::BadArgument);
  CHECK(rig.dmub.execute(ConstByteView()) == DmubStatus::BadArgument);
  // One command: copied to slot 0, wptr 64, reply read back from the slot.
  const uint32_t header = dmub_command_header(kDmubCmdOutbox1Enable, 0, 4);
  command[0] = uint8_t(header);
  command[3] = uint8_t(header >> 24);
  command[4] = 1;
  rig.fake.reply_marker = 0xCAFEF00D;
  uint8_t reply[64] = {};
  CHECK(rig.dmub.execute(one, ByteView(reply, 64)) == DmubStatus::Ok);
  const uint8_t* ring = rig.memory.data() + rig.layout.window[uint32_t(DmubWindow::Mailbox)].offset;
  CHECK(ring[0] == uint8_t(header) && ring[3] == 4 && ring[4] == 1);
  CHECK(rig.mmio.peek(rig.at(R::DmcubInboxWptr, 1)) == 64);
  CHECK(reply[60] == 0x0D && reply[63] == 0xCA);
  // 127 more commands wrap the ring to 0 (8192 bytes = 128 slots).
  std::vector<uint8_t> many(64 * 126, 0x11);
  CHECK(rig.dmub.execute(ConstByteView(many.data(), many.size())) == DmubStatus::Ok);
  CHECK(rig.mmio.peek(rig.at(R::DmcubInboxWptr, 1)) == 64 * 127);
  CHECK(rig.dmub.execute(ConstByteView(many.data(), 128)) == DmubStatus::Ok);
  CHECK(rig.mmio.peek(rig.at(R::DmcubInboxWptr, 1)) == 64);   // wrapped
  CHECK(ring[0] == 0x11);
  // A firmware that does not consume: timeout, then the ring fills.
  rig.fake.consume = false;
  CHECK(rig.dmub.execute(one, {}, 50) == DmubStatus::Timeout);
  std::vector<uint8_t> big(8192 - 64, 0);   // one slot is pending: only 8192 - 128 bytes fit
  CHECK(rig.dmub.execute(ConstByteView(big.data(), big.size()), {}, 10) == DmubStatus::Full);
  // A hung firmware: rptr beyond the ring.
  rig.fake.consume = true;
  rig.fake.hang = true;
  CHECK(rig.dmub.execute(one, {}, 1000) == DmubStatus::Hung);
  CHECK(rig.dmub.execute(one, {}, 1000) == DmubStatus::Hung);
}

void test_outbox() {
  Rig rig(amd_display_identify_by_ip(3, 1, 4, 0, 0, 0));
  uint8_t out[64 * 4];
  uint32_t count = 99;
  CHECK(rig.dmub.read_outbox1(ByteView(out, sizeof(out)), &count) == DmubStatus::NotStarted && count == 0);
  CHECK(rig.dmub.start(rig.params) == DmubStatus::Ok);
  uint8_t* outbox = rig.memory.data() + rig.layout.window[uint32_t(DmubWindow::Mailbox)].offset + 8192;
  for (int i = 0; i < 6; ++i) outbox[i * 64] = uint8_t(i == 0 ? kDmubOutDpAuxReply : kDmubOutDpHpdNotify);
  CHECK(rig.dmub.read_outbox1(ByteView(out, sizeof(out)), &count) == DmubStatus::Ok && count == 0);
  rig.mmio.poke(rig.at(R::DmcubOutboxWptr, 1), 6 * 64);
  CHECK(rig.dmub.read_outbox1(ByteView(out, sizeof(out)), &count) == DmubStatus::Ok && count == 4);
  CHECK(out[0] == kDmubOutDpAuxReply && out[64] == kDmubOutDpHpdNotify);
  CHECK(rig.mmio.peek(rig.at(R::DmcubOutboxRptr, 1)) == 4 * 64);
  CHECK(rig.dmub.read_outbox1(ByteView(out, sizeof(out)), &count) == DmubStatus::Ok && count == 2);
  CHECK(rig.mmio.peek(rig.at(R::DmcubOutboxRptr, 1)) == 6 * 64);
  rig.mmio.poke(rig.at(R::DmcubOutboxWptr, 1), 8192);   // out of range
  CHECK(rig.dmub.read_outbox1(ByteView(out, sizeof(out)), &count) == DmubStatus::Hung);
  rig.mmio.poke(rig.at(R::DmcubOutboxWptr, 1), 100);    // not a slot boundary
  CHECK(rig.dmub.read_outbox1(ByteView(out, sizeof(out)), &count) == DmubStatus::Hung);
}

void test_hw_lock() {
  DmubHwLock lock;
  lock.otg = 2;
  lock.opp = 3;
  lock.dig = 1;
  lock.lock_cursor = true;
  lock.lock = true;
  CHECK(dmub_inbox0_lock_word(lock) == (1u | 2u << 10 | 3u << 13 | 1u << 16 | 1u << 20 | 1u << 23));
  lock.lock = false;
  lock.should_release = true;
  lock.client = DmubLockClient::Replay;
  CHECK(dmub_inbox0_lock_word(lock) == (1u | 0u << 8 | 2u << 10 | 3u << 13 | 1u << 16 | 1u << 20 | 1u << 24));   // client 4 is 2 bits wide: 0
  uint8_t command[64];
  dmub_build_hw_lock_command(lock, ByteView(command, 64));
  CHECK(command[0] == 69 && command[3] == 12 && command[4] == 4 && command[8] == 2 && command[9] == 3 && command[10] == 1);
  CHECK(command[12] == 2 && command[13] == 0 && command[14] == 1);

  // Ring path (no inbox0_lock_split).
  {
    Rig rig(amd_display_identify_by_ip(3, 1, 4, 0, 0, 0));
    CHECK(rig.dmub.start(rig.params) == DmubStatus::Ok);
    CHECK(rig.dmub.hw_lock(lock) == DmubStatus::Ok);
    const uint8_t* ring = rig.memory.data() + rig.layout.window[uint32_t(DmubWindow::Mailbox)].offset;
    CHECK(ring[0] == 69 && ring[14] == 1);
    CHECK(rig.fake.inbox0_words.empty());
  }
  // Inbox0 path: SCRATCH17 cleared, the word written, the ack polled.
  {
    FakeDmubFileSpec spec;
    spec.feature_bits = kDmubFeatureInbox0LockSupport | kDmubFeatureInbox0LockSplit;
    Rig rig(amd_display_identify_by_ip(3, 5, 0, 0, 0, 0), spec);
    CHECK(rig.dmub.hw_lock(lock) == DmubStatus::NotStarted);
    CHECK(rig.dmub.start(rig.params) == DmubStatus::Ok);
    CHECK(rig.dmub.hw_lock(lock) == DmubStatus::Ok);
    CHECK(rig.fake.inbox0_words.size() == 1 && rig.fake.inbox0_words[0] == dmub_inbox0_lock_word(lock));
    CHECK(rig.mmio.wrote_in_order({W{rig.at(R::DmcubScratch, 17), 0}, W{rig.at(R::DmcubInboxWptr, 0), dmub_inbox0_lock_word(lock)}}));
    rig.fake.ack_lock = false;
    rig.mmio.poke(rig.at(R::DmcubScratch, 17), 0);
    const uint64_t before = rig.time.total_delay_us();
    CHECK(rig.dmub.hw_lock(lock) == DmubStatus::Timeout);
    CHECK(rig.time.total_delay_us() - before >= 500'000);
  }
}

void test_prove_and_dataout() {
  Rig rig(amd_display_identify_by_ip(3, 1, 4, 0, 0, 0));
  uint32_t version = 0;
  CHECK(rig.dmub.prove(&version) == DmubStatus::NotStarted);   // the GPINT answers, the ring is not started
  CHECK(rig.dmub.start(rig.params) == DmubStatus::Ok);
  rig.mmio.poke(rig.at(R::DmcubScratch, 7), 0x04003B00);
  CHECK(rig.dmub.prove(&version) == DmubStatus::Ok && version == 0x04003B00);
  CHECK(rig.mmio.peek(rig.at(R::DmcubInboxWptr, 1)) == 64);
  rig.fake.ack_gpint = false;
  CHECK(rig.dmub.prove(&version) == DmubStatus::Timeout);
  // DATAOUT: read, then the clear sequence.
  const uint64_t dataout = rig.at(R::DmcubGpintDataout);
  rig.mmio.poke(dataout, 0x55AA);
  rig.mmio.poke(rig.at(R::DmcubInterruptEnable), rig.map.field(Fd::DmcubInterruptEnable_DmcubGpintIhIntEn).mask());
  rig.mmio.clear_log();
  uint32_t value = 0;
  CHECK(rig.dmub.read_gpint_dataout(&value) == DmubStatus::Ok && value == 0x55AA);
  const uint64_t enable = rig.at(R::DmcubInterruptEnable);
  const uint64_t ack = rig.at(R::DmcubInterruptAck);
  const uint32_t en = rig.map.field(Fd::DmcubInterruptEnable_DmcubGpintIhIntEn).mask();
  const uint32_t ackbit = rig.map.field(Fd::DmcubInterruptAck_DmcubGpintIhIntAck).mask();
  CHECK(rig.mmio.wrote_exactly({W{enable, 0}, W{dataout, 0}, W{ack, ackbit}, W{ack, 0}, W{enable, en}}));
}

void test_threads() {
  Rig rig(amd_display_identify_by_ip(3, 1, 4, 0, 0, 0));
  CHECK(rig.dmub.start(rig.params) == DmubStatus::Ok);
  std::vector<std::thread> threads;
  std::atomic<int> ok{0};
  for (int t = 0; t < 4; ++t) {
    threads.emplace_back([&rig, &ok, t] {
      uint8_t command[64];
      memset(command, t, sizeof(command));
      for (int i = 0; i < 200; ++i) {
        if (rig.dmub.execute(ConstByteView(command, 64)) == DmubStatus::Ok) ok++;
      }
    });
  }
  for (std::thread& thread : threads) thread.join();
  CHECK(ok.load() == 800);
  CHECK(rig.mmio.peek(rig.at(R::DmcubInboxWptr, 1)) == (800u * 64) % 8192);
}

}  // namespace

int main() {
  test_parse_layouts();
  test_parse_failures();
  test_layout();
  test_start_backdoor_dcn31();
  test_start_psp_dcn35_region6();
  test_start_dcn21_no_cntl2();
  test_start_failures();
  test_gpint_and_bounding_box();
  test_ring();
  test_outbox();
  test_hw_lock();
  test_prove_and_dataout();
  test_threads();
  if (g_failed != 0) {
    printf("AmdDisplayDmubTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdDisplayDmubTest: all passed\n");
  return 0;
}
