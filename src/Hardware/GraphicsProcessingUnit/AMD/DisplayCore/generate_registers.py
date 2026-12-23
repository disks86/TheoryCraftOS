#!/usr/bin/env python3
# TheoryCraftOS - a minimal UEFI operating system.
# Copyright (C) 2026 Christopher Schaefer
#
# This program is free software: you can redistribute it and/or modify
# it under the terms of the GNU Affero General Public License as published
# by the Free Software Foundation, either version 3 of the License, or
# (at your option) any later version.
#
# This program is distributed in the hope that it will be useful,
# but WITHOUT ANY WARRANTY; without even the implied warranty of
# MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
# GNU Affero General Public License for more details.
#
# You should have received a copy of the GNU Affero General Public License
# along with this program.  If not, see <https://www.gnu.org/licenses/>.
#
# Writes AmdDisplayRegisters.hpp and AmdDisplayRegisterTables.cpp from the register companions of docs/Hardware/AMD/DisplayCore.md
# (read by amd_display_tables.py) and the resource-pool table of DisplayCore.Tables.md section 1. Run from anywhere:
#   python3 -I src/Hardware/GraphicsProcessingUnit/AMD/DisplayCore/generate_registers.py
#
# The companions list about 1400 registers per display version; the unit uses a few hundred. REGISTERS below names those (a selection,
# not data: every offset, instance and field comes from the companions). Each entry is (C++ name, companion name pattern). A pattern
# with {n} is an instanced register; it also matches the names the companions spell with the instance number written out
# (DMCUB_SCRATCH7 for DMCUB_SCRATCH{n} instance 7, DMCUB_REGION3_CW0_OFFSET for DMCUB_REGION{n}_CW0_OFFSET instance 3). Alternatives are
# separated by '|' (a register renamed between versions). Every field of a selected register is emitted; a field whose name carries the
# instance number right after the register's own prefix (DMCUB_REGION4_ENABLE in DMCUB_REGION{n}_TOP_ADDRESS) is named with N instead.
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import amd_display_tables as tables_module  # noqa: E402

HERE = os.path.dirname(os.path.abspath(__file__))
BORROWED = []      # instanced registers listed without fields that took those of their instance-0 spelling (printed)
SYNTHESISED = []   # registers whose other instances were derived from a reference register's stride (printed)

# The tables in the order of the C++ enum AmdDisplayRegisterTable.
TABLES = ['Dce60', 'Dce80', 'Dce100', 'Dce110', 'Dce112', 'Dce120', 'Dcn10', 'Dcn20', 'Dcn201', 'Dcn21', 'Dcn30', 'Dcn301', 'Dcn302',
          'Dcn303', 'Dcn31', 'Dcn314', 'Dcn315', 'Dcn316', 'Dcn32', 'Dcn321', 'Dcn35', 'Dcn351', 'Dcn36', 'Dcn401', 'Dcn42', 'Dcn421',
          'Dcn60']
# The register counts the companions state for their diff sections, and the count of the complete ones as read: a check that the reader
# and the documents agree. The two companion inconsistencies (removed names the reference lacks) are why 3.0.1 and 4.2.1 differ by 3 and 2.
EXPECTED_COUNTS = {'Dce100': 607, 'Dce110': 656, 'Dcn201': 780, 'Dcn301': 1329, 'Dcn302': 2324, 'Dcn303': 1478, 'Dcn314': 1410,
                   'Dcn315': 1425, 'Dcn316': 1415, 'Dcn321': 1289, 'Dcn351': 1332, 'Dcn36': 1324, 'Dcn421': 1518}

