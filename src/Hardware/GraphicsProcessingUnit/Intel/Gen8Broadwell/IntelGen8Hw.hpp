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

// Registers and values the main document (docs/Hardware/Intel/Gen8Broadwell.md, sections 5 to 16) names that the generated Registers
// companion (IntelGen8Registers.hpp) does not carry: the ones outside the kernel's GT headers (the interrupt master and banks, the
// capability and power-context registers, the global chicken registers of 5.7) and the values of the sequences. Everything else comes
// from the generated header.
#pragma once
#include <stdint.h>

namespace hardware::intel_gen8::hw {

// A masked register (section 5): bits 31:16 enable bits 15:0.
constexpr uint32_t masked_set(uint32_t bits) { return (bits << 16) | bits; }
constexpr uint32_t masked_clear(uint32_t bits) { return bits << 16; }
constexpr uint32_t masked_field(uint32_t mask, uint32_t value) { return (mask << 16) | (value & mask); }

// ---------------------------------------------------------------- 5.2 address manager
inline constexpr uint32_t kHswGttCacheEn = 0x4024;
inline constexpr uint32_t kGttCacheAllOn = 0xf0007fff;
inline constexpr uint32_t kL3LraBroadwell = 0x67f1427f, kL3LraCherryview = 0x5ff101ff;
inline constexpr uint32_t kGamEcochkSolVfArbitration = 1u << 6;     // GAM_ECOCHK bit 6
inline constexpr uint32_t kTileCtl = 0x101000;

// ---------------------------------------------------------------- 5.3 interrupts
inline constexpr uint32_t kMasterIrq = 0x44200;
inline constexpr uint32_t kMasterIrqEnable = 1u << 31;
inline constexpr uint32_t kGtIsr0 = 0x44300, kGtBankStride = 0x10;   // ISR +0, IMR +4, IIR +8, IER +0xc
inline constexpr uint32_t kPcuIsr = 0x444e0;
inline constexpr uint32_t kVlvIer = 0x1820a0, kVlvIir = 0x1820a4;
inline constexpr uint32_t kDePipeIsr0 = 0x44400, kDePipeStride = 0x10, kDePortIsr = 0x44440, kDeMiscIsr = 0x44460;   // Broadwell
inline constexpr uint32_t kBankImr = 0x4, kBankIir = 0x8, kBankIer = 0xc;   // inside a bank of ISR, IMR, IIR, IER
inline constexpr uint32_t kBroadwellPipes = 3;
// GEN8_MASTER_IRQ summary bits (14.1).
inline constexpr uint32_t kMasterPcu = 1u << 30, kMasterDePch = 1u << 23, kMasterDeMisc = 1u << 22, kMasterDePort = 1u << 20;
inline constexpr uint32_t kMasterDePipeA = 1u << 16;   // B 17, C 18
inline constexpr uint32_t kMasterVecs = 1u << 6, kMasterGuc = 1u << 5, kMasterPm = 1u << 4, kMasterVcs1 = 1u << 3, kMasterVcs0 = 1u << 2;
inline constexpr uint32_t kMasterBcs = 1u << 1, kMasterRcs = 1u << 0;
inline constexpr uint32_t kMasterGtBits = 0x7f;
// Engine event bits inside an engine's 16-bit field (14.2).
inline constexpr uint16_t kEngineUser = 1u << 0, kEngineError = 1u << 3, kEngineContextSwitch = 1u << 8, kEngineSemaphore = 1u << 11;
inline constexpr uint16_t kEngineWanted = kEngineUser | kEngineError | kEngineContextSwitch | kEngineSemaphore;   // 0x0909 (14.3 step 3)
inline constexpr uint16_t kEngineAlways = kEngineError | kEngineContextSwitch | kEngineSemaphore;                 // 14.3 step 5
// PM event bits of bank 2 and PMINTRMSK (14.2).
inline constexpr uint16_t kPmDownEi = 1u << 1, kPmUpEi = 1u << 2, kPmDownThreshold = 1u << 4, kPmUpThreshold = 1u << 5;
inline constexpr uint16_t kPmDownTimeout = 1u << 6;

// ---------------------------------------------------------------- 5.7 clock gating and chicken registers
inline constexpr uint32_t kUcgctl1EuTcClockGateDisable = 1u << 16;   // Broadwell
inline constexpr uint32_t kUcgctl1CsClockGateDisable = 1u << 7;      // Cherryview
inline constexpr uint32_t kMisccpctlDopClockGateEnable = 1u << 0;
inline constexpr uint32_t kUcgctl6SdeClockGateDisable = 1u << 14;
inline constexpr uint32_t kFfThreadMode = 0x20a0;
inline constexpr uint32_t kFfThreadModeDsRefCountFfme = 1u << 19, kFfThreadModeVsRefCountFfme = 1u << 15;
inline constexpr uint32_t kRcsPsmiCtl = 0x2050;
inline constexpr uint32_t kPsmiSemaIdleMsgDisableSet = 0x10001000;   // masked set of bit 12
inline constexpr uint32_t kL3sqcreg1CreditsMask = 0x00ffc000;       // bits 23:14
inline constexpr uint32_t kL3sqcreg1GeneralShift = 19, kL3sqcreg1HighShift = 14;
inline constexpr uint32_t kL3sqcreg4FlushCoherentLines = 1u << 21;
inline constexpr uint32_t kIdicrHashMaskEdram = 0xfu << 16;

// Render-context registers (5.7, 16.1).
inline constexpr uint32_t kRcsInstpm = 0x20c0, kRcsMiMode = 0x209c;
inline constexpr uint32_t kInstpmForceOrdering = 1u << 7, kInstpmConstantBufferOffsetDisable = 1u << 6;
inline constexpr uint32_t kMiModeAsyncFlipPerfDisable = 1u << 14;
inline constexpr uint32_t kRowChickenPartialInstShootdownDisable = 1u << 8, kRowChickenStallDopGatingDisable = 1u << 5;
inline constexpr uint32_t kRowChicken2DopClockGatingDisable = 1u << 0;
inline constexpr uint32_t kHdcForceNonCoherent = 1u << 4, kHdcForceCsrNonCoherent = 1u << 5;
inline constexpr uint32_t kHdcDoNotFetchWhenMasked = 1u << 11, kHdcFenceDestToSlmDisable = 1u << 14;
inline constexpr uint32_t kCacheMode0HizRawStallOptDisable = 1u << 2;
inline constexpr uint32_t kCacheMode1Stc4x4OptDisable = 1u << 6;
inline constexpr uint32_t kCacheMode1NpPmaFixEnable = 1u << 11, kCacheMode1NpEarlyZFailsDisable = 1u << 13;
inline constexpr uint32_t kGtModeHashing16x4 = 0x02800200;           // field bits 9 and 7 = bit 9 only
inline constexpr uint32_t kHalfSliceChicken3SamplerPowerBypassDisable = 1u << 1;
inline constexpr uint32_t kHizChicken8x8In1x = 1u << 15;

// ---------------------------------------------------------------- 5.9 capabilities
inline constexpr uint32_t kHswEdramCap = 0x120010;
inline constexpr uint32_t kEdramPresent = 1u << 0;
inline constexpr uint64_t kEdramBytes = 128ull << 20;

// ---------------------------------------------------------------- 5.6 power
inline constexpr uint32_t kRpStateCap = 0x145998;
inline constexpr uint32_t kPcbr = 0x182120;
inline constexpr uint32_t kPcbrAddressMask = 0xfffff000;
// 15.1 RC6.
inline constexpr uint32_t kRcControl = 0xa090, kRcState = 0xa094, kRc6WakeRateLimit = 0xa09c, kRcEvaluationInterval = 0xa0a8;
inline constexpr uint32_t kRcIdleHysteresis = 0xa0ac, kRcSleep = 0xa0b0, kRc6Threshold = 0xa0b8, kRc6CtxInfo = 0x8504;
inline constexpr uint32_t kVlvCounterControl = 0x138104, kGtGfxRc6 = 0x138108, kChvMediaRc6 = 0x13810c;
inline constexpr uint32_t kRc6WakeRateLimitValue = 40u << 16;          // 0x00280000
inline constexpr uint32_t kRcEvaluationIntervalValue = 125000, kRcIdleHysteresisValue = 25, kMaxIdleValue = 10;
inline constexpr uint32_t kRc6ThresholdBroadwell = 625, kRc6ThresholdCherryview = 0x186;
inline constexpr uint32_t kChvCounterControlEnable = 0x80038003;       // masked set of bits 15, 1, 0
inline constexpr uint32_t kRcControlBusyBroadwell = 0x90040000;        // hardware enable, timeout mode, RC6 enable (not used: see 15.1)
inline constexpr uint32_t kRcControlCherryview = 0x10000000;           // timeout mode: the Punit decides
inline constexpr uint32_t kRcControlRc6Enable = 0x00040000;            // manual entry (Broadwell)
inline constexpr uint32_t kRcStateRc6 = 4u << 16;                      // software request for RC6
inline constexpr uint64_t kChvPowerContextBytes = 32 * 1024;
// 15.2 RPS.
inline constexpr uint32_t kRpnSwReq = 0xa008, kRcVideoFreq = 0xa00c, kRpDownTimeout = 0xa010, kRpInterruptLimits = 0xa014;
inline constexpr uint32_t kRpStat1 = 0xa01c, kRpControl = 0xa024, kRpUpThreshold = 0xa02c, kRpDownThreshold = 0xa030;
inline constexpr uint32_t kRpUpEi = 0xa068, kRpDownEi = 0xa06c, kRpIdleHysteresis = 0xa070, kPmIntrMsk = 0xa168;
inline constexpr uint32_t kPmIntrMskRedirect = 1u << 31;               // must stay 0 on Gen8
inline constexpr uint32_t kRpControlPowerMode = 0x00000d92;            // media turbo, HW normal, is-graphics, enable, busy/idle average
inline constexpr uint32_t kRpControlCherryview = 0x00000592;           // the same without media turbo (Cherryview step 4)
inline constexpr uint32_t kRpIdleHysteresisValue = 10;
inline constexpr uint32_t kChvRpDownTimeout = 1000000, kChvRpUpThreshold = 59400, kChvRpDownThreshold = 245000;
inline constexpr uint32_t kChvRpUpEi = 66000, kChvRpDownEi = 350000;
inline constexpr uint32_t kUpIntervalLowUs = 16000, kUpIntervalMidUs = 13000, kUpIntervalHighUs = 10000, kDownIntervalUs = 32000;
inline constexpr uint32_t kUpThresholdPercent = 95, kDownThresholdPercent = 85;
inline constexpr uint32_t kRpsUnitNs = 1280;                           // 16 ticks of the 12.5 MHz timestamp
// Cherryview Punit (port 0x04) and CCK (port 0x14) registers of 15.2.
inline constexpr uint32_t kPunitBias = 0x04, kPunitBiasValue = 0x0f, kPunitRequest = 0xd4, kPunitStatus = 0xd8, kPunitRpe = 0xdf;
inline constexpr uint32_t kPunitFuse = 0x136, kPunitMin = 0x137, kPunitGpllEnabled = 1u << 4;
inline constexpr uint32_t kCckHpll = 0x08, kCckCz = 0x62, kCckGpll = 0x67;
inline constexpr uint32_t kHpllVcoMhz[4] = {800, 1600, 2000, 2400};

// ---------------------------------------------------------------- 10 submission
inline constexpr uint32_t kPphwspScratchOffset = 0xd0;        // 10.5: the per-process status page's scratch dword (byte 0xd0)
inline constexpr uint32_t kHwspSequenceOffset = 0x100;        // 10.8: dword 0x40 of a status page holds the timeline's sequence number
inline constexpr uint32_t kHwspPreemptOffset = 0xc8;          // 10.8 step 6: dword 0x32 of the engine status page, the busy-wait word
inline constexpr uint32_t kIndirectCtxOffsetGen8 = 0x17;      // INDIRECT_CTX_OFFSET bits 15:6

// MI commands (10.8 table).
inline constexpr uint32_t kMiNoop = 0x00000000;
inline constexpr uint32_t kMiUserInterrupt = 0x01000000;
inline constexpr uint32_t kMiArbCheck = 0x02800000;
inline constexpr uint32_t kMiArbOnOff = 0x04000000, kMiArbEnable = 1u << 0;
inline constexpr uint32_t kMiBatchBufferEnd = 0x05000000;
inline constexpr uint32_t kMiSemaphoreWait = 0x0e000002;
inline constexpr uint32_t kMiSemaphoreGgtt = 1u << 22, kMiSemaphorePoll = 1u << 15, kMiSemaphoreEqual = 4u << 12;
inline constexpr uint32_t kMiStoreDataImm = 0x10000002;
inline constexpr uint32_t kMiLoadRegisterImm = 0x11000000, kMiLriForcePosted = 1u << 12;
inline constexpr uint32_t kMiStoreRegisterMem = 0x12000002;
inline constexpr uint32_t kMiFlushDw = 0x13000002;
inline constexpr uint32_t kMiLoadRegisterMem = 0x14800002;
inline constexpr uint32_t kMiBatchBufferStart = 0x18800001;
inline constexpr uint32_t kMiGgtt = 1u << 22;                 // the GGTT bit of the store / load / semaphore commands
inline constexpr uint32_t kMiBatchPpgtt = 1u << 8;
inline constexpr uint32_t kMiFlushDwStoreIndex = 1u << 21, kMiFlushDwInvalidateTlb = 1u << 18, kMiFlushDwStoreDword = 1u << 14;
inline constexpr uint32_t kMiFlushDwInvalidateVideo = 1u << 7, kMiFlushDwAddressGgtt = 1u << 2;
constexpr uint32_t mi_lri_header(uint32_t count, bool posted) {
  return kMiLoadRegisterImm | (2 * count - 1) | (posted ? kMiLriForcePosted : 0u);
}

// ---------------------------------------------------------------- 11 render state
inline constexpr uint32_t kPipeControl = 0x7a000004;   // 6 dwords
inline constexpr uint32_t kPipelineSelect = 0x69040000;
inline constexpr uint32_t kCcStatePointers = 0x780e0000;   // 3DSTATE_CC_STATE_POINTERS, 2 dwords
inline constexpr uint32_t kL3cntlreg = 0x7034;

}  // namespace hardware::intel_gen8::hw
