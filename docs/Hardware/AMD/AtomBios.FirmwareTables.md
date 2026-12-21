# AMD ATOM firmware (atomfirmware, format 3.x) structures

Generated from `drivers/gpu/drm/amd/include/atomfirmware.h` (Linux 7.4-rc7). All structures are byte-packed (no padding) and
little-endian. Offsets are in bytes from the start of the structure; a bit-field row gives the byte offset of the storage unit it lives
in and its bit range within that unit (counting from bit 0 of the little-endian unit). Nested named structures are listed by type name
and described under their own heading; anonymous nested unions and structures are expanded in place with dotted field names. Rows at
the same offset inside a union are alternatives. See [AtomBios.md](AtomBios.md) for what the tables mean and how they are used.

These are the tables of the "atomfirmware" image format used from Vega 10 onward (ROM header 2.2, master tables 2.1). The enumerations
and constants of this header are in [AtomBios.Constants.md](AtomBios.Constants.md).

## Structures

#### atom_common_table_header

struct, 4 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | structuresize | uint16_t |
| 0x02 | 1 | format_revision | uint8_t |
| 0x03 | 1 | content_revision | uint8_t |

#### atom_rom_header_v2_2

struct, 40 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | table_header | atom_common_table_header |
| 0x04 | 4 | atom_bios_string | uint8_t[4] |
| 0x08 | 2 | bios_segment_address | uint16_t |
| 0x0A | 2 | protectedmodeoffset | uint16_t |
| 0x0C | 2 | configfilenameoffset | uint16_t |
| 0x0E | 2 | crc_block_offset | uint16_t |
| 0x10 | 2 | vbios_bootupmessageoffset | uint16_t |
| 0x12 | 2 | int10_offset | uint16_t |
| 0x14 | 2 | pcibusdevinitcode | uint16_t |
| 0x16 | 2 | iobaseaddress | uint16_t |
| 0x18 | 2 | subsystem_vendor_id | uint16_t |
| 0x1A | 2 | subsystem_id | uint16_t |
| 0x1C | 2 | pci_info_offset | uint16_t |
| 0x1E | 2 | masterhwfunction_offset | uint16_t |
| 0x20 | 2 | masterdatatable_offset | uint16_t |
| 0x22 | 2 | reserved | uint16_t |
| 0x24 | 4 | pspdirtableoffset | uint32_t |

#### atom_master_list_of_command_functions_v2_1

struct, 162 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | asic_init | uint16_t |
| 0x02 | 2 | cmd_function1 | uint16_t |
| 0x04 | 2 | cmd_function2 | uint16_t |
| 0x06 | 2 | cmd_function3 | uint16_t |
| 0x08 | 2 | digxencodercontrol | uint16_t |
| 0x0A | 2 | cmd_function5 | uint16_t |
| 0x0C | 2 | cmd_function6 | uint16_t |
| 0x0E | 2 | cmd_function7 | uint16_t |
| 0x10 | 2 | cmd_function8 | uint16_t |
| 0x12 | 2 | cmd_function9 | uint16_t |
| 0x14 | 2 | setengineclock | uint16_t |
| 0x16 | 2 | setmemoryclock | uint16_t |
| 0x18 | 2 | setpixelclock | uint16_t |
| 0x1A | 2 | enabledisppowergating | uint16_t |
| 0x1C | 2 | cmd_function14 | uint16_t |
| 0x1E | 2 | cmd_function15 | uint16_t |
| 0x20 | 2 | cmd_function16 | uint16_t |
| 0x22 | 2 | cmd_function17 | uint16_t |
| 0x24 | 2 | cmd_function18 | uint16_t |
| 0x26 | 2 | cmd_function19 | uint16_t |
| 0x28 | 2 | cmd_function20 | uint16_t |
| 0x2A | 2 | cmd_function21 | uint16_t |
| 0x2C | 2 | cmd_function22 | uint16_t |
| 0x2E | 2 | cmd_function23 | uint16_t |
| 0x30 | 2 | cmd_function24 | uint16_t |
| 0x32 | 2 | cmd_function25 | uint16_t |
| 0x34 | 2 | cmd_function26 | uint16_t |
| 0x36 | 2 | cmd_function27 | uint16_t |
| 0x38 | 2 | cmd_function28 | uint16_t |
| 0x3A | 2 | cmd_function29 | uint16_t |
| 0x3C | 2 | cmd_function30 | uint16_t |
| 0x3E | 2 | cmd_function31 | uint16_t |
| 0x40 | 2 | cmd_function32 | uint16_t |
| 0x42 | 2 | cmd_function33 | uint16_t |
| 0x44 | 2 | blankcrtc | uint16_t |
| 0x46 | 2 | enablecrtc | uint16_t |
| 0x48 | 2 | cmd_function36 | uint16_t |
| 0x4A | 2 | cmd_function37 | uint16_t |
| 0x4C | 2 | cmd_function38 | uint16_t |
| 0x4E | 2 | cmd_function39 | uint16_t |
| 0x50 | 2 | cmd_function40 | uint16_t |
| 0x52 | 2 | getsmuclockinfo | uint16_t |
| 0x54 | 2 | selectcrtc_source | uint16_t |
| 0x56 | 2 | cmd_function43 | uint16_t |
| 0x58 | 2 | cmd_function44 | uint16_t |
| 0x5A | 2 | cmd_function45 | uint16_t |
| 0x5C | 2 | setdceclock | uint16_t |
| 0x5E | 2 | getmemoryclock | uint16_t |
| 0x60 | 2 | getengineclock | uint16_t |
| 0x62 | 2 | setcrtc_usingdtdtiming | uint16_t |
| 0x64 | 2 | externalencodercontrol | uint16_t |
| 0x66 | 2 | cmd_function51 | uint16_t |
| 0x68 | 2 | cmd_function52 | uint16_t |
| 0x6A | 2 | cmd_function53 | uint16_t |
| 0x6C | 2 | processi2cchanneltransaction | uint16_t |
| 0x6E | 2 | cmd_function55 | uint16_t |
| 0x70 | 2 | cmd_function56 | uint16_t |
| 0x72 | 2 | cmd_function57 | uint16_t |
| 0x74 | 2 | cmd_function58 | uint16_t |
| 0x76 | 2 | cmd_function59 | uint16_t |
| 0x78 | 2 | computegpuclockparam | uint16_t |
| 0x7A | 2 | cmd_function61 | uint16_t |
| 0x7C | 2 | cmd_function62 | uint16_t |
| 0x7E | 2 | dynamicmemorysettings | uint16_t |
| 0x80 | 2 | memorytraining | uint16_t |
| 0x82 | 2 | cmd_function65 | uint16_t |
| 0x84 | 2 | cmd_function66 | uint16_t |
| 0x86 | 2 | setvoltage | uint16_t |
| 0x88 | 2 | cmd_function68 | uint16_t |
| 0x8A | 2 | readefusevalue | uint16_t |
| 0x8C | 2 | cmd_function70 | uint16_t |
| 0x8E | 2 | cmd_function71 | uint16_t |
| 0x90 | 2 | cmd_function72 | uint16_t |
| 0x92 | 2 | cmd_function73 | uint16_t |
| 0x94 | 2 | cmd_function74 | uint16_t |
| 0x96 | 2 | cmd_function75 | uint16_t |
| 0x98 | 2 | dig1transmittercontrol | uint16_t |
| 0x9A | 2 | cmd_function77 | uint16_t |
| 0x9C | 2 | processauxchanneltransaction | uint16_t |
| 0x9E | 2 | cmd_function79 | uint16_t |
| 0xA0 | 2 | getvoltageinfo | uint16_t |

#### atom_master_command_function_v2_1

struct, 166 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | table_header | atom_common_table_header |
| 0x04 | 162 | listofcmdfunctions | atom_master_list_of_command_functions_v2_1 |

#### atom_function_attribute

struct, 2 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | bits 7:0 | ws_in_bytes | uint16_t |
| 0x00 | bits 14:8 | ps_in_bytes | uint16_t |
| 0x00 | bit 15 | updated_by_util | uint16_t |

#### atom_rom_hw_function_header

struct, 6 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | func_header | atom_common_table_header |
| 0x04 | 2 | func_attrib | atom_function_attribute |

#### atom_master_list_of_data_tables_v2_1

struct, 70 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | utilitypipeline | uint16_t |
| 0x02 | 2 | multimedia_info | uint16_t |
| 0x04 | 2 | smc_dpm_info | uint16_t |
| 0x06 | 2 | sw_datatable3 | uint16_t |
| 0x08 | 2 | firmwareinfo | uint16_t |
| 0x0A | 2 | sw_datatable5 | uint16_t |
| 0x0C | 2 | lcd_info | uint16_t |
| 0x0E | 2 | sw_datatable7 | uint16_t |
| 0x10 | 2 | smu_info | uint16_t |
| 0x12 | 2 | sw_datatable9 | uint16_t |
| 0x14 | 2 | sw_datatable10 | uint16_t |
| 0x16 | 2 | vram_usagebyfirmware | uint16_t |
| 0x18 | 2 | gpio_pin_lut | uint16_t |
| 0x1A | 2 | sw_datatable13 | uint16_t |
| 0x1C | 2 | gfx_info | uint16_t |
| 0x1E | 2 | powerplayinfo | uint16_t |
| 0x20 | 2 | sw_datatable16 | uint16_t |
| 0x22 | 2 | sw_datatable17 | uint16_t |
| 0x24 | 2 | sw_datatable18 | uint16_t |
| 0x26 | 2 | sw_datatable19 | uint16_t |
| 0x28 | 2 | sw_datatable20 | uint16_t |
| 0x2A | 2 | sw_datatable21 | uint16_t |
| 0x2C | 2 | displayobjectinfo | uint16_t |
| 0x2E | 2 | indirectioaccess | uint16_t |
| 0x30 | 2 | umc_info | uint16_t |
| 0x32 | 2 | sw_datatable25 | uint16_t |
| 0x34 | 2 | sw_datatable26 | uint16_t |
| 0x36 | 2 | dce_info | uint16_t |
| 0x38 | 2 | vram_info | uint16_t |
| 0x3A | 2 | sw_datatable29 | uint16_t |
| 0x3C | 2 | integratedsysteminfo | uint16_t |
| 0x3E | 2 | asic_profiling_info | uint16_t |
| 0x40 | 2 | voltageobject_info | uint16_t |
| 0x42 | 2 | sw_datatable33 | uint16_t |
| 0x44 | 2 | sw_datatable34 | uint16_t |

#### atom_master_data_table_v2_1

struct, 74 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | table_header | atom_common_table_header |
| 0x04 | 70 | listOfdatatables | atom_master_list_of_data_tables_v2_1 |

#### atom_dtd_format

struct, 28 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | pixclk | uint16_t |
| 0x02 | 2 | h_active | uint16_t |
| 0x04 | 2 | h_blanking_time | uint16_t |
| 0x06 | 2 | v_active | uint16_t |
| 0x08 | 2 | v_blanking_time | uint16_t |
| 0x0A | 2 | h_sync_offset | uint16_t |
| 0x0C | 2 | h_sync_width | uint16_t |
| 0x0E | 2 | v_sync_offset | uint16_t |
| 0x10 | 2 | v_syncwidth | uint16_t |
| 0x12 | 2 | reserved | uint16_t |
| 0x14 | 2 | reserved0 | uint16_t |
| 0x16 | 1 | h_border | uint8_t |
| 0x17 | 1 | v_border | uint8_t |
| 0x18 | 2 | miscinfo | uint16_t |
| 0x1A | 1 | atom_mode_id | uint8_t |
| 0x1B | 1 | refreshrate | uint8_t |

#### atom_firmware_info_v3_1

struct, 72 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | table_header | atom_common_table_header |
| 0x04 | 4 | firmware_revision | uint32_t |
| 0x08 | 4 | bootup_sclk_in10khz | uint32_t |
| 0x0C | 4 | bootup_mclk_in10khz | uint32_t |
| 0x10 | 4 | firmware_capability | uint32_t |
| 0x14 | 4 | main_call_parser_entry | uint32_t |
| 0x18 | 4 | bios_scratch_reg_startaddr | uint32_t |
| 0x1C | 2 | bootup_vddc_mv | uint16_t |
| 0x1E | 2 | bootup_vddci_mv | uint16_t |
| 0x20 | 2 | bootup_mvddc_mv | uint16_t |
| 0x22 | 2 | bootup_vddgfx_mv | uint16_t |
| 0x24 | 1 | mem_module_id | uint8_t |
| 0x25 | 1 | coolingsolution_id | uint8_t |
| 0x26 | 2 | reserved1 | uint8_t[2] |
| 0x28 | 4 | mc_baseaddr_high | uint32_t |
| 0x2C | 4 | mc_baseaddr_low | uint32_t |
| 0x30 | 24 | reserved2 | uint32_t[6] |

#### atom_firmware_info_v3_2

struct, 72 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | table_header | atom_common_table_header |
| 0x04 | 4 | firmware_revision | uint32_t |
| 0x08 | 4 | bootup_sclk_in10khz | uint32_t |
| 0x0C | 4 | bootup_mclk_in10khz | uint32_t |
| 0x10 | 4 | firmware_capability | uint32_t |
| 0x14 | 4 | main_call_parser_entry | uint32_t |
| 0x18 | 4 | bios_scratch_reg_startaddr | uint32_t |
| 0x1C | 2 | bootup_vddc_mv | uint16_t |
| 0x1E | 2 | bootup_vddci_mv | uint16_t |
| 0x20 | 2 | bootup_mvddc_mv | uint16_t |
| 0x22 | 2 | bootup_vddgfx_mv | uint16_t |
| 0x24 | 1 | mem_module_id | uint8_t |
| 0x25 | 1 | coolingsolution_id | uint8_t |
| 0x26 | 2 | reserved1 | uint8_t[2] |
| 0x28 | 4 | mc_baseaddr_high | uint32_t |
| 0x2C | 4 | mc_baseaddr_low | uint32_t |
| 0x30 | 1 | board_i2c_feature_id | uint8_t |
| 0x31 | 1 | board_i2c_feature_gpio_id | uint8_t |
| 0x32 | 1 | board_i2c_feature_slave_addr | uint8_t |
| 0x33 | 1 | reserved3 | uint8_t |
| 0x34 | 2 | bootup_mvddq_mv | uint16_t |
| 0x36 | 2 | bootup_mvpp_mv | uint16_t |
| 0x38 | 4 | zfbstartaddrin16mb | uint32_t |
| 0x3C | 12 | reserved2 | uint32_t[3] |

#### atom_firmware_info_v3_3

struct, 72 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | table_header | atom_common_table_header |
| 0x04 | 4 | firmware_revision | uint32_t |
| 0x08 | 4 | bootup_sclk_in10khz | uint32_t |
| 0x0C | 4 | bootup_mclk_in10khz | uint32_t |
| 0x10 | 4 | firmware_capability | uint32_t |
| 0x14 | 4 | main_call_parser_entry | uint32_t |
| 0x18 | 4 | bios_scratch_reg_startaddr | uint32_t |
| 0x1C | 2 | bootup_vddc_mv | uint16_t |
| 0x1E | 2 | bootup_vddci_mv | uint16_t |
| 0x20 | 2 | bootup_mvddc_mv | uint16_t |
| 0x22 | 2 | bootup_vddgfx_mv | uint16_t |
| 0x24 | 1 | mem_module_id | uint8_t |
| 0x25 | 1 | coolingsolution_id | uint8_t |
| 0x26 | 2 | reserved1 | uint8_t[2] |
| 0x28 | 4 | mc_baseaddr_high | uint32_t |
| 0x2C | 4 | mc_baseaddr_low | uint32_t |
| 0x30 | 1 | board_i2c_feature_id | uint8_t |
| 0x31 | 1 | board_i2c_feature_gpio_id | uint8_t |
| 0x32 | 1 | board_i2c_feature_slave_addr | uint8_t |
| 0x33 | 1 | reserved3 | uint8_t |
| 0x34 | 2 | bootup_mvddq_mv | uint16_t |
| 0x36 | 2 | bootup_mvpp_mv | uint16_t |
| 0x38 | 4 | zfbstartaddrin16mb | uint32_t |
| 0x3C | 4 | pplib_pptable_id | uint32_t |
| 0x40 | 8 | reserved2 | uint32_t[2] |

#### atom_firmware_info_v3_4

struct, 108 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | table_header | atom_common_table_header |
| 0x04 | 4 | firmware_revision | uint32_t |
| 0x08 | 4 | bootup_sclk_in10khz | uint32_t |
| 0x0C | 4 | bootup_mclk_in10khz | uint32_t |
| 0x10 | 4 | firmware_capability | uint32_t |
| 0x14 | 4 | main_call_parser_entry | uint32_t |
| 0x18 | 4 | bios_scratch_reg_startaddr | uint32_t |
| 0x1C | 2 | bootup_vddc_mv | uint16_t |
| 0x1E | 2 | bootup_vddci_mv | uint16_t |
| 0x20 | 2 | bootup_mvddc_mv | uint16_t |
| 0x22 | 2 | bootup_vddgfx_mv | uint16_t |
| 0x24 | 1 | mem_module_id | uint8_t |
| 0x25 | 1 | coolingsolution_id | uint8_t |
| 0x26 | 2 | reserved1 | uint8_t[2] |
| 0x28 | 4 | mc_baseaddr_high | uint32_t |
| 0x2C | 4 | mc_baseaddr_low | uint32_t |
| 0x30 | 1 | board_i2c_feature_id | uint8_t |
| 0x31 | 1 | board_i2c_feature_gpio_id | uint8_t |
| 0x32 | 1 | board_i2c_feature_slave_addr | uint8_t |
| 0x33 | 1 | ras_rom_i2c_slave_addr | uint8_t |
| 0x34 | 2 | bootup_mvddq_mv | uint16_t |
| 0x36 | 2 | bootup_mvpp_mv | uint16_t |
| 0x38 | 4 | zfbstartaddrin16mb | uint32_t |
| 0x3C | 4 | pplib_pptable_id | uint32_t |
| 0x40 | 4 | mvdd_ratio | uint32_t |
| 0x44 | 2 | hw_bootup_vddgfx_mv | uint16_t |
| 0x46 | 2 | hw_bootup_vddc_mv | uint16_t |
| 0x48 | 2 | hw_bootup_mvddc_mv | uint16_t |
| 0x4A | 2 | hw_bootup_vddci_mv | uint16_t |
| 0x4C | 4 | maco_pwrlimit_mw | uint32_t |
| 0x50 | 4 | usb_pwrlimit_mw | uint32_t |
| 0x54 | 4 | fw_reserved_size_in_kb | uint32_t |
| 0x58 | 4 | pspbl_init_done_reg_addr | uint32_t |
| 0x5C | 4 | pspbl_init_done_value | uint32_t |
| 0x60 | 4 | pspbl_init_done_check_timeout | uint32_t |
| 0x64 | 8 | reserved | uint32_t[2] |

#### atom_firmware_info_v3_5

struct, 172 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | table_header | atom_common_table_header |
| 0x04 | 4 | firmware_revision | uint32_t |
| 0x08 | 8 | bootup_clk_reserved | uint32_t[2] |
| 0x10 | 4 | firmware_capability | uint32_t |
| 0x14 | 4 | fw_protect_region_size_in_kb | uint32_t |
| 0x18 | 4 | bios_scratch_reg_startaddr | uint32_t |
| 0x1C | 8 | bootup_voltage_reserved | uint32_t[2] |
| 0x24 | 1 | mem_module_id | uint8_t |
| 0x25 | 1 | coolingsolution_id | uint8_t |
| 0x26 | 1 | hw_blt_mode | uint8_t |
| 0x27 | 1 | reserved1 | uint8_t |
| 0x28 | 4 | mc_baseaddr_high | uint32_t |
| 0x2C | 4 | mc_baseaddr_low | uint32_t |
| 0x30 | 1 | board_i2c_feature_id | uint8_t |
| 0x31 | 1 | board_i2c_feature_gpio_id | uint8_t |
| 0x32 | 1 | board_i2c_feature_slave_addr | uint8_t |
| 0x33 | 1 | ras_rom_i2c_slave_addr | uint8_t |
| 0x34 | 4 | bootup_voltage_reserved1 | uint32_t |
| 0x38 | 4 | zfb_reserved | uint32_t |
| 0x3C | 4 | pplib_pptable_id | uint32_t |
| 0x40 | 12 | hw_voltage_reserved | uint32_t[3] |
| 0x4C | 4 | maco_pwrlimit_mw | uint32_t |
| 0x50 | 4 | usb_pwrlimit_mw | uint32_t |
| 0x54 | 4 | fw_reserved_size_in_kb | uint32_t |
| 0x58 | 12 | pspbl_init_reserved | uint32_t[3] |
| 0x64 | 4 | spi_rom_size | uint32_t |
| 0x68 | 2 | support_dev_in_objinfo | uint16_t |
| 0x6A | 2 | disp_phy_tunning_size | uint16_t |
| 0x6C | 64 | reserved | uint32_t[16] |

#### lcd_info_v2_1