REGISTERS = [
    # DMU: DMCUB microcontroller (DisplayCore.md 8.1, 10)
    ('DmcubCntl', 'DMCUB_CNTL'),
    ('DmcubCntl2', 'DMCUB_CNTL2|DMCUB_CNTL{n}@2'),
    ('DmcubSecCntl', 'DMCUB_SEC_CNTL'),
    ('DmcubMemCntl', 'DMCUB_MEM_CNTL'),
    ('DmcubInboxBaseAddress', 'DMCUB_INBOX{n}_BASE_ADDRESS'),
    ('DmcubInboxSize', 'DMCUB_INBOX{n}_SIZE'),
    ('DmcubInboxWptr', 'DMCUB_INBOX{n}_WPTR'),
    ('DmcubInboxRptr', 'DMCUB_INBOX{n}_RPTR'),
    ('DmcubOutboxBaseAddress', 'DMCUB_OUTBOX{n}_BASE_ADDRESS'),
    ('DmcubOutboxSize', 'DMCUB_OUTBOX{n}_SIZE'),
    ('DmcubOutboxWptr', 'DMCUB_OUTBOX{n}_WPTR'),
    ('DmcubOutboxRptr', 'DMCUB_OUTBOX{n}_RPTR'),
    ('DmcubRegion3CwOffset', 'DMCUB_REGION3_CW{n}_OFFSET|DMCUB_REGION{n}_CW{k}_OFFSET@3'),
    ('DmcubRegion3CwOffsetHigh', 'DMCUB_REGION3_CW{n}_OFFSET_HIGH|DMCUB_REGION{n}_CW{k}_OFFSET_HIGH@3'),
    ('DmcubRegion3CwBaseAddress', 'DMCUB_REGION3_CW{n}_BASE_ADDRESS|DMCUB_REGION{n}_CW{k}_BASE_ADDRESS@3'),
    ('DmcubRegion3CwTopAddress', 'DMCUB_REGION3_CW{n}_TOP_ADDRESS|DMCUB_REGION{n}_CW{k}_TOP_ADDRESS@3'),
    ('DmcubRegionOffset', 'DMCUB_REGION{n}_OFFSET'),
    ('DmcubRegionOffsetHigh', 'DMCUB_REGION{n}_OFFSET_HIGH'),
    ('DmcubRegionTopAddress', 'DMCUB_REGION{n}_TOP_ADDRESS'),
    ('DmcubScratch', 'DMCUB_SCRATCH{n}'),
    ('DmcubGpintDatain', 'DMCUB_GPINT_DATAIN{n}'),
    ('DmcubGpintDataout', 'DMCUB_GPINT_DATAOUT'),
    ('DmcubInterruptEnable', 'DMCUB_INTERRUPT_ENABLE'),
    ('DmcubInterruptAck', 'DMCUB_INTERRUPT_ACK'),
    ('DmcubInterruptStatus', 'DMCUB_INTERRUPT_STATUS'),
    ('DmcubTimerCurrent', 'DMCUB_TIMER_CURRENT'),
    ('DmcubRegInboxMsg', 'DMCUB_REG_INBOX0_MSG{n}'),
    ('DmcubRegInboxRdy', 'DMCUB_REG_INBOX0_RDY'),
    ('DmcubRegInboxRsp', 'DMCUB_REG_INBOX0_RSP'),
    ('MmhubbubSoftReset', 'MMHUBBUB_SOFT_RESET'),
    ('CcDcPipeDis', 'CC_DC_PIPE_DIS'),
    ('DcIpRequestCntl', 'DC_IP_REQUEST_CNTL'),
    ('DomainPgConfig', 'DOMAIN{n}_PG_CONFIG'),
    ('DomainPgStatus', 'DOMAIN{n}_PG_STATUS'),
    ('DmuMemPwrCntl', 'DMU_MEM_PWR_CNTL'),
    ('DmuClkCntl', 'DMU_CLK_CNTL'),
    # DMCU: the PSR/ABM microcontroller of DCE 11 to DCN 2.0 (8.3)
    ('DcDmcuScratch', 'DC_DMCU_SCRATCH'),
    ('MasterCommDataReg', 'MASTER_COMM_DATA_REG{n}'),
    ('MasterCommCmdReg', 'MASTER_COMM_CMD_REG'),
    ('MasterCommCntlReg', 'MASTER_COMM_CNTL_REG'),
    ('DmcuRamAccessCtrl', 'DMCU_RAM_ACCESS_CTRL'),
    ('DmcuIramWrCtrl', 'DMCU_IRAM_WR_CTRL'),
    ('DmcuIramWrData', 'DMCU_IRAM_WR_DATA'),
    ('DmcuIramRdCtrl', 'DMCU_IRAM_RD_CTRL'),
    ('DmcuIramRdData', 'DMCU_IRAM_RD_DATA'),
    ('DciMemPwrStatus', 'DCI_MEM_PWR_STATUS'),
    ('DcfclkCntl', 'DCFCLK_CNTL'),
    # DCHUBBUB (9.1, 9.4, 11.6, 15.4)
    ('DcnVmFbLocationBase', 'DCN_VM_FB_LOCATION_BASE'),
    ('DcnVmFbLocationTop', 'DCN_VM_FB_LOCATION_TOP'),
    ('DcnVmFbOffset', 'DCN_VM_FB_OFFSET'),
    ('DcnVmAgpBase', 'DCN_VM_AGP_BASE'),
    ('DcnVmAgpBot', 'DCN_VM_AGP_BOT'),
    ('DcnVmAgpTop', 'DCN_VM_AGP_TOP'),
    ('DchubbubGlobalTimerCntl', 'DCHUBBUB_GLOBAL_TIMER_CNTL'),
    ('DchubbubArbDramStateCntl', 'DCHUBBUB_ARB_DRAM_STATE_CNTL'),
    ('DchubbubArbSatLevel', 'DCHUBBUB_ARB_SAT_LEVEL'),
    ('DchubbubArbWatermarkChangeCntl', 'DCHUBBUB_ARB_WATERMARK_CHANGE_CNTL'),
    ('DchubbubDetCtrl', 'DCHUBBUB_DET{n}_CTRL'),
    ('DchubbubCompbufCtrl', 'DCHUBBUB_COMPBUF_CTRL'),
    # DCCG (15.1, 15.2)
    ('DentistDispclkCntl', 'DENTIST_DISPCLK_CNTL'),
    ('DispclkFreqChangeCntl', 'DISPCLK_FREQ_CHANGE_CNTL'),
    ('MicrosecondTimeBaseDiv', 'MICROSECOND_TIME_BASE_DIV'),
    ('MillisecondTimeBaseDiv', 'MILLISECOND_TIME_BASE_DIV'),
    ('RefclkCntl', 'REFCLK_CNTL'),
    ('DccgGateDisableCntl', 'DCCG_GATE_DISABLE_CNTL'),
    ('DccgGateDisableCntl2', 'DCCG_GATE_DISABLE_CNTL2|DCCG_GATE_DISABLE_CNTL{n}@2'),
    ('DccgGateDisableCntl3', 'DCCG_GATE_DISABLE_CNTL3'),
    ('DccgGateDisableCntl4', 'DCCG_GATE_DISABLE_CNTL4'),
    ('DccgGateDisableCntl5', 'DCCG_GATE_DISABLE_CNTL5'),
    ('DccgGateDisableCntl6', 'DCCG_GATE_DISABLE_CNTL6'),
    ('DppclkDtoCtrl', 'DPPCLK_DTO_CTRL'),
    ('DppclkDtoParam', 'DPPCLK{n}_DTO_PARAM'),
    ('OtgPixelRateCntl', 'OTG{n}_PIXEL_RATE_CNTL'),
    ('OtgPixelRateDiv', 'OTG_PIXEL_RATE_DIV'),
    ('DpDtoPhase', 'DP_DTO{n}_PHASE'),
    ('DpDtoModulo', 'DP_DTO{n}_MODULO'),
    ('DtbclkDtoPhase', 'DTBCLK_DTO{n}_PHASE'),
    ('DtbclkDtoModulo', 'DTBCLK_DTO{n}_MODULO'),
    ('DccgAudioDtoSource', 'DCCG_AUDIO_DTO_SOURCE'),
    ('DccgAudioDtoModule', 'DCCG_AUDIO_DTO{n}_MODULE'),
    ('DccgAudioDtoPhase', 'DCCG_AUDIO_DTO{n}_PHASE'),
    # Pixel clock sources and symbol clocks (12.7, 15.2)
    ('PixclkResyncCntl', 'PIXCLK{n}_RESYNC_CNTL'),
    ('CrtcPixelRateCntl', 'CRTC{n}_PIXEL_RATE_CNTL'),
    ('PhypllaPixclkResyncCntl', 'PHYPLLA_PIXCLK_RESYNC_CNTL'),
    ('PhypllbPixclkResyncCntl', 'PHYPLLB_PIXCLK_RESYNC_CNTL'),
    ('PhypllcPixclkResyncCntl', 'PHYPLLC_PIXCLK_RESYNC_CNTL'),
    ('PhyplldPixclkResyncCntl', 'PHYPLLD_PIXCLK_RESYNC_CNTL'),
    ('PhypllePixclkResyncCntl', 'PHYPLLE_PIXCLK_RESYNC_CNTL'),
    ('PhypllfPixclkResyncCntl', 'PHYPLLF_PIXCLK_RESYNC_CNTL'),
    ('PhypllgPixclkResyncCntl', 'PHYPLLG_PIXCLK_RESYNC_CNTL'),
    ('PhyaSymclkClockCntl', 'PHYASYMCLK_CLOCK_CNTL'),
    ('PhybSymclkClockCntl', 'PHYBSYMCLK_CLOCK_CNTL'),
    ('PhycSymclkClockCntl', 'PHYCSYMCLK_CLOCK_CNTL'),
    ('PhydSymclkClockCntl', 'PHYDSYMCLK_CLOCK_CNTL'),
    ('PhyeSymclkClockCntl', 'PHYESYMCLK_CLOCK_CNTL'),
    ('DtbclkPCntl', 'DTBCLK_P_CNTL'),
    ('Symclk32SeCntl', 'SYMCLK32_SE_CNTL'),
    ('Symclk32LeCntl', 'SYMCLK32_LE_CNTL'),
    ('DpstreamclkCntl', 'DPSTREAMCLK_CNTL'),
    ('HdmistreamclkCntl', 'HDMISTREAMCLK_CNTL'),
    ('HdmicharclkClockCntl', 'HDMICHARCLK{n}_CLOCK_CNTL'),
    ('DcMemGlobalPwrReqCntl', 'DC_MEM_GLOBAL_PWR_REQ_CNTL'),
    # VGA (7.2 step 2)
    ('DVgaControl', 'D{n}VGA_CONTROL'),
    ('VgaTestControl', 'VGA_TEST_CONTROL'),
    # OTG / OPTC (12.2)
    ('OtgHTotal', 'OTG{n}_OTG_H_TOTAL'),
    ('OtgHBlankStartEnd', 'OTG{n}_OTG_H_BLANK_START_END'),
    ('OtgHSyncA', 'OTG{n}_OTG_H_SYNC_A'),
    ('OtgHSyncACntl', 'OTG{n}_OTG_H_SYNC_A_CNTL'),
    ('OtgHTimingCntl', 'OTG{n}_OTG_H_TIMING_CNTL'),
    ('OtgVTotal', 'OTG{n}_OTG_V_TOTAL'),
    ('OtgVTotalMin', 'OTG{n}_OTG_V_TOTAL_MIN'),
    ('OtgVTotalMax', 'OTG{n}_OTG_V_TOTAL_MAX'),
    ('OtgVTotalMid', 'OTG{n}_OTG_V_TOTAL_MID'),
    ('OtgVTotalControl', 'OTG{n}_OTG_V_TOTAL_CONTROL'),
    ('OtgVBlankStartEnd', 'OTG{n}_OTG_V_BLANK_START_END'),
    ('OtgVSyncA', 'OTG{n}_OTG_V_SYNC_A'),
    ('OtgVSyncACntl', 'OTG{n}_OTG_V_SYNC_A_CNTL'),
    ('OtgControl', 'OTG{n}_OTG_CONTROL'),
    ('OtgInterlaceControl', 'OTG{n}_OTG_INTERLACE_CONTROL'),
    ('OtgBlankControl', 'OTG{n}_OTG_BLANK_CONTROL'),
    ('OtgBlackColor', 'OTG{n}_OTG_BLACK_COLOR|OTG{n}_OTG_BLANK_DATA_COLOR'),
    ('OtgVstartupParam', 'OTG{n}_OTG_VSTARTUP_PARAM'),
    ('OtgVupdateParam', 'OTG{n}_OTG_VUPDATE_PARAM'),
    ('OtgVreadyParam', 'OTG{n}_OTG_VREADY_PARAM'),
    ('OtgMasterUpdateLock', 'OTG{n}_OTG_MASTER_UPDATE_LOCK'),
    ('OtgMasterUpdateMode', 'OTG{n}_OTG_MASTER_UPDATE_MODE'),
    ('OtgGlobalControl0', 'OTG{n}_OTG_GLOBAL_CONTROL0'),
    ('OtgGlobalControl1', 'OTG{n}_OTG_GLOBAL_CONTROL1'),
    ('OtgGlobalControl2', 'OTG{n}_OTG_GLOBAL_CONTROL2'),
    ('OtgTrigaCntl', 'OTG{n}_OTG_TRIGA_CNTL'),
    ('OtgTrigaManualTrig', 'OTG{n}_OTG_TRIGA_MANUAL_TRIG'),
    ('OtgManualFlowControl', 'OTG{n}_OTG_MANUAL_FLOW_CONTROL'),
    ('OtgForceCountNowCntl', 'OTG{n}_OTG_FORCE_COUNT_NOW_CNTL'),
    ('OtgStatus', 'OTG{n}_OTG_STATUS'),
    ('OtgStatusPosition', 'OTG{n}_OTG_STATUS_POSITION'),
    ('OtgStatusFrameCount', 'OTG{n}_OTG_STATUS_FRAME_COUNT'),
    ('OtgVerticalInterrupt0Position', 'OTG{n}_OTG_VERTICAL_INTERRUPT0_POSITION'),
    ('OtgVerticalInterrupt0Control', 'OTG{n}_OTG_VERTICAL_INTERRUPT0_CONTROL'),
    ('OtgGlobalSyncStatus', 'OTG{n}_OTG_GLOBAL_SYNC_STATUS'),
    ('OtgStaticScreenControl', 'OTG{n}_OTG_STATIC_SCREEN_CONTROL'),
    ('OtgClockControl', 'OTG{n}_OTG_CLOCK_CONTROL'),
    ('OtgDoubleBufferControl', 'OTG{n}_OTG_DOUBLE_BUFFER_CONTROL'),
    ('OtgDrrControl', 'OTG{n}_OTG_DRR_CONTROL'),
    ('OtgVertSyncControl', 'OTG{n}_OTG_VERT_SYNC_CONTROL'),
    ('OtgCrcCntl', 'OTG{n}_OTG_CRC_CNTL'),
    ('VtgControl', 'VTG{n}_CONTROL'),
    ('OptcInputClockControl', 'ODM{n}_OPTC_INPUT_CLOCK_CONTROL'),
    ('OptcInputGlobalControl', 'ODM{n}_OPTC_INPUT_GLOBAL_CONTROL'),
    ('OptcDataSourceSelect', 'ODM{n}_OPTC_DATA_SOURCE_SELECT'),
    ('OptcMemoryConfig', 'ODM{n}_OPTC_MEMORY_CONFIG'),
    ('OptcDataFormatControl', 'ODM{n}_OPTC_DATA_FORMAT_CONTROL'),
    ('OptcBytesPerPixel', 'ODM{n}_OPTC_BYTES_PER_PIXEL'),
    ('OptcWidthControl', 'ODM{n}_OPTC_WIDTH_CONTROL'),
    ('OptcWidthControl2', 'ODM{n}_OPTC_WIDTH_CONTROL2'),
    # HUBP (12.4)
    ('DchubpCntl', 'HUBP{n}_DCHUBP_CNTL'),
    ('HubpClkCntl', 'HUBP{n}_HUBP_CLK_CNTL'),
    ('DcsurfSurfaceConfig', 'HUBP{n}_DCSURF_SURFACE_CONFIG'),
    ('DcsurfAddrConfig', 'HUBP{n}_DCSURF_ADDR_CONFIG'),
    ('DcsurfTilingConfig', 'HUBP{n}_DCSURF_TILING_CONFIG'),
    ('DcsurfPriViewportStart', 'HUBP{n}_DCSURF_PRI_VIEWPORT_START'),
    ('DcsurfPriViewportDimension', 'HUBP{n}_DCSURF_PRI_VIEWPORT_DIMENSION'),
    ('DcsurfPriViewportStartC', 'HUBP{n}_DCSURF_PRI_VIEWPORT_START_C'),
    ('DcsurfPriViewportDimensionC', 'HUBP{n}_DCSURF_PRI_VIEWPORT_DIMENSION_C'),
    ('DchubpMallConfig', 'HUBP{n}_DCHUBP_MALL_CONFIG'),
    ('DcsurfSurfacePitch', 'HUBPREQ{n}_DCSURF_SURFACE_PITCH'),
    ('DcsurfSurfacePitchC', 'HUBPREQ{n}_DCSURF_SURFACE_PITCH_C'),
    ('VmidSettings0', 'HUBPREQ{n}_VMID_SETTINGS_0'),
    ('DcsurfPrimarySurfaceAddress', 'HUBPREQ{n}_DCSURF_PRIMARY_SURFACE_ADDRESS'),
    ('DcsurfPrimarySurfaceAddressHigh', 'HUBPREQ{n}_DCSURF_PRIMARY_SURFACE_ADDRESS_HIGH'),
    ('DcsurfPrimarySurfaceAddressC', 'HUBPREQ{n}_DCSURF_PRIMARY_SURFACE_ADDRESS_C'),
    ('DcsurfPrimarySurfaceAddressHighC', 'HUBPREQ{n}_DCSURF_PRIMARY_SURFACE_ADDRESS_HIGH_C'),
    ('DcsurfPrimaryMetaSurfaceAddress', 'HUBPREQ{n}_DCSURF_PRIMARY_META_SURFACE_ADDRESS'),
    ('DcsurfPrimaryMetaSurfaceAddressHigh', 'HUBPREQ{n}_DCSURF_PRIMARY_META_SURFACE_ADDRESS_HIGH'),
    ('DcsurfSurfaceControl', 'HUBPREQ{n}_DCSURF_SURFACE_CONTROL'),
    ('DcsurfFlipControl', 'HUBPREQ{n}_DCSURF_FLIP_CONTROL'),
    ('DcsurfSurfaceFlipInterrupt', 'HUBPREQ{n}_DCSURF_SURFACE_FLIP_INTERRUPT'),
    ('DcsurfSurfaceEarliestInuse', 'HUBPREQ{n}_DCSURF_SURFACE_EARLIEST_INUSE'),
    ('DcsurfSurfaceEarliestInuseHigh', 'HUBPREQ{n}_DCSURF_SURFACE_EARLIEST_INUSE_HIGH'),
    ('HubpretControl', 'HUBPRET{n}_HUBPRET_CONTROL'),
    ('DchubpVmpgConfig', 'HUBP{n}_DCHUBP_VMPG_CONFIG'),
    ('DcsurfPrimaryMetaSurfaceAddressC', 'HUBPREQ{n}_DCSURF_PRIMARY_META_SURFACE_ADDRESS_C'),
    ('DcsurfPrimaryMetaSurfaceAddressHighC', 'HUBPREQ{n}_DCSURF_PRIMARY_META_SURFACE_ADDRESS_HIGH_C'),
    ('DcsurfSecondarySurfaceAddress', 'HUBPREQ{n}_DCSURF_SECONDARY_SURFACE_ADDRESS'),
    ('DcsurfSecondarySurfaceAddressHigh', 'HUBPREQ{n}_DCSURF_SECONDARY_SURFACE_ADDRESS_HIGH'),
    ('DcsurfSecondaryMetaSurfaceAddress', 'HUBPREQ{n}_DCSURF_SECONDARY_META_SURFACE_ADDRESS'),
    ('DcsurfSecondaryMetaSurfaceAddressHigh', 'HUBPREQ{n}_DCSURF_SECONDARY_META_SURFACE_ADDRESS_HIGH'),
    # DCN 1.0 per-HUBP copy of the VM state (9.1)
    ('HubpVmSystemApertureDefaultAddrMsb', 'HUBPREQ{n}_DCN_VM_SYSTEM_APERTURE_DEFAULT_ADDR_MSB'),
    ('HubpVmSystemApertureDefaultAddrLsb', 'HUBPREQ{n}_DCN_VM_SYSTEM_APERTURE_DEFAULT_ADDR_LSB'),
    ('HubpVmSystemApertureLowAddrMsb', 'HUBPREQ{n}_DCN_VM_SYSTEM_APERTURE_LOW_ADDR_MSB'),
    ('HubpVmSystemApertureLowAddrLsb', 'HUBPREQ{n}_DCN_VM_SYSTEM_APERTURE_LOW_ADDR_LSB'),
    ('HubpVmSystemApertureHighAddrMsb', 'HUBPREQ{n}_DCN_VM_SYSTEM_APERTURE_HIGH_ADDR_MSB'),
    ('HubpVmSystemApertureHighAddrLsb', 'HUBPREQ{n}_DCN_VM_SYSTEM_APERTURE_HIGH_ADDR_LSB'),
    ('HubpVmContext0PageTableBaseAddrMsb', 'HUBPREQ{n}_DCN_VM_CONTEXT0_PAGE_TABLE_BASE_ADDR_MSB'),
    ('HubpVmContext0PageTableBaseAddrLsb', 'HUBPREQ{n}_DCN_VM_CONTEXT0_PAGE_TABLE_BASE_ADDR_LSB'),
    ('HubpVmContext0PageTableStartAddrMsb', 'HUBPREQ{n}_DCN_VM_CONTEXT0_PAGE_TABLE_START_ADDR_MSB'),
    ('HubpVmContext0PageTableStartAddrLsb', 'HUBPREQ{n}_DCN_VM_CONTEXT0_PAGE_TABLE_START_ADDR_LSB'),
    ('HubpVmContext0PageTableEndAddrMsb', 'HUBPREQ{n}_DCN_VM_CONTEXT0_PAGE_TABLE_END_ADDR_MSB'),
    ('HubpVmContext0PageTableEndAddrLsb', 'HUBPREQ{n}_DCN_VM_CONTEXT0_PAGE_TABLE_END_ADDR_LSB'),
    ('HubpVmContext0FaultDefaultAddrMsb', 'HUBPREQ{n}_DCN_VM_CONTEXT0_PROTECTION_FAULT_DEFAULT_ADDR_MSB'),
    ('HubpVmContext0FaultDefaultAddrLsb', 'HUBPREQ{n}_DCN_VM_CONTEXT0_PROTECTION_FAULT_DEFAULT_ADDR_LSB'),
    ('HubpVmMxL1TlbCntl', 'HUBPREQ{n}_DCN_VM_MX_L1_TLB_CNTL'),
    # HUBP cursor (5.2, 9.2). From DCN 2.0 to 4.2 the companions list the cursor registers of pipe 0 only (CURSOR{n}_0_*); the other
    # pipes are synthesised at pipe 0's offset plus the pipe's HUBP stride ("~" below), which DCN 1.0 and DCN 6.0 list in full.
    ('CursorControl', 'CURSOR{n}_CURSOR_CONTROL|CURSOR0_{n}_CURSOR_CONTROL|CURSOR{n}_0_CURSOR_CONTROL~HUBP{n}_DCHUBP_CNTL'),
    ('CursorSurfaceAddress', 'CURSOR{n}_CURSOR_SURFACE_ADDRESS|CURSOR0_{n}_CURSOR_SURFACE_ADDRESS|CURSOR{n}_0_CURSOR_SURFACE_ADDRESS~HUBP{n}_DCHUBP_CNTL'),
    ('CursorSurfaceAddressHigh', 'CURSOR{n}_CURSOR_SURFACE_ADDRESS_HIGH|CURSOR0_{n}_CURSOR_SURFACE_ADDRESS_HIGH|CURSOR{n}_0_CURSOR_SURFACE_ADDRESS_HIGH~HUBP{n}_DCHUBP_CNTL'),
    ('CursorSize', 'CURSOR{n}_CURSOR_SIZE|CURSOR0_{n}_CURSOR_SIZE|CURSOR{n}_0_CURSOR_SIZE~HUBP{n}_DCHUBP_CNTL'),
    ('CursorPosition', 'CURSOR{n}_CURSOR_POSITION|CURSOR0_{n}_CURSOR_POSITION|CURSOR{n}_0_CURSOR_POSITION~HUBP{n}_DCHUBP_CNTL'),
    ('CursorHotSpot', 'CURSOR{n}_CURSOR_HOT_SPOT|CURSOR0_{n}_CURSOR_HOT_SPOT|CURSOR{n}_0_CURSOR_HOT_SPOT~HUBP{n}_DCHUBP_CNTL'),
    ('CursorDstOffset', 'CURSOR{n}_CURSOR_DST_OFFSET|CURSOR0_{n}_CURSOR_DST_OFFSET|CURSOR{n}_0_CURSOR_DST_OFFSET~HUBP{n}_DCHUBP_CNTL'),
    ('CursorSettings', 'HUBPREQ{n}_CURSOR_SETTINGS|HUBPREQ{n}_CURSOR_SETTINS'),
    # Per-pipe DLG/TTU timing and request sizes (11.6): the values the bandwidth model computes for each pipe
    ('DlgBlankOffset0', 'HUBPREQ{n}_BLANK_OFFSET_0'),
    ('DlgBlankOffset1', 'HUBPREQ{n}_BLANK_OFFSET_1'),
    ('DlgDstDimensions', 'HUBPREQ{n}_DST_DIMENSIONS'),
    ('DlgDstAfterScaler', 'HUBPREQ{n}_DST_AFTER_SCALER'),
    ('DlgPrefetchSettings', 'HUBPREQ{n}_PREFETCH_SETTINGS|HUBPREQ{n}_PREFETCH_SETTINS'),
    ('DlgPrefetchSettingsC', 'HUBPREQ{n}_PREFETCH_SETTINGS_C|HUBPREQ{n}_PREFETCH_SETTINS_C'),
    ('DlgPerLineDeliveryPre', 'HUBPREQ{n}_PER_LINE_DELIVERY_PRE'),
    ('DlgPerLineDelivery', 'HUBPREQ{n}_PER_LINE_DELIVERY'),
    ('DlgRefFreqToPixFreq', 'HUBPREQ{n}_REF_FREQ_TO_PIX_FREQ'),
    ('DlgDstYDeltaDrqLimit', 'HUBPREQ{n}_DST_Y_DELTA_DRQ_LIMIT'),
    ('TtuQosWm', 'HUBPREQ{n}_DCN_TTU_QOS_WM'),
    ('TtuGlobalCntl', 'HUBPREQ{n}_DCN_GLOBAL_TTU_CNTL'),
    ('TtuSurf0Cntl0', 'HUBPREQ{n}_DCN_SURF0_TTU_CNTL0'),
    ('TtuSurf0Cntl1', 'HUBPREQ{n}_DCN_SURF0_TTU_CNTL1'),
    ('TtuSurf1Cntl0', 'HUBPREQ{n}_DCN_SURF1_TTU_CNTL0'),
    ('TtuSurf1Cntl1', 'HUBPREQ{n}_DCN_SURF1_TTU_CNTL1'),
    ('TtuCur0Cntl0', 'HUBPREQ{n}_DCN_CUR0_TTU_CNTL0'),
    ('TtuCur0Cntl1', 'HUBPREQ{n}_DCN_CUR0_TTU_CNTL1'),
    ('TtuCur1Cntl0', 'HUBPREQ{n}_DCN_CUR1_TTU_CNTL0'),
    ('TtuCur1Cntl1', 'HUBPREQ{n}_DCN_CUR1_TTU_CNTL1'),
    ('DchubpReqSizeConfig', 'HUBP{n}_DCHUBP_REQ_SIZE_CONFIG'),
    ('DchubpReqSizeConfigC', 'HUBP{n}_DCHUBP_REQ_SIZE_CONFIG_C'),
] + [('DlgVblankParameters%d' % k, 'HUBPREQ{n}_VBLANK_PARAMETERS_%d' % k) for k in range(7)] + [
] + [('DlgFlipParameters%d' % k, 'HUBPREQ{n}_FLIP_PARAMETERS_%d' % k) for k in range(7)] + [
] + [('DlgNomParameters%d' % k, 'HUBPREQ{n}_NOM_PARAMETERS_%d' % k) for k in range(8)] + [
    # DCHUBBUB arbiter and watermarks (11.6, 15.4); {L} is the watermark set A..D (instances 0..3)
    ('DchubbubArbDfReqOutstand', 'DCHUBBUB_ARB_DF_REQ_OUTSTAND'),
    ('DchubbubWmDataUrgency', 'DCHUBBUB_ARB_DATA_URGENCY_WATERMARK_{L}'),
    ('DchubbubWmPteMetaUrgency', 'DCHUBBUB_ARB_PTE_META_URGENCY_WATERMARK_{L}'),
    ('DchubbubWmRefcycPerTripToMemory', 'DCHUBBUB_ARB_REFCYC_PER_TRIP_TO_MEMORY_{L}'),
    ('DchubbubWmSrEnter', 'DCHUBBUB_ARB_ALLOW_SR_ENTER_WATERMARK_{L}'),
    ('DchubbubWmSrExit', 'DCHUBBUB_ARB_ALLOW_SR_EXIT_WATERMARK_{L}'),
    ('DchubbubWmDramClkChange', 'DCHUBBUB_ARB_ALLOW_DRAM_CLK_CHANGE_WATERMARK_{L}'),
    ('DchubbubWmUclkPstateChange', 'DCHUBBUB_ARB_UCLK_PSTATE_CHANGE_WATERMARK_{L}'),
    ('DchubbubWmFclkPstateChange', 'DCHUBBUB_ARB_FCLK_PSTATE_CHANGE_WATERMARK_{L}'),
    ('DchubbubWmUsrRetraining', 'DCHUBBUB_ARB_USR_RETRAINING_WATERMARK_{L}'),
    ('DchubbubWmFracUrgBwNom', 'DCHUBBUB_ARB_FRAC_URG_BW_NOM_{L}'),
    ('DchubbubWmFracUrgBwFlip', 'DCHUBBUB_ARB_FRAC_URG_BW_FLIP_{L}'),
    ('DchubbubCompbufReservedSpace', 'COMPBUF_RESERVED_SPACE|DCHUBBUB_COMPBUF_RESERVED_SPACE'),
    ('DchubbubDebugCtrl0', 'DCHUBBUB_DEBUG_CTRL_0|DCHUBBUB_DEBUG_CTRL_{n}@0'),
    # DPP (11.1, 11.3)
    ('DppControl', 'DPP_TOP{n}_DPP_CONTROL'),
    ('CnvcFormatControl', 'CNVC_CFG{n}_FORMAT_CONTROL'),
    ('CnvcSurfacePixelFormat', 'CNVC_CFG{n}_CNVC_SURFACE_PIXEL_FORMAT'),
    ('DppCursor0Control', 'CNVC_CUR{n}_CURSOR0_CONTROL|CM_CUR{n}_CURSOR0_CONTROL'),
    ('DppCursor0Color0', 'CNVC_CUR{n}_CURSOR0_COLOR0|CM_CUR{n}_CURSOR0_COLOR0'),
    ('DppCursor0Color1', 'CNVC_CUR{n}_CURSOR0_COLOR1|CM_CUR{n}_CURSOR0_COLOR1'),
    ('SclMode', 'DSCL{n}_SCL_MODE'),
    ('SclTapControl', 'DSCL{n}_SCL_TAP_CONTROL'),
    ('Dscl2TapControl', 'DSCL{n}_DSCL_2TAP_CONTROL'),
    ('SclCoefRamTapSelect', 'DSCL{n}_SCL_COEF_RAM_TAP_SELECT'),
    ('SclCoefRamTapData', 'DSCL{n}_SCL_COEF_RAM_TAP_DATA'),
    ('SclHorzFilterScaleRatio', 'DSCL{n}_SCL_HORZ_FILTER_SCALE_RATIO'),
    ('SclHorzFilterInit', 'DSCL{n}_SCL_HORZ_FILTER_INIT'),
    ('SclHorzFilterScaleRatioC', 'DSCL{n}_SCL_HORZ_FILTER_SCALE_RATIO_C'),
    ('SclHorzFilterInitC', 'DSCL{n}_SCL_HORZ_FILTER_INIT_C'),
    ('SclVertFilterScaleRatio', 'DSCL{n}_SCL_VERT_FILTER_SCALE_RATIO'),
    ('SclVertFilterInit', 'DSCL{n}_SCL_VERT_FILTER_INIT'),
    ('SclVertFilterInitBot', 'DSCL{n}_SCL_VERT_FILTER_INIT_BOT'),
    ('SclVertFilterScaleRatioC', 'DSCL{n}_SCL_VERT_FILTER_SCALE_RATIO_C'),
    ('SclVertFilterInitC', 'DSCL{n}_SCL_VERT_FILTER_INIT_C'),
    ('SclVertFilterInitBotC', 'DSCL{n}_SCL_VERT_FILTER_INIT_BOT_C'),
    ('DsclOtgHBlank', 'DSCL{n}_OTG_H_BLANK'),
    ('DsclOtgVBlank', 'DSCL{n}_OTG_V_BLANK'),
    ('RecoutStart', 'DSCL{n}_RECOUT_START'),
    ('RecoutSize', 'DSCL{n}_RECOUT_SIZE'),
    ('MpcSize', 'DSCL{n}_MPC_SIZE'),
    ('LbDataFormat', 'DSCL{n}_LB_DATA_FORMAT'),
    ('LbMemoryCtrl', 'DSCL{n}_LB_MEMORY_CTRL'),
    ('DsclMemPwrCtrl', 'DSCL{n}_DSCL_MEM_PWR_CTRL'),
    ('DsclMemPwrStatus', 'DSCL{n}_DSCL_MEM_PWR_STATUS'),
    # MPC (12.3)
    ('MpccTopSel', 'MPCC{n}_MPCC_TOP_SEL'),
    ('MpccBotSel', 'MPCC{n}_MPCC_BOT_SEL'),
    ('MpccOppId', 'MPCC{n}_MPCC_OPP_ID'),
    ('MpccUpdateLockSel', 'MPCC{n}_MPCC_UPDATE_LOCK_SEL'),
    ('MpccControl', 'MPCC{n}_MPCC_CONTROL'),
    ('MpccStatus', 'MPCC{n}_MPCC_STATUS'),
    ('MpccTopGain', 'MPCC{n}_MPCC_TOP_GAIN'),
    ('MpccBotGainInside', 'MPCC{n}_MPCC_BOT_GAIN_INSIDE'),
    ('MpccBotGainOutside', 'MPCC{n}_MPCC_BOT_GAIN_OUTSIDE'),
    ('MpccBgRCr', 'MPCC{n}_MPCC_BG_R_CR'),
    ('MpccBgGY', 'MPCC{n}_MPCC_BG_G_Y'),
    ('MpccBgBCb', 'MPCC{n}_MPCC_BG_B_CB'),
    ('MpcOutMux', 'MPC_OUT{n}_MUX'),
    ('MpcOutDenormControl', 'MPC_OUT{n}_DENORM_CONTROL'),
    ('MpcOutDenormClampGY', 'MPC_OUT{n}_DENORM_CLAMP_G_Y'),
    ('MpcOutDenormClampBCb', 'MPC_OUT{n}_DENORM_CLAMP_B_CB'),
    # OPP (5.2, 11.5, 12.5)
    ('OppPipeControl', 'OPP_PIPE{n}_OPP_PIPE_CONTROL'),
    ('FmtBitDepthControl', 'FMT{n}_FMT_BIT_DEPTH_CONTROL'),
    ('FmtControl', 'FMT{n}_FMT_CONTROL'),
    ('FmtClampCntl', 'FMT{n}_FMT_CLAMP_CNTL'),
    ('FmtDynamicExpCntl', 'FMT{n}_FMT_DYNAMIC_EXP_CNTL'),
    ('Fmt422Control', 'FMT{n}_FMT_422_CONTROL'),
    ('FmtClampComponentR', 'FMT{n}_FMT_CLAMP_COMPONENT_R'),
    ('FmtClampComponentG', 'FMT{n}_FMT_CLAMP_COMPONENT_G'),
    ('FmtClampComponentB', 'FMT{n}_FMT_CLAMP_COMPONENT_B'),
    ('FmtMap420MemoryControl', 'FMT{n}_FMT_MAP420_MEMORY_CONTROL'),
    ('OppbufControl', 'OPPBUF{n}_OPPBUF_CONTROL'),
    ('DpgControl', 'DPG{n}_DPG_CONTROL'),
    ('DpgDimensions', 'DPG{n}_DPG_DIMENSIONS'),
    ('DpgOffsetSegment', 'DPG{n}_DPG_OFFSET_SEGMENT'),
    ('DpgColourRCr', 'DPG{n}_DPG_COLOUR_R_CR'),
    ('DpgColourGY', 'DPG{n}_DPG_COLOUR_G_Y'),
    ('DpgColourBCb', 'DPG{n}_DPG_COLOUR_B_CB'),
    ('DpgRampControl', 'DPG{n}_DPG_RAMP_CONTROL'),
    ('DpgStatus', 'DPG{n}_DPG_STATUS'),
    # DSC (12.6)
    ('DscTopControl', 'DSC_TOP{n}_DSC_TOP_CONTROL'),
    ('DscrmDscForwardConfig', 'DSCRM{n}_DSCRM_DSC_FORWARD_CONFIG'),
    # DSC encoder (DisplayCore.md 12.6, Dcn60.md 13)
    ('DsccConfig0', 'DSCC{n}_DSCC_CONFIG0'),
    ('DsccConfig1', 'DSCC{n}_DSCC_CONFIG1'),
    ('DsccifConfig0', 'DSCCIF{n}_DSCCIF_CONFIG0'),
    ('DsccifConfig1', 'DSCCIF{n}_DSCCIF_CONFIG1'),
] + [('DsccPpsConfig%d' % k, 'DSCC{n}_DSCC_PPS_CONFIG%d' % k) for k in range(23)] + [
    # DIO: HPD, AUX, DIG, DP (12.8, 12.9, 12.14, 12.15)
    ('DcHpdIntStatus', 'HPD{n}_DC_HPD_INT_STATUS|DC_HPD{n}_INT_STATUS^1'),
    ('DcHpdIntControl', 'HPD{n}_DC_HPD_INT_CONTROL|DC_HPD{n}_INT_CONTROL^1'),
    ('DcHpdControl', 'HPD{n}_DC_HPD_CONTROL'),
    ('DcHpdToggleFiltCntl', 'HPD{n}_DC_HPD_TOGGLE_FILT_CNTL'),
    ('AuxControl', 'DP_AUX{n}_AUX_CONTROL'),
    ('AuxSwControl', 'DP_AUX{n}_AUX_SW_CONTROL'),
    ('AuxArbControl', 'DP_AUX{n}_AUX_ARB_CONTROL'),
    ('AuxInterruptControl', 'DP_AUX{n}_AUX_INTERRUPT_CONTROL'),
    ('AuxSwStatus', 'DP_AUX{n}_AUX_SW_STATUS'),
    ('AuxSwData', 'DP_AUX{n}_AUX_SW_DATA'),
    ('AuxDphyRxControl0', 'DP_AUX{n}_AUX_DPHY_RX_CONTROL0'),
    ('AuxDphyRxControl1', 'DP_AUX{n}_AUX_DPHY_RX_CONTROL1'),
    ('AuxDphyTxControl', 'DP_AUX{n}_AUX_DPHY_TX_CONTROL'),
    ('AuxpImpcal', 'AUXP_IMPCAL'),
    ('AuxnImpcal', 'AUXN_IMPCAL'),
    ('TmdsCtlBits', 'DIG{n}_TMDS_CTL_BITS'),
    ('DigFeCntl', 'DIG{n}_DIG_FE_CNTL'),
    ('DigBeCntl', 'DIG{n}_DIG_BE_CNTL'),
    ('DigBeEnCntl', 'DIG{n}_DIG_BE_EN_CNTL'),
    ('DigClockPattern', 'DIG{n}_DIG_CLOCK_PATTERN'),
    ('DigFifoStatus', 'DIG{n}_DIG_FIFO_STATUS'),
    ('HdmiControl', 'DIG{n}_HDMI_CONTROL'),
    ('DpPixelFormat', 'DP{n}_DP_PIXEL_FORMAT'),
    ('DpVidStreamCntl', 'DP{n}_DP_VID_STREAM_CNTL'),
    ('DpSteerFifo', 'DP{n}_DP_STEER_FIFO'),
    ('DpVidTiming', 'DP{n}_DP_VID_TIMING'),
    ('DpVidN', 'DP{n}_DP_VID_N'),
    ('DpVidM', 'DP{n}_DP_VID_M'),
    ('DpLinkCntl', 'DP{n}_DP_LINK_CNTL'),
    ('DpDphyCntl', 'DP{n}_DP_DPHY_CNTL'),
    ('DpDphyTrainingPatternSel', 'DP{n}_DP_DPHY_TRAINING_PATTERN_SEL'),
    ('DpDphyPrbsCntl', 'DP{n}_DP_DPHY_PRBS_CNTL'),
    ('DpDphyScramCntl', 'DP{n}_DP_DPHY_SCRAM_CNTL'),
    ('DpDphyInternalCtrl', 'DP{n}_DP_DPHY_INTERNAL_CTRL'),
    ('DpConfig', 'DP{n}_DP_CONFIG'),
    ('DpMsaMisc', 'DP{n}_DP_MSA_MISC'),
    ('DpMsaTimingParam1', 'DP{n}_DP_MSA_TIMING_PARAM1'),
    ('DpMsaTimingParam2', 'DP{n}_DP_MSA_TIMING_PARAM2'),
    ('DpMsaTimingParam3', 'DP{n}_DP_MSA_TIMING_PARAM3'),
    ('DpMsaTimingParam4', 'DP{n}_DP_MSA_TIMING_PARAM4'),
    ('DpSecCntl', 'DP{n}_DP_SEC_CNTL'),
    # DIO link encoder (12.8): compliance symbols, PSR fast training, MST time slots
    ('DpDphySym0', 'DP{n}_DP_DPHY_SYM0'),
    ('DpDphySym1', 'DP{n}_DP_DPHY_SYM1'),
    ('DpDphySym2', 'DP{n}_DP_DPHY_SYM2'),
    ('DpDphyFastTraining', 'DP{n}_DP_DPHY_FAST_TRAINING'),
    ('DpDphyBsSrSwapCntl', 'DP{n}_DP_DPHY_BS_SR_SWAP_CNTL'),
    ('DpMseSat0', 'DP{n}_DP_MSE_SAT0'),
    ('DpMseSat1', 'DP{n}_DP_MSE_SAT1'),
    ('DpMseSat2', 'DP{n}_DP_MSE_SAT2'),
    ('DpMseSatUpdate', 'DP{n}_DP_MSE_SAT_UPDATE'),
    # DIO stream encoder (12.9): MSA, MST rate, secondary data packets, HDMI packets, AFMT and VPG generic packets
    ('DigFifoCtrl0', 'DIG{n}_DIG_FIFO_CTRL0'),
    ('DpMsaColorimetry', 'DP{n}_DP_MSA_COLORIMETRY'),
    ('DpMseRateCntl', 'DP{n}_DP_MSE_RATE_CNTL'),
    ('DpMseRateUpdate', 'DP{n}_DP_MSE_RATE_UPDATE'),
    ('DpSecCntl1', 'DP{n}_DP_SEC_CNTL1'),
    ('DpSecCntl2', 'DP{n}_DP_SEC_CNTL2'),
    ('DpGsp11Cntl', 'DP{n}_DP_GSP11_CNTL'),
    ('DpMsaVbidMisc', 'DP{n}_DP_MSA_VBID_MISC'),
    ('HdmiVbiPacketControl', 'DIG{n}_HDMI_VBI_PACKET_CONTROL'),
    ('HdmiInfoframeControl0', 'DIG{n}_HDMI_INFOFRAME_CONTROL0'),
    ('HdmiInfoframeControl1', 'DIG{n}_HDMI_INFOFRAME_CONTROL1'),
    ('HdmiGc', 'DIG{n}_HDMI_GC'),
    ('HdmiDbControl', 'DIG{n}_HDMI_DB_CONTROL'),
] + [('HdmiGenericPacketControl%d' % k, 'DIG{n}_HDMI_GENERIC_PACKET_CONTROL%d' % k) for k in range(11)] + [
    ('AfmtCntl', 'DIG{n}_AFMT_CNTL'),
    ('AfmtVbiPacketControl', 'DIG{n}_AFMT_VBI_PACKET_CONTROL|AFMT{n}_AFMT_VBI_PACKET_CONTROL'),
    ('AfmtVbiPacketControl1', 'DIG{n}_AFMT_VBI_PACKET_CONTROL1'),
    ('AfmtGenericHdr', 'DIG{n}_AFMT_GENERIC_HDR'),
] + [('AfmtGeneric%d' % k, 'DIG{n}_AFMT_GENERIC_%d' % k) for k in range(8)] + [
    ('VpgGenericPacketAccessCtrl', 'VPG{n}_VPG_GENERIC_PACKET_ACCESS_CTRL'),
    ('VpgGenericPacketData', 'VPG{n}_VPG_GENERIC_PACKET_DATA'),
    ('VpgGspFrameUpdateCtrl', 'VPG{n}_VPG_GSP_FRAME_UPDATE_CTRL'),
    ('VpgGspImmediateUpdateCtrl', 'VPG{n}_VPG_GSP_IMMEDIATE_UPDATE_CTRL'),
    ('VpgGenericStatus', 'VPG{n}_VPG_GENERIC_STATUS'),
    # DCE CRTC and graphics surface (DisplayCore.md 7.1, 12.2.6, 18 step 2)
    ('CrtcControl', 'CRTC{n}_CRTC_CONTROL'),
    ('CrtcStatus', 'CRTC{n}_CRTC_STATUS'),
    ('CrtcStatusPosition', 'CRTC{n}_CRTC_STATUS_POSITION'),
    ('CrtcStatusFrameCount', 'CRTC{n}_CRTC_STATUS_FRAME_COUNT'),
    ('CrtcBlankControl', 'CRTC{n}_CRTC_BLANK_CONTROL'),
    ('CrtcDoubleBufferControl', 'CRTC{n}_CRTC_DOUBLE_BUFFER_CONTROL'),
    ('CrtcMasterUpdateMode', 'CRTC{n}_CRTC_MASTER_UPDATE_MODE'),
    ('CrtcMasterUpdateLock', 'CRTC{n}_CRTC_MASTER_UPDATE_LOCK'),
    # DCE 7.1 steps 2 and 3: the pre-fetch unit (DCE 11.x) and the underlay clock (DCE 11.0)
    ('DvmmPteReq', 'DVMM_PTE_REQ'),
    ('UnpDvmmPteControl', 'UNP_DVMM_PTE_CONTROL'),
    ('DcfevClockControl', 'DCFEV_CLOCK_CONTROL'),
    # DCN 7.2 step 12: the DIO memories powered down when unused
    ('DioMemPwrCtrl', 'DIO_MEM_PWR_CTRL'),
    ('GrphEnable', 'DCP{n}_GRPH_ENABLE'),
    ('GrphControl', 'DCP{n}_GRPH_CONTROL'),
    ('GrphPrimarySurfaceAddress', 'DCP{n}_GRPH_PRIMARY_SURFACE_ADDRESS'),
    ('GrphPrimarySurfaceAddressHigh', 'DCP{n}_GRPH_PRIMARY_SURFACE_ADDRESS_HIGH'),
    ('GrphPitch', 'DCP{n}_GRPH_PITCH'),
    ('GrphUpdate', 'DCP{n}_GRPH_UPDATE'),
    ('GrphFlipControl', 'DCP{n}_GRPH_FLIP_CONTROL'),
    # DCE surface set-up and stereo flips (12.2.6, 9.3 DCE) and the CRTC count control the driver writes after the VBIOS timing
    ('GrphSwapCntl', 'DCP{n}_GRPH_SWAP_CNTL'),
    ('GrphSecondarySurfaceAddress', 'DCP{n}_GRPH_SECONDARY_SURFACE_ADDRESS'),
    ('GrphSecondarySurfaceAddressHigh', 'DCP{n}_GRPH_SECONDARY_SURFACE_ADDRESS_HIGH'),
    ('GrphXStart', 'DCP{n}_GRPH_X_START'),
    ('GrphYStart', 'DCP{n}_GRPH_Y_START'),
    ('GrphXEnd', 'DCP{n}_GRPH_X_END'),
    ('GrphYEnd', 'DCP{n}_GRPH_Y_END'),
    ('PrescaleGrphControl', 'DCP{n}_PRESCALE_GRPH_CONTROL'),
    ('HwRotation', 'DCP{n}_HW_ROTATION'),
    ('CrtcCountControl', 'CRTC{n}_CRTC_COUNT_CONTROL'),
    # DCE interrupts (DisplayCore.md 14)
    ('CrtcInterruptControl', 'CRTC{n}_CRTC_INTERRUPT_CONTROL'),
    ('CrtcVUpdateIntStatus', 'CRTC{n}_CRTC_V_UPDATE_INT_STATUS'),
    ('CrtcVerticalInterrupt0Control', 'CRTC{n}_CRTC_VERTICAL_INTERRUPT0_CONTROL'),
    ('GrphInterruptControl', 'DCP{n}_GRPH_INTERRUPT_CONTROL'),
    ('GrphInterruptStatus', 'DCP{n}_GRPH_INTERRUPT_STATUS'),
    # eDP panel power sequencer and PWM backlight (12.10.1, 12.10.2): LVTMA_* on DCE to DCN 3.0, PANEL_PWRSEQ{n}/BL_PWM{n} on DCN 3.0.1,
    # PWRSEQ{n}_* (backlight only) from DCN 3.1. The LVTMA_ field spelling is renamed to PANEL_ (FIELD_RENAMES).
    ('PanelPwrseqCntl', 'LVTMA_PWRSEQ_CNTL|PANEL_PWRSEQ{n}_CNTL'),
    ('PanelPwrseqState', 'LVTMA_PWRSEQ_STATE|PANEL_PWRSEQ{n}_STATE'),
    ('PanelPwrseqRefDiv', 'LVTMA_PWRSEQ_REF_DIV|PANEL_PWRSEQ{n}_REF_DIV|PANEL_PWRSEQ_REF_DIV1'),
    ('BlPwmCntl', 'BL_PWM_CNTL|BL_PWM{n}_CNTL|PWRSEQ{n}_BL_PWM_CNTL'),
    ('BlPwmCntl2', 'BL_PWM_CNTL{n}@2|BL_PWM{n}_CNTL2|PWRSEQ{n}_BL_PWM_CNTL2'),
    ('BlPwmPeriodCntl', 'BL_PWM_PERIOD_CNTL|BL_PWM{n}_PERIOD_CNTL|PWRSEQ{n}_BL_PWM_PERIOD_CNTL'),
    ('BlPwmGrp1RegLock', 'BL_PWM_GRP{n}_REG_LOCK@1|BL_PWM{n}_GRP1_REG_LOCK|PWRSEQ{n}_BL_PWM_GRP1_REG_LOCK'),
    # ABM (12.10.3): one per OPP on DCN (ABM{n}_), the single one of DCE (DC_ABM1_ / BL1_PWM_, listed as instance 1). The DCN fields'
    # ABM1_ prefix is kept as ABM1_ on both (FIELD_RENAMES).
    ('Bl1PwmUserLevel', 'ABM{n}_BL1_PWM_USER_LEVEL|BL{n}_PWM_USER_LEVEL@1'),
    ('Bl1PwmTargetAbmLevel', 'ABM{n}_BL1_PWM_TARGET_ABM_LEVEL|BL{n}_PWM_TARGET_ABM_LEVEL@1'),
    ('Bl1PwmCurrentAbmLevel', 'ABM{n}_BL1_PWM_CURRENT_ABM_LEVEL|BL{n}_PWM_CURRENT_ABM_LEVEL@1'),
    ('Bl1PwmBlUpdateSampleRate', 'ABM{n}_BL1_PWM_BL_UPDATE_SAMPLE_RATE|BL{n}_PWM_BL_UPDATE_SAMPLE_RATE@1'),
    ('DcAbm1HgSampleRate', 'ABM{n}_DC_ABM1_HG_SAMPLE_RATE|DC_ABM{n}_HG_SAMPLE_RATE@1'),
    ('DcAbm1LsSampleRate', 'ABM{n}_DC_ABM1_LS_SAMPLE_RATE|DC_ABM{n}_LS_SAMPLE_RATE@1'),
    ('DcAbm1HgMiscCtrl', 'ABM{n}_DC_ABM1_HG_MISC_CTRL|DC_ABM{n}_HG_MISC_CTRL@1'),
    ('DcAbm1IpcscCoeffSel', 'ABM{n}_DC_ABM1_IPCSC_COEFF_SEL|DC_ABM{n}_IPCSC_COEFF_SEL@1'),
    ('DcAbm1LsMinMaxPixelValueThres', 'ABM{n}_DC_ABM1_LS_MIN_MAX_PIXEL_VALUE_THRES|DC_ABM{n}_LS_MIN_MAX_PIXEL_VALUE_THRES@1'),
    ('DcAbm1HglsRegReadProgress', 'ABM{n}_DC_ABM1_HGLS_REG_READ_PROGRESS|DC_ABM{n}_HGLS_REG_READ_PROGRESS@1'),
    # Audio (12.11): the stream encoder's audio source and the HDMI audio clock regeneration values of the DIO
    ('AfmtAudioSrcControl', 'DIG{n}_AFMT_AUDIO_SRC_CONTROL|AFMT{n}_AFMT_AUDIO_SRC_CONTROL'),
    ('HdmiAcrPacketControl', 'DIG{n}_HDMI_ACR_PACKET_CONTROL'),
    ('HdmiAcr320', 'DIG{n}_HDMI_ACR_32_0'),
    ('HdmiAcr321', 'DIG{n}_HDMI_ACR_32_1'),
    ('HdmiAcr440', 'DIG{n}_HDMI_ACR_44_0'),
    ('HdmiAcr441', 'DIG{n}_HDMI_ACR_44_1'),
    ('HdmiAcr480', 'DIG{n}_HDMI_ACR_48_0'),
    ('HdmiAcr481', 'DIG{n}_HDMI_ACR_48_1'),
    # HPO DP, 128b/132b (DisplayCore.md 12.13, Sequences.md 1). Before DCN 6.0 the companions list the DP_SYM32_ENC registers of stream
    # encoder 0 only (DP_SYM32_ENC0_*); the other encoders are synthesised at encoder 0's offset plus the DP_STREAM_ENC stride ("~"),
    # which DCN 6.0 lists in full (check_hpo_layouts compares the two there).
    ('HpoTopClockControl', 'HPO_TOP_CLOCK_CONTROL'),
    ('HpoTopHwControl', 'HPO_TOP_HW_CONTROL'),
    ('DpStreamMapperControl', 'DP_STREAM_MAPPER_CONTROL{n}'),
    ('DpStreamEncClockControl', 'DP_STREAM_ENC{n}_DP_STREAM_ENC_CLOCK_CONTROL'),
    ('DpStreamEncInputMuxControl', 'DP_STREAM_ENC{n}_DP_STREAM_ENC_INPUT_MUX_CONTROL'),
    ('DpStreamEncAudioControl', 'DP_STREAM_ENC{n}_DP_STREAM_ENC_AUDIO_CONTROL'),
    ('DpStreamEncRampFifo', 'DP_STREAM_ENC{n}_DP_STREAM_ENC_CLOCK_RAMP_ADJUSTER_FIFO_STATUS_CONTROL0'),
] + [('DpSym32Enc' + _cpp, 'DP_SYM32_ENC{n}_DP_SYM32_ENC_%s~DP_STREAM_ENC{n}_DP_STREAM_ENC_CLOCK_CONTROL' % _name) for _cpp, _name in [
    ('Control', 'CONTROL'), ('VidFifoControl', 'VID_FIFO_CONTROL'), ('VidMsaDoubleBufferControl', 'VID_MSA_DOUBLE_BUFFER_CONTROL'),
    ('VidPixelFormatDoubleBufferControl', 'VID_PIXEL_FORMAT_DOUBLE_BUFFER_CONTROL'), ('VidPixelFormat', 'VID_PIXEL_FORMAT'),
    ('HblankControl', 'HBLANK_CONTROL'), ('SdpGspControl0', 'SDP_GSP_CONTROL0'), ('SdpControl', 'SDP_CONTROL'),
    ('SdpAudioControl0', 'SDP_AUDIO_CONTROL0'), ('VidVbidControl', 'VID_VBID_CONTROL'), ('VidStreamControl', 'VID_STREAM_CONTROL'),
    ('VidCrcControl', 'VID_CRC_CONTROL'), ('VidMsaControl', 'VID_MSA_CONTROL')]] + [
    ('DpLinkEncClockControl', 'DP_LINK_ENC{n}_DP_LINK_ENC_CLOCK_CONTROL'),
    ('DpDphySym32Control', 'DP_DPHY_SYM32{n}_DP_DPHY_SYM32_CONTROL'),
    ('DpDphySym32Status', 'DP_DPHY_SYM32{n}_DP_DPHY_SYM32_STATUS'),
    ('DpDphySym32SatUpdate', 'DP_DPHY_SYM32{n}_DP_DPHY_SYM32_SAT_UPDATE'),
    ('DpDphySym32VcRateCntl0', 'DP_DPHY_SYM32{n}_DP_DPHY_SYM32_VC_RATE_CNTL0'),
    ('DpDphySym32SatVc0', 'DP_DPHY_SYM32{n}_DP_DPHY_SYM32_SAT_VC0'),
    ('DpDphySym32TpConfig', 'DP_DPHY_SYM32{n}_DP_DPHY_SYM32_TP_CONFIG'),
    ('DpDphySym32TpSqPulse', 'DP_DPHY_SYM32{n}_DP_DPHY_SYM32_TP_SQ_PULSE'),
    ('DpDphySym32TpCustom0', 'DP_DPHY_SYM32{n}_DP_DPHY_SYM32_TP_CUSTOM0'),
    ('RdpcsPhyCntl6', 'RDPCSTX{n}_RDPCSTX_PHY_CNTL6|RDPCSPIPE{n}_RDPCSPIPE_PHY_CNTL6'),
    # HPO HDMI FRL (DisplayCore.md 12.13, Sequences.md 2): one link and one stream encoder, not instanced. The generic packet line
    # registers are spelled with {n} (instance 0, 2, ..) up to slot 9 and with the numbers written out above (DCN 6.0: all of them).
    ('HdmiLinkEncControl', 'HDMI_LINK_ENC_CONTROL'),
    ('HdmiLinkEncClkCtrl', 'HDMI_LINK_ENC_CLK_CTRL'),
    ('HdmiFrlEncConfig', 'HDMI_FRL_ENC_CONFIG'),
    ('HdmiFrlEncConfig2', 'HDMI_FRL_ENC_CONFIG{n}@2|HDMI_FRL_ENC_CONFIG2'),
    ('HdmiFrlEncMemCtrl', 'HDMI_FRL_ENC_MEM_CTRL'),
    ('HdmiStreamEncClockControl', 'HDMI_STREAM_ENC_CLOCK_CONTROL'),
    ('HdmiStreamEncInputMuxControl', 'HDMI_STREAM_ENC_INPUT_MUX_CONTROL'),
    ('HdmiStreamEncAudioControl', 'HDMI_STREAM_ENC_AUDIO_CONTROL'),
    ('HdmiStreamEncRampFifo0', 'HDMI_STREAM_ENC_CLOCK_RAMP_ADJUSTER_FIFO_STATUS_CONTROL0'),
    ('HdmiStreamEncRampFifo2', 'HDMI_STREAM_ENC_CLOCK_RAMP_ADJUSTER_FIFO_STATUS_CONTROL2'),
    ('HdmiTbEncControl', 'HDMI_TB_ENC_CONTROL'),
    ('HdmiTbEncPixelFormat', 'HDMI_TB_ENC_PIXEL_FORMAT'),
    ('HdmiTbEncPacketControl', 'HDMI_TB_ENC_PACKET_CONTROL'),
    ('HdmiTbEncAcrPacketControl', 'HDMI_TB_ENC_ACR_PACKET_CONTROL'),
    ('HdmiTbEncVbiPacketControl1', 'HDMI_TB_ENC_VBI_PACKET_CONTROL1'),
    ('HdmiTbEncGcControl', 'HDMI_TB_ENC_GC_CONTROL'),
    ('HdmiTbEncGenericPacketControl0', 'HDMI_TB_ENC_GENERIC_PACKET_CONTROL0'),
    ('HdmiTbEncGenericPacketControl1', 'HDMI_TB_ENC_GENERIC_PACKET_CONTROL1'),
    ('HdmiTbEncGenericPacket01Line', 'HDMI_TB_ENC_GENERIC_PACKET{n}_1_LINE@0|HDMI_TB_ENC_GENERIC_PACKET0_1_LINE'),
    ('HdmiTbEncGenericPacket23Line', 'HDMI_TB_ENC_GENERIC_PACKET{n}_3_LINE@2|HDMI_TB_ENC_GENERIC_PACKET2_3_LINE'),
    ('HdmiTbEncGenericPacket45Line', 'HDMI_TB_ENC_GENERIC_PACKET{n}_5_LINE@4|HDMI_TB_ENC_GENERIC_PACKET4_5_LINE'),
    ('HdmiTbEncGenericPacket67Line', 'HDMI_TB_ENC_GENERIC_PACKET{n}_7_LINE@6|HDMI_TB_ENC_GENERIC_PACKET6_7_LINE'),
    ('HdmiTbEncGenericPacket89Line', 'HDMI_TB_ENC_GENERIC_PACKET{n}_9_LINE@8|HDMI_TB_ENC_GENERIC_PACKET8_9_LINE'),
    ('HdmiTbEncGenericPacket1011Line', 'HDMI_TB_ENC_GENERIC_PACKET10_11_LINE'),
    ('HdmiTbEncGenericPacket1213Line', 'HDMI_TB_ENC_GENERIC_PACKET12_13_LINE'),
    ('HdmiTbEncGenericPacket14Line', 'HDMI_TB_ENC_GENERIC_PACKET14_LINE'),
    ('HdmiTbEncDbControl', 'HDMI_TB_ENC_DB_CONTROL'),
    ('HdmiTbEncAcrCts', 'HDMI_TB_ENC_ACR_{n}_0'),
    ('HdmiTbEncAcrN', 'HDMI_TB_ENC_ACR_{n}_1'),
    ('HdmiTbEncMetadataPacketControl', 'HDMI_TB_ENC_METADATA_PACKET_CONTROL'),
    ('HdmiTbEncHActiveBlank', 'HDMI_TB_ENC_H_ACTIVE_BLANK'),
    ('HdmiTbEncHcActiveBlank', 'HDMI_TB_ENC_HC_ACTIVE_BLANK'),
    ('HdmiTbEncCrcCntl', 'HDMI_TB_ENC_CRC_CNTL'),
    ('HdmiTbEncMode', 'HDMI_TB_ENC_MODE'),
    ('DmeControl', 'DME{n}_DME_CONTROL'),
]

