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

// Bus resources of the Adreno A7xx unit (docs/Hardware/Qualcomm/AdrenoA7xx.md section 4, 1.2, 8.4): an SM8550 tree and a QCM2290 tree read
// through the real FdtPlatformBus, every missing or malformed piece with its error, the OPP tables (disabled points, truncation, the
// supported-hw masks, ACD levels), the zap child, the speed-bin cell and the fuse read, a blob that is not the bus's, and every truncated
// prefix and every bit flip of the tree (never a crash; a flipped tree either fails cleanly or reads).
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAdrenoA7xxTree.hpp"
#include "Hardware/Driver/FdtPlatformBus.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxBoard.hpp"

using namespace hardware;
using namespace hardware::adreno_a7xx;
using drivertest::AdrenoA7xxTree;
using drivertest::AdrenoA7xxTreeOptions;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kA740 = 0x43050a01, kA702 = 0x07000200;

const ChipConfig& chip_of(uint32_t id) { return *identify_chip_id(id).chip; }

struct Parsed {
  std::vector<uint8_t> blob;
  drivertest::DmaArena arena;
  driver::FdtPlatformBus bus{arena};
  const driver::PlatformDevice* gpu = nullptr;
  BoardResources resources;
  BoardError error = BoardError::NoDeviceTree;

  Parsed(const AdrenoA7xxTreeOptions& options, uint32_t chip_id) : blob(AdrenoA7xxTree::build(options)) {
    if (!bus.build(ConstByteView(blob.data(), blob.size()))) return;
    for (uint32_t i = 0; i < bus.device_count(); ++i) {
      if (bus.device(i)->is_compatible("qcom,adreno")) gpu = bus.device(i);
    }
    if (gpu) error = read_board(chip_of(chip_id), *gpu, bus, ConstByteView(blob.data(), blob.size()), &resources);
  }
};

BoardError error_with(void (*change)(AdrenoA7xxTreeOptions&), uint32_t chip_id = kA740) {
  AdrenoA7xxTreeOptions o;
  if (chip_id == kA702) {
    o.a702 = true;
    o.gpu_compatible = "qcom,adreno-07000200";
  }
  change(o);
  Parsed p(o, chip_id);
  return p.gpu ? p.error : BoardError::NoDeviceTree;
}

// A register space over bytes (the QFPROM).
class ByteSpace final : public driver::IRegisterSpace {
 public:
  explicit ByteSpace(std::vector<uint8_t> bytes) : bytes_(std::move(bytes)) {}
  uint64_t read(uint64_t offset, uint8_t width) override {
    uint64_t value = 0;
    for (uint8_t i = 0; i < width && offset + i < bytes_.size(); ++i) value |= uint64_t{bytes_[offset + i]} << (8 * i);
    return value;
  }
  void write(uint64_t, uint8_t, uint64_t) override {}
  uint64_t length() const override { return bytes_.size(); }

 private:
  std::vector<uint8_t> bytes_;
};

