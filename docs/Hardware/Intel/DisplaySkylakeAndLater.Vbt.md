# Intel display engine, Gen9 and later: VBT structures

Companion to [DisplaySkylakeAndLater.md](DisplaySkylakeAndLater.md), section 8.6, which describes where the Video BIOS Table (VBT)
is found, how its blocks are walked and validated, and which fields a driver uses. This file lists the binary layout: the named
constants, the enumerations, and every structure with its byte offset, size or bit range, field name, type and (where known) the
first BDB version that defines the field.

How to read the tables:

- All multi-byte fields are little endian. Structures are byte packed: there is no padding between fields.
- "Off" is the byte offset from the start of the structure. A run of consecutive bit fields is listed at the offset of the run's
  first byte, and its bits are numbered from bit 0 of that byte upwards through the following bytes (little endian). For example
  `hdmi_level_shifter_value` at 0x05, bits 20:16, is byte 0x07 bits 4:0.
- "BDB" is the BDB version from which the field is defined ("216+"), or the range of versions in which it existed ("155-215").
  An empty cell means no version is recorded for the field. A field marked for a version above the VBT's own version holds no
  meaning and may be absent: the block can end before it. A driver must check the block size before reading a field (section 8.6.3).
- A size of 0 with a `[]` type is a variable-length tail; its element count comes from the block size or from a count field.
- Arrays indexed by panel type have 16 entries; values packed "per panel" in a bit field hold 1, 2 or 4 bits for each of the 16 panel
  types, panel `n` in bits `[n*w + w-1 : n*w]`.
- Names follow the Linux definitions so that the tables can be searched against them. Some names (`BDB_PSR` and
  `BDB_DOT_CLOCK_OVERRIDE_ALM`) share one block ID; on Gen9+ block 9 is the PSR block.

## Constants

From `intel_dsi_vbt_defs.h`:

| Name | Value |
|---|---|
| `MIPI_DSI_UNDEFINED_PANEL_ID` | `0` |
| `MIPI_DSI_GENERIC_PANEL_ID` | `1` |
| `NON_BURST_SYNC_PULSE` | `0x1` |
| `NON_BURST_SYNC_EVENTS` | `0x2` |
| `BURST_MODE` | `0x3` |
| `PPS_BLC_PMIC` | `0` |
| `PPS_BLC_SOC` | `1` |
| `PIXEL_FORMAT_RGB565` | `0x1` |
| `PIXEL_FORMAT_RGB666` | `0x2` |
| `PIXEL_FORMAT_RGB666_LOOSELY_PACKED` | `0x3` |
| `PIXEL_FORMAT_RGB888` | `0x4` |
| `ENABLE_ROTATION_0` | `0x0` |
| `ENABLE_ROTATION_90` | `0x1` |
| `ENABLE_ROTATION_180` | `0x2` |
| `ENABLE_ROTATION_270` | `0x3` |
| `DUAL_LINK_NOT_SUPPORTED` | `0` |
| `DUAL_LINK_FRONT_BACK` | `1` |
| `DUAL_LINK_PIXEL_ALT` | `2` |
| `DL_DCS_PORT_A` | `0x00` |
| `DL_DCS_PORT_C` | `0x01` |
| `DL_DCS_PORT_A_AND_C` | `0x02` |
| `BYTE_CLK_SEL_20MHZ` | `0` |
| `BYTE_CLK_SEL_10MHZ` | `1` |
| `BYTE_CLK_SEL_5MHZ` | `2` |

From `intel_vbt_defs.h`:

| Name | Value |
|---|---|
| `GPIO_PIN_DVI_LVDS` | `0x03` |
| `GPIO_PIN_ADD_I2C` | `0x05` |
| `GPIO_PIN_ADD_DDC` | `0x04` |
| `GPIO_PIN_ADD_DDC_I2C` | `0x06` |
| `DEVICE_HANDLE_CRT` | `0x0001` |
| `DEVICE_HANDLE_TV` | `0x0002` |
| `DEVICE_HANDLE_EFP1` | `0x0004` |
| `DEVICE_HANDLE_EFP2` | `0x0040` |
| `DEVICE_HANDLE_EFP3` | `0x0020` |
| `DEVICE_HANDLE_EFP4` | `0x0010` |
| `DEVICE_HANDLE_EFP5` | `0x0002` |
| `DEVICE_HANDLE_EFP6` | `0x0001` |
| `DEVICE_HANDLE_EFP7` | `0x0100` |
| `DEVICE_HANDLE_EFP8` | `0x0200` |
| `DEVICE_HANDLE_LFP1` | `0x0008` |
| `DEVICE_HANDLE_LFP2` | `0x0080` |
| `DEVICE_TYPE_NONE` | `0x00` |
| `DEVICE_TYPE_CRT` | `0x01` |
| `DEVICE_TYPE_TV` | `0x09` |
| `DEVICE_TYPE_EFP` | `0x12` |
| `DEVICE_TYPE_LFP` | `0x22` |
| `DEVICE_TYPE_CRT_DPMS` | `0x6001` |
| `DEVICE_TYPE_CRT_DPMS_HOTPLUG` | `0x4001` |
| `DEVICE_TYPE_TV_COMPOSITE` | `0x0209` |
| `DEVICE_TYPE_TV_MACROVISION` | `0x0289` |
| `DEVICE_TYPE_TV_RF_COMPOSITE` | `0x020c` |
| `DEVICE_TYPE_TV_SVIDEO_COMPOSITE` | `0x0609` |
| `DEVICE_TYPE_TV_SCART` | `0x0209` |
| `DEVICE_TYPE_TV_CODEC_HOTPLUG_PWR` | `0x6009` |
| `DEVICE_TYPE_EFP_HOTPLUG_PWR` | `0x6012` |
| `DEVICE_TYPE_EFP_DVI_HOTPLUG_PWR` | `0x6052` |
| `DEVICE_TYPE_EFP_DVI_I` | `0x6053` |
| `DEVICE_TYPE_EFP_DVI_D_DUAL` | `0x6152` |
| `DEVICE_TYPE_EFP_DVI_D_HDCP` | `0x60d2` |
| `DEVICE_TYPE_OPENLDI_HOTPLUG_PWR` | `0x6062` |
| `DEVICE_TYPE_OPENLDI_DUALPIX` | `0x6162` |
| `DEVICE_TYPE_LFP_PANELLINK` | `0x5012` |
| `DEVICE_TYPE_LFP_CMOS_PWR` | `0x5042` |
| `DEVICE_TYPE_LFP_LVDS_PWR` | `0x5062` |
| `DEVICE_TYPE_LFP_LVDS_DUAL` | `0x5162` |
| `DEVICE_TYPE_LFP_LVDS_DUAL_HDCP` | `0x51e2` |
| `DEVICE_TYPE_INT_LFP` | `0x1022` |
| `DEVICE_TYPE_INT_TV` | `0x1009` |
| `DEVICE_TYPE_HDMI` | `0x60D2` |
| `DEVICE_TYPE_DP` | `0x68C6` |
| `DEVICE_TYPE_DP_DUAL_MODE` | `0x60D6` |
| `DEVICE_TYPE_eDP` | `0x78C6` |
| `DEVICE_TYPE_CLASS_EXTENSION` | `(1 << 15)` |
| `DEVICE_TYPE_POWER_MANAGEMENT` | `(1 << 14)` |
| `DEVICE_TYPE_HOTPLUG_SIGNALING` | `(1 << 13)` |
| `DEVICE_TYPE_INTERNAL_CONNECTOR` | `(1 << 12)` |
| `DEVICE_TYPE_NOT_HDMI_OUTPUT` | `(1 << 11)` |
| `DEVICE_TYPE_MIPI_OUTPUT` | `(1 << 10)` |
| `DEVICE_TYPE_COMPOSITE_OUTPUT` | `(1 << 9)` |
| `DEVICE_TYPE_DUAL_CHANNEL` | `(1 << 8)` |
| `DEVICE_TYPE_HIGH_SPEED_LINK` | `(1 << 6)` |
| `DEVICE_TYPE_LVDS_SIGNALING` | `(1 << 5)` |
| `DEVICE_TYPE_TMDS_DVI_SIGNALING` | `(1 << 4)` |
| `DEVICE_TYPE_VIDEO_SIGNALING` | `(1 << 3)` |
| `DEVICE_TYPE_DISPLAYPORT_OUTPUT` | `(1 << 2)` |
| `DEVICE_TYPE_DIGITAL_OUTPUT` | `(1 << 1)` |
| `DEVICE_TYPE_ANALOG_OUTPUT` | `(1 << 0)` |
| `DEVICE_CFG_NONE` | `0x00` |
| `DEVICE_CFG_12BIT_DVOB` | `0x01` |
| `DEVICE_CFG_12BIT_DVOC` | `0x02` |
| `DEVICE_CFG_24BIT_DVOBC` | `0x09` |
| `DEVICE_CFG_24BIT_DVOCB` | `0x0a` |
| `DEVICE_CFG_DUAL_DVOB` | `0x11` |
| `DEVICE_CFG_DUAL_DVOC` | `0x12` |
| `DEVICE_CFG_DUAL_DVOBC` | `0x13` |
| `DEVICE_CFG_DUAL_LINK_DVOBC` | `0x19` |
| `DEVICE_CFG_DUAL_LINK_DVOCB` | `0x1a` |
| `DEVICE_WIRE_NONE` | `0x00` |
| `DEVICE_WIRE_DVOB` | `0x01` |
| `DEVICE_WIRE_DVOC` | `0x02` |
| `DEVICE_WIRE_DVOBC` | `0x03` |
| `DEVICE_WIRE_DVOBB` | `0x05` |
| `DEVICE_WIRE_DVOCC` | `0x06` |
| `DEVICE_WIRE_DVOB_MASTER` | `0x0d` |
| `DEVICE_WIRE_DVOC_MASTER` | `0x0e` |
| `DEVICE_PORT_DVOA` | `0x00` |
| `DEVICE_PORT_DVOB` | `0x01` |
| `DEVICE_PORT_DVOC` | `0x02` |
| `DVO_PORT_HDMIA` | `0` |
| `DVO_PORT_HDMIB` | `1` |
| `DVO_PORT_HDMIC` | `2` |
| `DVO_PORT_HDMID` | `3` |
| `DVO_PORT_LVDS` | `4` |
| `DVO_PORT_TV` | `5` |
| `DVO_PORT_CRT` | `6` |
| `DVO_PORT_DPB` | `7` |
| `DVO_PORT_DPC` | `8` |
| `DVO_PORT_DPD` | `9` |
| `DVO_PORT_DPA` | `10` |
| `DVO_PORT_DPE` | `11` |
| `DVO_PORT_HDMIE` | `12` |
| `DVO_PORT_DPF` | `13` |
| `DVO_PORT_HDMIF` | `14` |
| `DVO_PORT_DPG` | `15` |
| `DVO_PORT_HDMIG` | `16` |
| `DVO_PORT_DPH` | `17` |
| `DVO_PORT_HDMIH` | `18` |
| `DVO_PORT_DPI` | `19` |
| `DVO_PORT_HDMII` | `20` |
| `DVO_PORT_MIPIA` | `21` |
| `DVO_PORT_MIPIB` | `22` |
| `DVO_PORT_MIPIC` | `23` |
| `DVO_PORT_MIPID` | `24` |
| `HDMI_MAX_DATA_RATE_PLATFORM` | `0` |
| `HDMI_MAX_DATA_RATE_297` | `1` |
| `HDMI_MAX_DATA_RATE_165` | `2` |
| `HDMI_MAX_DATA_RATE_594` | `3` |
| `HDMI_MAX_DATA_RATE_340` | `4` |
| `HDMI_MAX_DATA_RATE_300` | `5` |
| `LEGACY_CHILD_DEVICE_CONFIG_SIZE` | `33` |
| `DP_AUX_A` | `0x40` |
| `DP_AUX_B` | `0x10` |
| `DP_AUX_C` | `0x20` |
| `DP_AUX_D` | `0x30` |
| `DP_AUX_E` | `0x50` |
| `DP_AUX_F` | `0x60` |
| `DP_AUX_G` | `0x70` |
| `DP_AUX_H` | `0x80` |
| `DP_AUX_I` | `0x90` |
| `BDB_216_VBT_DP_MAX_LINK_RATE_HBR3` | `0` |
| `BDB_216_VBT_DP_MAX_LINK_RATE_HBR2` | `1` |
| `BDB_216_VBT_DP_MAX_LINK_RATE_HBR` | `2` |
| `BDB_216_VBT_DP_MAX_LINK_RATE_LBR` | `3` |
| `BDB_230_VBT_DP_MAX_LINK_RATE_DEF` | `0` |
| `BDB_230_VBT_DP_MAX_LINK_RATE_LBR` | `1` |
| `BDB_230_VBT_DP_MAX_LINK_RATE_HBR` | `2` |
| `BDB_230_VBT_DP_MAX_LINK_RATE_HBR2` | `3` |
| `BDB_230_VBT_DP_MAX_LINK_RATE_HBR3` | `4` |
| `BDB_230_VBT_DP_MAX_LINK_RATE_UHBR10` | `5` |
| `BDB_230_VBT_DP_MAX_LINK_RATE_UHBR13P5` | `6` |
| `BDB_230_VBT_DP_MAX_LINK_RATE_UHBR20` | `7` |
| `BDB_263_VBT_EDP_LINK_RATE_1_62` | `BIT_U32(0)` |
| `BDB_263_VBT_EDP_LINK_RATE_2_16` | `BIT_U32(1)` |
| `BDB_263_VBT_EDP_LINK_RATE_2_43` | `BIT_U32(2)` |
| `BDB_263_VBT_EDP_LINK_RATE_2_7` | `BIT_U32(3)` |
| `BDB_263_VBT_EDP_LINK_RATE_3_24` | `BIT_U32(4)` |
| `BDB_263_VBT_EDP_LINK_RATE_4_32` | `BIT_U32(5)` |
| `BDB_263_VBT_EDP_LINK_RATE_5_4` | `BIT_U32(6)` |
| `BDB_263_VBT_EDP_LINK_RATE_6_75` | `BIT_U32(7)` |
| `BDB_263_VBT_EDP_LINK_RATE_8_1` | `BIT_U32(8)` |
| `BDB_263_VBT_EDP_LINK_RATE_10` | `BIT_U32(9)` |
| `BDB_263_VBT_EDP_LINK_RATE_13_5` | `BIT_U32(10)` |
| `BDB_263_VBT_EDP_LINK_RATE_20` | `BIT_U32(11)` |
| `BDB_263_VBT_EDP_NUM_RATES` | `12` |
| `BDB_DRIVER_FEATURE_NO_LVDS` | `0` |
| `BDB_DRIVER_FEATURE_INT_LVDS` | `1` |
| `BDB_DRIVER_FEATURE_SDVO_LVDS` | `2` |
| `BDB_DRIVER_FEATURE_INT_SDVO_LVDS` | `3` |
| `EDP_18BPP` | `0` |
| `EDP_24BPP` | `1` |
| `EDP_30BPP` | `2` |
| `EDP_RATE_1_62` | `0` |
| `EDP_RATE_2_7` | `1` |
| `EDP_RATE_5_4` | `2` |
| `EDP_LANE_1` | `0` |
| `EDP_LANE_2` | `1` |
| `EDP_LANE_4` | `3` |
| `EDP_PREEMPHASIS_NONE` | `0` |
| `EDP_PREEMPHASIS_3_5dB` | `1` |
| `EDP_PREEMPHASIS_6dB` | `2` |
| `EDP_PREEMPHASIS_9_5dB` | `3` |
| `EDP_VSWING_0_4V` | `0` |
| `EDP_VSWING_0_6V` | `1` |
| `EDP_VSWING_0_8V` | `2` |
| `EDP_VSWING_1_2V` | `3` |
| `BDB_BACKLIGHT_TYPE_NONE` | `0` |
| `BDB_BACKLIGHT_TYPE_PWM` | `2` |
| `MAX_MIPI_CONFIGURATIONS` | `6` |
| `VBT_RC_BUFFER_BLOCK_SIZE_1KB` | `0` |
| `VBT_RC_BUFFER_BLOCK_SIZE_4KB` | `1` |
| `VBT_RC_BUFFER_BLOCK_SIZE_16KB` | `2` |
| `VBT_RC_BUFFER_BLOCK_SIZE_64KB` | `3` |