# HPO register groups the companions list only in part (DCN 6.0 lists them in full): (anchor C++ register's companion name, the
# companion name of member k, the dword distance of member k from the anchor, the members k). The code writes the members it needs as
# anchor + distance (AmdDisplayRegisterMap::write_laid_out); check_hpo_layouts verifies every listed member against this.
HPO_LAYOUTS = [
    ('DP_SYM32_ENC{e}_DP_SYM32_ENC_VID_PIXEL_FORMAT', 'DP_SYM32_ENC{e}_DP_SYM32_ENC_VID_MSA%d', lambda k: 1 + k, range(9)),
    ('DP_SYM32_ENC{e}_DP_SYM32_ENC_SDP_GSP_CONTROL0', 'DP_SYM32_ENC{e}_DP_SYM32_ENC_SDP_GSP_CONTROL%d', lambda k: k, range(15)),
    ('DP_DPHY_SYM32{n}_DP_DPHY_SYM32_VC_RATE_CNTL0', 'DP_DPHY_SYM32{n}_DP_DPHY_SYM32_VC_RATE_CNTL%d', lambda k: k, range(4)),
    ('DP_DPHY_SYM32{n}_DP_DPHY_SYM32_SAT_VC0', 'DP_DPHY_SYM32{n}_DP_DPHY_SYM32_SAT_VC%d', lambda k: k, range(4)),
    ('DP_DPHY_SYM32{n}_DP_DPHY_SYM32_TP_CUSTOM0', 'DP_DPHY_SYM32{n}_DP_DPHY_SYM32_TP_CUSTOM%d', lambda k: k, range(11)),
]

