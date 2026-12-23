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

// Identification and the generated tables of the Gen4Gen5 unit (docs/Hardware/Intel/Gen4Gen5.md sections 1 and 4, and the Commands
// and Formats companions): the PCI table and its host bridges, the feature table, BAR 0 layout and size check, the MSAC decode, MSI only
// on Ironlake, the engines, the IntelMemDevice handed to the MemoryAndSubmission library, the command field tables (per generation,
// header and length agree), the format table, and the field packer's failure paths.
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Commands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Device.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Formats.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Pack.hpp"

using namespace hardware::intel_gen4;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

void test_pci_table() {
  CHECK(kDeviceCount == 15);
  uint32_t per_group[5] = {};
  for (const DeviceRow& row : kDeviceTable) {
    ++per_group[static_cast<uint32_t>(row.group)];
    CHECK(find_device(row.device) == &row);
    CHECK(host_bridge_matches(row, row.host_bridges[0]));
    CHECK(!host_bridge_matches(row, 0));
    CHECK(!host_bridge_matches(row, 0xFFFF));
    CHECK(!host_bridge_matches(row, row.device));
    CHECK(row.generation == (is_gen4(row.group) ? 400 : is_g4x(row.group) ? 450 : 500));
  }
  CHECK(per_group[0] == 4 && per_group[1] == 2 && per_group[2] == 6 && per_group[3] == 1 && per_group[4] == 2);
  CHECK(find_device(0x2A02)->group == Group::I965GM && find_device(0x2A02)->mobile);
  CHECK(find_device(0x2A42)->group == Group::GM45);
  CHECK(find_device(0x0046)->mobile && !find_device(0x0042)->mobile);
  CHECK(host_bridge_matches(*find_device(0x0046), 0x006A));
  CHECK(host_bridge_matches(*find_device(0x0042), 0x0069));
  // Neighbours that are not in the table: the 965 host bridges, a Sandy Bridge ID, an i915 ID.
  CHECK(find_device(0x2970) == nullptr);
  CHECK(find_device(0x0102) == nullptr);
  CHECK(find_device(0x2582) == nullptr);
  CHECK(find_device(0xFFFF) == nullptr);
}

void test_features() {
  const Features g965 = features(Group::I965G, false);
  CHECK(!g965.video_ring && g965.physical_status_page && g965.reset_disturbs_display && !g965.pln && g965.urb_rows == 256);
  const Features g45 = features(Group::G45, false);
  CHECK(g45.video_ring && !g45.physical_status_page && !g45.reset_disturbs_display && g45.pln && g45.urb_rows == 384);
  const Features ilk = features(Group::Ironlake, false);
  CHECK(ilk.video_ring && ilk.urb_rows == 1024 && ilk.hiz_in_hardware && !ilk.drps);
  CHECK(features(Group::Ironlake, true).drps);
  CHECK(!features(Group::GM45, true).drps);
  CHECK(ilk.max_wm_threads == 72 && g45.max_wm_threads == 50 && g965.max_wm_threads == 32);
  CHECK(gen_index(Group::I965GM) == GenIndex::Gen4 && gen_index(Group::GM45) == GenIndex::G4x && gen_index(Group::Ironlake) == GenIndex::Ironlake);
  CHECK(uses_msi(Group::Ironlake) && !uses_msi(Group::I965GM) && !uses_msi(Group::GM45) && !uses_msi(Group::G45));
  uint32_t base = 1;
  CHECK(engine_base(Group::I965G, Engine::Render, &base) && base == 0x2000);
  CHECK(!engine_base(Group::I965GM, Engine::Video, &base));
  CHECK(engine_base(Group::G45, Engine::Video, &base) && base == 0x4000);
}

void test_mem_device() {
  using hardware::intel_mem::Platform;
  CHECK(mem_device(*find_device(0x29A2), 0, false).platform == Platform::I965G);
  CHECK(mem_device(*find_device(0x2A02), 0, false).platform == Platform::I965GM);
  CHECK(mem_device(*find_device(0x2A02), 0, false).mobile);
  CHECK(mem_device(*find_device(0x2E22), 0, false).platform == Platform::G4x);
  CHECK(mem_device(*find_device(0x2A42), 0, false).platform == Platform::G4x);
  CHECK(mem_device(*find_device(0x2A42), 0, false).mobile);
  const auto ilk = mem_device(*find_device(0x0046), 2, true);
  CHECK(ilk.platform == Platform::Ironlake && ilk.mobile && ilk.vtd_active && ilk.revision == 2);
  CHECK(!mem_device(*find_device(0x0042), 0, false).mobile);
}