## Enumerations

#### mipi_seq

| Name | Value |
|---|---|
| `MIPI_SEQ_END` | 0 |
| `MIPI_SEQ_DEASSERT_RESET` | 1 |
| `MIPI_SEQ_INIT_OTP` | 2 |
| `MIPI_SEQ_DISPLAY_ON` | 3 |
| `MIPI_SEQ_DISPLAY_OFF` | 4 |
| `MIPI_SEQ_ASSERT_RESET` | 5 |
| `MIPI_SEQ_BACKLIGHT_ON` | 6 |
| `MIPI_SEQ_BACKLIGHT_OFF` | 7 |
| `MIPI_SEQ_TEAR_ON` | 8 |
| `MIPI_SEQ_TEAR_OFF` | 9 |
| `MIPI_SEQ_POWER_ON` | 10 |
| `MIPI_SEQ_POWER_OFF` | 11 |
| `MIPI_SEQ_MAX` | 12 |

#### mipi_seq_element

| Name | Value |
|---|---|
| `MIPI_SEQ_ELEM_END` | 0 |
| `MIPI_SEQ_ELEM_SEND_PKT` | 1 |
| `MIPI_SEQ_ELEM_DELAY` | 2 |
| `MIPI_SEQ_ELEM_GPIO` | 3 |
| `MIPI_SEQ_ELEM_I2C` | 4 |
| `MIPI_SEQ_ELEM_SPI` | 5 |
| `MIPI_SEQ_ELEM_PMIC` | 6 |
| `MIPI_SEQ_ELEM_MAX` | 7 |

#### bdb_block_id

| Name | Value |
|---|---|
| `BDB_GENERAL_FEATURES` | 1 |
| `BDB_GENERAL_DEFINITIONS` | 2 |
| `BDB_DISPLAY_TOGGLE` | 3 |
| `BDB_MODE_SUPPORT_LIST` | 4 |
| `BDB_GENERIC_MODE_TABLE` | 5 |
| `BDB_EXT_MMIO_REGS` | 6 |
| `BDB_SWF_IO` | 7 |
| `BDB_SWF_MMIO` | 8 |
| `BDB_DOT_CLOCK_OVERRIDE_ALM` | 9 |
| `BDB_PSR` | 9 |
| `BDB_MODE_REMOVAL_TABLE` | 10 |
| `BDB_CHILD_DEVICE_TABLE` | 11 |
| `BDB_DRIVER_FEATURES` | 12 |
| `BDB_DRIVER_PERSISTENCE` | 13 |
| `BDB_EXT_TABLE_PTRS` | 14 |
| `BDB_DOT_CLOCK_OVERRIDE` | 15 |
| `BDB_DISPLAY_SELECT_OLD` | 16 |
| `BDB_SV_TEST_FUNCTIONS` | 17 |
| `BDB_DRIVER_ROTATION` | 18 |
| `BDB_DISPLAY_REMOVE_OLD` | 19 |
| `BDB_OEM_CUSTOM` | 20 |
| `BDB_EFP_LIST` | 21 |
| `BDB_SDVO_LVDS_OPTIONS` | 22 |
| `BDB_SDVO_LVDS_DTD` | 23 |
| `BDB_SDVO_LVDS_PNP_ID` | 24 |
| `BDB_SDVO_LVDS_PPS` | 25 |
| `BDB_TV_OPTIONS` | 26 |
| `BDB_EDP` | 27 |
| `BDB_EFP_DTD` | 28 |
| `BDB_DISPLAY_SELECT_IVB` | 29 |
| `BDB_DISPLAY_REMOVE_IVB` | 30 |
| `BDB_DISPLAY_SELECT_HSW` | 31 |
| `BDB_DISPLAY_REMOVE_HSW` | 32 |
| `BDB_LFP_OPTIONS` | 40 |
| `BDB_LFP_DATA_PTRS` | 41 |
| `BDB_LFP_DATA` | 42 |
| `BDB_LFP_BACKLIGHT` | 43 |
| `BDB_LFP_POWER` | 44 |
| `BDB_EDP_BFI` | 45 |
| `BDB_CHROMATICITY` | 46 |
| `BDB_MIPI` | 50 |
| `BDB_FIXED_SET_MODE` | 51 |
| `BDB_MIPI_CONFIG` | 52 |
| `BDB_MIPI_SEQUENCE` | 53 |
| `BDB_RGB_PALETTE` | 54 |
| `BDB_COMPRESSION_PARAMETERS_OLD` | 55 |
| `BDB_COMPRESSION_PARAMETERS` | 56 |
| `BDB_VSWING_PREEMPH` | 57 |
| `BDB_GENERIC_DTD` | 58 |
| `BDB_INT15_HOOK` | 252 |
| `BDB_PRD_TABLE` | 253 |
| `BDB_SKIP` | 254 |

#### vbt_gmbus_ddi

| Name | Value |
|---|---|
| `DDC_BUS_DDI_B` | 1 |
| `DDC_BUS_DDI_C` | 2 |
| `DDC_BUS_DDI_D` | 3 |
| `DDC_BUS_DDI_F` | 4 |
| `ICL_DDC_BUS_DDI_A` | 1 |
| `ICL_DDC_BUS_DDI_B` | 2 |
| `TGL_DDC_BUS_DDI_C` | 3 |
| `RKL_DDC_BUS_DDI_D` | 3 |
| `RKL_DDC_BUS_DDI_E` | 4 |
| `ICL_DDC_BUS_PORT_1` | 4 |
| `ICL_DDC_BUS_PORT_2` | 5 |
| `ICL_DDC_BUS_PORT_3` | 6 |
| `ICL_DDC_BUS_PORT_4` | 7 |
| `TGL_DDC_BUS_PORT_5` | 8 |
| `TGL_DDC_BUS_PORT_6` | 9 |
| `ADLS_DDC_BUS_PORT_TC1` | 2 |
| `ADLS_DDC_BUS_PORT_TC2` | 3 |
| `ADLS_DDC_BUS_PORT_TC3` | 4 |
| `ADLS_DDC_BUS_PORT_TC4` | 5 |
| `ADLP_DDC_BUS_PORT_TC1` | 3 |
| `ADLP_DDC_BUS_PORT_TC2` | 4 |
| `ADLP_DDC_BUS_PORT_TC3` | 5 |
| `ADLP_DDC_BUS_PORT_TC4` | 6 |

