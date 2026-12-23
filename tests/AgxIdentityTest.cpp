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

// AGX identification (Agx.md 1.2) against a register model of the `sgx` block, the firmware layout selection and its per-layout values
// (8.1), and the fault registers (5.2).
#include <stdio.h>
#include <string.h>
#include "RegisterModel.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxIdentity.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxRegisters.hpp"

using namespace hardware::agx;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

struct Sgx {
  RegisterModel model{"sgx", reg::kSgxBytes, nullptr, true};
  Sgx() {
    for (uint64_t offset : {reg::kIdVersion, reg::kIdUnk08, reg::kIdCounts1, reg::kIdCounts2, reg::kIdUnk18, reg::kIdClusters}) model.define(offset).read_only();
    for (uint64_t offset : reg::kCoreMaskG13) model.define(offset).read_only();
    for (uint64_t offset : reg::kCoreMaskG14X) model.define(offset).read_only();
    model.define(reg::kFaultInfo).width(8).read_only();
    model.define(reg::kFaultInfoG14X).width(8).read_only();
    model.define(reg::kFaultAddrG14X).width(8).read_only();
  }
  void version(uint32_t generation, uint32_t variant, uint32_t revision) { model.poke(reg::kIdVersion, (generation << 24) | (variant << 16) | (revision << 8) | 0x5A); }
  // G13 / G14 layout.
  void counts(uint32_t clusters, uint32_t cores, uint32_t gps) {
    model.poke(reg::kIdClusters, clusters << 12);
    model.poke(reg::kIdCounts1, cores);
    model.poke(reg::kIdCounts2, gps << 16);
  }
  void counts_g14x(uint32_t dies, uint32_t clusters_per_die, uint32_t cores, uint32_t gps) {
    model.poke(reg::kIdCounts1, (dies << 16) | (clusters_per_die << 8) | cores);
    model.poke(reg::kIdCounts2, gps << 16);
  }
  void masks(uint64_t bits) {
    model.poke(reg::kCoreMaskG13[0], static_cast<uint32_t>(bits));
    model.poke(reg::kCoreMaskG13[1], static_cast<uint32_t>(bits >> 32));
  }
  void masks_g14x(uint32_t a, uint32_t b, uint32_t c) {
    model.poke(reg::kCoreMaskG14X[0], a);
    model.poke(reg::kCoreMaskG14X[1], b);
    model.poke(reg::kCoreMaskG14X[2], c);
  }
};

void test_t8103() {
  Sgx sgx;
  sgx.version(4, 2, 0x11);
  sgx.counts(1, 8, 4);
  sgx.masks(0xFE);   // one core fused off
  sgx.model.poke(reg::kIdUnk08, 0x1234);
  GpuIdentity id;
  CHECK(read_identity(sgx.model, Soc::T8103, &id) == Status::Ok);
  CHECK(id.generation == 13 && !id.g14x && id.variant == 'G' && id.revision_code == 0x11 && id.firmware_revision == 4);
  CHECK(id.dies == 1 && id.clusters == 1 && id.cores_per_cluster == 8 && id.gps_per_cluster == 4 && id.frags_per_cluster == 8);
  CHECK(id.core_masks[0] == 0xFE && id.core_masks[1] == 0 && id.id_unk08 == 0x1234);
  CHECK(sgx.model.violations().empty() && sgx.model.writes().empty());   // the block is only read

  // The compatible said T8103 but the registers describe another chip.
  sgx.version(5, 2, 0x11);
  CHECK(read_identity(sgx.model, Soc::T8103, &id) == Status::Io);
  sgx.version(4, 3, 0x11);
  CHECK(read_identity(sgx.model, Soc::T8103, &id) == Status::Io);
  sgx.version(4, 2, 0x11);
  sgx.counts(2, 8, 4);
  sgx.masks(0xFFFF);
  CHECK(read_identity(sgx.model, Soc::T8103, &id) == Status::Io);   // more clusters than the chip has
  sgx.counts(1, 9, 4);
  sgx.masks(0x1FF);
  CHECK(read_identity(sgx.model, Soc::T8103, &id) == Status::Io);   // more cores
  sgx.counts(1, 8, 5);
  sgx.masks(0xFF);
  CHECK(read_identity(sgx.model, Soc::T8103, &id) == Status::Io);   // more GPs
  sgx.counts(0, 8, 4);
  sgx.masks(0);
  CHECK(read_identity(sgx.model, Soc::T8103, &id) == Status::Io);   // no cluster at all
}

