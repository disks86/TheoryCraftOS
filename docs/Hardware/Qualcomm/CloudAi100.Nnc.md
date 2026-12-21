# Qualcomm Cloud AI 100: NNC message reference

Generated companion of [CloudAi100.md](CloudAi100.md). It lists the enumerations and the byte layouts of the NNC
(neural network control) messages that a user-mode runtime places inside the QAIC_MANAGE ioctl and that the kernel
forwards to the QSM firmware over the QAIC_CONTROL MHI channel. The layouts come from the Mesa earthqaic copy of
the runtime headers (`mesa/src/gallium/drivers/earthqaic/qaic/c_inc`), laid out by clang for x86-64 Linux. All
fields are little-endian. Offsets and sizes are in bytes. Structures from `HostApiInfo.h` and `NspCmdProtocol.h`
are packed (alignment 1); all others use natural alignment and end on an 8-byte boundary.

Only the transaction header and the transactions the kernel parses are checked by the kernel; the command
structures (`nnc_cmd_*`) are opaque to it and interpreted only by the QSM firmware. Enumerators without an explicit value
are numbered from the previous one, as in C. `nnc_status_code_t` values are signed 32-bit integers; 0 is success.

## Constants

| Name | Value | Header |
|---|---|---|
| `StatusQuerySerialSize` | `16` | `HostApiInfo.h` |
| `StatusQueryBoardSerialSize` | `32` | `HostApiInfo.h` |
| `fwQCImageVersionStringSize` | `38` | `HostApiInfo.h` |
| `fwOEMImageVersionStringSize` | `32` | `HostApiInfo.h` |
| `fwImageVariantStringSize` | `16` | `HostApiInfo.h` |
| `QDEVICE_FEATURE_MAX_BITS` | `(64)` | `HostApiInfo.h` |
| `SHARED_IMEM_SBL_IMAGE_NAME_LEN` | `0x18` | `HostApiInfo.h` |
| `deviceInfoFormatVersion` | `12` | `HostApiInfo.h` |
| `nnncQCImageVersionStringSize` | `64` | `HostApiInfo.h` |
| `nnncOEMImageVersionStringSize` | `48` | `HostApiInfo.h` |
| `nnncImageVariantStringSize` | `48` | `HostApiInfo.h` |
| `NSP_CMD_NON_NPL_DMA_DESCRIPTORS` | `(4)` | `NspCmdProtocol.h` |
| `NSP_CMD_REQ_DMA_DESCR_INDEX` | `(0)` | `NspCmdProtocol.h` |
| `NSP_CMD_EDB_DMA_DESCR_INDEX` | `(1)` | `NspCmdProtocol.h` |
| `NSP_NPL_REQ_DMA_DESCR_INDEX` | `(2)` | `NspCmdProtocol.h` |
| `NSP_CMD_RSP_DMA_DESCR_INDEX` | `(-2)` | `NspCmdProtocol.h` |
| `NSP_CMD_DUMMY_DMA_DESCR_INDEX` | `(-1)` | `NspCmdProtocol.h` |
| `NNC_ACTIVATION_CMD_TYPE_MAX_COMMANDS` | `(8)` | `hostNncActivateDeactivateMessages.h` |
| `NNC_MAX_STRING_LENGTH` | `64` | `hostNncLoadUnloadMessages.h` |
| `FIXED_AES_NONCE_LENGTH` | `12` | `hostNncLoadUnloadMessages.h` |
| `ENCRYPTED_MEK_LENGTH` | `(16 + 16)` | `hostNncLoadUnloadMessages.h` |
| `P384_PUB_KEY_LENGTH` | `97` | `hostNncLoadUnloadMessages.h` |
| `NNC_VC_RESERVATION_ID_DEFAULT` | `(-1)` | `hostNncResourceReservationMessages.h` |
| `NNC_VC_RESERVATION_ID_SKIP` | `(0xFE)` | `hostNncResourceReservationMessages.h` |
| `MANAGE_MAX_MSG_LENGTH` | `4096` | `hostNncTransactionMessages.h` |

## Enumerations

### nnc_transaction_device_flag_bitpos_type_t

Defined in `HostApiInfo.h`.

| Name | Value |
|---|---|
| `NNC_DEVICE_FEATURE_FLAG_AUTO_SKU_BITPOS` | `0` |
| `NNC_DEVICE_FEATURE_FLAG_DPS_FLAG_BIT` | `1` |
| `NNC_DEVICE_FEATURE_FLAG_HBE_FLAG_BIT` | `2` |
| `NNC_DEVICE_FEATURE_FLAG_HBOOT_FLAG_BIT` | `3` |
| `NNC_DEVICE_FEATURE_FLAG_SSR_FLAG_BIT` | `4` |
| `NNC_DEVICE_FEATURE_FLAG_MQ_FLAG_BIT` | `5` |
| `NNC_DEVICE_FEATURE_FLAG_ECC_DDR_FLAG_BIT` | `6` |
| `NNC_DEVICE_FEATURE_PAGE_RET_FLAG_BIT` | `7` |
| `NNC_DEVICE_FEATURE_SECURE_BOOT_FLAG_BIT` | `8` |
| `NNC_DEVICE_FEATURE_SOC_DEBUG_FLAG_BIT` | `9` |
| `NNC_DEVICE_FEATURE_FLAG_NUM_BITS` | `10` |

### nnc_transaction_sku_query_type_t

Defined in `HostApiInfo.h`.

| Name | Value |
|---|---|
| `NNC_TRANSACTION_SKU_TYPE_DEV_INVALID_SKU` | `0` |
| `NNC_TRANSACTION_SKU_TYPE_DEV_M_2_SKU` | `1` |
| `NNC_TRANSACTION_SKU_TYPE_DEV_PCIE_SKU` | `2` |
| `NNC_TRANSACTION_SKU_TYPE_DEV_PCIE_PRO_SKU` | `3` |
| `NNC_TRANSACTION_SKU_TYPE_DEV_PCIE_LITE_SKU` | `4` |
| `NNC_TRANSACTION_SKU_TYPE_DEV_PCIE_ULTRA_SKU` | `5` |
| `NNC_TRANSACTION_SKU_TYPE_DEV_AUTO_SKU` | `6` |
| `NNC_TRANSACTION_SKU_TYPE_DEV_PCIE_ULTRA_PLUS_SKU` | `7` |
| `NNC_TRANSACTION_SKU_TYPE_DEV_PCIE_080_SKU` | `8` |
| `NNC_TRANSACTION_SKU_TYPE_DEV_PCIE_ULTRA_080_SKU` | `9` |
| `NNC_TRANSACTION_SKU_TYPE_DEV_MAX_SKU` | `10` |
| `NNC_TRANSACTION_SKU_TYPE_ENUM_MAX` | `UINT8_MAX` |

### nnc_reservation_type_t

Defined in `hostNncActivateDeactivateMessages.h`.

| Name | Value |
|---|---|
| `NNC_RESERVATION_NONE` | `0` |
| `NNC_RESERVATION_RESOURCE_GROUP` | `1` |
| `NNC_RESERVATION_ACTIVATION` | `2` |
| `NNC_RESERVATION_TYPE_ENUM_MAX` | `INT_MAX` |

### nnc_activation_state_type_t

Defined in `hostNncActivateDeactivateMessages.h`.