# Colour management (DisplayCore.md 11.2, Sequences.md 4). The companions list only the registers the reference driver names, and for
# most LUT blocks that is bank A's blue channel and the first region pair; the hardware has the other channels, the other region pairs
# and bank B at fixed dword distances from bank A's START_CNTL_B (the layouts below, which the companions that list a block in full show).
# So only the bank-A blue registers are selected (for their fields); check_color_layouts() verifies every register the companions do list
# for these blocks against the layout, in every table, and the code addresses the rest as START_CNTL_B + layout offset.
PWL_BLOCKS = [   # (C++ prefix, companion prefix): the RAM-based PWL curves with the DCN 3 register shape
    ('Gamcor', 'CM{n}_CM_GAMCOR_'),
    ('Blndgam', 'CM{n}_CM_BLNDGAM_'),
    ('Ogam', 'MPCC_OGAM{n}_MPCC_OGAM_'),
    ('Mcm1dlut', 'MPCC_MCM{n}_MPCC_MCM_1DLUT_'),
]
SHAPER_BLOCKS = [
    ('DppShaper', 'CM{n}_CM_SHAPER_'),
    ('McmShaper', 'MPCC_MCM{n}_MPCC_MCM_SHAPER_'),
    ('RmcmShaper', 'MPC_RMCM{n}_MPC_RMCM_SHAPER_'),
]
LUT3D_BLOCKS = [
    ('Dpp3dlut', 'CM{n}_CM_3DLUT_'),
    ('Mcm3dlut', 'MPCC_MCM{n}_MPCC_MCM_3DLUT_'),
    ('Rmcm3dlut', 'MPC_RMCM{n}_MPC_RMCM_3DLUT_'),
]
MATRIX_BLOCKS = [   # (C++ prefix, mode register, set A first register, set B first register, coefficient format register or None)
    ('DppGamutRemap', 'CM{n}_CM_GAMUT_REMAP_CONTROL', 'CM{n}_CM_GAMUT_REMAP_C11_C12', 'CM{n}_CM_GAMUT_REMAP_B_C11_C12', None),
    ('DppPostCsc', 'CM{n}_CM_POST_CSC_CONTROL', 'CM{n}_CM_POST_CSC_C11_C12', 'CM{n}_CM_POST_CSC_B_C11_C12', None),
    ('DppIcsc', 'CM{n}_CM_ICSC_CONTROL', 'CM{n}_CM_ICSC_C11_C12', 'CM{n}_CM_ICSC_B_C11_C12', None),
    ('CnvcPreCsc', 'CNVC_CFG{n}_PRE_CSC_MODE', 'CNVC_CFG{n}_PRE_CSC_C11_C12', 'CNVC_CFG{n}_PRE_CSC_B_C11_C12', None),
    ('MpcGamutRemap', 'MPCC_OGAM{n}_MPCC_GAMUT_REMAP_MODE', 'MPCC_OGAM{n}_MPC_GAMUT_REMAP_C11_C12_A',
     'MPCC_OGAM{n}_MPC_GAMUT_REMAP_C11_C12_B', 'MPCC_OGAM{n}_MPCC_GAMUT_REMAP_COEF_FORMAT'),
    ('MpcOcsc', 'MPC_OUT{n}_CSC_MODE', 'MPC_OUT{n}_CSC_C11_C12_A', 'MPC_OUT{n}_CSC_C11_C12_B', None),
    ('McmFirstGamutRemap', 'MPCC_MCM{n}_MPCC_MCM_FIRST_GAMUT_REMAP_MODE', 'MPCC_MCM{n}_MPC_MCM_FIRST_GAMUT_REMAP_C11_C12_A',
     'MPCC_MCM{n}_MPC_MCM_FIRST_GAMUT_REMAP_C11_C12_B', 'MPCC_MCM{n}_MPCC_MCM_FIRST_GAMUT_REMAP_COEF_FORMAT'),
    ('McmSecondGamutRemap', 'MPCC_MCM{n}_MPCC_MCM_SECOND_GAMUT_REMAP_MODE', 'MPCC_MCM{n}_MPC_MCM_SECOND_GAMUT_REMAP_C11_C12_A',
     'MPCC_MCM{n}_MPC_MCM_SECOND_GAMUT_REMAP_C11_C12_B', 'MPCC_MCM{n}_MPCC_MCM_SECOND_GAMUT_REMAP_COEF_FORMAT'),
    ('RmcmGamutRemap', 'MPC_RMCM{n}_MPC_RMCM_GAMUT_REMAP_MODE', 'MPC_RMCM{n}_MPC_RMCM_GAMUT_REMAP_C11_C12_A',
     'MPC_RMCM{n}_MPC_RMCM_GAMUT_REMAP_C11_C12_B', 'MPC_RMCM{n}_MPC_RMCM_GAMUT_REMAP_COEF_FORMAT'),
    ('DwbGamutRemap', 'DWB_GAMUT_REMAP_MODE', 'DWB_GAMUT_REMAPA_C11_C12', 'DWB_GAMUT_REMAPB_C11_C12', 'DWB_GAMUT_REMAP_COEF_FORMAT'),
    # DCN 1.0 output CSC (11.2): set A is CM_OCSC_C*, set B CM_COMB_C*
    ('DppOcsc', 'CM{n}_CM_OCSC_CONTROL', 'CM{n}_CM_OCSC_C11_C12', 'CM{n}_CM_COMB_C11_C12', None),
]
# DCN 1.0 has no CM_ICSC_B_*: its input CSC's second set is CM_COMA_C* (11.2).
MATRIX_B_ALTERNATIVES = {'CM{n}_CM_ICSC_B_C11_C12': 'CM{n}_CM_COMA_C11_C12'}
# The DCN 1.0 and 2.x register shape of the RAM curves (DisplayCore.md 11.2): a LUT_WRITE_EN_MASK (MPCC_OGAM_LUT_RAM_CONTROL) register with
# the write mask and the bank written, SLOPE_CNTL where DCN 3 has START_SLOPE_CNTL, no START_BASE_CNTL, END_CNTL1/2 right after the slopes
# and the region pairs after them. (C++ prefix, companion prefix, mode register suffix, write register suffix, region pairs.) The
# registers DCN 3 shares by name (Blndgam/Ogam LUT_INDEX, LUT_DATA, START_CNTL_B, END_CNTL1/2_B, REGION_0_1) are the PWL_BLOCKS ones.
LEGACY_PWL_BLOCKS = [
    ('Dgam', 'CM{n}_CM_DGAM_', 'CONTROL', 'LUT_WRITE_EN_MASK', 8),
    ('Rgam', 'CM{n}_CM_RGAM_', 'CONTROL', 'LUT_WRITE_EN_MASK', 17),
    ('Blndgam', 'CM{n}_CM_BLNDGAM_', None, 'LUT_WRITE_EN_MASK', 17),
    ('Ogam', 'MPCC_OGAM{n}_MPCC_OGAM_', 'MODE', 'LUT_RAM_CONTROL', 17),
]
LEGACY_PWL_LAYOUT = {'START_CNTL': (0, 1), 'SLOPE_CNTL': (3, 1), 'END_CNTL1': (6, 2), 'END_CNTL2': (7, 2), 'REGION': 12}
# Bank layouts in dwords from RAMA_START_CNTL_B. Channels B, G, R follow each other (END_CNTL1/2 interleave, so their channel stride is
# 2); REGION_{2k}_{2k+1} is REGION_0_1 + k for k = 0..16; bank B is bank A + the bank size.
PWL_LAYOUT = {'START_CNTL': (0, 1), 'START_SLOPE_CNTL': (3, 1), 'START_BASE_CNTL': (6, 1), 'END_CNTL1': (9, 2), 'END_CNTL2': (10, 2),
              'OFFSET': (15, 1), 'REGION': 18, 'BANK': 35}
