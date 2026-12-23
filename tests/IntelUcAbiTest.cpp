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

// The generated constant headers of the GuC/HuC/GSC unit (IntelUcAbi.hpp, IntelUcRegisters.hpp, written by generate_abi.py from
// docs/Hardware/Intel/GuCHuC.Abi.md and GuCHuC.md 5): values checked against the documents by hand, so a generator that misreads a table
// is caught, plus the HXG and KLV word helpers (IntelUcMessage.hpp).
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcAbi.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcMessage.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcRegisters.hpp"

using namespace hardware::intel_uc;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

bool same(const char* a, const char* b) { return a && b && strcmp(a, b) == 0; }

void test_abi() {
  using namespace abi;
  CHECK(kActionHost2gucSelfCfg == 0x0508 && kActionHost2gucControlCtb == 0x4509 && kActionGetHwconfig == 0x4100);
  CHECK(kActionAuthenticateHuc == 0x4000 && kActionRegisterContext == 0x4502 && kActionDeregisterContextDone == 0x4600);
  CHECK(kActionClientSoftReset == 0x5507 && kActionVf2gucVfReset == 0x5507);   // two names, one value
  CHECK(kActionTlbInvalidationDone == 0x7001 && kActionNotifyException == 0x8005 && kActionTestG2gRecv == 0xF002);
  CHECK(kActionHost2gucPcSlpcRequest == 0x3003 && kActionHost2gucSetupPcGucrc == 0x3004 && kActionV69SetContextPriority == 0x1005);
  CHECK(same(action_name(0x550E), "OPT_IN_FEATURE_KLV") && same(action_name(0x4601), "REGISTER_CONTEXT_MULTI_LRC") && action_name(0x1234) == nullptr);
  CHECK(sizeof(kActionNames) / sizeof(kActionNames[0]) == 81);
  CHECK(kErrorVfMigrated == 0x0107 && kErrorGenericFail == 0xF000 && same(error_name(0x0301), "CTB_FULL"));
  CHECK(kLoadReady == 0xF0 && kLoadInitDataInvalid == 0x71 && kLoadKlvWorkaroundInitError == 0x75 && kLoadInvalidFtrFlag == 0x76);
  CHECK(same(load_status_name(0x74), "INIT_MMIO_SAVE_RESTORE_INVALID"));
  CHECK(kBootRomRsaFailed == 0x50 && kBootRomJumpPassed == 0x76 && kBootRomNoKeyFound == 0x13 && same(boot_rom_status_name(0x7E), "EXCEPTION"));
  CHECK(kSlpcParamGlobalMinGtUnsliceFreqMhz == 6 && kSlpcParamGlobalMaxGtUnsliceFreqMhz == 7 && kSlpcParamStrategies == 0x1A);
  CHECK(kSlpcParamPowerProfile == 0x1B && kSlpcParamIgnoreEfficientFrequency == 0x1C && kSlpcParamSetIbcVersion == 0x1D);
  CHECK(kSlpcEventQueryTaskState == 5 && kSlpcEventParameterUnset == 7 && kSlpcStateRunning == 3 && kSlpcStateError == 5);
  CHECK(kSlpcRcModeGucrcDynamicHysteresis == 3 && kSlpcMediaRatioFixedOneToTwo == 2);
  CHECK(kLicGmdId == 4 && kLfdBinarySchemaFormat == 0x6000 && kLfdOsOsidLin == 2);
  CHECK(kHwconfigMaxSlicesSupported == 1 && kHwconfigNumXecu == 0x53 && kHwconfigMemoryTypeGddr6 == 4 && kHwconfigCacheTypeEdram == 2);
  CHECK(same(hwconfig_key_name(0x19), "MAX_VCS"));
  CHECK(kKlvSelfCfgH2gCtbAddr == 0x0902 && kKlvLengthSelfCfgH2gCtbAddr == 2 && kKlvSelfCfgG2hCtbSize == 0x0907 && kKlvLengthSelfCfgG2hCtbSize == 1);
  CHECK(kKlvSchedulingPoliciesRenderComputeYield == 0x1001 && kKlvLengthSchedulingPoliciesRenderComputeYield == 2);
  CHECK(kKlvOptInFeatureExtCatErrType == 0x4001 && kKlvLengthOptInFeatureExtCatErrType == 0);
  CHECK(kKlvContextPoliciesKlvIdPreemptionTimeout == 0x2002 && kKlvLengthContextPoliciesKlvIdPreemptionTimeout == -1);
  CHECK(kKlvWaKlvRemapRangedTlbInv == 0x900F && kKlvVgtPolicyEngineGroupConfig == 0x8004 && kKlvLengthVgtPolicyEngineGroupConfig == -1);
  CHECK(kSriovGucRelayErrorMessageSize == 0x5A && kSriovVfxpfTestloopOpcodeEcho == 0xE);
}