void test_sm8550() {
  Parsed p({}, kA740);
  CHECK(p.gpu != nullptr);
  CHECK(p.error == BoardError::None);
  const BoardResources& r = p.resources;
  // 4.1 windows.
  CHECK(r.gpu.base == 0x03d00000 && r.gpu.bytes == 0x40000);
  CHECK(r.has_cx_mem && r.cx_mem.base == 0x03d9e000 && r.cx_mem.bytes == 0x1000);
  CHECK(r.has_cx_dbgc && r.cx_dbgc.base == 0x03d61000 && r.cx_dbgc.bytes == 0x800);
  CHECK(r.gmu.base == 0x03d6a000 && r.gmu.bytes == 0x35000);
  CHECK(r.rscc.base == 0x03d50000 && r.rscc.bytes == 0x10000);
  CHECK(r.gmu_pdc.base == 0x0b280000 && r.gmu_pdc.bytes == 0x10000);
  CHECK(!r.wrapper && r.gmu_node && r.gmu_node->is_compatible("qcom,adreno-gmu"));
  // 4.2 interrupts: SPI n is INTID n + 32.
  CHECK(r.gpu_irq.number == 300 + 32 && r.hfi_irq.number == 304 + 32 && r.gmu_irq.number == 305 + 32);
  // 4.3.
  CHECK(r.has_hub_clock && r.has_interconnect);
  CHECK(r.gpu_stream_count == 2 && r.gpu_stream[0].stream == 0 && r.gpu_stream[1].stream == 1 && r.gpu_stream[0].smmu == AdrenoA7xxTree::kSmmu);
  CHECK(r.has_gmu_stream && r.gmu_stream.stream == 5);
  CHECK(r.smmu && r.prr);
  CHECK(r.qmp == AdrenoA7xxTree::kQmp);
  // OPPs: point 3 is disabled; the rest in tree order with every property.
  CHECK(r.gpu_opps.count == AdrenoA7xxTree::kOppCount - 1 && !r.gpu_opps.truncated);
  CHECK(r.gpu_opps.point[0].hz == 220000000 && r.gpu_opps.point[0].level == 48 && r.gpu_opps.point[0].peak_kbps == 2136719);
  CHECK(r.gpu_opps.point[0].acd_level == 0xc0285ffd && r.gpu_opps.point[0].supported_hw == 3);
  CHECK(r.gpu_opps.point[3].hz == 487000000);   // 401 MHz (point 3) left out
  CHECK(r.gpu_opps.point[4].hz == 680000000 && r.gpu_opps.point[4].supported_hw == 2 && r.gpu_opps.point[4].peak_kbps == 16500000);
  CHECK(r.gpu_opps.has_acd());
  CHECK(r.gmu_opps.count == 2 && r.gmu_opps.point[1].hz == 500000000 && r.gmu_opps.point[1].level == 64 && !r.gmu_opps.has_acd());
  // The OPPs build the library's frequency table with the speed bin's mask (bin 0: mask 1 drops the 680 MHz point).
  adreno_gmu::FrequencyTable table;
  CHECK(adreno_gmu::build_frequency_table(r.gpu_opps.view(), 1, adreno_gmu::kMaxGpuLevels, &table));
  CHECK(table.count == 5 && table.max_hz() == 487000000);
  CHECK(adreno_gmu::build_frequency_table(r.gpu_opps.view(), 2, adreno_gmu::kMaxGpuLevels, &table));
  CHECK(table.max_hz() == 680000000);
  // 8.4 zap.
  CHECK(r.zap.has_child && r.zap.has_memory_region && r.zap.firmware_name.view().equals("qcom/sm8550/a740_zap.mbn"));
  CHECK(r.zap.base == AdrenoA7xxTree::kZapBase && r.zap.bytes == 0x2000);
  // 1.2 speed bin cell: QFPROM + 0x119, two bytes, bits 5..12.
  CHECK(r.speed_bin.present && r.speed_bin.physical == AdrenoA7xxTree::kQfprom + AdrenoA7xxTree::kSpeedBinOffset);
  CHECK(r.speed_bin.bytes == 2 && r.speed_bin.bit_offset == 5 && r.speed_bin.bits == 8);
}

void test_qcm2290() {
  AdrenoA7xxTreeOptions o;
  o.a702 = true;
  o.gpu_compatible = "qcom,adreno-07000200";
  Parsed p(o, kA702);
  CHECK(p.error == BoardError::None);
  const BoardResources& r = p.resources;
  CHECK(r.wrapper && r.gmu.base == 0x0596a000 && r.gmu.bytes == 0x30000);
  CHECK(r.rscc.bytes == 0 && r.gmu_pdc.bytes == 0 && !r.has_gmu_stream && r.gmu_opps.count == 0 && r.qmp == 0);
  CHECK(r.gpu_irq.number == 332 && r.hfi_irq.number == 0);
  // The A702 OPPs need no RPMh corner.
  {
    AdrenoA7xxTreeOptions without = o;
    without.opp_without_level = true;
    Parsed q(without, kA702);
    CHECK(q.error == BoardError::None && q.resources.gpu_opps.point[1].level == 0);
  }
}

