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

#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenDma.hpp"

namespace hardware::amd_evergreen {
namespace {

namespace ni = reg::ni;
using amd_radeon::VmUpdateKind;
using amd_radeon::VmUpdateOp;

constexpr bool kBigEndianHost = __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__;
constexpr uint32_t kPointerMask = 0x3FFFC;

uint32_t log2_of(uint32_t power_of_two) { return 31u - static_cast<uint32_t>(__builtin_clz(power_of_two)); }

bool ring_size_ok(uint32_t bytes) { return bytes >= 4096 && bytes <= (kPointerMask + 4) && (bytes & (bytes - 1)) == 0; }

// Dwords of one operation of an update (before the padding).
uint64_t op_words(const VmUpdateOp& op) {
  switch (op.kind) {
    case VmUpdateKind::CopyFromGart:
      return dma::copy_words(uint64_t{op.count} * 8, dma::kMaxVmCopyWords);
    case VmUpdateKind::Write:
      // WRITE packets of at most kMaxVmCopyWords data dwords (an even count, so no entry is split).
      return dma::chunks(uint64_t{op.count} * 2, dma::kMaxVmCopyWords) * 3 + uint64_t{op.count} * 2;
    case VmUpdateKind::Set:
      return dma::chunks(op.count, dma::kMaxPtePdeEntries) * dma::kPtePdePacketWords;
  }
  return 0;
}

bool emit_op(AmdEvergreenWordWriter& ib, const VmUpdateOp& op, ArrayView<const uint64_t> values) {
  if (op.count == 0) [[unlikely]] return false;
  switch (op.kind) {
    case VmUpdateKind::CopyFromGart:
      return dma::emit_copy(ib, op.pe, op.address, uint64_t{op.count} * 8, dma::kMaxVmCopyWords);
    case VmUpdateKind::Set:
      return dma::emit_pte_pde(ib, op.pe, op.address, op.count, op.increment, op.flags);
    case VmUpdateKind::Write: {
      if (op.first_value > values.size() || op.count > values.size() - op.first_value) [[unlikely]] return false;
      if ((op.pe & 7) != 0 || op.pe > dma::kAddressMask40 || uint64_t{op.count} * 8 > dma::kAddressMask40 + 1 - op.pe) [[unlikely]]
        return false;
      const ArrayView<const uint64_t> entries = values.subview(op.first_value, op.count);
      constexpr uint32_t kPerPacket = dma::kMaxVmCopyWords / 2;
      uint64_t pe = op.pe;
      for (uint64_t done = 0; done < entries.size(); done += kPerPacket) {
        const uint64_t left = entries.size() - done;
        const uint32_t n = left > kPerPacket ? kPerPacket : static_cast<uint32_t>(left);
        ib.write(dma::header(dma::kCmdWrite, 0, n * 2));
        ib.write(static_cast<uint32_t>(pe));
        ib.write(static_cast<uint32_t>(pe >> 32) & 0xFF);
        for (const uint64_t entry : entries.subview(done, n)) {
          ib.write(static_cast<uint32_t>(entry));
          ib.write(static_cast<uint32_t>(entry >> 32));
        }
        pe += uint64_t{n} * 8;
      }
      return true;
    }
  }
  return false;
}

}  // namespace

namespace dma {
bool pad_ib(AmdEvergreenWordWriter& ib) {
  const uint32_t pad = (kRingAlignWords - (ib.used() & (kRingAlignWords - 1))) & (kRingAlignWords - 1);
  if (ib.room() < pad) [[unlikely]] return false;
  for (uint32_t i = 0; i < pad; ++i) ib.write(kNop);
  return true;
}
}  // namespace dma

uint32_t dma_ring_control(uint32_t ring_bytes) { return log2_of(ring_bytes / 4) << ni::kDmaRbCntl_DmaRbSizeShift; }

bool dma_resume(AmdEvergreenHardware& hw, const DmaRingSetup& setup) {
  const bool cayman = hw.chip.cayman_path();
  if (setup.engine > 1 || (setup.engine == 1 && !cayman)) [[unlikely]] return false;
  if (!ring_size_ok(setup.ring_bytes) || (setup.ring_address & 0xFF) != 0 || (setup.writeback_address & 0xFF) != 0) [[unlikely]]
    return false;
  driver::IRegisterSpace& mmio = hw.mmio;
  const uint32_t e = setup.engine;
  const auto at = [e](uint32_t reg) { return dma::engine_register(e, reg); };
  const uint64_t rptr_wb = setup.writeback_address + (e == 0 ? wb::kDmaRptr : wb::kDma1Rptr);

  mmio.write32(at(ni::kDmaSemIncompleteTimerCntl), 0);
  mmio.write32(at(ni::kDmaSemWaitFailTimerCntl), 0);
  uint32_t cntl = dma_ring_control(setup.ring_bytes);
  if (kBigEndianHost) cntl |= ni::kDmaRbCntl_DmaRbSwapEnable.mask() | ni::kDmaRbCntl_DmaRptrWritebackSwapEnable.mask();
  mmio.write32(at(ni::kDmaRbCntl), cntl);
  mmio.write32(at(ni::kDmaRbRptr), 0);
  mmio.write32(at(ni::kDmaRbWptr), 0);
  mmio.write32(at(ni::kDmaRbRptrAddrHi), static_cast<uint32_t>(rptr_wb >> 32) & 0xFF);
  mmio.write32(at(ni::kDmaRbRptrAddrLo), static_cast<uint32_t>(rptr_wb) & 0xFFFFFFFCu);
  if (setup.writeback) cntl |= ni::kDmaRbCntl_DmaRptrWritebackEnable.mask();
  mmio.write32(at(ni::kDmaRbBase), static_cast<uint32_t>(setup.ring_address >> 8));
  uint32_t ib_cntl = ni::kDmaIbCntl_DmaIbEnable.mask();
  if (cayman) ib_cntl |= ni::kDmaIbCntl_CmdVmidForce.mask();
  if (kBigEndianHost) ib_cntl |= ni::kDmaIbCntl_DmaIbSwapEnable.mask();
  mmio.write32(at(ni::kDmaIbCntl), ib_cntl);
  (void)mmio.update32(at(ni::kDmaCntl), ni::kDmaCntl_CtxemptyIntEnable.mask(), 0);
  if (!cayman) mmio.write32(at(ni::kDmaMode), 1);
  mmio.write32(at(ni::kDmaRbWptr), 0);
  mmio.write32(at(ni::kDmaRbCntl), cntl | ni::kDmaRbCntl_DmaRbEnable.mask());
  return true;
}

void dma_stop_engine(AmdEvergreenHardware& hw, uint32_t engine) {
  if (engine > 1 || (engine == 1 && !hw.chip.cayman_path())) [[unlikely]] return;
  (void)hw.mmio.update32(dma::engine_register(engine, ni::kDmaRbCntl), ni::kDmaRbCntl_DmaRbEnable.mask(), 0);
}

void dma_stop(AmdEvergreenHardware& hw) {
  dma_stop_engine(hw, 0);
  if (hw.chip.cayman_path()) dma_stop_engine(hw, 1);
}

uint64_t dma_vm_update_words(const amd_radeon::AmdRadeonVmUpdate& update) {
  uint64_t words = 0;
  for (const VmUpdateOp& op : update.ops()) words += op_words(op);
  return (words + dma::kRingAlignWords - 1) & ~uint64_t{dma::kRingAlignWords - 1};
}

uint32_t dma_vm_update_ib(ArrayView<uint32_t> ib, const amd_radeon::AmdRadeonVmUpdate& update) {
  if (update.ops().empty() || dma_vm_update_words(update) > ib.size()) [[unlikely]] return 0;
  AmdEvergreenWordWriter writer(ib);
  for (const VmUpdateOp& op : update.ops()) {
    if (!emit_op(writer, op, update.values())) [[unlikely]] return 0;
  }
  if (!dma::pad_ib(writer) || writer.overflowed()) [[unlikely]] return 0;
  return writer.used();
}

uint32_t AmdEvergreenDmaRing::read_rptr() {
  if (!writeback_.empty()) return wb::load(writeback_, engine_ == 0 ? wb::kDmaRptr : wb::kDma1Rptr) / 4;
  return (mmio_.read32(dma::engine_register(engine_, ni::kDmaRbRptr)) & kPointerMask) >> 2;
}

void AmdEvergreenDmaRing::write_wptr(uint32_t wptr) {
  mmio_.write32(dma::engine_register(engine_, ni::kDmaRbWptr), (wptr << 2) & kPointerMask);
}

void AmdEvergreenDmaScratch::emit_scratch_write(amd_radeon::AmdRadeonRing& ring, uint32_t value) {
  const uint32_t data[1] = {value};
  (void)dma::emit_write(ring, address_, ArrayView<const uint32_t>(data));
}

uint32_t AmdEvergreenDmaScratch::ib_scratch_write(ArrayView<uint32_t> ib, uint32_t value) {
  AmdEvergreenWordWriter writer(ib);
  const uint32_t data[1] = {value};
  if (!dma::emit_write(writer, address_, ArrayView<const uint32_t>(data)) || !dma::pad_ib(writer) || writer.overflowed()) [[unlikely]]
    return 0;
  return writer.used();
}

}  // namespace hardware::amd_evergreen