void test_codes() {
  Sgx sgx;
  sgx.counts(1, 8, 4);
  sgx.masks(0xFF);
  GpuIdentity id;
  // Every revision code: the six known ones and their firmware numbers, others refused.
  const struct { uint32_t code, firmware; } kRevisions[] = {{0x00, 1}, {0x01, 2}, {0x10, 3}, {0x11, 4}, {0x20, 5}, {0x21, 6}};
  for (const auto& r : kRevisions) {
    sgx.version(4, 2, r.code);
    CHECK(read_identity(sgx.model, Soc::T8103, &id) == Status::Ok && id.firmware_revision == r.firmware && id.revision_code == r.code);
  }
  for (uint32_t code : {0x02u, 0x12u, 0x22u, 0x30u, 0xFFu}) {
    sgx.version(4, 2, code);
    CHECK(read_identity(sgx.model, Soc::T8103, &id) == Status::NoDevice);
  }
  for (uint32_t code = 0; code < 256; ++code) {
    const bool known = code == 0 || code == 1 || code == 0x10 || code == 0x11 || code == 0x20 || code == 0x21;
    CHECK((firmware_revision_of(code, false) != 0) == known);
  }
  CHECK(firmware_revision_of(0x11, true) == 3 && firmware_revision_of(0x10, true) == 3);
  // Generations and variants outside the table.
  for (uint32_t generation : {0u, 3u, 7u, 0xFFu}) {
    sgx.version(generation, 2, 0x11);
    CHECK(read_identity(sgx.model, Soc::T8103, &id) == Status::NoDevice);
  }
  for (uint32_t variant : {0u, 5u, 0xFFu}) {
    sgx.version(4, variant, 0x11);
    CHECK(read_identity(sgx.model, Soc::T8103, &id) == Status::NoDevice);
  }
  sgx.version(4, 1, 0x11);   // 'P': a variant no chip of the table has
  CHECK(read_identity(sgx.model, Soc::T8103, &id) == Status::Io);
}

void test_masks() {
  Sgx sgx;
  GpuIdentity id;
  // T6001 (M1 Max): four clusters of eight, the masks packed one after another.
  sgx.version(4, 4, 0x21);
  sgx.counts(4, 8, 4);
  sgx.masks(0xFF7FFEFFull);   // cluster 0 0xFF, 1 0xFE, 2 0x7F, 3 0xFF
  CHECK(read_identity(sgx.model, Soc::T6001, &id) == Status::Ok);
  CHECK(id.variant == 'C' && id.clusters == 4 && id.core_masks[0] == 0xFF && id.core_masks[1] == 0xFE && id.core_masks[2] == 0x7F && id.core_masks[3] == 0xFF);
  // Leftover bits after the last cluster: EIO.
  sgx.masks(0x1FF7FFEFFull);
  CHECK(read_identity(sgx.model, Soc::T6001, &id) == Status::Io);
  // T6002 (M1 Ultra): eight clusters of eight fill both words; variant code 4 with more than four clusters is D.
  sgx.counts(8, 8, 4);
  sgx.masks(0xFFFFFFFFFFFFFFFFull);
  CHECK(read_identity(sgx.model, Soc::T6002, &id) == Status::Ok && id.variant == 'D' && id.dies == 2 && id.core_masks[7] == 0xFF);
  CHECK(read_identity(sgx.model, Soc::T6001, &id) == Status::Io);   // a Max table cannot hold an Ultra
  // More cores than the words hold, or more than 32 per cluster: ENODEV.
  sgx.counts(8, 9, 4);
  CHECK(read_identity(sgx.model, Soc::T6002, &id) == Status::NoDevice);
  sgx.counts(1, 33, 4);
  CHECK(read_identity(sgx.model, Soc::T6002, &id) == Status::NoDevice);
  sgx.counts(65, 1, 4);
  CHECK(read_identity(sgx.model, Soc::T6002, &id) == Status::NoDevice);
}