struct, 92 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | table_header | atom_common_table_header |
| 0x04 | 28 | lcd_timing | atom_dtd_format |
| 0x20 | 2 | backlight_pwm | uint16_t |
| 0x22 | 2 | special_handle_cap | uint16_t |
| 0x24 | 2 | panel_misc | uint16_t |
| 0x26 | 2 | lvds_max_slink_pclk | uint16_t |
| 0x28 | 2 | lvds_ss_percentage | uint16_t |
| 0x2A | 2 | lvds_ss_rate_10hz | uint16_t |
| 0x2C | 1 | pwr_on_digon_to_de | uint8_t |
| 0x2D | 1 | pwr_on_de_to_vary_bl | uint8_t |
| 0x2E | 1 | pwr_down_vary_bloff_to_de | uint8_t |
| 0x2F | 1 | pwr_down_de_to_digoff | uint8_t |
| 0x30 | 1 | pwr_off_delay | uint8_t |
| 0x31 | 1 | pwr_on_vary_bl_to_blon | uint8_t |
| 0x32 | 1 | pwr_down_bloff_to_vary_bloff | uint8_t |
| 0x33 | 1 | panel_bpc | uint8_t |
| 0x34 | 1 | dpcd_edp_config_cap | uint8_t |
| 0x35 | 1 | dpcd_max_link_rate | uint8_t |
| 0x36 | 1 | dpcd_max_lane_count | uint8_t |
| 0x37 | 1 | dpcd_max_downspread | uint8_t |
| 0x38 | 1 | min_allowed_bl_level | uint8_t |
| 0x39 | 1 | max_allowed_bl_level | uint8_t |
| 0x3A | 1 | bootup_bl_level | uint8_t |
| 0x3B | 1 | dplvdsrxid | uint8_t |
| 0x3C | 32 | reserved1 | uint32_t[8] |

#### atom_gpio_pin_assignment

struct, 8 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | data_a_reg_index | uint32_t |
| 0x04 | 1 | gpio_bitshift | uint8_t |
| 0x05 | 1 | gpio_mask_bitshift | uint8_t |
| 0x06 | 1 | gpio_id | uint8_t |
| 0x07 | 1 | reserved | uint8_t |

#### atom_gpio_pin_lut_v2_1

struct, 4 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | table_header | atom_common_table_header |
| 0x04 | 0 | gpio_pin | atom_gpio_pin_assignment[] |

#### vram_usagebyfirmware_v2_1

struct, 12 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | table_header | atom_common_table_header |
| 0x04 | 4 | start_address_in_kb | uint32_t |
| 0x08 | 2 | used_by_firmware_in_kb | uint16_t |
| 0x0A | 2 | used_by_driver_in_kb | uint16_t |

#### vram_usagebyfirmware_v2_2

struct, 48 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | table_header | atom_common_table_header |
| 0x04 | 4 | fw_region_start_address_in_kb | uint32_t |
| 0x08 | 2 | used_by_firmware_in_kb | uint16_t |
| 0x0A | 2 | reserved | uint16_t |
| 0x0C | 4 | driver_region0_start_address_in_kb | uint32_t |
| 0x10 | 4 | used_by_driver_region0_in_kb | uint32_t |
| 0x14 | 28 | reserved32 | uint32_t[7] |

#### atom_common_record_header

struct, 2 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | record_type | uint8_t |
| 0x01 | 1 | record_size | uint8_t |

#### atom_i2c_record

struct, 4 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | record_header | atom_common_record_header |
| 0x02 | 1 | i2c_id | uint8_t |
| 0x03 | 1 | i2c_slave_addr | uint8_t |

#### atom_hpd_int_record

struct, 4 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | record_header | atom_common_record_header |
| 0x02 | 1 | pin_id | uint8_t |
| 0x03 | 1 | plugin_pin_state | uint8_t |

#### atom_connector_caps_record

struct, 4 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | record_header | atom_common_record_header |
| 0x02 | 2 | connector_caps | uint16_t |

#### atom_connector_speed_record

struct, 8 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | record_header | atom_common_record_header |
| 0x02 | 4 | connector_max_speed | uint32_t |
| 0x06 | 2 | reserved | uint16_t |

#### atom_encoder_caps_record

struct, 6 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | record_header | atom_common_record_header |
| 0x02 | 4 | encodercaps | uint32_t |

#### atom_disp_connector_caps_record

struct, 6 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | record_header | atom_common_record_header |
| 0x02 | 4 | connectcaps | uint32_t |

#### atom_gpio_pin_control_pair

struct, 2 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | gpio_id | uint8_t |
| 0x01 | 1 | gpio_pinstate | uint8_t |

#### atom_object_gpio_cntl_record

struct, 6 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | record_header | atom_common_record_header |
| 0x02 | 1 | flag | uint8_t |
| 0x03 | 1 | number_of_pins | uint8_t |
| 0x04 | 2 | gpio | atom_gpio_pin_control_pair[1] |

#### atom_connector_hpdpin_lut_record

struct, 10 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | record_header | atom_common_record_header |
| 0x02 | 8 | hpd_pin_map | uint8_t[8] |

#### atom_connector_auxddc_lut_record

struct, 10 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | record_header | atom_common_record_header |
| 0x02 | 8 | aux_ddc_map | uint8_t[8] |

#### atom_connector_forced_tmds_cap_record

struct, 4 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | record_header | atom_common_record_header |
| 0x02 | 1 | maxtmdsclkrate_in2_5mhz | uint8_t |
| 0x03 | 1 | reserved | uint8_t |

#### atom_connector_layout_info

struct, 4 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | connectorobjid | uint16_t |
| 0x02 | 1 | connector_type | uint8_t |
| 0x03 | 1 | position | uint8_t |

#### atom_bracket_layout_record

struct, 10 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | record_header | atom_common_record_header |
| 0x02 | 1 | bracketlen | uint8_t |
| 0x03 | 1 | bracketwidth | uint8_t |
| 0x04 | 1 | conn_num | uint8_t |
| 0x05 | 1 | reserved | uint8_t |
| 0x06 | 4 | conn_info | atom_connector_layout_info[1] |

#### atom_bracket_layout_record_v2

struct, 8 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | record_header | atom_common_record_header |
| 0x02 | 1 | bracketlen | uint8_t |
| 0x03 | 1 | bracketwidth | uint8_t |
| 0x04 | 1 | conn_num | uint8_t |
| 0x05 | 1 | mini_type | uint8_t |
| 0x06 | 1 | reserved1 | uint8_t |
| 0x07 | 1 | reserved2 | uint8_t |

#### atom_display_object_path_v2

struct, 16 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | display_objid | uint16_t |
| 0x02 | 2 | disp_recordoffset | uint16_t |
| 0x04 | 2 | encoderobjid | uint16_t |
| 0x06 | 2 | extencoderobjid | uint16_t |
| 0x08 | 2 | encoder_recordoffset | uint16_t |
| 0x0A | 2 | extencoder_recordoffset | uint16_t |
| 0x0C | 2 | device_tag | uint16_t |
| 0x0E | 1 | priority_id | uint8_t |
| 0x0F | 1 | reserved | uint8_t |

#### atom_display_object_path_v3

struct, 16 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | display_objid | uint16_t |
| 0x02 | 2 | disp_recordoffset | uint16_t |
| 0x04 | 2 | encoderobjid | uint16_t |
| 0x06 | 2 | reserved1 | uint16_t |
| 0x08 | 2 | reserved2 | uint16_t |
| 0x0A | 2 | reserved3 | uint16_t |
| 0x0C | 2 | device_tag | uint16_t |
| 0x0E | 2 | reserved4 | uint16_t |

#### display_object_info_table_v1_4

struct, 8 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | table_header | atom_common_table_header |
| 0x04 | 2 | supporteddevices | uint16_t |
| 0x06 | 1 | number_of_path | uint8_t |
| 0x07 | 1 | reserved | uint8_t |
| 0x08 | 0 | display_path | atom_display_object_path_v2[] |

#### display_object_info_table_v1_5

struct, 8 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | table_header | atom_common_table_header |
| 0x04 | 2 | supporteddevices | uint16_t |
| 0x06 | 1 | number_of_path | uint8_t |
| 0x07 | 1 | reserved | uint8_t |
| 0x08 | 0 | display_path | atom_display_object_path_v3[] |

#### atom_display_controller_info_v4_1

struct, 56 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | table_header | atom_common_table_header |
| 0x04 | 4 | display_caps | uint32_t |
| 0x08 | 4 | bootup_dispclk_10khz | uint32_t |
| 0x0C | 2 | dce_refclk_10khz | uint16_t |
| 0x0E | 2 | i2c_engine_refclk_10khz | uint16_t |
| 0x10 | 2 | dvi_ss_percentage | uint16_t |
| 0x12 | 2 | dvi_ss_rate_10hz | uint16_t |
| 0x14 | 2 | hdmi_ss_percentage | uint16_t |
| 0x16 | 2 | hdmi_ss_rate_10hz | uint16_t |
| 0x18 | 2 | dp_ss_percentage | uint16_t |
| 0x1A | 2 | dp_ss_rate_10hz | uint16_t |
| 0x1C | 1 | dvi_ss_mode | uint8_t |
| 0x1D | 1 | hdmi_ss_mode | uint8_t |
| 0x1E | 1 | dp_ss_mode | uint8_t |
| 0x1F | 1 | ss_reserved | uint8_t |
| 0x20 | 1 | hardcode_mode_num | uint8_t |
| 0x21 | 3 | reserved1 | uint8_t[3] |
| 0x24 | 2 | dpphy_refclk_10khz | uint16_t |
| 0x26 | 2 | reserved2 | uint16_t |
| 0x28 | 1 | dceip_min_ver | uint8_t |
| 0x29 | 1 | dceip_max_ver | uint8_t |
| 0x2A | 1 | max_disp_pipe_num | uint8_t |
| 0x2B | 1 | max_vbios_active_disp_pipe_num | uint8_t |
| 0x2C | 1 | max_ppll_num | uint8_t |
| 0x2D | 1 | max_disp_phy_num | uint8_t |
| 0x2E | 1 | max_aux_pairs | uint8_t |
| 0x2F | 1 | remotedisplayconfig | uint8_t |
| 0x30 | 8 | reserved3 | uint8_t[8] |

#### atom_display_controller_info_v4_2

struct, 56 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | table_header | atom_common_table_header |
| 0x04 | 4 | display_caps | uint32_t |
| 0x08 | 4 | bootup_dispclk_10khz | uint32_t |
| 0x0C | 2 | dce_refclk_10khz | uint16_t |
| 0x0E | 2 | i2c_engine_refclk_10khz | uint16_t |
| 0x10 | 2 | dvi_ss_percentage | uint16_t |
| 0x12 | 2 | dvi_ss_rate_10hz | uint16_t |
| 0x14 | 2 | hdmi_ss_percentage | uint16_t |
| 0x16 | 2 | hdmi_ss_rate_10hz | uint16_t |
| 0x18 | 2 | dp_ss_percentage | uint16_t |
| 0x1A | 2 | dp_ss_rate_10hz | uint16_t |
| 0x1C | 1 | dvi_ss_mode | uint8_t |
| 0x1D | 1 | hdmi_ss_mode | uint8_t |
| 0x1E | 1 | dp_ss_mode | uint8_t |
| 0x1F | 1 | ss_reserved | uint8_t |
| 0x20 | 1 | dfp_hardcode_mode_num | uint8_t |
| 0x21 | 1 | dfp_hardcode_refreshrate | uint8_t |
| 0x22 | 1 | vga_hardcode_mode_num | uint8_t |
| 0x23 | 1 | vga_hardcode_refreshrate | uint8_t |
| 0x24 | 2 | dpphy_refclk_10khz | uint16_t |
| 0x26 | 2 | reserved2 | uint16_t |
| 0x28 | 1 | dcnip_min_ver | uint8_t |
| 0x29 | 1 | dcnip_max_ver | uint8_t |
| 0x2A | 1 | max_disp_pipe_num | uint8_t |
| 0x2B | 1 | max_vbios_active_disp_pipe_num | uint8_t |
| 0x2C | 1 | max_ppll_num | uint8_t |
| 0x2D | 1 | max_disp_phy_num | uint8_t |
| 0x2E | 1 | max_aux_pairs | uint8_t |
| 0x2F | 1 | remotedisplayconfig | uint8_t |
| 0x30 | 8 | reserved3 | uint8_t[8] |

#### atom_display_controller_info_v4_3

struct, 56 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | table_header | atom_common_table_header |
| 0x04 | 4 | display_caps | uint32_t |
| 0x08 | 4 | bootup_dispclk_10khz | uint32_t |
| 0x0C | 2 | dce_refclk_10khz | uint16_t |
| 0x0E | 2 | i2c_engine_refclk_10khz | uint16_t |
| 0x10 | 2 | dvi_ss_percentage | uint16_t |
| 0x12 | 2 | dvi_ss_rate_10hz | uint16_t |
| 0x14 | 2 | hdmi_ss_percentage | uint16_t |
| 0x16 | 2 | hdmi_ss_rate_10hz | uint16_t |
| 0x18 | 2 | dp_ss_percentage | uint16_t |
| 0x1A | 2 | dp_ss_rate_10hz | uint16_t |
| 0x1C | 1 | dvi_ss_mode | uint8_t |
| 0x1D | 1 | hdmi_ss_mode | uint8_t |
| 0x1E | 1 | dp_ss_mode | uint8_t |
| 0x1F | 1 | ss_reserved | uint8_t |
| 0x20 | 1 | dfp_hardcode_mode_num | uint8_t |
| 0x21 | 1 | dfp_hardcode_refreshrate | uint8_t |
| 0x22 | 1 | vga_hardcode_mode_num | uint8_t |
| 0x23 | 1 | vga_hardcode_refreshrate | uint8_t |
| 0x24 | 2 | dpphy_refclk_10khz | uint16_t |
| 0x26 | 2 | reserved2 | uint16_t |
| 0x28 | 1 | dcnip_min_ver | uint8_t |
| 0x29 | 1 | dcnip_max_ver | uint8_t |
| 0x2A | 1 | max_disp_pipe_num | uint8_t |
| 0x2B | 1 | max_vbios_active_disp_pipe_num | uint8_t |
| 0x2C | 1 | max_ppll_num | uint8_t |
| 0x2D | 1 | max_disp_phy_num | uint8_t |
| 0x2E | 1 | max_aux_pairs | uint8_t |
| 0x2F | 1 | remotedisplayconfig | uint8_t |
| 0x30 | 8 | reserved3 | uint8_t[8] |

#### atom_display_controller_info_v4_4

struct, 84 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | table_header | atom_common_table_header |
| 0x04 | 4 | display_caps | uint32_t |
| 0x08 | 4 | bootup_dispclk_10khz | uint32_t |
| 0x0C | 2 | dce_refclk_10khz | uint16_t |
| 0x0E | 2 | i2c_engine_refclk_10khz | uint16_t |
| 0x10 | 2 | dvi_ss_percentage | uint16_t |
| 0x12 | 2 | dvi_ss_rate_10hz | uint16_t |
| 0x14 | 2 | hdmi_ss_percentage | uint16_t |
| 0x16 | 2 | hdmi_ss_rate_10hz | uint16_t |
| 0x18 | 2 | dp_ss_percentage | uint16_t |
| 0x1A | 2 | dp_ss_rate_10hz | uint16_t |
| 0x1C | 1 | dvi_ss_mode | uint8_t |
| 0x1D | 1 | hdmi_ss_mode | uint8_t |
| 0x1E | 1 | dp_ss_mode | uint8_t |
| 0x1F | 1 | ss_reserved | uint8_t |
| 0x20 | 1 | dfp_hardcode_mode_num | uint8_t |
| 0x21 | 1 | dfp_hardcode_refreshrate | uint8_t |
| 0x22 | 1 | vga_hardcode_mode_num | uint8_t |
| 0x23 | 1 | vga_hardcode_refreshrate | uint8_t |
| 0x24 | 2 | dpphy_refclk_10khz | uint16_t |
| 0x26 | 2 | hw_chip_id | uint16_t |
| 0x28 | 1 | dcnip_min_ver | uint8_t |
| 0x29 | 1 | dcnip_max_ver | uint8_t |
| 0x2A | 1 | max_disp_pipe_num | uint8_t |
| 0x2B | 1 | max_vbios_active_disp_pipum | uint8_t |
| 0x2C | 1 | max_ppll_num | uint8_t |
| 0x2D | 1 | max_disp_phy_num | uint8_t |
| 0x2E | 1 | max_aux_pairs | uint8_t |
| 0x2F | 1 | remotedisplayconfig | uint8_t |
| 0x30 | 4 | dispclk_pll_vco_freq | uint32_t |
| 0x34 | 4 | dp_ref_clk_freq | uint32_t |
| 0x38 | 4 | max_mclk_chg_lat | uint32_t |
| 0x3C | 4 | max_sr_exit_lat | uint32_t |
| 0x40 | 4 | max_sr_enter_exit_lat | uint32_t |
| 0x44 | 2 | dc_golden_table_offset | uint16_t |
| 0x46 | 2 | dc_golden_table_ver | uint16_t |
| 0x48 | 12 | reserved3 | uint32_t[3] |

#### atom_dc_golden_table_v1

struct, 128 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | aux_dphy_rx_control0_val | uint32_t |
| 0x04 | 4 | aux_dphy_tx_control_val | uint32_t |
| 0x08 | 4 | aux_dphy_rx_control1_val | uint32_t |
| 0x0C | 4 | dc_gpio_aux_ctrl_0_val | uint32_t |
| 0x10 | 4 | dc_gpio_aux_ctrl_1_val | uint32_t |
| 0x14 | 4 | dc_gpio_aux_ctrl_2_val | uint32_t |
| 0x18 | 4 | dc_gpio_aux_ctrl_3_val | uint32_t |
| 0x1C | 4 | dc_gpio_aux_ctrl_4_val | uint32_t |
| 0x20 | 4 | dc_gpio_aux_ctrl_5_val | uint32_t |
| 0x24 | 92 | reserved | uint32_t[23] |

#### atom_display_controller_info_v4_5

struct, 212 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | table_header | atom_common_table_header |
| 0x04 | 4 | display_caps | uint32_t |
| 0x08 | 4 | bootup_dispclk_10khz | uint32_t |
| 0x0C | 2 | dce_refclk_10khz | uint16_t |
| 0x0E | 2 | i2c_engine_refclk_10khz | uint16_t |
| 0x10 | 2 | dvi_ss_percentage | uint16_t |
| 0x12 | 2 | dvi_ss_rate_10hz | uint16_t |
| 0x14 | 2 | hdmi_ss_percentage | uint16_t |
| 0x16 | 2 | hdmi_ss_rate_10hz | uint16_t |
| 0x18 | 2 | dp_ss_percentage | uint16_t |
| 0x1A | 2 | dp_ss_rate_10hz | uint16_t |
| 0x1C | 1 | dvi_ss_mode | uint8_t |
| 0x1D | 1 | hdmi_ss_mode | uint8_t |
| 0x1E | 1 | dp_ss_mode | uint8_t |
| 0x1F | 1 | ss_reserved | uint8_t |
| 0x20 | 1 | dfp_hardcode_mode_num | uint8_t |
| 0x21 | 1 | dfp_hardcode_refreshrate | uint8_t |
| 0x22 | 1 | vga_hardcode_mode_num | uint8_t |
| 0x23 | 1 | vga_hardcode_refreshrate | uint8_t |
| 0x24 | 2 | dpphy_refclk_10khz | uint16_t |
| 0x26 | 2 | hw_chip_id | uint16_t |
| 0x28 | 1 | dcnip_min_ver | uint8_t |
| 0x29 | 1 | dcnip_max_ver | uint8_t |
| 0x2A | 1 | max_disp_pipe_num | uint8_t |
| 0x2B | 1 | max_vbios_active_disp_pipe_num | uint8_t |
| 0x2C | 1 | max_ppll_num | uint8_t |
| 0x2D | 1 | max_disp_phy_num | uint8_t |
| 0x2E | 1 | max_aux_pairs | uint8_t |
| 0x2F | 1 | remotedisplayconfig | uint8_t |
| 0x30 | 4 | dispclk_pll_vco_freq | uint32_t |
| 0x34 | 4 | dp_ref_clk_freq | uint32_t |
| 0x38 | 4 | max_mclk_chg_lat | uint32_t |
| 0x3C | 4 | max_sr_exit_lat | uint32_t |
| 0x40 | 4 | max_sr_enter_exit_lat | uint32_t |
| 0x44 | 2 | dc_golden_table_offset | uint16_t |
| 0x46 | 2 | dc_golden_table_ver | uint16_t |
| 0x48 | 4 | aux_dphy_rx_control0_val | uint32_t |
| 0x4C | 4 | aux_dphy_tx_control_val | uint32_t |
| 0x50 | 4 | aux_dphy_rx_control1_val | uint32_t |
| 0x54 | 4 | dc_gpio_aux_ctrl_0_val | uint32_t |
| 0x58 | 4 | dc_gpio_aux_ctrl_1_val | uint32_t |
| 0x5C | 4 | dc_gpio_aux_ctrl_2_val | uint32_t |
| 0x60 | 4 | dc_gpio_aux_ctrl_3_val | uint32_t |
| 0x64 | 4 | dc_gpio_aux_ctrl_4_val | uint32_t |
| 0x68 | 4 | dc_gpio_aux_ctrl_5_val | uint32_t |
| 0x6C | 104 | reserved | uint32_t[26] |

#### atom_ext_display_path

struct, 16 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | device_tag | uint16_t |
| 0x02 | 2 | device_acpi_enum | uint16_t |
| 0x04 | 2 | connectorobjid | uint16_t |
| 0x06 | 1 | auxddclut_index | uint8_t |
| 0x07 | 1 | hpdlut_index | uint8_t |
| 0x08 | 2 | ext_encoder_objid | uint16_t |
| 0x0A | 1 | channelmapping | uint8_t |
| 0x0B | 1 | chpninvert | uint8_t |
| 0x0C | 2 | caps | uint16_t |
| 0x0E | 2 | reserved | uint16_t |

#### atom_external_display_connection_info

struct, 140 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | table_header | atom_common_table_header |
| 0x04 | 16 | guid | uint8_t[16] |
| 0x14 | 112 | path | atom_ext_display_path[7] |
| 0x84 | 1 | checksum | uint8_t |
| 0x85 | 1 | stereopinid | uint8_t |
| 0x86 | 1 | remotedisplayconfig | uint8_t |
| 0x87 | 1 | edptolvdsrxid | uint8_t |
| 0x88 | 1 | fixdpvoltageswing | uint8_t |
| 0x89 | 3 | reserved | uint8_t[3] |