| Name | Value |
|---|---|
| `NNC_ACTIVATION_STATE_CMD_STANDBY` | `0` |
| `NNC_ACTIVATION_STATE_CMD_READY` | `1` |
| `NNC_ACTIVATION_STATE_CMD_DEACTIVATE` | `2` |
| `NNC_ACTIVATION_STATE_INVAL` | `3` |
| `NNC_ACTIVATION_STATE_CMD_TYPE_MAX` | `4` |
| `NNC_ACTIVATION_STATE_ENUM_MAX` | `INT_MAX` |

### nnc_cmd_device_config_options_t

Defined in `hostNncResourceReservationMessages.h`.

| Name | Value |
|---|---|
| `NNC_DEV_CONFIG_DMA_PC` | `1` |
| `NNC_DEV_CONFIG_MAX` | `NNC_DEV_CONFIG_DMA_PC` |
| `NNC_INVAL_CONFIG` | `INT_MAX` |

### nnc_transaction_type_t

Defined in `hostNncTransactionMessages.h`.

| Name | Value |
|---|---|
| `NNC_TRANSACTION_TYPE_UNDEFINED` | `0` |
| `NNC_TRANSACTION_TYPE_PASSTHROUGH_UK` | `1` |
| `NNC_TRANSACTION_TYPE_PASSTHROUGH_KU` | `2` |
| `NNC_TRANSACTION_TYPE_PASSTHROUGH_RESP` | `3` |
| `NNC_TRANSACTION_TYPE_PASSTHROUGH_REQ` | `4` |
| `NNC_TRANSACTION_TYPE_DMA_XFER_UK` | `5` |
| `NNC_TRANSACTION_TYPE_DMA_XFER_REQ` | `6` |
| `NNC_TRANSACTION_TYPE_SETUP_VC_UK` | `7` |
| `NNC_TRANSACTION_TYPE_VC_SETUP_RESP` | `8` |
| `NNC_TRANSACTION_TYPE_VC_SETUP_REQ` | `9` |
| `NNC_TRANSACTION_TYPE_TEARDOWN_VC_UK` | `10` |
| `NNC_TRANSACTION_TYPE_VC_TEARDOWN_RESP` | `11` |
| `NNC_TRANSACTION_TYPE_STATUS_UK` | `12` |
| `NNC_TRANSACTION_TYPE_STATUS_KU` | `13` |
| `NNC_TRANSACTION_TYPE_STATUS_RESP` | `14` |
| `NNC_TRANSACTION_TYPE_STATUS_REQ` | `15` |
| `NNC_TRANSACTION_TYPE_TERMINATE_RESP` | `16` |
| `NNC_TRANSACTION_TYPE_TERMINATE_REQ` | `17` |
| `NNC_TRANSACTION_TYPE_DMA_XFER_CONT` | `18` |
| `NNC_TRANSACTION_TYPE_VALIDATE_RESOURCE_GROUP_RESP` | `19` |
| `NNC_TRANSACTION_TYPE_VALIDATE_RESOURCE_GROUP_REQ` | `20` |
| `NNC_TRANSACTION_TYPE_INVALID` | `INT_MAX` |

### nnc_command_type_t

Defined in `hostNncTransactionMessages.h`.

| Name | Value |
|---|---|
| `NNC_COMMAND_TYPE_UNDEFINED` | `0` |
| `NNC_COMMAND_TYPE_LOAD_CONSTANTS_REQ` | `1` |
| `NNC_COMMAND_TYPE_LOAD_CONSTANTS_RESP` | `2` |
| `NNC_COMMAND_TYPE_LOAD_ELF_REQ` | `3` |
| `NNC_COMMAND_TYPE_LOAD_ELF_RESP` | `4` |
| `NNC_COMMAND_TYPE_UNLOAD_CONSTANTS_REQ` | `5` |
| `NNC_COMMAND_TYPE_UNLOAD_CONSTANTS_RESP` | `6` |
| `NNC_COMMAND_TYPE_UNLOAD_ELF_REQ` | `7` |
| `NNC_COMMAND_TYPE_UNLOAD_ELF_RESP` | `8` |
| `NNC_COMMAND_TYPE_ACTIVATE_REQ` | `9` |
| `NNC_COMMAND_TYPE_ACTIVATE_RESP` | `10` |
| `NNC_COMMAND_TYPE_DEACTIVATE_REQ` | `11` |
| `NNC_COMMAND_TYPE_DEACTIVATE_RESP` | `12` |
| `NNC_COMMAND_TYPE_STATUS_REQ` | `13` |
| `NNC_COMMAND_TYPE_STATUS_RESP` | `14` |
| `NNC_COMMAND_TYPE_LOAD_CONSTANTS_EX_REQ` | `15` |
| `NNC_COMMAND_TYPE_LOAD_CONSTANTS_PAYLOAD_REQ` | `16` |
| `NNC_COMMAND_TYPE_TERMINATE_REQ` | `17` |
| `NNC_COMMAND_TYPE_TERMINATE_RESP` | `18` |
| `NNC_COMMAND_TYPE_RESERVE_VC_REQ` | `19` |
| `NNC_COMMAND_TYPE_RESERVE_VC_RESP` | `20` |
| `NNC_COMMAND_TYPE_RELEASE_VC_REQ` | `22` |
| `NNC_COMMAND_TYPE_RELEASE_VC_RESP` | `23` |
| `NNC_COMMAND_TYPE_AC_RESERVATION_REQ` | `24` |
| `NNC_COMMAND_TYPE_AC_RESERVATION_RESP` | `25` |
| `NNC_COMMAND_TYPE_AC_RELEASE_REQ` | `26` |
| `NNC_COMMAND_TYPE_AC_RELEASE_RESP` | `27` |
| `NNC_COMMAND_TYPE_CREATE_RESOURCE_GROUP_REQ` | `28` |
| `NNC_COMMAND_TYPE_CREATE_RESOURCE_GROUP_RESP` | `29` |
| `NNC_COMMAND_TYPE_RELEASE_RESOURCE_GROUP_REQ` | `30` |
| `NNC_COMMAND_TYPE_RELEASE_RESOURCE_GROUP_RESP` | `31` |
| `NNC_COMMAND_TYPE_RESOURCE_INFO_REQ` | `32` |
| `NNC_COMMAND_TYPE_RESOURCE_INFO_RESP` | `33` |
| `NNC_COMMAND_TYPE_PERFORMANCE_INFO_REQ` | `34` |
| `NNC_COMMAND_TYPE_PERFORMANCE_INFO_RESP` | `35` |
| `NNC_COMMAND_TYPE_ACTIVATE_STATE_CMD_REQ` | `36` |
| `NNC_COMMAND_TYPE_ACTIVATE_STATE_CMD_RESP` | `37` |
| `NNC_COMMAND_TYPE_DEVICE_CONFIG_REQ` | `38` |
| `NNC_COMMAND_TYPE_DEVICE_CONFIG_RESP` | `39` |
| `NNC_COMMAND_TYPE_DMA_BUFFER_RESERVATION_REQ` | `40` |
| `NNC_COMMAND_TYPE_DMA_BUFFER_RESERVATION_RESP` | `41` |
| `NNC_COMMAND_TYPE_DMA_BUFFER_RELEASE_REQ` | `42` |
| `NNC_COMMAND_TYPE_DMA_BUFFER_RELEASE_RESP` | `43` |
| `NNC_COMMAND_TYPE_UPDATE_AC_RESERVATION_REQ` | `44` |
| `NNC_COMMAND_TYPE_UPDATE_AC_RESERVATION_RESP` | `45` |
| `NNC_COMMAND_TYPE_MQ_PREACTIVATE_REQ` | `46` |
| `NNC_COMMAND_TYPE_MQ_PREACTIVATE_RESP` | `47` |
| `NNC_COMMAND_TYPE_MQ_ACTIVATE_REQ` | `48` |
| `NNC_COMMAND_TYPE_MQ_ACTIVATE_RESP` | `49` |
| `NNC_COMMAND_TYPE_MQTH_ACTIVATE_REQ` | `50` |
| `NNC_COMMAND_TYPE_MQTH_ACTIVATE_RESP` | `51` |
| `NNC_COMMAND_TYPE_MQTH_DEACTIVATE_REQ` | `52` |
| `NNC_COMMAND_TYPE_MQTH_DEACTIVATE_RESP` | `53` |
| `NNC_COMMAND_TYPE_MQ_POSTACTIVATE_REQ` | `54` |
| `NNC_COMMAND_TYPE_MQ_POSTACTIVATE_RESP` | `55` |
| `NNC_COMMAND_TYPE_ATTESTATION_REQ` | `56` |
| `NNC_COMMAND_TYPE_ATTESTATION_RESP` | `57` |
| `NNC_COMMAND_TYPE_CONSTANTS_DECRYPTION_REQ` | `58` |
| `NNC_COMMAND_TYPE_CONSTANTS_DECRYPTION_RESP` | `59` |
| `NNC_COMMAND_TYPE_LOAD_ELF_DECRYPTION_REQ` | `60` |
| `NNC_COMMAND_TYPE_LOAD_ELF_DECRYPTION_RESP` | `61` |
| `NNC_COMMAND_TYPE_DELAYED_STATUS_REQ` | `62` |
| `NNC_COMMAND_TYPE_WORK_IN_PROGRESS_RESP` | `63` |
| `NNC_COMMAND_TYPE_PROGRESS_CHECK_REQ` | `64` |
| `NNC_COMMAND_TYPE_MAX` | `65` |
| `NNC_COMMAND_TYPE_MAX_SIZE` | `INT_MAX` |