void test_registers() {
  using namespace reg;
  CHECK(kGucStatus == 0xC000 && kGucStatus_Ukernel.shift == 8 && kGucStatus_Ukernel.bits == 8 && kGucStatus_Bootrom.shift == 1 && kGucStatus_Bootrom.bits == 7);
  CHECK(kGucStatus_AuthStatus.shift == 30 && kGucStatus_AuthStatus.bits == 2 && kGucStatus_MiaInReset.mask() == 1);
  CHECK(kSoftScratch(0) == 0xC180 && kSoftScratch(15) == 0xC1BC && kSoftScratchCount == 16);
  CHECK(kUosRsaScratch(63) == 0xC2FC && kUosRsaScratchCount == 64);
  CHECK(kDmaAddr0Low == 0xC300 && kDmaCopySize == 0xC310 && kDmaCtrl == 0xC314 && kDmaCtrl_HucUkernel.mask() == 0x200 && kDmaCtrl_UosMove.mask() == 0x10);
  CHECK(kDmaGucWopcmOffset == 0xC340 && kGucWopcmSize == 0xC050 && kGucWopcmSize_Locked.mask() == 1 && kDmaGucWopcmOffset_HucLoadingAgent.mask() == 2);
  CHECK(kGucShimControl == 0xC064 && kGucShimControl_MocsIndex.shift == 24 && kGucShimControl_MocsIndex.bits == 4);
  CHECK(kGucShimControl2_GscLoadsHuc.mask() == (1u << 30) && kGucShimControl2_GucIsPrivileged.mask() == (1u << 29));
  CHECK(kGucPmtimestampLo == 0xC3E8 && kGucPmtimestampHi == 0xC3EC);
  CHECK(kVfSwFlag(0) == 0x190240 && kVfSwFlag(3) == 0x19024C && kMedVfSwFlag(1) == 0x190314);
  CHECK(kGucHostInterrupt == 0x1901F0 && kMedGucHostInterrupt == 0x190304 && kGucSendInterrupt == 0xC4C8);
  CHECK(kDrbregl(255) == 0x1000 + 8 * 255 && kDrbregu(1) == 0x100C && kGtcr == 0x4274 && kGucTlbInvCr == 0xCEE8);
  CHECK(kPvcGucTlbInvDesc1_Invalidate.mask() == 0x40 && kMainGamctrlMode == 0xEF00);
  CHECK(kHeciHCsr == 0x4 && kHeciHCsr_Rst.mask() == 0x10 && kHeciFwsts1 == 0xC40 && kHeciFwsts1_InitComplete.mask() == 0x200);
  CHECK(kHeciFwsts1_CurrentState.mask() == 0xF && kHeciFwsts5 == 0xC68 && kHeciFwsts5_HucAuthDone.mask() == (1u << 19) && kHeciFwsts6 == 0xC6C);
  CHECK(kHeciFwsts3 == 0xC60 && kHeciFwsts4 == 0xC64 && kHeciHGs1 == 0xC4C && kGsciTimerStatus == 0x11CA28 && kHucStatus2_HucFwVerified.mask() == 0x80);
  CHECK(kGdrst == 0x941C && kPmintrmsk == 0xA168 && kMisccpctl == 0x9424 && kGtIntrDw(1) == 0x19001C);
  CHECK(kGucSgIntrEnable == 0x190038 && kGucSgIntrMask == 0x1900E8 && kGunitGscIntrEnable == 0x190044 && kHeci2RsvdIntrMask == 0x1900E4);
  CHECK(kIntrIdentityReg(0) == 0x190060 && kGtPmConfig == 0x13816C && kGucAratC6dis == 0xA178 && kGucSemIntrEnables == 0xC71C);
}

void test_messages() {
  const uint32_t request = hxg_request(HxgType::Request, 0x4100, 0);
  CHECK(request == 0x00004100);
  CHECK(hxg_request(HxgType::FastRequest, 0x1000, 0x123) == ((2u << 28) | (0x123u << 16) | 0x1000));
  CHECK(hxg_request(HxgType::Event, 0x8003, 0, HxgOrigin::Guc) == 0x90008003);
  CHECK(hxg_origin(0xF0000005) == HxgOrigin::Guc && hxg_type(0xF0000005) == HxgType::ResponseSuccess && hxg_success_data0(0xF0000005) == 5);
  CHECK(hxg_type(0xE0230107) == HxgType::ResponseFailure && hxg_failure_error(0xE0230107) == 0x107 && hxg_failure_hint(0xE0230107) == 0x023);
  CHECK(hxg_type(0xB0000001) == HxgType::NoResponseBusy && hxg_type(0xD0000000) == HxgType::NoResponseRetry);
  CHECK(hxg_action(0x0FFF4509) == 0x4509 && hxg_request_data0(0x0FFF4509) == 0xFFF);
  CHECK(hxg_header(HxgOrigin::Host, HxgType::Request, 0xFFFFFFFF) == 0x0FFFFFFF);   // aux cannot spill into type or origin
  CHECK(klv_header(0x0902, 2) == 0x09020002 && klv_key(0x09020002) == 0x0902 && klv_length(0x09020002) == 2);
  CHECK(hxg_is_response(HxgType::ResponseFailure) && !hxg_is_response(HxgType::NoResponseBusy));
}

}  // namespace

int main() {
  test_abi();
  test_registers();
  test_messages();
  if (g_failed) {
    printf("IntelUcAbiTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelUcAbiTest: all passed\n");
  return 0;
}