#### atom_camera_dphy_timing_param

struct, 5 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | profile_id | uint8_t |
| 0x01 | 4 | param | uint32_t |

#### atom_camera_dphy_elec_param

struct, 6 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 6 | param | uint16_t[3] |

#### atom_camera_module_info

struct, 39 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | module_id | uint8_t |
| 0x01 | 8 | module_name | uint8_t[8] |
| 0x09 | 30 | timingparam | atom_camera_dphy_timing_param[6] |

#### atom_camera_flashlight_info

struct, 9 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | flashlight_id | uint8_t |
| 0x01 | 8 | name | uint8_t[8] |

#### atom_camera_data

struct, 140 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | versionCode | uint32_t |
| 0x04 | 117 | cameraInfo | atom_camera_module_info[3] |
| 0x79 | 9 | flashInfo | atom_camera_flashlight_info |
| 0x82 | 6 | dphy_param | atom_camera_dphy_elec_param |
| 0x88 | 4 | crc_val | uint32_t |

#### atom_14nm_dpphy_dvihdmi_tuningset

struct, 12 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | max_symclk_in10khz | uint32_t |
| 0x04 | 1 | encoder_mode | uint8_t |
| 0x05 | 1 | phy_sel | uint8_t |
| 0x06 | 2 | margindeemph | uint16_t |
| 0x08 | 1 | deemph_6db_4 | uint8_t |
| 0x09 | 1 | boostadj | uint8_t |
| 0x0A | 1 | tx_driver_fifty_ohms | uint8_t |
| 0x0B | 1 | deemph_sel | uint8_t |

#### atom_14nm_dpphy_dp_setting

struct, 5 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | dp_vs_pemph_level | uint8_t |
| 0x01 | 2 | margindeemph | uint16_t |
| 0x03 | 1 | deemph_6db_4 | uint8_t |
| 0x04 | 1 | boostadj | uint8_t |

#### atom_14nm_dpphy_dp_tuningset

struct, 56 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | phy_sel | uint8_t |
| 0x01 | 1 | version | uint8_t |
| 0x02 | 2 | table_size | uint16_t |
| 0x04 | 2 | reserved | uint16_t |
| 0x06 | 50 | dptuning | atom_14nm_dpphy_dp_setting[10] |

#### atom_14nm_dig_transmitter_info_header_v4_0

struct, 10 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | table_header | atom_common_table_header |
| 0x04 | 2 | pcie_phy_tmds_hdmi_macro_settings_offset | uint16_t |
| 0x06 | 2 | uniphy_vs_emph_lookup_table_offset | uint16_t |
| 0x08 | 2 | uniphy_xbar_settings_table_offset | uint16_t |

#### atom_14nm_combphy_tmds_vs_set

struct, 9 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | sym_clk | uint8_t |
| 0x01 | 1 | dig_mode | uint8_t |
| 0x02 | 1 | phy_sel | uint8_t |
| 0x03 | 2 | common_mar_deemph_nom__margin_deemph_val | uint16_t |
| 0x05 | 1 | common_seldeemph60__deemph_6db_4_val | uint8_t |
| 0x06 | 1 | cmd_bus_global_for_tx_lane0__boostadj_val | uint8_t |
| 0x07 | 1 | common_zcalcode_ctrl__tx_driver_fifty_ohms_val | uint8_t |
| 0x08 | 1 | margin_deemph_lane0__deemph_sel_val | uint8_t |

#### atom_DCN_dpphy_dvihdmi_tuningset

struct, 12 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | max_symclk_in10khz | uint32_t |
| 0x04 | 1 | encoder_mode | uint8_t |
| 0x05 | 1 | phy_sel | uint8_t |
| 0x06 | 1 | tx_eq_main | uint8_t |
| 0x07 | 1 | tx_eq_pre | uint8_t |
| 0x08 | 1 | tx_eq_post | uint8_t |
| 0x09 | 1 | reserved1 | uint8_t |
| 0x0A | 1 | tx_vboost_lvl | uint8_t |
| 0x0B | 1 | reserved2 | uint8_t |

#### atom_DCN_dpphy_dp_setting

struct, 5 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | dp_vs_pemph_level | uint8_t |
| 0x01 | 1 | tx_eq_main | uint8_t |
| 0x02 | 1 | tx_eq_pre | uint8_t |
| 0x03 | 1 | tx_eq_post | uint8_t |
| 0x04 | 1 | tx_vboost_lvl | uint8_t |

#### atom_DCN_dpphy_dp_tuningset

struct, 56 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | phy_sel | uint8_t |
| 0x01 | 1 | version | uint8_t |
| 0x02 | 2 | table_size | uint16_t |
| 0x04 | 2 | reserved | uint16_t |
| 0x06 | 50 | dptunings | atom_DCN_dpphy_dp_setting[10] |

#### atom_i2c_reg_info

struct, 2 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | ucI2cRegIndex | uint8_t |
| 0x01 | 1 | ucI2cRegVal | uint8_t |

#### atom_hdmi_retimer_redriver_set

struct, 27 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | HdmiSlvAddr | uint8_t |
| 0x01 | 1 | HdmiRegNum | uint8_t |
| 0x02 | 1 | Hdmi6GRegNum | uint8_t |
| 0x03 | 18 | HdmiRegSetting | atom_i2c_reg_info[9] |
| 0x15 | 6 | Hdmi6GhzRegSetting | atom_i2c_reg_info[3] |

#### atom_integrated_system_info_v1_11

struct, 1024 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | table_header | atom_common_table_header |
| 0x04 | 4 | vbios_misc | uint32_t |
| 0x08 | 4 | gpucapinfo | uint32_t |
| 0x0C | 4 | system_config | uint32_t |
| 0x10 | 4 | cpucapinfo | uint32_t |
| 0x14 | 2 | gpuclk_ss_percentage | uint16_t |
| 0x16 | 2 | gpuclk_ss_type | uint16_t |
| 0x18 | 2 | lvds_ss_percentage | uint16_t |
| 0x1A | 2 | lvds_ss_rate_10hz | uint16_t |
| 0x1C | 2 | hdmi_ss_percentage | uint16_t |
| 0x1E | 2 | hdmi_ss_rate_10hz | uint16_t |
| 0x20 | 2 | dvi_ss_percentage | uint16_t |
| 0x22 | 2 | dvi_ss_rate_10hz | uint16_t |
| 0x24 | 2 | dpphy_override | uint16_t |
| 0x26 | 2 | lvds_misc | uint16_t |
| 0x28 | 2 | backlight_pwm_hz | uint16_t |
| 0x2A | 1 | memorytype | uint8_t |
| 0x2B | 1 | umachannelnumber | uint8_t |
| 0x2C | 1 | pwr_on_digon_to_de | uint8_t |
| 0x2D | 1 | pwr_on_de_to_vary_bl | uint8_t |
| 0x2E | 1 | pwr_down_vary_bloff_to_de | uint8_t |
| 0x2F | 1 | pwr_down_de_to_digoff | uint8_t |
| 0x30 | 1 | pwr_off_delay | uint8_t |
| 0x31 | 1 | pwr_on_vary_bl_to_blon | uint8_t |
| 0x32 | 1 | pwr_down_bloff_to_vary_bloff | uint8_t |
| 0x33 | 1 | min_allowed_bl_level | uint8_t |
| 0x34 | 1 | htc_hyst_limit | uint8_t |
| 0x35 | 1 | htc_tmp_limit | uint8_t |
| 0x36 | 1 | reserved1 | uint8_t |
| 0x37 | 1 | reserved2 | uint8_t |
| 0x38 | 140 | extdispconninfo | atom_external_display_connection_info |
| 0xC4 | 12 | dvi_tuningset | atom_14nm_dpphy_dvihdmi_tuningset |
| 0xD0 | 12 | hdmi_tuningset | atom_14nm_dpphy_dvihdmi_tuningset |
| 0xDC | 12 | hdmi6g_tuningset | atom_14nm_dpphy_dvihdmi_tuningset |
| 0xE8 | 56 | dp_tuningset | atom_14nm_dpphy_dp_tuningset |
| 0x120 | 56 | dp_hbr3_tuningset | atom_14nm_dpphy_dp_tuningset |
| 0x158 | 140 | camera_info | atom_camera_data |
| 0x1E4 | 27 | dp0_retimer_set | atom_hdmi_retimer_redriver_set |
| 0x1FF | 27 | dp1_retimer_set | atom_hdmi_retimer_redriver_set |
| 0x21A | 27 | dp2_retimer_set | atom_hdmi_retimer_redriver_set |
| 0x235 | 27 | dp3_retimer_set | atom_hdmi_retimer_redriver_set |
| 0x250 | 56 | dp_hbr_tuningset | atom_14nm_dpphy_dp_tuningset |
| 0x288 | 56 | dp_hbr2_tuningset | atom_14nm_dpphy_dp_tuningset |
| 0x2C0 | 56 | edp_tuningset | atom_14nm_dpphy_dp_tuningset |
| 0x2F8 | 264 | reserved | uint32_t[66] |

#### atom_integrated_system_info_v1_12

struct, 1024 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | table_header | atom_common_table_header |
| 0x04 | 4 | vbios_misc | uint32_t |
| 0x08 | 4 | gpucapinfo | uint32_t |
| 0x0C | 4 | system_config | uint32_t |
| 0x10 | 4 | cpucapinfo | uint32_t |
| 0x14 | 2 | gpuclk_ss_percentage | uint16_t |
| 0x16 | 2 | gpuclk_ss_type | uint16_t |
| 0x18 | 2 | lvds_ss_percentage | uint16_t |
| 0x1A | 2 | lvds_ss_rate_10hz | uint16_t |
| 0x1C | 2 | hdmi_ss_percentage | uint16_t |
| 0x1E | 2 | hdmi_ss_rate_10hz | uint16_t |
| 0x20 | 2 | dvi_ss_percentage | uint16_t |
| 0x22 | 2 | dvi_ss_rate_10hz | uint16_t |
| 0x24 | 2 | dpphy_override | uint16_t |
| 0x26 | 2 | lvds_misc | uint16_t |
| 0x28 | 2 | backlight_pwm_hz | uint16_t |
| 0x2A | 1 | memorytype | uint8_t |
| 0x2B | 1 | umachannelnumber | uint8_t |
| 0x2C | 1 | pwr_on_digon_to_de | uint8_t |
| 0x2D | 1 | pwr_on_de_to_vary_bl | uint8_t |
| 0x2E | 1 | pwr_down_vary_bloff_to_de | uint8_t |
| 0x2F | 1 | pwr_down_de_to_digoff | uint8_t |
| 0x30 | 1 | pwr_off_delay | uint8_t |
| 0x31 | 1 | pwr_on_vary_bl_to_blon | uint8_t |
| 0x32 | 1 | pwr_down_bloff_to_vary_bloff | uint8_t |
| 0x33 | 1 | min_allowed_bl_level | uint8_t |
| 0x34 | 1 | htc_hyst_limit | uint8_t |
| 0x35 | 1 | htc_tmp_limit | uint8_t |
| 0x36 | 1 | reserved1 | uint8_t |
| 0x37 | 1 | reserved2 | uint8_t |
| 0x38 | 140 | extdispconninfo | atom_external_display_connection_info |
| 0xC4 | 12 | TMDS_tuningset | atom_DCN_dpphy_dvihdmi_tuningset |
| 0xD0 | 12 | hdmiCLK5_tuningset | atom_DCN_dpphy_dvihdmi_tuningset |
| 0xDC | 12 | hdmiCLK8_tuningset | atom_DCN_dpphy_dvihdmi_tuningset |
| 0xE8 | 56 | rbr_tuningset | atom_DCN_dpphy_dp_tuningset |
| 0x120 | 56 | hbr3_tuningset | atom_DCN_dpphy_dp_tuningset |
| 0x158 | 140 | camera_info | atom_camera_data |
| 0x1E4 | 27 | dp0_retimer_set | atom_hdmi_retimer_redriver_set |
| 0x1FF | 27 | dp1_retimer_set | atom_hdmi_retimer_redriver_set |
| 0x21A | 27 | dp2_retimer_set | atom_hdmi_retimer_redriver_set |
| 0x235 | 27 | dp3_retimer_set | atom_hdmi_retimer_redriver_set |
| 0x250 | 56 | hbr_tuningset | atom_DCN_dpphy_dp_tuningset |
| 0x288 | 56 | hbr2_tuningset | atom_DCN_dpphy_dp_tuningset |
| 0x2C0 | 56 | edp_tunings | atom_DCN_dpphy_dp_tuningset |
| 0x2F8 | 12 | hdmiCLK6_tuningset | atom_DCN_dpphy_dvihdmi_tuningset |
| 0x304 | 252 | reserved | uint32_t[63] |

#### edp_info_table

struct, 32 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | edp_backlight_pwm_hz | uint16_t |
| 0x02 | 2 | edp_ss_percentage | uint16_t |
| 0x04 | 2 | edp_ss_rate_10hz | uint16_t |
| 0x06 | 2 | reserved1 | uint16_t |
| 0x08 | 4 | reserved2 | uint32_t |
| 0x0C | 1 | edp_pwr_on_off_delay | uint8_t |
| 0x0D | 1 | edp_pwr_on_vary_bl_to_blon | uint8_t |
| 0x0E | 1 | edp_pwr_down_bloff_to_vary_bloff | uint8_t |
| 0x0F | 1 | edp_panel_bpc | uint8_t |
| 0x10 | 1 | edp_bootup_bl_level | uint8_t |
| 0x11 | 3 | reserved3 | uint8_t[3] |
| 0x14 | 12 | reserved4 | uint32_t[3] |

#### atom_integrated_system_info_v2_1

struct, 1088 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | table_header | atom_common_table_header |
| 0x04 | 4 | vbios_misc | uint32_t |
| 0x08 | 4 | gpucapinfo | uint32_t |
| 0x0C | 4 | system_config | uint32_t |
| 0x10 | 4 | cpucapinfo | uint32_t |
| 0x14 | 2 | gpuclk_ss_percentage | uint16_t |
| 0x16 | 2 | gpuclk_ss_type | uint16_t |
| 0x18 | 2 | dpphy_override | uint16_t |
| 0x1A | 1 | memorytype | uint8_t |
| 0x1B | 1 | umachannelnumber | uint8_t |
| 0x1C | 1 | htc_hyst_limit | uint8_t |
| 0x1D | 1 | htc_tmp_limit | uint8_t |
| 0x1E | 1 | reserved1 | uint8_t |
| 0x1F | 1 | reserved2 | uint8_t |
| 0x20 | 32 | edp1_info | edp_info_table |
| 0x40 | 32 | edp2_info | edp_info_table |
| 0x60 | 32 | reserved3 | uint32_t[8] |
| 0x80 | 140 | extdispconninfo | atom_external_display_connection_info |
| 0x10C | 12 | TMDS_tuningset | atom_DCN_dpphy_dvihdmi_tuningset |
| 0x118 | 12 | hdmiCLK5_tuningset | atom_DCN_dpphy_dvihdmi_tuningset |
| 0x124 | 12 | hdmiCLK6_tuningset | atom_DCN_dpphy_dvihdmi_tuningset |
| 0x130 | 12 | hdmiCLK8_tuningset | atom_DCN_dpphy_dvihdmi_tuningset |
| 0x13C | 24 | reserved4 | uint32_t[6] |
| 0x154 | 56 | rbr_tuningset | atom_DCN_dpphy_dp_tuningset |
| 0x18C | 56 | hbr_tuningset | atom_DCN_dpphy_dp_tuningset |
| 0x1C4 | 56 | hbr2_tuningset | atom_DCN_dpphy_dp_tuningset |
| 0x1FC | 56 | hbr3_tuningset | atom_DCN_dpphy_dp_tuningset |
| 0x234 | 56 | edp_tunings | atom_DCN_dpphy_dp_tuningset |
| 0x26C | 112 | reserved5 | uint32_t[28] |
| 0x2DC | 27 | dp0_retimer_set | atom_hdmi_retimer_redriver_set |
| 0x2F7 | 27 | dp1_retimer_set | atom_hdmi_retimer_redriver_set |
| 0x312 | 27 | dp2_retimer_set | atom_hdmi_retimer_redriver_set |
| 0x32D | 27 | dp3_retimer_set | atom_hdmi_retimer_redriver_set |
| 0x348 | 120 | reserved6 | uint32_t[30] |
| 0x3C0 | 128 | reserved7 | uint32_t[32] |

#### atom_n6_display_phy_tuning_set

struct, 36 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | display_signal_type | uint8_t |
| 0x01 | 1 | phy_sel | uint8_t |
| 0x02 | 1 | preset_level | uint8_t |
| 0x03 | 1 | reserved1 | uint8_t |
| 0x04 | 4 | reserved2 | uint32_t |
| 0x08 | 4 | speed_upto | uint32_t |
| 0x0C | 1 | tx_vboost_level | uint8_t |
| 0x0D | 1 | tx_vreg_v2i | uint8_t |
| 0x0E | 1 | tx_vregdrv_byp | uint8_t |
| 0x0F | 1 | tx_term_cntl | uint8_t |
| 0x10 | 1 | tx_peak_level | uint8_t |
| 0x11 | 1 | tx_slew_en | uint8_t |
| 0x12 | 1 | tx_eq_pre | uint8_t |
| 0x13 | 1 | tx_eq_main | uint8_t |
| 0x14 | 1 | tx_eq_post | uint8_t |
| 0x15 | 1 | tx_en_inv_pre | uint8_t |
| 0x16 | 1 | tx_en_inv_post | uint8_t |
| 0x17 | 1 | reserved3 | uint8_t |
| 0x18 | 4 | reserved4 | uint32_t |
| 0x1C | 4 | reserved5 | uint32_t |
| 0x20 | 4 | reserved6 | uint32_t |

#### atom_display_phy_tuning_info

struct, 40 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | table_header | atom_common_table_header |
| 0x04 | 36 | disp_phy_tuning | atom_n6_display_phy_tuning_set[1] |

#### atom_integrated_system_info_v2_2

struct, 1024 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | table_header | atom_common_table_header |
| 0x04 | 4 | vbios_misc | uint32_t |
| 0x08 | 4 | gpucapinfo | uint32_t |
| 0x0C | 4 | system_config | uint32_t |
| 0x10 | 4 | cpucapinfo | uint32_t |
| 0x14 | 2 | gpuclk_ss_percentage | uint16_t |
| 0x16 | 2 | gpuclk_ss_type | uint16_t |
| 0x18 | 2 | dpphy_override | uint16_t |
| 0x1A | 1 | memorytype | uint8_t |
| 0x1B | 1 | umachannelnumber | uint8_t |
| 0x1C | 1 | htc_hyst_limit | uint8_t |
| 0x1D | 1 | htc_tmp_limit | uint8_t |
| 0x1E | 1 | reserved1 | uint8_t |
| 0x1F | 1 | reserved2 | uint8_t |
| 0x20 | 32 | edp1_info | edp_info_table |
| 0x40 | 32 | edp2_info | edp_info_table |
| 0x60 | 32 | reserved3 | uint32_t[8] |
| 0x80 | 140 | extdispconninfo | atom_external_display_connection_info |
| 0x10C | 756 | reserved4 | uint32_t[189] |

#### uma_carveout_option

struct, 32 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 29 | optionName | char[29] |
| 0x1D | 1 | memoryCarvedGb | uint8_t |
| 0x1E | 1 | memoryRemainingGb | uint8_t |
| 0x1F | 1 | uma_carveout_option_flags | union |
| 0x1F | 1 | uma_carveout_option_flags.flags | _flags |
| 0x1F | bit 0 | uma_carveout_option_flags.flags.Auto | uint8_t |
| 0x1F | bit 1 | uma_carveout_option_flags.flags.Custom | uint8_t |
| 0x1F | bits 7:2 | uma_carveout_option_flags.flags.Reserved | uint8_t |
| 0x1F | 1 | uma_carveout_option_flags.all8 | uint8_t |

#### atom_integrated_system_info_v2_3

struct, 1024 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | table_header | atom_common_table_header |
| 0x04 | 4 | vbios_misc | uint32_t |
| 0x08 | 4 | gpucapinfo | uint32_t |
| 0x0C | 4 | system_config | uint32_t |
| 0x10 | 4 | cpucapinfo | uint32_t |
| 0x14 | 2 | gpuclk_ss_percentage | uint16_t |
| 0x16 | 2 | gpuclk_ss_type | uint16_t |
| 0x18 | 2 | dpphy_override | uint16_t |
| 0x1A | 1 | memorytype | uint8_t |
| 0x1B | 1 | umachannelnumber | uint8_t |
| 0x1C | 1 | htc_hyst_limit | uint8_t |
| 0x1D | 1 | htc_tmp_limit | uint8_t |
| 0x1E | 1 | reserved1 | uint8_t |
| 0x1F | 1 | gpu_package_id | uint8_t |
| 0x20 | 32 | edp1_info | edp_info_table |
| 0x40 | 32 | edp2_info | edp_info_table |
| 0x60 | 4 | cpuid | uint32_t |
| 0x64 | 4 | vram_bit_width | uint32_t |
| 0x68 | 24 | reserved2 | uint32_t[6] |
| 0x80 | 140 | extdispconninfo | atom_external_display_connection_info |
| 0x10C | 1 | UMACarveoutVersion | uint8_t |
| 0x10D | 1 | UMACarveoutIndexMax | uint8_t |
| 0x10E | 1 | UMACarveoutTypeDefault | uint8_t |
| 0x10F | 1 | UMACarveoutIndexDefault | uint8_t |
| 0x110 | 1 | UMACarveoutType | uint8_t |
| 0x111 | 1 | UMACarveoutIndex | uint8_t |
| 0x112 | 640 | UMASizeControlOption | uma_carveout_option[20] |
| 0x392 | 110 | reserved3 | uint8_t[110] |