SHAPER_LAYOUT = {'START_CNTL': (0, 1), 'END_CNTL': (3, 1), 'REGION': 6, 'BANK': 23}
# The DWB output gamma (Sequences 4.7): the DCN 3 PWL shape except that START_BASE_CNTL and START_SLOPE_CNTL alternate per channel.
DWB_PWL_PREFIX = 'DWB_OGAM_'
DWB_PWL_LAYOUT = {'START_CNTL': (0, 1), 'START_BASE_CNTL': (3, 2), 'START_SLOPE_CNTL': (4, 2), 'END_CNTL1': (9, 2), 'END_CNTL2': (10, 2),
                  'OFFSET': (15, 1), 'REGION': 18, 'BANK': 35}
MATRIX_REGISTERS = ['C11_C12', 'C13_C14', 'C21_C22', 'C23_C24', 'C31_C32', 'C33_C34']

for _cpp, _p in PWL_BLOCKS:
    REGISTERS += [(_cpp + 'Control', _p + 'CONTROL'), (_cpp + 'LutControl', _p + 'LUT_CONTROL'), (_cpp + 'LutIndex', _p + 'LUT_INDEX'),
                  (_cpp + 'LutData', _p + 'LUT_DATA'), (_cpp + 'StartCntl', _p + 'RAMA_START_CNTL_B'),
                  (_cpp + 'StartSlopeCntl', _p + 'RAMA_START_SLOPE_CNTL_B'), (_cpp + 'EndCntl1', _p + 'RAMA_END_CNTL1_B'),
                  (_cpp + 'EndCntl2', _p + 'RAMA_END_CNTL2_B'), (_cpp + 'Region', _p + 'RAMA_REGION_0_1')]
for _cpp, _p in SHAPER_BLOCKS:
    REGISTERS += [(_cpp + 'Control', _p + 'CONTROL'), (_cpp + 'LutWriteEnMask', _p + 'LUT_WRITE_EN_MASK'), (_cpp + 'LutIndex', _p + 'LUT_INDEX'),
                  (_cpp + 'LutData', _p + 'LUT_DATA'), (_cpp + 'StartCntl', _p + 'RAMA_START_CNTL_B'), (_cpp + 'EndCntl', _p + 'RAMA_END_CNTL_B'),
                  (_cpp + 'Region', _p + 'RAMA_REGION_0_1')]
for _cpp, _p in LUT3D_BLOCKS:
    REGISTERS += [(_cpp + 'Mode', _p + 'MODE'), (_cpp + 'Index', _p + 'INDEX'), (_cpp + 'Data', _p + 'DATA'), (_cpp + 'Data30bit', _p + 'DATA_30BIT'),
                  (_cpp + 'ReadWriteControl', _p + 'READ_WRITE_CONTROL')]
    if _cpp != 'Dpp3dlut':   # fast load (DCN 4.0.1 and later) is an MPC feature
        REGISTERS += [(_cpp + 'FastLoadSelect', _p + 'FAST_LOAD_SELECT'), (_cpp + 'FastLoadStatus', _p + 'FAST_LOAD_STATUS')]
for _cpp, _p, _mode, _write, _pairs in LEGACY_PWL_BLOCKS:
    if _mode:
        REGISTERS.append((_cpp + ('Control' if _mode == 'CONTROL' else 'Mode'), _p + _mode))
    REGISTERS += [(_cpp + 'LutWriteEnMask' if _write == 'LUT_WRITE_EN_MASK' else _cpp + 'LutRamControl', _p + _write),
                  (_cpp + 'SlopeCntl', _p + 'RAMA_SLOPE_CNTL_B')]
    if _cpp in ('Dgam', 'Rgam'):
        REGISTERS += [(_cpp + 'LutIndex', _p + 'LUT_INDEX'), (_cpp + 'LutData', _p + 'LUT_DATA'), (_cpp + 'StartCntl', _p + 'RAMA_START_CNTL_B'),
                      (_cpp + 'EndCntl1', _p + 'RAMA_END_CNTL1_B'), (_cpp + 'EndCntl2', _p + 'RAMA_END_CNTL2_B'),
                      (_cpp + 'Region', _p + 'RAMA_REGION_0_1')]