### nnc_status_code_t

Defined in `nncErrors.h`.

| Name | Value |
|---|---|
| `NNC_STATUS_UNDEFINED` | `INT_MIN` |
| `NNC_STATUS_UNKNOWN_ERROR` | `INT_MIN + 1` |
| `NNC_STATUS_LAST` | `-101` |
| `NNC_STATUS_DEVICE_BUSY` | `-101` |
| `NNC_STATUS_DECRYPTION_ERROR` | `-100` |
| `NNC_STATUS_NW_THREAD_AC_CLN_ACK_FAILED_ERROR` | `-99` |
| `NNC_STATUS_NW_THREAD_AC_MQ_SEND_FAILED_ERROR` | `-98` |
| `NNC_STATUS_DMA_CONFIG_ERROR` | `-97` |
| `NNC_STATUS_INVALID_REQUEST` | `-96` |
| `NNC_STATUS_RESOURCE_ERROR` | `-95` |
| `NNC_STATUS_PHFF_P2V_NSP_FAILED` | `-94` |
| `NNC_STATUS_GLIBC_GET_NODE_FAILED` | `-93` |
| `NNC_STATUS_PHFF_PD_MAP_FAILED` | `-92` |
| `NNC_STATUS_HOST_REFCNT_NOT_ZERO_ERROR` | `-91` |
| `NNC_STATUS_NN_RECORD_NOT_FOUND_ERROR` | `-90` |
| `NNC_STATUS_PA_L2_INIT_ERROR` | `-89` |
| `NNC_STATUS_PA_GSM_CONF_MMAP_ERROR` | `-88` |
| `NNC_STATUS_ERROR_NO_NW_TO_DEACTIVATE` | `-87` |
| `NNC_STATUS_PD_MMC_MAP_ERROR` | `-86` |
| `NNC_STATUS_DE_CLN_ACK_FAILED_ERROR` | `-85` |
| `NNC_STATUS_DE_MQ_SEND_FAILED_ERROR` | `-84` |
| `NNC_STATUS_M_WAIT_ON_S_SYNC_CMD_TIMEOUT_ERROR` | `-83` |
| `NNC_STATUS_M_WAIT_ON_S_SYNC_CMD_FAILED_ERROR` | `-82` |
| `NNC_STATUS_PA_MCAST_RANGE_CHANGE_ERROR` | `-81` |
| `NNC_STATUS_PA_SET_MCAST_ERROR` | `-80` |
| `NNC_STATUS_BW_MON_MMAP_ERROR` | `-79` |
| `NNC_STATUS_PA_MN_RSP_W_ERROR` | `-78` |
| `NNC_STATUS_NW_MAP_ERROR` | `-77` |
| `NNC_STATUS_MMCADDR_MAP_ERROR` | `-76` |
| `NNC_STATUS_MQ_SEND_ERROR` | `-75` |
| `NNC_STATUS_PD_SIG_WAIT_ERROR` | `-74` |
| `NNC_STATUS_VER_MISMATCH_ERROR` | `-73` |
| `NNC_STATUS_MMAP_ERROR` | `-72` |
| `NNC_STATUS_AC_SYNC_ERROR` | `-71` |
| `NNC_STATUS_MQ_BAR4_ERROR` | `-70` |
| `NNC_STATUS_MQ_NOT_ENABLED` | `-69` |
| `NNC_STATUS_MQ_UNSUPPORTED` | `-68` |
| `NNC_STATUS_AC_RECORD_NOT_FOUND` | `-67` |
| `NNC_STATUS_DPS_NOT_ENABLED` | `-66` |
| `NNC_STATUS_NSP_MCID_COUNT_EXCEED_MAX_LIMIT` | `-65` |
| `NNC_STATUS_PROTO_NOT_SUPPORTED` | `-64` |
| `NNC_STATUS_GET_ACT_RECORD_ERROR` | `-63` |
| `NNC_STATUS_RETRIEVAL_NSP_4M_METADATA_ERROR` | `-62` |
| `NNC_STATUS_RETRIEVAL_METADATA_ERROR` | `-61` |
| `NNC_SWITCH_CMD_VCID_INVALID` | `-60` |
| `NNC_STATUS_SWITCH_AC_STATE_ERROR` | `-59` |
| `NNC_STATUS_SWITCH_CMD_SEQ_MISMATCH_ERROR` | `-58` |
| `NNC_STATUS_SWITCH_PARAM_ERROR` | `-57` |
| `NNC_STATUS_NUMNSP_RETRIEVAL_ERROR` | `-56` |
| `NNC_STATUS_VCID_RETRIEVAL_ERROR` | `-55` |
| `NNC_STATUS_META_RETRIEVAL_ERROR` | `-54` |
| `NNC_STATUS_RETRIEVAL_PNSP_ID_ERROR` | `-53` |
| `NNC_STATUS_VC_SETUP_ERROR` | `-52` |
| `NNC_STATUS_GSM_CONF_ERROR` | `-51` |
| `NNC_STATUS_DYN_CONST_RESOURCE_NOT_FOUND` | `-50` |
| `NNC_STATUS_L2TCM_INIT_STATE_INVALID_ERROR` | `-49` |
| `NNC_STATUS_RETRIEVAL_L2TCM_INIT_STATE_ERROR` | `-48` |
| `NNC_STATUS_MCID_CONFIG_ERROR` | `-47` |
| `NNC_STATUS_RETRIEVAL_PRO_IMG_ERROR` | `-46` |
| `NNC_STATUS_LUT_UPDATE_FAILED_ERROR` | `-45` |
| `NNC_STATUS_XPU_ERROR` | `-44` |
| `NNC_STATUS_SAFETY_SWIV_ELF_ERROR` | `-43` |
| `NNC_STATUS_SAFETY_SWIV_CONST_ERROR` | `-42` |
| `NNC_STATUS_SAFETY_SWIV_METADATA_ERROR` | `-41` |
| `NNC_STATUS_SAFETY_BCS_MHI_ERROR` | `-40` |
| `NNC_STATUS_SAFETY_BCS_GLINK_ERROR` | `-39` |
| `NNC_STATUS_SAFETY_BCS_METADATA_ERROR` | `-38` |
| `NNC_STATUS_SAFETY_BCS_AC_RECORD_ERROR` | `-37` |
| `NNC_STATUS_SS_UNDER_SSR_ERROR` | `-36` |
| `NNC_STATUS_VC_CONFIGURE_ERROR` | `-35` |
| `NNC_STATUS_QUEUE_TOO_SMALL` | `-34` |
| `NNC_STATUS_MQ_PORT_ALLOC_ERROR` | `-33` |
| `NNC_STATUS_MQ_PORT_INFO_GENERATE_ERROR` | `-32` |
| `NNC_STATUS_MQ_P2P_DMA_REQ_GENERATE_ERROR` | `-31` |
| `NNC_STATUS_MQ_NO_P2P_DMA_REQ_INFO_ERROR` | `-30` |
| `NNC_STATUS_MQ_P2P_DMA_REQ_INFO_ERROR` | `-29` |
| `NNC_STATUS_MQ_TOPOLOGY_INFO_ERROR` | `-28` |
| `NNC_STATUS_MQ_REMOTE_PORT_NOT_FOUND_ERROR` | `-27` |
| `NNC_STATUS_MQ_ACTIVATION_INFO_PARSER_ERROR` | `-26` |
| `NNC_STATUS_MQ_ACTIVATION_INFO_DEVID_ERROR` | `-25` |
| `NNC_STATUS_MQ_PREACTIVATE_INFO_ERROR` | `-24` |
| `NNC_STATUS_MQ_P2P_ERROR` | `-23` |
| `NNC_STATUS_IATU_ALLOC_ERROR` | `-22` |
| `NNC_STATUS_OATU_ALLOC_ERROR` | `-21` |
| `NNC_STATUS_DATABASE_IDS_EXHAUSTED` | `-20` |
| `NNC_STATUS_DATABASE_ID_NOT_FOUND` | `-19` |
| `NNC_STATUS_RESERVATION_IDS_EXHAUSTED` | `-18` |
| `NNC_STATUS_CMD_LENGTH_ERROR` | `-17` |
| `NNC_STATUS_NSP_RESPONSE_ERROR` | `-16` |
| `NNC_STATUS_SEM_ALLOC_ERROR` | `-15` |
| `NNC_STATUS_VC_ALLOC_ERROR` | `-14` |
| `NNC_STATUS_NSP_ALLOC_ERROR` | `-13` |
| `NNC_STATUS_MCID_ALLOC_ERROR` | `-12` |
| `NNC_STATUS_RESOURCE_NOT_FOUND` | `-11` |
| `NNC_STATUS_BUFFER_TOO_SMALL` | `-10` |
| `NNC_STATUS_OPERATION_NOT_PERMITTED` | `-9` |
| `NNC_STATUS_NOT_INITIALIZED` | `-8` |
| `NNC_STATUS_TIMED_OUT_WAITING` | `-7` |
| `NNC_STATUS_PARAMETER_ERROR` | `-6` |
| `NNC_STATUS_METADATA_ERROR` | `-5` |
| `NNC_STATUS_MEM_ALLOC_ERROR` | `-4` |
| `NNC_STATUS_UNDEFINED_REQUEST` | `-3` |
| `NNC_STATUS_DMA_ERROR` | `-2` |
| `NNC_STATUS_ERROR` | `-1` |
| `NNC_STATUS_SUCCESS` | `0` |
| `NNC_STATUS_BEGIN` | `NNC_STATUS_SUCCESS` |
| `NNC_STATUS_NONE` | `1` |
| `NNC_STATUS_INVALID_MAX` | `INT_MAX` |