#### atom_fusion_system_info_v4

struct, 2048 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1024 | sysinfo | atom_integrated_system_info_v1_11 |
| 0x400 | 1024 | powerplayinfo | uint32_t[256] |

#### atom_gfx_info_v2_2

struct, 44 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | table_header | atom_common_table_header |
| 0x04 | 1 | gfxip_min_ver | uint8_t |
| 0x05 | 1 | gfxip_max_ver | uint8_t |
| 0x06 | 1 | max_shader_engines | uint8_t |
| 0x07 | 1 | max_tile_pipes | uint8_t |
| 0x08 | 1 | max_cu_per_sh | uint8_t |
| 0x09 | 1 | max_sh_per_se | uint8_t |
| 0x0A | 1 | max_backends_per_se | uint8_t |
| 0x0B | 1 | max_texture_channel_caches | uint8_t |
| 0x0C | 4 | regaddr_cp_dma_src_addr | uint32_t |
| 0x10 | 4 | regaddr_cp_dma_src_addr_hi | uint32_t |
| 0x14 | 4 | regaddr_cp_dma_dst_addr | uint32_t |
| 0x18 | 4 | regaddr_cp_dma_dst_addr_hi | uint32_t |
| 0x1C | 4 | regaddr_cp_dma_command | uint32_t |
| 0x20 | 4 | regaddr_cp_status | uint32_t |
| 0x24 | 4 | regaddr_rlc_gpu_clock_32 | uint32_t |
| 0x28 | 4 | rlc_gpu_timer_refclk | uint32_t |

#### atom_gfx_info_v2_3

struct, 52 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | table_header | atom_common_table_header |
| 0x04 | 1 | gfxip_min_ver | uint8_t |
| 0x05 | 1 | gfxip_max_ver | uint8_t |
| 0x06 | 1 | max_shader_engines | uint8_t |
| 0x07 | 1 | max_tile_pipes | uint8_t |
| 0x08 | 1 | max_cu_per_sh | uint8_t |
| 0x09 | 1 | max_sh_per_se | uint8_t |
| 0x0A | 1 | max_backends_per_se | uint8_t |
| 0x0B | 1 | max_texture_channel_caches | uint8_t |
| 0x0C | 4 | regaddr_cp_dma_src_addr | uint32_t |
| 0x10 | 4 | regaddr_cp_dma_src_addr_hi | uint32_t |
| 0x14 | 4 | regaddr_cp_dma_dst_addr | uint32_t |
| 0x18 | 4 | regaddr_cp_dma_dst_addr_hi | uint32_t |
| 0x1C | 4 | regaddr_cp_dma_command | uint32_t |
| 0x20 | 4 | regaddr_cp_status | uint32_t |
| 0x24 | 4 | regaddr_rlc_gpu_clock_32 | uint32_t |
| 0x28 | 4 | rlc_gpu_timer_refclk | uint32_t |
| 0x2C | 1 | active_cu_per_sh | uint8_t |
| 0x2D | 1 | active_rb_per_se | uint8_t |
| 0x2E | 2 | gcgoldenoffset | uint16_t |
| 0x30 | 4 | rm21_sram_vmin_value | uint32_t |

#### atom_gfx_info_v2_4

struct, 72 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | table_header | atom_common_table_header |
| 0x04 | 1 | gfxip_min_ver | uint8_t |
| 0x05 | 1 | gfxip_max_ver | uint8_t |
| 0x06 | 1 | max_shader_engines | uint8_t |
| 0x07 | 1 | reserved | uint8_t |
| 0x08 | 1 | max_cu_per_sh | uint8_t |
| 0x09 | 1 | max_sh_per_se | uint8_t |
| 0x0A | 1 | max_backends_per_se | uint8_t |
| 0x0B | 1 | max_texture_channel_caches | uint8_t |
| 0x0C | 4 | regaddr_cp_dma_src_addr | uint32_t |
| 0x10 | 4 | regaddr_cp_dma_src_addr_hi | uint32_t |
| 0x14 | 4 | regaddr_cp_dma_dst_addr | uint32_t |
| 0x18 | 4 | regaddr_cp_dma_dst_addr_hi | uint32_t |
| 0x1C | 4 | regaddr_cp_dma_command | uint32_t |
| 0x20 | 4 | regaddr_cp_status | uint32_t |
| 0x24 | 4 | regaddr_rlc_gpu_clock_32 | uint32_t |
| 0x28 | 4 | rlc_gpu_timer_refclk | uint32_t |
| 0x2C | 1 | active_cu_per_sh | uint8_t |
| 0x2D | 1 | active_rb_per_se | uint8_t |
| 0x2E | 2 | gcgoldenoffset | uint16_t |
| 0x30 | 2 | gc_num_gprs | uint16_t |
| 0x32 | 2 | gc_gsprim_buff_depth | uint16_t |
| 0x34 | 2 | gc_parameter_cache_depth | uint16_t |
| 0x36 | 2 | gc_wave_size | uint16_t |
| 0x38 | 2 | gc_max_waves_per_simd | uint16_t |
| 0x3A | 2 | gc_lds_size | uint16_t |
| 0x3C | 1 | gc_num_max_gs_thds | uint8_t |
| 0x3D | 1 | gc_gs_table_depth | uint8_t |
| 0x3E | 1 | gc_double_offchip_lds_buffer | uint8_t |
| 0x3F | 1 | gc_max_scratch_slots_per_cu | uint8_t |
| 0x40 | 4 | sram_rm_fuses_val | uint32_t |
| 0x44 | 4 | sram_custom_rm_fuses_val | uint32_t |

#### atom_gfx_info_v2_7

struct, 112 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | table_header | atom_common_table_header |
| 0x04 | 1 | gfxip_min_ver | uint8_t |
| 0x05 | 1 | gfxip_max_ver | uint8_t |
| 0x06 | 1 | max_shader_engines | uint8_t |
| 0x07 | 1 | reserved | uint8_t |
| 0x08 | 1 | max_cu_per_sh | uint8_t |
| 0x09 | 1 | max_sh_per_se | uint8_t |
| 0x0A | 1 | max_backends_per_se | uint8_t |
| 0x0B | 1 | max_texture_channel_caches | uint8_t |
| 0x0C | 4 | regaddr_cp_dma_src_addr | uint32_t |
| 0x10 | 4 | regaddr_cp_dma_src_addr_hi | uint32_t |
| 0x14 | 4 | regaddr_cp_dma_dst_addr | uint32_t |
| 0x18 | 4 | regaddr_cp_dma_dst_addr_hi | uint32_t |
| 0x1C | 4 | regaddr_cp_dma_command | uint32_t |
| 0x20 | 4 | regaddr_cp_status | uint32_t |
| 0x24 | 4 | regaddr_rlc_gpu_clock_32 | uint32_t |
| 0x28 | 4 | rlc_gpu_timer_refclk | uint32_t |
| 0x2C | 1 | active_cu_per_sh | uint8_t |
| 0x2D | 1 | active_rb_per_se | uint8_t |
| 0x2E | 2 | gcgoldenoffset | uint16_t |
| 0x30 | 2 | gc_num_gprs | uint16_t |
| 0x32 | 2 | gc_gsprim_buff_depth | uint16_t |
| 0x34 | 2 | gc_parameter_cache_depth | uint16_t |
| 0x36 | 2 | gc_wave_size | uint16_t |
| 0x38 | 2 | gc_max_waves_per_simd | uint16_t |
| 0x3A | 2 | gc_lds_size | uint16_t |
| 0x3C | 1 | gc_num_max_gs_thds | uint8_t |
| 0x3D | 1 | gc_gs_table_depth | uint8_t |
| 0x3E | 1 | gc_double_offchip_lds_buffer | uint8_t |
| 0x3F | 1 | gc_max_scratch_slots_per_cu | uint8_t |
| 0x40 | 4 | sram_rm_fuses_val | uint32_t |
| 0x44 | 4 | sram_custom_rm_fuses_val | uint32_t |
| 0x48 | 1 | cut_cu | uint8_t |
| 0x49 | 1 | active_cu_total | uint8_t |
| 0x4A | 2 | cu_reserved | uint8_t[2] |
| 0x4C | 4 | gc_config | uint32_t |
| 0x50 | 8 | inactive_cu_per_se | uint8_t[8] |
| 0x58 | 24 | reserved2 | uint32_t[6] |

#### atom_gfx_info_v3_0

struct, 136 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | table_header | atom_common_table_header |
| 0x04 | 1 | gfxip_min_ver | uint8_t |
| 0x05 | 1 | gfxip_max_ver | uint8_t |
| 0x06 | 1 | max_shader_engines | uint8_t |
| 0x07 | 1 | max_tile_pipes | uint8_t |
| 0x08 | 1 | max_cu_per_sh | uint8_t |
| 0x09 | 1 | max_sh_per_se | uint8_t |
| 0x0A | 1 | max_backends_per_se | uint8_t |
| 0x0B | 1 | max_texture_channel_caches | uint8_t |
| 0x0C | 4 | regaddr_lsdma_queue0_rb_rptr | uint32_t |
| 0x10 | 4 | regaddr_lsdma_queue0_rb_rptr_hi | uint32_t |
| 0x14 | 4 | regaddr_lsdma_queue0_rb_wptr | uint32_t |
| 0x18 | 4 | regaddr_lsdma_queue0_rb_wptr_hi | uint32_t |
| 0x1C | 4 | regaddr_lsdma_command | uint32_t |
| 0x20 | 4 | regaddr_lsdma_status | uint32_t |
| 0x24 | 4 | regaddr_golden_tsc_count_lower | uint32_t |
| 0x28 | 4 | golden_tsc_count_lower_refclk | uint32_t |
| 0x2C | 1 | active_wgp_per_se | uint8_t |
| 0x2D | 1 | active_rb_per_se | uint8_t |
| 0x2E | 1 | active_se | uint8_t |
| 0x2F | 1 | reserved1 | uint8_t |
| 0x30 | 4 | sram_rm_fuses_val | uint32_t |
| 0x34 | 4 | sram_custom_rm_fuses_val | uint32_t |
| 0x38 | 4 | inactive_sa_mask | uint32_t |
| 0x3C | 4 | gc_config | uint32_t |
| 0x40 | 16 | inactive_wgp | uint8_t[16] |
| 0x50 | 16 | inactive_rb | uint8_t[16] |
| 0x60 | 4 | gdfll_as_wait_ctrl_val | uint32_t |
| 0x64 | 4 | gdfll_as_step_ctrl_val | uint32_t |
| 0x68 | 32 | reserved | uint32_t[8] |

#### atom_smu_info_v3_1

struct, 28 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | table_header | atom_common_table_header |
| 0x04 | 1 | smuip_min_ver | uint8_t |
| 0x05 | 1 | smuip_max_ver | uint8_t |
| 0x06 | 1 | smu_rsd1 | uint8_t |
| 0x07 | 1 | gpuclk_ss_mode | uint8_t |
| 0x08 | 2 | sclk_ss_percentage | uint16_t |
| 0x0A | 2 | sclk_ss_rate_10hz | uint16_t |
| 0x0C | 2 | gpuclk_ss_percentage | uint16_t |
| 0x0E | 2 | gpuclk_ss_rate_10hz | uint16_t |
| 0x10 | 4 | core_refclk_10khz | uint32_t |
| 0x14 | 1 | ac_dc_gpio_bit | uint8_t |
| 0x15 | 1 | ac_dc_polarity | uint8_t |
| 0x16 | 1 | vr0hot_gpio_bit | uint8_t |
| 0x17 | 1 | vr0hot_polarity | uint8_t |
| 0x18 | 1 | vr1hot_gpio_bit | uint8_t |
| 0x19 | 1 | vr1hot_polarity | uint8_t |
| 0x1A | 1 | fw_ctf_gpio_bit | uint8_t |
| 0x1B | 1 | fw_ctf_polarity | uint8_t |

#### atom_smu_info_v3_2

struct, 84 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | table_header | atom_common_table_header |
| 0x04 | 1 | smuip_min_ver | uint8_t |
| 0x05 | 1 | smuip_max_ver | uint8_t |
| 0x06 | 1 | smu_rsd1 | uint8_t |
| 0x07 | 1 | gpuclk_ss_mode | uint8_t |
| 0x08 | 2 | sclk_ss_percentage | uint16_t |
| 0x0A | 2 | sclk_ss_rate_10hz | uint16_t |
| 0x0C | 2 | gpuclk_ss_percentage | uint16_t |
| 0x0E | 2 | gpuclk_ss_rate_10hz | uint16_t |
| 0x10 | 4 | core_refclk_10khz | uint32_t |
| 0x14 | 1 | ac_dc_gpio_bit | uint8_t |
| 0x15 | 1 | ac_dc_polarity | uint8_t |
| 0x16 | 1 | vr0hot_gpio_bit | uint8_t |
| 0x17 | 1 | vr0hot_polarity | uint8_t |
| 0x18 | 1 | vr1hot_gpio_bit | uint8_t |
| 0x19 | 1 | vr1hot_polarity | uint8_t |
| 0x1A | 1 | fw_ctf_gpio_bit | uint8_t |
| 0x1B | 1 | fw_ctf_polarity | uint8_t |
| 0x1C | 1 | pcc_gpio_bit | uint8_t |
| 0x1D | 1 | pcc_gpio_polarity | uint8_t |
| 0x1E | 2 | smugoldenoffset | uint16_t |
| 0x20 | 4 | gpupll_vco_freq_10khz | uint32_t |
| 0x24 | 4 | bootup_smnclk_10khz | uint32_t |
| 0x28 | 4 | bootup_socclk_10khz | uint32_t |
| 0x2C | 4 | bootup_mp0clk_10khz | uint32_t |
| 0x30 | 4 | bootup_mp1clk_10khz | uint32_t |
| 0x34 | 4 | bootup_lclk_10khz | uint32_t |
| 0x38 | 4 | bootup_dcefclk_10khz | uint32_t |
| 0x3C | 4 | ctf_threshold_override_value | uint32_t |
| 0x40 | 20 | reserved | uint32_t[5] |

#### atom_smu_info_v3_3

struct, 92 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | table_header | atom_common_table_header |
| 0x04 | 1 | smuip_min_ver | uint8_t |
| 0x05 | 1 | smuip_max_ver | uint8_t |
| 0x06 | 1 | waflclk_ss_mode | uint8_t |
| 0x07 | 1 | gpuclk_ss_mode | uint8_t |
| 0x08 | 2 | sclk_ss_percentage | uint16_t |
| 0x0A | 2 | sclk_ss_rate_10hz | uint16_t |
| 0x0C | 2 | gpuclk_ss_percentage | uint16_t |
| 0x0E | 2 | gpuclk_ss_rate_10hz | uint16_t |
| 0x10 | 4 | core_refclk_10khz | uint32_t |
| 0x14 | 1 | ac_dc_gpio_bit | uint8_t |
| 0x15 | 1 | ac_dc_polarity | uint8_t |
| 0x16 | 1 | vr0hot_gpio_bit | uint8_t |
| 0x17 | 1 | vr0hot_polarity | uint8_t |
| 0x18 | 1 | vr1hot_gpio_bit | uint8_t |
| 0x19 | 1 | vr1hot_polarity | uint8_t |
| 0x1A | 1 | fw_ctf_gpio_bit | uint8_t |
| 0x1B | 1 | fw_ctf_polarity | uint8_t |
| 0x1C | 1 | pcc_gpio_bit | uint8_t |
| 0x1D | 1 | pcc_gpio_polarity | uint8_t |
| 0x1E | 2 | smugoldenoffset | uint16_t |
| 0x20 | 4 | gpupll_vco_freq_10khz | uint32_t |
| 0x24 | 4 | bootup_smnclk_10khz | uint32_t |
| 0x28 | 4 | bootup_socclk_10khz | uint32_t |
| 0x2C | 4 | bootup_mp0clk_10khz | uint32_t |
| 0x30 | 4 | bootup_mp1clk_10khz | uint32_t |
| 0x34 | 4 | bootup_lclk_10khz | uint32_t |
| 0x38 | 4 | bootup_dcefclk_10khz | uint32_t |
| 0x3C | 4 | ctf_threshold_override_value | uint32_t |
| 0x40 | 4 | syspll3_0_vco_freq_10khz | uint32_t |
| 0x44 | 4 | syspll3_1_vco_freq_10khz | uint32_t |
| 0x48 | 4 | bootup_fclk_10khz | uint32_t |
| 0x4C | 4 | bootup_waflclk_10khz | uint32_t |
| 0x50 | 4 | smu_info_caps | uint32_t |
| 0x54 | 2 | waflclk_ss_percentage | uint16_t |
| 0x56 | 2 | smuinitoffset | uint16_t |
| 0x58 | 4 | reserved | uint32_t |

#### atom_smu_info_v3_5

struct, 240 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | table_header | atom_common_table_header |
| 0x04 | 1 | smuip_min_ver | uint8_t |
| 0x05 | 1 | smuip_max_ver | uint8_t |
| 0x06 | 1 | waflclk_ss_mode | uint8_t |
| 0x07 | 1 | gpuclk_ss_mode | uint8_t |
| 0x08 | 2 | sclk_ss_percentage | uint16_t |
| 0x0A | 2 | sclk_ss_rate_10hz | uint16_t |
| 0x0C | 2 | gpuclk_ss_percentage | uint16_t |
| 0x0E | 2 | gpuclk_ss_rate_10hz | uint16_t |
| 0x10 | 4 | core_refclk_10khz | uint32_t |
| 0x14 | 4 | syspll0_1_vco_freq_10khz | uint32_t |
| 0x18 | 4 | syspll0_2_vco_freq_10khz | uint32_t |
| 0x1C | 1 | pcc_gpio_bit | uint8_t |
| 0x1D | 1 | pcc_gpio_polarity | uint8_t |
| 0x1E | 2 | smugoldenoffset | uint16_t |
| 0x20 | 4 | syspll0_0_vco_freq_10khz | uint32_t |
| 0x24 | 4 | bootup_smnclk_10khz | uint32_t |
| 0x28 | 4 | bootup_socclk_10khz | uint32_t |
| 0x2C | 4 | bootup_mp0clk_10khz | uint32_t |
| 0x30 | 4 | bootup_mp1clk_10khz | uint32_t |
| 0x34 | 4 | bootup_lclk_10khz | uint32_t |
| 0x38 | 4 | bootup_dcefclk_10khz | uint32_t |
| 0x3C | 4 | ctf_threshold_override_value | uint32_t |
| 0x40 | 4 | syspll3_0_vco_freq_10khz | uint32_t |
| 0x44 | 4 | syspll3_1_vco_freq_10khz | uint32_t |
| 0x48 | 4 | bootup_fclk_10khz | uint32_t |
| 0x4C | 4 | bootup_waflclk_10khz | uint32_t |
| 0x50 | 4 | smu_info_caps | uint32_t |
| 0x54 | 2 | waflclk_ss_percentage | uint16_t |
| 0x56 | 2 | smuinitoffset | uint16_t |
| 0x58 | 4 | bootup_dprefclk_10khz | uint32_t |
| 0x5C | 4 | bootup_usbclk_10khz | uint32_t |
| 0x60 | 4 | smb_slave_address | uint32_t |
| 0x64 | 4 | cg_fdo_ctrl0_val | uint32_t |
| 0x68 | 4 | cg_fdo_ctrl1_val | uint32_t |
| 0x6C | 4 | cg_fdo_ctrl2_val | uint32_t |
| 0x70 | 4 | gdfll_as_wait_ctrl_val | uint32_t |
| 0x74 | 4 | gdfll_as_step_ctrl_val | uint32_t |
| 0x78 | 4 | bootup_dtbclk_10khz | uint32_t |
| 0x7C | 4 | fclk_syspll_refclk_10khz | uint32_t |
| 0x80 | 4 | smusvi_svc0_val | uint32_t |
| 0x84 | 4 | smusvi_svc1_val | uint32_t |
| 0x88 | 4 | smusvi_svd0_val | uint32_t |
| 0x8C | 4 | smusvi_svd1_val | uint32_t |
| 0x90 | 4 | smusvi_svt0_val | uint32_t |
| 0x94 | 4 | smusvi_svt1_val | uint32_t |
| 0x98 | 4 | cg_tach_ctrl_val | uint32_t |
| 0x9C | 4 | cg_pump_ctrl1_val | uint32_t |
| 0xA0 | 4 | cg_pump_tach_ctrl_val | uint32_t |
| 0xA4 | 4 | thm_ctf_delay_val | uint32_t |
| 0xA8 | 4 | thm_thermal_int_ctrl_val | uint32_t |
| 0xAC | 4 | thm_tmon_config_val | uint32_t |
| 0xB0 | 64 | reserved | uint32_t[16] |

#### atom_smu_info_v3_6