REGISTERS += [('IgamLutRwControl', 'CM{n}_CM_IGAM_LUT_RW_CONTROL'),
              # DCN 1.0 bias and scale (11.2)
              ('CmBnsValuesR', 'CM{n}_CM_BNS_VALUES_R'), ('CmBnsValuesG', 'CM{n}_CM_BNS_VALUES_G'), ('CmBnsValuesB', 'CM{n}_CM_BNS_VALUES_B')]
for _cpp, _mode, _a, _b, _format in MATRIX_BLOCKS:
    if _b in MATRIX_B_ALTERNATIVES:
        _b = _b + '|' + MATRIX_B_ALTERNATIVES[_b]
    REGISTERS += [(_cpp + 'Mode', _mode), (_cpp + 'CoefA', _a), (_cpp + 'CoefB', _b)]
    if _format:
        REGISTERS.append((_cpp + 'CoefFormat', _format))
REGISTERS += [
    ('MpcOutCscCoefFormat', 'MPC_OUT_CSC_COEF_FORMAT'),
    ('CmControl', 'CM{n}_CM_CONTROL'),
    ('CmMemPwrCtrl', 'CM{n}_CM_MEM_PWR_CTRL'),
    ('CmMemPwrStatus', 'CM{n}_CM_MEM_PWR_STATUS'),
    ('CmMemPwrCtrl2', 'CM{n}_CM_MEM_PWR_CTRL2'),
    ('CmMemPwrStatus2', 'CM{n}_CM_MEM_PWR_STATUS2'),
    ('MpccMemPwrCtrl', 'MPCC{n}_MPCC_MEM_PWR_CTRL'),
    ('MpccMcmMemPwrCtrl', 'MPCC_MCM{n}_MPCC_MCM_MEM_PWR_CTRL'),
    ('RmcmMemPwrCtrl', 'MPC_RMCM{n}_MPC_RMCM_MEM_PWR_CTRL'),
    ('RmcmCntl', 'MPC_RMCM{n}_MPC_RMCM_CNTL'),
    ('MpccMovableCmLocationControl', 'MPCC{n}_MPCC_MOVABLE_CM_LOCATION_CONTROL'),
    # DCN 4.0.1 3D LUT fast load (Sequences 4.6): the HUBP side, listed for pipe 0 only before DCN 6.0 (synthesised like the cursor)
    ('Hubp3dlutControl', 'CURSOR0_{n}_HUBP_3DLUT_CONTROL|CURSOR{n}_0_HUBP_3DLUT_CONTROL~HUBP{n}_DCHUBP_CNTL'),
    ('Hubp3dlutAddressLow', 'CURSOR0_{n}_HUBP_3DLUT_ADDRESS_LOW|CURSOR{n}_0_HUBP_3DLUT_ADDRESS_LOW~HUBP{n}_DCHUBP_CNTL'),
    ('Hubp3dlutAddressHigh', 'CURSOR0_{n}_HUBP_3DLUT_ADDRESS_HIGH|CURSOR{n}_0_HUBP_3DLUT_ADDRESS_HIGH~HUBP{n}_DCHUBP_CNTL'),
    ('Hubp3dlutDlgParam', 'CURSOR0_{n}_HUBP_3DLUT_DLG_PARAM|CURSOR{n}_0_HUBP_3DLUT_DLG_PARAM~HUBP{n}_DCHUBP_CNTL'),
    ('Hubp3dlutFlConfig', 'HUBP{n}_3DLUT_FL_CONFIG'),
    ('Hubp3dlutFlBiasScale', 'HUBP{n}_3DLUT_FL_BIAS_SCALE'),
]

# Display writeback (DisplayCore.md 13.1, Sequences.md 3 and 4.7). Every chip has one DWB and one MCIF_WB (Tables section 1), so they
# are instance 0; the four MCIF_WB buffers are the instances 1..4 of the buffer registers (DCN 2.x writes the buffer number into the
# register name of MCIF_WB instance 0, DCN 3.0 and later list them as instances 1..4). DWB_OGAM is listed in full by every companion
# that has it; its bank layout (DWB_PWL_LAYOUT) is checked by check_color_layouts like the other curves.
REGISTERS += [
    ('OptcDwbSourceSelect', 'DWB_SOURCE_SELECT'),
    ('MpcDwbMux', 'MPC_DWB{n}_MUX'),
    # DCN 2.x converter (CNV) and writeback scaler (WBSCL)
    ('WbEnable', 'WB_ENABLE'),
    ('CnvMode', 'CNV_MODE'),
    ('CnvWindowStart', 'CNV_WINDOW_START'),
    ('CnvWindowSize', 'CNV_WINDOW_SIZE'),
    ('CnvUpdate', 'CNV_UPDATE'),
    ('CnvSourceSize', 'CNV_SOURCE_SIZE'),
    ('WbSoftReset', 'WB_SOFT_RESET'),
    ('WbWarmUpModeCtl1', 'WB_WARM_UP_MODE_CTL1'),
    ('WbsclCoefRamSelect', 'WBSCL_COEF_RAM_SELECT'),
    ('WbsclCoefRamTapData', 'WBSCL_COEF_RAM_TAP_DATA'),
    ('WbsclMode', 'WBSCL_MODE'),
    ('WbsclTapControl', 'WBSCL_TAP_CONTROL'),
    ('WbsclDestSize', 'WBSCL_DEST_SIZE'),
    ('WbsclHorzFilterScaleRatio', 'WBSCL_HORZ_FILTER_SCALE_RATIO'),
    ('WbsclHorzFilterInitYRgb', 'WBSCL_HORZ_FILTER_INIT_Y_RGB'),
    ('WbsclHorzFilterInitCbcr', 'WBSCL_HORZ_FILTER_INIT_CBCR'),
    ('WbsclVertFilterScaleRatio', 'WBSCL_VERT_FILTER_SCALE_RATIO'),
    ('WbsclVertFilterInitYRgb', 'WBSCL_VERT_FILTER_INIT_Y_RGB'),
    ('WbsclVertFilterInitCbcr', 'WBSCL_VERT_FILTER_INIT_CBCR'),
    ('WbsclRoundOffset', 'WBSCL_ROUND_OFFSET'),
    ('WbsclClampYRgb', 'WBSCL_CLAMP_Y_RGB'),
    ('WbsclClampCbcr', 'WBSCL_CLAMP_CBCR'),
    ('WbsclOutsidePixStrategy', 'WBSCL_OUTSIDE_PIX_STRATEGY'),
    # DCN 3.0 and later: frame capture (FC), denormalisation and the DWBCP colour blocks
    ('DwbEnableClkCtrl', 'DWB_ENABLE_CLK_CTRL'),
    ('FcModeCtrl', 'FC_MODE_CTRL'),
    ('FcFlowCtrl', 'FC_FLOW_CTRL'),
    ('FcWindowStart', 'FC_WINDOW_START'),
    ('FcWindowSize', 'FC_WINDOW_SIZE'),
    ('FcSourceSize', 'FC_SOURCE_SIZE'),
    ('DwbUpdateCtrl', 'DWB_UPDATE_CTRL'),
    ('DwbOutCtrl', 'DWB_OUT_CTRL'),
    ('DwbHdrMultCoef', 'DWB_HDR_MULT_COEF'),
    ('DwbOgamControl', 'DWB_OGAM_CONTROL'),
    ('DwbOgamLutIndex', 'DWB_OGAM_LUT_INDEX'),
    ('DwbOgamLutData', 'DWB_OGAM_LUT_DATA'),
    ('DwbOgamLutControl', 'DWB_OGAM_LUT_CONTROL'),
    ('DwbOgamStartCntl', 'DWB_OGAM_RAMA_START_CNTL_B'),
    ('DwbOgamStartSlopeCntl', 'DWB_OGAM_RAMA_START_SLOPE_CNTL_B'),
    ('DwbOgamEndCntl1', 'DWB_OGAM_RAMA_END_CNTL1_B'),
    ('DwbOgamEndCntl2', 'DWB_OGAM_RAMA_END_CNTL2_B'),
    ('DwbOgamRegion', 'DWB_OGAM_RAMA_REGION_0_1|DWB_OGAM_RAMA_REGION_{n}_1@0'),
    # MMHUBBUB / MCIF_WB
    ('McifWbBufmgrSwControl', 'MCIF_WB{n}_MCIF_WB_BUFMGR_SW_CONTROL|MCIF_WB_BUFMGR_SW_CONTROL'),
    ('McifWbBufmgrVceControl', 'MCIF_WB{n}_MCIF_WB_BUFMGR_VCE_CONTROL|MCIF_WB_BUFMGR_VCE_CONTROL'),
    ('McifWbBufPitch', 'MCIF_WB{n}_MCIF_WB_BUF_PITCH|MCIF_WB_BUF_PITCH'),
    ('McifWbBufLumaSize', 'MCIF_WB{n}_MCIF_WB_BUF_LUMA_SIZE|MCIF_WB_BUF_LUMA_SIZE'),
    ('McifWbBufChromaSize', 'MCIF_WB{n}_MCIF_WB_BUF_CHROMA_SIZE|MCIF_WB_BUF_CHROMA_SIZE'),
    ('McifWbArbitrationControl', 'MCIF_WB{n}_MCIF_WB_ARBITRATION_CONTROL|MCIF_WB_ARBITRATION_CONTROL'),
    ('McifWbSclkChange', 'MCIF_WB{n}_MCIF_WB_SCLK_CHANGE|MCIF_WB_SCLK_CHANGE'),
    ('McifWbWatermark', 'MCIF_WB{n}_MCIF_WB_WATERMARK|MCIF_WB_WATERMARK'),
    ('McifWbNbPstateControl', 'MCIF_WB{n}_MCIF_WB_NB_PSTATE_CONTROL|MCIF_WB_NB_PSTATE_CONTROL'),
    ('McifWbNbPstateLatencyWatermark', 'MCIF_WB{n}_MCIF_WB_NB_PSTATE_LATENCY_WATERMARK|MCIF_WB_NB_PSTATE_LATENCY_WATERMARK'),
    ('McifWbWarmUpCntl', 'MCIF_WB{n}_MCIF_WB_WARM_UP_CNTL|MCIF_WB_WARM_UP_CNTL'),
    ('McifWbMultiLevelQosCtrl', 'MCIF_WB{n}_MULTI_LEVEL_QOS_CTRL|MULTI_LEVEL_QOS_CTRL'),
    ('McifWbDramSpeedChangeDurationVbi', 'MCIF_WB_DRAM_SPEED_CHANGE_DURATION_VBI'),
    ('McifWbBufAddrY', 'MCIF_WB{n}_MCIF_WB_BUF_{k}_ADDR_Y@0|MCIF_WB_BUF_{n}_ADDR_Y'),
    ('McifWbBufAddrC', 'MCIF_WB{n}_MCIF_WB_BUF_{k}_ADDR_C@0|MCIF_WB_BUF_{n}_ADDR_C'),
    ('McifWbBufAddrYHigh', 'MCIF_WB{n}_MCIF_WB_BUF_{k}_ADDR_Y_HIGH@0|MCIF_WB_BUF_{n}_ADDR_Y_HIGH'),
    ('McifWbBufAddrCHigh', 'MCIF_WB{n}_MCIF_WB_BUF_{k}_ADDR_C_HIGH@0|MCIF_WB_BUF_{n}_ADDR_C_HIGH'),
    ('McifWbBufAddrYOffset', 'MCIF_WB{n}_MCIF_WB_BUF_{k}_ADDR_Y_OFFSET@0'),
    ('McifWbBufAddrCOffset', 'MCIF_WB{n}_MCIF_WB_BUF_{k}_ADDR_C_OFFSET@0'),
    ('MmhubbubWarmupControlStatus', 'MMHUBBUB_WARMUP_CONTROL_STATUS'),
    ('MmhubbubWarmupBaseAddrLow', 'MMHUBBUB_WARMUP_BASE_ADDR_LOW'),
    ('MmhubbubWarmupBaseAddrHigh', 'MMHUBBUB_WARMUP_BASE_ADDR_HIGH'),
    ('MmhubbubWarmupAddrRegion', 'MMHUBBUB_WARMUP_ADDR_REGION'),
]

# Field spellings that differ between versions for one register: (regex, replacement) applied to the normalized companion name.
_ABM_RENAME = [(r'^ABM\{n\}_', 'ABM1_')]
FIELD_RENAMES = {
    'PanelPwrseqCntl': [(r'^LVTMA_', 'PANEL_')],
    'PanelPwrseqState': [(r'^LVTMA_', 'PANEL_')],
    'PanelPwrseqRefDiv': [(r'^LVTMA_', 'PANEL_')],
    'BlPwmCntl2': [(r'_LVTMA_', '_PANEL_')],
    'Bl1PwmBlUpdateSampleRate': _ABM_RENAME,
    'DcAbm1HgSampleRate': _ABM_RENAME,
    'DcAbm1LsSampleRate': _ABM_RENAME,
    'DcAbm1HgMiscCtrl': _ABM_RENAME,
    'DcAbm1IpcscCoeffSel': _ABM_RENAME,
    'DcAbm1LsMinMaxPixelValueThres': _ABM_RENAME,
    'DcAbm1HglsRegReadProgress': _ABM_RENAME,
}


def rename_field(cpp, field):
    for pattern, replacement in FIELD_RENAMES.get(cpp, []):
        field = re.sub(pattern, replacement, field)
    return field

LICENSE = '''/*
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
 */'''


def pascal(name):
    return ''.join(p[:1].upper() + p[1:].lower() for p in re.split(r'[_{}]+', name) if p)


def find(table, pattern):
    """The instances of a selected register in one table: {instance: (segment, dword)} and the field names normalized. None if absent."""
    for alternative in pattern.split('|'):
        fixed = None
        if '~' in alternative:
            # Instance 0 is listed; instance k sits at instance 0 + (stride of the reference register between its instances 0 and k).
            alternative, reference = alternative.split('~')
            listed = find(table, alternative)
            ref = find(table, reference)
            if listed is None or ref is None or 0 not in listed[0] or 0 not in ref[0]:
                continue
            seg0, dword0 = listed[0][0]
            rseg0, rdword0 = ref[0][0]
            found = {k: (seg0, dword0 + (d - rdword0)) for k, (s_, d) in ref[0].items() if s_ == rseg0}
            SYNTHESISED.append('%s: %s' % (alternative, ', '.join('%d' % k for k in sorted(found) if k)))
            return found, listed[1], None
        if '{L}' in alternative:
            regex = re.compile('^' + re.escape(alternative).replace(r'\{L\}', '([A-D])') + '$')
            found = {}
            fields = {}
            for name, reg in table.items():
                m = regex.match(name)
                if m:
                    letter = m.group(1)
                    found[ord(letter) - ord('A')] = reg.instances[min(reg.instances)]
                    for field, bits in reg.fields.items():
                        fields.setdefault(re.sub('_' + letter + '$', '_{L}', field), bits)
            if found:
                return found, fields, None
            continue
        if '^' in alternative:
            # One-based instances whose fields carry the first instance's number (DCE 6/8 DC_HPD{n}_INT_CONTROL, instances 1..6, fields
            # DC_HPD1_INT_ACK): instance n becomes n - base and the field prefix loses the number (DC_HPD_INT_ACK).
            alternative, base = alternative.split('^')
            base = int(base)
            if alternative not in table:
                continue
            reg = table[alternative]
            stem = alternative.split('{n}')[0]
            fields = {re.sub('^' + re.escape(stem) + str(base) + '_', stem + '_', f): bits for f, bits in reg.fields.items()}
            return {k - base: v for k, v in reg.instances.items()}, fields, None
        if '@' in alternative:
            alternative, fixed = alternative.split('@')
            fixed = int(fixed)
        if '{k}' in alternative:
            # The companion names the register with {n} (instance `fixed`) and a second number written out ({k}, the instance here):
            # DMCUB_REGION{n}_CW5_OFFSET instance 3 is DmcubRegion3CwOffset instance 5.
            regex = re.compile('^' + re.escape(alternative).replace(r'\{k\}', r'(\d+)') + '$')
            prefix = alternative.split('{k}')[0].replace('{n}', str(fixed))
            found = {}
            fields = {}
            for name, reg in table.items():
                m = regex.match(name)
                if m and fixed in reg.instances:
                    found[int(m.group(1))] = reg.instances[fixed]
                    for field, bits in reg.fields.items():
                        fields.setdefault(normalize_field(field, prefix), bits)
            if found:
                return found, fields, None
            continue
        if '{n}' not in alternative:
            if alternative in table:
                reg = table[alternative]
                instances = {0: reg.instances[min(reg.instances)]} if fixed is None else None
                return instances, reg.fields, None
            continue
        prefix = alternative.split('{n}')[0]
        if alternative in table:
            reg = table[alternative]
            if not reg.fields and '{n}_' in alternative:
                # The DCE companions list an instanced register without fields (DP_AUX{n}_AUX_INTERRUPT_CONTROL) next to its instance-0
                # spelling with them (AUX_INTERRUPT_CONTROL): the fields are the same.
                plain = table.get(alternative.split('{n}_', 1)[1])
                if plain is not None and plain.fields:
                    BORROWED.append(alternative)
                    reg = tables_module.Register(reg.name, reg.seg, reg.instances, plain.fields)
            if fixed is not None:
                if fixed in reg.instances:
                    return {0: reg.instances[fixed]}, reg.fields, None
                continue
            return dict(reg.instances), reg.fields, prefix
        # Spelled with the instance number: collect every match.
        regex = re.compile('^' + re.escape(alternative).replace(r'\{n\}', r'(\d+)') + '$')
        found = {}
        fields = {}
        for name, reg in table.items():
            m = regex.match(name)
            if m:
                number = int(m.group(1))
                assert len(reg.instances) == 1, name
                found[number] = reg.instances[min(reg.instances)]
                for field, bits in reg.fields.items():
                    fields.setdefault(normalize_field(field, prefix), bits)
        if found:
            if fixed is not None:
                if fixed in found:
                    return {0: found[fixed]}, fields, None
                continue
            return found, fields, None
    return None