### NspCmdType

Defined in `NspCmdProtocol.h` (a plain `enum`, no typedef); the value goes in `NspCmdPacket.nsp_cmd`.

| Name | Value |
|---|---|
| `NSP_CMD_DEACTIVATE` | `1` |
| `NSP_CMD_SWITCH` | `2` |
| `NSP_CMD_ACTIVATE_NW_THREAD` | `3` |
| `NSP_CMD_LOOPBACK` | `4` |

## Structure layouts

Nested structures are listed by type; their own table gives the inner offsets. A trailing field of size 0
(`[]`) is a variable-length array that continues to the end of the transaction.

### host_api_info_nsp_static_data

Size 168 bytes, alignment 1.

| Offset | Type | Field |
|---|---|---|
| 0 (0x0) | `uint8_t` | `major` |
| 1 (0x1) | `uint8_t` | `minor` |
| 2 (0x2) | `uint8_t` | `patch` |
| 3 (0x3) | `uint8_t` | `build` |
| 4 (0x4) | `uint32_t` | `padding` |
| 8 (0x8) | `char[64]` | `qc` |
| 72 (0x48) | `char[48]` | `oem` |
| 120 (0x78) | `char[48]` | `variant` |

### host_api_info_data_header

Size 8 bytes, alignment 1.

| Offset | Type | Field |
|---|---|---|
| 0 (0x0) | `uint8_t` | `format_version` |
| 1 (0x1) | `uint8_t[7]` | `padding` |

### manage_msg_header

Size 8 bytes, alignment 4.

| Offset | Type | Field |
|---|---|---|
| 0 (0x0) | `uint32_t` | `length` |
| 4 (0x4) | `uint32_t` | `count` |

### nnc_transaction_header

Size 8 bytes, alignment 4.

| Offset | Type | Field |
|---|---|---|
| 0 (0x0) | `int32_t` | `type` |
| 4 (0x4) | `uint32_t` | `len` |

### addr_len_pair

Size 16 bytes, alignment 8.

| Offset | Type | Field |
|---|---|---|
| 0 (0x0) | `uint64_t` | `addr` |
| 8 (0x8) | `uint64_t` | `len` |

### nnc_cmd_load_elf_request

Size 96 bytes, alignment 8.

| Offset | Type | Field |
|---|---|---|
| 0 (0x0) | `uint32_t` | `type` |
| 4 (0x4) | `uint32_t` | `tag` |
| 8 (0x8) | `uint32_t` | `process_id` |
| 12 (0xc) | `uint32_t` | `metadata_crc` |
| 16 (0x10) | `char[64]` | `network_name` |
| 80 (0x50) | `uint64_t` | `data_length` |
| 88 (0x58) | `uint32_t` | `metadata_flatbuffer_crc` |
| 92 (0x5c) | `uint8_t[4]` | `padding` |