struct, 240 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | table_header | atom_common_table_header |
| 0x04 | 1 | smuip_min_ver | uint8_t |
| 0x05 | 1 | smuip_max_ver | uint8_t |
| 0x06 | 1 | waflclk_ss_mode | uint8_t |
| 0x07 | 1 | gpuclk_ss_mode | uint8_t |
| 0x08 | 2 | sclk_ss_percentage | uint16_t |
| 0x0A | 2 | sclk_ss_rate_10hz | uint16_t |
| 0x0C | 2 | gpuclk_ss_percentage | uint16_t |
| 0x0E | 2 | gpuclk_ss_rate_10hz | uint16_t |
| 0x10 | 4 | core_refclk_10khz | uint32_t |
| 0x14 | 4 | syspll0_1_vco_freq_10khz | uint32_t |
| 0x18 | 4 | syspll0_2_vco_freq_10khz | uint32_t |
| 0x1C | 1 | pcc_gpio_bit | uint8_t |
| 0x1D | 1 | pcc_gpio_polarity | uint8_t |
| 0x1E | 2 | smugoldenoffset | uint16_t |
| 0x20 | 4 | syspll0_0_vco_freq_10khz | uint32_t |
| 0x24 | 4 | bootup_smnclk_10khz | uint32_t |
| 0x28 | 4 | bootup_socclk_10khz | uint32_t |
| 0x2C | 4 | bootup_mp0clk_10khz | uint32_t |
| 0x30 | 4 | bootup_mp1clk_10khz | uint32_t |
| 0x34 | 4 | bootup_lclk_10khz | uint32_t |
| 0x38 | 4 | bootup_dxioclk_10khz | uint32_t |
| 0x3C | 4 | ctf_threshold_override_value | uint32_t |
| 0x40 | 4 | syspll3_0_vco_freq_10khz | uint32_t |
| 0x44 | 4 | syspll3_1_vco_freq_10khz | uint32_t |
| 0x48 | 4 | bootup_fclk_10khz | uint32_t |
| 0x4C | 4 | bootup_waflclk_10khz | uint32_t |
| 0x50 | 4 | smu_info_caps | uint32_t |
| 0x54 | 2 | waflclk_ss_percentage | uint16_t |
| 0x56 | 2 | smuinitoffset | uint16_t |
| 0x58 | 4 | bootup_gfxavsclk_10khz | uint32_t |
| 0x5C | 4 | bootup_mpioclk_10khz | uint32_t |
| 0x60 | 4 | smb_slave_address | uint32_t |
| 0x64 | 4 | cg_fdo_ctrl0_val | uint32_t |
| 0x68 | 4 | cg_fdo_ctrl1_val | uint32_t |
| 0x6C | 4 | cg_fdo_ctrl2_val | uint32_t |
| 0x70 | 4 | gdfll_as_wait_ctrl_val | uint32_t |
| 0x74 | 4 | gdfll_as_step_ctrl_val | uint32_t |
| 0x78 | 4 | reserved_clk | uint32_t |
| 0x7C | 4 | fclk_syspll_refclk_10khz | uint32_t |
| 0x80 | 4 | smusvi_svc0_val | uint32_t |
| 0x84 | 4 | smusvi_svc1_val | uint32_t |
| 0x88 | 4 | smusvi_svd0_val | uint32_t |
| 0x8C | 4 | smusvi_svd1_val | uint32_t |
| 0x90 | 4 | smusvi_svt0_val | uint32_t |
| 0x94 | 4 | smusvi_svt1_val | uint32_t |
| 0x98 | 4 | cg_tach_ctrl_val | uint32_t |
| 0x9C | 4 | cg_pump_ctrl1_val | uint32_t |
| 0xA0 | 4 | cg_pump_tach_ctrl_val | uint32_t |
| 0xA4 | 4 | thm_ctf_delay_val | uint32_t |
| 0xA8 | 4 | thm_thermal_int_ctrl_val | uint32_t |
| 0xAC | 4 | thm_tmon_config_val | uint32_t |
| 0xB0 | 4 | bootup_vclk_10khz | uint32_t |
| 0xB4 | 4 | bootup_dclk_10khz | uint32_t |
| 0xB8 | 4 | smu_gpiopad_pu_en_val | uint32_t |
| 0xBC | 4 | smu_gpiopad_pd_en_val | uint32_t |
| 0xC0 | 48 | reserved | uint32_t[12] |

#### atom_smu_info_v4_0

struct, 288 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | table_header | atom_common_table_header |
| 0x04 | 4 | bootup_gfxclk_bypass_10khz | uint32_t |
| 0x08 | 4 | bootup_usrclk_10khz | uint32_t |
| 0x0C | 4 | bootup_csrclk_10khz | uint32_t |
| 0x10 | 4 | core_refclk_10khz | uint32_t |
| 0x14 | 4 | syspll1_vco_freq_10khz | uint32_t |
| 0x18 | 4 | syspll2_vco_freq_10khz | uint32_t |
| 0x1C | 1 | pcc_gpio_bit | uint8_t |
| 0x1D | 1 | pcc_gpio_polarity | uint8_t |
| 0x1E | 2 | bootup_vddusr_mv | uint16_t |
| 0x20 | 4 | syspll0_vco_freq_10khz | uint32_t |
| 0x24 | 4 | bootup_smnclk_10khz | uint32_t |
| 0x28 | 4 | bootup_socclk_10khz | uint32_t |
| 0x2C | 4 | bootup_mp0clk_10khz | uint32_t |
| 0x30 | 4 | bootup_mp1clk_10khz | uint32_t |
| 0x34 | 4 | bootup_lclk_10khz | uint32_t |
| 0x38 | 4 | bootup_dcefclk_10khz | uint32_t |
| 0x3C | 4 | ctf_threshold_override_value | uint32_t |
| 0x40 | 4 | syspll3_vco_freq_10khz | uint32_t |
| 0x44 | 4 | mm_syspll_vco_freq_10khz | uint32_t |
| 0x48 | 4 | bootup_fclk_10khz | uint32_t |
| 0x4C | 4 | bootup_waflclk_10khz | uint32_t |
| 0x50 | 4 | smu_info_caps | uint32_t |
| 0x54 | 2 | waflclk_ss_percentage | uint16_t |
| 0x56 | 2 | smuinitoffset | uint16_t |
| 0x58 | 4 | bootup_dprefclk_10khz | uint32_t |
| 0x5C | 4 | bootup_usbclk_10khz | uint32_t |
| 0x60 | 4 | smb_slave_address | uint32_t |
| 0x64 | 4 | cg_fdo_ctrl0_val | uint32_t |
| 0x68 | 4 | cg_fdo_ctrl1_val | uint32_t |
| 0x6C | 4 | cg_fdo_ctrl2_val | uint32_t |
| 0x70 | 4 | gdfll_as_wait_ctrl_val | uint32_t |
| 0x74 | 4 | gdfll_as_step_ctrl_val | uint32_t |
| 0x78 | 4 | bootup_dtbclk_10khz | uint32_t |
| 0x7C | 4 | fclk_syspll_refclk_10khz | uint32_t |
| 0x80 | 4 | smusvi_svc0_val | uint32_t |
| 0x84 | 4 | smusvi_svc1_val | uint32_t |
| 0x88 | 4 | smusvi_svd0_val | uint32_t |
| 0x8C | 4 | smusvi_svd1_val | uint32_t |
| 0x90 | 4 | smusvi_svt0_val | uint32_t |
| 0x94 | 4 | smusvi_svt1_val | uint32_t |
| 0x98 | 4 | cg_tach_ctrl_val | uint32_t |
| 0x9C | 4 | cg_pump_ctrl1_val | uint32_t |
| 0xA0 | 4 | cg_pump_tach_ctrl_val | uint32_t |
| 0xA4 | 4 | thm_ctf_delay_val | uint32_t |
| 0xA8 | 4 | thm_thermal_int_ctrl_val | uint32_t |
| 0xAC | 4 | thm_tmon_config_val | uint32_t |
| 0xB0 | 4 | smbus_timing_cntrl0_val | uint32_t |
| 0xB4 | 4 | smbus_timing_cntrl1_val | uint32_t |
| 0xB8 | 4 | smbus_timing_cntrl2_val | uint32_t |
| 0xBC | 4 | pwr_disp_timer_global_control_val | uint32_t |
| 0xC0 | 4 | bootup_mpioclk_10khz | uint32_t |
| 0xC4 | 4 | bootup_dclk0_10khz | uint32_t |
| 0xC8 | 4 | bootup_vclk0_10khz | uint32_t |
| 0xCC | 4 | bootup_dclk1_10khz | uint32_t |
| 0xD0 | 4 | bootup_vclk1_10khz | uint32_t |
| 0xD4 | 4 | bootup_baco400clk_10khz | uint32_t |
| 0xD8 | 4 | bootup_baco1200clk_bypass_10khz | uint32_t |
| 0xDC | 4 | bootup_baco700clk_bypass_10khz | uint32_t |
| 0xE0 | 64 | reserved | uint32_t[16] |

#### atom_smc_dpm_info_v4_1

struct, 112 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | table_header | atom_common_table_header |
| 0x04 | 1 | liquid1_i2c_address | uint8_t |
| 0x05 | 1 | liquid2_i2c_address | uint8_t |
| 0x06 | 1 | vr_i2c_address | uint8_t |
| 0x07 | 1 | plx_i2c_address | uint8_t |
| 0x08 | 1 | liquid_i2c_linescl | uint8_t |
| 0x09 | 1 | liquid_i2c_linesda | uint8_t |
| 0x0A | 1 | vr_i2c_linescl | uint8_t |
| 0x0B | 1 | vr_i2c_linesda | uint8_t |
| 0x0C | 1 | plx_i2c_linescl | uint8_t |
| 0x0D | 1 | plx_i2c_linesda | uint8_t |
| 0x0E | 1 | vrsensorpresent | uint8_t |
| 0x0F | 1 | liquidsensorpresent | uint8_t |
| 0x10 | 2 | maxvoltagestepgfx | uint16_t |
| 0x12 | 2 | maxvoltagestepsoc | uint16_t |
| 0x14 | 1 | vddgfxvrmapping | uint8_t |
| 0x15 | 1 | vddsocvrmapping | uint8_t |
| 0x16 | 1 | vddmem0vrmapping | uint8_t |
| 0x17 | 1 | vddmem1vrmapping | uint8_t |
| 0x18 | 1 | gfxulvphasesheddingmask | uint8_t |
| 0x19 | 1 | soculvphasesheddingmask | uint8_t |
| 0x1A | 2 | padding8_v | uint8_t[2] |
| 0x1C | 2 | gfxmaxcurrent | uint16_t |
| 0x1E | 1 | gfxoffset | uint8_t |
| 0x1F | 1 | padding_telemetrygfx | uint8_t |
| 0x20 | 2 | socmaxcurrent | uint16_t |
| 0x22 | 1 | socoffset | uint8_t |
| 0x23 | 1 | padding_telemetrysoc | uint8_t |
| 0x24 | 2 | mem0maxcurrent | uint16_t |
| 0x26 | 1 | mem0offset | uint8_t |
| 0x27 | 1 | padding_telemetrymem0 | uint8_t |
| 0x28 | 2 | mem1maxcurrent | uint16_t |
| 0x2A | 1 | mem1offset | uint8_t |
| 0x2B | 1 | padding_telemetrymem1 | uint8_t |
| 0x2C | 1 | acdcgpio | uint8_t |
| 0x2D | 1 | acdcpolarity | uint8_t |
| 0x2E | 1 | vr0hotgpio | uint8_t |
| 0x2F | 1 | vr0hotpolarity | uint8_t |
| 0x30 | 1 | vr1hotgpio | uint8_t |
| 0x31 | 1 | vr1hotpolarity | uint8_t |
| 0x32 | 1 | padding1 | uint8_t |
| 0x33 | 1 | padding2 | uint8_t |
| 0x34 | 1 | ledpin0 | uint8_t |
| 0x35 | 1 | ledpin1 | uint8_t |
| 0x36 | 1 | ledpin2 | uint8_t |
| 0x37 | 1 | padding8_4 | uint8_t |
| 0x38 | 1 | pllgfxclkspreadenabled | uint8_t |
| 0x39 | 1 | pllgfxclkspreadpercent | uint8_t |
| 0x3A | 2 | pllgfxclkspreadfreq | uint16_t |
| 0x3C | 1 | uclkspreadenabled | uint8_t |
| 0x3D | 1 | uclkspreadpercent | uint8_t |
| 0x3E | 2 | uclkspreadfreq | uint16_t |
| 0x40 | 1 | socclkspreadenabled | uint8_t |
| 0x41 | 1 | socclkspreadpercent | uint8_t |
| 0x42 | 2 | socclkspreadfreq | uint16_t |
| 0x44 | 1 | acggfxclkspreadenabled | uint8_t |
| 0x45 | 1 | acggfxclkspreadpercent | uint8_t |
| 0x46 | 2 | acggfxclkspreadfreq | uint16_t |
| 0x48 | 1 | Vr2_I2C_address | uint8_t |
| 0x49 | 3 | padding_vr2 | uint8_t[3] |
| 0x4C | 36 | boardreserved | uint32_t[9] |

#### atom_smc_dpm_info_v4_3

struct, 112 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | table_header | atom_common_table_header |
| 0x04 | 1 | liquid1_i2c_address | uint8_t |
| 0x05 | 1 | liquid2_i2c_address | uint8_t |
| 0x06 | 1 | vr_i2c_address | uint8_t |
| 0x07 | 1 | plx_i2c_address | uint8_t |
| 0x08 | 1 | liquid_i2c_linescl | uint8_t |
| 0x09 | 1 | liquid_i2c_linesda | uint8_t |
| 0x0A | 1 | vr_i2c_linescl | uint8_t |
| 0x0B | 1 | vr_i2c_linesda | uint8_t |
| 0x0C | 1 | plx_i2c_linescl | uint8_t |
| 0x0D | 1 | plx_i2c_linesda | uint8_t |
| 0x0E | 1 | vrsensorpresent | uint8_t |
| 0x0F | 1 | liquidsensorpresent | uint8_t |
| 0x10 | 2 | maxvoltagestepgfx | uint16_t |
| 0x12 | 2 | maxvoltagestepsoc | uint16_t |
| 0x14 | 1 | vddgfxvrmapping | uint8_t |
| 0x15 | 1 | vddsocvrmapping | uint8_t |
| 0x16 | 1 | vddmem0vrmapping | uint8_t |
| 0x17 | 1 | vddmem1vrmapping | uint8_t |
| 0x18 | 1 | gfxulvphasesheddingmask | uint8_t |
| 0x19 | 1 | soculvphasesheddingmask | uint8_t |
| 0x1A | 1 | externalsensorpresent | uint8_t |
| 0x1B | 1 | padding8_v | uint8_t |
| 0x1C | 2 | gfxmaxcurrent | uint16_t |
| 0x1E | 1 | gfxoffset | uint8_t |
| 0x1F | 1 | padding_telemetrygfx | uint8_t |
| 0x20 | 2 | socmaxcurrent | uint16_t |
| 0x22 | 1 | socoffset | uint8_t |
| 0x23 | 1 | padding_telemetrysoc | uint8_t |
| 0x24 | 2 | mem0maxcurrent | uint16_t |
| 0x26 | 1 | mem0offset | uint8_t |
| 0x27 | 1 | padding_telemetrymem0 | uint8_t |
| 0x28 | 2 | mem1maxcurrent | uint16_t |
| 0x2A | 1 | mem1offset | uint8_t |
| 0x2B | 1 | padding_telemetrymem1 | uint8_t |
| 0x2C | 1 | acdcgpio | uint8_t |
| 0x2D | 1 | acdcpolarity | uint8_t |
| 0x2E | 1 | vr0hotgpio | uint8_t |
| 0x2F | 1 | vr0hotpolarity | uint8_t |
| 0x30 | 1 | vr1hotgpio | uint8_t |
| 0x31 | 1 | vr1hotpolarity | uint8_t |
| 0x32 | 1 | padding1 | uint8_t |
| 0x33 | 1 | padding2 | uint8_t |
| 0x34 | 1 | ledpin0 | uint8_t |
| 0x35 | 1 | ledpin1 | uint8_t |
| 0x36 | 1 | ledpin2 | uint8_t |
| 0x37 | 1 | padding8_4 | uint8_t |
| 0x38 | 1 | pllgfxclkspreadenabled | uint8_t |
| 0x39 | 1 | pllgfxclkspreadpercent | uint8_t |
| 0x3A | 2 | pllgfxclkspreadfreq | uint16_t |
| 0x3C | 1 | uclkspreadenabled | uint8_t |
| 0x3D | 1 | uclkspreadpercent | uint8_t |
| 0x3E | 2 | uclkspreadfreq | uint16_t |
| 0x40 | 1 | fclkspreadenabled | uint8_t |
| 0x41 | 1 | fclkspreadpercent | uint8_t |
| 0x42 | 2 | fclkspreadfreq | uint16_t |
| 0x44 | 1 | fllgfxclkspreadenabled | uint8_t |
| 0x45 | 1 | fllgfxclkspreadpercent | uint8_t |
| 0x46 | 2 | fllgfxclkspreadfreq | uint16_t |
| 0x48 | 40 | boardreserved | uint32_t[10] |

#### smudpm_i2ccontrollerconfig_t

struct, 28 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | enabled | uint32_t |
| 0x04 | 4 | slaveaddress | uint32_t |
| 0x08 | 4 | controllerport | uint32_t |
| 0x0C | 4 | controllername | uint32_t |
| 0x10 | 4 | thermalthrottler | uint32_t |
| 0x14 | 4 | i2cprotocol | uint32_t |
| 0x18 | 4 | i2cspeed | uint32_t |

#### atom_smc_dpm_info_v4_4

struct, 308 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | table_header | atom_common_table_header |
| 0x04 | 12 | i2c_padding | uint32_t[3] |
| 0x10 | 2 | maxvoltagestepgfx | uint16_t |
| 0x12 | 2 | maxvoltagestepsoc | uint16_t |
| 0x14 | 1 | vddgfxvrmapping | uint8_t |
| 0x15 | 1 | vddsocvrmapping | uint8_t |
| 0x16 | 1 | vddmem0vrmapping | uint8_t |
| 0x17 | 1 | vddmem1vrmapping | uint8_t |
| 0x18 | 1 | gfxulvphasesheddingmask | uint8_t |
| 0x19 | 1 | soculvphasesheddingmask | uint8_t |
| 0x1A | 1 | externalsensorpresent | uint8_t |
| 0x1B | 1 | padding8_v | uint8_t |
| 0x1C | 2 | gfxmaxcurrent | uint16_t |
| 0x1E | 1 | gfxoffset | uint8_t |
| 0x1F | 1 | padding_telemetrygfx | uint8_t |
| 0x20 | 2 | socmaxcurrent | uint16_t |
| 0x22 | 1 | socoffset | uint8_t |
| 0x23 | 1 | padding_telemetrysoc | uint8_t |
| 0x24 | 2 | mem0maxcurrent | uint16_t |
| 0x26 | 1 | mem0offset | uint8_t |
| 0x27 | 1 | padding_telemetrymem0 | uint8_t |
| 0x28 | 2 | mem1maxcurrent | uint16_t |
| 0x2A | 1 | mem1offset | uint8_t |
| 0x2B | 1 | padding_telemetrymem1 | uint8_t |
| 0x2C | 1 | acdcgpio | uint8_t |
| 0x2D | 1 | acdcpolarity | uint8_t |
| 0x2E | 1 | vr0hotgpio | uint8_t |
| 0x2F | 1 | vr0hotpolarity | uint8_t |
| 0x30 | 1 | vr1hotgpio | uint8_t |
| 0x31 | 1 | vr1hotpolarity | uint8_t |
| 0x32 | 1 | padding1 | uint8_t |
| 0x33 | 1 | padding2 | uint8_t |
| 0x34 | 1 | ledpin0 | uint8_t |
| 0x35 | 1 | ledpin1 | uint8_t |
| 0x36 | 1 | ledpin2 | uint8_t |
| 0x37 | 1 | padding8_4 | uint8_t |
| 0x38 | 1 | pllgfxclkspreadenabled | uint8_t |
| 0x39 | 1 | pllgfxclkspreadpercent | uint8_t |
| 0x3A | 2 | pllgfxclkspreadfreq | uint16_t |
| 0x3C | 1 | uclkspreadenabled | uint8_t |
| 0x3D | 1 | uclkspreadpercent | uint8_t |
| 0x3E | 2 | uclkspreadfreq | uint16_t |
| 0x40 | 1 | fclkspreadenabled | uint8_t |
| 0x41 | 1 | fclkspreadpercent | uint8_t |
| 0x42 | 2 | fclkspreadfreq | uint16_t |
| 0x44 | 1 | fllgfxclkspreadenabled | uint8_t |
| 0x45 | 1 | fllgfxclkspreadpercent | uint8_t |
| 0x46 | 2 | fllgfxclkspreadfreq | uint16_t |
| 0x48 | 196 | i2ccontrollers | smudpm_i2ccontrollerconfig_t[7] |
| 0x10C | 40 | boardreserved | uint32_t[10] |

#### smudpm_i2c_controller_config_v2

struct, 12 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | Enabled | uint8_t |
| 0x01 | 1 | Speed | uint8_t |
| 0x02 | 2 | Padding | uint8_t[2] |
| 0x04 | 4 | SlaveAddress | uint32_t |
| 0x08 | 1 | ControllerPort | uint8_t |
| 0x09 | 1 | ControllerName | uint8_t |
| 0x0A | 1 | ThermalThrotter | uint8_t |
| 0x0B | 1 | I2cProtocol | uint8_t |

#### atom_smc_dpm_info_v4_5