## Structures

Offsets are in bytes from the start of the structure; all structures are packed (no padding). Bit numbers count from the
least significant bit of the byte at the given offset, continuing into the following bytes. "BDB" is the minimum (or
range of) VBT BDB version in which a field is present, where the reference notes one.

#### mipi_config

struct, 122 bytes.

| Off | Size or bits | Field | Type | BDB |
|---|---|---|---|---|
| 0x00 | 2 | panel_id | u16 |  |
| 0x02 | 4 | (anonymous) | struct |  |
| 0x02 | bit 0 | enable_dithering | u32 |  |
| 0x02 | bit 1 | rsvd1 | u32 |  |
| 0x02 | bit 2 | is_bridge | u32 |  |
| 0x02 | bits 4:3 | panel_arch_type | u32 |  |
| 0x02 | bit 5 | is_cmd_mode | u32 |  |
| 0x02 | bits 7:6 | video_transfer_mode | u32 |  |
| 0x02 | bit 8 | cabc_supported | u32 |  |
| 0x02 | bit 9 | pwm_blc | u32 |  |
| 0x02 | bits 13:10 | videomode_color_format | u32 |  |
| 0x02 | bits 15:14 | rotation | u32 |  |
| 0x02 | bit 16 | bta_disable | u32 |  |
| 0x02 | bits 31:17 | rsvd2 | u32 |  |
| 0x06 | 2 | (anonymous) | struct |  |
| 0x06 | bits 1:0 | dual_link | u16 |  |
| 0x06 | bits 3:2 | lane_cnt | u16 |  |
| 0x06 | bits 6:4 | pixel_overlap | u16 |  |
| 0x06 | bit 7 | rgb_flip | u16 |  |
| 0x06 | bits 9:8 | dl_dcs_cabc_ports | u16 |  |
| 0x06 | bits 11:10 | dl_dcs_backlight_ports | u16 |  |
| 0x06 | bit 12 | port_sync | u16 | 219-230 |
| 0x06 | bits 15:13 | rsvd3 | u16 |  |
| 0x08 | 2 | (anonymous) | struct |  |
| 0x08 | bit 0 | dsi_usage | u16 |  |
| 0x08 | bits 15:1 | rsvd4 | u16 |  |
| 0x0A | 1 | rsvd5 | u8 |  |
| 0x0B | 4 | target_burst_mode_freq | u32 |  |
| 0x0F | 4 | dsi_ddr_clk | u32 |  |
| 0x13 | 4 | bridge_ref_clk | u32 |  |
| 0x17 | 1 | (anonymous) | struct |  |
| 0x17 | bits 1:0 | byte_clk_sel | u8 |  |
| 0x17 | bits 7:2 | rsvd6 | u8 |  |
| 0x18 | 2 | (anonymous) | struct |  |
| 0x18 | bit 0 | dphy_param_valid | u16 |  |
| 0x18 | bit 1 | eot_pkt_disabled | u16 |  |
| 0x18 | bit 2 | enable_clk_stop | u16 |  |
| 0x18 | bit 3 | blanking_packets_during_bllp | u16 | 219+ |
| 0x18 | bit 4 | lp_clock_during_lpm | u16 | 219+ |
| 0x18 | bits 15:5 | rsvd7 | u16 |  |
| 0x1A | 4 | hs_tx_timeout | u32 |  |
| 0x1E | 4 | lp_rx_timeout | u32 |  |
| 0x22 | 4 | turn_around_timeout | u32 |  |
| 0x26 | 4 | device_reset_timer | u32 |  |
| 0x2A | 4 | master_init_timer | u32 |  |
| 0x2E | 4 | dbi_bw_timer | u32 |  |
| 0x32 | 4 | lp_byte_clk_val | u32 |  |
| 0x36 | 4 | (anonymous) | struct |  |
| 0x36 | bits 5:0 | prepare_cnt | u32 |  |
| 0x36 | bits 7:6 | rsvd8 | u32 |  |
| 0x36 | bits 15:8 | clk_zero_cnt | u32 |  |
| 0x36 | bits 20:16 | trail_cnt | u32 |  |
| 0x36 | bits 23:21 | rsvd9 | u32 |  |
| 0x36 | bits 29:24 | exit_zero_cnt | u32 |  |
| 0x36 | bits 31:30 | rsvd10 | u32 |  |
| 0x3A | 4 | clk_lane_switch_cnt | u32 |  |
| 0x3E | 4 | hl_switch_cnt | u32 |  |
| 0x42 | 24 | rsvd11 | u32[6] |  |
| 0x5A | 1 | tclk_miss | u8 |  |
| 0x5B | 1 | tclk_post | u8 |  |
| 0x5C | 1 | rsvd12 | u8 |  |
| 0x5D | 1 | tclk_pre | u8 |  |
| 0x5E | 1 | tclk_prepare | u8 |  |
| 0x5F | 1 | tclk_settle | u8 |  |
| 0x60 | 1 | tclk_term_enable | u8 |  |
| 0x61 | 1 | tclk_trail | u8 |  |
| 0x62 | 2 | tclk_prepare_clkzero | u16 |  |
| 0x64 | 1 | rsvd13 | u8 |  |
| 0x65 | 1 | td_term_enable | u8 |  |
| 0x66 | 1 | teot | u8 |  |
| 0x67 | 1 | ths_exit | u8 |  |
| 0x68 | 1 | ths_prepare | u8 |  |
| 0x69 | 2 | ths_prepare_hszero | u16 |  |
| 0x6B | 1 | rsvd14 | u8 |  |
| 0x6C | 1 | ths_settle | u8 |  |
| 0x6D | 1 | ths_skip | u8 |  |
| 0x6E | 1 | ths_trail | u8 |  |
| 0x6F | 1 | tinit | u8 |  |
| 0x70 | 1 | tlpx | u8 |  |
| 0x71 | 3 | rsvd15 | u8[3] |  |
| 0x74 | 1 | panel_enable | u8 |  |
| 0x75 | 1 | bl_enable | u8 |  |
| 0x76 | 1 | pwm_enable | u8 |  |
| 0x77 | 1 | reset_r_n | u8 |  |
| 0x78 | 1 | pwr_down_r | u8 |  |
| 0x79 | 1 | stdby_r_n | u8 |  |

#### mipi_pps_data

struct, 10 bytes.

| Off | Size or bits | Field | Type | BDB |
|---|---|---|---|---|
| 0x00 | 2 | panel_on_delay | u16 |  |
| 0x02 | 2 | bl_enable_delay | u16 |  |
| 0x04 | 2 | bl_disable_delay | u16 |  |
| 0x06 | 2 | panel_off_delay | u16 |  |
| 0x08 | 2 | panel_power_cycle_delay | u16 |  |

#### bdb_edid_pnp_id

struct, 10 bytes.

| Off | Size or bits | Field | Type | BDB |
|---|---|---|---|---|
| 0x00 | 2 | mfg_name | u16 |  |
| 0x02 | 2 | product_code | u16 |  |
| 0x04 | 4 | serial | u32 |  |
| 0x08 | 1 | mfg_week | u8 |  |
| 0x09 | 1 | mfg_year | u8 |  |

#### bdb_edid_product_name

struct, 13 bytes.

| Off | Size or bits | Field | Type | BDB |
|---|---|---|---|---|
| 0x00 | 13 | name | char[13] |  |

#### bdb_edid_dtd

struct, 18 bytes.

| Off | Size or bits | Field | Type | BDB |
|---|---|---|---|---|
| 0x00 | 2 | clock | u16 |  |
| 0x02 | 1 | hactive_lo | u8 |  |
| 0x03 | 1 | hblank_lo | u8 |  |
| 0x04 | bits 3:0 | hblank_hi | u8 |  |
| 0x04 | bits 7:4 | hactive_hi | u8 |  |
| 0x05 | 1 | vactive_lo | u8 |  |
| 0x06 | 1 | vblank_lo | u8 |  |
| 0x07 | bits 3:0 | vblank_hi | u8 |  |
| 0x07 | bits 7:4 | vactive_hi | u8 |  |
| 0x08 | 1 | hsync_off_lo | u8 |  |
| 0x09 | 1 | hsync_pulse_width_lo | u8 |  |
| 0x0A | bits 3:0 | vsync_pulse_width_lo | u8 |  |
| 0x0A | bits 7:4 | vsync_off_lo | u8 |  |
| 0x0A | bits 9:8 | vsync_pulse_width_hi | u8 |  |
| 0x0A | bits 11:10 | vsync_off_hi | u8 |  |
| 0x0A | bits 13:12 | hsync_pulse_width_hi | u8 |  |
| 0x0A | bits 15:14 | hsync_off_hi | u8 |  |
| 0x0C | 1 | himage_lo | u8 |  |
| 0x0D | 1 | vimage_lo | u8 |  |
| 0x0E | bits 3:0 | vimage_hi | u8 |  |
| 0x0E | bits 7:4 | himage_hi | u8 |  |
| 0x0F | 1 | h_border | u8 |  |
| 0x10 | 1 | v_border | u8 |  |
| 0x11 | bits 2:0 | rsvd1 | u8 |  |
| 0x11 | bits 4:3 | digital | u8 |  |
| 0x11 | bit 5 | vsync_positive | u8 |  |
| 0x11 | bit 6 | hsync_positive | u8 |  |
| 0x11 | bit 7 | non_interlaced | u8 |  |

#### vbt_header

struct, 48 bytes.

| Off | Size or bits | Field | Type | BDB |
|---|---|---|---|---|
| 0x00 | 20 | signature | u8[20] |  |
| 0x14 | 2 | version | u16 |  |
| 0x16 | 2 | header_size | u16 |  |
| 0x18 | 2 | vbt_size | u16 |  |
| 0x1A | 1 | vbt_checksum | u8 |  |
| 0x1B | 1 | reserved0 | u8 |  |
| 0x1C | 4 | bdb_offset | u32 |  |
| 0x20 | 16 | aim_offset | u32[4] |  |

#### bdb_header

struct, 22 bytes.

| Off | Size or bits | Field | Type | BDB |
|---|---|---|---|---|
| 0x00 | 16 | signature | u8[16] |  |
| 0x10 | 2 | version | u16 |  |
| 0x12 | 2 | header_size | u16 |  |
| 0x14 | 2 | bdb_size | u16 |  |

#### bdb_general_features

struct, 7 bytes.