### nnc_cmd_load_elf_response

Size 16 bytes, alignment 4.

| Offset | Type | Field |
|---|---|---|
| 0 (0x0) | `uint32_t` | `type` |
| 4 (0x4) | `uint32_t` | `elf_id` |
| 8 (0x8) | `nnc_status_code_t` | `status_code` |
| 12 (0xc) | `uint32_t` | `padding` |

### nnc_activation_state_cmd

Size 8 bytes, alignment 4.

| Offset | Type | Field |
|---|---|---|
| 0 (0x0) | `activation_id_type_t` | `acid` |
| 4 (0x4) | `nnc_activation_state_type_t` | `cmd` |

### NspCmdPacket

Size 8 bytes, alignment 1.

| Offset | Type | Field |
|---|---|---|
| 0 (0x0) | `NspCmd_t` | `nsp_cmd` |
| 4 (0x4) | `uint32_t` | `cmd_data` |

### NspResponsePacket

Size 8 bytes, alignment 1.

| Offset | Type | Field |
|---|---|---|
| 0 (0x0) | `int32_t` | `rsp_data` |
| 4 (0x4) | `uint32_t` | `nsp_mask` |

### NspCmdResponsePacketVersion1

Size 16 bytes, alignment 1.

| Offset | Type | Field |
|---|---|---|
| 0 (0x0) | `struct NspCmdPacket` | `cmd` |
| 8 (0x8) | `struct NspResponsePacket` | `rsp` |

### host_api_resource_info_t

Size 40 bytes, alignment 1.

| Offset | Type | Field |
|---|---|---|
| 0 (0x0) | `uint32_t` | `dramTotal` |
| 4 (0x4) | `uint32_t` | `dramFree` |
| 8 (0x8) | `uint32_t` | `fragmentationStatus` |
| 12 (0xc) | `uint8_t` | `vcTotal` |
| 13 (0xd) | `uint8_t` | `vcFree` |
| 14 (0xe) | `uint8_t` | `nspTotal` |
| 15 (0xf) | `uint8_t` | `nspFree` |
| 16 (0x10) | `uint32_t` | `mcidTotal` |
| 20 (0x14) | `uint32_t` | `mcidFree` |
| 24 (0x18) | `uint32_t` | `semTotal` |
| 28 (0x1c) | `uint32_t` | `semFree` |
| 32 (0x20) | `uint8_t` | `pcTotal` |
| 33 (0x21) | `uint8_t` | `pcReserved` |
| 34 (0x22) | `uint8_t[6]` | `padding` |

### host_api_performance_info_t

Size 56 bytes, alignment 1.

| Offset | Type | Field |
|---|---|---|
| 0 (0x0) | `uint32_t` | `nspFrequencyHz` |
| 4 (0x4) | `uint32_t` | `ddrFrequencyHz` |
| 8 (0x8) | `uint32_t` | `compFrequencyHz` |
| 12 (0xc) | `uint32_t` | `memFrequencyHz` |
| 16 (0x10) | `uint32_t` | `sysFrequencyHz` |
| 20 (0x14) | `uint32_t` | `padding` |
| 24 (0x18) | `uint64_t` | `peakCompute` |
| 32 (0x20) | `uint64_t` | `dramBw` |
| 40 (0x28) | `uint64_t` | `reserved1` |
| 48 (0x30) | `uint64_t` | `reserved2` |

### host_api_info_dev_data_t

Size 320 bytes, alignment 1.

| Offset | Type | Field |
|---|---|---|
| 0 (0x0) | `uint8_t` | `fwVersion_major` |
| 1 (0x1) | `uint8_t` | `fwVersion_minor` |
| 2 (0x2) | `uint8_t` | `fwVersion_patch` |
| 3 (0x3) | `uint8_t` | `fwVersion_build` |
| 4 (0x4) | `char[38]` | `fwQCImageVersionString` |
| 42 (0x2a) | `char[38]` | `fwOEMImageVersionString` |
| 80 (0x50) | `char[16]` | `fwImageVariantString` |
| 96 (0x60) | `uint32_t` | `hwVersion` |
| 100 (0x64) | `char[16]` | `serial` |
| 116 (0x74) | `char[32]` | `board_serial` |
| 148 (0x94) | `uint32_t` | `compilerVersion` |
| 152 (0x98) | `host_api_resource_info_t` | `resource_info` |
| 192 (0xc0) | `host_api_performance_info_t` | `perf_info` |
| 248 (0xf8) | `uint32_t` | `numLoadedConsts` |
| 252 (0xfc) | `uint32_t` | `numConstsInUse` |
| 256 (0x100) | `uint8_t` | `numLoadedNWs` |
| 257 (0x101) | `uint8_t` | `numActiveNWs` |
| 258 (0x102) | `uint16_t` | `metaVerMaj` |
| 260 (0x104) | `uint16_t` | `metaVerMin` |
| 262 (0x106) | `uint16_t` | `nncCommandProtocolMajorVersion` |
| 264 (0x108) | `uint16_t` | `nncCommandProtocolMinorVersion` |
| 266 (0x10a) | `char[24]` | `sbl_image_name` |
| 290 (0x122) | `uint8_t` | `need_reset_to_retire_pages` |
| 291 (0x123) | `uint8_t[1]` | `padding1` |
| 292 (0x124) | `uint32_t` | `pvs_image_version` |
| 296 (0x128) | `uint64_t` | `nsp_pgmask` |
| 304 (0x130) | `uint64_t` | `qts_time_offset_usecs` |
| 312 (0x138) | `uint32_t` | `num_retired_pages` |
| 316 (0x13c) | `uint8_t` | `sku_type` |
| 317 (0x13d) | `uint8_t` | `complex_id` |
| 318 (0x13e) | `uint8_t[2]` | `padding3` |

### host_api_info_nsp_data_t

Size 168 bytes, alignment 1.

| Offset | Type | Field |
|---|---|---|
| 0 (0x0) | `struct host_api_info_nsp_static_data` | `nsp_fw_version` |

### host_api_info_data_t

Size 496 bytes, alignment 1.

| Offset | Type | Field |
|---|---|---|
| 0 (0x0) | `struct host_api_info_data_header` | `header` |
| 8 (0x8) | `host_api_info_dev_data_t` | `dev_data` |
| 328 (0x148) | `host_api_info_nsp_data_t` | `nsp_data` |

### manage_msg

Size 4096 bytes, alignment 4.

| Offset | Type | Field |
|---|---|---|
| 0 (0x0) | `struct manage_msg_header` | `header` |
| 8 (0x8) | `uint8_t[4088]` | `data` |

### nnc_activation_state_cmd_request

Size 72 bytes, alignment 4.

| Offset | Type | Field |
|---|---|---|
| 0 (0x0) | `uint32_t` | `type` |
| 4 (0x4) | `uint32_t` | `num_cmds` |
| 8 (0x8) | `nnc_activaiton_state_cmd_t[8]` | `ac_cmd` |

### nnc_activation_state_cmd_response

Size 8 bytes, alignment 4.

| Offset | Type | Field |
|---|---|---|
| 0 (0x0) | `uint32_t` | `type` |
| 4 (0x4) | `nnc_status_code_t` | `status_code` |

### nnc_cmd_activate_request