struct, 200 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | table_header | atom_common_table_header |
| 0x04 | 96 | I2cControllers | smudpm_i2c_controller_config_v2[8] |
| 0x64 | 2 | MaxVoltageStepGfx | uint16_t |
| 0x66 | 2 | MaxVoltageStepSoc | uint16_t |
| 0x68 | 1 | VddGfxVrMapping | uint8_t |
| 0x69 | 1 | VddSocVrMapping | uint8_t |
| 0x6A | 1 | VddMem0VrMapping | uint8_t |
| 0x6B | 1 | VddMem1VrMapping | uint8_t |
| 0x6C | 1 | GfxUlvPhaseSheddingMask | uint8_t |
| 0x6D | 1 | SocUlvPhaseSheddingMask | uint8_t |
| 0x6E | 1 | ExternalSensorPresent | uint8_t |
| 0x6F | 1 | Padding8_V | uint8_t |
| 0x70 | 2 | GfxMaxCurrent | uint16_t |
| 0x72 | 1 | GfxOffset | uint8_t |
| 0x73 | 1 | Padding_TelemetryGfx | uint8_t |
| 0x74 | 2 | SocMaxCurrent | uint16_t |
| 0x76 | 1 | SocOffset | uint8_t |
| 0x77 | 1 | Padding_TelemetrySoc | uint8_t |
| 0x78 | 2 | Mem0MaxCurrent | uint16_t |
| 0x7A | 1 | Mem0Offset | uint8_t |
| 0x7B | 1 | Padding_TelemetryMem0 | uint8_t |
| 0x7C | 2 | Mem1MaxCurrent | uint16_t |
| 0x7E | 1 | Mem1Offset | uint8_t |
| 0x7F | 1 | Padding_TelemetryMem1 | uint8_t |
| 0x80 | 1 | AcDcGpio | uint8_t |
| 0x81 | 1 | AcDcPolarity | uint8_t |
| 0x82 | 1 | VR0HotGpio | uint8_t |
| 0x83 | 1 | VR0HotPolarity | uint8_t |
| 0x84 | 1 | VR1HotGpio | uint8_t |
| 0x85 | 1 | VR1HotPolarity | uint8_t |
| 0x86 | 1 | GthrGpio | uint8_t |
| 0x87 | 1 | GthrPolarity | uint8_t |
| 0x88 | 1 | LedPin0 | uint8_t |
| 0x89 | 1 | LedPin1 | uint8_t |
| 0x8A | 1 | LedPin2 | uint8_t |
| 0x8B | 1 | padding8_4 | uint8_t |
| 0x8C | 1 | PllGfxclkSpreadEnabled | uint8_t |
| 0x8D | 1 | PllGfxclkSpreadPercent | uint8_t |
| 0x8E | 2 | PllGfxclkSpreadFreq | uint16_t |
| 0x90 | 1 | DfllGfxclkSpreadEnabled | uint8_t |
| 0x91 | 1 | DfllGfxclkSpreadPercent | uint8_t |
| 0x92 | 2 | DfllGfxclkSpreadFreq | uint16_t |
| 0x94 | 1 | UclkSpreadEnabled | uint8_t |
| 0x95 | 1 | UclkSpreadPercent | uint8_t |
| 0x96 | 2 | UclkSpreadFreq | uint16_t |
| 0x98 | 1 | SoclkSpreadEnabled | uint8_t |
| 0x99 | 1 | SocclkSpreadPercent | uint8_t |
| 0x9A | 2 | SocclkSpreadFreq | uint16_t |
| 0x9C | 2 | TotalBoardPower | uint16_t |
| 0x9E | 2 | BoardPadding | uint16_t |
| 0xA0 | 4 | MvddRatio | uint32_t |
| 0xA4 | 36 | BoardReserved | uint32_t[9] |

#### atom_smc_dpm_info_v4_6

struct, 236 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | table_header | atom_common_table_header |
| 0x04 | 12 | i2c_padding | uint32_t[3] |
| 0x10 | 2 | maxvoltagestepgfx | uint16_t |
| 0x12 | 2 | maxvoltagestepsoc | uint16_t |
| 0x14 | 1 | vddgfxvrmapping | uint8_t |
| 0x15 | 1 | vddsocvrmapping | uint8_t |
| 0x16 | 1 | vddmemvrmapping | uint8_t |
| 0x17 | 1 | boardvrmapping | uint8_t |
| 0x18 | 1 | gfxulvphasesheddingmask | uint8_t |
| 0x19 | 1 | externalsensorpresent | uint8_t |
| 0x1A | 2 | padding8_v | uint8_t[2] |
| 0x1C | 2 | gfxmaxcurrent | uint16_t |
| 0x1E | 1 | gfxoffset | uint8_t |
| 0x1F | 1 | padding_telemetrygfx | uint8_t |
| 0x20 | 2 | socmaxcurrent | uint16_t |
| 0x22 | 1 | socoffset | uint8_t |
| 0x23 | 1 | padding_telemetrysoc | uint8_t |
| 0x24 | 2 | memmaxcurrent | uint16_t |
| 0x26 | 1 | memoffset | uint8_t |
| 0x27 | 1 | padding_telemetrymem | uint8_t |
| 0x28 | 2 | boardmaxcurrent | uint16_t |
| 0x2A | 1 | boardoffset | uint8_t |
| 0x2B | 1 | padding_telemetryboardinput | uint8_t |
| 0x2C | 1 | vr0hotgpio | uint8_t |
| 0x2D | 1 | vr0hotpolarity | uint8_t |
| 0x2E | 1 | vr1hotgpio | uint8_t |
| 0x2F | 1 | vr1hotpolarity | uint8_t |
| 0x30 | 1 | pllgfxclkspreadenabled | uint8_t |
| 0x31 | 1 | pllgfxclkspreadpercent | uint8_t |
| 0x32 | 2 | pllgfxclkspreadfreq | uint16_t |
| 0x34 | 1 | uclkspreadenabled | uint8_t |
| 0x35 | 1 | uclkspreadpercent | uint8_t |
| 0x36 | 2 | uclkspreadfreq | uint16_t |
| 0x38 | 1 | fclkspreadenabled | uint8_t |
| 0x39 | 1 | fclkspreadpercent | uint8_t |
| 0x3A | 2 | fclkspreadfreq | uint16_t |
| 0x3C | 1 | fllgfxclkspreadenabled | uint8_t |
| 0x3D | 1 | fllgfxclkspreadpercent | uint8_t |
| 0x3E | 2 | fllgfxclkspreadfreq | uint16_t |
| 0x40 | 96 | i2ccontrollers | smudpm_i2c_controller_config_v2[8] |
| 0xA0 | 4 | memorychannelenabled | uint32_t |
| 0xA4 | 1 | drambitwidth | uint8_t |
| 0xA5 | 3 | paddingmem | uint8_t[3] |
| 0xA8 | 2 | totalboardpower | uint16_t |
| 0xAA | 2 | boardpadding | uint16_t |
| 0xAC | 4 | xgmilinkspeed | uint8_t[4] |
| 0xB0 | 4 | xgmilinkwidth | uint8_t[4] |
| 0xB4 | 8 | xgmifclkfreq | uint16_t[4] |
| 0xBC | 8 | xgmisocvoltage | uint16_t[4] |
| 0xC4 | 40 | boardreserved | uint32_t[10] |

#### atom_smc_dpm_info_v4_7

struct, 200 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | table_header | atom_common_table_header |
| 0x04 | 96 | I2cControllers | smudpm_i2c_controller_config_v2[8] |
| 0x64 | 2 | MaxVoltageStepGfx | uint16_t |
| 0x66 | 2 | MaxVoltageStepSoc | uint16_t |
| 0x68 | 1 | VddGfxVrMapping | uint8_t |
| 0x69 | 1 | VddSocVrMapping | uint8_t |
| 0x6A | 1 | VddMem0VrMapping | uint8_t |
| 0x6B | 1 | VddMem1VrMapping | uint8_t |
| 0x6C | 1 | GfxUlvPhaseSheddingMask | uint8_t |
| 0x6D | 1 | SocUlvPhaseSheddingMask | uint8_t |
| 0x6E | 1 | ExternalSensorPresent | uint8_t |
| 0x6F | 1 | Padding8_V | uint8_t |
| 0x70 | 2 | GfxMaxCurrent | uint16_t |
| 0x72 | 1 | GfxOffset | uint8_t |
| 0x73 | 1 | Padding_TelemetryGfx | uint8_t |
| 0x74 | 2 | SocMaxCurrent | uint16_t |
| 0x76 | 1 | SocOffset | uint8_t |
| 0x77 | 1 | Padding_TelemetrySoc | uint8_t |
| 0x78 | 2 | Mem0MaxCurrent | uint16_t |
| 0x7A | 1 | Mem0Offset | uint8_t |
| 0x7B | 1 | Padding_TelemetryMem0 | uint8_t |
| 0x7C | 2 | Mem1MaxCurrent | uint16_t |
| 0x7E | 1 | Mem1Offset | uint8_t |
| 0x7F | 1 | Padding_TelemetryMem1 | uint8_t |
| 0x80 | 1 | AcDcGpio | uint8_t |
| 0x81 | 1 | AcDcPolarity | uint8_t |
| 0x82 | 1 | VR0HotGpio | uint8_t |
| 0x83 | 1 | VR0HotPolarity | uint8_t |
| 0x84 | 1 | VR1HotGpio | uint8_t |
| 0x85 | 1 | VR1HotPolarity | uint8_t |
| 0x86 | 1 | GthrGpio | uint8_t |
| 0x87 | 1 | GthrPolarity | uint8_t |
| 0x88 | 1 | LedPin0 | uint8_t |
| 0x89 | 1 | LedPin1 | uint8_t |
| 0x8A | 1 | LedPin2 | uint8_t |
| 0x8B | 1 | padding8_4 | uint8_t |
| 0x8C | 1 | PllGfxclkSpreadEnabled | uint8_t |
| 0x8D | 1 | PllGfxclkSpreadPercent | uint8_t |
| 0x8E | 2 | PllGfxclkSpreadFreq | uint16_t |
| 0x90 | 1 | DfllGfxclkSpreadEnabled | uint8_t |
| 0x91 | 1 | DfllGfxclkSpreadPercent | uint8_t |
| 0x92 | 2 | DfllGfxclkSpreadFreq | uint16_t |
| 0x94 | 1 | UclkSpreadEnabled | uint8_t |
| 0x95 | 1 | UclkSpreadPercent | uint8_t |
| 0x96 | 2 | UclkSpreadFreq | uint16_t |
| 0x98 | 1 | SoclkSpreadEnabled | uint8_t |
| 0x99 | 1 | SocclkSpreadPercent | uint8_t |
| 0x9A | 2 | SocclkSpreadFreq | uint16_t |
| 0x9C | 2 | TotalBoardPower | uint16_t |
| 0x9E | 2 | BoardPadding | uint16_t |
| 0xA0 | 4 | MvddRatio | uint32_t |
| 0xA4 | 1 | GpioI2cScl | uint8_t |
| 0xA5 | 1 | GpioI2cSda | uint8_t |
| 0xA6 | 2 | GpioPadding | uint16_t |
| 0xA8 | 1 | LedPin3 | uint8_t |
| 0xA9 | 1 | LedPin4 | uint8_t |
| 0xAA | 2 | LedEnableMask | uint16_t |
| 0xAC | 4 | PowerLimitScalar | uint8_t[4] |
| 0xB0 | 1 | MvddUlvPhaseSheddingMask | uint8_t |
| 0xB1 | 1 | VddciUlvPhaseSheddingMask | uint8_t |
| 0xB2 | 1 | Padding8_Psi1 | uint8_t |
| 0xB3 | 1 | Padding8_Psi2 | uint8_t |
| 0xB4 | 20 | BoardReserved | uint32_t[5] |

#### smudpm_i2c_controller_config_v3

struct, 8 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | Enabled | uint8_t |
| 0x01 | 1 | Speed | uint8_t |
| 0x02 | 1 | SlaveAddress | uint8_t |
| 0x03 | 1 | ControllerPort | uint8_t |
| 0x04 | 1 | ControllerName | uint8_t |
| 0x05 | 1 | ThermalThrotter | uint8_t |
| 0x06 | 1 | I2cProtocol | uint8_t |
| 0x07 | 1 | PaddingConfig | uint8_t |

#### atom_smc_dpm_info_v4_9

struct, 296 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | table_header | atom_common_table_header |
| 0x04 | 128 | I2cControllers | smudpm_i2c_controller_config_v3[16] |
| 0x84 | 1 | GpioScl | uint8_t |
| 0x85 | 1 | GpioSda | uint8_t |
| 0x86 | 1 | FchUsbPdSlaveAddr | uint8_t |
| 0x87 | 1 | I2cSpare | uint8_t |
| 0x88 | 1 | VddGfxVrMapping | uint8_t |
| 0x89 | 1 | VddSocVrMapping | uint8_t |
| 0x8A | 1 | VddMem0VrMapping | uint8_t |
| 0x8B | 1 | VddMem1VrMapping | uint8_t |
| 0x8C | 1 | GfxUlvPhaseSheddingMask | uint8_t |
| 0x8D | 1 | SocUlvPhaseSheddingMask | uint8_t |
| 0x8E | 1 | VddciUlvPhaseSheddingMask | uint8_t |
| 0x8F | 1 | MvddUlvPhaseSheddingMask | uint8_t |
| 0x90 | 2 | GfxMaxCurrent | uint16_t |
| 0x92 | 1 | GfxOffset | uint8_t |
| 0x93 | 1 | Padding_TelemetryGfx | uint8_t |
| 0x94 | 2 | SocMaxCurrent | uint16_t |
| 0x96 | 1 | SocOffset | uint8_t |
| 0x97 | 1 | Padding_TelemetrySoc | uint8_t |
| 0x98 | 2 | Mem0MaxCurrent | uint16_t |
| 0x9A | 1 | Mem0Offset | uint8_t |
| 0x9B | 1 | Padding_TelemetryMem0 | uint8_t |
| 0x9C | 2 | Mem1MaxCurrent | uint16_t |
| 0x9E | 1 | Mem1Offset | uint8_t |
| 0x9F | 1 | Padding_TelemetryMem1 | uint8_t |
| 0xA0 | 4 | MvddRatio | uint32_t |
| 0xA4 | 1 | AcDcGpio | uint8_t |
| 0xA5 | 1 | AcDcPolarity | uint8_t |
| 0xA6 | 1 | VR0HotGpio | uint8_t |
| 0xA7 | 1 | VR0HotPolarity | uint8_t |
| 0xA8 | 1 | VR1HotGpio | uint8_t |
| 0xA9 | 1 | VR1HotPolarity | uint8_t |
| 0xAA | 1 | GthrGpio | uint8_t |
| 0xAB | 1 | GthrPolarity | uint8_t |
| 0xAC | 1 | LedPin0 | uint8_t |
| 0xAD | 1 | LedPin1 | uint8_t |
| 0xAE | 1 | LedPin2 | uint8_t |
| 0xAF | 1 | LedEnableMask | uint8_t |
| 0xB0 | 1 | LedPcie | uint8_t |
| 0xB1 | 1 | LedError | uint8_t |
| 0xB2 | 2 | LedSpare1 | uint8_t[2] |
| 0xB4 | 1 | PllGfxclkSpreadEnabled | uint8_t |
| 0xB5 | 1 | PllGfxclkSpreadPercent | uint8_t |
| 0xB6 | 2 | PllGfxclkSpreadFreq | uint16_t |
| 0xB8 | 1 | DfllGfxclkSpreadEnabled | uint8_t |
| 0xB9 | 1 | DfllGfxclkSpreadPercent | uint8_t |
| 0xBA | 2 | DfllGfxclkSpreadFreq | uint16_t |
| 0xBC | 1 | UclkSpreadEnabled | uint8_t |
| 0xBD | 1 | UclkSpreadPercent | uint8_t |
| 0xBE | 2 | UclkSpreadFreq | uint16_t |
| 0xC0 | 1 | FclkSpreadEnabled | uint8_t |
| 0xC1 | 1 | FclkSpreadPercent | uint8_t |
| 0xC2 | 2 | FclkSpreadFreq | uint16_t |
| 0xC4 | 4 | MemoryChannelEnabled | uint32_t |
| 0xC8 | 1 | DramBitWidth | uint8_t |
| 0xC9 | 3 | PaddingMem1 | uint8_t[3] |
| 0xCC | 2 | TotalBoardPower | uint16_t |
| 0xCE | 2 | BoardPowerPadding | uint16_t |
| 0xD0 | 4 | XgmiLinkSpeed | uint8_t[4] |
| 0xD4 | 4 | XgmiLinkWidth | uint8_t[4] |
| 0xD8 | 8 | XgmiFclkFreq | uint16_t[4] |
| 0xE0 | 8 | XgmiSocVoltage | uint16_t[4] |
| 0xE8 | 64 | BoardReserved | uint32_t[16] |

#### atom_smc_dpm_info_v4_10

struct, 172 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | table_header | atom_common_table_header |
| 0x04 | 2 | GfxMaxCurrent | uint16_t |
| 0x06 | 1 | GfxOffset | uint8_t |
| 0x07 | 1 | Padding_TelemetryGfx | uint8_t |
| 0x08 | 2 | SocMaxCurrent | uint16_t |
| 0x0A | 1 | SocOffset | uint8_t |
| 0x0B | 1 | Padding_TelemetrySoc | uint8_t |
| 0x0C | 2 | MemMaxCurrent | uint16_t |
| 0x0E | 1 | MemOffset | uint8_t |
| 0x0F | 1 | Padding_TelemetryMem | uint8_t |
| 0x10 | 2 | BoardMaxCurrent | uint16_t |
| 0x12 | 1 | BoardOffset | uint8_t |
| 0x13 | 1 | Padding_TelemetryBoardInput | uint8_t |
| 0x14 | 4 | BoardVoltageCoeffA | uint32_t |
| 0x18 | 4 | BoardVoltageCoeffB | uint32_t |
| 0x1C | 1 | VR0HotGpio | uint8_t |
| 0x1D | 1 | VR0HotPolarity | uint8_t |
| 0x1E | 1 | VR1HotGpio | uint8_t |
| 0x1F | 1 | VR1HotPolarity | uint8_t |
| 0x20 | 1 | UclkSpreadEnabled | uint8_t |
| 0x21 | 1 | UclkSpreadPercent | uint8_t |
| 0x22 | 2 | UclkSpreadFreq | uint16_t |
| 0x24 | 1 | FclkSpreadEnabled | uint8_t |
| 0x25 | 1 | FclkSpreadPercent | uint8_t |
| 0x26 | 2 | FclkSpreadFreq | uint16_t |
| 0x28 | 64 | I2cControllers | smudpm_i2c_controller_config_v3[8] |
| 0x68 | 1 | GpioI2cScl | uint8_t |
| 0x69 | 1 | GpioI2cSda | uint8_t |
| 0x6A | 2 | spare5 | uint16_t |
| 0x6C | 64 | reserved | uint32_t[16] |

#### atom_asic_profiling_info_v4_1

struct, 136 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | table_header | atom_common_table_header |
| 0x04 | 4 | maxvddc | uint32_t |
| 0x08 | 4 | minvddc | uint32_t |
| 0x0C | 4 | avfs_meannsigma_acontant0 | uint32_t |
| 0x10 | 4 | avfs_meannsigma_acontant1 | uint32_t |
| 0x14 | 4 | avfs_meannsigma_acontant2 | uint32_t |
| 0x18 | 2 | avfs_meannsigma_dc_tol_sigma | uint16_t |
| 0x1A | 2 | avfs_meannsigma_platform_mean | uint16_t |
| 0x1C | 2 | avfs_meannsigma_platform_sigma | uint16_t |
| 0x1E | 4 | gb_vdroop_table_cksoff_a0 | uint32_t |
| 0x22 | 4 | gb_vdroop_table_cksoff_a1 | uint32_t |
| 0x26 | 4 | gb_vdroop_table_cksoff_a2 | uint32_t |
| 0x2A | 4 | gb_vdroop_table_ckson_a0 | uint32_t |
| 0x2E | 4 | gb_vdroop_table_ckson_a1 | uint32_t |
| 0x32 | 4 | gb_vdroop_table_ckson_a2 | uint32_t |
| 0x36 | 4 | avfsgb_fuse_table_cksoff_m1 | uint32_t |
| 0x3A | 4 | avfsgb_fuse_table_cksoff_m2 | uint32_t |
| 0x3E | 4 | avfsgb_fuse_table_cksoff_b | uint32_t |
| 0x42 | 4 | avfsgb_fuse_table_ckson_m1 | uint32_t |
| 0x46 | 4 | avfsgb_fuse_table_ckson_m2 | uint32_t |
| 0x4A | 4 | avfsgb_fuse_table_ckson_b | uint32_t |
| 0x4E | 2 | max_voltage_0_25mv | uint16_t |
| 0x50 | 1 | enable_gb_vdroop_table_cksoff | uint8_t |
| 0x51 | 1 | enable_gb_vdroop_table_ckson | uint8_t |
| 0x52 | 1 | enable_gb_fuse_table_cksoff | uint8_t |
| 0x53 | 1 | enable_gb_fuse_table_ckson | uint8_t |
| 0x54 | 2 | psm_age_comfactor | uint16_t |
| 0x56 | 1 | enable_apply_avfs_cksoff_voltage | uint8_t |
| 0x57 | 1 | reserved | uint8_t |
| 0x58 | 4 | dispclk2gfxclk_a | uint32_t |
| 0x5C | 4 | dispclk2gfxclk_b | uint32_t |
| 0x60 | 4 | dispclk2gfxclk_c | uint32_t |
| 0x64 | 4 | pixclk2gfxclk_a | uint32_t |
| 0x68 | 4 | pixclk2gfxclk_b | uint32_t |
| 0x6C | 4 | pixclk2gfxclk_c | uint32_t |
| 0x70 | 4 | dcefclk2gfxclk_a | uint32_t |
| 0x74 | 4 | dcefclk2gfxclk_b | uint32_t |
| 0x78 | 4 | dcefclk2gfxclk_c | uint32_t |
| 0x7C | 4 | phyclk2gfxclk_a | uint32_t |
| 0x80 | 4 | phyclk2gfxclk_b | uint32_t |
| 0x84 | 4 | phyclk2gfxclk_c | uint32_t |

#### atom_asic_profiling_info_v4_2

