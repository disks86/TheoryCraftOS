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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xHub.hpp"

namespace hardware::amd_navi2x {
namespace {

namespace gh = reg::gfxhub;
namespace m21 = reg::mmhub21;
namespace m23 = reg::mmhub23;

constexpr uint32_t kAllOnes = 0xFFFFFFFFu;
constexpr uint32_t lo32(uint64_t value) { return static_cast<uint32_t>(value); }
constexpr uint32_t hi32(uint64_t value) { return static_cast<uint32_t>(value >> 32); }

constexpr HubReg hr(const reg::Reg& r) { return HubReg{r.segment, r.index, true}; }
constexpr HubReg kNone{};

// Distances of the repeated registers, from the companion's CONTEXT0 / CONTEXT1 and ENG0 / ENG1 rows.
template <typename A, typename B>
constexpr uint32_t distance(const A& first, const B& second) { return second.index - first.index; }

// The fields: GFXHUB and both MMHUBs place every field the sequences use at the same bits (checked below), so the GFXHUB constants serve
// all three.
static_assert(m21::kMmvmL2Cntl_EnableL2Cache.shift == gh::kGcvmL2Cntl_EnableL2Cache.shift);
static_assert(m23::kMmvmL2Cntl_Context1IdentityAccessMode.shift == gh::kGcvmL2Cntl_Context1IdentityAccessMode.shift);
static_assert(m21::kMmvmL2ProtectionFaultCntl2_EnableRetryFaultInterrupt.shift ==
              gh::kGcvmL2ProtectionFaultCntl2_EnableRetryFaultInterrupt.shift);
static_assert(m23::kMmvmL2ProtectionFaultCntl_CrashOnRetryFault.shift == gh::kGcvmL2ProtectionFaultCntl_CrashOnRetryFault.shift);
static_assert(m21::kMmvmContext1Cntl_ExecuteProtectionFaultEnableDefault.shift ==
              gh::kGcvmContext1Cntl_ExecuteProtectionFaultEnableDefault.shift);
static_assert(m23::kMmvmContext1Cntl_PageTableDepth.shift == gh::kGcvmContext1Cntl_PageTableDepth.shift);
static_assert(m21::kMmmcVmMxL1TlbCntl_Mtype.shift == gh::kGcmcVmMxL1TlbCntl_Mtype.shift);
static_assert(m23::kMmvmL2Cntl3_L2CacheBigkFragmentSize.shift == gh::kGcvmL2Cntl3_L2CacheBigkFragmentSize.shift);
static_assert(m21::kMmvmL2ProtectionFaultStatus_Vfid.shift == gh::kGcvmL2ProtectionFaultStatus_Vfid.shift);
// The per-context pairs: HI32 follows LO32, and start and end repeat with the base's distance.
static_assert(gh::kGcvmContext0PageTableBaseAddrHi32.index == gh::kGcvmContext0PageTableBaseAddrLo32.index + 1);
static_assert(distance(gh::kGcvmContext0PageTableStartAddrLo32, gh::kGcvmContext1PageTableStartAddrLo32) ==
              distance(gh::kGcvmContext0PageTableBaseAddrLo32, gh::kGcvmContext1PageTableBaseAddrLo32));
static_assert(distance(m21::kMmvmContext0PageTableEndAddrLo32, m21::kMmvmContext1PageTableEndAddrLo32) ==
              distance(m21::kMmvmContext0PageTableBaseAddrLo32, m21::kMmvmContext1PageTableBaseAddrLo32));
static_assert(distance(m23::kMmvmContext0PageTableStartAddrLo32, m23::kMmvmContext1PageTableStartAddrLo32) ==
              distance(m23::kMmvmContext0PageTableBaseAddrLo32, m23::kMmvmContext1PageTableBaseAddrLo32));
static_assert(distance(m23::kMmvmContext0PageTableEndAddrLo32, m23::kMmvmContext1PageTableEndAddrLo32) ==
              distance(m23::kMmvmContext0PageTableBaseAddrLo32, m23::kMmvmContext1PageTableBaseAddrLo32));

constexpr HubRegs kGfxhub21 = {
    "GFXHUB 2.1", HubKind::kGfx,
    hr(gh::kGcmcVmFbLocationBase), hr(gh::kGcmcVmFbLocationTop), hr(gh::kGcmcVmFbOffset),
    hr(gh::kGcmcVmAgpBase), hr(gh::kGcmcVmAgpBot), hr(gh::kGcmcVmAgpTop), hr(gh::kGcmcVmSystemApertureLowAddr),
    hr(gh::kGcmcVmSystemApertureHighAddr), hr(gh::kGcmcVmSystemApertureDefaultAddrLsb), hr(gh::kGcmcVmSystemApertureDefaultAddrMsb),
    hr(gh::kGcmcVmMxL1TlbCntl), hr(gh::kGcvmL2Cntl), hr(gh::kGcvmL2Cntl2), hr(gh::kGcvmL2Cntl3), hr(gh::kGcvmL2Cntl4), hr(gh::kGcvmL2Cntl5),
    hr(gh::kGcvmL2ProtectionFaultCntl), hr(gh::kGcvmL2ProtectionFaultCntl2), hr(gh::kGcvmL2ProtectionFaultStatus),
    hr(gh::kGcvmL2ProtectionFaultDefaultAddrLo32), hr(gh::kGcvmL2ProtectionFaultDefaultAddrHi32),
    hr(gh::kGcvmL2Context1IdentityApertureLowAddrLo32), hr(gh::kGcvmL2Context1IdentityApertureLowAddrHi32),
    hr(gh::kGcvmL2Context1IdentityApertureHighAddrLo32), hr(gh::kGcvmL2Context1IdentityApertureHighAddrHi32),
    hr(gh::kGcvmL2ContextIdentityPhysicalOffsetLo32), hr(gh::kGcvmL2ContextIdentityPhysicalOffsetHi32),
    hr(gh::kGcvmContext0Cntl), hr(gh::kGcvmContext0PageTableBaseAddrLo32), hr(gh::kGcvmContext0PageTableBaseAddrHi32),
    hr(gh::kGcvmContext0PageTableStartAddrLo32), hr(gh::kGcvmContext0PageTableStartAddrHi32), hr(gh::kGcvmContext0PageTableEndAddrLo32),
    hr(gh::kGcvmContext0PageTableEndAddrHi32),
    hr(gh::kGcvmInvalidateEng0Sem), hr(gh::kGcvmInvalidateEng0Req), hr(gh::kGcvmInvalidateEng0Ack), hr(gh::kGcvmInvalidateEng0AddrRangeLo32),
    hr(gh::kGcvmInvalidateEng0AddrRangeHi32),
    distance(gh::kGcvmContext0Cntl, gh::kGcvmContext1Cntl),
    distance(gh::kGcvmContext0PageTableBaseAddrLo32, gh::kGcvmContext1PageTableBaseAddrLo32),
    distance(gh::kGcvmInvalidateEng0Req, gh::kGcvmInvalidateEng1Req),
    distance(gh::kGcvmInvalidateEng0AddrRangeLo32, gh::kGcvmInvalidateEng1AddrRangeLo32),
};

// MMHUB 2.1: the companion lists no frame-buffer location or offset registers for it (they are written only on a virtual function,
// which the discrete chips' MMHUB leaves to the host).
constexpr HubRegs kMmhub21 = {
    "MMHUB 2.1", HubKind::kMm,
    kNone, kNone, kNone,
    hr(m21::kMmmcVmAgpBase), hr(m21::kMmmcVmAgpBot), hr(m21::kMmmcVmAgpTop), hr(m21::kMmmcVmSystemApertureLowAddr),
    hr(m21::kMmmcVmSystemApertureHighAddr), hr(m21::kMmmcVmSystemApertureDefaultAddrLsb), hr(m21::kMmmcVmSystemApertureDefaultAddrMsb),
    hr(m21::kMmmcVmMxL1TlbCntl), hr(m21::kMmvmL2Cntl), hr(m21::kMmvmL2Cntl2), hr(m21::kMmvmL2Cntl3), hr(m21::kMmvmL2Cntl4), hr(m21::kMmvmL2Cntl5),
    hr(m21::kMmvmL2ProtectionFaultCntl), hr(m21::kMmvmL2ProtectionFaultCntl2), hr(m21::kMmvmL2ProtectionFaultStatus),
    hr(m21::kMmvmL2ProtectionFaultDefaultAddrLo32), hr(m21::kMmvmL2ProtectionFaultDefaultAddrHi32),
    hr(m21::kMmvmL2Context1IdentityApertureLowAddrLo32), hr(m21::kMmvmL2Context1IdentityApertureLowAddrHi32),
    hr(m21::kMmvmL2Context1IdentityApertureHighAddrLo32), hr(m21::kMmvmL2Context1IdentityApertureHighAddrHi32),
    hr(m21::kMmvmL2ContextIdentityPhysicalOffsetLo32), hr(m21::kMmvmL2ContextIdentityPhysicalOffsetHi32),
    hr(m21::kMmvmContext0Cntl), hr(m21::kMmvmContext0PageTableBaseAddrLo32), hr(m21::kMmvmContext0PageTableBaseAddrHi32),
    hr(m21::kMmvmContext0PageTableStartAddrLo32), hr(m21::kMmvmContext0PageTableStartAddrHi32), hr(m21::kMmvmContext0PageTableEndAddrLo32),
    hr(m21::kMmvmContext0PageTableEndAddrHi32),
    hr(m21::kMmvmInvalidateEng0Sem), hr(m21::kMmvmInvalidateEng0Req), hr(m21::kMmvmInvalidateEng0Ack),
    hr(m21::kMmvmInvalidateEng0AddrRangeLo32), hr(m21::kMmvmInvalidateEng0AddrRangeHi32),
    distance(m21::kMmvmContext0Cntl, m21::kMmvmContext1Cntl),
    distance(m21::kMmvmContext0PageTableBaseAddrLo32, m21::kMmvmContext1PageTableBaseAddrLo32),
    distance(m21::kMmvmInvalidateEng0Req, m21::kMmvmInvalidateEng1Req),
    distance(m21::kMmvmInvalidateEng0AddrRangeLo32, m21::kMmvmInvalidateEng1AddrRangeLo32),
};

constexpr HubRegs kMmhub23 = {
    "MMHUB 2.3", HubKind::kMm,
    hr(m23::kMmmcVmFbLocationBase), hr(m23::kMmmcVmFbLocationTop), kNone,
    hr(m23::kMmmcVmAgpBase), hr(m23::kMmmcVmAgpBot), hr(m23::kMmmcVmAgpTop), hr(m23::kMmmcVmSystemApertureLowAddr),
    hr(m23::kMmmcVmSystemApertureHighAddr), hr(m23::kMmmcVmSystemApertureDefaultAddrLsb), hr(m23::kMmmcVmSystemApertureDefaultAddrMsb),
    hr(m23::kMmmcVmMxL1TlbCntl), hr(m23::kMmvmL2Cntl), hr(m23::kMmvmL2Cntl2), hr(m23::kMmvmL2Cntl3), hr(m23::kMmvmL2Cntl4), hr(m23::kMmvmL2Cntl5),
    hr(m23::kMmvmL2ProtectionFaultCntl), hr(m23::kMmvmL2ProtectionFaultCntl2), hr(m23::kMmvmL2ProtectionFaultStatus),
    hr(m23::kMmvmL2ProtectionFaultDefaultAddrLo32), hr(m23::kMmvmL2ProtectionFaultDefaultAddrHi32),
    hr(m23::kMmvmL2Context1IdentityApertureLowAddrLo32), hr(m23::kMmvmL2Context1IdentityApertureLowAddrHi32),
    hr(m23::kMmvmL2Context1IdentityApertureHighAddrLo32), hr(m23::kMmvmL2Context1IdentityApertureHighAddrHi32),
    hr(m23::kMmvmL2ContextIdentityPhysicalOffsetLo32), hr(m23::kMmvmL2ContextIdentityPhysicalOffsetHi32),
    hr(m23::kMmvmContext0Cntl), hr(m23::kMmvmContext0PageTableBaseAddrLo32), hr(m23::kMmvmContext0PageTableBaseAddrHi32),
    hr(m23::kMmvmContext0PageTableStartAddrLo32), hr(m23::kMmvmContext0PageTableStartAddrHi32), hr(m23::kMmvmContext0PageTableEndAddrLo32),
    hr(m23::kMmvmContext0PageTableEndAddrHi32),
    hr(m23::kMmvmInvalidateEng0Sem), hr(m23::kMmvmInvalidateEng0Req), hr(m23::kMmvmInvalidateEng0Ack),
    hr(m23::kMmvmInvalidateEng0AddrRangeLo32), hr(m23::kMmvmInvalidateEng0AddrRangeHi32),
    distance(m23::kMmvmContext0Cntl, m23::kMmvmContext1Cntl),
    distance(m23::kMmvmContext0PageTableBaseAddrLo32, m23::kMmvmContext1PageTableBaseAddrLo32),
    distance(m23::kMmvmInvalidateEng0Req, m23::kMmvmInvalidateEng1Req),
    distance(m23::kMmvmInvalidateEng0AddrRangeLo32, m23::kMmvmInvalidateEng1AddrRangeLo32),
};

// Field values of 9.3.
constexpr uint32_t kSystemAccessMode = 3;
constexpr uint32_t kMtypeUc = 3;
constexpr uint32_t kPageTableDepth = 3;      // directory levels of a process space
constexpr uint32_t kPageTableBlockSize = 0;  // block size 9 - 9
constexpr uint32_t kBankSelect = 9, kBigkFragmentSize = 6;
constexpr uint32_t kBankSelectTranslateFurther = 12, kBigkFragmentSizeTranslateFurther = 9;

struct Placed {
  uint32_t mask = 0, value = 0;
  constexpr void set(reg::Field field, uint32_t field_value) {
    mask |= field.mask();
    value = (value & ~field.mask()) | field.place(field_value);
  }
};

constexpr uint32_t fault_default_bits() {
  return gh::kGcvmL2ProtectionFaultCntl_RangeProtectionFaultEnableDefault.mask() |
         gh::kGcvmL2ProtectionFaultCntl_Pde0ProtectionFaultEnableDefault.mask() |
         gh::kGcvmL2ProtectionFaultCntl_Pde1ProtectionFaultEnableDefault.mask() |
         gh::kGcvmL2ProtectionFaultCntl_Pde2ProtectionFaultEnableDefault.mask() |
         gh::kGcvmL2ProtectionFaultCntl_TranslateFurtherProtectionFaultEnableDefault.mask() |
         gh::kGcvmL2ProtectionFaultCntl_NackProtectionFaultEnableDefault.mask() |
         gh::kGcvmL2ProtectionFaultCntl_DummyPageProtectionFaultEnableDefault.mask() |
         gh::kGcvmL2ProtectionFaultCntl_ValidProtectionFaultEnableDefault.mask() |
         gh::kGcvmL2ProtectionFaultCntl_ReadProtectionFaultEnableDefault.mask() |
         gh::kGcvmL2ProtectionFaultCntl_WriteProtectionFaultEnableDefault.mask() |
         gh::kGcvmL2ProtectionFaultCntl_ExecuteProtectionFaultEnableDefault.mask();
}
constexpr uint32_t kCrashBits =
    gh::kGcvmL2ProtectionFaultCntl_CrashOnNoRetryFault.mask() | gh::kGcvmL2ProtectionFaultCntl_CrashOnRetryFault.mask();

constexpr Placed context_cntl(bool retry_faults) {
  Placed p;
  p.set(gh::kGcvmContext1Cntl_EnableContext, 1);
  p.set(gh::kGcvmContext1Cntl_PageTableDepth, kPageTableDepth);
  p.set(gh::kGcvmContext1Cntl_PageTableBlockSize, kPageTableBlockSize);
  p.set(gh::kGcvmContext1Cntl_RetryPermissionOrInvalidPageFault, retry_faults ? 1 : 0);
  p.set(gh::kGcvmContext1Cntl_RangeProtectionFaultEnableDefault, 1);
  p.set(gh::kGcvmContext1Cntl_DummyPageProtectionFaultEnableDefault, 1);
  p.set(gh::kGcvmContext1Cntl_Pde0ProtectionFaultEnableDefault, 1);
  p.set(gh::kGcvmContext1Cntl_ValidProtectionFaultEnableDefault, 1);
  p.set(gh::kGcvmContext1Cntl_ReadProtectionFaultEnableDefault, 1);
  p.set(gh::kGcvmContext1Cntl_WriteProtectionFaultEnableDefault, 1);
  p.set(gh::kGcvmContext1Cntl_ExecuteProtectionFaultEnableDefault, 1);
  return p;
}

// The client tables of 9.3. Index = CID; nullptr = no entry.
constexpr const char* kGfxhubClients[] = {"CB/DB", nullptr, "GE1", "GE2", "CPF", "CPC", "CPG", "RLC", "TCP", "SQC (inst)", "SQC (data)",
                                          "SQG", nullptr, "SDMA0", "SDMA1", "GCR", "SDMA2", "SDMA3"};
constexpr const char* kMmhub21Reads[] = {nullptr, nullptr, nullptr, "DCEDMC", "DCEVGA", "MP0", "MP1", nullptr, "VMC", "VCNU0", "JPEG",
                                         nullptr, "VCNU1", "VCN1", "HDP", "OSS"};
constexpr uint32_t kMmhub21ReadVcn0 = 43;   // the one entry beyond 15
constexpr const char* kMmhub21Writes[] = {"DBGU0", "DBGU1", "DCEDWB", "DCEDMC", "DCEVGA", "MP0", "MP1", "XDP", nullptr, "VCNU0", "JPEG",
                                          "VCN0", "VCNU1", "VCN1", "HDP", "OSS"};
constexpr const char* kMmhub212Reads[] = {nullptr, nullptr, nullptr, "DCEDMC", "DCEVGA", "MP0", "MP1", nullptr, "VMC", "VCNU0", nullptr,
                                          "VCN0", nullptr, nullptr, "HDP", "OSS"};
constexpr const char* kMmhub212Writes[] = {"DBGU0", "DBGU1", "DCEDWB", "DCEDMC", "DCEVGA", "MP0", "MP1", "XDP", nullptr, "VCNU0",
                                           nullptr, "VCN0", nullptr, nullptr, "HDP", "OSS"};
constexpr const char* kMmhubApuReads[] = {"MP0", "MP1", "DCEDMC", "DCEVGA", nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
                                          nullptr, nullptr, "UTCL2", nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
                                          nullptr, nullptr, nullptr, nullptr, nullptr, "OSS", "HDP", "VCN", "VCNU", "JPEG"};
constexpr const char* kMmhubApuWrites[] = {"MP0", "MP1", "DCEDMC", "DCEVGA", "DCEDWB", "XDP", nullptr, nullptr, nullptr, nullptr, nullptr,
                                           nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
                                           nullptr, nullptr, nullptr, nullptr, nullptr, "OSS", "HDP", "VCN", "VCNU", "JPEG"};

template <uint64_t N>
const char* lookup(const char* const (&table)[N], uint32_t cid) {
  return cid < N ? table[cid] : nullptr;
}

// The GFXHUB registers of the mode-2 save (9.3), in order.
constexpr reg::Reg kSaveGlobals[HubSaveArea::kGlobalRegisters] = {
    gh::kGcvmL2Cntl, gh::kGcvmL2Cntl2, gh::kGcvmDummyPageFaultCntl, gh::kGcvmDummyPageFaultAddrLo32, gh::kGcvmDummyPageFaultAddrHi32,
    gh::kGcvmL2ProtectionFaultCntl, gh::kGcvmL2ProtectionFaultCntl2, gh::kGcvmL2ProtectionFaultMmCntl3,
    gh::kGcvmL2ProtectionFaultMmCntl4, gh::kGcvmL2ProtectionFaultAddrLo32, gh::kGcvmL2ProtectionFaultAddrHi32, gh::kGcvmDebug,
    gh::kGcvmL2MmGroupRtClasses, gh::kGcvmL2BankSelectReservedCid, gh::kGcvmL2BankSelectReservedCid2, gh::kGcvmL2CacheParityCntl,
    gh::kGcvmL2IhLogCntl,
};

}  // namespace

const char* hub_status_name(HubStatus status) {
  switch (status) {
    case HubStatus::kOk: return "ok";
    case HubStatus::kBadArgument: return "bad argument";
    case HubStatus::kNotSupported: return "not supported by this hub";
    case HubStatus::kSemaphoreTimeout: return "invalidation semaphore not granted";
    case HubStatus::kAckTimeout: return "invalidation not acknowledged";
    case HubStatus::kBusyTimeout: return "hub still busy";
    case HubStatus::kDeviceLost: return "device lost";
  }
  return "unknown";
}

const HubRegs& gfxhub21_regs() { return kGfxhub21; }
const HubRegs& mmhub21_regs() { return kMmhub21; }
const HubRegs& mmhub23_regs() { return kMmhub23; }

const HubRegs* mmhub_regs(MmhubSequences sequences) {
  switch (sequences) {
    case MmhubSequences::kMmhub21: return &kMmhub21;
    case MmhubSequences::kMmhub23: return &kMmhub23;
    case MmhubSequences::kUnknown: break;
  }
  return nullptr;
}

HubFault decode_hub_fault(uint32_t raw) {
  HubFault f;
  f.raw = raw;
  f.more_faults = gh::kGcvmL2ProtectionFaultStatus_MoreFaults.take(raw) != 0;
  f.walker_error = static_cast<uint8_t>(gh::kGcvmL2ProtectionFaultStatus_WalkerError.take(raw));
  f.permission_faults = static_cast<uint8_t>(gh::kGcvmL2ProtectionFaultStatus_PermissionFaults.take(raw));
  f.mapping_error = gh::kGcvmL2ProtectionFaultStatus_MappingError.take(raw) != 0;
  f.cid = static_cast<uint16_t>(gh::kGcvmL2ProtectionFaultStatus_Cid.take(raw));
  f.write = gh::kGcvmL2ProtectionFaultStatus_Rw.take(raw) != 0;
  f.atomic = gh::kGcvmL2ProtectionFaultStatus_Atomic.take(raw) != 0;
  f.vmid = static_cast<uint8_t>(gh::kGcvmL2ProtectionFaultStatus_Vmid.take(raw));
  f.vf = gh::kGcvmL2ProtectionFaultStatus_Vf.take(raw) != 0;
  f.vfid = static_cast<uint8_t>(gh::kGcvmL2ProtectionFaultStatus_Vfid.take(raw));
  return f;
}

const char* gfxhub_client_name(uint32_t cid) { return lookup(kGfxhubClients, cid); }

const char* mmhub_client_name(MmhubClients clients, bool write, uint32_t cid) {
  switch (clients) {
    case MmhubClients::kMmhub21:
      if (!write && cid == kMmhub21ReadVcn0) return "VCN0";
      return write ? lookup(kMmhub21Writes, cid) : lookup(kMmhub21Reads, cid);
    case MmhubClients::kMmhub212: return write ? lookup(kMmhub212Writes, cid) : lookup(kMmhub212Reads, cid);
    case MmhubClients::kMmhubApu: return write ? lookup(kMmhubApuWrites, cid) : lookup(kMmhubApuReads, cid);
    case MmhubClients::kUnknown: break;
  }
  return nullptr;
}

// --- AmdNavi2xHub ----------------------------------------------------------------------------------------------------------------------

AmdNavi2xHub::AmdNavi2xHub(amd_core::AmdCoreMmio& mmio, const HubRegs& regs, const uint32_t (&bases)[3]) : mmio_(mmio), regs_(regs) {
  for (uint32_t i = 0; i < 3; ++i) bases_[i] = bases[i];
}

bool AmdNavi2xHub::word(const HubReg& r, uint32_t* out) const {
  if (!r.present || r.segment >= 3 || bases_[r.segment] == 0) [[unlikely]] return false;
  *out = bases_[r.segment] + r.index;
  return true;
}

bool AmdNavi2xHub::write(const HubReg& r, uint32_t value, uint32_t offset) {
  uint32_t w = 0;
  if (!word(r, &w)) [[unlikely]] return false;
  mmio_.write(w + offset, value);
  return true;
}

bool AmdNavi2xHub::read(const HubReg& r, uint32_t* value, uint32_t offset) {
  uint32_t w = 0;
  if (!word(r, &w)) [[unlikely]] return false;
  *value = mmio_.read(w + offset);
  return true;
}

bool AmdNavi2xHub::update(const HubReg& r, uint32_t mask, uint32_t value) {
  uint32_t w = 0;
  if (!word(r, &w)) [[unlikely]] return false;
  (void)mmio_.update(w, mask, value);
  return true;
}

bool AmdNavi2xHub::update_on_change(const HubReg& r, uint32_t mask, uint32_t value) {
  uint32_t w = 0;
  if (!word(r, &w)) [[unlikely]] return false;
  const uint32_t old = mmio_.read(w);
  if (old == kAllOnes) [[unlikely]] return false;
  const uint32_t next = (old & ~mask) | (value & mask);
  if (next != old) mmio_.write(w, next);
  return true;
}

bool AmdNavi2xHub::resolve_all(const HubReg* const* list, uint32_t count) const {
  for (uint32_t i = 0; i < count; ++i) {
    uint32_t w = 0;
    if (!word(*list[i], &w)) [[unlikely]] return false;
  }
  return true;
}

HubStatus AmdNavi2xHub::init(const HubConfig& c) {
  const HubRegs& H = regs_;
  if (c.fb_end < c.fb_start || c.gart_end < c.gart_start || (c.gart_start & 0xFFF) != 0 || c.vm_pages == 0 ||
      (c.gart_pde & 1) == 0) [[unlikely]] {
    return HubStatus::kBadArgument;
  }
  const HubReg* const required[] = {&H.context0_base_lo, &H.context0_base_hi, &H.context0_start_lo, &H.context0_start_hi,
                                    &H.context0_end_lo, &H.context0_end_hi, &H.fault_cntl2, &H.context0_cntl, &H.identity_low_lo,
                                    &H.identity_low_hi, &H.identity_high_lo, &H.identity_high_hi, &H.identity_offset_lo,
                                    &H.identity_offset_hi, &H.eng0_range_lo, &H.eng0_range_hi};
  const HubReg* const host_owned[] = {&H.agp_base, &H.agp_bot, &H.agp_top, &H.system_aperture_low, &H.system_aperture_high,
                                      &H.default_addr_lsb, &H.default_addr_msb, &H.fault_default_lo, &H.fault_default_hi,
                                      &H.l1_tlb_cntl, &H.l2_cntl, &H.l2_cntl2, &H.l2_cntl3, &H.l2_cntl4, &H.l2_cntl5};
  if (!resolve_all(required, sizeof(required) / sizeof(required[0]))) [[unlikely]] return HubStatus::kNotSupported;
  if (!c.virtual_function && !resolve_all(host_owned, sizeof(host_owned) / sizeof(host_owned[0]))) [[unlikely]] {
    return HubStatus::kNotSupported;
  }
  bool ok = true;
  // A virtual function's FB location copies are not posted by the BIOS (9.3): video-memory start and end >> 24.
  if (c.virtual_function && H.fb_location_base.present) {
    ok &= write(H.fb_location_base, lo32(c.fb_start >> 24));
    ok &= write(H.fb_location_top, lo32(c.fb_end >> 24));
  }
  // 1. GART aperture in context 0.
  ok &= write(H.context0_base_lo, lo32(c.gart_pde));
  ok &= write(H.context0_base_hi, hi32(c.gart_pde));
  ok &= write(H.context0_start_lo, lo32(c.gart_start >> 12));
  ok &= write(H.context0_start_hi, lo32(c.gart_start >> 44));
  ok &= write(H.context0_end_lo, lo32(c.gart_end >> 12));
  ok &= write(H.context0_end_hi, lo32(c.gart_end >> 44));
  // 2. System aperture (the host's on a virtual function), then the retry bits of PROTECTION_FAULT_CNTL2.
  if (!c.virtual_function) {
    ok &= write(H.agp_base, 0);
    ok &= write(H.agp_bot, lo32(c.agp_start >> 24));
    ok &= write(H.agp_top, lo32(c.agp_end >> 24));
    const uint64_t low = c.fb_start < c.agp_start ? c.fb_start : c.agp_start;
    const uint64_t high = c.fb_end > c.agp_end ? c.fb_end : c.agp_end;
    ok &= write(H.system_aperture_low, lo32(low >> 18));
    ok &= write(H.system_aperture_high, lo32(high >> 18));
    ok &= write(H.default_addr_lsb, lo32(c.scratch_page >> 12));
    ok &= write(H.default_addr_msb, lo32(c.scratch_page >> 44));
    ok &= write(H.fault_default_lo, lo32(c.dummy_page >> 12));
    ok &= write(H.fault_default_hi, lo32(c.dummy_page >> 44));
  }
  Placed cntl2;
  cntl2.set(gh::kGcvmL2ProtectionFaultCntl2_ActivePageMigrationPteReadRetry, 1);
  cntl2.set(gh::kGcvmL2ProtectionFaultCntl2_EnableRetryFaultInterrupt, 1);
  ok &= update(H.fault_cntl2, cntl2.mask, cntl2.value);
  if (!c.virtual_function) {
    // 3. L1 TLB.
    Placed l1;
    l1.set(gh::kGcmcVmMxL1TlbCntl_EnableL1Tlb, 1);
    l1.set(gh::kGcmcVmMxL1TlbCntl_SystemAccessMode, kSystemAccessMode);
    l1.set(gh::kGcmcVmMxL1TlbCntl_EnableAdvancedDriverModel, 1);
    l1.set(gh::kGcmcVmMxL1TlbCntl_SystemApertureUnmappedAccess, 0);
    l1.set(gh::kGcmcVmMxL1TlbCntl_Mtype, kMtypeUc);
    ok &= update(H.l1_tlb_cntl, l1.mask, l1.value);
    // 4. L2 cache.
    Placed l2;
    l2.set(gh::kGcvmL2Cntl_EnableL2Cache, 1);
    l2.set(gh::kGcvmL2Cntl_EnableL2FragmentProcessing, 0);
    l2.set(gh::kGcvmL2Cntl_EnableDefaultPageOutToSystemMemory, 1);
    l2.set(gh::kGcvmL2Cntl_L2Pde0CacheTagGenerationMode, 0);
    l2.set(gh::kGcvmL2Cntl_PdeFaultClassification, 0);
    l2.set(gh::kGcvmL2Cntl_Context1IdentityAccessMode, 1);
    l2.set(gh::kGcvmL2Cntl_IdentityModeFragmentSize, 0);
    ok &= update(H.l2_cntl, l2.mask, l2.value);
    Placed l2b;
    l2b.set(gh::kGcvmL2Cntl2_InvalidateAllL1Tlbs, 1);
    l2b.set(gh::kGcvmL2Cntl2_InvalidateL2Cache, 1);
    ok &= update(H.l2_cntl2, l2b.mask, l2b.value);
    Placed l3;
    l3.set(gh::kGcvmL2Cntl3_BankSelect, c.translate_further ? kBankSelectTranslateFurther : kBankSelect);
    l3.set(gh::kGcvmL2Cntl3_L2CacheBigkFragmentSize, c.translate_further ? kBigkFragmentSizeTranslateFurther : kBigkFragmentSize);
    ok &= update(H.l2_cntl3, l3.mask, l3.value);
    Placed l4;
    l4.set(gh::kGcvmL2Cntl4_VmcTapPdeRequestPhysical, 0);
    l4.set(gh::kGcvmL2Cntl4_VmcTapPteRequestPhysical, 0);
    ok &= update(H.l2_cntl4, l4.mask, l4.value);
    ok &= update(H.l2_cntl5, gh::kGcvmL2Cntl5_L2CacheSmallkFragmentSize.mask(), 0);
  }
  // 5. Context 0.
  Placed c0;
  c0.set(gh::kGcvmContext1Cntl_EnableContext, 1);
  c0.set(gh::kGcvmContext1Cntl_PageTableDepth, 0);
  c0.set(gh::kGcvmContext1Cntl_RetryPermissionOrInvalidPageFault, 0);
  ok &= update(H.context0_cntl, c0.mask, c0.value);
  // 6. Identity aperture off.
  ok &= write(H.identity_low_lo, 0xFFFFFFFFu);
  ok &= write(H.identity_low_hi, 0x0000000Fu);
  ok &= write(H.identity_high_lo, 0);
  ok &= write(H.identity_high_hi, 0);
  ok &= write(H.identity_offset_lo, 0);
  ok &= write(H.identity_offset_hi, 0);
  // 7. Contexts 1-15.
  const Placed cn = context_cntl(c.retry_faults);
  const uint64_t last_page = c.vm_pages - 1;
  uint32_t cntl0 = 0;
  ok &= word(H.context0_cntl, &cntl0);
  for (uint32_t n = 1; n < kHubVmids && ok; ++n) {
    (void)mmio_.update(cntl0 + n * H.context_cntl_distance, cn.mask, cn.value);
    const uint32_t pair = n * H.context_pair_distance;
    ok &= write(H.context0_start_lo, 0, pair);
    ok &= write(H.context0_start_hi, 0, pair);
    ok &= write(H.context0_end_lo, lo32(last_page), pair);
    ok &= write(H.context0_end_hi, hi32(last_page), pair);
  }
  // 8. Every invalidation engine covers the whole space.
  for (uint32_t e = 0; e < kHubEngines && ok; ++e) {
    ok &= write(H.eng0_range_lo, 0xFFFFFFFFu, e * H.engine_range_distance);
    ok &= write(H.eng0_range_hi, 0x1Fu, e * H.engine_range_distance);
  }
  return ok ? HubStatus::kOk : HubStatus::kNotSupported;
}

HubStatus AmdNavi2xHub::set_fault_defaults(bool enable) {
  const uint32_t defaults = fault_default_bits();
  const uint32_t value = enable ? defaults : kCrashBits;
  if (!update(regs_.fault_cntl, defaults | kCrashBits, value)) [[unlikely]] return HubStatus::kNotSupported;
  return HubStatus::kOk;
}

void AmdNavi2xHub::disable(bool virtual_function) {
  uint32_t cntl0 = 0;
  if (word(regs_.context0_cntl, &cntl0)) {
    for (uint32_t n = 0; n < kHubVmids; ++n) mmio_.write(cntl0 + n * regs_.context_cntl_distance, 0);
  }
  if (virtual_function) return;
  (void)update(regs_.l1_tlb_cntl, gh::kGcmcVmMxL1TlbCntl_EnableL1Tlb.mask() | gh::kGcmcVmMxL1TlbCntl_EnableAdvancedDriverModel.mask(), 0);
  (void)update(regs_.l2_cntl, gh::kGcvmL2Cntl_EnableL2Cache.mask(), 0);
  (void)write(regs_.l2_cntl3, 0);
}

HubStatus AmdNavi2xHub::flush(uint32_t vmid, uint32_t engine) {
  if (vmid >= kHubVmids || engine >= kHubEngines) [[unlikely]] return HubStatus::kBadArgument;
  uint32_t sem = 0, req = 0, ack = 0;
  if (!word(regs_.eng0_sem, &sem) || !word(regs_.eng0_req, &req) || !word(regs_.eng0_ack, &ack)) [[unlikely]] {
    return HubStatus::kNotSupported;
  }
  const uint32_t offset = engine * regs_.engine_distance;
  sem += offset;
  req += offset;
  ack += offset;
  const bool semaphore = regs_.kind == HubKind::kMm;   // 9.5: only the MMHUB uses the engine semaphore
  kernel::ScopedMutex hold(flush_lock_);
  uint32_t last = 0;
  if (semaphore) {
    // Reading the semaphore takes it: read until bit 0 reads 1.
    if (!mmio_.wait(sem, 1, 1, kHubPollIterations, &last)) [[unlikely]] return HubStatus::kSemaphoreTimeout;
    if (last == kAllOnes) [[unlikely]] return HubStatus::kDeviceLost;
  }
  mmio_.write(req, hub_flush_request(vmid));
  // GC 10.3: no read-back of the request register (9.5).
  HubStatus status = HubStatus::kOk;
  const uint32_t bit = 1u << vmid;
  if (!mmio_.wait(ack, bit, bit, kHubPollIterations, &last)) [[unlikely]] {
    status = HubStatus::kAckTimeout;
  } else if (last == kAllOnes) [[unlikely]] {
    status = HubStatus::kDeviceLost;
  }
  if (semaphore) mmio_.write(sem, 0);
  return status;
}

HubStatus AmdNavi2xHub::set_context_base(uint32_t vmid, uint64_t pde) {
  // 9.2: bits 63:48 and 5:0 of a directory address clear; bit 0 of the entry is VALID.
  constexpr uint64_t kBadBits = 0xFFFF000000000000ull | 0x3Eull;
  if (vmid >= kHubVmids || (pde & kBadBits) != 0) [[unlikely]] return HubStatus::kBadArgument;
  const uint32_t pair = vmid * regs_.context_pair_distance;
  kernel::ScopedMutex hold(flush_lock_);
  if (!write(regs_.context0_base_lo, lo32(pde), pair) || !write(regs_.context0_base_hi, hi32(pde), pair)) [[unlikely]] {
    return HubStatus::kNotSupported;
  }
  return HubStatus::kOk;
}

HubStatus AmdNavi2xHub::read_fault(HubFault* fault) {
  uint32_t raw = 0;
  if (!read(regs_.fault_status, &raw)) [[unlikely]] return HubStatus::kNotSupported;
  if (raw == kAllOnes) [[unlikely]] return HubStatus::kDeviceLost;
  *fault = decode_hub_fault(raw);
  const reg::Field clear = gh::kGcvmL2ProtectionFaultCntl_ClearProtectionFaultStatusAddr;
  if (!update(regs_.fault_cntl, clear.mask(), clear.place(1))) [[unlikely]] return HubStatus::kNotSupported;
  return HubStatus::kOk;
}

// --- GFXHUB only ---------------------------------------------------------------------------------------------------------------------

HubStatus AmdNavi2xHub::program_utcl2_harvest(uint32_t shader_arrays, uint32_t* mask) {
  if (regs_.kind != HubKind::kGfx) [[unlikely]] return HubStatus::kNotSupported;
  if (shader_arrays == 0 || shader_arrays > 16) [[unlikely]] return HubStatus::kBadArgument;
  uint32_t cc = 0, user = 0;
  if (!read(hr(gh::kCcGcSaUnitDisable), &cc) || !read(hr(gh::kGcUserSaUnitDisable), &user)) [[unlikely]] return HubStatus::kNotSupported;
  if (cc == kAllOnes && user == kAllOnes) [[unlikely]] return HubStatus::kDeviceLost;
  const uint32_t limit = (1u << shader_arrays) - 1;
  const uint32_t disabled = (gh::kCcGcSaUnitDisable_SaDisable.take(cc) | gh::kGcUserSaUnitDisable_SaDisable.take(user)) & limit;
  uint32_t bypass = 0;
  for (uint32_t sa = 0; sa < shader_arrays; ++sa) {
    // Two bypass groups per SA: 3 << 2i when SA i is disabled.
    bypass |= ((disabled >> sa) & 1u) * (3u << (2 * sa));
  }
  if (!write(hr(gh::kGcutcl2HarvestBypassGroupsYellowCarp), bypass)) [[unlikely]] return HubStatus::kNotSupported;
  *mask = bypass;
  return HubStatus::kOk;
}

HubStatus AmdNavi2xHub::halt() {
  if (regs_.kind != HubKind::kGfx) [[unlikely]] return HubStatus::kNotSupported;
  HubStatus status = set_fault_defaults(false);
  if (status != HubStatus::kOk) [[unlikely]] return status;
  for (uint32_t n = 1; n < kHubVmids; ++n) {
    const uint32_t pair = n * regs_.context_pair_distance;
    bool ok = write(regs_.context0_start_lo, 0xFFFFFFFFu, pair);
    ok &= write(regs_.context0_start_hi, 0xFFFFFFFFu, pair);
    ok &= write(regs_.context0_end_lo, 0, pair);
    ok &= write(regs_.context0_end_hi, 0, pair);
    if (!ok) [[unlikely]] return HubStatus::kNotSupported;
  }
  uint32_t status2 = 0;
  if (!word(hr(gh::kGrbmStatus2), &status2)) [[unlikely]] return HubStatus::kNotSupported;
  const uint32_t busy = gh::kGrbmStatus2_EaBusy.mask() | gh::kGrbmStatus2_EaLinkBusy.mask();
  for (uint32_t poll = 0;; ++poll) {
    const uint32_t value = mmio_.read(status2);
    if (value == kAllOnes) [[unlikely]] return HubStatus::kDeviceLost;
    if ((value & busy) == 0) return HubStatus::kOk;
    if (poll + 1 >= kHaltPolls) [[unlikely]] return HubStatus::kBusyTimeout;
    mmio_.time().delay_us(kHaltPollIntervalUs);
  }
}

HubStatus AmdNavi2xHub::save(HubSaveArea* area) {
  if (regs_.kind != HubKind::kGfx) [[unlikely]] return HubStatus::kNotSupported;
  HubSaveArea out;
  bool ok = true;
  for (uint32_t i = 0; i < HubSaveArea::kGlobalRegisters; ++i) ok &= read(hr(kSaveGlobals[i]), &out.global[i]);
  uint32_t cntl0 = 0;
  ok &= word(regs_.context0_cntl, &cntl0);
  for (uint32_t n = 0; n < kHubVmids && ok; ++n) {
    const uint32_t pair = n * regs_.context_pair_distance;
    uint32_t* c = out.context[n];
    c[0] = mmio_.read(cntl0 + n * regs_.context_cntl_distance);
    ok &= read(regs_.context0_base_lo, &c[1], pair);
    ok &= read(regs_.context0_base_hi, &c[2], pair);
    ok &= read(regs_.context0_start_lo, &c[3], pair);
    ok &= read(regs_.context0_start_hi, &c[4], pair);
    ok &= read(regs_.context0_end_lo, &c[5], pair);
    ok &= read(regs_.context0_end_hi, &c[6], pair);
  }
  ok &= read(regs_.l1_tlb_cntl, &out.l1_tlb_cntl);
  if (!ok) [[unlikely]] return HubStatus::kNotSupported;
  if (out.global[0] == kAllOnes && out.l1_tlb_cntl == kAllOnes) [[unlikely]] return HubStatus::kDeviceLost;
  out.valid = true;
  *area = out;
  return HubStatus::kOk;
}

HubStatus AmdNavi2xHub::restore(const HubSaveArea& area, uint64_t fb_start, uint64_t fb_end) {
  if (regs_.kind != HubKind::kGfx) [[unlikely]] return HubStatus::kNotSupported;
  if (!area.valid || fb_end < fb_start) [[unlikely]] return HubStatus::kBadArgument;
  uint32_t cntl0 = 0;
  if (!word(regs_.context0_cntl, &cntl0)) [[unlikely]] return HubStatus::kNotSupported;
  bool ok = true;
  for (uint32_t i = 0; i < HubSaveArea::kGlobalRegisters; ++i) ok &= write(hr(kSaveGlobals[i]), area.global[i]);
  for (uint32_t n = 0; n < kHubVmids && ok; ++n) {
    const uint32_t pair = n * regs_.context_pair_distance;
    const uint32_t* c = area.context[n];
    mmio_.write(cntl0 + n * regs_.context_cntl_distance, c[0]);
    ok &= write(regs_.context0_base_lo, c[1], pair);
    ok &= write(regs_.context0_base_hi, c[2], pair);
    ok &= write(regs_.context0_start_lo, c[3], pair);
    ok &= write(regs_.context0_start_hi, c[4], pair);
    ok &= write(regs_.context0_end_lo, c[5], pair);
    ok &= write(regs_.context0_end_hi, c[6], pair);
  }
  ok &= write(regs_.fb_location_base, lo32(fb_start >> 24));
  ok &= write(regs_.fb_location_top, lo32(fb_end >> 24));
  ok &= write(regs_.l1_tlb_cntl, area.l1_tlb_cntl);
  return ok ? HubStatus::kOk : HubStatus::kNotSupported;
}

// --- MMHUB only ----------------------------------------------------------------------------------------------------------------------

HubStatus AmdNavi2xHub::set_medium_grain_gating(bool gate) {
  if (regs_.kind != HubKind::kMm) [[unlikely]] return HubStatus::kNotSupported;
  const bool v23 = &regs_ == &kMmhub23;
  // The six DISABLE_*_CG bits [7:2] sit at the same place in both DAGB0_CNTL_MISC2 locations.
  static_assert(m21::kDagb0CntlMisc2SiennaCichlid_DisableWrreqCg.shift == m23::kDagb0CntlMisc2_DisableWrreqCg.shift);
  constexpr uint32_t kDagbBits = m23::kDagb0CntlMisc2_DisableWrreqCg.mask() | m23::kDagb0CntlMisc2_DisableWrretCg.mask() |
                                 m23::kDagb0CntlMisc2_DisableRdreqCg.mask() | m23::kDagb0CntlMisc2_DisableRdretCg.mask() |
                                 m23::kDagb0CntlMisc2_DisableTlbwrCg.mask() | m23::kDagb0CntlMisc2_DisableTlbrdCg.mask();
  bool ok = true;
  if (v23) {
    const uint32_t soft = m23::kMmAtcL2CgttClkCtrl_SoftOverride.mask();
    ok &= update_on_change(hr(m23::kMmAtcL2CgttClkCtrl), soft, gate ? 0 : soft);
    ok &= update_on_change(hr(m23::kDagb0CntlMisc2), kDagbBits, gate ? 0 : kDagbBits);
  } else {
    ok &= update_on_change(hr(m21::kDagb0CntlMisc2SiennaCichlid), kDagbBits, gate ? 0 : kDagbBits);
  }
  return ok ? HubStatus::kOk : HubStatus::kDeviceLost;
}

HubStatus AmdNavi2xHub::set_light_sleep(bool enable) {
  if (&regs_ != &kMmhub23) [[unlikely]] return HubStatus::kNotSupported;   // no MMHUB light sleep on 2.1 (9.3)
  static_assert(m23::kDagb0WrCgttClkCtrl_LsOverride.shift == m23::kDagb0RdCgttClkCtrl_LsOverride.shift &&
                m23::kDagb0WrCgttClkCtrl_LsOverrideRegister.shift == m23::kDagb0RdCgttClkCtrl_LsOverrideRegister.shift);
  constexpr uint32_t kLs = m23::kDagb0WrCgttClkCtrl_LsOverride.mask() | m23::kDagb0WrCgttClkCtrl_LsOverrideWrite.mask() |
                           m23::kDagb0WrCgttClkCtrl_LsOverrideRead.mask() | m23::kDagb0WrCgttClkCtrl_LsOverrideReturn.mask() |
                           m23::kDagb0WrCgttClkCtrl_LsOverrideRegister.mask();
  const uint32_t mgls = m23::kMmAtcL2CgttClkCtrl_MglsOverride.mask();
  bool ok = update_on_change(hr(m23::kMmAtcL2CgttClkCtrl), mgls, enable ? 0 : mgls);
  ok &= update_on_change(hr(m23::kDagb0WrCgttClkCtrl), kLs, enable ? 0 : kLs);
  ok &= update_on_change(hr(m23::kDagb0RdCgttClkCtrl), kLs, enable ? 0 : kLs);
  return ok ? HubStatus::kOk : HubStatus::kDeviceLost;
}

}  // namespace hardware::amd_navi2x