Size 48 bytes, alignment 4.

| Offset | Type | Field |
|---|---|---|
| 0 (0x0) | `uint32_t` | `type` |
| 4 (0x4) | `uint32_t` | `process_id` |
| 8 (0x8) | `uint32_t` | `constants_id` |
| 12 (0xc) | `uint32_t` | `elf_id` |
| 16 (0x10) | `nnc_reservation_type_t` | `reservation_type` |
| 20 (0x14) | `int32_t` | `resource_res_id` |
| 24 (0x18) | `uint32_t` | `opt_vc_setup` |
| 28 (0x1c) | `int32_t` | `vc_res_id` |
| 32 (0x20) | `nnc_activation_state_type_t` | `initial_activation_state` |
| 36 (0x24) | `uint32_t` | `dma_type` |
| 40 (0x28) | `uint8_t` | `opt_support_datapath_switching` |
| 41 (0x29) | `uint8_t[7]` | `padding` |

### nnc_cmd_activate_response

Size 96 bytes, alignment 8.

| Offset | Type | Field |
|---|---|---|
| 0 (0x0) | `uint32_t` | `type` |
| 4 (0x4) | `nnc_status_code_t` | `status_code` |
| 8 (0x8) | `uint32_t` | `activation_id` |
| 12 (0xc) | `uint32_t` | `virtual_channel_id` |
| 16 (0x10) | `uint64_t` | `static_ddr_base` |
| 24 (0x18) | `uint64_t` | `dynamic_ddr_base` |
| 32 (0x20) | `uint64_t` | `mcid_base` |
| 40 (0x28) | `uint64_t` | `mcid_base_dma_cmd` |
| 48 (0x30) | `uint32_t` | `dma_type` |
| 52 (0x34) | `uint32_t` | `pc_mask` |
| 56 (0x38) | `uint64_t` | `cmd_nsp_base_polling_addr` |
| 64 (0x40) | `uint32_t` | `cmd_nsp_polling_info_size` |
| 68 (0x44) | `uint32_t` | `cmd_nsp_polling_data` |
| 72 (0x48) | `uint64_t` | `cmd_doorbell_addr` |
| 80 (0x50) | `uint8_t` | `cmd_doorbell_length` |
| 81 (0x51) | `uint8_t` | `cmd_doorbell_valid` |
| 84 (0x54) | `uint32_t` | `nspMask` |
| 88 (0x58) | `uint8_t[2]` | `padding` |

### nnc_cmd_attestation_request

Size 8 bytes, alignment 4.

| Offset | Type | Field |
|---|---|---|
| 0 (0x0) | `uint32_t` | `type` |
| 4 (0x4) | `uint32_t` | `size` |
| 8 (0x8) | `uint8_t[]` | `data` |

### nnc_cmd_attestation_response

Size 8 bytes, alignment 4.

| Offset | Type | Field |
|---|---|---|
| 0 (0x0) | `uint32_t` | `type` |
| 4 (0x4) | `uint32_t` | `size` |
| 8 (0x8) | `uint8_t[]` | `data` |

### nnc_cmd_constants_decryption_request

Size 176 bytes, alignment 4.

| Offset | Type | Field |
|---|---|---|
| 0 (0x0) | `uint32_t` | `type` |
| 4 (0x4) | `uint32_t` | `constants_id` |
| 8 (0x8) | `uint8_t[12]` | `static_constants_nonce` |
| 20 (0x14) | `uint8_t[12]` | `dynamic_constants_nonce` |
| 32 (0x20) | `uint8_t[12]` | `encrypted_mek_nonce` |
| 44 (0x2c) | `uint8_t[32]` | `encrypted_mek` |
| 76 (0x4c) | `uint8_t[97]` | `encrypted_mek_pub` |
| 173 (0xad) | `uint8_t[3]` | `padding` |

### nnc_cmd_constants_decryption_response

Size 8 bytes, alignment 4.

| Offset | Type | Field |
|---|---|---|
| 0 (0x0) | `uint32_t` | `type` |
| 4 (0x4) | `nnc_status_code_t` | `status_code` |

### nnc_cmd_create_activation_reservation_request

Size 56 bytes, alignment 8.

| Offset | Type | Field |
|---|---|---|
| 0 (0x0) | `uint32_t` | `type` |
| 4 (0x4) | `uint32_t` | `process_id` |
| 8 (0x8) | `int32_t` | `source_grp_id` |
| 12 (0xc) | `uint32_t` | `padding` |
| 16 (0x10) | `uint64_t` | `static_shddr_size` |
| 24 (0x18) | `uint64_t` | `dynamic_shddr_size` |
| 32 (0x20) | `uint32_t` | `num_nsp` |
| 36 (0x24) | `uint32_t` | `num_mcid` |
| 40 (0x28) | `uint64_t` | `l2region_size` |
| 48 (0x30) | `uint16_t` | `num_networks` |
| 50 (0x32) | `uint8_t[6]` | `padding2` |

### nnc_cmd_create_activation_reservation_response

Size 16 bytes, alignment 4.

| Offset | Type | Field |
|---|---|---|
| 0 (0x0) | `uint32_t` | `type` |
| 4 (0x4) | `nnc_status_code_t` | `status_code` |
| 8 (0x8) | `int32_t` | `ac_res_id` |
| 12 (0xc) | `uint16_t` | `pnsp_mask` |
| 14 (0xe) | `uint8_t[2]` | `padding` |

### nnc_cmd_create_resource_group_request

Size 72 bytes, alignment 8.

| Offset | Type | Field |
|---|---|---|
| 0 (0x0) | `uint32_t` | `type` |
| 4 (0x4) | `uint32_t` | `process_id` |
| 8 (0x8) | `int32_t` | `source_grp_id` |
| 12 (0xc) | `uint32_t` | `num_nsp` |
| 16 (0x10) | `uint32_t` | `num_mcid` |
| 20 (0x14) | `uint32_t` | `num_sem` |
| 24 (0x18) | `uint32_t` | `num_vc` |
| 28 (0x1c) | `uint32_t` | `padding` |
| 32 (0x20) | `uint64_t` | `static_shddr_size` |
| 40 (0x28) | `uint64_t` | `dynamic_shddr_size` |
| 48 (0x30) | `uint64_t` | `l2region_size` |
| 56 (0x38) | `uint64_t` | `mem_size` |
| 64 (0x40) | `uint16_t` | `num_networks` |
| 66 (0x42) | `uint8_t[6]` | `padding2` |

### nnc_cmd_create_resource_group_response

Size 16 bytes, alignment 4.

| Offset | Type | Field |
|---|---|---|
| 0 (0x0) | `uint32_t` | `type` |
| 4 (0x4) | `nnc_status_code_t` | `status_code` |
| 8 (0x8) | `int32_t` | `res_grp_id` |
| 12 (0xc) | `uint32_t` | `padding` |

### nnc_cmd_create_vc_reservation_request

Size 32 bytes, alignment 4.

| Offset | Type | Field |
|---|---|---|
| 0 (0x0) | `uint32_t` | `type` |
| 4 (0x4) | `uint32_t` | `process_id` |
| 8 (0x8) | `uint32_t` | `num_sem` |
| 12 (0xc) | `int32_t` | `source_grp_id` |
| 16 (0x10) | `uint32_t` | `dma_option` |
| 20 (0x14) | `uint32_t` | `mem_cmd_block_size` |
| 24 (0x18) | `uint8_t` | `assign_special_use_sem` |
| 25 (0x19) | `uint8_t[7]` | `padding` |