def normalize_field(field, prefix):
    if prefix and field.startswith(prefix):
        rest = field[len(prefix):]
        m = re.match(r'(\d+)(.*)$', rest)
        if m:
            return prefix + '{n}' + m.group(2)
    return field


def check_color_layouts(tables):
    """Every companion register of a PWL, shaper or matrix block sits where the layout puts it (relative to bank A's START_CNTL_B or the
    set's C11_C12), in the same segment, with the same field positions; returns how many listed registers were checked."""
    checked = 0
    channel = {'B': 0, 'G': 1, 'R': 2}
    groups = [(p, PWL_LAYOUT) for _, p in PWL_BLOCKS] + [(p, SHAPER_LAYOUT) for _, p in SHAPER_BLOCKS] + [(DWB_PWL_PREFIX, DWB_PWL_LAYOUT)]
    for t in TABLES:
        table = tables[t]
        for prefix, layout in groups:
            anchor = table.get(prefix + 'RAMA_START_CNTL_B')
            if anchor is None:
                continue
            if layout is PWL_LAYOUT and prefix + 'RAMA_START_SLOPE_CNTL_B' not in table:
                continue   # the DCN 1/2 register shape (SLOPE_CNTL, LUT_WRITE_EN_MASK): not this layout
            regex = re.compile('^' + re.escape(prefix) + r'RAM([AB])_(?:(%s)_([BGR])|REGION_(\d+)_(\d+))$' %
                               '|'.join(k for k in layout if k not in ('REGION', 'BANK')))
            for name, reg in table.items():
                m = regex.match(name)
                if not m:
                    continue
                bank = ord(m.group(1)) - ord('A')
                if m.group(2):
                    start, stride = layout[m.group(2)]
                    delta = start + stride * channel[m.group(3)]
                    model = table.get(prefix + 'RAMA_%s_B' % m.group(2))
                else:
                    lo, hi = int(m.group(4)), int(m.group(5))
                    assert hi == lo + 1 and lo % 2 == 0 and lo <= 32, (t, name)
                    delta = layout['REGION'] + lo // 2
                    model = table.get(prefix + 'RAMA_REGION_0_1')
                delta += bank * layout['BANK']
                for number, (seg, dword) in reg.instances.items():
                    aseg, adword = anchor.instances[number]
                    assert seg == aseg and dword == adword + delta, (t, name, number, dword, adword, delta)
                if model is not None:
                    def shape(r):
                        return sorted(bits for bits in r.fields.values())
                    assert shape(reg) == shape(model), (t, name)
                checked += 1
        for _, prefix, _mode, _write, pairs in LEGACY_PWL_BLOCKS:
            anchor = table.get(prefix + 'RAMA_START_CNTL_B')
            if anchor is None or prefix + 'RAMA_SLOPE_CNTL_B' not in table:
                continue   # not the DCN 1/2 shape on this version
            layout = LEGACY_PWL_LAYOUT
            regex = re.compile('^' + re.escape(prefix) + r'RAM([AB])_(?:(%s)_([BGR])|REGION_(\d+)_(\d+))$' %
                               '|'.join(k for k in layout if k != 'REGION'))
            for name, reg in table.items():
                m = regex.match(name)
                if not m:
                    continue
                bank = ord(m.group(1)) - ord('A')
                if m.group(2):
                    start, stride = layout[m.group(2)]
                    delta = start + stride * channel[m.group(3)]
                    model = table.get(prefix + 'RAMA_%s_B' % m.group(2))
                else:
                    lo, hi = int(m.group(4)), int(m.group(5))
                    assert hi == lo + 1 and lo % 2 == 0 and lo // 2 < pairs, (t, name)
                    delta = layout['REGION'] + lo // 2
                    model = table.get(prefix + 'RAMA_REGION_0_1')
                delta += bank * (layout['REGION'] + pairs)
                for number, (seg, dword) in reg.instances.items():
                    aseg, adword = anchor.instances[number]
                    assert seg == aseg and dword == adword + delta, (t, name, number, dword, adword, delta)
                if model is not None:
                    assert sorted(reg.fields.values()) == sorted(model.fields.values()), (t, name)
                checked += 1
        for _, _mode, a, b, _format in MATRIX_BLOCKS:
            alternatives = [a, b] + ([MATRIX_B_ALTERNATIVES[b]] if b in MATRIX_B_ALTERNATIVES else [])
            for first in alternatives:
                if first not in table:
                    continue
                stem = first[:-len('C11_C12')] if first.endswith('C11_C12') else first[:-len('C11_C12_A')]
                suffix = '' if first.endswith('C11_C12') else first[-2:]
                for k, name in enumerate(MATRIX_REGISTERS):
                    reg = table.get(stem + name + suffix)
                    if reg is None:
                        continue
                    for number, (seg, dword) in reg.instances.items():
                        aseg, adword = table[first].instances[number]
                        assert seg == aseg and dword == adword + k, (t, stem + name + suffix)
                    assert sorted(reg.fields.values()) == [(0, 16), (16, 16)], (t, stem + name + suffix)
                    checked += 1
    return checked


def check_hpo_layouts(tables):
    """Every listed member of an HPO_LAYOUTS group sits at its anchor + distance (same segment, same instance), and where a table lists
    the DP_SYM32_ENC registers of every stream encoder, the synthesised instances (encoder 0 + the DP_STREAM_ENC stride) are the listed
    ones. Returns how many listed registers were checked."""
    checked = 0
    for t in TABLES:
        table = tables[t]
        for anchor_name, member_name, distance, members in HPO_LAYOUTS:
            for k in members:
                if '{e}' in anchor_name:   # the encoder number is written into the name
                    for e in range(8):
                        anchor = table.get(anchor_name.replace('{e}', str(e)))
                        member = table.get((member_name % k).replace('{e}', str(e)))
                        if anchor is None or member is None:
                            continue
                        (aseg, adword), = anchor.instances.values()
                        (mseg, mdword), = member.instances.values()
                        assert mseg == aseg and mdword == adword + distance(k), (t, member.name)
                        checked += 1
                    continue
                anchor = table.get(anchor_name)
                member = table.get(member_name % k)
                if anchor is None or member is None:
                    continue
                for number, (mseg, mdword) in member.instances.items():
                    aseg, adword = anchor.instances[number]
                    assert mseg == aseg and mdword == adword + distance(k), (t, member.name, number)
                    checked += 1
        reference = table.get('DP_STREAM_ENC{n}_DP_STREAM_ENC_CLOCK_CONTROL')
        for name, reg in table.items():
            m = re.match(r'^DP_SYM32_ENC(\d+)_(DP_SYM32_ENC_.*)$', name)
            if not m or m.group(1) == '0' or reference is None:
                continue
            zero = table.get('DP_SYM32_ENC0_' + m.group(2))
            e = int(m.group(1))
            if zero is None or e not in reference.instances:
                continue
            (seg0, dword0), = zero.instances.values()
            (seg, dword), = reg.instances.values()
            rseg0, rdword0 = reference.instances[0]
            rseg, rdword = reference.instances[e]
            assert seg == seg0 == rseg == rseg0 and dword == dword0 + (rdword - rdword0), (t, name)
            checked += 1
    return checked


def emit_color_descriptors(fields):
    """C++ tables naming, for each colour block, its registers and the fields the code programs (AmdDisplayField::Count: none)."""
    def field(cpp, *suffixes):
        names = fields.get(cpp, {})
        for s in suffixes:
            hits = sorted((f for f in names if f.endswith(s)), key=len)
            if len(hits) == 1 or (len(hits) > 1 and len(hits[0]) < len(hits[1])):
                return 'AmdDisplayField::%s_%s' % (cpp, hits[0])   # the shortest: CM_BLNDGAM_MODE, not CM_BLNDGAM_LUT_MODE
        return 'AmdDisplayField::Count'

    def reg(cpp):
        return 'AmdDisplayReg::%s' % cpp
    h = ['',
         '// Colour-management bank layouts (dwords from bank A\'s START_CNTL_B), checked by generate_registers.py against every register the',
         '// companions list for these blocks. The DCN 3 PWL shape (GAMCOR, BLNDGAM, MPCC OGAM, MCM 1D LUT) and the shaper shape.',
         'inline constexpr uint32_t kAmdPwlStartSlope = %d, kAmdPwlStartBase = %d, kAmdPwlEnd1 = %d, kAmdPwlEnd2 = %d, kAmdPwlEndStride = %d;' %
         (PWL_LAYOUT['START_SLOPE_CNTL'][0], PWL_LAYOUT['START_BASE_CNTL'][0], PWL_LAYOUT['END_CNTL1'][0], PWL_LAYOUT['END_CNTL2'][0],
          PWL_LAYOUT['END_CNTL1'][1]),
         'inline constexpr uint32_t kAmdPwlOffset = %d, kAmdPwlRegion = %d, kAmdPwlBank = %d;' % (PWL_LAYOUT['OFFSET'][0], PWL_LAYOUT['REGION'],
                                                                                              PWL_LAYOUT['BANK']),
         'inline constexpr uint32_t kAmdShaperEnd = %d, kAmdShaperRegion = %d, kAmdShaperBank = %d;' % (SHAPER_LAYOUT['END_CNTL'][0],
                                                                                                    SHAPER_LAYOUT['REGION'], SHAPER_LAYOUT['BANK']),
         'inline constexpr uint32_t kAmdColorRegionPairs = 17;   // REGION_0_1 .. REGION_32_33',
         '// The DWB output gamma bank (DWB_OGAM_RAMA_START_CNTL_B first): START_BASE and START_SLOPE alternate per channel.',
         'inline constexpr uint32_t kAmdDwbOgamStartBase = %d, kAmdDwbOgamStartSlope = %d, kAmdDwbOgamStartStride = %d;' %
         (DWB_PWL_LAYOUT['START_BASE_CNTL'][0], DWB_PWL_LAYOUT['START_SLOPE_CNTL'][0], DWB_PWL_LAYOUT['START_SLOPE_CNTL'][1]),
         'inline constexpr uint32_t kAmdDwbOgamEnd1 = %d, kAmdDwbOgamEnd2 = %d, kAmdDwbOgamEndStride = %d;' %
         (DWB_PWL_LAYOUT['END_CNTL1'][0], DWB_PWL_LAYOUT['END_CNTL2'][0], DWB_PWL_LAYOUT['END_CNTL1'][1]),
         'inline constexpr uint32_t kAmdDwbOgamRegion = %d, kAmdDwbOgamBank = %d;' % (DWB_PWL_LAYOUT['REGION'], DWB_PWL_LAYOUT['BANK']),
         '// The DCN 1.0/2.x RAM curve bank (DGAM, RGAM, DCN 2 BLNDGAM and MPCC OGAM): START_CNTL, SLOPE_CNTL, END_CNTL1/2 interleaved, the',
         '// region pairs; bank B follows bank A. DGAM has 8 region pairs (16 regions), the others 17.',
         'inline constexpr uint32_t kAmdLegacyPwlSlope = %d, kAmdLegacyPwlEnd1 = %d, kAmdLegacyPwlEnd2 = %d, kAmdLegacyPwlEndStride = %d;' %
         (LEGACY_PWL_LAYOUT['SLOPE_CNTL'][0], LEGACY_PWL_LAYOUT['END_CNTL1'][0], LEGACY_PWL_LAYOUT['END_CNTL2'][0],
          LEGACY_PWL_LAYOUT['END_CNTL1'][1]),
         'inline constexpr uint32_t kAmdLegacyPwlRegion = %d;' % LEGACY_PWL_LAYOUT['REGION'],
         'inline constexpr uint32_t kAmdLegacyPwlPairs[%d] = {%s};   // Dgam, Rgam, Blndgam, Ogam' %
         (len(LEGACY_PWL_BLOCKS), ', '.join(str(b[4]) for b in LEGACY_PWL_BLOCKS)),
         '',
         'struct AmdDisplayPwlBlockRegs {',
         '  AmdDisplayReg control, lut_control, lut_index, lut_data, start, start_slope, end1, end2, region;',
         '  AmdDisplayField mode, select, mode_current, select_current, color_mask, host_sel, index, data;',
         '  AmdDisplayField start_x, start_segment, slope;',
         '  AmdDisplayField end1_x, end1_base, end1_slope, end2_x, end2_base, end2_slope;   // END_CNTL1 or END_CNTL2, by version',
         '  AmdDisplayField region0_offset, region0_segments, region1_offset, region1_segments;',
         '};',
         'struct AmdDisplayShaperBlockRegs {',
         '  AmdDisplayReg control, write_en_mask, lut_index, lut_data, start, end, region;',
         '  AmdDisplayField mode, mode_current, mask, write_sel, index, data, start_x, start_segment, end_x, end_base;',
         '  AmdDisplayField region0_offset, region0_segments, region1_offset, region1_segments;',
         '};',
         'struct AmdDisplay3dLutBlockRegs {',
         '  AmdDisplayReg mode_reg, index_reg, data_reg, data30_reg, rw_control, fl_select_reg, fl_status_reg;',
         '  AmdDisplayField mode, size, mode_current, index, data0, data1, data30, write_mask, ram_sel, bit30_en, fl_select, fl_done, fl_soft_underflow,',
         '      fl_hard_underflow;',
         '};',
         'struct AmdDisplayMatrixBlockRegs {',
         '  AmdDisplayReg mode_reg, coef_a, coef_b, coef_format_reg;   // coef_format_reg: AmdDisplayReg::Count when the block has none',
         '  AmdDisplayField mode, mode_current, coef_format;',
         '};',
         'inline constexpr uint32_t kAmdDisplayPwlBlockCount = %d, kAmdDisplayShaperBlockCount = %d, kAmdDisplay3dLutBlockCount = %d;' %
         (len(PWL_BLOCKS), len(SHAPER_BLOCKS), len(LUT3D_BLOCKS)),
         'inline constexpr uint32_t kAmdDisplayMatrixBlockCount = %d;' % len(MATRIX_BLOCKS),
         '// In the order of AmdDisplayPwlBlock, AmdDisplayShaperBlock, AmdDisplay3dLutBlock and AmdDisplayMatrixBlock (AmdDisplayColor.hpp).',
         'extern const AmdDisplayPwlBlockRegs kAmdDisplayPwlBlocks[kAmdDisplayPwlBlockCount];',
         'extern const AmdDisplayShaperBlockRegs kAmdDisplayShaperBlocks[kAmdDisplayShaperBlockCount];',
         'extern const AmdDisplay3dLutBlockRegs kAmdDisplay3dLutBlocks[kAmdDisplay3dLutBlockCount];',
         'extern const AmdDisplayMatrixBlockRegs kAmdDisplayMatrixBlocks[kAmdDisplayMatrixBlockCount];']
    c = ['', 'const AmdDisplayPwlBlockRegs kAmdDisplayPwlBlocks[kAmdDisplayPwlBlockCount] = {']
    for cpp, _ in PWL_BLOCKS:
        regs = [reg(cpp + s) for s in ('Control', 'LutControl', 'LutIndex', 'LutData', 'StartCntl', 'StartSlopeCntl', 'EndCntl1', 'EndCntl2', 'Region')]
        f = [field(cpp + 'Control', 'Mode'), field(cpp + 'Control', 'Select'), field(cpp + 'Control', 'ModeCurrent'),
             field(cpp + 'Control', 'SelectCurrent'), field(cpp + 'LutControl', 'WriteColorMask'), field(cpp + 'LutControl', 'HostSel'),
             field(cpp + 'LutIndex', 'LutIndex'), field(cpp + 'LutData', 'LutData'),
             field(cpp + 'StartCntl', 'RegionStartB'), field(cpp + 'StartCntl', 'StartSegmentB'), field(cpp + 'StartSlopeCntl', 'StartSlopeB'),
             field(cpp + 'EndCntl1', 'RegionEndB'), field(cpp + 'EndCntl1', 'EndBaseB'), field(cpp + 'EndCntl1', 'EndSlopeB'),
             field(cpp + 'EndCntl2', 'RegionEndB'), field(cpp + 'EndCntl2', 'EndBaseB'), field(cpp + 'EndCntl2', 'EndSlopeB'),
             field(cpp + 'Region', 'Region0LutOffset'), field(cpp + 'Region', 'Region0NumSegments'),
             field(cpp + 'Region', 'Region1LutOffset'), field(cpp + 'Region', 'Region1NumSegments')]
        c.append('    {%s,' % ', '.join(regs))
        c.append('     ' + ',\n     '.join(f) + '},')
    c += ['};', '', 'const AmdDisplayShaperBlockRegs kAmdDisplayShaperBlocks[kAmdDisplayShaperBlockCount] = {']
    for cpp, _ in SHAPER_BLOCKS:
        regs = [reg(cpp + s) for s in ('Control', 'LutWriteEnMask', 'LutIndex', 'LutData', 'StartCntl', 'EndCntl', 'Region')]
        f = [field(cpp + 'Control', 'LutMode'), field(cpp + 'Control', 'ModeCurrent'), field(cpp + 'LutWriteEnMask', 'WriteEnMask'),
             field(cpp + 'LutWriteEnMask', 'WriteSel'), field(cpp + 'LutIndex', 'LutIndex'), field(cpp + 'LutData', 'LutData'),
             field(cpp + 'StartCntl', 'RegionStartB'), field(cpp + 'StartCntl', 'StartSegmentB'), field(cpp + 'EndCntl', 'RegionEndB'),
             field(cpp + 'EndCntl', 'EndBaseB'), field(cpp + 'Region', 'Region0LutOffset'), field(cpp + 'Region', 'Region0NumSegments'),
             field(cpp + 'Region', 'Region1LutOffset'), field(cpp + 'Region', 'Region1NumSegments')]
        c.append('    {%s,' % ', '.join(regs))
        c.append('     ' + ',\n     '.join(f) + '},')
    c += ['};', '', 'const AmdDisplay3dLutBlockRegs kAmdDisplay3dLutBlocks[kAmdDisplay3dLutBlockCount] = {']
    for cpp, _ in LUT3D_BLOCKS:
        regs = [reg(cpp + s) for s in ('Mode', 'Index', 'Data', 'Data30bit', 'ReadWriteControl')]
        regs += [reg(cpp + s) if cpp != 'Dpp3dlut' else 'AmdDisplayReg::Count' for s in ('FastLoadSelect', 'FastLoadStatus')]
        f = [field(cpp + 'Mode', '3dlutMode'), field(cpp + 'Mode', 'Size'), field(cpp + 'Mode', 'ModeCurrent'), field(cpp + 'Index', 'Index'),
             field(cpp + 'Data', 'Data0'), field(cpp + 'Data', 'Data1'), field(cpp + 'Data30bit', 'Data30bit'),
             field(cpp + 'ReadWriteControl', 'WriteEnMask'), field(cpp + 'ReadWriteControl', 'RamSel'),
             field(cpp + 'ReadWriteControl', '30bitEn'), field(cpp + 'FastLoadSelect', 'FlSel'), field(cpp + 'FastLoadStatus', 'FlDone'),
             field(cpp + 'FastLoadStatus', 'FlSoftUnderflow'), field(cpp + 'FastLoadStatus', 'FlHardUnderflow')]
        c.append('    {%s,' % ', '.join(regs))
        c.append('     ' + ',\n     '.join(f) + '},')
    c += ['};', '', 'const AmdDisplayMatrixBlockRegs kAmdDisplayMatrixBlocks[kAmdDisplayMatrixBlockCount] = {']
    for cpp, _mode, _a, _b, fmt in MATRIX_BLOCKS:
        regs = [reg(cpp + 'Mode'), reg(cpp + 'CoefA'), reg(cpp + 'CoefB'), reg(cpp + 'CoefFormat') if fmt else 'AmdDisplayReg::Count']
        f = [field(cpp + 'Mode', 'Mode'), field(cpp + 'Mode', 'ModeCurrent'),
             field(cpp + 'CoefFormat', 'CoefFormat') if fmt else 'AmdDisplayField::Count']
        c.append('    {%s, %s},' % (', '.join(regs), ', '.join(f)))
    c.append('};')
    return h, c