void test_g14x() {
  Sgx sgx;
  GpuIdentity id;
  // T6022 (M2 Ultra): two dies of four clusters of ten cores, 80 bits of mask over three words.
  sgx.version(6, 4, 0x11);
  sgx.counts_g14x(2, 4, 10, 4);
  sgx.masks_g14x(0xFFFFFFFF, 0xFFFFFFFF, 0xFFFF);
  CHECK(read_identity(sgx.model, Soc::T6022, &id) == Status::Ok);
  CHECK(id.g14x && id.generation == 14 && id.variant == 'D' && id.dies == 2 && id.clusters == 8 && id.cores_per_cluster == 10);
  CHECK(id.firmware_revision == 3);   // B1 reported as B0
  for (uint32_t c = 0; c < 8; ++c) CHECK(id.core_masks[c] == 0x3FF);
  sgx.masks_g14x(0xFFFFFFFF, 0xFFFFFFFF, 0x1FFFF);
  CHECK(read_identity(sgx.model, Soc::T6022, &id) == Status::Io);   // bit 80 is past the last cluster
  // Cluster 3 starts at bit 30: its mask straddles the first two words.
  sgx.masks_g14x(0x3FFFFFFF | 0x80000000u, 0x0000FF, 0);   // cluster 3 = bit 31 and bits 32..39 -> 0b1111111110
  sgx.counts_g14x(1, 4, 10, 4);
  sgx.version(6, 4, 0x10);
  CHECK(read_identity(sgx.model, Soc::T6021, &id) == Status::Ok && id.variant == 'C' && id.clusters == 4 && id.core_masks[3] == 0x3FE);
  // G14X codes on a single-cluster chip, and a G14 code on a T602x: the compatible disagrees.
  CHECK(read_identity(sgx.model, Soc::T8112, &id) == Status::Io);
  sgx.version(5, 4, 0x10);
  sgx.counts(4, 10, 4);
  sgx.masks(0xFFFFFFFFFFull);
  CHECK(read_identity(sgx.model, Soc::T6021, &id) == Status::Io);
  // More dies than the chip has.
  sgx.version(6, 4, 0x10);
  sgx.counts_g14x(2, 2, 10, 4);
  sgx.masks_g14x(0xFFFFFFFF, 0xFFFFFFFF, 0xFFFF);
  CHECK(read_identity(sgx.model, Soc::T6021, &id) == Status::Io);
  // A dead block (all-ones) is not an AGX of the table.
  sgx.model.set_dead(true);
  CHECK(read_identity(sgx.model, Soc::T6021, &id) == Status::NoDevice);
}

