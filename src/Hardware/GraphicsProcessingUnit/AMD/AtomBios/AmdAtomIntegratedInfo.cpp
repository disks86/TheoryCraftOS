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

#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomIntegratedInfo.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomLayoutLegacy.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomMasterTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomTableReader.hpp"

namespace hardware::amd_atom {

namespace {

namespace v1 = legacy::ATOM_INTEGRATED_SYSTEM_INFO;
namespace v2 = legacy::ATOM_INTEGRATED_SYSTEM_INFO_V2;
namespace v5 = legacy::ATOM_INTEGRATED_SYSTEM_INFO_V5;
namespace v6 = legacy::ATOM_INTEGRATED_SYSTEM_INFO_V6;
namespace v7 = legacy::ATOM_INTEGRATED_SYSTEM_INFO_V1_7;
namespace v8 = legacy::ATOM_INTEGRATED_SYSTEM_INFO_V1_8;
namespace v9 = legacy::ATOM_INTEGRATED_SYSTEM_INFO_V1_9;
namespace v10 = legacy::ATOM_INTEGRATED_SYSTEM_INFO_V1_10;
namespace cv = legacy::ATOM_CLK_VOLT_CAPABILITY;
namespace cv2 = legacy::ATOM_CLK_VOLT_CAPABILITY_V2;
namespace sclk = legacy::ATOM_AVAILABLE_SCLK_LIST;
namespace tdp = legacy::ATOM_TDP_CONFIG_BITS;
namespace i2c = legacy::ATOM_I2C_REG_INFO;

// Every revision starts with ulBootUpEngineClock at +4.
static_assert(v1::ulBootUpEngineClock.offset == 4 && v2::ulBootUpEngineClock.offset == 4 && v5::ulBootUpEngineClock.offset == 4 &&
              v6::ulBootUpEngineClock.offset == 4 && v10::ulBootUpEngineClock.offset == 4);

// The Fusion revisions (6-10) share these fields at the V1_7 offsets.
#define TCOS_SAME(field, a, b) static_assert(a::field.offset == b::field.offset && a::field.bytes == b::field.bytes)
TCOS_SAME(ulDentistVCOFreq, v6, v7); TCOS_SAME(ulDentistVCOFreq, v8, v7); TCOS_SAME(ulDentistVCOFreq, v10, v7);
TCOS_SAME(ulBootUpUMAClock, v6, v7); TCOS_SAME(ulBootUpUMAClock, v10, v7);
TCOS_SAME(sDISPCLK_Voltage, v6, v7); TCOS_SAME(sDISPCLK_Voltage, v8, v7); TCOS_SAME(sDISPCLK_Voltage, v9, v7);
TCOS_SAME(ulBootUpReqDisplayVector, v6, v7); TCOS_SAME(ulBootUpReqDisplayVector, v10, v7);
TCOS_SAME(ulGPUCapInfo, v6, v7); TCOS_SAME(ulGPUCapInfo, v10, v7);
TCOS_SAME(usRequestedPWMFreqInHz, v6, v7); TCOS_SAME(usRequestedPWMFreqInHz, v10, v7);
TCOS_SAME(ucHtcTmpLmt, v6, v7); TCOS_SAME(ucHtcTmpLmt, v10, v7); TCOS_SAME(ucHtcHystLmt, v6, v7); TCOS_SAME(ucHtcHystLmt, v10, v7);
TCOS_SAME(ulSystemConfig, v6, v7); TCOS_SAME(ulSystemConfig, v10, v7); TCOS_SAME(ulCPUCapInfo, v6, v7); TCOS_SAME(ulCPUCapInfo, v10, v7);
TCOS_SAME(usExtDispConnInfoOffset, v6, v7); TCOS_SAME(usExtDispConnInfoOffset, v10, v7);
TCOS_SAME(usPanelRefreshRateRange, v6, v7); TCOS_SAME(usPanelRefreshRateRange, v10, v7);
TCOS_SAME(ucMemoryType, v6, v7); TCOS_SAME(ucMemoryType, v10, v7); TCOS_SAME(ucUMAChannelNumber, v6, v7); TCOS_SAME(ucUMAChannelNumber, v10, v7);
TCOS_SAME(sAvail_SCLK, v6, v7); TCOS_SAME(sAvail_SCLK, v8, v7); TCOS_SAME(sAvail_SCLK, v9, v7);
TCOS_SAME(ulGMCRestoreResetTime, v6, v7); TCOS_SAME(ulGMCRestoreResetTime, v10, v7);
TCOS_SAME(ulIdleNClk, v6, v7); TCOS_SAME(ulIdleNClk, v10, v7);
TCOS_SAME(ulDDR_DLL_PowerUpTime, v6, v7); TCOS_SAME(ulDDR_PLL_PowerUpTime, v10, v7);
TCOS_SAME(usPCIEClkSSPercentage, v6, v7); TCOS_SAME(usPCIEClkSSType, v10, v7);
TCOS_SAME(usLvdsSSPercentage, v6, v7); TCOS_SAME(usDVISSpreadRateIn10Hz, v6, v7); TCOS_SAME(usDVISSpreadRateIn10Hz, v10, v7);
TCOS_SAME(usMaxLVDSPclkFreqInSingleLink, v6, v7); TCOS_SAME(usMaxLVDSPclkFreqInSingleLink, v10, v7);
TCOS_SAME(ucLvdsMisc, v6, v7); TCOS_SAME(ucLvdsMisc, v10, v7);
TCOS_SAME(SclkDpmBoostMargin, v6, v7); TCOS_SAME(GnbTdpLimit, v6, v7); TCOS_SAME(ulMinEngineClock, v6, v7); TCOS_SAME(ulMinimumNClk, v6, v7);
TCOS_SAME(ulSB_MMIO_Base_Addr, v6, v7); TCOS_SAME(usNBP0Voltage, v6, v7); TCOS_SAME(usNBP1Voltage, v6, v7);
TCOS_SAME(usBootUpNBVoltage, v6, v7);
TCOS_SAME(ucTravisLVDSVolAdjust, v8, v7); TCOS_SAME(ucTravisLVDSVolAdjust, v10, v7);
TCOS_SAME(ucLVDSPwrOffSeqBLONtoVARY_BL_in4Ms, v8, v7); TCOS_SAME(ucLVDSPwrOffSeqBLONtoVARY_BL_in4Ms, v10, v7);
TCOS_SAME(ucMinAllowedBL_Level, v8, v7); TCOS_SAME(ulLCDBitDepthControlVal, v10, v7);
TCOS_SAME(ulNbpStateNClkFreq, v8, v7); TCOS_SAME(ulNbpStateNClkFreq, v10, v7);
TCOS_SAME(strVBIOSMsg, v8, v7); TCOS_SAME(strVBIOSMsg, v9, v7); TCOS_SAME(asTdpConfig, v8, v7); TCOS_SAME(asTdpConfig, v10, v7);
TCOS_SAME(ulVBIOSMisc, v9, v8); TCOS_SAME(ulVBIOSMisc, v10, v8); TCOS_SAME(ulDISP_CLK2Freq, v9, v8);
TCOS_SAME(ulPSPVersion, v9, v8); TCOS_SAME(ulPSPVersion, v10, v8); TCOS_SAME(usNBPStateVoltage, v9, v8); TCOS_SAME(usNBPStateVoltage, v10, v8);
TCOS_SAME(usBootUpNBVoltage, v9, v8); TCOS_SAME(usBootUpNBVoltage, v10, v8); TCOS_SAME(ulNbpStateMemclkFreq, v9, v8);
TCOS_SAME(sDispClkVoltageMapping, v10, v9); TCOS_SAME(ucEDPv1_4VSMode, v10, v9);
TCOS_SAME(sExtDispConnInfo, v6, v7); TCOS_SAME(sExtDispConnInfo, v8, v7); TCOS_SAME(sExtDispConnInfo, v10, v7);
#undef TCOS_SAME
static_assert(v7::sDISPCLK_Voltage.bytes == kDispClkVoltageLevels * cv::kSize && v9::sDispClkVoltageMapping.bytes == kDispClkVoltageMappingV2 * cv2::kSize);
static_assert(v7::sAvail_SCLK.bytes == kAvailableSclkLevels * sclk::kSize && v7::ulNbpStateMemclkFreq.bytes == kNbPStates * 4 &&
              v10::ulNbpStateMemclkFreq.bytes == 2 * 4 && v8::usNBPStateVoltage.bytes == kNbPStates * 2);
static_assert(v9::asExtHDMIRegSetting.bytes == kExtHdmiRedriverRegs * i2c::kSize && v7::strVBIOSMsg.bytes == kVbiosMessageBytes);
static_assert(v6::ulCSR_M3_ARB_CNTL_DEFAULT.bytes == kCsrM3ArbEntries * 4 && v5::ulCSR_M3_ARB_CNTL_FS3D.bytes == kCsrM3ArbEntries * 4);

// A u32 array field read element by element (absent elements read as 0).
void u32_array(const AtomTableReader& r, AtomField f, uint32_t count, uint32_t* out) {
  for (uint32_t i = 0; i < count; ++i) out[i] = r.u32_or0(AtomField{f.offset + i * 4, 4});
}

void read_v1(const AtomTableReader& r, AtomLegacyIntegratedInfo* d) {
  AtomIgpV1& o = d->v1;
  o.boot_memory_clock_10khz = r.u32_or0(v1::ulBootUpMemoryClock);
  o.max_system_memory_clock = r.u32_or0(v1::ulMaxSystemMemoryClock);
  o.min_system_memory_clock = r.u32_or0(v1::ulMinSystemMemoryClock);
  o.cycles_in_period = static_cast<uint16_t>(r.u8_or0(v1::ucNumberOfCyclesInPeriod) | (r.u8_or0(v1::ucNumberOfCyclesInPeriodHi) << 8));
  o.lcd_timing_sel = r.u8_or0(v1::ucLCDTimingSel);
  o.inter_nb_voltage_low = r.u16_or0(v1::usInterNBVoltageLow);
  o.inter_nb_voltage_high = r.u16_or0(v1::usInterNBVoltageHigh);
  o.fsb_clock = r.u16_or0(v1::usFSBClock);
  o.capability_flag = r.u16_or0(v1::usCapabilityFlag);
  o.pcie_nb_cfg_reg7 = r.u16_or0(v1::usPCIENBCfgReg7);
  o.k8_memory_clock_mhz = r.u16_or0(v1::usK8MemoryClock);
  o.k8_sync_start_delay = r.u16_or0(v1::usK8SyncStartDelay);
  o.k8_data_return_time = r.u16_or0(v1::usK8DataReturnTime);
  o.max_nb_voltage = static_cast<uint16_t>(r.u8_or0(v1::ucMaxNBVoltage) | (r.u8_or0(v1::ucMaxNBVoltageHigh) << 8));
  o.min_nb_voltage = static_cast<uint16_t>(r.u8_or0(v1::ucMinNBVoltage) | (r.u8_or0(v1::ucMinNBVoltageHigh) << 8));
  o.starting_pwm_high_time = r.u8_or0(v1::ucStartingPWM_HighTime);
  o.ht_link_width = r.u8_or0(v1::ucHTLinkWidth);
  d->memory_type = r.u8_or0(v1::ucMemoryType);
  d->max_nb_voltage = o.max_nb_voltage;
  d->min_nb_voltage = o.min_nb_voltage;
}

void read_v2(const AtomTableReader& r, AtomLegacyIntegratedInfo* d) {
  AtomIgpV2& o = d->v2;
  d->boot_uma_clock_10khz = r.u32_or0(v2::ulBootUpUMAClock);
  o.boot_sideport_clock_10khz = r.u32_or0(v2::ulBootUpSidePortClock);
  o.min_sideport_clock_10khz = r.u32_or0(v2::ulMinSidePortClock);
  d->system_config = r.u32_or0(v2::ulSystemConfig);
  o.boot_req_display_vector = r.u32_or0(v2::ulBootUpReqDisplayVector);
  o.other_display_misc = r.u32_or0(v2::ulOtherDisplayMisc);
  o.ddi_slot_config[0] = r.u32_or0(v2::ulDDISlot1Config);
  o.ddi_slot_config[1] = r.u32_or0(v2::ulDDISlot2Config);
  d->memory_type = r.u8_or0(v2::ucMemoryType);
  d->uma_channel_number = r.u8_or0(v2::ucUMAChannelNumber);
  o.docking_pin_bit = r.u8_or0(v2::ucDockingPinBit);
  o.docking_pin_polarity = r.u8_or0(v2::ucDockingPinPolarity);
  o.docking_pin_cfg_info = r.u32_or0(v2::ulDockingPinCFGInfo);
  d->cpu_cap_info = r.u32_or0(v2::ulCPUCapInfo);
  o.cycles_in_period = r.u16_or0(v2::usNumberOfCyclesInPeriod);
  d->max_nb_voltage = r.u16_or0(v2::usMaxNBVoltage);
  d->min_nb_voltage = r.u16_or0(v2::usMinNBVoltage);
  d->boot_nb_voltage = r.u16_or0(v2::usBootUpNBVoltage);
  o.ht_link_freq_10khz = r.u32_or0(v2::ulHTLinkFreq);
  o.min_ht_link_width = r.u16_or0(v2::usMinHTLinkWidth);
  o.max_ht_link_width = r.u16_or0(v2::usMaxHTLinkWidth);
  o.uma_sync_start_delay = r.u16_or0(v2::usUMASyncStartDelay);
  o.uma_data_return_time = r.u16_or0(v2::usUMADataReturnTime);
  o.link_status_zero_time = r.u16_or0(v2::usLinkStatusZeroTime);
  o.dac_efuse = r.u16_or0(v2::usDACEfuse);
  o.high_voltage_ht_link_freq = r.u32_or0(v2::ulHighVoltageHTLinkFreq);
  o.low_voltage_ht_link_freq = r.u32_or0(v2::ulLowVoltageHTLinkFreq);
  o.max_upstream_ht_link_width = r.u16_or0(v2::usMaxUpStreamHTLinkWidth);
  o.max_downstream_ht_link_width = r.u16_or0(v2::usMaxDownStreamHTLinkWidth);
  o.min_upstream_ht_link_width = r.u16_or0(v2::usMinUpStreamHTLinkWidth);
  o.min_downstream_ht_link_width = r.u16_or0(v2::usMinDownStreamHTLinkWidth);
  o.firmware_version = r.u16_or0(v2::usFirmwareVersion);
  o.full_t0_time = r.u16_or0(v2::usFullT0Time);
}

void read_v5(const AtomTableReader& r, AtomLegacyIntegratedInfo* d) {
  AtomIgpV5& o = d->v5;
  d->dentist_vco_freq = r.u32_or0(v5::ulDentistVCOFreq);
  o.lclock_freq = r.u32_or0(v5::ulLClockFreq);
  d->boot_uma_clock_10khz = r.u32_or0(v5::ulBootUpUMAClock);
  o.boot_req_display_vector = r.u32_or0(v5::ulBootUpReqDisplayVector);
  o.other_display_misc = r.u32_or0(v5::ulOtherDisplayMisc);
  d->system_config = r.u32_or0(v5::ulSystemConfig);
  d->cpu_cap_info = r.u32_or0(v5::ulCPUCapInfo);
  d->max_nb_voltage = r.u16_or0(v5::usMaxNBVoltage);
  d->min_nb_voltage = r.u16_or0(v5::usMinNBVoltage);
  d->boot_nb_voltage = r.u16_or0(v5::usBootUpNBVoltage);
  o.htc_tmp_limit = r.u8_or0(v5::ucHtcTmpLmt);
  o.tj_offset = r.u8_or0(v5::ucTjOffset);
  o.ddi_slot_config[0] = r.u32_or0(v5::ulDDISlot1Config);
  o.ddi_slot_config[1] = r.u32_or0(v5::ulDDISlot2Config);
  o.ddi_slot_config[2] = r.u32_or0(v5::ulDDISlot3Config);
  o.ddi_slot_config[3] = r.u32_or0(v5::ulDDISlot4Config);
  d->memory_type = r.u8_or0(v5::ucMemoryType);
  d->uma_channel_number = r.u8_or0(v5::ucUMAChannelNumber);
  u32_array(r, v5::ulCSR_M3_ARB_CNTL_DEFAULT, kCsrM3ArbEntries, o.csr_m3_arb_default);
  u32_array(r, v5::ulCSR_M3_ARB_CNTL_UVD, kCsrM3ArbEntries, o.csr_m3_arb_uvd);
  u32_array(r, v5::ulCSR_M3_ARB_CNTL_FS3D, kCsrM3ArbEntries, o.csr_m3_arb_fs3d);
}

void read_fusion(const AtomTableReader& r, uint8_t crev, AtomLegacyIntegratedInfo* d) {
  AtomFusionInfo& o = d->fusion;
  d->dentist_vco_freq = r.u32_or0(v7::ulDentistVCOFreq);
  d->boot_uma_clock_10khz = r.u32_or0(v7::ulBootUpUMAClock);
  d->system_config = r.u32_or0(v7::ulSystemConfig);
  d->cpu_cap_info = r.u32_or0(v7::ulCPUCapInfo);
  d->memory_type = r.u8_or0(v7::ucMemoryType);
  d->uma_channel_number = r.u8_or0(v7::ucUMAChannelNumber);
  if (crev <= 9) {
    for (uint32_t i = 0; i < kDispClkVoltageLevels; ++i) {
      const AtomTableReader e = r.at(v7::sDISPCLK_Voltage.offset + i * cv::kSize).first(cv::kSize);
      o.dispclk_voltage[i] = {e.u32_or0(cv::ulVoltageIndex), e.u32_or0(cv::ulMaximumSupportedCLK)};
    }
  }
  if (crev == 8) {
    const AtomTableReader e = r.at(v8::s5thDISPCLK_Voltage.offset).first(cv::kSize);
    o.dispclk_voltage5 = {e.u32_or0(cv::ulVoltageIndex), e.u32_or0(cv::ulMaximumSupportedCLK)};
  }
  if (crev >= 9 && r.covers(v9::sDispClkVoltageMapping)) {
    o.dispclk_mapping_count = kDispClkVoltageMappingV2;
    for (uint32_t i = 0; i < kDispClkVoltageMappingV2; ++i) {
      const AtomTableReader e = r.at(v9::sDispClkVoltageMapping.offset + i * cv2::kSize).first(cv2::kSize);
      o.dispclk_mapping[i] = {e.u16_or0(cv2::usVoltageLevel), e.u32_or0(cv2::ulMaximumSupportedCLK)};
    }
  }
  o.boot_req_display_vector = r.u32_or0(v7::ulBootUpReqDisplayVector);
  o.other_display_misc = r.u32_or0(v7::ulOtherDisplayMisc);   // ulVBIOSMisc on 8+, same place
  static_assert(v7::ulOtherDisplayMisc.offset == v8::ulVBIOSMisc.offset);
  o.gpu_cap_info = r.u32_or0(v7::ulGPUCapInfo);
  if (crev <= 7) {
    o.sb_mmio_base = r.u32_or0(v7::ulSB_MMIO_Base_Addr);
  } else if (crev <= 9) {
    o.disp_clk2_freq = r.u32_or0(v8::ulDISP_CLK2Freq);   // reserved on 10
  }
  o.requested_pwm_freq_hz = r.u16_or0(v7::usRequestedPWMFreqInHz);
  o.htc_tmp_limit = r.u8_or0(v7::ucHtcTmpLmt);
  o.htc_hyst_limit = r.u8_or0(v7::ucHtcHystLmt);
  o.ext_disp_conn_info_offset = r.u16_or0(v7::usExtDispConnInfoOffset);
  o.panel_refresh_rate_range = r.u16_or0(v7::usPanelRefreshRateRange);
  if (crev == 6) {
    u32_array(r, v6::ulCSR_M3_ARB_CNTL_DEFAULT, kCsrM3ArbEntries, o.csr_m3_arb_default);
    u32_array(r, v6::ulCSR_M3_ARB_CNTL_UVD, kCsrM3ArbEntries, o.csr_m3_arb_uvd);
    u32_array(r, v6::ulCSR_M3_ARB_CNTL_FS3D, kCsrM3ArbEntries, o.csr_m3_arb_fs3d);
  } else {
    uint32_t bits = 0;
    if (r.u32(v7::asTdpConfig, &bits)) {
      o.has_tdp_config = true;
      o.ctdp_enable = static_cast<uint8_t>(tdp::uCTDP_Enable.take(bits));
      o.ctdp_value = static_cast<uint16_t>(tdp::uCTDP_Value.take(bits));
      o.tdp_value = static_cast<uint16_t>(tdp::uTDP_Value.take(bits));
    }
    if (r.covers(v7::strVBIOSMsg)) {
      for (uint32_t i = 0; i < kVbiosMessageBytes; ++i) {
        const char c = static_cast<char>(r.u8_or0(AtomField{v7::strVBIOSMsg.offset + i, 1}));
        if (c == 0) break;
        o.vbios_message[i] = c;
      }
    }
  }
  if (crev <= 9 && r.covers(v7::sAvail_SCLK)) {
    o.available_sclk_count = kAvailableSclkLevels;
    for (uint32_t i = 0; i < kAvailableSclkLevels; ++i) {
      const AtomTableReader e = r.at(v7::sAvail_SCLK.offset + i * sclk::kSize).first(sclk::kSize);
      o.available_sclk[i] = {e.u32_or0(sclk::ulSupportedSCLK), e.u16_or0(sclk::usVoltageIndex), e.u16_or0(sclk::usVoltageID)};
    }
  }
  o.gmc_restore_reset_time = r.u32_or0(v7::ulGMCRestoreResetTime);
  if (crev <= 7) {
    o.min_engine_clock_10khz = r.u32_or0(v7::ulMinEngineClock);
    o.minimum_nclk = r.u32_or0(v7::ulMinimumNClk);
  }
  o.idle_nclk = r.u32_or0(v7::ulIdleNClk);
  o.ddr_dll_power_up_time = r.u32_or0(v7::ulDDR_DLL_PowerUpTime);
  o.ddr_pll_power_up_time = r.u32_or0(v7::ulDDR_PLL_PowerUpTime);
  o.pcie_clk_ss_percentage = r.u16_or0(v7::usPCIEClkSSPercentage);
  o.pcie_clk_ss_type = r.u16_or0(v7::usPCIEClkSSType);
  o.lvds_ss_percentage = r.u16_or0(v7::usLvdsSSPercentage);
  o.lvds_ss_rate_10hz = r.u16_or0(v7::usLvdsSSpreadRateIn10Hz);
  o.hdmi_ss_percentage = r.u16_or0(v7::usHDMISSPercentage);
  o.hdmi_ss_rate_10hz = r.u16_or0(v7::usHDMISSpreadRateIn10Hz);
  o.dvi_ss_percentage = r.u16_or0(v7::usDVISSPercentage);
  o.dvi_ss_rate_10hz = r.u16_or0(v7::usDVISSpreadRateIn10Hz);
  if (crev <= 7) {
    o.sclk_dpm_boost_margin = r.u32_or0(v7::SclkDpmBoostMargin);
    o.sclk_dpm_throttle_margin = r.u32_or0(v7::SclkDpmThrottleMargin);
    o.sclk_dpm_tdp_limit_pg = r.u16_or0(v7::SclkDpmTdpLimitPG);
    o.sclk_dpm_tdp_limit_boost = r.u16_or0(v7::SclkDpmTdpLimitBoost);
    o.boost_engine_clock_10khz = r.u32_or0(v7::ulBoostEngineCLock);
    o.boost_vid_2bit = r.u8_or0(v7::ulBoostVid_2bit);
    o.enable_boost = r.u8_or0(v7::EnableBoost);
    o.gnb_tdp_limit = r.u16_or0(v7::GnbTdpLimit);
  }
  o.max_lvds_pclk_single_link = r.u16_or0(v7::usMaxLVDSPclkFreqInSingleLink);
  o.lvds_misc = r.u8_or0(v7::ucLvdsMisc);
  if (crev >= 7) {
    o.has_lvds_sequence = r.covers(v7::ucMinAllowedBL_Level);
    o.travis_lvds_vol_adjust = r.u8_or0(v7::ucTravisLVDSVolAdjust);
    o.lvds_pwr_on_digon_to_de = r.u8_or0(v7::ucLVDSPwrOnSeqDIGONtoDE_in4Ms);
    o.lvds_pwr_on_de_to_vary_bl = r.u8_or0(v7::ucLVDSPwrOnSeqDEtoVARY_BL_in4Ms);
    o.lvds_pwr_off_vary_bl_to_de = r.u8_or0(v7::ucLVDSPwrOffSeqVARY_BLtoDE_in4Ms);
    o.lvds_pwr_off_de_to_digon = r.u8_or0(v7::ucLVDSPwrOffSeqDEtoDIGON_in4Ms);
    o.lvds_off_to_on_delay = r.u8_or0(v7::ucLVDSOffToOnDelay_in4Ms);
    o.lvds_pwr_on_vary_bl_to_blon = r.u8_or0(v7::ucLVDSPwrOnSeqVARY_BLtoBLON_in4Ms);
    o.lvds_pwr_off_blon_to_vary_bl = r.u8_or0(v7::ucLVDSPwrOffSeqBLONtoVARY_BL_in4Ms);
    o.min_allowed_bl_level = r.u8_or0(v7::ucMinAllowedBL_Level);
    o.lcd_bit_depth_control = r.u32_or0(v7::ulLCDBitDepthControlVal);
    o.nb_pstate_memclk_count = crev == 10 ? 2 : kNbPStates;
    u32_array(r, v7::ulNbpStateMemclkFreq, o.nb_pstate_memclk_count, o.nb_pstate_memclk_10khz);
    u32_array(r, v7::ulNbpStateNClkFreq, kNbPStates, o.nb_pstate_nclk_10khz);
    o.nb_pstate_count = kNbPStates;
    o.nb_pstate_voltage_count = kNbPStates;
  }
  // NB P-state voltages and the boot NB voltage.
  if (crev <= 7) {
    o.nb_pstate_voltage[0] = r.u16_or0(v7::usNBP0Voltage);
    o.nb_pstate_voltage[1] = r.u16_or0(v7::usNBP1Voltage);
    if (crev == 6) {
      o.nb_pstate_voltage_count = 2;
    } else {
      o.nb_pstate_voltage[2] = r.u16_or0(v7::usNBP2Voltage);
      o.nb_pstate_voltage[3] = r.u16_or0(v7::usNBP3Voltage);
      o.nb_dpm_enable = r.u8_or0(v7::ucNBDPMEnable);
      const AtomField vclk[4] = {v7::ucDPMState0VclkFid, v7::ucDPMState1VclkFid, v7::ucDPMState2VclkFid, v7::ucDPMState3VclkFid};
      const AtomField dclk[4] = {v7::ucDPMState0DclkFid, v7::ucDPMState1DclkFid, v7::ucDPMState2DclkFid, v7::ucDPMState3DclkFid};
      for (uint32_t i = 0; i < 4; ++i) {
        o.dpm_vclk_fid[i] = r.u8_or0(vclk[i]);
        o.dpm_dclk_fid[i] = r.u8_or0(dclk[i]);
      }
    }
    d->boot_nb_voltage = r.u16_or0(v7::usBootUpNBVoltage);
  } else {
    for (uint32_t i = 0; i < kNbPStates; ++i) o.nb_pstate_voltage[i] = r.u16_or0(AtomField{v8::usNBPStateVoltage.offset + i * 2, 2});
    d->boot_nb_voltage = r.u16_or0(v8::usBootUpNBVoltage);
    o.psp_version = r.u32_or0(v8::ulPSPVersion);
  }
  if (crev >= 9) o.edp_v1_4_vs_mode = r.u8_or0(v9::ucEDPv1_4VSMode);
  if (crev == 9 && r.covers(v9::asExtHDMIRegSetting)) {
    o.has_ext_hdmi_redriver = true;
    o.ext_hdmi_redriver_slave_8bit = r.u8_or0(v9::ucExtHDMIReDrvSlvAddr);
    o.ext_hdmi_redriver_reg_count = r.u8_or0(v9::ucExtHDMIReDrvRegNum);
    for (uint32_t i = 0; i < kExtHdmiRedriverRegs; ++i) {
      const AtomTableReader e = r.at(v9::asExtHDMIRegSetting.offset + i * i2c::kSize);
      o.ext_hdmi_redriver_regs[i] = {e.u8_or0(i2c::ucI2cRegIndex), e.u8_or0(i2c::ucI2cRegVal)};
    }
  }
  o.has_ext_display = read_ext_display_connection(r, v7::sExtDispConnInfo.offset, true, &o.ext_display);
}

}  // namespace

AtomError read_legacy_integrated_info(const AmdAtomImage& image, AtomLegacyIntegratedInfo* info) {
  *info = AtomLegacyIntegratedInfo();
  if (!image.is_open()) [[unlikely]] return AtomError::NotOpen;
  const AtomTable table = image.data_table(data::kIntegratedSystemInfo);
  if (!table.present()) [[unlikely]] return table.error;
  const uint8_t crev = table.crev;
  const bool known = crev == 1 || crev == 2 || (crev >= 5 && crev <= 10);
  if (table.frev != 1 || !known) [[unlikely]] return AtomError::BadRevision;
  const AtomTableReader r(image, table);
  // Allocation-free, but the result is large (the ext display info): build it in place.
  if (!r.u32(v1::ulBootUpEngineClock, &info->boot_engine_clock_10khz)) [[unlikely]] return AtomError::TableMalformed;
  info->crev = crev;
  if (crev == 1) {
    read_v1(r, info);
  } else if (crev == 2) {
    read_v2(r, info);
  } else if (crev == 5) {
    read_v5(r, info);
  } else {
    read_fusion(r, crev, info);
  }
  return AtomError::None;
}

}  // namespace hardware::amd_atom