| Off | Size or bits | Field | Type | BDB |
|---|---|---|---|---|
| 0x00 | bits 1:0 | panel_fitting | u8 |  |
| 0x00 | bit 2 | flexaim | u8 |  |
| 0x00 | bit 3 | msg_enable | u8 |  |
| 0x00 | bits 6:4 | clear_screen | u8 |  |
| 0x00 | bit 7 | color_flip | u8 |  |
| 0x00 | bit 8 | download_ext_vbt | u8 |  |
| 0x00 | bit 9 | enable_ssc | u8 |  |
| 0x00 | bit 10 | ssc_freq | u8 |  |
| 0x00 | bit 11 | enable_lfp_on_override | u8 |  |
| 0x00 | bit 12 | disable_ssc_ddt | u8 |  |
| 0x00 | bit 13 | underscan_vga_timings | u8 |  |
| 0x00 | bit 14 | display_clock_mode | u8 |  |
| 0x00 | bit 15 | vbios_hotplug_support | u8 |  |
| 0x00 | bit 16 | disable_smooth_vision | u8 |  |
| 0x00 | bit 17 | single_dvi | u8 |  |
| 0x00 | bit 18 | rotate_180 | u8 | 181+ |
| 0x00 | bit 19 | fdi_rx_polarity_inverted | u8 |  |
| 0x00 | bit 20 | vbios_extended_mode | u8 | 160+ |
| 0x00 | bit 21 | copy_ilfp_dtd_to_sdvo_lvds_dtd | u8 | 160+ |
| 0x00 | bit 22 | panel_best_fit_timing | u8 | 160+ |
| 0x00 | bit 23 | ignore_strap_state | u8 | 160+ |
| 0x03 | 1 | legacy_monitor_detect | u8 |  |
| 0x04 | bit 0 | int_crt_support | u8 |  |
| 0x04 | bit 1 | int_tv_support | u8 |  |
| 0x04 | bit 2 | int_efp_support | u8 |  |
| 0x04 | bit 3 | dp_ssc_enable | u8 |  |
| 0x04 | bit 4 | dp_ssc_freq | u8 |  |
| 0x04 | bit 5 | dp_ssc_dongle_supported | u8 |  |
| 0x04 | bits 7:6 | rsvd11 | u8 |  |
| 0x04 | bits 14:8 | tc_hpd_retry_timeout | u8 | 242+ |
| 0x04 | bit 15 | rsvd12 | u8 |  |
| 0x04 | bits 17:16 | afc_startup_config | u8 | 249+ |
| 0x04 | bits 23:18 | rsvd13 | u8 |  |

#### child_device_config

struct, 44 bytes.

| Off | Size or bits | Field | Type | BDB |
|---|---|---|---|---|
| 0x00 | 2 | handle | u16 |  |
| 0x02 | 2 | device_type | u16 |  |
| 0x04 | 10 | (anonymous) | union |  |
| 0x04 | 10 | device_id | u8[10] |  |
| 0x04 | 10 | (anonymous) | struct |  |
| 0x04 | 1 | i2c_speed | u8 |  |
| 0x05 | bits 2:0 | dp_onboard_redriver_preemph | u8 | 158+ |
| 0x05 | bits 5:3 | dp_onboard_redriver_vswing | u8 | 158+ |
| 0x05 | bit 6 | dp_onboard_redriver_present | u8 | 158+ |
| 0x05 | bit 7 | reserved0 | u8 |  |
| 0x05 | bits 10:8 | dp_ondock_redriver_preemph | u8 | 158+ |
| 0x05 | bits 13:11 | dp_ondock_redriver_vswing | u8 | 158+ |
| 0x05 | bit 14 | dp_ondock_redriver_present | u8 | 158+ |
| 0x05 | bit 15 | reserved1 | u8 |  |
| 0x05 | bits 20:16 | hdmi_level_shifter_value | u8 | 158+ |
| 0x05 | bits 23:21 | hdmi_max_data_rate | u8 | 204+ |
| 0x08 | 2 | dtd_buf_ptr | u16 | 161+ |
| 0x0A | bit 0 | edidless_efp | u8 | 161+ |
| 0x0A | bit 1 | compression_enable | u8 | 198+ |
| 0x0A | bit 2 | compression_method_cps | u8 | 198+ |
| 0x0A | bit 3 | ganged_edp | u8 | 202+ |
| 0x0A | bit 4 | lttpr_non_transparent | u8 | 235+ |
| 0x0A | bit 5 | disable_compression_for_ext_disp | u8 | 251+ |
| 0x0A | bits 7:6 | reserved2 | u8 |  |
| 0x0A | bits 11:8 | compression_structure_index | u8 | 198+ |
| 0x0A | bits 15:12 | reserved3 | u8 |  |
| 0x0A | bits 19:16 | hdmi_max_frl_rate | u8 | 237+ |
| 0x0A | bit 20 | hdmi_max_frl_rate_valid | u8 | 237+ |
| 0x0A | bits 23:21 | reserved4 | u8 | 237+ |
| 0x0D | 1 | reserved5 | u8 |  |
| 0x0E | 2 | addin_offset | u16 |  |
| 0x10 | 1 | dvo_port | u8 |  |
| 0x11 | 1 | i2c_pin | u8 |  |
| 0x12 | 1 | target_addr | u8 |  |
| 0x13 | 1 | ddc_pin | u8 |  |
| 0x14 | 2 | edid_ptr | u16 |  |
| 0x16 | 1 | dvo_cfg | u8 |  |
| 0x17 | 4 | (anonymous) | union |  |
| 0x17 | 4 | (anonymous) | struct |  |
| 0x17 | 1 | dvo2_port | u8 |  |
| 0x18 | 1 | i2c2_pin | u8 |  |
| 0x19 | 1 | target2_addr | u8 |  |
| 0x1A | 1 | ddc2_pin | u8 |  |
| 0x17 | 4 | (anonymous) | struct |  |
| 0x17 | bit 0 | efp_routed | u8 | 158+ |
| 0x17 | bit 1 | lane_reversal | u8 | 184+ |
| 0x17 | bit 2 | lspcon | u8 | 192+ |
| 0x17 | bit 3 | iboost | u8 | 196+ |
| 0x17 | bit 4 | hpd_invert | u8 | 196+ |
| 0x17 | bit 5 | use_vbt_vswing | u8 | 218+ |
| 0x17 | bits 7:6 | dp_max_lane_count | u8 | 244+ |
| 0x17 | bit 8 | hdmi_support | u8 | 158+ |
| 0x17 | bit 9 | dp_support | u8 | 158+ |
| 0x17 | bit 10 | tmds_support | u8 | 158+ |
| 0x17 | bits 15:11 | support_reserved | u8 |  |
| 0x19 | 1 | aux_channel | u8 |  |
| 0x1A | 1 | dongle_detect | u8 |  |
| 0x1B | bits 1:0 | pipe_cap | u8 |  |
| 0x1B | bit 2 | sdvo_stall | u8 | 158+ |
| 0x1B | bits 4:3 | hpd_status | u8 |  |
| 0x1B | bit 5 | integrated_encoder | u8 |  |
| 0x1B | bits 7:6 | capabilities_reserved | u8 |  |
| 0x1C | 1 | dvo_wiring | u8 |  |
| 0x1D | 1 | (anonymous) | union |  |
| 0x1D | 1 | dvo2_wiring | u8 |  |
| 0x1D | 1 | mipi_bridge_type | u8 | 171+ |
| 0x1E | 2 | extended_type | u16 |  |
| 0x20 | 1 | dvo_function | u8 |  |
| 0x21 | bit 0 | dp_usb_type_c | u8 | 195+ |
| 0x21 | bit 1 | tbt | u8 | 209+ |
| 0x21 | bit 2 | dedicated_external | u8 | 264+ |
| 0x21 | bit 3 | dyn_port_over_tc | u8 | 264+ |
| 0x21 | bits 7:4 | dp_port_trace_length | u8 | 209+ |
| 0x22 | 1 | dp_gpio_index | u8 | 195+ |
| 0x23 | 2 | dp_gpio_pin_num | u16 | 195+ |
| 0x25 | bits 3:0 | dp_iboost_level | u8 | 196+ |
| 0x25 | bits 7:4 | hdmi_iboost_level | u8 | 196+ |
| 0x25 | bits 10:8 | dp_max_link_rate | u8 | 216+ |
| 0x25 | bits 15:11 | dp_max_link_rate_reserved | u8 | 216+ |
| 0x27 | 1 | efp_index | u8 | 256+ |
| 0x28 | bits 11:0 | edp_data_rate_override | u32 | 263+ |
| 0x28 | bits 31:12 | edp_data_rate_override_reserved | u32 | 263+ |

#### bdb_general_definitions

struct, 5 bytes.

| Off | Size or bits | Field | Type | BDB |
|---|---|---|---|---|
| 0x00 | 1 | crt_ddc_gmbus_pin | u8 |  |
| 0x01 | bit 0 | dpms_non_acpi | u8 |  |
| 0x01 | bit 1 | skip_boot_crt_detect | u8 |  |
| 0x01 | bit 2 | dpms_aim | u8 |  |
| 0x01 | bits 7:3 | rsvd1 | u8 |  |
| 0x02 | 2 | boot_display | u8[2] |  |
| 0x04 | 1 | child_dev_size | u8 |  |
| 0x05 | 0 | devices | u8[] |  |

#### bdb_display_toggle

struct, 3 bytes.

| Off | Size or bits | Field | Type | BDB |
|---|---|---|---|---|
| 0x00 | 1 | feature_bits | u8 |  |
| 0x01 | 2 | num_entries | u16 |  |
| 0x03 | 0 | list | u16[] |  |

#### bdb_mode_support_list

struct, 2 bytes.

| Off | Size or bits | Field | Type | BDB |
|---|---|---|---|---|
| 0x00 | 0 | intel_mode_number | u8[0] |  |
| 0x00 | 2 | mode_list_length | u16 |  |

#### generic_mode_table

struct, 15 bytes.

| Off | Size or bits | Field | Type | BDB |
|---|---|---|---|---|
| 0x00 | 2 | x_res | u16 |  |
| 0x02 | 2 | y_res | u16 |  |
| 0x04 | 1 | color_depths | u8 |  |
| 0x05 | 3 | refresh_rate | u8[3] |  |
| 0x08 | 1 | reserved | u8 |  |
| 0x09 | 1 | text_cols | u8 |  |
| 0x0A | 1 | text_rows | u8 |  |
| 0x0B | 1 | font_height | u8 |  |
| 0x0C | 2 | page_size | u16 |  |
| 0x0E | 1 | misc | u8 |  |

#### generic_mode_timings

struct, 28 bytes.

| Off | Size or bits | Field | Type | BDB |
|---|---|---|---|---|
| 0x00 | 4 | dotclock_khz | u32 |  |
| 0x04 | 2 | hdisplay | u16 |  |
| 0x06 | 2 | htotal | u16 |  |
| 0x08 | 2 | hblank_start | u16 |  |
| 0x0A | 2 | hblank_end | u16 |  |
| 0x0C | 2 | hsync_start | u16 |  |
| 0x0E | 2 | hsync_end | u16 |  |
| 0x10 | 2 | vdisplay | u16 |  |
| 0x12 | 2 | vtotal | u16 |  |
| 0x14 | 2 | vblank_start | u16 |  |
| 0x16 | 2 | vblank_end | u16 |  |
| 0x18 | 2 | vsync_start | u16 |  |
| 0x1A | 2 | vsync_end | u16 |  |

#### generic_mode_timings_alm

struct, 34 bytes.

| Off | Size or bits | Field | Type | BDB |
|---|---|---|---|---|
| 0x00 | 28 | timings | generic_mode_timings |  |
| 0x1C | 1 | wm_8bpp | u8 |  |
| 0x1D | 1 | burst_8bpp | u8 |  |
| 0x1E | 1 | wm_16bpp | u8 |  |
| 0x1F | 1 | burst_16bpp | u8 |  |
| 0x20 | 1 | wm_32bpp | u8 |  |
| 0x21 | 1 | burst_32bpp | u8 |  |

#### bdb_generic_mode_table_alm

struct, 117 bytes.