void test_firmware_versions() {
  FirmwareLayout layout;
  CHECK(select_firmware_layout(Soc::T8103, 12, 3, 0, &layout) == Status::Ok && layout.gpu == GpuLayout::G13 && layout.version == FirmwareVersion::V12_3);
  CHECK(select_firmware_layout(Soc::T6002, 13, 5, 0, &layout) == Status::Ok && layout.gpu == GpuLayout::G13 && layout.version == FirmwareVersion::V13_5);
  CHECK(select_firmware_layout(Soc::T8112, 12, 4, 0, &layout) == Status::Ok && layout.gpu == GpuLayout::G14 && layout.version == FirmwareVersion::V12_4);
  CHECK(select_firmware_layout(Soc::T8112, 13, 5, 0, &layout) == Status::Ok && layout.gpu == GpuLayout::G14);
  CHECK(select_firmware_layout(Soc::T6020, 13, 5, 0, &layout) == Status::Ok && layout.gpu == GpuLayout::G14X && layout.version == FirmwareVersion::V13_5);
  CHECK(select_firmware_layout(Soc::T8103, 12, 3, 1, &layout) == Status::Ok && layout.version == FirmwareVersion::V12_3);   // alias
  CHECK(select_firmware_layout(Soc::T6000, 13, 6, 1, &layout) == Status::Ok && layout.version == FirmwareVersion::V13_5);   // alias
  // Everything else is refused.
  CHECK(select_firmware_layout(Soc::T8103, 12, 4, 0, &layout) == Status::NoDevice);
  CHECK(select_firmware_layout(Soc::T8112, 12, 3, 0, &layout) == Status::NoDevice);
  CHECK(select_firmware_layout(Soc::T6021, 12, 4, 0, &layout) == Status::NoDevice);
  CHECK(select_firmware_layout(Soc::T6021, 13, 3, 0, &layout) == Status::NoDevice);
  CHECK(select_firmware_layout(Soc::T8103, 13, 5, 1, &layout) == Status::NoDevice);
  CHECK(select_firmware_layout(Soc::T8103, 14, 0, 0, &layout) == Status::NoDevice);
  CHECK(select_firmware_layout(Soc::T8103, 0, 0, 0, &layout) == Status::NoDevice);

  const FirmwareLayout g13_123{GpuLayout::G13, FirmwareVersion::V12_3}, g14_124{GpuLayout::G14, FirmwareVersion::V12_4};
  const FirmwareLayout g13_135{GpuLayout::G13, FirmwareVersion::V13_5}, g14_135{GpuLayout::G14, FirmwareVersion::V13_5}, g14x_135{GpuLayout::G14X, FirmwareVersion::V13_5};
  CHECK(device_control_message_bytes(g13_123) == 0x30 && device_control_message_bytes(g14_124) == 0x30 && device_control_message_bytes(g13_135) == 0x30);
  CHECK(device_control_message_bytes(g14_135) == 0x40 && device_control_message_bytes(g14x_135) == 0x30);
  CHECK(run_work_queue_message_bytes(g14_135) == 0x40 && run_work_queue_message_bytes(g14x_135) == 0x30 && run_work_queue_message_bytes(g14_124) == 0x30);
  CHECK(statistics_message_bytes(g13_123) == 0x30 && statistics_message_bytes(g14_124) == 0x30 && statistics_message_bytes(g13_135) == 0x40);
  CHECK(statistics_message_bytes(FirmwareLayout{GpuLayout::G13, FirmwareVersion::V13_0B4}) == 0x40);
  CHECK(io_mapping_entries(g13_123) == 0x14 && io_mapping_entries(FirmwareLayout{GpuLayout::G13, FirmwareVersion::V13_0B4}) == 0x17);
  CHECK(io_mapping_entries(FirmwareLayout{GpuLayout::G13, FirmwareVersion::V13_2}) == 0x17 && io_mapping_entries(FirmwareLayout{GpuLayout::G13, FirmwareVersion::V13_3}) == 0x18);
  CHECK(io_mapping_entries(g14x_135) == 0x19);
  // Every chip's I/O-mapping slots fit the array of the oldest layout it can run (T602x run only 13.5 with the G14X layout).
  for (const ChipConfig& config : kChipConfigs) {
    const bool g14x = config.soc == Soc::T6020 || config.soc == Soc::T6021 || config.soc == Soc::T6022;
    const uint32_t entries = io_mapping_entries(g14x ? g14x_135 : g13_123);
    for (uint32_t i = 0; i < config.io_mapping_count; ++i) CHECK(config.io_mappings[i].slot < entries);
  }
  const DeviceControlTags old_tags = device_control_tags(g13_123), new_tags = device_control_tags(g13_135);
  CHECK(old_tags.grow_tvb_ack == 0xd && old_tags.recover_channel == 0xe && old_tags.idle_power_off == 0xf && old_tags.destroy_context == 0x17 && old_tags.initialize == 0x19);
  CHECK(new_tags.grow_tvb_ack == 0xe && new_tags.recover_channel == 0xf && new_tags.idle_power_off == 0x10 && new_tags.destroy_context == 0x18 && new_tags.initialize == 0x1a);
  CHECK(device_control_tags(FirmwareLayout{GpuLayout::G13, FirmwareVersion::V13_2}).initialize == 0x19);
  const PendingStampInfo fresh = decode_pending_stamp_info(g13_135, (0x55u << 4) | 0x9);
  CHECK(fresh.slot == 0x55 && fresh.flags == 0x9);
  const PendingStampInfo older = decode_pending_stamp_info(g13_123, (0x7Fu << 3) | 0x5);
  CHECK(older.slot == 0x7F && older.flags == 0x5);
  CHECK(decode_pending_stamp_info(g13_123, 0xFFFFFFFF).slot == 0x7F && decode_pending_stamp_info(g13_135, 0xFFFFFFFF).slot == 0x7F);
}