### nnc_cmd_create_vc_reservation_response

Size 40 bytes, alignment 8.

| Offset | Type | Field |
|---|---|---|
| 0 (0x0) | `uint32_t` | `type` |
| 4 (0x4) | `nnc_status_code_t` | `status_code` |
| 8 (0x8) | `uint32_t` | `vcresid` |
| 12 (0xc) | `uint32_t` | `virtual_channel_id` |
| 16 (0x10) | `uint32_t` | `dma_type` |
| 20 (0x14) | `uint32_t` | `pc_mask` |
| 24 (0x18) | `uint8_t` | `special_use_sem_id_included` |
| 25 (0x19) | `uint8_t` | `padding` |
| 26 (0x1a) | `uint16_t` | `special_use_sem_id` |
| 28 (0x1c) | `uint32_t` | `mem_cmd_block_size` |
| 32 (0x20) | `uint64_t` | `mem_cmd_block_base_addr` |

### nnc_cmd_deactivate_request

Size 16 bytes, alignment 4.

| Offset | Type | Field |
|---|---|---|
| 0 (0x0) | `uint32_t` | `type` |
| 4 (0x4) | `uint32_t` | `activation_id` |
| 8 (0x8) | `uint32_t` | `opt_vc_teardown` |
| 12 (0xc) | `uint32_t` | `padding` |

### nnc_cmd_deactivate_response

Size 8 bytes, alignment 4.

| Offset | Type | Field |
|---|---|---|
| 0 (0x0) | `uint32_t` | `type` |
| 4 (0x4) | `nnc_status_code_t` | `status_code` |

### nnc_cmd_delayed_status_request

Size 8 bytes, alignment 4.

| Offset | Type | Field |
|---|---|---|
| 0 (0x0) | `uint32_t` | `type` |
| 4 (0x4) | `uint16_t` | `delay_time_sec` |
| 6 (0x6) | `uint8_t[2]` | `padding` |

### nnc_cmd_device_config_request

Size 16 bytes, alignment 4.

| Offset | Type | Field |
|---|---|---|
| 0 (0x0) | `uint32_t` | `type` |
| 4 (0x4) | `uint32_t` | `process_id` |
| 8 (0x8) | `nnc_cmd_device_config_options_t` | `config_options` |
| 12 (0xc) | `uint32_t` | `num_pc_dedicated` |

### nnc_cmd_device_config_response

Size 8 bytes, alignment 4.

| Offset | Type | Field |
|---|---|---|
| 0 (0x0) | `uint32_t` | `type` |
| 4 (0x4) | `nnc_status_code_t` | `status_code` |

### nnc_cmd_load_constants_ex_request

Size 80 bytes, alignment 4.

| Offset | Type | Field |
|---|---|---|
| 0 (0x0) | `uint32_t` | `type` |
| 4 (0x4) | `uint32_t` | `process_id` |
| 8 (0x8) | `char[64]` | `constants_name` |
| 72 (0x48) | `uint32_t` | `descriptor_len` |
| 76 (0x4c) | `uint32_t` | `padding` |
| 80 (0x50) | `uint8_t[]` | `descriptor` |

### nnc_cmd_load_constants_payload_request

Size 32 bytes, alignment 8.

| Offset | Type | Field |
|---|---|---|
| 0 (0x0) | `uint32_t` | `type` |
| 4 (0x4) | `uint32_t` | `process_id` |
| 8 (0x8) | `uint32_t` | `tag` |
| 12 (0xc) | `uint32_t` | `constants_id` |
| 16 (0x10) | `uint64_t` | `data_length` |
| 24 (0x18) | `uint64_t` | `offset` |

### nnc_cmd_load_constants_request

Size 88 bytes, alignment 8.

| Offset | Type | Field |
|---|---|---|
| 0 (0x0) | `uint32_t` | `type` |
| 4 (0x4) | `uint32_t` | `process_id` |
| 8 (0x8) | `uint32_t` | `tag` |
| 12 (0xc) | `uint32_t` | `constants_crc` |
| 16 (0x10) | `uint64_t` | `data_length` |
| 24 (0x18) | `char[64]` | `constants_name` |

### nnc_cmd_load_constants_response

Size 16 bytes, alignment 4.

| Offset | Type | Field |
|---|---|---|
| 0 (0x0) | `uint32_t` | `type` |
| 4 (0x4) | `uint32_t` | `constants_id` |
| 8 (0x8) | `nnc_status_code_t` | `status_code` |
| 12 (0xc) | `uint32_t` | `padding` |

### nnc_cmd_load_elf_decryption_request

Size 256 bytes, alignment 8.

| Offset | Type | Field |
|---|---|---|
| 0 (0x0) | `struct nnc_cmd_load_elf_request` | `load_req` |
| 96 (0x60) | `uint8_t[12]` | `nw_elf_nonce` |
| 108 (0x6c) | `uint8_t[12]` | `encrypted_mek_nonce` |
| 120 (0x78) | `uint8_t[32]` | `encrypted_mek` |
| 152 (0x98) | `uint8_t[97]` | `encrypted_mek_pub` |
| 249 (0xf9) | `uint8_t[7]` | `padding` |

### nnc_cmd_load_elf_decryption_response

Size 16 bytes, alignment 4.

| Offset | Type | Field |
|---|---|---|
| 0 (0x0) | `struct nnc_cmd_load_elf_response` | `load_resp` |

### nnc_cmd_performance_info_request

Size 8 bytes, alignment 4.

| Offset | Type | Field |
|---|---|---|
| 0 (0x0) | `uint32_t` | `type` |
| 4 (0x4) | `uint32_t` | `padding` |

### nnc_cmd_performance_info_response

Size 64 bytes, alignment 4.

| Offset | Type | Field |
|---|---|---|
| 0 (0x0) | `uint32_t` | `type` |
| 4 (0x4) | `nnc_status_code_t` | `status_code` |
| 8 (0x8) | `host_api_performance_info_t` | `performance_info` |

### nnc_cmd_progress_check_request

Size 8 bytes, alignment 4.

| Offset | Type | Field |
|---|---|---|
| 0 (0x0) | `uint32_t` | `type` |
| 4 (0x4) | `uint32_t` | `transaction_id` |

### nnc_cmd_release_activation_reservation_request

Size 8 bytes, alignment 4.

| Offset | Type | Field |
|---|---|---|
| 0 (0x0) | `uint32_t` | `type` |
| 4 (0x4) | `int32_t` | `ac_res_id` |

### nnc_cmd_release_activation_reservation_response

Size 8 bytes, alignment 4.

| Offset | Type | Field |
|---|---|---|
| 0 (0x0) | `uint32_t` | `type` |
| 4 (0x4) | `nnc_status_code_t` | `status_code` |

### nnc_cmd_release_resource_group_request

Size 8 bytes, alignment 4.

| Offset | Type | Field |
|---|---|---|
| 0 (0x0) | `uint32_t` | `type` |
| 4 (0x4) | `int32_t` | `res_grp_id` |

### nnc_cmd_release_resource_group_response

Size 8 bytes, alignment 4.

| Offset | Type | Field |
|---|---|---|
| 0 (0x0) | `uint32_t` | `type` |
| 4 (0x4) | `nnc_status_code_t` | `status_code` |