struct, 210 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | table_header | atom_common_table_header |
| 0x04 | 4 | maxvddc | uint32_t |
| 0x08 | 4 | minvddc | uint32_t |
| 0x0C | 4 | avfs_meannsigma_acontant0 | uint32_t |
| 0x10 | 4 | avfs_meannsigma_acontant1 | uint32_t |
| 0x14 | 4 | avfs_meannsigma_acontant2 | uint32_t |
| 0x18 | 2 | avfs_meannsigma_dc_tol_sigma | uint16_t |
| 0x1A | 2 | avfs_meannsigma_platform_mean | uint16_t |
| 0x1C | 2 | avfs_meannsigma_platform_sigma | uint16_t |
| 0x1E | 4 | gb_vdroop_table_cksoff_a0 | uint32_t |
| 0x22 | 4 | gb_vdroop_table_cksoff_a1 | uint32_t |
| 0x26 | 4 | gb_vdroop_table_cksoff_a2 | uint32_t |
| 0x2A | 4 | gb_vdroop_table_ckson_a0 | uint32_t |
| 0x2E | 4 | gb_vdroop_table_ckson_a1 | uint32_t |
| 0x32 | 4 | gb_vdroop_table_ckson_a2 | uint32_t |
| 0x36 | 4 | avfsgb_fuse_table_cksoff_m1 | uint32_t |
| 0x3A | 4 | avfsgb_fuse_table_cksoff_m2 | uint32_t |
| 0x3E | 4 | avfsgb_fuse_table_cksoff_b | uint32_t |
| 0x42 | 4 | avfsgb_fuse_table_ckson_m1 | uint32_t |
| 0x46 | 4 | avfsgb_fuse_table_ckson_m2 | uint32_t |
| 0x4A | 4 | avfsgb_fuse_table_ckson_b | uint32_t |
| 0x4E | 2 | max_voltage_0_25mv | uint16_t |
| 0x50 | 1 | enable_gb_vdroop_table_cksoff | uint8_t |
| 0x51 | 1 | enable_gb_vdroop_table_ckson | uint8_t |
| 0x52 | 1 | enable_gb_fuse_table_cksoff | uint8_t |
| 0x53 | 1 | enable_gb_fuse_table_ckson | uint8_t |
| 0x54 | 2 | psm_age_comfactor | uint16_t |
| 0x56 | 1 | enable_apply_avfs_cksoff_voltage | uint8_t |
| 0x57 | 1 | reserved | uint8_t |
| 0x58 | 4 | dispclk2gfxclk_a | uint32_t |
| 0x5C | 4 | dispclk2gfxclk_b | uint32_t |
| 0x60 | 4 | dispclk2gfxclk_c | uint32_t |
| 0x64 | 4 | pixclk2gfxclk_a | uint32_t |
| 0x68 | 4 | pixclk2gfxclk_b | uint32_t |
| 0x6C | 4 | pixclk2gfxclk_c | uint32_t |
| 0x70 | 4 | dcefclk2gfxclk_a | uint32_t |
| 0x74 | 4 | dcefclk2gfxclk_b | uint32_t |
| 0x78 | 4 | dcefclk2gfxclk_c | uint32_t |
| 0x7C | 4 | phyclk2gfxclk_a | uint32_t |
| 0x80 | 4 | phyclk2gfxclk_b | uint32_t |
| 0x84 | 4 | phyclk2gfxclk_c | uint32_t |
| 0x88 | 4 | acg_gb_vdroop_table_a0 | uint32_t |
| 0x8C | 4 | acg_gb_vdroop_table_a1 | uint32_t |
| 0x90 | 4 | acg_gb_vdroop_table_a2 | uint32_t |
| 0x94 | 4 | acg_avfsgb_fuse_table_m1 | uint32_t |
| 0x98 | 4 | acg_avfsgb_fuse_table_m2 | uint32_t |
| 0x9C | 4 | acg_avfsgb_fuse_table_b | uint32_t |
| 0xA0 | 1 | enable_acg_gb_vdroop_table | uint8_t |
| 0xA1 | 1 | enable_acg_gb_fuse_table | uint8_t |
| 0xA2 | 4 | acg_dispclk2gfxclk_a | uint32_t |
| 0xA6 | 4 | acg_dispclk2gfxclk_b | uint32_t |
| 0xAA | 4 | acg_dispclk2gfxclk_c | uint32_t |
| 0xAE | 4 | acg_pixclk2gfxclk_a | uint32_t |
| 0xB2 | 4 | acg_pixclk2gfxclk_b | uint32_t |
| 0xB6 | 4 | acg_pixclk2gfxclk_c | uint32_t |
| 0xBA | 4 | acg_dcefclk2gfxclk_a | uint32_t |
| 0xBE | 4 | acg_dcefclk2gfxclk_b | uint32_t |
| 0xC2 | 4 | acg_dcefclk2gfxclk_c | uint32_t |
| 0xC6 | 4 | acg_phyclk2gfxclk_a | uint32_t |
| 0xCA | 4 | acg_phyclk2gfxclk_b | uint32_t |
| 0xCE | 4 | acg_phyclk2gfxclk_c | uint32_t |

#### atom_multimedia_info_v2_1

struct, 24 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | table_header | atom_common_table_header |
| 0x04 | 1 | uvdip_min_ver | uint8_t |
| 0x05 | 1 | uvdip_max_ver | uint8_t |
| 0x06 | 1 | vceip_min_ver | uint8_t |
| 0x07 | 1 | vceip_max_ver | uint8_t |
| 0x08 | 2 | uvd_enc_max_input_width_pixels | uint16_t |
| 0x0A | 2 | uvd_enc_max_input_height_pixels | uint16_t |
| 0x0C | 2 | vce_enc_max_input_width_pixels | uint16_t |
| 0x0E | 2 | vce_enc_max_input_height_pixels | uint16_t |
| 0x10 | 4 | uvd_enc_max_bandwidth | uint32_t |
| 0x14 | 4 | vce_enc_max_bandwidth | uint32_t |

#### atom_umc_info_v3_1

struct, 32 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | table_header | atom_common_table_header |
| 0x04 | 4 | ucode_version | uint32_t |
| 0x08 | 4 | ucode_rom_startaddr | uint32_t |
| 0x0C | 4 | ucode_length | uint32_t |
| 0x10 | 2 | umc_reg_init_offset | uint16_t |
| 0x12 | 2 | customer_ucode_name_offset | uint16_t |
| 0x14 | 2 | mclk_ss_percentage | uint16_t |
| 0x16 | 2 | mclk_ss_rate_10hz | uint16_t |
| 0x18 | 1 | umcip_min_ver | uint8_t |
| 0x19 | 1 | umcip_max_ver | uint8_t |
| 0x1A | 1 | vram_type | uint8_t |
| 0x1B | 1 | umc_config | uint8_t |
| 0x1C | 4 | mem_refclk_10khz | uint32_t |

#### atom_umc_info_v3_2

struct, 52 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | table_header | atom_common_table_header |
| 0x04 | 4 | ucode_version | uint32_t |
| 0x08 | 4 | ucode_rom_startaddr | uint32_t |
| 0x0C | 4 | ucode_length | uint32_t |
| 0x10 | 2 | umc_reg_init_offset | uint16_t |
| 0x12 | 2 | customer_ucode_name_offset | uint16_t |
| 0x14 | 2 | mclk_ss_percentage | uint16_t |
| 0x16 | 2 | mclk_ss_rate_10hz | uint16_t |
| 0x18 | 1 | umcip_min_ver | uint8_t |
| 0x19 | 1 | umcip_max_ver | uint8_t |
| 0x1A | 1 | vram_type | uint8_t |
| 0x1B | 1 | umc_config | uint8_t |
| 0x1C | 4 | mem_refclk_10khz | uint32_t |
| 0x20 | 16 | pstate_uclk_10khz | uint32_t[4] |
| 0x30 | 2 | umcgoldenoffset | uint16_t |
| 0x32 | 2 | densitygoldenoffset | uint16_t |

#### atom_umc_info_v3_3

struct, 68 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | table_header | atom_common_table_header |
| 0x04 | 4 | ucode_reserved | uint32_t |
| 0x08 | 4 | ucode_rom_startaddr | uint32_t |
| 0x0C | 4 | ucode_length | uint32_t |
| 0x10 | 2 | umc_reg_init_offset | uint16_t |
| 0x12 | 2 | customer_ucode_name_offset | uint16_t |
| 0x14 | 2 | mclk_ss_percentage | uint16_t |
| 0x16 | 2 | mclk_ss_rate_10hz | uint16_t |
| 0x18 | 1 | umcip_min_ver | uint8_t |
| 0x19 | 1 | umcip_max_ver | uint8_t |
| 0x1A | 1 | vram_type | uint8_t |
| 0x1B | 1 | umc_config | uint8_t |
| 0x1C | 4 | mem_refclk_10khz | uint32_t |
| 0x20 | 16 | pstate_uclk_10khz | uint32_t[4] |
| 0x30 | 2 | umcgoldenoffset | uint16_t |
| 0x32 | 2 | densitygoldenoffset | uint16_t |
| 0x34 | 4 | umc_config1 | uint32_t |
| 0x38 | 4 | bist_data_startaddr | uint32_t |
| 0x3C | 8 | reserved | uint32_t[2] |

#### atom_umc_info_v4_0

struct, 84 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | table_header | atom_common_table_header |
| 0x04 | 20 | ucode_reserved | uint32_t[5] |
| 0x18 | 1 | umcip_min_ver | uint8_t |
| 0x19 | 1 | umcip_max_ver | uint8_t |
| 0x1A | 1 | vram_type | uint8_t |
| 0x1B | 1 | umc_config | uint8_t |
| 0x1C | 4 | mem_refclk_10khz | uint32_t |
| 0x20 | 16 | clk_reserved | uint32_t[4] |
| 0x30 | 4 | golden_reserved | uint32_t |
| 0x34 | 4 | umc_config1 | uint32_t |
| 0x38 | 8 | reserved | uint32_t[2] |
| 0x40 | 1 | channel_num | uint8_t |
| 0x41 | 1 | channel_width | uint8_t |
| 0x42 | 2 | channel_reserve | uint8_t[2] |
| 0x44 | 16 | umc_info_reserved | uint8_t[16] |

#### atom_vram_module_v9

struct, 52 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | memory_size | uint32_t |
| 0x04 | 4 | channel_enable | uint32_t |
| 0x08 | 4 | max_mem_clk | uint32_t |
| 0x0C | 6 | reserved | uint16_t[3] |
| 0x12 | 2 | mem_voltage | uint16_t |
| 0x14 | 2 | vram_module_size | uint16_t |
| 0x16 | 1 | ext_memory_id | uint8_t |
| 0x17 | 1 | memory_type | uint8_t |
| 0x18 | 1 | channel_num | uint8_t |
| 0x19 | 1 | channel_width | uint8_t |
| 0x1A | 1 | density | uint8_t |
| 0x1B | 1 | tunningset_id | uint8_t |
| 0x1C | 1 | vender_rev_id | uint8_t |
| 0x1D | 1 | refreshrate | uint8_t |
| 0x1E | 1 | hbm_ven_rev_id | uint8_t |
| 0x1F | 1 | vram_rsd2 | uint8_t |
| 0x20 | 20 | dram_pnstring | char[20] |

#### atom_vram_info_header_v2_3

struct, 856 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | table_header | atom_common_table_header |
| 0x04 | 2 | mem_adjust_tbloffset | uint16_t |
| 0x06 | 2 | mem_clk_patch_tbloffset | uint16_t |
| 0x08 | 2 | mc_adjust_pertile_tbloffset | uint16_t |
| 0x0A | 2 | mc_phyinit_tbloffset | uint16_t |
| 0x0C | 2 | dram_data_remap_tbloffset | uint16_t |
| 0x0E | 2 | tmrs_seq_offset | uint16_t |
| 0x10 | 2 | post_ucode_init_offset | uint16_t |
| 0x12 | 2 | vram_rsd2 | uint16_t |
| 0x14 | 1 | vram_module_num | uint8_t |
| 0x15 | 1 | umcip_min_ver | uint8_t |
| 0x16 | 1 | umcip_max_ver | uint8_t |
| 0x17 | 1 | mc_phy_tile_num | uint8_t |
| 0x18 | 832 | vram_module | atom_vram_module_v9[16] |

#### atom_vram_module_v3_0

struct, 68 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | density | uint8_t |
| 0x01 | 1 | tunningset_id | uint8_t |
| 0x02 | 1 | ext_memory_id | uint8_t |
| 0x03 | 1 | dram_vendor_id | uint8_t |
| 0x04 | 2 | dram_info_offset | uint16_t |
| 0x06 | 2 | mem_tuning_offset | uint16_t |
| 0x08 | 2 | tmrs_seq_offset | uint16_t |
| 0x0A | 2 | reserved1 | uint16_t |
| 0x0C | 4 | dram_size_per_ch | uint32_t |
| 0x10 | 12 | reserved | uint32_t[3] |
| 0x1C | 40 | dram_pnstring | char[40] |

#### atom_vram_info_header_v3_0

struct, 608 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | table_header | atom_common_table_header |
| 0x04 | 2 | mem_tuning_table_offset | uint16_t |
| 0x06 | 2 | dram_info_table_offset | uint16_t |
| 0x08 | 2 | tmrs_table_offset | uint16_t |
| 0x0A | 2 | mc_init_table_offset | uint16_t |
| 0x0C | 2 | dram_data_remap_table_offset | uint16_t |
| 0x0E | 2 | umc_emuinittable_offset | uint16_t |
| 0x10 | 4 | reserved_sub_table_offset | uint16_t[2] |
| 0x14 | 1 | vram_module_num | uint8_t |
| 0x15 | 1 | umcip_min_ver | uint8_t |
| 0x16 | 1 | umcip_max_ver | uint8_t |
| 0x17 | 1 | mc_phy_tile_num | uint8_t |
| 0x18 | 1 | memory_type | uint8_t |
| 0x19 | 1 | channel_num | uint8_t |
| 0x1A | 1 | channel_width | uint8_t |
| 0x1B | 1 | reserved1 | uint8_t |
| 0x1C | 4 | channel_enable | uint32_t |
| 0x20 | 4 | channel1_enable | uint32_t |
| 0x24 | 4 | feature_enable | uint32_t |
| 0x28 | 4 | feature1_enable | uint32_t |
| 0x2C | 4 | hardcode_mem_size | uint32_t |
| 0x30 | 16 | reserved4 | uint32_t[4] |
| 0x40 | 544 | vram_module | atom_vram_module_v3_0[8] |

#### atom_umc_register_addr_info

struct, 4 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | bits 23:0 | umc_register_addr | uint32_t |
| 0x00 | bit 24 | umc_reg_type_ind | uint32_t |
| 0x00 | bits 31:25 | umc_reg_rsvd | uint32_t |

#### atom_umc_register_addr_info_access

union, 4 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | umc_reg_addr | atom_umc_register_addr_info |
| 0x00 | 4 | u32umc_reg_addr | uint32_t |

#### atom_umc_reg_setting_id_config

struct, 4 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | bits 23:0 | memclockrange | uint32_t |
| 0x00 | bits 31:24 | mem_blk_id | uint32_t |

#### atom_umc_reg_setting_id_config_access

union, 4 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | umc_id_access | atom_umc_reg_setting_id_config |
| 0x00 | 4 | u32umc_id_access | uint32_t |

#### atom_umc_reg_setting_data_block

struct, 8 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | block_id | atom_umc_reg_setting_id_config_access |
| 0x04 | 4 | u32umc_reg_data | uint32_t[1] |

#### atom_umc_init_reg_block

struct, 16 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | umc_reg_num | uint16_t |
| 0x02 | 2 | reserved | uint16_t |
| 0x04 | 4 | umc_reg_list | atom_umc_register_addr_info_access[1] |
| 0x08 | 8 | umc_reg_setting_list | atom_umc_reg_setting_data_block[1] |

#### atom_vram_module_v10

struct, 60 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | memory_size | uint32_t |
| 0x04 | 4 | channel_enable | uint32_t |
| 0x08 | 4 | max_mem_clk | uint32_t |
| 0x0C | 6 | reserved | uint16_t[3] |
| 0x12 | 2 | mem_voltage | uint16_t |
| 0x14 | 2 | vram_module_size | uint16_t |
| 0x16 | 1 | ext_memory_id | uint8_t |
| 0x17 | 1 | memory_type | uint8_t |
| 0x18 | 1 | channel_num | uint8_t |
| 0x19 | 1 | channel_width | uint8_t |
| 0x1A | 1 | density | uint8_t |
| 0x1B | 1 | tunningset_id | uint8_t |
| 0x1C | 1 | vender_rev_id | uint8_t |
| 0x1D | 1 | refreshrate | uint8_t |
| 0x1E | 1 | vram_flags | uint8_t |
| 0x1F | 1 | vram_rsd2 | uint8_t |
| 0x20 | 2 | gddr6_mr10 | uint16_t |
| 0x22 | 2 | gddr6_mr1 | uint16_t |
| 0x24 | 2 | gddr6_mr2 | uint16_t |
| 0x26 | 2 | gddr6_mr7 | uint16_t |
| 0x28 | 20 | dram_pnstring | char[20] |

#### atom_vram_info_header_v2_4

struct, 984 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | table_header | atom_common_table_header |
| 0x04 | 2 | mem_adjust_tbloffset | uint16_t |
| 0x06 | 2 | mem_clk_patch_tbloffset | uint16_t |
| 0x08 | 2 | mc_adjust_pertile_tbloffset | uint16_t |
| 0x0A | 2 | mc_phyinit_tbloffset | uint16_t |
| 0x0C | 2 | dram_data_remap_tbloffset | uint16_t |
| 0x0E | 2 | reserved | uint16_t |
| 0x10 | 2 | post_ucode_init_offset | uint16_t |
| 0x12 | 2 | vram_rsd2 | uint16_t |
| 0x14 | 1 | vram_module_num | uint8_t |
| 0x15 | 1 | umcip_min_ver | uint8_t |
| 0x16 | 1 | umcip_max_ver | uint8_t |
| 0x17 | 1 | mc_phy_tile_num | uint8_t |
| 0x18 | 960 | vram_module | atom_vram_module_v10[16] |

#### atom_vram_module_v11

struct, 84 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | memory_size | uint32_t |
| 0x04 | 4 | channel_enable | uint32_t |
| 0x08 | 2 | mem_voltage | uint16_t |
| 0x0A | 2 | vram_module_size | uint16_t |
| 0x0C | 1 | ext_memory_id | uint8_t |
| 0x0D | 1 | memory_type | uint8_t |
| 0x0E | 1 | channel_num | uint8_t |
| 0x0F | 1 | channel_width | uint8_t |
| 0x10 | 1 | density | uint8_t |
| 0x11 | 1 | tunningset_id | uint8_t |
| 0x12 | 8 | reserved | uint16_t[4] |
| 0x1A | 1 | vender_rev_id | uint8_t |
| 0x1B | 1 | refreshrate | uint8_t |
| 0x1C | 1 | vram_flags | uint8_t |
| 0x1D | 1 | vram_rsd2 | uint8_t |
| 0x1E | 2 | gddr6_mr10 | uint16_t |
| 0x20 | 2 | gddr6_mr0 | uint16_t |
| 0x22 | 2 | gddr6_mr1 | uint16_t |
| 0x24 | 2 | gddr6_mr2 | uint16_t |
| 0x26 | 2 | gddr6_mr4 | uint16_t |
| 0x28 | 2 | gddr6_mr7 | uint16_t |
| 0x2A | 2 | gddr6_mr8 | uint16_t |
| 0x2C | 40 | dram_pnstring | char[40] |

#### atom_gddr6_ac_timing_v2_5

struct, 64 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | u32umc_id_access | uint32_t |
| 0x04 | 1 | RL | uint8_t |
| 0x05 | 1 | WL | uint8_t |
| 0x06 | 1 | tRAS | uint8_t |
| 0x07 | 1 | tRC | uint8_t |
| 0x08 | 2 | tREFI | uint16_t |
| 0x0A | 1 | tRFC | uint8_t |
| 0x0B | 1 | tRFCpb | uint8_t |
| 0x0C | 1 | tRREFD | uint8_t |
| 0x0D | 1 | tRCDRD | uint8_t |
| 0x0E | 1 | tRCDWR | uint8_t |
| 0x0F | 1 | tRP | uint8_t |
| 0x10 | 1 | tRRDS | uint8_t |
| 0x11 | 1 | tRRDL | uint8_t |
| 0x12 | 1 | tWR | uint8_t |
| 0x13 | 1 | tWTRS | uint8_t |
| 0x14 | 1 | tWTRL | uint8_t |
| 0x15 | 1 | tFAW | uint8_t |
| 0x16 | 1 | tCCDS | uint8_t |
| 0x17 | 1 | tCCDL | uint8_t |
| 0x18 | 1 | tCRCRL | uint8_t |
| 0x19 | 1 | tCRCWL | uint8_t |
| 0x1A | 1 | tCKE | uint8_t |
| 0x1B | 1 | tCKSRE | uint8_t |
| 0x1C | 1 | tCKSRX | uint8_t |
| 0x1D | 1 | tRTPS | uint8_t |
| 0x1E | 1 | tRTPL | uint8_t |
| 0x1F | 1 | tMRD | uint8_t |
| 0x20 | 1 | tMOD | uint8_t |
| 0x21 | 1 | tXS | uint8_t |
| 0x22 | 1 | tXHP | uint8_t |
| 0x23 | 1 | tXSMRS | uint8_t |
| 0x24 | 4 | tXSH | uint32_t |
| 0x28 | 1 | tPD | uint8_t |
| 0x29 | 1 | tXP | uint8_t |
| 0x2A | 1 | tCPDED | uint8_t |
| 0x2B | 1 | tACTPDE | uint8_t |
| 0x2C | 1 | tPREPDE | uint8_t |
| 0x2D | 1 | tREFPDE | uint8_t |
| 0x2E | 1 | tMRSPDEN | uint8_t |
| 0x2F | 1 | tRDSRE | uint8_t |
| 0x30 | 1 | tWRSRE | uint8_t |
| 0x31 | 1 | tPPD | uint8_t |
| 0x32 | 1 | tCCDMW | uint8_t |
| 0x33 | 1 | tWTRTR | uint8_t |
| 0x34 | 1 | tLTLTR | uint8_t |
| 0x35 | 1 | tREFTR | uint8_t |
| 0x36 | 1 | VNDR | uint8_t |
| 0x37 | 9 | reserved | uint8_t[9] |