void test_failures() {
  CHECK(error_with([](AdrenoA7xxTreeOptions& o) { o.cx_mem = false; }) == BoardError::NoCxMem);
  CHECK(error_with([](AdrenoA7xxTreeOptions& o) { o.cx_mem = false; }, kA702) == BoardError::None);   // only GMU chips need it
  CHECK(error_with([](AdrenoA7xxTreeOptions& o) { o.cx_dbgc = false; }) == BoardError::None);
  CHECK(error_with([](AdrenoA7xxTreeOptions& o) { o.gmu_phandle = false; }) == BoardError::NoGmuPhandle);
  CHECK(error_with([](AdrenoA7xxTreeOptions& o) { o.gmu_disabled = true; }) == BoardError::GmuDisabled);
  CHECK(error_with([](AdrenoA7xxTreeOptions& o) { o.gmu_wrong_kind = true; }) == BoardError::WrongGmuNode);
  CHECK(error_with([](AdrenoA7xxTreeOptions& o) { o.gmu_wrong_kind = true; }, kA702) == BoardError::WrongGmuNode);
  CHECK(error_with([](AdrenoA7xxTreeOptions& o) { o.rscc = false; }) == BoardError::NoRsccWindow);
  CHECK(error_with([](AdrenoA7xxTreeOptions& o) { o.pdc = false; }) == BoardError::NoPdcWindow);
  CHECK(error_with([](AdrenoA7xxTreeOptions& o) { o.gpu_irq = false; }) == BoardError::NoGpuInterrupt);
  CHECK(error_with([](AdrenoA7xxTreeOptions& o) { o.hfi_irq = false; }) == BoardError::NoHfiInterrupt);
  CHECK(error_with([](AdrenoA7xxTreeOptions& o) { o.gmu_irq = false; }) == BoardError::NoGmuInterrupt);
  CHECK(error_with([](AdrenoA7xxTreeOptions& o) { o.cx_domain = false; }) == BoardError::NoCxDomain);
  CHECK(error_with([](AdrenoA7xxTreeOptions& o) { o.gx_domain = false; }) == BoardError::NoGxDomain);
  CHECK(error_with([](AdrenoA7xxTreeOptions& o) { o.gx_domain = false; }, kA702) == BoardError::NoGxDomain);
  CHECK(error_with([](AdrenoA7xxTreeOptions& o) { o.gmu_clock = false; }) == BoardError::NoGmuClock);
  CHECK(error_with([](AdrenoA7xxTreeOptions& o) { o.hub_clock = false; }) == BoardError::None);
  CHECK(error_with([](AdrenoA7xxTreeOptions& o) { o.gpu_iommu = false; }) == BoardError::NoGpuIommu);
  CHECK(error_with([](AdrenoA7xxTreeOptions& o) { o.iommu_cells = 1; }) == BoardError::NoGpuIommu);
  CHECK(error_with([](AdrenoA7xxTreeOptions& o) { o.gmu_iommu = false; }) == BoardError::NoGmuIommu);
  CHECK(error_with([](AdrenoA7xxTreeOptions& o) { o.gpu_opps = false; }) == BoardError::NoOppTable);
  CHECK(error_with([](AdrenoA7xxTreeOptions& o) { o.gmu_opps = false; }) == BoardError::NoOppTable);
  CHECK(error_with([](AdrenoA7xxTreeOptions& o) { o.opp_without_level = true; }) == BoardError::BadOpp);
  CHECK(error_with([](AdrenoA7xxTreeOptions& o) { o.opp_hz_bad = true; }) == BoardError::BadOpp);
  CHECK(error_with([](AdrenoA7xxTreeOptions& o) { o.all_opps_disabled = true; }) == BoardError::NoOpps);
  CHECK(error_with([](AdrenoA7xxTreeOptions& o) { o.zap_region_dangling = true; }) == BoardError::BadZapNode);
  CHECK(error_with([](AdrenoA7xxTreeOptions& o) { o.speed_bin_bits = 12; }) == BoardError::BadSpeedBinCell);   // 5 + 12 > 16 bits
  CHECK(error_with([](AdrenoA7xxTreeOptions& o) { o.speed_bin_bits = 0; }) == BoardError::BadSpeedBinCell);
  // Optional pieces.
  {
    AdrenoA7xxTreeOptions o;
    o.zap = false;
    o.speed_bin = false;
    o.qmp = false;
    o.acd = false;
    o.prr_smmu = false;
    Parsed p(o, kA740);
    CHECK(p.error == BoardError::None);
    CHECK(!p.resources.zap.has_child && !p.resources.speed_bin.present && p.resources.qmp == 0 && !p.resources.gpu_opps.has_acd());
    CHECK(!p.resources.prr);   // the sm8250 SMMU has no PRR
  }
  {
    AdrenoA7xxTreeOptions o;
    o.zap_region = false;
    o.zap_firmware_name = false;
    Parsed p(o, kA740);
    CHECK(p.error == BoardError::None && p.resources.zap.has_child && !p.resources.zap.has_memory_region && p.resources.zap.firmware_name.empty());
  }
  // More points than the table holds: the later ones are left out and the table says so.
  {
    AdrenoA7xxTreeOptions o;
    o.extra_opps = kMaxOperatingPoints;
    Parsed p(o, kA740);
    CHECK(p.error == BoardError::None && p.resources.gpu_opps.count == kMaxOperatingPoints && p.resources.gpu_opps.truncated);
  }
  // No blob, or a blob that is not the bus's (its node offsets name other nodes).
  {
    Parsed p({}, kA740);
    BoardResources r;
    CHECK(read_board(chip_of(kA740), *p.gpu, p.bus, ConstByteView(), &r) == BoardError::NoDeviceTree);
    AdrenoA7xxTreeOptions other;
    other.cx_dbgc = false;
    other.extra_opps = 3;
    std::vector<uint8_t> blob = AdrenoA7xxTree::build(other);
    const BoardError e = read_board(chip_of(kA740), *p.gpu, p.bus, ConstByteView(blob.data(), blob.size()), &r);
    CHECK(e == BoardError::NodeMismatch);
  }
}