def load_resource_caps():
    """DisplayCore.Tables.md section 1: one row per resource-pool table, the count of every block (empty = 0)."""
    lines = open(os.path.join(tables_module.DOCS, 'DisplayCore.Tables.md'), encoding='utf-8').read().splitlines()
    start = lines.index('## 1. Resource pool sizes per chip')
    header = None
    rows = []
    for line in lines[start + 1:]:
        if line.startswith('## '):
            break
        if line.startswith('| Dir |'):
            header = [c.strip() for c in line.strip().strip('|').split('|')]
            continue
        if header and line.startswith('| ') and not line.startswith('|---'):
            cells = [c.strip() for c in line.strip().strip('|').split('|')]
            assert len(cells) == len(header), line
            rows.append((cells[0], cells[1], {header[i]: int(cells[i]) if cells[i] else 0 for i in range(2, len(header))}))
    assert header is not None and len(rows) == 35, len(rows)
    return header[2:], rows


def main():
    tables = tables_module.load()
    cap_columns, cap_rows = load_resource_caps()
    for name, count in EXPECTED_COUNTS.items():
        assert len(tables[name]) == count, (name, len(tables[name]), count)
    names = [n for n, _ in REGISTERS]
    assert len(set(names)) == len(names)
    color_checked = check_color_layouts(tables)
    hpo_checked = check_hpo_layouts(tables)

    spans = {}        # (table, register) -> list of (instance, segment, dword)
    fields = {}       # register -> {field cpp name: {table: (lo, bits)}}
    for t in TABLES:
        table = tables[t]
        for cpp, pattern in REGISTERS:
            result = find(table, pattern)
            if result is None:
                spans[(t, cpp)] = []
                continue
            instances, reg_fields, prefix = result
            spans[(t, cpp)] = sorted((n, s, d) for n, (s, d) in instances.items())
            for field, bits in reg_fields.items():
                normalized = rename_field(cpp, normalize_field(field, prefix))
                fields.setdefault(cpp, {}).setdefault(pascal(normalized), {})[t] = bits
    for cpp, pattern in REGISTERS:
        if not any(spans[(t, cpp)] for t in TABLES):
            sys.exit('register %s (%s) is in no table' % (cpp, pattern))

    field_list = []
    for cpp, _ in REGISTERS:
        for f in sorted(fields.get(cpp, {})):
            field_list.append((cpp, f, fields[cpp][f]))

    color_h, color_c = emit_color_descriptors(fields)

    # --- header
    h = [LICENSE, '',
         '// The display engine registers this unit uses, for every display version of docs/Hardware/AMD/DisplayCore.md: generated by',
         '// generate_registers.py beside this file from the register companions (DisplayCore.Registers*.md), so that the two cannot drift.',
         '// Do not edit; change the selection in the script or the documents and generate again.',
         '//',
         '// A register is named by AmdDisplayReg and an instance number (the pipe, OTG, OPP, DIG, AUX or HPD number, or the number the',
         '// companions write into the name: DMCUB_SCRATCH7 is DmcubScratch instance 7). Its place in a table is a segment and a dword offset',
         '// (AmdDisplayRegisterInstance); the byte address is (segment base + dword) * 4 (DisplayCore.md section 4). A field is named',
         '// AmdDisplayField <Register>_<Field>; a field that a version lacks has bits == 0 in that version\'s table.',
         '#pragma once',
         '#include <stdint.h>',
         '#include "Hardware/Driver/RegisterSpace.hpp"',
         '',
         'namespace hardware::amd_display {',
         '',
         '// The register tables of the companions (several display versions share one: AmdDisplayVersion.hpp maps them).',
         'enum class AmdDisplayRegisterTable : uint8_t {']
    for t in TABLES:
        h.append('  %s,' % t)
    h += ['  Count,', '};', '',
          'inline constexpr uint8_t kAmdDisplayAbsolute = 0xFE;   // DCE 6 to 11.2 have absolute dword addresses: no segment',
          'inline constexpr uint8_t kAmdDisplayIndirect = 0xFF;   // an index of an index/data pair, not an MMIO offset',
          '',
          'struct AmdDisplayRegisterInstance {',
          '  uint8_t instance;   // the instance number',
          '  uint8_t segment;    // index into the segment base table, kAmdDisplayAbsolute or kAmdDisplayIndirect',
          '  uint32_t dword;     // dword offset in the segment (or the absolute dword address)',
          '};',
          '',
          '// Where a register\'s instances are in kAmdDisplayInstances: count 0 = the version has no such register.',
          'struct AmdDisplayRegisterSpan {',
          '  uint16_t first;',
          '  uint8_t count;',
          '};',
          '',
          'enum class AmdDisplayReg : uint16_t {']
    for cpp, pattern in REGISTERS:
        h.append('  %s,   // %s' % (cpp, pattern))
    h += ['  Count,', '};', '', 'enum class AmdDisplayField : uint16_t {']
    for cpp, f, _ in field_list:
        h.append('  %s_%s,' % (cpp, f))
    h += ['  Count,', '};', '',
          'inline constexpr uint32_t kAmdDisplayTableCount = %d;' % len(TABLES),
          'inline constexpr uint32_t kAmdDisplayRegisterCount = %d;' % len(REGISTERS),
          'inline constexpr uint32_t kAmdDisplayFieldCount = %d;' % len(field_list),
          'static_assert(uint32_t(AmdDisplayRegisterTable::Count) == kAmdDisplayTableCount);',
          'static_assert(uint32_t(AmdDisplayReg::Count) == kAmdDisplayRegisterCount);',
          'static_assert(uint32_t(AmdDisplayField::Count) == kAmdDisplayFieldCount);',
          '',
          '// The register each field belongs to.',
          'extern const AmdDisplayReg kAmdDisplayFieldRegister[kAmdDisplayFieldCount];',
          'extern const AmdDisplayRegisterSpan kAmdDisplaySpans[kAmdDisplayTableCount][kAmdDisplayRegisterCount];',
          'extern const AmdDisplayRegisterInstance kAmdDisplayInstances[];',
          'extern const uint32_t kAmdDisplayInstanceCount;',
          'extern const driver::RegisterField kAmdDisplayFields[kAmdDisplayTableCount][kAmdDisplayFieldCount];',
          'extern const char* const kAmdDisplayRegisterNames[kAmdDisplayRegisterCount];',
          '',
          '// The resource pools of DisplayCore.Tables.md section 1: the number of each block per chip table of the reference driver.',
          'struct AmdDisplayResourceCaps {',
          '  const char* directory;   // the reference driver\'s resource directory (dcn314 = DCN 3.1.4)',
          '  const char* table;       // the pool table in it',
          ] + ['  uint8_t %s;' % c for c in cap_columns] + [
          '};',
          'inline constexpr uint32_t kAmdDisplayResourceCapsCount = %d;' % len(cap_rows),
          'extern const AmdDisplayResourceCaps kAmdDisplayResourceCaps[kAmdDisplayResourceCapsCount];',
          ] + color_h + ['',
          '}  // namespace hardware::amd_display', '']

    # --- tables
    instances = []
    c = [LICENSE, '',
         '// Generated by generate_registers.py from docs/Hardware/AMD/DisplayCore.Registers*.md. Do not edit.',
         '#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayRegisters.hpp"',
         '',
         'namespace hardware::amd_display {',
         '',
         'const AmdDisplayReg kAmdDisplayFieldRegister[kAmdDisplayFieldCount] = {']
    for cpp, f, _ in field_list:
        c.append('    AmdDisplayReg::%s,' % cpp)
    c += ['};', '', 'const AmdDisplayRegisterSpan kAmdDisplaySpans[kAmdDisplayTableCount][kAmdDisplayRegisterCount] = {']
    for t in TABLES:
        row = []
        for cpp, _ in REGISTERS:
            entries = spans[(t, cpp)]
            first = len(instances)
            instances += entries
            row.append('{%d, %d}' % (first if entries else 0, len(entries)))
        c.append('    {  // %s' % t)
        for i in range(0, len(row), 8):
            c.append('        ' + ', '.join(row[i:i + 8]) + ',')
        c.append('    },')
    c += ['};', '', 'const AmdDisplayRegisterInstance kAmdDisplayInstances[] = {']
    for i in range(0, len(instances), 6):
        part = instances[i:i + 6]
        c.append('    ' + ' '.join('{%d, %s, 0x%04X},' % (n, '0xFE' if s is None else '0xFF' if s == tables_module.INDIRECT else str(s), d) for n, s, d in part))
    c += ['};', 'const uint32_t kAmdDisplayInstanceCount = %d;' % len(instances), '',
          'const driver::RegisterField kAmdDisplayFields[kAmdDisplayTableCount][kAmdDisplayFieldCount] = {']
    for t in TABLES:
        row = []
        for cpp, f, per in field_list:
            lo, bits = per.get(t, (0, 0))
            row.append('{%d, %d}' % (lo, bits))
        c.append('    {  // %s' % t)
        for i in range(0, len(row), 12):
            c.append('        ' + ', '.join(row[i:i + 12]) + ',')
        c.append('    },')
    c += ['};', '', 'const char* const kAmdDisplayRegisterNames[kAmdDisplayRegisterCount] = {']
    for cpp, pattern in REGISTERS:
        c.append('    "%s",' % pattern.split('|')[0].split('@')[0].replace('{k}', '{n}'))
    c += ['};', '', 'const AmdDisplayResourceCaps kAmdDisplayResourceCaps[kAmdDisplayResourceCapsCount] = {']
    for d, t, counts in cap_rows:
        c.append('    {"%s", "%s", %s},' % (d, t, ', '.join(str(counts[k]) for k in cap_columns)))
    c += ['};'] + color_c + ['', '}  // namespace hardware::amd_display', '']
    assert len(instances) < 65536
    open(os.path.join(HERE, 'AmdDisplayRegisters.hpp'), 'w').write('\n'.join(h))
    open(os.path.join(HERE, 'AmdDisplayRegisterTables.cpp'), 'w').write('\n'.join(c))
    print('%d registers, %d fields, %d instances, %d tables' % (len(REGISTERS), len(field_list), len(instances), len(TABLES)))
    print('colour layouts: %d listed registers checked against the bank and matrix layouts' % color_checked)
    print('HPO layouts: %d listed registers checked against the HPO group layouts and the synthesised encoders' % hpo_checked)
    for line in sorted(set(SYNTHESISED)):
        print('synthesised instances:', line)
    for line in sorted(set(BORROWED)):
        print('fields borrowed from the instance-0 spelling:', line)
    for line in tables_module.ANOMALIES:
        print('companion inconsistency:', line)


if __name__ == '__main__':
    main()
