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

// The generated firmware layouts (AgxFirmwareLayouts.hpp from Agx.Firmware.md 1 to 10) and the checked structure view (AgxFirmwareStruct.hpp):
// sizes and offsets copied by hand from the document's tables, the consistency of the layouts with the non-offset differences of Agx.md
// 8.1, and every failure the view must report instead of writing.
#include <stdio.h>
#include <string.h>
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxChannel.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxFirmwareStruct.hpp"

using namespace hardware;
using namespace hardware::agx;
namespace F = hardware::agx::fw;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr F::Combination kAll[] = {F::Combination::G13_V12_3, F::Combination::G14_V12_4, F::Combination::G13_V13_5, F::Combination::G14_V13_5,
                                   F::Combination::G14X_V13_5};
constexpr FirmwareLayout kLayouts[] = {{GpuLayout::G13, FirmwareVersion::V12_3}, {GpuLayout::G14, FirmwareVersion::V12_4},
                                       {GpuLayout::G13, FirmwareVersion::V13_5}, {GpuLayout::G14, FirmwareVersion::V13_5},
                                       {GpuLayout::G14X, FirmwareVersion::V13_5}};

void test_document_values() {
  // Sizes per combination as the document gives them.
  const uint32_t notifier_state[] = {0x94, 0xac, 0x9c, 0x9c, 0x9c};
  const uint32_t notifier[] = {0xa8, 0xc0, 0xb0, 0xb0, 0xb0};
  const uint32_t timestamp[] = {0x34, 0x34, 0x3c, 0x3c, 0x3c};
  const uint32_t initdata[] = {0xb4, 0xb4, 0xbc, 0xbc, 0xbc};
  for (uint32_t c = 0; c < 5; ++c) {
    CHECK(F::event::NotifierState::kLayout.size[c] == notifier_state[c]);
    CHECK(F::event::Notifier::kLayout.size[c] == notifier[c]);
    CHECK(F::microseq::Timestamp::kLayout.size[c] == timestamp[c]);
    CHECK(F::initdata::InitData::kLayout.size[c] == initdata[c]);
    // Notifier's state field covers the NotifierState of the combination.
    CHECK(F::event::Notifier::state.extent[c] == notifier_state[c]);
  }
  CHECK(F::event::LinkedListHead::kLayout.size[0] == 0x10);
  CHECK(F::job::RegisterArray::kLayout.size[4] == 0x710 && F::job::RegisterArray::count.at(F::Combination::G13_V12_3) == 0x708);
  // Fields that exist only in some combinations.
  CHECK(!F::event::NotifierState::unk_98_g14_0.present(F::Combination::G13_V12_3));
  CHECK(F::event::NotifierState::unk_98_g14_0.present(F::Combination::G14_V12_4));
  CHECK(F::event::NotifierState::unk_98_g14_0.at(F::Combination::G14_V12_4) == 0x80);
  CHECK(F::event::NotifierState::in_list.at(F::Combination::G14_V12_4) == 0x94);
  CHECK(F::microseq::Timestamp::unk_ts.at(F::Combination::G13_V13_5) == 0x2c && !F::microseq::Timestamp::unk_ts.present(F::Combination::G14_V12_4));
  CHECK(F::initdata::InitData::ver_info.elements(F::Combination::G14X_V13_5) == 4 && F::initdata::InitData::ver_info.element == 2);
  CHECK(F::initdata::HwDataB::chip_id.at(F::Combination::G13_V12_3) == 0x450 && F::initdata::HwDataB::chip_id.at(F::Combination::G14X_V13_5) == 0x968);
  CHECK(F::initdata::Globals::fault_control.at(F::Combination::G14X_V13_5) == 0x15820);
  // Arrays whose length is a named constant take it from the extent.
  CHECK(F::microseq::Attachments::list.elements(F::Combination::G13_V12_3) == 16);
  CHECK(F::initdata::HwDataA::unk_coef_a1.elements(F::Combination::G13_V13_5) == 64);
  CHECK(F::initdata::HwDataA::unk_coef_a1.elements(F::Combination::G14X_V13_5) == 128);
  // Two exclusive entries of one name (the two RunWorkQueue paddings) make one field.
  CHECK(F::channels::RunWorkQueueMsg::reserved_pad.bytes(F::Combination::G14_V13_5) == 0x2b);
  CHECK(F::channels::RunWorkQueueMsg::reserved_pad.bytes(F::Combination::G14X_V13_5) == 0x1b);
}