void test_faults() {
  uint32_t instance = 0;
  CHECK(strcmp(fault_unit_name(0x00, false, &instance), "DCMP") == 0 && instance == 0);
  CHECK(strcmp(fault_unit_name(0x3E, false, &instance), "ZLS") == 0 && instance == 3);
  CHECK(strcmp(fault_unit_name(0x98, false, &instance), "VDM") == 0 && instance == 9);
  CHECK(strcmp(fault_unit_name(0x2F, false, &instance), "unknown") == 0);
  CHECK(strcmp(fault_unit_name(0xA0, false, &instance), "unknown") == 0 && strcmp(fault_unit_name(0xA1, false, &instance), "dPM") == 0);
  CHECK(strcmp(fault_unit_name(0xAE, false, &instance), "GSL2") == 0 && strcmp(fault_unit_name(0xAF, false, &instance), "unknown") == 0);
  CHECK(strcmp(fault_unit_name(0xB7, false, &instance), "GL2CC_META7") == 0 && strcmp(fault_unit_name(0xB8, true, &instance), "GL2CC_MB") == 0);
  CHECK(strcmp(fault_unit_name(0xB9, false, &instance), "unknown") == 0 && strcmp(fault_unit_name(0xCF, false, &instance), "unknown") == 0);
  CHECK(strcmp(fault_unit_name(0xD8, true, &instance), "gKSM_RCE") == 0 && strcmp(fault_unit_name(0xD8, false, &instance), "unknown") == 0);
  CHECK(strcmp(fault_unit_name(0xD9, true, &instance), "unknown") == 0);
  CHECK(strcmp(fault_unit_name(0xF0, false, &instance), "gPM_SP") == 0 && instance == 1);
  CHECK(strcmp(fault_unit_name(0xEF, false, &instance), "gRDE1") == 0 && instance == 0);
  CHECK(strcmp(fault_unit_name(0xE6, true, &instance), "gRDE0") == 0 && strcmp(fault_unit_name(0xE7, true, &instance), "unknown") == 0);
  CHECK(strcmp(fault_unit_name(0xE6, false, &instance), "gCDM_CS_KS0") == 0);
  for (uint32_t unit = 0; unit < 256; ++unit) {
    (void)fault_unit_name(unit, false, &instance);
    (void)fault_unit_name(unit, true, &instance);
  }

  // A read fault of a write-only page at level 2 of VM slot 5 by ZLS instance 1, at 0x1_2345_6780.
  const uint64_t info = 1 | (2u << 1) | (1u << 4) | (2u << 7) | (0x1Eu << 9) | (5u << 17) | (0x11ull << 23) | ((0x123456780ull >> 6) << 30);
  GpuFault fault = decode_fault(info, 0, false);
  CHECK(fault.faulted && fault.reason == FaultReason::WriteOnlyViolation && fault.read && fault.level == 2 && fault.unit == 0x1E);
  CHECK(fault.vm_slot == 5 && fault.sideband == 0x11 && fault.address == 0x123456780ull && strcmp(fault.unit_name, "ZLS") == 0 && fault.unit_instance == 1);
  CHECK(decode_fault(0, 0, false).faulted == false);
  CHECK(decode_fault(1 | (7u << 1), 0, false).reason == FaultReason::Unknown && decode_fault(1 | (4u << 1), 0, false).reason == FaultReason::NoAccess);

  Sgx sgx;
  sgx.model.poke(reg::kFaultInfo, info);
  fault = read_fault(sgx.model, false);
  CHECK(fault.address == 0x123456780ull && fault.vm_slot == 5);
  // G14X: the address comes from FAULT_ADDR, the high bits of FAULT_INFO are not the address.
  sgx.model.poke(reg::kFaultInfoG14X, 1 | (0xD0u << 9) | (0x3FFFFull << 30));
  sgx.model.poke(reg::kFaultAddrG14X, 0xFFFFFFA000000ull >> 6);
  fault = read_fault(sgx.model, true);
  CHECK(fault.faulted && strcmp(fault.unit_name, "gCDM_CS") == 0 && fault.address == (0xFFFFFFA000000ull & ~0x3Full));
  CHECK(sgx.model.violations().empty());
}

}  // namespace

int main() {
  test_t8103();
  test_codes();
  test_masks();
  test_g14x();
  test_firmware_versions();
  test_faults();
  if (g_failed) {
    printf("AgxIdentityTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AgxIdentityTest: all passed\n");
  return 0;
}