| Off | Size or bits | Field | Type | BDB |
|---|---|---|---|---|
| 0x00 | 15 | table | generic_mode_table |  |
| 0x0F | 102 | timings | generic_mode_timings_alm[3] |  |

#### bdb_generic_mode_table_mgm

struct, 101 bytes.

| Off | Size or bits | Field | Type | BDB |
|---|---|---|---|---|
| 0x00 | 2 | mode_flag | u16 |  |
| 0x02 | 15 | table | generic_mode_table |  |
| 0x11 | 84 | timings | generic_mode_timings[3] |  |

#### bdb_reg_table

struct, 3 bytes.

| Off | Size or bits | Field | Type | BDB |
|---|---|---|---|---|
| 0x00 | 2 | table_id | u16 |  |
| 0x02 | 1 | data_access_size | u8 |  |

#### dot_clock_override_entry_gen2

struct, 8 bytes.

| Off | Size or bits | Field | Type | BDB |
|---|---|---|---|---|
| 0x00 | 4 | dotclock | u32 |  |
| 0x04 | 1 | n | u8 |  |
| 0x05 | 1 | m1 | u8 |  |
| 0x06 | 1 | m2 | u8 |  |
| 0x07 | bits 4:0 | p1 | u8 |  |
| 0x07 | bit 5 | p1_div_by_2 | u8 |  |
| 0x07 | bit 6 | reserved | u8 |  |
| 0x07 | bit 7 | p2_div_by_4 | u8 |  |

#### bdb_dot_clock_override_alm

struct, 0 bytes.

| Off | Size or bits | Field | Type | BDB |
|---|---|---|---|---|
| 0x00 | 0 | t | dot_clock_override_entry_gen2[0] |  |

#### psr_table

struct, 6 bytes.

| Off | Size or bits | Field | Type | BDB |
|---|---|---|---|---|
| 0x00 | bit 0 | full_link | u8 | 165+ |
| 0x00 | bit 1 | require_aux_to_wakeup | u8 | 165+ |
| 0x00 | bits 7:2 | feature_bits_rsvd | u8 |  |
| 0x00 | bits 11:8 | idle_frames | u8 | 165+ |
| 0x00 | bits 14:12 | lines_to_wait | u8 | 165+ |
| 0x00 | bit 15 | wait_times_rsvd | u8 |  |
| 0x02 | 2 | tp1_wakeup_time | u16 | 165+ |
| 0x04 | 2 | tp2_tp3_wakeup_time | u16 | 165+ |

#### bdb_psr

struct, 100 bytes.

| Off | Size or bits | Field | Type | BDB |
|---|---|---|---|---|
| 0x00 | 96 | psr_table | psr_table[16] |  |
| 0x60 | 4 | psr2_tp2_tp3_wakeup_time | u32 | 226+ |

#### mode_removal_table

struct, 10 bytes.

| Off | Size or bits | Field | Type | BDB |
|---|---|---|---|---|
| 0x00 | 2 | x_res | u16 |  |
| 0x02 | 2 | y_res | u16 |  |
| 0x04 | 1 | bpp | u8 |  |
| 0x05 | 2 | refresh_rate | u16 |  |
| 0x07 | 1 | removal_flags | u8 |  |
| 0x08 | 2 | panel_flags | u16 |  |

#### bdb_mode_removal

struct, 1 bytes.

| Off | Size or bits | Field | Type | BDB |
|---|---|---|---|---|
| 0x00 | 1 | row_size | u8 |  |
| 0x01 | 0 | modes | mode_removal_table[] |  |

#### bdb_driver_features

struct, 19 bytes.

| Off | Size or bits | Field | Type | BDB |
|---|---|---|---|---|
| 0x00 | bit 0 | boot_dev_algorithm | u8 |  |
| 0x00 | bit 1 | allow_display_switch_dvd | u8 |  |
| 0x00 | bit 2 | allow_display_switch_dos | u8 |  |
| 0x00 | bit 3 | hotplug_dvo | u8 |  |
| 0x00 | bit 4 | dual_view_zoom | u8 |  |
| 0x00 | bit 5 | int15h_hook | u8 |  |
| 0x00 | bit 6 | sprite_in_clone | u8 |  |
| 0x00 | bit 7 | primary_lfp_id | u8 |  |
| 0x01 | 2 | boot_mode_x | u16 |  |
| 0x03 | 2 | boot_mode_y | u16 |  |
| 0x05 | 1 | boot_mode_bpp | u8 |  |
| 0x06 | 1 | boot_mode_refresh | u8 |  |
| 0x07 | bit 0 | enable_lfp_primary | u16 |  |
| 0x07 | bit 1 | selective_mode_pruning | u16 |  |
| 0x07 | bit 2 | dual_frequency | u16 |  |
| 0x07 | bit 3 | render_clock_freq | u16 |  |
| 0x07 | bit 4 | nt_clone_support | u16 |  |
| 0x07 | bit 5 | power_scheme_ui | u16 |  |
| 0x07 | bit 6 | sprite_display_assign | u16 |  |
| 0x07 | bit 7 | cui_aspect_scaling | u16 |  |
| 0x07 | bit 8 | preserve_aspect_ratio | u16 |  |
| 0x07 | bit 9 | sdvo_device_power_down | u16 |  |
| 0x07 | bit 10 | crt_hotplug | u16 |  |
| 0x07 | bits 12:11 | lvds_config | u16 |  |
| 0x07 | bit 13 | tv_hotplug | u16 |  |
| 0x07 | bits 15:14 | hdmi_config | u16 |  |
| 0x07 | bit 16 | static_display | u8 | 163+ |
| 0x07 | bit 17 | embedded_platform | u8 | 163+ |
| 0x07 | bit 18 | display_subsystem_enable | u8 | 163+ |
| 0x07 | bits 23:19 | reserved0 | u8 |  |
| 0x0A | 2 | legacy_crt_max_x | u16 |  |
| 0x0C | 2 | legacy_crt_max_y | u16 |  |
| 0x0E | 1 | legacy_crt_max_refresh | u8 |  |
| 0x0F | bit 0 | hdmi_termination | u8 |  |
| 0x0F | bit 1 | cea861d_hdmi_support | u8 |  |
| 0x0F | bit 2 | self_refresh_enable | u8 |  |
| 0x0F | bits 7:3 | reserved1 | u8 |  |
| 0x10 | 1 | custom_vbt_version | u8 | 155+ |
| 0x11 | bit 0 | rmpm_enabled | u16 | 159+ |
| 0x11 | bit 1 | s2ddt_enabled | u16 | 159+ |
| 0x11 | bit 2 | dpst_enabled | u16 | 159-227 |
| 0x11 | bit 3 | bltclt_enabled | u16 | 159+ |
| 0x11 | bit 4 | adb_enabled | u16 | 159-227 |
| 0x11 | bit 5 | drrs_enabled | u16 | 159-227 |
| 0x11 | bit 6 | grs_enabled | u16 | 159+ |
| 0x11 | bit 7 | gpmt_enabled | u16 | 159+ |
| 0x11 | bit 8 | tbt_enabled | u16 | 159+ |
| 0x11 | bit 9 | psr_enabled | u16 | 165-227 |
| 0x11 | bit 10 | ips_enabled | u16 | 165+ |
| 0x11 | bit 11 | dfps_enabled | u16 | 165+ |
| 0x11 | bit 12 | dmrrs_enabled | u16 | 174-227 |
| 0x11 | bit 13 | adt_enabled | u16 |  |
| 0x11 | bit 14 | hpd_wake | u16 | 201-240 |
| 0x11 | bit 15 | pc_feature_valid | u16 | 159+ |

#### bdb_driver_persistence

struct, 3 bytes.

| Off | Size or bits | Field | Type | BDB |
|---|---|---|---|---|
| 0x00 | bit 0 | hotkey_persistent_algorithm | u16 |  |
| 0x00 | bit 1 | lid_switch_persistent_algorithm | u16 |  |
| 0x00 | bit 2 | power_management_persistent_algorithm | u16 |  |
| 0x00 | bit 3 | hotkey_persistent_on_mds_twin | u16 |  |
| 0x00 | bit 4 | hotkey_persistent_on_refresh_rate | u16 |  |
| 0x00 | bit 5 | hotkey_persistent_on_restore_pipe | u16 |  |
| 0x00 | bit 6 | hotkey_persistent_on_mode | u16 |  |
| 0x00 | bit 7 | edid_persistent_on_mode | u16 |  |
| 0x00 | bit 8 | dvo_hotplug_persistent_on_mode | u16 |  |
| 0x00 | bit 9 | docking_persistent_algorithm | u16 |  |
| 0x00 | bits 15:10 | rsvd | u16 |  |
| 0x02 | 1 | persistent_max_config | u8 |  |

#### dot_clock_override_entry_gen3

struct, 9 bytes.

| Off | Size or bits | Field | Type | BDB |
|---|---|---|---|---|
| 0x00 | 4 | dotclock | u32 |  |
| 0x04 | 1 | n | u8 |  |
| 0x05 | 1 | m1 | u8 |  |
| 0x06 | 1 | m2 | u8 |  |
| 0x07 | 1 | p1 | u8 |  |
| 0x08 | 1 | p2 | u8 |  |

#### bdb_dot_clock_override

struct, 2 bytes.

| Off | Size or bits | Field | Type | BDB |
|---|---|---|---|---|
| 0x00 | 1 | row_size | u8 |  |
| 0x01 | 1 | num_rows | u8 |  |
| 0x02 | 0 | table | dot_clock_override_entry_gen3[] |  |

#### toggle_list_entry_old

struct, 3 bytes.

| Off | Size or bits | Field | Type | BDB |
|---|---|---|---|---|
| 0x00 | 1 | display_select_pipe_a | u8 |  |
| 0x01 | 1 | display_select_pipe_b | u8 |  |
| 0x02 | 1 | caps | u8 |  |

#### toggle_list_table_old

struct, 3 bytes.

| Off | Size or bits | Field | Type | BDB |
|---|---|---|---|---|
| 0x00 | 2 | num_entries | u16 |  |
| 0x02 | 1 | entry_size | u8 |  |
| 0x03 | 0 | list | toggle_list_entry_old[] |  |

#### bdb_display_select_old

struct, 12 bytes.

| Off | Size or bits | Field | Type | BDB |
|---|---|---|---|---|
| 0x00 | 12 | tables | toggle_list_table_old[4] |  |

#### bdb_sv_test_functions

struct, 8 bytes.

| Off | Size or bits | Field | Type | BDB |
|---|---|---|---|---|
| 0x00 | 8 | sv_bits | u8[8] |  |

#### bdb_driver_rotation

struct, 12 bytes.

| Off | Size or bits | Field | Type | BDB |
|---|---|---|---|---|
| 0x00 | 1 | rotation_enable | u8 |  |
| 0x01 | 1 | rotation_flags_1 | u8 |  |
| 0x02 | 2 | rotation_flags_2 | u16 |  |
| 0x04 | 4 | rotation_flags_3 | u32 |  |
| 0x08 | 4 | rotation_flags_4 | u32 |  |

#### display_remove_entry_old

struct, 2 bytes.

| Off | Size or bits | Field | Type | BDB |
|---|---|---|---|---|
| 0x00 | 1 | display_select_pipe_a | u8 |  |
| 0x01 | 1 | display_select_pipe_b | u8 |  |