#### atom_gddr6_bit_byte_remap

struct, 28 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | dphy_byteremap | uint32_t |
| 0x04 | 4 | dphy_bitremap0 | uint32_t |
| 0x08 | 4 | dphy_bitremap1 | uint32_t |
| 0x0C | 4 | dphy_bitremap2 | uint32_t |
| 0x10 | 4 | aphy_bitremap0 | uint32_t |
| 0x14 | 4 | aphy_bitremap1 | uint32_t |
| 0x18 | 4 | phy_dram | uint32_t |

#### atom_gddr6_dram_data_remap

struct, 460 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | table_size | uint32_t |
| 0x04 | 8 | phyintf_ck_inverted | uint8_t[8] |
| 0x0C | 448 | bit_byte_remap | atom_gddr6_bit_byte_remap[16] |

#### atom_vram_info_header_v2_5

struct, 1368 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | table_header | atom_common_table_header |
| 0x04 | 2 | mem_adjust_tbloffset | uint16_t |
| 0x06 | 2 | gddr6_ac_timing_offset | uint16_t |
| 0x08 | 2 | mc_adjust_pertile_tbloffset | uint16_t |
| 0x0A | 2 | mc_phyinit_tbloffset | uint16_t |
| 0x0C | 2 | dram_data_remap_tbloffset | uint16_t |
| 0x0E | 2 | reserved | uint16_t |
| 0x10 | 2 | post_ucode_init_offset | uint16_t |
| 0x12 | 2 | strobe_mode_patch_tbloffset | uint16_t |
| 0x14 | 1 | vram_module_num | uint8_t |
| 0x15 | 1 | umcip_min_ver | uint8_t |
| 0x16 | 1 | umcip_max_ver | uint8_t |
| 0x17 | 1 | mc_phy_tile_num | uint8_t |
| 0x18 | 1344 | vram_module | atom_vram_module_v11[16] |

#### atom_vram_info_header_v2_6

struct, 856 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | table_header | atom_common_table_header |
| 0x04 | 2 | mem_adjust_tbloffset | uint16_t |
| 0x06 | 2 | mem_clk_patch_tbloffset | uint16_t |
| 0x08 | 2 | mc_adjust_pertile_tbloffset | uint16_t |
| 0x0A | 2 | mc_phyinit_tbloffset | uint16_t |
| 0x0C | 2 | dram_data_remap_tbloffset | uint16_t |
| 0x0E | 2 | tmrs_seq_offset | uint16_t |
| 0x10 | 2 | post_ucode_init_offset | uint16_t |
| 0x12 | 2 | vram_rsd2 | uint16_t |
| 0x14 | 1 | vram_module_num | uint8_t |
| 0x15 | 1 | umcip_min_ver | uint8_t |
| 0x16 | 1 | umcip_max_ver | uint8_t |
| 0x17 | 1 | mc_phy_tile_num | uint8_t |
| 0x18 | 832 | vram_module | atom_vram_module_v9[16] |

#### atom_i2c_data_entry

struct, 4 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | i2c_reg_index | uint16_t |
| 0x02 | 2 | i2c_reg_data | uint16_t |

#### atom_voltage_object_header_v4

struct, 4 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | voltage_type | uint8_t |
| 0x01 | 1 | voltage_mode | uint8_t |
| 0x02 | 2 | object_size | uint16_t |

#### atom_i2c_voltage_object_v4

struct, 16 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | header | atom_voltage_object_header_v4 |
| 0x04 | 1 | regulator_id | uint8_t |
| 0x05 | 1 | i2c_id | uint8_t |
| 0x06 | 1 | i2c_slave_addr | uint8_t |
| 0x07 | 1 | i2c_control_offset | uint8_t |
| 0x08 | 1 | i2c_flag | uint8_t |
| 0x09 | 1 | i2c_speed | uint8_t |
| 0x0A | 2 | reserved | uint8_t[2] |
| 0x0C | 4 | i2cdatalut | atom_i2c_data_entry[1] |

#### atom_voltage_gpio_map_lut

struct, 6 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | voltage_gpio_reg_val | uint32_t |
| 0x04 | 2 | voltage_level_mv | uint16_t |

#### atom_gpio_voltage_object_v4

struct, 24 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | header | atom_voltage_object_header_v4 |
| 0x04 | 1 | gpio_control_id | uint8_t |
| 0x05 | 1 | gpio_entry_num | uint8_t |
| 0x06 | 1 | phase_delay_us | uint8_t |
| 0x07 | 1 | reserved | uint8_t |
| 0x08 | 4 | gpio_mask_val | uint32_t |
| 0x0C | 0 | voltage_gpio_lut | atom_voltage_gpio_map_lut[] |
| 0x0C | 6 | ( | atom_voltage_gpio_map_lut |
| 0x12 | 6 | ) | atom_voltage_gpio_map_lut |

#### atom_svid2_voltage_object_v4

struct, 12 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | header | atom_voltage_object_header_v4 |
| 0x04 | 1 | loadline_psi1 | uint8_t |
| 0x05 | 1 | psi0_l_vid_thresd | uint8_t |
| 0x06 | 1 | psi0_enable | uint8_t |
| 0x07 | 1 | maxvstep | uint8_t |
| 0x08 | 1 | telemetry_offset | uint8_t |
| 0x09 | 1 | telemetry_gain | uint8_t |
| 0x0A | 2 | reserved1 | uint16_t |

#### atom_merged_voltage_object_v4

struct, 8 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | header | atom_voltage_object_header_v4 |
| 0x04 | 1 | merged_powerrail_type | uint8_t |
| 0x05 | 3 | reserved | uint8_t[3] |

#### atom_voltage_object_v4

union, 24 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 24 | gpio_voltage_obj | atom_gpio_voltage_object_v4 |
| 0x00 | 16 | i2c_voltage_obj | atom_i2c_voltage_object_v4 |
| 0x00 | 12 | svid2_voltage_obj | atom_svid2_voltage_object_v4 |
| 0x00 | 8 | merged_voltage_obj | atom_merged_voltage_object_v4 |

#### atom_voltage_objects_info_v4_1

struct, 28 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | table_header | atom_common_table_header |
| 0x04 | 24 | voltage_object | atom_voltage_object_v4[1] |

#### asic_init_engine_parameters

struct, 4 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | bits 23:0 | sclkfreqin10khz | uint32_t |
| 0x00 | bits 31:24 | engineflag | uint32_t |

#### asic_init_mem_parameters

struct, 4 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | bits 23:0 | mclkfreqin10khz | uint32_t |
| 0x00 | bits 31:24 | memflag | uint32_t |

#### asic_init_parameters_v2_1

struct, 8 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | engineparam | asic_init_engine_parameters |
| 0x04 | 4 | memparam | asic_init_mem_parameters |

#### asic_init_ps_allocation_v2_1

struct, 72 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 8 | param | asic_init_parameters_v2_1 |
| 0x08 | 64 | reserved | uint32_t[16] |

#### set_engine_clock_parameters_v2_1

struct, 44 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | bits 23:0 | sclkfreqin10khz | uint32_t |
| 0x00 | bits 31:24 | sclkflag | uint32_t |
| 0x04 | 40 | reserved | uint32_t[10] |

#### set_engine_clock_ps_allocation_v2_1

struct, 84 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 44 | clockinfo | set_engine_clock_parameters_v2_1 |
| 0x2C | 40 | reserved | uint32_t[10] |

#### get_engine_clock_parameter

struct, 8 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | sclk_10khz | uint32_t |
| 0x04 | 4 | reserved | uint32_t |

#### set_memory_clock_parameters_v2_1

struct, 44 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | bits 23:0 | mclkfreqin10khz | uint32_t |
| 0x00 | bits 31:24 | mclkflag | uint32_t |
| 0x04 | 40 | reserved | uint32_t[10] |

#### set_memory_clock_ps_allocation_v2_1

struct, 84 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 44 | clockinfo | set_memory_clock_parameters_v2_1 |
| 0x2C | 40 | reserved | uint32_t[10] |

#### get_memory_clock_parameter

struct, 8 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | mclk_10khz | uint32_t |
| 0x04 | 4 | reserved | uint32_t |

#### set_voltage_parameters_v1_4

struct, 4 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | voltagetype | uint8_t |
| 0x01 | 1 | command | uint8_t |
| 0x02 | 2 | vlevel_mv | uint16_t |

#### set_voltage_ps_allocation_v1_4

struct, 44 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | setvoltageparam | set_voltage_parameters_v1_4 |
| 0x04 | 40 | reserved | uint32_t[10] |

#### compute_gpu_clock_input_parameter_v1_8

struct, 24 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | bits 23:0 | gpuclock_10khz | uint32_t |
| 0x00 | bits 31:24 | gpu_clock_type | uint32_t |
| 0x04 | 20 | reserved | uint32_t[5] |

#### compute_gpu_clock_output_parameter_v1_8

struct, 24 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | bits 23:0 | gpuclock_10khz | uint32_t |
| 0x00 | bits 31:24 | dfs_did | uint32_t |
| 0x04 | 4 | pll_fb_mult | uint32_t |
| 0x08 | 4 | pll_ss_fbsmult | uint32_t |
| 0x0C | 2 | pll_ss_slew_frac | uint16_t |
| 0x0E | 1 | pll_ss_enable | uint8_t |
| 0x0F | 1 | reserved | uint8_t |
| 0x10 | 8 | reserved1 | uint32_t[2] |

#### read_efuse_input_parameters_v3_1

struct, 4 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | efuse_start_index | uint16_t |
| 0x02 | 1 | reserved | uint8_t |
| 0x03 | 1 | bitslen | uint8_t |

#### read_efuse_value_parameters_v3_1

union, 4 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | efuse_info | read_efuse_input_parameters_v3_1 |
| 0x00 | 4 | efusevalue | uint32_t |

#### atom_get_smu_clock_info_parameters_v3_1

struct, 4 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | syspll_id | uint8_t |
| 0x01 | 1 | clk_id | uint8_t |
| 0x02 | 1 | command | uint8_t |
| 0x03 | 1 | dfsdid | uint8_t |

#### atom_get_smu_clock_info_output_parameters_v3_1

struct, 4 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | atom_smu_outputclkfreq | union |
| 0x00 | 4 | atom_smu_outputclkfreq.smu_clock_freq_hz | uint32_t |
| 0x00 | 4 | atom_smu_outputclkfreq.syspllvcofreq_10khz | uint32_t |
| 0x00 | 4 | atom_smu_outputclkfreq.sysspllrefclk_10khz | uint32_t |

#### dynamic_mclk_settings_parameters_v2_1

struct, 8 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | bits 23:0 | mclk_10khz | uint32_t |
| 0x00 | bits 31:24 | command | uint32_t |
| 0x04 | 4 | reserved | uint32_t |

#### dynamic_sclk_settings_parameters_v2_1

struct, 12 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | bits 23:0 | sclk_10khz | uint32_t |
| 0x00 | bits 31:24 | command | uint32_t |
| 0x04 | 4 | mclk_10khz | uint32_t |
| 0x08 | 4 | reserved | uint32_t |

#### dynamic_memory_settings_parameters_v2_1

union, 12 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 8 | mclk_setting | dynamic_mclk_settings_parameters_v2_1 |
| 0x00 | 12 | sclk_setting | dynamic_sclk_settings_parameters_v2_1 |

#### memory_training_parameters_v2_1

struct, 24 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | ucode_func_id | uint8_t |
| 0x01 | 3 | ucode_reserved | uint8_t[3] |
| 0x04 | 20 | reserved | uint32_t[5] |

#### set_pixel_clock_parameter_v1_7

struct, 16 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | pixclk_100hz | uint32_t |
| 0x04 | 1 | pll_id | uint8_t |
| 0x05 | 1 | encoderobjid | uint8_t |
| 0x06 | 1 | encoder_mode | uint8_t |
| 0x07 | 1 | miscinfo | uint8_t |
| 0x08 | 1 | crtc_id | uint8_t |
| 0x09 | 1 | deep_color_ratio | uint8_t |
| 0x0A | 2 | reserved1 | uint8_t[2] |
| 0x0C | 4 | reserved2 | uint32_t |

#### set_dce_clock_parameters_v2_1

struct, 8 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | dceclk_10khz | uint32_t |
| 0x04 | 1 | dceclktype | uint8_t |
| 0x05 | 1 | dceclksrc | uint8_t |
| 0x06 | 1 | dceclkflag | uint8_t |
| 0x07 | 1 | crtc_id | uint8_t |

#### set_dce_clock_ps_allocation_v2_1

struct, 16 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 8 | param | set_dce_clock_parameters_v2_1 |
| 0x08 | 8 | ulReserved | uint32_t[2] |

#### blank_crtc_parameters

struct, 8 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | crtc_id | uint8_t |
| 0x01 | 1 | blanking | uint8_t |
| 0x02 | 2 | reserved | uint16_t |
| 0x04 | 4 | reserved1 | uint32_t |

#### enable_crtc_parameters

struct, 4 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | crtc_id | uint8_t |
| 0x01 | 1 | enable | uint8_t |
| 0x02 | 2 | padding | uint8_t[2] |

#### enable_disp_power_gating_parameters_v2_1

struct, 4 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | disp_pipe_id | uint8_t |
| 0x01 | 1 | enable | uint8_t |
| 0x02 | 2 | padding | uint8_t[2] |

#### enable_disp_power_gating_ps_allocation

struct, 20 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | param | enable_disp_power_gating_parameters_v2_1 |
| 0x04 | 16 | ulReserved | uint32_t[4] |

#### set_crtc_using_dtd_timing_parameters

struct, 24 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | h_size | uint16_t |
| 0x02 | 2 | h_blanking_time | uint16_t |
| 0x04 | 2 | v_size | uint16_t |
| 0x06 | 2 | v_blanking_time | uint16_t |
| 0x08 | 2 | h_syncoffset | uint16_t |
| 0x0A | 2 | h_syncwidth | uint16_t |
| 0x0C | 2 | v_syncoffset | uint16_t |
| 0x0E | 2 | v_syncwidth | uint16_t |
| 0x10 | 2 | modemiscinfo | uint16_t |
| 0x12 | 1 | h_border | uint8_t |
| 0x13 | 1 | v_border | uint8_t |
| 0x14 | 1 | crtc_id | uint8_t |
| 0x15 | 1 | encoder_mode | uint8_t |
| 0x16 | 2 | padding | uint8_t[2] |

#### process_i2c_channel_transaction_parameters

struct, 8 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | i2cspeed_khz | uint8_t |
| 0x01 | 1 | regind_status | union |
| 0x01 | 1 | regind_status.regindex | uint8_t |
| 0x01 | 1 | regind_status.status | uint8_t |
| 0x02 | 2 | i2c_data_out | uint16_t |
| 0x04 | 1 | flag | uint8_t |
| 0x05 | 1 | trans_bytes | uint8_t |
| 0x06 | 1 | slave_addr | uint8_t |
| 0x07 | 1 | i2c_id | uint8_t |

#### process_aux_channel_transaction_parameters_v1_2

struct, 8 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | aux_request | uint16_t |
| 0x02 | 2 | dataout | uint16_t |
| 0x04 | 1 | channelid | uint8_t |
| 0x05 | 1 | aux_status_delay | union |
| 0x05 | 1 | aux_status_delay.reply_status | uint8_t |
| 0x05 | 1 | aux_status_delay.aux_delay | uint8_t |
| 0x06 | 1 | dataout_len | uint8_t |
| 0x07 | 1 | hpd_id | uint8_t |

#### select_crtc_source_parameters_v2_3

struct, 4 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | crtc_id | uint8_t |
| 0x01 | 1 | encoder_id | uint8_t |
| 0x02 | 1 | encode_mode | uint8_t |
| 0x03 | 1 | dst_bpc | uint8_t |

#### dig_encoder_stream_setup_parameters_v1_5

struct, 12 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | digid | uint8_t |
| 0x01 | 1 | action | uint8_t |
| 0x02 | 1 | digmode | uint8_t |
| 0x03 | 1 | lanenum | uint8_t |
| 0x04 | 4 | pclk_10khz | uint32_t |
| 0x08 | 1 | bitpercolor | uint8_t |
| 0x09 | 1 | dplinkrate_270mhz | uint8_t |
| 0x0A | 2 | reserved | uint8_t[2] |

#### dig_encoder_link_setup_parameters_v1_5

struct, 9 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | digid | uint8_t |
| 0x01 | 1 | action | uint8_t |
| 0x02 | 1 | digmode | uint8_t |
| 0x03 | 1 | lanenum | uint8_t |
| 0x04 | 1 | symclk_10khz | uint8_t |
| 0x05 | 1 | hpd_sel | uint8_t |
| 0x06 | 1 | digfe_sel | uint8_t |
| 0x07 | 2 | reserved | uint8_t[2] |

#### dp_panel_mode_set_parameters_v1_5

struct, 12 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | digid | uint8_t |
| 0x01 | 1 | action | uint8_t |
| 0x02 | 1 | panelmode | uint8_t |
| 0x03 | 1 | reserved1 | uint8_t |
| 0x04 | 8 | reserved2 | uint32_t[2] |

#### dig_encoder_generic_cmd_parameters_v1_5

struct, 12 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | digid | uint8_t |
| 0x01 | 1 | action | uint8_t |
| 0x02 | 2 | reserved1 | uint8_t[2] |
| 0x04 | 8 | reserved2 | uint32_t[2] |

#### dig_encoder_control_parameters_v1_5

union, 12 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 12 | cmd_param | dig_encoder_generic_cmd_parameters_v1_5 |
| 0x00 | 12 | stream_param | dig_encoder_stream_setup_parameters_v1_5 |
| 0x00 | 9 | link_param | dig_encoder_link_setup_parameters_v1_5 |
| 0x00 | 12 | dppanel_param | dp_panel_mode_set_parameters_v1_5 |

#### dig_transmitter_control_parameters_v1_6

struct, 16 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | phyid | uint8_t |
| 0x01 | 1 | action | uint8_t |
| 0x02 | 1 | mode_laneset | union |
| 0x02 | 1 | mode_laneset.digmode | uint8_t |
| 0x02 | 1 | mode_laneset.dplaneset | uint8_t |
| 0x03 | 1 | lanenum | uint8_t |
| 0x04 | 4 | symclk_10khz | uint32_t |
| 0x08 | 1 | hpdsel | uint8_t |
| 0x09 | 1 | digfe_sel | uint8_t |
| 0x0A | 1 | connobj_id | uint8_t |
| 0x0B | 1 | reserved | uint8_t |
| 0x0C | 4 | reserved1 | uint32_t |

#### dig_transmitter_control_ps_allocation_v1_6

struct, 32 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 16 | param | dig_transmitter_control_parameters_v1_6 |
| 0x10 | 16 | reserved | uint32_t[4] |

#### external_encoder_control_parameters_v2_4

struct, 8 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | pixelclock_10khz | uint16_t |
| 0x02 | 1 | config | uint8_t |
| 0x03 | 1 | action | uint8_t |
| 0x04 | 1 | encodermode | uint8_t |
| 0x05 | 1 | lanenum | uint8_t |
| 0x06 | 1 | bitpercolor | uint8_t |
| 0x07 | 1 | hpd_id | uint8_t |

#### external_encoder_control_ps_allocation_v2_4

struct, 16 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 8 | sExtEncoder | external_encoder_control_parameters_v2_4 |
| 0x08 | 8 | reserved | uint32_t[2] |

#### amd_acpi_description_header

struct, 36 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | signature | uint32_t |
| 0x04 | 4 | tableLength | uint32_t |
| 0x08 | 1 | revision | uint8_t |
| 0x09 | 1 | checksum | uint8_t |
| 0x0A | 6 | oemId | uint8_t[6] |
| 0x10 | 8 | oemTableId | uint8_t[8] |
| 0x18 | 4 | oemRevision | uint32_t |
| 0x1C | 4 | creatorId | uint32_t |
| 0x20 | 4 | creatorRevision | uint32_t |

#### uefi_acpi_vfct

struct, 76 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 36 | sheader | amd_acpi_description_header |
| 0x24 | 16 | tableUUID | uint8_t[16] |
| 0x34 | 4 | vbiosimageoffset | uint32_t |
| 0x38 | 4 | lib1Imageoffset | uint32_t |
| 0x3C | 16 | reserved | uint32_t[4] |

#### vfct_image_header

struct, 28 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | pcibus | uint32_t |
| 0x04 | 4 | pcidevice | uint32_t |
| 0x08 | 4 | pcifunction | uint32_t |
| 0x0C | 2 | vendorid | uint16_t |
| 0x0E | 2 | deviceid | uint16_t |
| 0x10 | 2 | ssvid | uint16_t |
| 0x12 | 2 | ssid | uint16_t |
| 0x14 | 4 | revision | uint32_t |
| 0x18 | 4 | imagelength | uint32_t |

#### gop_vbios_content

struct, 29 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 28 | vbiosheader | vfct_image_header |
| 0x1C | 1 | vbioscontent | uint8_t[1] |

#### gop_lib1_content

struct, 29 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 28 | lib1header | vfct_image_header |
| 0x1C | 1 | lib1content | uint8_t[1] |