void test_section_8_1_agrees() {
  for (uint32_t c = 0; c < 5; ++c) {
    const FirmwareLayout layout = kLayouts[c];
    CHECK(combination_of(layout) == kAll[c]);
    CHECK(F::channels::RunWorkQueueMsg::kLayout.size[c] == run_work_queue_message_bytes(layout));
    CHECK(F::initdata::HwDataB::io_mappings.elements(kAll[c]) == io_mapping_entries(layout));
    // "the first word is the RuntimePointers size minus 0x20" (13.5)
    if (c >= 2) CHECK(F::initdata::RuntimePointers::kLayout.size[c] - 0x20 == (c == 4 ? 0xb390u : 0x6ba0u));
  }
  CHECK(F::channels::ChannelState::kLayout.size[0] == channel::kStateBytes);
  CHECK(F::channels::ChannelState::write_ptr.at(F::Combination::G13_V12_3) == channel::kStateWrite);
  CHECK(F::channels::FwCtlChannelState::kLayout.size[0] == channel::kFwCtlStateBytes);
  CHECK(F::channels::FwCtlChannelState::write_ptr.at(F::Combination::G13_V12_3) == channel::kFwCtlStateWrite);
  CHECK(F::channels::FwCtlMsg::kLayout.size[0] == channel::kFwCtlMessageBytes);
  CHECK(F::fragment::RunFragment::kLayout.size[0] != 0 && F::compute::RunCompute::kLayout.size[4] != 0);
  CHECK(F::kStructureCount == 85);
}