#### bdb_display_remove_old

struct, 2 bytes.

| Off | Size or bits | Field | Type | BDB |
|---|---|---|---|---|
| 0x00 | 1 | num_entries | u8 |  |
| 0x01 | 1 | entry_size | u8 |  |
| 0x02 | 0 | table | display_remove_entry_old[] |  |

#### oem_mode

struct, 28 bytes.

| Off | Size or bits | Field | Type | BDB |
|---|---|---|---|---|
| 0x00 | bit 0 | enable_in_vbios | u8 |  |
| 0x00 | bit 1 | enable_in_os | u8 |  |
| 0x00 | bit 2 | enable_in_gop | u8 | 207+ |
| 0x00 | bits 7:3 | reserved | u8 |  |
| 0x01 | 1 | display_flags | u8 |  |
| 0x02 | 2 | x_res | u16 |  |
| 0x04 | 2 | y_res | u16 |  |
| 0x06 | 1 | color_depth | u8 |  |
| 0x07 | 1 | refresh_rate | u8 |  |
| 0x08 | 18 | dtd | bdb_edid_dtd |  |
| 0x1A | 2 | display_flags_2 | u16 | 217+ |

#### bdb_oem_custom

struct, 2 bytes.

| Off | Size or bits | Field | Type | BDB |
|---|---|---|---|---|
| 0x00 | 1 | num_entries | u8 |  |
| 0x01 | 1 | entry_size | u8 |  |
| 0x02 | 0 | modes | oem_mode[] |  |

#### efp_entry

struct, 4 bytes.

| Off | Size or bits | Field | Type | BDB |
|---|---|---|---|---|
| 0x00 | 2 | mfg_name | u16 |  |
| 0x02 | 2 | product_code | u16 |  |

#### bdb_efp_list

struct, 2 bytes.

| Off | Size or bits | Field | Type | BDB |
|---|---|---|---|---|
| 0x00 | 1 | num_entries | u8 |  |
| 0x01 | 1 | entry_size | u8 |  |
| 0x02 | 0 | efp | efp_entry[] |  |

#### bdb_sdvo_lvds_options

struct, 22 bytes.

| Off | Size or bits | Field | Type | BDB |
|---|---|---|---|---|
| 0x00 | 1 | panel_backlight | u8 |  |
| 0x01 | 1 | h40_set_panel_type | u8 |  |
| 0x02 | 1 | panel_type | u8 |  |
| 0x03 | 1 | ssc_clk_freq | u8 |  |
| 0x04 | 2 | als_low_trip | u16 |  |
| 0x06 | 2 | als_high_trip | u16 |  |
| 0x08 | 1 | sclalarcoeff_tab_row_num | u8 |  |
| 0x09 | 1 | sclalarcoeff_tab_row_size | u8 |  |
| 0x0A | 8 | coefficient | u8[8] |  |
| 0x12 | 1 | panel_misc_bits_1 | u8 |  |
| 0x13 | 1 | panel_misc_bits_2 | u8 |  |
| 0x14 | 1 | panel_misc_bits_3 | u8 |  |
| 0x15 | 1 | panel_misc_bits_4 | u8 |  |

#### bdb_sdvo_lvds_dtd

struct, 72 bytes.

| Off | Size or bits | Field | Type | BDB |
|---|---|---|---|---|
| 0x00 | 72 | dtd | bdb_edid_dtd[4] |  |

#### bdb_sdvo_lvds_pnp_id

struct, 40 bytes.

| Off | Size or bits | Field | Type | BDB |
|---|---|---|---|---|
| 0x00 | 40 | pnp_id | bdb_edid_pnp_id[4] |  |

#### sdvo_lvds_pps

struct, 10 bytes.

| Off | Size or bits | Field | Type | BDB |
|---|---|---|---|---|
| 0x00 | 2 | t0 | u16 |  |
| 0x02 | 2 | t1 | u16 |  |
| 0x04 | 2 | t2 | u16 |  |
| 0x06 | 2 | t3 | u16 |  |
| 0x08 | 2 | t4 | u16 |  |

#### bdb_sdvo_lvds_pps

struct, 40 bytes.

| Off | Size or bits | Field | Type | BDB |
|---|---|---|---|---|
| 0x00 | 40 | pps | sdvo_lvds_pps[4] |  |

#### bdb_tv_options

struct, 2 bytes.

| Off | Size or bits | Field | Type | BDB |
|---|---|---|---|---|
| 0x00 | bits 1:0 | underscan_overscan_hdtv_component | u16 |  |
| 0x00 | bits 11:2 | rsvd1 | u16 |  |
| 0x00 | bits 13:12 | underscan_overscan_hdtv_dvi | u16 |  |
| 0x00 | bit 14 | add_modes_to_avoid_overscan_issue | u16 |  |
| 0x00 | bit 15 | d_connector_support | u16 |  |

#### edp_power_seq

struct, 10 bytes.

| Off | Size or bits | Field | Type | BDB |
|---|---|---|---|---|
| 0x00 | 2 | t1_t3 | u16 |  |
| 0x02 | 2 | t8 | u16 |  |
| 0x04 | 2 | t9 | u16 |  |
| 0x06 | 2 | t10 | u16 |  |
| 0x08 | 2 | t11_t12 | u16 |  |

#### edp_fast_link_params

struct, 2 bytes.

| Off | Size or bits | Field | Type | BDB |
|---|---|---|---|---|
| 0x00 | bits 3:0 | rate | u8 |  |
| 0x00 | bits 7:4 | lanes | u8 |  |
| 0x00 | bits 11:8 | preemphasis | u8 |  |
| 0x00 | bits 15:12 | vswing | u8 |  |

#### edp_pwm_delays

struct, 4 bytes.

| Off | Size or bits | Field | Type | BDB |
|---|---|---|---|---|
| 0x00 | 2 | pwm_on_to_backlight_enable | u16 |  |
| 0x02 | 2 | backlight_disable_to_pwm_off | u16 |  |

#### edp_full_link_params

struct, 1 bytes.

| Off | Size or bits | Field | Type | BDB |
|---|---|---|---|---|
| 0x00 | bits 3:0 | preemphasis | u8 |  |
| 0x00 | bits 7:4 | vswing | u8 |  |

#### edp_apical_params

struct, 28 bytes.

| Off | Size or bits | Field | Type | BDB |
|---|---|---|---|---|
| 0x00 | 4 | panel_oui | u32 |  |
| 0x04 | 4 | dpcd_base_address | u32 |  |
| 0x08 | 4 | dpcd_idridix_control_0 | u32 |  |
| 0x0C | 4 | dpcd_option_select | u32 |  |
| 0x10 | 4 | dpcd_backlight | u32 |  |
| 0x14 | 4 | ambient_light | u32 |  |
| 0x18 | 4 | backlight_scale | u32 |  |

#### bdb_edp

struct, 850 bytes.

| Off | Size or bits | Field | Type | BDB |
|---|---|---|---|---|
| 0x00 | 160 | power_seqs | edp_power_seq[16] |  |
| 0xA0 | 4 | color_depth | u32 |  |
| 0xA4 | 32 | fast_link_params | edp_fast_link_params[16] |  |
| 0xC4 | 4 | sdrrs_msa_timing_delay | u32 |  |
| 0xC8 | 2 | edp_s3d_feature | u16 | 162+ |
| 0xCA | 2 | edp_t3_optimization | u16 | 165+ |
| 0xCC | 8 | edp_vswing_preemph | u64 | 173+ |
| 0xD4 | 2 | fast_link_training | u16 | 182+ |
| 0xD6 | 2 | dpcd_600h_write_required | u16 | 185+ |
| 0xD8 | 64 | pwm_delays | edp_pwm_delays[16] | 186+ |
| 0x118 | 2 | full_link_params_provided | u16 | 199+ |
| 0x11A | 16 | full_link_params | edp_full_link_params[16] | 199+ |
| 0x12A | 2 | apical_enable | u16 | 203+ |
| 0x12C | 448 | apical_params | edp_apical_params[16] | 203+ |
| 0x2EC | 32 | edp_fast_link_training_rate | u16[16] | 224+ |
| 0x30C | 32 | edp_max_port_link_rate | u16[16] | 244+ |
| 0x32C | 2 | edp_dsc_disable | u16 | 251+ |
| 0x32E | 2 | t6_delay_support | u16 | 260+ |
| 0x330 | 32 | link_idle_time | u16[16] | 260+ |
| 0x350 | 2 | pipe_joiner_enable | u16 | 261+ |

#### bdb_efp_dtd

struct, 54 bytes.

| Off | Size or bits | Field | Type | BDB |
|---|---|---|---|---|
| 0x00 | 54 | dtd | bdb_edid_dtd[3] |  |

#### toggle_list_entry_ivb

struct, 1 bytes.

| Off | Size or bits | Field | Type | BDB |
|---|---|---|---|---|
| 0x00 | 1 | display_select | u8 |  |

#### toggle_list_table_ivb

struct, 3 bytes.

| Off | Size or bits | Field | Type | BDB |
|---|---|---|---|---|
| 0x00 | 2 | num_entries | u16 |  |
| 0x02 | 1 | entry_size | u8 |  |
| 0x03 | 0 | list | toggle_list_entry_ivb[] |  |

#### bdb_display_select_ivb

struct, 12 bytes.

| Off | Size or bits | Field | Type | BDB |
|---|---|---|---|---|
| 0x00 | 12 | tables | toggle_list_table_ivb[4] |  |

#### display_remove_entry_ivb

struct, 1 bytes.

| Off | Size or bits | Field | Type | BDB |
|---|---|---|---|---|
| 0x00 | 1 | display_select | u8 |  |

#### bdb_display_remove_ivb

struct, 2 bytes.

| Off | Size or bits | Field | Type | BDB |
|---|---|---|---|---|
| 0x00 | 1 | num_entries | u8 |  |
| 0x01 | 1 | entry_size | u8 |  |
| 0x02 | 0 | table | display_remove_entry_ivb[] |  |

#### toggle_list_entry_hsw

struct, 2 bytes.

| Off | Size or bits | Field | Type | BDB |
|---|---|---|---|---|
| 0x00 | 2 | display_select | u16 |  |

#### toggle_list_table_hsw

struct, 3 bytes.

| Off | Size or bits | Field | Type | BDB |
|---|---|---|---|---|
| 0x00 | 2 | num_entries | u16 |  |
| 0x02 | 1 | entry_size | u8 |  |
| 0x03 | 0 | list | toggle_list_entry_hsw[] |  |

#### bdb_display_select_hsw

struct, 12 bytes.

| Off | Size or bits | Field | Type | BDB |
|---|---|---|---|---|
| 0x00 | 12 | tables | toggle_list_table_hsw[4] |  |

#### display_remove_entry_hsw

struct, 2 bytes.

| Off | Size or bits | Field | Type | BDB |
|---|---|---|---|---|
| 0x00 | 2 | display_select | u16 |  |

#### bdb_display_remove_hsw

struct, 2 bytes.

| Off | Size or bits | Field | Type | BDB |
|---|---|---|---|---|
| 0x00 | 1 | num_entries | u8 |  |
| 0x01 | 1 | entry_size | u8 |  |
| 0x02 | 0 | table | display_remove_entry_hsw[] |  |

#### bdb_lfp_options

struct, 34 bytes.

