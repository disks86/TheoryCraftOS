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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xIh.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xGating.hpp"

namespace hardware::amd_navi1x {

namespace {
namespace o = reg::osssys;
namespace n = reg::nbio;
namespace g = reg::gc;
using amd_core::IvEntry;

// The SDMA 5.0 source ids of 14.4 other than the trap, as a 32-bit set over ids 217..248.
constexpr uint32_t kSdmaFirstSource = 217;
constexpr uint32_t sdma_bit(uint8_t source) { return 1u << (source - kSdmaFirstSource); }
constexpr uint32_t kSdmaErrorSources =
    sdma_bit(ih_source::kSdmaAtomicReturnDone) | sdma_bit(ih_source::kSdmaAtomicTimeout) | sdma_bit(ih_source::kSdmaIbPreempt) |
    sdma_bit(ih_source::kSdmaEcc) | sdma_bit(ih_source::kSdmaPageFault) | sdma_bit(ih_source::kSdmaPageNull) |
    sdma_bit(ih_source::kSdmaXnack) | sdma_bit(ih_source::kSdmaSemaphoreIncompleteTimeout) |
    sdma_bit(ih_source::kSdmaSemaphoreWaitFailTimeout) | sdma_bit(ih_source::kSdmaSramEcc) | sdma_bit(ih_source::kSdmaPreempt) |
    sdma_bit(ih_source::kSdmaVmHole) | sdma_bit(ih_source::kSdmaContextEmpty) | sdma_bit(ih_source::kSdmaDoorbellInvalid) |
    sdma_bit(ih_source::kSdmaFrozen) | sdma_bit(ih_source::kSdmaPollTimeout) | sdma_bit(ih_source::kSdmaSrbmWrite);

IhEvent cp_event(uint8_t source) {
  switch (source) {
    case ih_source::kCpEndOfPipe: return IhEvent::kCpEndOfPipe;
    case ih_source::kCpBadOpcode: return IhEvent::kCpBadOpcode;
    case ih_source::kCpPrivilegedRegister: return IhEvent::kCpPrivilegedRegister;
    case ih_source::kCpPrivilegedInstruction: return IhEvent::kCpPrivilegedInstruction;
    case ih_source::kCpGeneric: return IhEvent::kCpGeneric;
    case ih_source::kCpGeneric2: return IhEvent::kKiqFence;
    case ih_source::kCpEccError: return IhEvent::kCpEccError;
    case ih_source::kCpFatalError: return IhEvent::kCpFatalError;
    default: return IhEvent::kOther;
  }
}

constexpr uint32_t kRbEnable = o::kIhRbCntl_RbEnable.mask();
constexpr uint32_t kEnableIntr = o::kIhRbCntl_EnableIntr.mask();
constexpr uint32_t kGpuTs = o::kIhRbCntl_RbGpuTsEnable.mask();
constexpr uint32_t kOverflowClear = o::kIhRbCntl_WptrOverflowClear.mask();
}  // namespace

IhClassified classify_interrupt(const IvEntry& iv) {
  IhClassified c;
  c.source = iv.source;
  switch (iv.client) {
    case ih_client::kGrbmCp:
      c.event = cp_event(iv.source);
      if (c.event != IhEvent::kOther) c.queue = amd_core::cp_ring_id(iv.ring_id);
      return c;
    case ih_client::kSdma0:
    case ih_client::kSdma1: {
      c.instance = static_cast<uint8_t>(iv.client - ih_client::kSdma0);
      c.queue.queue = iv.ring_id;
      const uint32_t index = uint32_t{iv.source} - kSdmaFirstSource;
      if (iv.source == ih_source::kSdmaTrap) {
        c.event = IhEvent::kSdmaTrap;
      } else if (index < 32 && (kSdmaErrorSources >> index & 1) != 0) {
        c.event = IhEvent::kSdmaError;
      }
      return c;
    }
    case ih_client::kVmc:
    case ih_client::kUtcl2:
      if (iv.source == ih_source::kVmFault) {
        c.event = IhEvent::kVmFault;
        c.instance = iv.vmid_mmhub ? 1 : 0;
      }
      return c;
    case ih_client::kThm: c.event = IhEvent::kThermal; return c;
    case ih_client::kDce: c.event = IhEvent::kDisplay; return c;
    case ih_client::kVcn: c.event = IhEvent::kVideo; return c;
    case ih_client::kMp1: c.event = IhEvent::kSmu; return c;
    case ih_client::kRomSmuio:
      if (iv.source == kRomSmuioSourceCtf) c.event = IhEvent::kThermal;   // 15.6: the critical-temperature fault
      return c;
    case ih_client::kBif:
      if (iv.source == ih_source::kMailboxReceived) c.event = IhEvent::kMailboxReceived;
      if (iv.source == ih_source::kMailboxAcknowledged) c.event = IhEvent::kMailboxAcknowledged;
      return c;
    default: return c;
  }
}

bool add_core_sources(amd_core::AmdCoreIrqTable& table, amd_core::AmdCoreIrqTable::Handler handler, void* context, uint32_t sdma_instances,
                      bool virtual_function) {
  if (table.sealed() || handler == nullptr || sdma_instances > 2) [[unlikely]] return false;
  static constexpr uint8_t kCpSources[] = {ih_source::kCpEndOfPipe,          ih_source::kCpBadOpcode,  ih_source::kCpPrivilegedRegister,
                                           ih_source::kCpPrivilegedInstruction, ih_source::kCpGeneric,   ih_source::kCpGeneric2,
                                           ih_source::kCpEccError,           ih_source::kCpFatalError};
  for (const uint8_t source : kCpSources) {
    if (!table.add(ih_client::kGrbmCp, source, handler, context)) [[unlikely]] return false;
  }
  for (uint32_t i = 0; i < sdma_instances; ++i) {
    if (!table.add(static_cast<uint8_t>(ih_client::kSdma0 + i), ih_source::kSdmaTrap, handler, context)) [[unlikely]] return false;
  }
  if (!table.add(ih_client::kVmc, ih_source::kVmFault, handler, context) ||
      !table.add(ih_client::kUtcl2, ih_source::kVmFault, handler, context)) [[unlikely]] {
    return false;
  }
  if (virtual_function) {
    if (!table.add(ih_client::kBif, ih_source::kMailboxReceived, handler, context) ||
        !table.add(ih_client::kBif, ih_source::kMailboxAcknowledged, handler, context)) [[unlikely]] {
      return false;
    }
  }
  return true;
}

bool add_power_sources(amd_core::AmdCoreIrqTable& table, amd_core::AmdCoreIrqTable::Handler handler, void* context) {
  if (table.sealed() || handler == nullptr) [[unlikely]] return false;
  return table.add(ih_client::kThm, 0, handler, context) && table.add(ih_client::kThm, 1, handler, context) &&
         table.add(ih_client::kRomSmuio, kRomSmuioSourceCtf, handler, context) && table.add(ih_client::kMp1, kMp1SourceSoftware, handler, context);
}

// --- 14.2 ---------------------------------------------------------------------------------------------------------------------------

uint32_t AmdNavi1xIh::ring_control(uint32_t current, uint32_t ring_bytes, bool bus_address, bool msi) {
  uint32_t value = current;
  auto set = [&value](driver::RegisterField f, uint32_t v) { value = (value & ~f.mask()) | f.place(v); };
  set(o::kIhRbCntl_McSpace, bus_address ? kIhMcSpaceBusAddress : kIhMcSpaceGpuVa);
  set(o::kIhRbCntl_WptrOverflowClear, 1);
  set(o::kIhRbCntl_WptrOverflowEnable, 1);
  set(o::kIhRbCntl_RbSize, static_cast<uint32_t>(__builtin_ctz(ring_bytes / 4)));
  set(o::kIhRbCntl_WptrWritebackEnable, 1);
  set(o::kIhRbCntl_McSnoop, 1);
  set(o::kIhRbCntl_McRo, 0);
  set(o::kIhRbCntl_McVmid, 0);
  set(o::kIhRbCntl_RptrRearm, msi ? 1 : 0);
  set(o::kIhRbCntl_RbEnable, 0);       // enabled only in step 10
  set(o::kIhRbCntl_EnableIntr, 0);
  return value;
}

bool AmdNavi1xIh::write_cntl(uint32_t value) {
  if (protected_ != nullptr) return protected_->write_ih_rb_cntl(value);
  gc_.write(o::kIhRbCntl, value);
  return true;
}

bool AmdNavi1xIh::disable_ring() {
  const uint32_t value = (gc_.read(o::kIhRbCntl) & ~(kRbEnable | kEnableIntr)) | kGpuTs;
  const bool written = write_cntl(value);
  gc_.write(o::kIhRbRptr, 0);
  gc_.write(o::kIhRbWptr, 0);
  return written;
}

IhStatus AmdNavi1xIh::init(const IhSetup& setup, IAmdNavi1xBusMaster& bus) {
  const uint32_t bytes = ring_.bytes();
  const uint32_t ih_slot = doorbell::slot(doorbell::kIh);
  if (ring_.index() != 0 || bytes < amd_core::kIvBytes || (bytes & (bytes - 1)) != 0 ||
      (ring_.uses_doorbell() && ring_.doorbell_slot() != ih_slot)) [[unlikely]] {
    return IhStatus::kBadRing;
  }
  set_enabled(false);
  // Step 1: RB_ENABLE and ENABLE_INTR off, both pointers 0.
  {
    const uint32_t current = gc_.read(o::kIhRbCntl);
    if (current == 0xFFFFFFFFu) [[unlikely]] return IhStatus::kDeviceLost;
    const uint32_t value = current & ~(kRbEnable | kEnableIntr);
    if (!write_cntl(value)) [[unlikely]] return IhStatus::kProtectedWrite;
    gc_.write(o::kIhRbRptr, 0);
    gc_.write(o::kIhRbWptr, 0);
  }
  // Step 2: NBIO interrupt control.
  gc_.write(n::kInterruptCntl2, static_cast<uint32_t>(setup.dummy_page >> 8));
  (void)gc_.update(n::kInterruptCntl, n::kInterruptCntl_IhDummyRdOverride.mask() | n::kInterruptCntl_IhReqNonsnoopEn.mask(), 0);
  // Step 3: the ring's base.
  const uint64_t base = ring_.gpu_address();
  gc_.write(o::kIhRbBase, static_cast<uint32_t>(base >> 8));
  gc_.write(o::kIhRbBaseHi, static_cast<uint32_t>(base >> 40) & 0xFF);
  // Step 4: ring control; with a bus address and direct loading the GPA space switch.
  const bool bus_address = ring_.bus_address();
  if (!write_cntl(ring_control(gc_.read(o::kIhRbCntl), bytes, bus_address, setup.msi))) [[unlikely]] {
    (void)disable_ring();
    return IhStatus::kProtectedWrite;
  }
  if (bus_address && setup.direct_firmware_load) {
    (void)gc_.update(o::kIhChicken, o::kIhChicken_McSpaceGpaEnable.mask(), o::kIhChicken_McSpaceGpaEnable.mask());
  }
  // Step 5: the write-pointer write-back slot.
  const uint64_t wptr = ring_.wptr_address();
  gc_.write(o::kIhRbWptrAddrLo, static_cast<uint32_t>(wptr) & 0xFFFFFFFCu);
  gc_.write(o::kIhRbWptrAddrHi, static_cast<uint32_t>(wptr >> 32) & 0xFFFF);
  // Step 6: both pointers 0, and the ring's copies with them.
  gc_.write(o::kIhRbWptr, 0);
  gc_.write(o::kIhRbRptr, 0);
  ring_.reset_pointers();
  // Steps 7 and 8: the read-pointer doorbell and the NBIO range it lies in (size 0 disables the range).
  const bool use_doorbell = ring_.uses_doorbell();
  gc_.write(o::kIhDoorbellRptr, use_doorbell ? (o::kIhDoorbellRptr_Offset.place(ih_slot) | o::kIhDoorbellRptr_Enable.place(1)) : 0);
  gc_.write(n::kBifIhDoorbellRange, n::kBifIhDoorbellRange_Offset.place(ih_slot) | n::kBifIhDoorbellRange_Size.place(use_doorbell ? 2 : 0));
  // Step 9.
  if (!bus.enable_bus_mastering()) [[unlikely]] {
    (void)disable_ring();
    return IhStatus::kBusMaster;
  }
  // Step 10: enable with the 0-1-0 edge on WPTR_OVERFLOW_CLEAR, the interrupt in the last write.
  const uint32_t on = gc_.read(o::kIhRbCntl) | kRbEnable | kGpuTs;
  if (!write_cntl(on & ~kOverflowClear) || !write_cntl(on | kOverflowClear) ||
      !write_cntl((on & ~kOverflowClear) | kEnableIntr)) [[unlikely]] {
    (void)disable_ring();
    return IhStatus::kProtectedWrite;
  }
  ring_.set_registers(o::kIhRbCntl / 4, o::kIhRbWptr / 4, o::kIhRbRptr / 4, o::kIhRbCntl_WptrOverflowClear, o::kIhRbWptr_RbOverflow);
  set_enabled(true);
  return IhStatus::kOk;
}

bool AmdNavi1xIh::disable() {
  set_enabled(false);
  return disable_ring();
}

void AmdNavi1xIh::clock_gating(bool allow) { (void)gc_.update_if_changed(o::kIhClkCtrl, kClockOverrides, allow ? 0 : kClockOverrides); }

// --- 14.4 ---------------------------------------------------------------------------------------------------------------------------

uint32_t cp_interrupt_bit(CpInterrupt source, bool compute) {
  switch (source) {
    case CpInterrupt::kEndOfPipe: return g::kCpIntCntlRing0_TimeStampIntEnable.mask();
    case CpInterrupt::kBadOpcode: return g::kCpIntCntlRing0_OpcodeErrorIntEnable.mask();
    case CpInterrupt::kPrivilegedRegister: return g::kCpIntCntlRing0_PrivRegIntEnable.mask();
    case CpInterrupt::kPrivilegedInstruction: return compute ? 0 : g::kCpIntCntlRing0_PrivInstrIntEnable.mask();
    case CpInterrupt::kGeneric0: return g::kCpIntCntlRing0_Generic0IntEnable.mask();
    case CpInterrupt::kGeneric1: return g::kCpIntCntlRing0_Generic1IntEnable.mask();
    case CpInterrupt::kGeneric2: return g::kCpIntCntlRing0_Generic2IntEnable.mask();
    case CpInterrupt::kEccError: return g::kCpIntCntlRing0_CpEccErrorIntEnable.mask();
  }
  return 0;
}

static_assert(g::kCpMe1Pipe0IntCntl_TimeStampIntEnable.mask() == g::kCpIntCntlRing0_TimeStampIntEnable.mask() &&
                  g::kCpMe1Pipe0IntCntl_OpcodeErrorIntEnable.mask() == g::kCpIntCntlRing0_OpcodeErrorIntEnable.mask() &&
                  g::kCpMe1Pipe0IntCntl_PrivRegIntEnable.mask() == g::kCpIntCntlRing0_PrivRegIntEnable.mask() &&
                  g::kCpMe1Pipe0IntCntl_Generic2IntEnable.mask() == g::kCpIntCntlRing0_Generic2IntEnable.mask() &&
                  g::kCpMe1Pipe0IntCntl_CpEccErrorIntEnable.mask() == g::kCpIntCntlRing0_CpEccErrorIntEnable.mask() &&
                  g::kCpcIntCntl_Generic2IntEnable.mask() == g::kCpIntCntlRing0_Generic2IntEnable.mask(),
              "the compute interrupt-control registers keep the graphics ring's bit positions");
static_assert(g::kCpMe1Pipe3IntCntl == g::kCpMe1Pipe0IntCntl + 12, "CP_ME1_PIPEn_INT_CNTL = 0x0C214 + 4n");

bool set_gfx_interrupt(AmdNavi1xGc& gc, uint32_t pipe, CpInterrupt source, bool enable) {
  const uint32_t bit = cp_interrupt_bit(source, false);
  if (pipe > 1 || bit == 0) [[unlikely]] return false;
  (void)gc.update(pipe == 0 ? g::kCpIntCntlRing0 : g::kCpIntCntlRing1, bit, enable ? bit : 0);
  return true;
}

bool set_compute_interrupt(AmdNavi1xGc& gc, uint32_t pipe, CpInterrupt source, bool enable) {
  const uint32_t bit = cp_interrupt_bit(source, true);
  if (pipe > 3 || bit == 0) [[unlikely]] return false;
  (void)gc.update(g::kCpMe1Pipe0IntCntl + 4 * pipe, bit, enable ? bit : 0);
  return true;
}

bool set_kiq_interrupt(AmdNavi1xGc& gc, uint32_t pipe, bool enable) {
  if (!set_compute_interrupt(gc, pipe, CpInterrupt::kGeneric2, enable)) [[unlikely]] return false;
  const uint32_t bit = g::kCpcIntCntl_Generic2IntEnable.mask();
  (void)gc.update(g::kCpcIntCntl, bit, enable ? bit : 0);
  return true;
}

bool set_sdma_trap(AmdNavi1xGc& gc, uint32_t instance, bool enable) {
  if (instance >= kSdmaInstances) [[unlikely]] return false;
  const uint32_t bit = g::kSdma0Cntl_TrapEnable.mask();
  (void)gc.update(g::kSdma0Cntl + instance * kSdmaInstanceStride, bit, enable ? bit : 0);
  return true;
}

bool set_sdma_trap_only(AmdNavi1xGc& gc, uint32_t instance) {
  if (instance >= kSdmaInstances) [[unlikely]] return false;
  const uint32_t trap = g::kSdma0Cntl_TrapEnable.mask();
  (void)gc.update(g::kSdma0Cntl + instance * kSdmaInstanceStride, trap | kSdmaOtherInterruptBits, trap);
  return true;
}

static_assert(kSdmaOtherInterruptBits == (g::kSdma0Cntl_SemWaitIntEnable.mask() | g::kSdma0Cntl_PageIntEnable.mask() |
                                          g::kSdma0Cntl_CtxemptyIntEnable.mask() | g::kSdma0Cntl_FrozenIntEnable.mask() |
                                          g::kSdma0Cntl_IbPreemptIntEnable.mask()),
              "the SDMA0_CNTL enables 14.4 names");
static_assert(AmdNavi1xIh::kClockOverrides ==
                  (o::kIhClkCtrl_DbusMuxClkSoftOverride.mask() | o::kIhClkCtrl_OsssysShareClkSoftOverride.mask() |
                   o::kIhClkCtrl_LimitSmnClkSoftOverride.mask() | o::kIhClkCtrl_DynClkSoftOverride.mask() |
                   o::kIhClkCtrl_RegClkSoftOverride.mask()),
              "the five soft overrides of 14.2");

}  // namespace hardware::amd_navi1x