### nnc_cmd_release_vc_reservation_request

Size 8 bytes, alignment 4.

| Offset | Type | Field |
|---|---|---|
| 0 (0x0) | `uint32_t` | `type` |
| 4 (0x4) | `uint32_t` | `vcresid` |

### nnc_cmd_release_vc_reservation_response

Size 8 bytes, alignment 4.

| Offset | Type | Field |
|---|---|---|
| 0 (0x0) | `uint32_t` | `type` |
| 4 (0x4) | `nnc_status_code_t` | `status_code` |

### nnc_cmd_resource_info_request

Size 16 bytes, alignment 4.

| Offset | Type | Field |
|---|---|---|
| 0 (0x0) | `uint32_t` | `type` |
| 4 (0x4) | `uint32_t` | `process_id` |
| 8 (0x8) | `int32_t` | `res_grp_id` |
| 12 (0xc) | `uint32_t` | `padding` |

### nnc_cmd_resource_info_response

Size 56 bytes, alignment 4.

| Offset | Type | Field |
|---|---|---|
| 0 (0x0) | `uint32_t` | `type` |
| 4 (0x4) | `int32_t` | `res_grp_id` |
| 8 (0x8) | `host_api_resource_info_t` | `resource_info` |
| 48 (0x30) | `nnc_status_code_t` | `status_code` |
| 52 (0x34) | `uint32_t` | `padding` |

### nnc_cmd_status_request

Size 8 bytes, alignment 4.

| Offset | Type | Field |
|---|---|---|
| 0 (0x0) | `uint32_t` | `type` |
| 4 (0x4) | `uint8_t` | `info_type` |
| 5 (0x5) | `uint8_t[3]` | `padding` |

### nnc_cmd_status_query_response

Size 504 bytes, alignment 4.

| Offset | Type | Field |
|---|---|---|
| 0 (0x0) | `uint32_t` | `type` |
| 4 (0x4) | `nnc_status_code_t` | `status_code` |
| 8 (0x8) | `host_api_info_data_t` | `info` |

### nnc_cmd

Size 8 bytes, alignment 4.

| Offset | Type | Field |
|---|---|---|
| 0 (0x0) | `uint32_t` | `type` |
| 4 (0x4) | `uint32_t` | `padding` |
| 8 (0x8) | `uint8_t[]` | `data` |

### nnc_cmd_unload_constants_request

Size 8 bytes, alignment 4.

| Offset | Type | Field |
|---|---|---|
| 0 (0x0) | `uint32_t` | `type` |
| 4 (0x4) | `uint32_t` | `constants_id` |

### nnc_cmd_unload_constants_response

Size 8 bytes, alignment 4.

| Offset | Type | Field |
|---|---|---|
| 0 (0x0) | `uint32_t` | `type` |
| 4 (0x4) | `nnc_status_code_t` | `status_code` |

### nnc_cmd_unload_elf_request

Size 8 bytes, alignment 4.

| Offset | Type | Field |
|---|---|---|
| 0 (0x0) | `uint32_t` | `type` |
| 4 (0x4) | `uint32_t` | `elf_id` |

### nnc_cmd_unload_elf_response

Size 8 bytes, alignment 4.

| Offset | Type | Field |
|---|---|---|
| 0 (0x0) | `uint32_t` | `type` |
| 4 (0x4) | `nnc_status_code_t` | `status_code` |

### nnc_cmd_update_ac_reservation_request

Size 24 bytes, alignment 8.

| Offset | Type | Field |
|---|---|---|
| 0 (0x0) | `uint32_t` | `type` |
| 4 (0x4) | `uint32_t` | `process_id` |
| 8 (0x8) | `int32_t` | `ac_res_id` |
| 12 (0xc) | `uint32_t` | `num_nsp` |
| 16 (0x10) | `uint64_t` | `reserved` |

### nnc_cmd_update_ac_reservation_response

Size 8 bytes, alignment 4.

| Offset | Type | Field |
|---|---|---|
| 0 (0x0) | `uint32_t` | `type` |
| 4 (0x4) | `nnc_status_code_t` | `status_code` |

### nnc_cmd_work_in_progress_response

Size 16 bytes, alignment 4.

| Offset | Type | Field |
|---|---|---|
| 0 (0x0) | `uint32_t` | `type` |
| 4 (0x4) | `uint32_t` | `transaction_id` |
| 8 (0x8) | `uint8_t[8]` | `reserved` |

### nnc_transaction_dma_xfer

Size 16 bytes, alignment 8.

| Offset | Type | Field |
|---|---|---|
| 0 (0x0) | `struct nnc_transaction_header` | `header` |
| 8 (0x8) | `uint32_t` | `tag` |
| 12 (0xc) | `uint32_t` | `count` |
| 16 (0x10) | `addr_len_pair_t[]` | `alp` |

### nnc_transaction_passthrough

Size 16 bytes, alignment 4.

| Offset | Type | Field |
|---|---|---|
| 0 (0x0) | `struct nnc_transaction_header` | `header` |
| 8 (0x8) | `struct nnc_cmd` | `cmd` |

### nnc_transaction_status_request

Size 8 bytes, alignment 4.

| Offset | Type | Field |
|---|---|---|
| 0 (0x0) | `struct nnc_transaction_header` | `header` |

### nnc_transaction_status_response

Size 24 bytes, alignment 8.

| Offset | Type | Field |
|---|---|---|
| 0 (0x0) | `struct nnc_transaction_header` | `header` |
| 8 (0x8) | `uint16_t` | `major_version` |
| 10 (0xa) | `uint16_t` | `minor_version` |
| 12 (0xc) | `nnc_status_code_t` | `status_code` |
| 16 (0x10) | `uint64_t` | `device_flags` |

### nnc_transaction

Size 8 bytes, alignment 4.

| Offset | Type | Field |
|---|---|---|
| 0 (0x0) | `struct nnc_transaction_header` | `header` |
| 8 (0x8) | `uint8_t[]` | `data` |

### nnc_transaction_vc_setup_uk

Size 24 bytes, alignment 4.

| Offset | Type | Field |
|---|---|---|
| 0 (0x0) | `struct nnc_transaction_header` | `header` |
| 8 (0x8) | `uint32_t` | `q_size` |
| 12 (0xc) | `int` | `eventfd` |
| 16 (0x10) | `uint32_t` | `options` |
| 20 (0x14) | `uint32_t` | `padding` |

### nnc_transaction_vc_teardown_uk

Size 16 bytes, alignment 4.

| Offset | Type | Field |
|---|---|---|
| 0 (0x0) | `struct nnc_transaction_header` | `header` |
| 8 (0x8) | `uint32_t` | `virtual_channel_id` |
| 12 (0xc) | `uint32_t` | `padding` |

### union UNNAMED

Size 16 bytes, alignment 1.

| Offset | Type | Field |
|---|---|---|
| 0 (0x0) | `struct NspCmdResponsePacketVersion1` | `cmdResponseV1` |

### NspCmdRspBlock

Size 24 bytes, alignment 1.

| Offset | Type | Field |
|---|---|---|
| 0 (0x0) | `uint32_t` | `version` |
| 4 (0x4) | `uint32_t` | `reserved` |
| 8 (0x8) | `union UNNAMED` | `cmdRsp` |