| Off | Size or bits | Field | Type | BDB |
|---|---|---|---|---|
| 0x00 | 1 | panel_type | u8 |  |
| 0x01 | 1 | panel_type2 | u8 | 212+ |
| 0x02 | bits 1:0 | pfit_mode | u8 |  |
| 0x02 | bit 2 | pfit_text_mode_enhanced | u8 |  |
| 0x02 | bit 3 | pfit_gfx_mode_enhanced | u8 |  |
| 0x02 | bit 4 | pfit_ratio_auto | u8 |  |
| 0x02 | bit 5 | pixel_dither | u8 |  |
| 0x02 | bit 6 | lvds_edid | u8 |  |
| 0x02 | bit 7 | rsvd2 | u8 |  |
| 0x03 | 1 | rsvd4 | u8 |  |
| 0x04 | 4 | lvds_panel_channel_bits | u32 |  |
| 0x08 | 2 | ssc_bits | u16 |  |
| 0x0A | 2 | ssc_freq | u16 |  |
| 0x0C | 2 | ssc_ddt | u16 |  |
| 0x0E | 2 | panel_color_depth | u16 |  |
| 0x10 | 4 | dps_panel_type_bits | u32 |  |
| 0x14 | 4 | blt_control_type_bits | u32 |  |
| 0x18 | 2 | lcdvcc_s0_enable | u16 | 200+ |
| 0x1A | 4 | rotation | u32 | 228+ |
| 0x1E | 4 | position | u32 | 240+ |

#### lfp_data_ptr_table

struct, 3 bytes.

| Off | Size or bits | Field | Type | BDB |
|---|---|---|---|---|
| 0x00 | 2 | offset | u16 |  |
| 0x02 | 1 | table_size | u8 |  |

#### lfp_data_ptr

struct, 9 bytes.

| Off | Size or bits | Field | Type | BDB |
|---|---|---|---|---|
| 0x00 | 3 | fp_timing | lfp_data_ptr_table |  |
| 0x03 | 3 | dvo_timing | lfp_data_ptr_table |  |
| 0x06 | 3 | panel_pnp_id | lfp_data_ptr_table |  |

#### bdb_lfp_data_ptrs

struct, 148 bytes.

| Off | Size or bits | Field | Type | BDB |
|---|---|---|---|---|
| 0x00 | 1 | num_entries | u8 |  |
| 0x01 | 144 | ptr | lfp_data_ptr[16] |  |
| 0x91 | 3 | panel_name | lfp_data_ptr_table |  |

#### fp_timing

struct, 46 bytes.

| Off | Size or bits | Field | Type | BDB |
|---|---|---|---|---|
| 0x00 | 2 | x_res | u16 |  |
| 0x02 | 2 | y_res | u16 |  |
| 0x04 | 4 | lvds_reg | u32 |  |
| 0x08 | 4 | lvds_reg_val | u32 |  |
| 0x0C | 4 | pp_on_reg | u32 |  |
| 0x10 | 4 | pp_on_reg_val | u32 |  |
| 0x14 | 4 | pp_off_reg | u32 |  |
| 0x18 | 4 | pp_off_reg_val | u32 |  |
| 0x1C | 4 | pp_cycle_reg | u32 |  |
| 0x20 | 4 | pp_cycle_reg_val | u32 |  |
| 0x24 | 4 | pfit_reg | u32 |  |
| 0x28 | 4 | pfit_reg_val | u32 |  |
| 0x2C | 2 | terminator | u16 |  |

#### lfp_data_entry

struct, 74 bytes.

| Off | Size or bits | Field | Type | BDB |
|---|---|---|---|---|
| 0x00 | 46 | fp_timing | fp_timing |  |
| 0x2E | 18 | dvo_timing | bdb_edid_dtd |  |
| 0x40 | 10 | pnp_id | bdb_edid_pnp_id |  |

#### bdb_lfp_data

struct, 1184 bytes.

| Off | Size or bits | Field | Type | BDB |
|---|---|---|---|---|
| 0x00 | 1184 | data | lfp_data_entry[16] |  |

#### lfp_black_border

struct, 4 bytes.

| Off | Size or bits | Field | Type | BDB |
|---|---|---|---|---|
| 0x00 | 1 | top | u8 | 227+ |
| 0x01 | 1 | bottom | u8 | 227+ |
| 0x02 | 1 | left | u8 | 238+ |
| 0x03 | 1 | right | u8 | 238+ |

#### bdb_lfp_data_tail

struct, 310 bytes.

| Off | Size or bits | Field | Type | BDB |
|---|---|---|---|---|
| 0x00 | 208 | panel_name | bdb_edid_product_name[16] |  |
| 0xD0 | 2 | scaling_enable | u16 | 187+ |
| 0xD2 | 16 | seamless_drrs_min_refresh_rate | u8[16] | 188+ |
| 0xE2 | 16 | pixel_overlap_count | u8[16] | 208+ |
| 0xF2 | 64 | black_border | lfp_black_border[16] | 227+ |
| 0x132 | 2 | dual_lfp_port_sync_enable | u16 | 231+ |
| 0x134 | 2 | gpu_dithering_for_banding_artifacts | u16 | 245+ |

#### lfp_backlight_data_entry

struct, 6 bytes.

| Off | Size or bits | Field | Type | BDB |
|---|---|---|---|---|
| 0x00 | bits 1:0 | type | u8 |  |
| 0x00 | bit 2 | active_low_pwm | u8 |  |
| 0x00 | bits 5:3 | i2c_pin | u8 |  |
| 0x00 | bits 7:6 | i2c_speed | u8 |  |
| 0x01 | 2 | pwm_freq_hz | u16 |  |
| 0x03 | 1 | min_brightness | u8 |  |
| 0x04 | 1 | i2c_address | u8 |  |
| 0x05 | 1 | i2c_command | u8 |  |

#### lfp_backlight_control_method

struct, 1 bytes.

| Off | Size or bits | Field | Type | BDB |
|---|---|---|---|---|
| 0x00 | bits 3:0 | type | u8 |  |
| 0x00 | bits 7:4 | controller | u8 |  |

#### lfp_brightness_level

struct, 4 bytes.

| Off | Size or bits | Field | Type | BDB |
|---|---|---|---|---|
| 0x00 | 2 | level | u16 |  |
| 0x02 | 2 | reserved | u16 |  |

#### bdb_lfp_backlight

struct, 305 bytes.

| Off | Size or bits | Field | Type | BDB |
|---|---|---|---|---|
| 0x00 | 1 | entry_size | u8 |  |
| 0x01 | 96 | data | lfp_backlight_data_entry[16] |  |
| 0x61 | 16 | level | u8[16] | 162-233 |
| 0x71 | 16 | backlight_control | lfp_backlight_control_method[16] | 191+ |
| 0x81 | 64 | brightness_level | lfp_brightness_level[16] | 234+ |
| 0xC1 | 64 | brightness_min_level | lfp_brightness_level[16] | 234+ |
| 0x101 | 16 | brightness_precision_bits | u8[16] | 236+ |
| 0x111 | 32 | hdr_dpcd_refresh_timeout | u16[16] | 239+ |

#### lfp_power_features

struct, 1 bytes.

| Off | Size or bits | Field | Type | BDB |
|---|---|---|---|---|
| 0x00 | bit 0 | dpst_support | u8 |  |
| 0x00 | bits 3:1 | power_conservation_pref | u8 |  |
| 0x00 | bit 4 | reserved2 | u8 |  |
| 0x00 | bit 5 | lace_enabled_status | u8 | 210+ |
| 0x00 | bit 6 | lace_support | u8 | 210+ |
| 0x00 | bit 7 | als_enable | u8 |  |

#### als_data_entry

struct, 4 bytes.

| Off | Size or bits | Field | Type | BDB |
|---|---|---|---|---|
| 0x00 | 2 | backlight_adjust | u16 |  |
| 0x02 | 2 | lux | u16 |  |

#### aggressiveness_profile_entry

struct, 1 bytes.

| Off | Size or bits | Field | Type | BDB |
|---|---|---|---|---|
| 0x00 | bits 3:0 | dpst_aggressiveness | u8 |  |
| 0x00 | bits 7:4 | lace_aggressiveness | u8 |  |

#### aggressiveness_profile2_entry

struct, 1 bytes.

| Off | Size or bits | Field | Type | BDB |
|---|---|---|---|---|
| 0x00 | bits 3:0 | opst_aggressiveness | u8 |  |
| 0x00 | bits 7:4 | elp_aggressiveness | u8 |  |

#### aggressiveness_profile3_entry

struct, 1 bytes.

| Off | Size or bits | Field | Type | BDB |
|---|---|---|---|---|
| 0x00 | bits 3:0 | apd_aggressiveness | u8 |  |
| 0x00 | bits 7:4 | pixoptix_aggressiveness | u8 |  |

#### aggressiveness_profile4_entry

struct, 1 bytes.

| Off | Size or bits | Field | Type | BDB |
|---|---|---|---|---|
| 0x00 | bits 3:0 | xpst_aggressiveness | u8 |  |
| 0x00 | bits 7:4 | tcon_aggressiveness | u8 |  |

#### panel_identification

struct, 1 bytes.

| Off | Size or bits | Field | Type | BDB |
|---|---|---|---|---|
| 0x00 | bits 3:0 | panel_technology | u8 |  |
| 0x00 | bits 7:4 | reserved | u8 |  |

#### bdb_lfp_power

struct, 136 bytes.

| Off | Size or bits | Field | Type | BDB |
|---|---|---|---|---|
| 0x00 | 1 | features | lfp_power_features |  |
| 0x01 | 20 | als | als_data_entry[5] |  |
| 0x15 | bits 2:0 | lace_aggressiveness_profile | u8 | 210-227 |
| 0x15 | bits 7:3 | reserved1 | u8 |  |
| 0x16 | 2 | dpst | u16 | 228-256 |
| 0x18 | 2 | psr | u16 | 228+ |
| 0x1A | 2 | drrs | u16 | 228+ |
| 0x1C | 2 | lace_support | u16 | 228+ |
| 0x1E | 2 | adt | u16 | 228+ |
| 0x20 | 2 | dmrrs | u16 | 228+ |
| 0x22 | 2 | adb | u16 | 228+ |
| 0x24 | 2 | lace_enabled_status | u16 | 228+ |
| 0x26 | 16 | aggressiveness | aggressiveness_profile_entry[16] |  |
| 0x36 | 2 | hobl | u16 | 232+ |
| 0x38 | 2 | vrr_feature_enabled | u16 | 233+ |
| 0x3A | 2 | elp | u16 | 247-256 |
| 0x3C | 2 | opst | u16 | 247-256 |
| 0x3E | 16 | aggressiveness2 | aggressiveness_profile2_entry[16] | 247-256 |
| 0x4E | 2 | apd | u16 | 253-256 |
| 0x50 | 2 | pixoptix | u16 | 253-256 |
| 0x52 | 16 | aggressiveness3 | aggressiveness_profile3_entry[16] | 253-256 |
| 0x62 | 16 | panel_identification | panel_identification[16] | 257+ |
| 0x72 | 2 | xpst_support | u16 | 257+ |
| 0x74 | 2 | tcon_based_backlight_optimization | u16 | 257+ |
| 0x76 | 16 | aggressiveness4 | aggressiveness_profile4_entry[16] | 257+ |
| 0x86 | 2 | tcon_backlight_xpst_coexistence | u16 | 257+ |