void test_bars() {
  const Bar0Layout a = bar0_layout(Group::I965GM);
  CHECK(a.register_bytes == 512 * 1024 && a.gtt_offset == 512 * 1024 && a.expected_bytes == 1024 * 1024);
  const Bar0Layout b = bar0_layout(Group::Ironlake);
  CHECK(b.register_bytes == 2u << 20 && b.gtt_offset == 2u << 20 && b.expected_bytes == 4u << 20);
  CHECK(bar0_size_usable(Group::I965G, 1u << 20, 512 * 1024));
  CHECK(!bar0_size_usable(Group::I965G, 1u << 20, 512 * 1024 + 4));
  CHECK(!bar0_size_usable(Group::I965G, 512 * 1024, 4));
  CHECK(bar0_size_usable(Group::G45, 4u << 20, 2u << 20));
  CHECK(!bar0_size_usable(Group::G45, 3u << 20, 1u << 20));     // not a power of two
  CHECK(!bar0_size_usable(Group::G45, 0, 0));
  CHECK(!bar0_size_usable(Group::G45, 2u << 20, 4));             // the GTT would lie outside

  uint64_t bytes = 0;
  CHECK(aperture_from_msac(0x00, &bytes) && bytes == 128ull << 20);
  CHECK(aperture_from_msac(0x02, &bytes) && bytes == 256ull << 20);
  CHECK(aperture_from_msac(0x06, &bytes) && bytes == 512ull << 20);
  CHECK(aperture_from_msac(0xF9, &bytes) && bytes == 128ull << 20);   // other bits ignored
  bytes = 7;
  CHECK(!aperture_from_msac(0x04, &bytes) && bytes == 7);              // 2 is illegal
}

void test_command_tables() {
  // Header dword and length agree with the summary table on every generation the command exists in.
  for (uint32_t g = 0; g < 3; ++g) {
    CHECK(cmd::PipeControl::kHeader[g] == 0x7A000002);
    CHECK(cmd::PipeControl::kDwords[g] == 4);
    CHECK((cmd::UrbFence::kHeader[g] & 0xFFu) + 2 == cmd::UrbFence::kDwords[g]);
    CHECK((cmd::ConstantBuffer::kHeader[g] & 0xFFu) + 2 == cmd::ConstantBuffer::kDwords[g]);
  }
  CHECK(cmd::StateBaseAddress::kDwords[0] == 6 && cmd::StateBaseAddress::kDwords[1] == 6 && cmd::StateBaseAddress::kDwords[2] == 8);
  CHECK(!cmd::StateHierDepthBuffer3d::kPresent[0] && !cmd::StateHierDepthBuffer3d::kPresent[1] && cmd::StateHierDepthBuffer3d::kPresent[2]);
  // Fields that exist only on Ironlake read as absent on the others.
  CHECK(!field_present(cmd::PipeControl::kDepthCacheFlushInhibit, GenIndex::Gen4));
  CHECK(field_present(cmd::PipeControl::kDepthCacheFlushInhibit, GenIndex::Ironlake));
  CHECK(field_present(cmd::PipeControl::kInstructionCacheInvalidateEnable, GenIndex::Gen4));
}

void test_format_table() {
  CHECK(kFormatCount == 169);
  uint16_t last = 0;
  bool ordered = true;
  for (const FormatRow& f : kFormatTable) {
    ordered &= f.code >= last;
    last = f.code;
    CHECK(f.sample <= 3 && f.filter <= 3 && f.render_target <= 3 && f.vertex <= 3);
  }
  CHECK(ordered);
  CHECK(format::kB8g8r8a8Unorm == 0x0C0 && format::kR8g8b8a8Unorm == 0x0C7);
  bool found = false;
  for (const FormatRow& f : kFormatTable)
    if (f.code == format::kB8g8r8a8Unorm) found = f.sample == 1 && f.render_target == 1 && f.blend == 1;
  CHECK(found);
}

void test_packer() {
  uint32_t d[4] = {};
  Packer p(ArrayView<uint32_t>(d), GenIndex::G4x);
  p.raw(0, 0x7A000002).flag(cmd::PipeControl::kInstructionCacheInvalidateEnable, true).set(cmd::PipeControl::kImmediateData, 0x1122334455667788ull);
  CHECK(p.ok());
  CHECK(d[0] == (0x7A000002u | (1u << 11)) && d[2] == 0x55667788u && d[3] == 0x11223344u);
  CHECK(unpack(ArrayView<const uint32_t>(d), GenIndex::G4x, cmd::PipeControl::kImmediateData) == 0x1122334455667788ull);

  // A field absent in this generation accepts only 0.
  Packer q(ArrayView<uint32_t>(d), GenIndex::Gen4);
  q.set(cmd::PipeControl::kDepthCacheFlushInhibit, 0);
  CHECK(q.ok());
  q.set(cmd::PipeControl::kDepthCacheFlushInhibit, 1);
  CHECK(!q.ok());
  // A value wider than its field.
  Packer r(ArrayView<uint32_t>(d), GenIndex::Gen4);
  r.set(cmd::PipeControl::kPostSyncOperation, 4);
  CHECK(!r.ok());
  // A misaligned address.
  Packer s(ArrayView<uint32_t>(d), GenIndex::Gen4);
  s.address(cmd::PipeControl::kAddress, 0x1004);
  CHECK(!s.ok());
  // A signed field out of range.
  Packer t(ArrayView<uint32_t>(d), GenIndex::Gen4);
  t.set_signed(cmd::UrbFence::kVsFence, -1);   // 10-bit field: -1 fits as two's complement
  CHECK(t.ok());
  t.set_signed(cmd::UrbFence::kVsFence, 600);
  CHECK(!t.ok());
  // A view too short for the field's dword.
  uint32_t one[1] = {};
  Packer u(ArrayView<uint32_t>(one), GenIndex::Gen4);
  u.set(cmd::PipeControl::kImmediateData, 1);
  CHECK(!u.ok());
}

}  // namespace

int main() {
  test_pci_table();
  test_features();
  test_mem_device();
  test_bars();
  test_command_tables();
  test_format_table();
  test_packer();
  if (g_failed) {
    printf("IntelGen4DeviceTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen4DeviceTest: all passed\n");
  return 0;
}