void test_fuse() {
  Parsed p({}, kA740);
  const FuseCell& cell = p.resources.speed_bin;
  // Bytes 0x119, 0x11a = 0xa0, 0x05: value 0x05a0 >> 5 = 0x2d, 8 bits.
  ByteSpace qfprom({0xa0, 0x05});
  uint32_t value = 0;
  CHECK(read_fuse(qfprom, cell, &value) && value == 0x2d);
  ByteSpace short_window({0xa0});
  CHECK(!read_fuse(short_window, cell, &value));
  CHECK(!read_fuse(qfprom, FuseCell{}, &value));
  FuseCell whole = cell;
  whole.bit_offset = 0;
  whole.bits = 16;
  CHECK(read_fuse(qfprom, whole, &value) && value == 0x05a0);
  // The fuse picks the speed bin through the chip's list (section 18.1).
  const SpeedBinResult bin = speed_bin_of(chip_of(kA740), 0);
  CHECK(bin.supported_hw == (1u << bin.bin));
}

// Every truncated prefix and every single-bit flip of the SM8550 tree: the bus and read_board() must never crash or read out of bounds.
void test_untrusted() {
  const std::vector<uint8_t> good = AdrenoA7xxTree::build();
  uint32_t parsed = 0, flips_ok = 0;
  for (size_t length = 0; length < good.size(); ++length) {
    std::vector<uint8_t> blob(good.begin(), good.begin() + static_cast<long>(length));
    BoardResources r;
    Parsed p({}, kA740);
    // The truncated blob against the good bus: it either does not open or is refused.
    CHECK(read_board(chip_of(kA740), *p.gpu, p.bus, ConstByteView(blob.data(), blob.size()), &r) != BoardError::None);
    ++parsed;
  }
  for (size_t bit = 0; bit < good.size() * 8; ++bit) {
    std::vector<uint8_t> blob = good;
    blob[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    drivertest::DmaArena arena;
    driver::FdtPlatformBus bus(arena);
    if (!bus.build(ConstByteView(blob.data(), blob.size()))) continue;
    for (uint32_t i = 0; i < bus.device_count(); ++i) {
      const driver::PlatformDevice* device = bus.device(i);
      if (!device->is_compatible("qcom,adreno")) continue;
      BoardResources r;
      const BoardError e = read_board(chip_of(kA740), *device, bus, ConstByteView(blob.data(), blob.size()), &r);
      if (e == BoardError::None) {
        ++flips_ok;
        CHECK(r.gpu_opps.count <= kMaxOperatingPoints && r.gpu.bytes != 0);
      }
    }
  }
  CHECK(parsed > 0);
  CHECK(flips_ok > 0);   // most flips land in values that do not matter
}

}  // namespace

int main() {
  test_sm8550();
  test_qcm2290();
  test_failures();
  test_fuse();
  test_untrusted();
  if (g_failed) {
    printf("AdrenoA7xxBoardTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA7xxBoardTest: all passed\n");
  return 0;
}