#### edp_bfi

struct, 2 bytes.

| Off | Size or bits | Field | Type | BDB |
|---|---|---|---|---|
| 0x00 | bit 0 | enable_bfi_in_driver | u8 |  |
| 0x00 | bit 1 | enable_brightness_control_in_cui | u8 |  |
| 0x00 | bits 7:2 | reserved | u8 |  |
| 0x01 | 1 | brightness_percentage_when_bfi_disabled | u8 |  |

#### bdb_edp_bfi

struct, 33 bytes.

| Off | Size or bits | Field | Type | BDB |
|---|---|---|---|---|
| 0x00 | 1 | bfi_structure_size | u8 |  |
| 0x01 | 32 | bfi | edp_bfi[16] |  |

#### chromaticity

struct, 11 bytes.

| Off | Size or bits | Field | Type | BDB |
|---|---|---|---|---|
| 0x00 | bit 0 | chromaticity_enable | u8 |  |
| 0x00 | bit 1 | chromaticity_from_edid_base_block | u8 |  |
| 0x00 | bits 7:2 | rsvd | u8 |  |
| 0x00 | bits 9:8 | green_y_lo | u8 |  |
| 0x00 | bits 11:10 | green_x_lo | u8 |  |
| 0x00 | bits 13:12 | red_y_lo | u8 |  |
| 0x00 | bits 15:14 | red_x_lo | u8 |  |
| 0x00 | bits 17:16 | white_y_lo | u8 |  |
| 0x00 | bits 19:18 | white_x_lo | u8 |  |
| 0x00 | bits 21:20 | blue_y_lo | u8 |  |
| 0x00 | bits 23:22 | blue_x_lo | u8 |  |
| 0x03 | 1 | red_x_hi | u8 |  |
| 0x04 | 1 | red_y_hi | u8 |  |
| 0x05 | 1 | green_x_hi | u8 |  |
| 0x06 | 1 | green_y_hi | u8 |  |
| 0x07 | 1 | blue_x_hi | u8 |  |
| 0x08 | 1 | blue_y_hi | u8 |  |
| 0x09 | 1 | white_x_hi | u8 |  |
| 0x0A | 1 | white_y_hi | u8 |  |

#### luminance_and_gamma

struct, 8 bytes.

| Off | Size or bits | Field | Type | BDB |
|---|---|---|---|---|
| 0x00 | bit 0 | luminance_enable | u8 | 211+ |
| 0x00 | bit 1 | gamma_enable | u8 | 211+ |
| 0x00 | bits 7:2 | rsvd | u8 |  |
| 0x01 | 2 | min_luminance | u16 | 211+ |
| 0x03 | 2 | max_luminance | u16 | 211+ |
| 0x05 | 2 | one_percent_max_luminance | u16 | 211+ |
| 0x07 | 1 | gamma | u8 | 211+ |

#### bdb_chromaticity

struct, 304 bytes.

| Off | Size or bits | Field | Type | BDB |
|---|---|---|---|---|
| 0x00 | 176 | chromaticity | chromaticity[16] |  |
| 0xB0 | 128 | luminance_and_gamma | luminance_and_gamma[16] | 211+ |

#### mipi_data

struct, 44 bytes.

| Off | Size or bits | Field | Type | BDB |
|---|---|---|---|---|
| 0x00 | 2 | panel_identifier | u16 |  |
| 0x02 | 2 | bridge_revision | u16 |  |
| 0x04 | bit 0 | dithering | u32 |  |
| 0x04 | bit 1 | pixel_format_18bpp | u32 |  |
| 0x04 | bit 2 | reserved1 | u32 |  |
| 0x04 | bit 3 | dphy_params_valid | u32 |  |
| 0x04 | bits 31:4 | reserved2 | u32 |  |
| 0x08 | 2 | port_info | u16 |  |
| 0x0A | bits 1:0 | reserved3 | u16 |  |
| 0x0A | bits 3:2 | num_lanes | u16 |  |
| 0x0A | bits 15:4 | reserved4 | u16 |  |
| 0x0A | bits 17:16 | virtual_channel_num | u16 |  |
| 0x0A | bits 19:18 | video_transfer_mode | u16 |  |
| 0x0A | bits 31:20 | reserved5 | u16 |  |
| 0x0E | 4 | dsi_ddr_clock | u32 |  |
| 0x12 | 4 | renesas_bridge_ref_clock | u32 |  |
| 0x16 | 2 | power_conservation | u16 |  |
| 0x18 | bits 4:0 | prepare_count | u32 |  |
| 0x18 | bits 7:5 | reserved6 | u32 |  |
| 0x18 | bits 15:8 | clk_zero_count | u32 |  |
| 0x18 | bits 20:16 | trail_count | u32 |  |
| 0x18 | bits 23:21 | reserved7 | u32 |  |
| 0x18 | bits 29:24 | exit_zero_count | u32 |  |
| 0x18 | bits 31:30 | reserved8 | u32 |  |
| 0x1C | 4 | high_low_switch_count | u32 |  |
| 0x20 | 4 | lp_byte_clock | u32 |  |
| 0x24 | 4 | clock_lane_switch_time_counter | u32 |  |
| 0x28 | 4 | panel_color_depth | u32 |  |

#### bdb_mipi

struct, 704 bytes.

| Off | Size or bits | Field | Type | BDB |
|---|---|---|---|---|
| 0x00 | 704 | mipi | mipi_data[16] |  |

#### bdb_fixed_set_mode

struct, 9 bytes.

| Off | Size or bits | Field | Type | BDB |
|---|---|---|---|---|
| 0x00 | 1 | enable | u8 |  |
| 0x01 | 4 | x_res | u32 |  |
| 0x05 | 4 | y_res | u32 |  |

#### bdb_mipi_config

struct, 822 bytes.

| Off | Size or bits | Field | Type | BDB |
|---|---|---|---|---|
| 0x00 | 732 | config | mipi_config[MAX_MIPI_CONFIGURATIONS = 6] | 175+ |
| 0x2DC | 60 | pps | mipi_pps_data[MAX_MIPI_CONFIGURATIONS = 6] | 177+ |
| 0x318 | 24 | pwm_delays | edp_pwm_delays[MAX_MIPI_CONFIGURATIONS = 6] | 186+ |
| 0x330 | 6 | pmic_i2c_bus_number | u8[MAX_MIPI_CONFIGURATIONS = 6] | 190+ |

#### bdb_mipi_sequence

struct, 1 bytes.

| Off | Size or bits | Field | Type | BDB |
|---|---|---|---|---|
| 0x00 | 1 | version | u8 |  |
| 0x01 | 0 | data | u8[] |  |

#### bdb_rgb_palette

struct, 769 bytes.

| Off | Size or bits | Field | Type | BDB |
|---|---|---|---|---|
| 0x00 | 1 | is_enabled | u8 |  |
| 0x01 | 256 | red | u8[256] |  |
| 0x101 | 256 | blue | u8[256] |  |
| 0x201 | 256 | green | u8[256] |  |

#### dsc_compression_parameters_entry

struct, 13 bytes.

| Off | Size or bits | Field | Type | BDB |
|---|---|---|---|---|
| 0x00 | bits 3:0 | version_major | u8 |  |
| 0x00 | bits 7:4 | version_minor | u8 |  |
| 0x00 | bits 9:8 | rc_buffer_block_size | u8 |  |
| 0x00 | bits 15:10 | reserved1 | u8 |  |
| 0x02 | 1 | rc_buffer_size | u8 |  |
| 0x03 | 4 | slices_per_line | u32 |  |
| 0x07 | bits 3:0 | line_buffer_depth | u8 |  |
| 0x07 | bits 7:4 | reserved2 | u8 |  |
| 0x07 | bit 8 | block_prediction_enable | u8 |  |
| 0x07 | bits 15:9 | reserved3 | u8 |  |
| 0x09 | 1 | max_bpp | u8 |  |
| 0x0A | bit 0 | reserved4 | u8 |  |
| 0x0A | bit 1 | support_8bpc | u8 |  |
| 0x0A | bit 2 | support_10bpc | u8 |  |
| 0x0A | bit 3 | support_12bpc | u8 |  |
| 0x0A | bits 7:4 | reserved5 | u8 |  |
| 0x0B | 2 | slice_height | u16 |  |

#### bdb_compression_parameters

struct, 210 bytes.

| Off | Size or bits | Field | Type | BDB |
|---|---|---|---|---|
| 0x00 | 2 | entry_size | u16 |  |
| 0x02 | 208 | data | dsc_compression_parameters_entry[16] |  |

#### bdb_vswing_preemph

struct, 2 bytes.

| Off | Size or bits | Field | Type | BDB |
|---|---|---|---|---|
| 0x00 | 1 | num_tables | u8 |  |
| 0x01 | 1 | num_columns | u8 |  |
| 0x02 | 0 | tables | u32[] |  |

#### generic_dtd_entry

struct, 28 bytes.

| Off | Size or bits | Field | Type | BDB |
|---|---|---|---|---|
| 0x00 | 4 | pixel_clock | u32 |  |
| 0x04 | 2 | hactive | u16 |  |
| 0x06 | 2 | hblank | u16 |  |
| 0x08 | 2 | hfront_porch | u16 |  |
| 0x0A | 2 | hsync | u16 |  |
| 0x0C | 2 | vactive | u16 |  |
| 0x0E | 2 | vblank | u16 |  |
| 0x10 | 2 | vfront_porch | u16 |  |
| 0x12 | 2 | vsync | u16 |  |
| 0x14 | 2 | width_mm | u16 |  |
| 0x16 | 2 | height_mm | u16 |  |
| 0x18 | bits 5:0 | rsvd_flags | u8 |  |
| 0x18 | bit 6 | vsync_positive_polarity | u8 |  |
| 0x18 | bit 7 | hsync_positive_polarity | u8 |  |
| 0x19 | 3 | rsvd | u8[3] |  |

#### bdb_generic_dtd

struct, 2 bytes.

| Off | Size or bits | Field | Type | BDB |
|---|---|---|---|---|
| 0x00 | 2 | gdtd_size | u16 |  |
| 0x02 | 0 | dtd | generic_dtd_entry[] |  |

#### prd_entry_old

struct, 3 bytes.

| Off | Size or bits | Field | Type | BDB |
|---|---|---|---|---|
| 0x00 | 1 | displays_attached | u8 |  |
| 0x01 | 1 | display_in_pipe_a | u8 |  |
| 0x02 | 1 | display_in_pipe_b | u8 |  |

#### bdb_prd_table_old

struct, 2 bytes.

| Off | Size or bits | Field | Type | BDB |
|---|---|---|---|---|
| 0x00 | 0 | list | prd_entry_old[0] |  |
| 0x00 | 2 | num_entries | u16 |  |

#### prd_entry_new

struct, 4 bytes.

| Off | Size or bits | Field | Type | BDB |
|---|---|---|---|---|
| 0x00 | 2 | primary_display | u16 |  |
| 0x02 | 2 | secondary_display | u16 |  |

#### bdb_prd_table_new

struct, 2 bytes.

| Off | Size or bits | Field | Type | BDB |
|---|---|---|---|---|
| 0x00 | 2 | num_entries | u16 | 217+ |
| 0x02 | 0 | list | prd_entry_new[] | 217+ |