void test_view() {
  uint8_t bytes[0x200];
  memset(bytes, 0, sizeof(bytes));
  const ByteView memory(bytes, sizeof(bytes));
  {
    AgxFwView v = AgxFwView::of<F::initdata::InitData>(memory, F::Combination::G13_V13_5);
    CHECK(v.ok() && v.bytes().size() == 0xbc);
    v.set(F::initdata::InitData::uat_page_size, 0x4000);
    v.set(F::initdata::InitData::uat_page_bits, 14);
    v.set_element(F::initdata::InitData::ver_info, 3, 0xb0);
    v.set(F::initdata::InitData::globals, 0xffffffa000123480ull);
    CHECK(v.ok());
    CHECK(bytes[0x30] == 0x00 && bytes[0x31] == 0x40 && bytes[0x32] == 14 && bytes[6] == 0xb0 && bytes[7] == 0);
    uint64_t globals;
    memcpy(&globals, bytes + 0x20, 8);
    CHECK(globals == 0xffffffa000123480ull && v.get(F::initdata::InitData::globals) == globals);
    CHECK(v.offset_of(F::initdata::InitData::host_mapped_fw_allocations) == 0xa8);
    // A nested structure.
    AgxFwView level = v.sub<F::initdata::UatLevelInfo>(F::initdata::InitData::uat_level_info, 2);
    level.set(F::initdata::UatLevelInfo::index_shift, 14);
    CHECK(level.ok() && bytes[0x34 + 2 * 0x20 + 3] == 14);
    v.absorb(level);
    CHECK(v.ok());
  }
  {
    // A field that does not exist in this combination: nothing is written, the view fails.
    memset(bytes, 0, sizeof(bytes));
    AgxFwView v = AgxFwView::of<F::initdata::InitData>(memory, F::Combination::G13_V12_3);
    CHECK(!v.has(F::initdata::InitData::ver_info));
    v.set_element(F::initdata::InitData::ver_info, 0, 1);
    CHECK(!v.ok());
    for (uint8_t b : bytes) CHECK(b == 0);
    v.set(F::initdata::InitData::uat_page_bits, 14);   // sticky: later writes are dropped as well
    CHECK(bytes[0x2a] == 0);
  }
  struct Case {
    const char* what;
    void (*run)(AgxFwView&);
  };
  const Case cases[] = {
      {"too wide", [](AgxFwView& v) { v.set(F::initdata::InitData::uat_page_bits, 0x100); }},
      {"index past the array", [](AgxFwView& v) { v.set_element(F::initdata::InitData::ver_info, 4, 1); }},
      {"scalar access to a structure", [](AgxFwView& v) { v.set(F::initdata::InitData::uat_level_info, 1); }},
      {"structure past the array", [](AgxFwView& v) { (void)v.sub<F::initdata::UatLevelInfo>(F::initdata::InitData::uat_level_info, 3); }},
      {"structure of a scalar", [](AgxFwView& v) { (void)v.sub<F::initdata::UatLevelInfo>(F::initdata::InitData::unk_8); }},
      {"signed out of range", [](AgxFwView& v) { v.set_signed(F::initdata::InitData::uat_page_bits, -129); }},
      {"atomic of the wrong width", [](AgxFwView& v) { v.store64(F::initdata::InitData::unk_8, 1); }},
      {"bytes past the field", [](AgxFwView& v) {
         uint8_t big[0x20] = {};
         v.set_bytes(F::initdata::InitData::unk_8, ConstByteView(big, sizeof(big)));
       }},
  };
  for (const Case& test : cases) {
    memset(bytes, 0, sizeof(bytes));
    AgxFwView v = AgxFwView::of<F::initdata::InitData>(memory, F::Combination::G13_V13_5);
    test.run(v);
    if (v.ok()) printf("case not refused: %s\n", test.what);
    CHECK(!v.ok());
    for (uint8_t b : bytes) CHECK(b == 0);
  }
  {
    // Signed and two's-complement values.
    memset(bytes, 0, sizeof(bytes));
    AgxFwView v = AgxFwView::of<F::initdata::HwDataShared1>(memory, F::Combination::G13_V13_5);
    v.set_integer(F::initdata::HwDataShared1::table, -2, 1);
    v.set_integer(F::initdata::HwDataShared1::unk_a4, 0xFFFFFFFFll);
    CHECK(v.ok() && bytes[4] == 0xFE && bytes[7] == 0xFF && bytes[0xa0] == 0xFF && bytes[0xa3] == 0xFF);
    v.set_integer(F::initdata::HwDataShared1::unk_a4, 0x100000000ll);
    CHECK(!v.ok());
  }
  {
    // Atomic accessors on an aligned field.
    memset(bytes, 0, sizeof(bytes));
    AgxFwView v = AgxFwView::of<F::initdata::FwStatusFlags>(memory, F::Combination::G13_V13_5);
    v.store32(F::initdata::FwStatusFlags::halted, 1);
    v.store64(F::initdata::FwStatusFlags::halt_count, 0x1122334455667788ull);
    CHECK(v.ok() && v.load32(F::initdata::FwStatusFlags::halted) == 1 && bytes[0x10] == 1 && v.load64(F::initdata::FwStatusFlags::halt_count) == 0x1122334455667788ull);
    // Misaligned memory: refused instead of a torn access.
    AgxFwView odd = AgxFwView::of<F::initdata::FwStatusFlags>(memory.subview(1), F::Combination::G13_V13_5);
    odd.store32(F::initdata::FwStatusFlags::halted, 1);
    CHECK(!odd.ok());
  }
  {
    // Memory smaller than the structure.
    AgxFwView v = AgxFwView::of<F::initdata::InitData>(memory.first(0xb0), F::Combination::G13_V13_5);
    CHECK(!v.ok());
    v.set(F::initdata::InitData::unk_8, 1);
    CHECK(!v.ok());
  }
}

}  // namespace

int main() {
  test_document_values();
  test_section_8_1_agrees();
  test_view();
  if (g_failed) {
    printf("AgxLayoutTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AgxLayoutTest: all passed\n");
  return 0;
}
