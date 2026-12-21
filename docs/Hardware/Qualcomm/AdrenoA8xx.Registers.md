# Adreno A8xx: non-context, GMU and CX registers

Generated from the Mesa register database (`src/freedreno/registers/adreno/a6xx.xml`, `a6xx_gmu.xml`, Mesa
commit 3a97c266) by selecting every register and bit field whose `variants` range includes A8XX. Companion of
[AdrenoA8xx.md](AdrenoA8xx.md); the register state of the 3D pipeline (offsets 0x8000-0xffff) is in
[AdrenoA8xx.StateRegisters.md](AdrenoA8xx.StateRegisters.md), the enumerations in
[AdrenoA8xx.Enums.md](AdrenoA8xx.Enums.md).

Conventions:

- Offsets are in 32-bit words from the start of the GPU register region (`kgsl_3d0_reg_memory`); the byte
  address is `base + 4*offset`. GMU registers (0x1a000-0x1ffff) use the same numbering even though they sit
  in the separate `gmu` region; on SM8750, Kaanapali and Glymur that region starts 0x6c000 bytes above
  the GPU base, so the byte address inside it is `4*offset - 0x6c000`. The GMU always-on registers from
  0x23b00 up are reached the same way.
- A 64-bit register occupies two consecutive words, low word first.
- `Usage` is the database's hint of who writes the register: `init` (once, at start of a command stream),
  `cmd` (outside of render passes), `draw`, `compute`, `blit`, `resolve`, or several of them.
- On A8xx many registers are banked per pipe (BR, BV, LPAC, ...) and per slice; which bank a CPU access
  reaches is chosen by `CP_APERTURE_CNTL_HOST`. See "Access patterns" in the main document.
- A register name ending in `_UNKNOWN_xxxx` is one whose purpose is not known; it is listed because the
  drivers write it.

### 0x00001-0x007ff: RBBM (bus, status, interrupts, clocks, perf counters)

| Offset (dwords) | Register | Bits | Usage | Fields (bit range, name, type) |
|---|---|---|---|---|
| 0x00008 | RBBM_GBIF_CLIENT_QOS_CNTL | 32 |  |  |
| 0x00009 | RBBM_LPAC_GBIF_CLIENT_QOS_CNTL | 32 |  |  |
| 0x0000a | RBBM_GBIF_HALT | 32 |  |  |
| 0x0000b | RBBM_GBIF_HALT_ACK | 32 |  |  |
| 0x00010 | RBBM_WAIT_IDLE_CLOCKS_CNTL | 32 |  |  |
| 0x00011 | RBBM_WAIT_IDLE_CLOCKS_CNTL2 | 32 |  |  |
| 0x00012 | RBBM_STATUS | 32 |  | `0` CP_AHB_BUSY_CX_MASTER : boolean<br>`1` CP_AHB_BUSY_CP_MASTER : boolean<br>`2` CP_BUSY : boolean<br>`3` GFX_DBGC_BUSY : boolean<br>`4` DBGC_PERF_BUSY : boolean<br>`5` VBIF_GX_BUSY : boolean<br>`6` DCMP_BUSY : boolean<br>`7` CMP_BUSY : boolean<br>`8` PC_BUSY : boolean<br>`9` VPC_BUSY : boolean<br>`10` UCHE_BUSY : boolean<br>`11` VSC_BUSY : boolean<br>`12` HLSQ_BUSY : boolean<br>`13` UFC_BUSY : boolean<br>`14` UNSLICE_TOP_BUSY : boolean<br>`17` CP_SLICE_RL_BUSY : boolean<br>`18` UNSLICE_BUSY_IGN_AHB_CP : boolean<br>`19` UNSLICE_BUSY_IGN_AHB : boolean<br>`20` CP_SLICE_BUSY : boolean<br>`21` SLICE_BUSY_IGN_CP : boolean<br>`22` GPU_BUSY_IGN_AHB_CP : boolean<br>`23` GPU_BUSY_IGN_AHB : boolean |
| 0x00013 | RBBM_STATUS1 | 32 |  |  |
| 0x00015 | RBBM_GFX_STATUS | 32 |  |  |
| 0x00016 | RBBM_GFX_STATUS1 | 32 |  |  |
| 0x00018 | RBBM_LPAC_STATUS | 32 |  |  |
| 0x0001a | RBBM_GFX_BR_STATUS | 32 |  |  |
| 0x0001c | RBBM_GFX_BV_STATUS | 32 |  |  |
| 0x0001e | RBBM_MISC_STATUS | 32 |  | `0` SMMU_STALLED_ON_FAULT : boolean |
| 0x00029 | RBBM_RAC_THRESHOLD_CNT | 32 |  |  |
| 0x0002d | RBBM_ISDB_CNT | 32 |  |  |
| 0x0002e | RBBM_SNAPSHOT_STATUS | 32 |  |  |
| 0x0002f | RBBM_INTERFACE_HANG_INT_CNTL | 32 |  |  |
| 0x00061 | RBBM_INT_CLEAR_CMD | 32 |  | layout `A6XX_RBBM_INT_0_MASK` (see "Shared bit layouts") |
| 0x00062 | RBBM_INT_0_MASK | 32 |  | layout `A6XX_RBBM_INT_0_MASK` (see "Shared bit layouts") |
| 0x00064 | RBBM_INT_2_MASK | 32 |  |  |
| 0x0006a | RBBM_INT_0_STATUS | 32 |  | layout `A6XX_RBBM_INT_0_MASK` (see "Shared bit layouts") |
| 0x00071 | RBBM_SW_FUSE_INT_STATUS | 32 |  |  |
| 0x00072 | RBBM_SW_FUSE_INT_MASK | 32 |  |  |
| 0x00073 | RBBM_SW_RESET_CMD | 32 |  |  |
| 0x0007d | RBBM_POWER_UP_RESET_SW_OVERRIDE | 32 |  |  |
| 0x0007e | RBBM_POWER_UP_RESET_SW_BV_OVERRIDE | 32 |  |  |
| 0x0009a | RBBM_CLOCK_CNTL_GLOBAL | 32 |  |  |
| 0x0009b | RBBM_CGC_GLOBAL_LOAD_CMD | 32 |  |  |
| 0x0009c | RBBM_CGC_P2S_TRIG_CMD | 32 |  |  |
| 0x0009d | RBBM_CGC_P2S_CNTL | 32 |  |  |
| 0x0009f | RBBM_CGC_P2S_STATUS | 32 |  | `0` TXDONE : boolean |
| 0x0010b | RBBM_CGC_0_PC | 32 |  |  |
| 0x0019e | RBBM_PERFCTR_GPU_BUSY_MASKED | 32 |  |  |
| 0x0019f | RBBM_PERFCTR_SRAM_INIT_STATUS | 32 |  |  |
| 0x001a1 | RBBM_PERFCTR_FLUSH_HOST_STATUS | 32 |  |  |
| 0x001b0 + i*0x2, i<14 | RBBM_PERFCTR_CP[i] | 32 |  |  |
| 0x001cc + i*0x2, i<4 | RBBM_PERFCTR_RBBM[i] | 32 |  |  |
| 0x001d4 + i*0x2, i<8 | RBBM_PERFCTR_PC[i] | 32 |  |  |
| 0x001e4 + i*0x2, i<8 | RBBM_PERFCTR_VFD[i] | 32 |  |  |
| 0x001f4 + i*0x2, i<6 | RBBM_PERFCTR_HLSQ[i] | 32 |  |  |
| 0x00200 + i*0x2, i<6 | RBBM_PERFCTR_VPC[i] | 32 |  |  |
| 0x0020c + i*0x2, i<5 | RBBM_PERFCTR_CCU[i] | 32 |  |  |
| 0x00216 + i*0x2, i<4 | RBBM_PERFCTR_TSE[i] | 32 |  |  |
| 0x0021e + i*0x2, i<4 | RBBM_PERFCTR_RAS[i] | 32 |  |  |
| 0x00226 + i*0x2, i<24 | RBBM_PERFCTR_UCHE[i] | 32 |  |  |
| 0x00256 + i*0x2, i<12 | RBBM_PERFCTR_TP[i] | 32 |  |  |
| 0x0026e + i*0x2, i<24 | RBBM_PERFCTR_SP[i] | 32 |  |  |
| 0x0029e + i*0x2, i<8 | RBBM_PERFCTR_RB[i] | 32 |  |  |
| 0x002ae + i*0x2, i<2 | RBBM_PERFCTR_VSC[i] | 32 |  |  |
| 0x002b2 + i*0x2, i<4 | RBBM_PERFCTR_LRZ[i] | 32 |  |  |
| 0x002ba + i*0x2, i<4 | RBBM_PERFCTR_CMP[i] | 32 |  |  |
| 0x002c2 + i*0x2, i<4 | RBBM_PERFCTR_UFC[i] | 32 |  |  |
| 0x002e2 + i*0x2, i<6 | RBBM_PERFCTR2_HLSQ[i] | 32 |  |  |
| 0x002ee + i*0x2, i<7 | RBBM_PERFCTR2_CP[i] | 32 |  |  |
| 0x002fc + i*0x2, i<12 | RBBM_PERFCTR2_SP[i] | 32 |  |  |
| 0x00314 + i*0x2, i<8 | RBBM_PERFCTR2_TP[i] | 32 |  |  |
| 0x00324 + i*0x2, i<2 | RBBM_PERFCTR2_UFC[i] | 32 |  |  |
| 0x00328 + i*0x2, i<8 | RBBM_PERFCTR_BV_PC[i] | 32 |  |  |
| 0x00338 + i*0x2, i<8 | RBBM_PERFCTR_BV_VFD[i] | 32 |  |  |
| 0x00348 + i*0x2, i<6 | RBBM_PERFCTR_BV_VPC[i] | 32 |  |  |
| 0x00354 + i*0x2, i<4 | RBBM_PERFCTR_BV_TSE[i] | 32 |  |  |
| 0x0035c + i*0x2, i<4 | RBBM_PERFCTR_BV_RAS[i] | 32 |  |  |
| 0x00364 + i*0x2, i<4 | RBBM_PERFCTR_BV_LRZ[i] | 32 |  |  |
| 0x0036c + i*0x2, i<3 | RBBM_PERFCTR_BV_CCU[i] | 32 |  |  |
| 0x00372 + i*0x2, i<6 | RBBM_PERFCTR_BV_RB[i] | 32 |  |  |
| 0x00380 | RBBM_PIPESTAT_IAVERTICES | 64 |  |  |
| 0x00382 | RBBM_PIPESTAT_IAPRIMITIVES | 64 |  |  |
| 0x00384 | RBBM_PIPESTAT_VSINVOCATIONS | 64 |  |  |
| 0x00386 | RBBM_PIPESTAT_GSINVOCATIONS | 64 |  |  |
| 0x00388 | RBBM_PIPESTAT_GSPRIMITIVES | 64 |  |  |
| 0x0038a | RBBM_PIPESTAT_CINVOCATIONS | 64 |  |  |
| 0x0038c | RBBM_PIPESTAT_CPRIMITIVES | 64 |  |  |
| 0x0038e | RBBM_PIPESTAT_PSINVOCATIONS | 64 |  |  |
| 0x00390 | RBBM_PIPESTAT_HSINVOCATIONS | 64 |  |  |
| 0x00392 | RBBM_PIPESTAT_DSINVOCATIONS | 64 |  |  |
| 0x00394 | RBBM_PIPESTAT_CSINVOCATIONS | 64 |  |  |
| 0x00396 | RBBM_PIPESTAT_ASINVOCATIONS | 64 |  |  |
| 0x00398 | RBBM_PIPESTAT_MSINVOCATIONS | 64 |  |  |
| 0x0039a | RBBM_PIPESTAT_MSPRIMITIVES | 64 |  |  |
| 0x00440 | RBBM_NC_MODE_CNTL | 32 |  |  |
| 0x00441 + i*0x1, i<4 | RBBM_PERFCTR_RBBM_SEL[i] | 32 |  |  |
| 0x00449 | RBBM_PERFCTR_SRAM_INIT_CMD | 32 |  |  |
| 0x0044c | RBBM_PERFCTR_FLUSH_HOST_CMD | 32 |  |  |
| 0x00460 | RBBM_PERFCTR_CNTL | 32 |  |  |
| 0x00500 | RBBM_SLICE_PERFCTR_CNTL | 32 |  |  |
| 0x0058f | RBBM_SLICE_INTERFACE_HANG_INT_CNTL | 32 |  |  |
| 0x005e0 + i*0x1, i<4 | RBBM_SLICE_PERFCTR_RBBM_SEL[i] | 32 |  |  |
| 0x005e8 | RBBM_SLICE_PERFCTR_SRAM_INIT_CMD | 32 |  |  |
| 0x005eb | RBBM_SLICE_PERFCTR_FLUSH_HOST_CMD | 32 |  |  |
| 0x005ec | RBBM_SLICE_NC_MODE_CNTL | 32 |  |  |
| 0x00600 | DBGC_CFG_DBGBUS_SEL_A | 32 |  |  |
| 0x00601 | DBGC_CFG_DBGBUS_SEL_B | 32 |  |  |
| 0x00602 | DBGC_CFG_DBGBUS_SEL_C | 32 |  |  |
| 0x00603 | DBGC_CFG_DBGBUS_SEL_D | 32 |  | `7:0` PING_INDEX<br>`27:16` PING_BLK_SEL |
| 0x00604 | DBGC_CFG_DBGBUS_CNTLT | 32 |  | `5:0` TRACEEN<br>`14:12` GRANU<br>`31:28` SEGT |
| 0x00605 | DBGC_CFG_DBGBUS_CNTLM | 32 |  | `27:24` ENABLE |
| 0x00606 | DBGC_CFG_DBGBUS_OPL | 32 |  |  |
| 0x00607 | DBGC_CFG_DBGBUS_OPE | 32 |  |  |
| 0x00608 | DBGC_CFG_DBGBUS_IVTL_0 | 32 |  |  |
| 0x00609 | DBGC_CFG_DBGBUS_IVTL_1 | 32 |  |  |
| 0x0060a | DBGC_CFG_DBGBUS_IVTL_2 | 32 |  |  |
| 0x0060b | DBGC_CFG_DBGBUS_IVTL_3 | 32 |  |  |
| 0x0060c | DBGC_CFG_DBGBUS_MASKL_0 | 32 |  |  |
| 0x0060d | DBGC_CFG_DBGBUS_MASKL_1 | 32 |  |  |
| 0x0060e | DBGC_CFG_DBGBUS_MASKL_2 | 32 |  |  |
| 0x0060f | DBGC_CFG_DBGBUS_MASKL_3 | 32 |  |  |
| 0x00610 | DBGC_CFG_DBGBUS_BYTEL_0 | 32 |  | `3:0` BYTEL0<br>`7:4` BYTEL1<br>`11:8` BYTEL2<br>`15:12` BYTEL3<br>`19:16` BYTEL4<br>`23:20` BYTEL5<br>`27:24` BYTEL6<br>`31:28` BYTEL7 |
| 0x00611 | DBGC_CFG_DBGBUS_BYTEL_1 | 32 |  | `3:0` BYTEL8<br>`7:4` BYTEL9<br>`11:8` BYTEL10<br>`15:12` BYTEL11<br>`19:16` BYTEL12<br>`23:20` BYTEL13<br>`27:24` BYTEL14<br>`31:28` BYTEL15 |
| 0x00612 | DBGC_CFG_DBGBUS_IVTE_0 | 32 |  |  |
| 0x00613 | DBGC_CFG_DBGBUS_IVTE_1 | 32 |  |  |
| 0x00614 | DBGC_CFG_DBGBUS_IVTE_2 | 32 |  |  |
| 0x00615 | DBGC_CFG_DBGBUS_IVTE_3 | 32 |  |  |
| 0x00616 | DBGC_CFG_DBGBUS_MASKE_0 | 32 |  |  |
| 0x00617 | DBGC_CFG_DBGBUS_MASKE_1 | 32 |  |  |
| 0x00618 | DBGC_CFG_DBGBUS_MASKE_2 | 32 |  |  |
| 0x00619 | DBGC_CFG_DBGBUS_MASKE_3 | 32 |  |  |
| 0x0061a | DBGC_CFG_DBGBUS_NIBBLEE | 32 |  |  |
| 0x0061b | DBGC_CFG_DBGBUS_PTRC0 | 32 |  |  |
| 0x0061c | DBGC_CFG_DBGBUS_PTRC1 | 32 |  |  |
| 0x0061d | DBGC_CFG_DBGBUS_LOADREG | 32 |  |  |
| 0x0061e | DBGC_CFG_DBGBUS_IDX | 32 |  |  |
| 0x0061f | DBGC_CFG_DBGBUS_CLRC | 32 |  |  |
| 0x00620 | DBGC_CFG_DBGBUS_LOADIVT | 32 |  |  |
| 0x00621 | DBGC_VBIF_DBG_CNTL | 32 |  |  |
| 0x00622 | DBGC_DBG_LO_HI_GPIO | 32 |  |  |
| 0x00623 | DBGC_EXT_TRACE_BUS_CNTL | 32 |  |  |
| 0x00624 | DBGC_READ_AHB_THROUGH_DBG | 32 |  |  |
| 0x00625 | DBGC_CFG_DBGBUS_EVENT_LOGIC | 32 |  |  |
| 0x00626 | DBGC_CFG_DBGBUS_OVER | 32 |  |  |
| 0x00627 | DBGC_CFG_DBGBUS_COUNT0 | 32 |  |  |
| 0x00628 | DBGC_CFG_DBGBUS_COUNT1 | 32 |  |  |
| 0x00629 | DBGC_CFG_DBGBUS_COUNT2 | 32 |  |  |
| 0x0062a | DBGC_CFG_DBGBUS_COUNT3 | 32 |  |  |
| 0x0062b | DBGC_CFG_DBGBUS_COUNT4 | 32 |  |  |
| 0x0062c | DBGC_CFG_DBGBUS_COUNT5 | 32 |  |  |
| 0x0062d | DBGC_CFG_DBGBUS_TRACE_ADDR | 32 |  |  |
| 0x0062e | DBGC_CFG_DBGBUS_TRACE_BUF0 | 32 |  |  |
| 0x0062f | DBGC_CFG_DBGBUS_TRACE_BUF1 | 32 |  |  |
| 0x00630 | DBGC_CFG_DBGBUS_TRACE_BUF2 | 32 |  |  |
| 0x00631 | DBGC_CFG_DBGBUS_TRACE_BUF3 | 32 |  |  |
| 0x00632 | DBGC_CFG_DBGBUS_TRACE_BUF4 | 32 |  |  |
| 0x00633 | DBGC_CFG_DBGBUS_MISR0 | 32 |  |  |
| 0x00634 | DBGC_CFG_DBGBUS_MISR1 | 32 |  |  |
| 0x00635 | DBGC_EVT_CFG | 32 |  |  |
| 0x00636 | DBGC_EVT_INTF_SEL_0 | 32 |  |  |
| 0x00637 | DBGC_EVT_INTF_SEL_1 | 32 |  |  |
| 0x00638 | DBGC_EVT_SLICE_CFG | 32 |  |  |
| 0x00639 | DBGC_QDSS_TIMESTAMP_0 | 32 |  |  |
| 0x0063a | DBGC_QDSS_TIMESTAMP_1 | 32 |  |  |
| 0x0063b | DBGC_ECO_CNTL | 32 |  |  |
| 0x0063c | DBGC_AHB_DBG_CNTL | 32 |  |  |
| 0x0063d | DBGC_EVT_INTF_SEL_2 | 32 |  |  |
| 0x00640 | DBGC_CFG_DBGBUS_PONG_SEL_A | 32 |  |  |
| 0x00641 | DBGC_CFG_DBGBUS_PONG_SEL_B | 32 |  |  |
| 0x00642 | DBGC_CFG_DBGBUS_PONG_SEL_C | 32 |  |  |
| 0x00643 | DBGC_CFG_DBGBUS_PONG_SEL_D | 32 |  |  |
| 0x00644 | DBGC_CFG_DBGBUS_MISC_MODE | 32 |  |  |
| 0x00650 | DBGC_EVT_INTF_SEL_3_0 | 32 |  |  |
| 0x00651 | DBGC_EVT_INTF_SEL_3_1 | 32 |  |  |
| 0x00652 | DBGC_EVT_INTF_SEL_3_2 | 32 |  |  |
| 0x00653 | DBGC_EVT_INTF_SEL_3_3 | 32 |  |  |
| 0x00654 | DBGC_EVT_INTF_SEL_3_4 | 32 |  |  |
| 0x00655 | DBGC_EVT_INTF_SEL_3_5 | 32 |  |  |
| 0x00660 | DBGC_TRACE_BUFFER_STATUS | 32 |  |  |
| 0x00661 | DBGC_TRACE_BUFFER_CMD | 32 |  |  |
| 0x00662 | DBGC_DBG_TRACE_BUFFER_RD_ADDR | 32 |  |  |
| 0x00663 | DBGC_DBG_TRACE_BUFFER_RD_DATA | 32 |  |  |
| 0x00664 | DBGC_TRACE_BUFFER_ATB_RD_STATUS | 32 |  |  |
| 0x00665 | DBGC_SMMU_FAULT_BLOCK_HALT_CFG | 32 |  |  |
| 0x00666 | DBGC_DBG_LOPC_SB_RD_ADDR | 32 |  |  |
| 0x00667 | DBGC_DBG_LOPC_SB_RD_DATA | 32 |  |  |
| 0x00668 | DBGC_DBG_LOPC_SB_WR_ADDR | 32 |  |  |
| 0x00669 | DBGC_DBG_LOPC_SB_WR_DATA | 32 |  |  |
| 0x0066a | DBGC_INTERRUPT_STATUS | 32 |  |  |
| 0x00680 | DBGC_GBIF_DBG_BASE | 64 |  |  |
| 0x00682 | DBGC_GBIF_DBG_BUFF_SIZE | 32 |  |  |
| 0x00683 | DBGC_GBIF_DBG_CNTL | 32 |  |  |
| 0x00684 | DBGC_GBIF_DBG_CMD | 32 |  |  |
| 0x00685 | DBGC_GBIF_DBG_STATUS | 32 |  |  |
| 0x00700 | DBGC_SCOPE_PERF_COUNTER_CFG_US | 32 |  |  |
| 0x00701 | DBGC_CFG_PERF_TRIG_CLUSTER_FE_US | 32 |  |  |
| 0x00702 | DBGC_CFG_PERF_TRIG_CLUSTER_VPC_US | 32 |  |  |
| 0x00703 | DBGC_CFG_PERF_TRIG_CLUSTER_SP_VS_US | 32 |  |  |
| 0x00704 | DBGC_CFG_PERF_TRIG_CLUSTER_SP_PS_US | 32 |  |  |
| 0x00707 | DBGC_CFG_PERF_TRIG_CLUSTER_NONE_US | 32 |  |  |
| 0x00708 | DBGC_CFG_BV_PERF_TRIG_CLUSTER_FE_US | 32 |  |  |
| 0x00709 | DBGC_CFG_BV_PERF_TRIG_CLUSTER_VPC_US | 32 |  |  |
| 0x0070a | DBGC_CFG_BV_PERF_TRIG_CLUSTER_SP_VS_US | 32 |  |  |
| 0x0070f | DBGC_CFG_BV_PERF_TRIG_CLUSTER_NONE_US | 32 |  |  |
| 0x00710 | DBGC_CFG_PERF_COUNTER_SEL_FE_US | 32 |  |  |
| 0x00711 | DBGC_CFG_PERF_COUNTER_SEL_FE_US_1 | 32 |  |  |
| 0x00712 | DBGC_CFG_PERF_COUNTER_SEL_FE_US_2 | 32 |  |  |
| 0x00713 | DBGC_CFG_PERF_COUNTER_SEL_VPC_US | 32 |  |  |
| 0x00714 | DBGC_CFG_PERF_COUNTER_SEL_VPC_US_1 | 32 |  |  |
| 0x00715 | DBGC_CFG_PERF_COUNTER_SEL_SP_VS_US | 32 |  |  |
| 0x00716 | DBGC_CFG_PERF_COUNTER_SEL_SP_PS_US | 32 |  |  |
| 0x00720 | DBGC_CFG_PERF_COUNTER_SEL_NONE_US | 32 |  |  |
| 0x00721 | DBGC_CFG_PERF_COUNTER_SEL_NONE_US_1 | 32 |  |  |
| 0x00722 | DBGC_CFG_BV_PERF_COUNTER_SEL_FE_US | 32 |  |  |
| 0x00723 | DBGC_CFG_BV_PERF_COUNTER_SEL_FE_US_1 | 32 |  |  |
| 0x00724 | DBGC_CFG_BV_PERF_COUNTER_SEL_FE_US_2 | 32 |  |  |
| 0x00730 | DBGC_CFG_BV_PERF_COUNTER_SEL_VPC_US | 32 |  |  |
| 0x00731 | DBGC_CFG_BV_PERF_COUNTER_SEL_VPC_US_1 | 32 |  |  |
| 0x00732 | DBGC_CFG_BV_PERF_COUNTER_SEL_SP_VS_US | 32 |  |  |
| 0x00740 | DBGC_CFG_BV_PERF_COUNTER_SEL_NONE_US | 32 |  |  |
| 0x00742 | DBGC_CFG_PERF_TIMESTAMP_TRIG_SEL_US | 32 |  |  |
| 0x00743 | DBGC_CFG_BV_PERF_TIMESTAMP_TRIG_SEL_US | 32 |  |  |
| 0x00744 | DBGC_CFG_GBIF_BR_PERF_CNTR_BASE | 64 |  |  |
| 0x00746 | DBGC_CFG_GBIF_BR_BUFFER_SIZE | 32 |  |  |
| 0x00747 | DBGC_CFG_GBIF_BV_PERF_CNTR_BASE | 64 |  |  |
| 0x00749 | DBGC_CFG_GBIF_BV_BUFFER_SIZE | 32 |  |  |
| 0x0074a | DBGC_CFG_GBIF_QOS_CTRL | 32 |  |  |
| 0x00750 | DBGC_GBIF_BR_PERF_CNTR_WRITE_POINTER | 32 |  |  |
| 0x00751 | DBGC_GBIF_BV_PERF_CNTR_WRITE_POINTER | 32 |  |  |
| 0x00752 | DBGC_PERF_COUNTER_FE_LOCAL_BATCH_ID | 32 |  |  |
| 0x00753 | DBGC_CFG_PERF_WAIT_IDLE_CLOCKS_CNTL | 32 |  |  |
| 0x00754 | DBGC_PERF_COUNTER_SCOPING_CMD_US | 32 |  |  |
| 0x00755 | DBGC_PERF_SKEW_BUFFER_INIT_CMD | 32 |  |  |
| 0x00759 | DBGC_LOPC_INTERRUPT_STATUS | 32 |  |  |
| 0x0075a | DBGC_LOPC_BUFFER_PTR_STATUS | 32 |  |  |
| 0x0075b | DBGC_PERF_SCOPING_STATUS | 32 |  |  |
| 0x0075c | DBGC_PERF_COUNTER_PKT_STATUS | 32 |  |  |
| 0x00760 | DBGC_GC_LIVE_MBX_PKT_STATUS | 32 |  |  |
| 0x00761 | DBGC_GC_ALW_MBX_PKT_STATUS | 32 |  |  |
| 0x00762 | DBGC_AO_CNTR_LO_STATUS | 32 |  |  |
| 0x00763 | DBGC_AO_CNTR_HI_STATUS | 32 |  |  |
| 0x00770 | DBGC_LOPC_GC_SB_DEPTH_STATUS | 32 |  |  |
| 0x00780 | DBGC_LPAC_SCOPE_PERF_COUNTER_CFG_US | 32 |  |  |
| 0x00781 | DBGC_CFG_PERF_TRIG_LPAC_US | 32 |  |  |
| 0x00782 | DBGC_CFG_PERF_COUNTER_SEL_LPAC_US | 32 |  |  |
| 0x00783 | DBGC_CFG_PERF_COUNTER_SEL_LPAC_US_1 | 32 |  |  |
| 0x00784 | DBGC_CFG_PERF_COUNTER_SEL_LPAC_US_2 | 32 |  |  |
| 0x00785 | DBGC_CFG_PERF_TIMESTAMP_TRIG_SEL_LPAC_US | 32 |  |  |
| 0x00786 | DBGC_CFG_GBIF_LPAC_PERF_CNTR_BASE | 64 |  |  |
| 0x00788 | DBGC_CFG_GBIF_LPAC_BUFFER_SIZE | 32 |  |  |
| 0x00789 | DBGC_GBIF_LPAC_PERF_CNTR_WRITE_POINTER | 32 |  |  |
| 0x0078a | DBGC_CFG_LPAC_PERF_WAIT_IDLE_CLOCKS_CNTL | 32 |  |  |
| 0x0078b | DBGC_LPAC_PERF_COUNTER_SCOPING_CMD_US | 32 |  |  |
| 0x0078c | DBGC_LPAC_MBX_PKT_STATUS | 32 |  |  |
| 0x0078d | DBGC_LPAC_PERF_SCOPING_STATUS | 32 |  |  |
| 0x00790 | DBGC_LOPC_LPAC_SB_DEPTH_STATUS | 32 |  |  |
| 0x007a0 | DBGC_SCOPE_PERF_COUNTER_CFG_S | 32 |  |  |
| 0x007a1 | DBGC_CFG_PERF_TRIG_CLUSTER_FE_S | 32 |  |  |
| 0x007a2 | DBGC_CFG_PERF_TRIG_CLUSTER_SP_VS | 32 |  |  |
| 0x007a3 | DBGC_CFG_PERF_TRIG_CLUSTER_VPC_VS | 32 |  |  |
| 0x007a4 | DBGC_CFG_PERF_TRIG_CLUSTER_GRAS | 32 |  |  |
| 0x007a5 | DBGC_CFG_PERF_TRIG_CLUSTER_SP_PS | 32 |  |  |
| 0x007a6 | DBGC_CFG_PERF_TRIG_CLUSTER_VPC_PS | 32 |  |  |
| 0x007a7 | DBGC_CFG_PERF_TRIG_CLUSTER_PS | 32 |  |  |
| 0x007a8 | DBGC_CFG_BV_PERF_TRIG_CLUSTER_FE_S | 32 |  |  |
| 0x007a9 | DBGC_CFG_BV_PERF_TRIG_CLUSTER_SP_VS | 32 |  |  |
| 0x007aa | DBGC_CFG_BV_PERF_TRIG_CLUSTER_VPC_VS | 32 |  |  |
| 0x007ab | DBGC_CFG_BV_PERF_TRIG_CLUSTER_GRAS | 32 |  |  |
| 0x007ac | DBGC_CFG_BV_PERF_TRIG_CLUSTER_VPC_PS | 32 |  |  |
| 0x007ad | DBGC_CFG_PERF_COUNTER_SEL_FE_S | 32 |  |  |
| 0x007ae | DBGC_CFG_PERF_COUNTER_SEL_FE_S_1 | 32 |  |  |
| 0x007af | DBGC_CFG_PERF_COUNTER_SEL_FE_S_2 | 32 |  |  |
| 0x007b0 | DBGC_CFG_PERF_COUNTER_SEL_FE_S_3 | 32 |  |  |
| 0x007b1 | DBGC_CFG_PERF_COUNTER_SEL_SP_VS | 32 |  |  |
| 0x007b2 | DBGC_CFG_PERF_COUNTER_SEL_SP_VS_1 | 32 |  |  |
| 0x007b3 | DBGC_CFG_PERF_COUNTER_SEL_SP_VS_2 | 32 |  |  |
| 0x007b4 | DBGC_CFG_PERF_COUNTER_SEL_SP_VS_3 | 32 |  |  |
| 0x007b5 | DBGC_CFG_PERF_COUNTER_SEL_VPC_VS | 32 |  |  |
| 0x007b6 | DBGC_CFG_PERF_COUNTER_SEL_VPC_VS_1 | 32 |  |  |
| 0x007b7 | DBGC_CFG_PERF_COUNTER_SEL_GRAS | 32 |  |  |
| 0x007b8 | DBGC_CFG_PERF_COUNTER_SEL_GRAS_1 | 32 |  |  |
| 0x007b9 | DBGC_CFG_PERF_COUNTER_SEL_GRAS_2 | 32 |  |  |
| 0x007ba | DBGC_CFG_PERF_COUNTER_SEL_SP_PS | 32 |  |  |
| 0x007bb | DBGC_CFG_PERF_COUNTER_SEL_SP_PS_1 | 32 |  |  |
| 0x007bc | DBGC_CFG_PERF_COUNTER_SEL_SP_PS_2 | 32 |  |  |
| 0x007bd | DBGC_CFG_PERF_COUNTER_SEL_SP_PS_3 | 32 |  |  |
| 0x007be | DBGC_CFG_PERF_COUNTER_SEL_VPC_PS | 32 |  |  |
| 0x007bf | DBGC_CFG_PERF_COUNTER_SEL_VPC_PS_1 | 32 |  |  |
| 0x007c0 | DBGC_CFG_PERF_COUNTER_SEL_PS | 32 |  |  |
| 0x007c1 | DBGC_CFG_PERF_COUNTER_SEL_PS_1 | 32 |  |  |
| 0x007c2 | DBGC_CFG_PERF_COUNTER_SEL_PS_2 | 32 |  |  |
| 0x007c3 | DBGC_CFG_PERF_COUNTER_SEL_PS_3 | 32 |  |  |
| 0x007c4 | DBGC_CFG_PERF_TIMESTAMP_TRIG_SEL_S | 32 |  |  |
| 0x007c5 | DBGC_CFG_BV_PERF_COUNTER_SEL_FE_S | 32 |  |  |
| 0x007c6 | DBGC_CFG_BV_PERF_COUNTER_SEL_FE_S_1 | 32 |  |  |
| 0x007c7 | DBGC_CFG_BV_PERF_COUNTER_SEL_FE_S_2 | 32 |  |  |
| 0x007c8 | DBGC_CFG_BV_PERF_COUNTER_SEL_FE_S_3 | 32 |  |  |
| 0x007c9 | DBGC_CFG_BV_PERF_COUNTER_SEL_SP_VS | 32 |  |  |
| 0x007ca | DBGC_CFG_BV_PERF_COUNTER_SEL_SP_VS_1 | 32 |  |  |
| 0x007cb | DBGC_CFG_BV_PERF_COUNTER_SEL_SP_VS_2 | 32 |  |  |
| 0x007cc | DBGC_CFG_BV_PERF_COUNTER_SEL_SP_VS_3 | 32 |  |  |
| 0x007cd | DBGC_CFG_BV_PERF_COUNTER_SEL_VPC_VS | 32 |  |  |
| 0x007ce | DBGC_CFG_BV_PERF_COUNTER_SEL_VPC_VS_1 | 32 |  |  |
| 0x007cf | DBGC_CFG_BV_PERF_COUNTER_SEL_GRAS | 32 |  |  |
| 0x007d0 | DBGC_CFG_BV_PERF_COUNTER_SEL_GRAS_1 | 32 |  |  |
| 0x007d1 | DBGC_CFG_BV_PERF_COUNTER_SEL_GRAS_2 | 32 |  |  |
| 0x007d2 | DBGC_CFG_BV_PERF_COUNTER_SEL_VPC_PS | 32 |  |  |
| 0x007d3 | DBGC_CFG_BV_PERF_COUNTER_SEL_VPC_PS_1 | 32 |  |  |
| 0x007d4 | DBGC_CFG_BV_PERF_TIMESTAMP_TRIG_SEL_S | 32 |  |  |
| 0x007d5 | DBGC_PERF_COUNTER_SCOPING_CMD_S | 32 |  |  |
| 0x007e0 | DBGC_LPAC_SCOPE_PERF_COUNTER_CFG_S | 32 |  |  |
| 0x007e1 | DBGC_CFG_PERF_TRIG_LPAC_S | 32 |  |  |
| 0x007e2 | DBGC_CFG_PERF_COUNTER_SEL_LPAC_S | 32 |  |  |
| 0x007e3 | DBGC_CFG_PERF_COUNTER_SEL_LPAC_S_1 | 32 |  |  |
| 0x007e4 | DBGC_CFG_PERF_COUNTER_SEL_LPAC_S_2 | 32 |  |  |
| 0x007e5 | DBGC_CFG_PERF_TIMESTAMP_TRIG_SEL_LPAC_S | 32 |  |  |
| 0x007e6 | DBGC_LPAC_PERF_COUNTER_SCOPING_CMD_S | 32 |  |  |

### 0x00800-0x00bff: CP (command processor, SQE/AQE, protection, apertures, preemption)

| Offset (dwords) | Register | Bits | Usage | Fields (bit range, name, type) |
|---|---|---|---|---|
| 0x00800 | CP_RB_BASE | 64 |  |  |
| 0x00802 | CP_RB_CNTL | 32 |  |  |
| 0x00803 | CP_RB_RPTR_WR | 32 |  |  |
| 0x00804 | CP_RB_RPTR_ADDR | 64 |  |  |
| 0x00806 | CP_RB_RPTR | 32 |  |  |
| 0x00807 | CP_RB_WPTR | 32 |  |  |
| 0x00808 | CP_RB_RPTR_ADDR_BV | 32 |  |  |
| 0x0080a | CP_RB_RPTR_BV | 32 |  |  |
| 0x0080b | CP_RB_BASE_LPAC | 64 |  |  |
| 0x0080d | CP_RB_CNTL_LPAC | 32 |  |  |
| 0x0080e | CP_RB_RPTR_WR_LPAC | 32 |  |  |
| 0x0080f | CP_RB_RPTR_ADDR_LPAC | 64 |  |  |
| 0x00811 | CP_RB_RPTR_LPAC | 32 |  |  |
| 0x00812 | CP_RB_WPTR_LPAC | 32 |  |  |
| 0x00814 | CP_SMMU_STREAM_ID_LPAC | 32 |  |  |
| 0x00815 | CP_SQE_CNTL | 32 |  |  |
| 0x00816 | CP_SQE_INSTR_BASE | 64 |  |  |
| 0x00818 | CP_AQE_INSTR_BASE_0 | 64 |  |  |
| 0x0081a | CP_AQE_INSTR_BASE_1 | 64 |  |  |
| 0x0081c | CP_APERTURE_CNTL_HOST | 32 |  | layout `a8xx_aperture_cntl` (see "Shared bit layouts") |
| 0x0081d | CP_APERTURE_CNTL_GMU | 32 |  | layout `a8xx_aperture_cntl` (see "Shared bit layouts") |
| 0x0081e | CP_APERTURE_CNTL_CD | 32 |  | layout `a8xx_aperture_cntl` (see "Shared bit layouts") |
| 0x00822 | CP_CP2GMU_STATUS | 32 |  | `0` IFPC : boolean |
| 0x00825 | CP_SEMAPHORE_REG_0 | 32 |  |  |
| 0x0082a + i*0x1, i<4 | CP_SCRATCH_GLOBAL[i] | 32 |  |  |
| 0x00830 + i*0x1, i<5 | CP_SCRATCH_PIPE[i] | 32 |  |  |
| 0x00838 | CP_AHB_CNTL | 32 |  |  |
| 0x00840 | CP_RL_ERROR_DETAILS_0 | 32 |  | `19:0` ADDR<br>`28` WRITE : boolean |
| 0x00841 | CP_RL_ERROR_DETAILS_1 | 32 |  |  |
| 0x00842 | CP_CRASH_DUMP_SCRIPT_BASE | 64 |  |  |
| 0x00844 | CP_CRASH_DUMP_CNTL | 32 |  |  |
| 0x00845 | CP_CRASH_DUMP_STATUS | 32 |  |  |
| 0x0084a | CP_MULTIDRAW_CNTL | 32 |  |  |
| 0x0084b | CP_DBG_ECO_CNTL | 32 |  |  |
| 0x0084c | CP_MISC_CNTL | 32 |  |  |
| 0x0084d | CP_APRIV_CNTL_PIPE | 32 |  | `0` ICACHE : boolean<br>`1` RBFETCH : boolean<br>`2` RBPRIVLEVEL : boolean<br>`3` RBRPWB : boolean<br>`4` SCRATCHWT : boolean<br>`5` CDREAD : boolean<br>`6` CDWRITE : boolean |
| 0x0084e | CP_PROTECT_CNTL_PIPE | 32 |  | `0` ACCESS_PROT_EN : boolean<br>`1` ACCESS_FAULT_ON_VIOL_EN : boolean<br>`3` LAST_SPAN_INF_RANGE : boolean<br>`31:16` HALT_SQE_RANGE |
| 0x0084f | CP_PROTECT_STATUS_PIPE | 32 |  | `17:0` ADDR<br>`20` READ : boolean<br>`21` CP_HALTED : boolean<br>`22` ACCESS_VIOLATION : boolean |
| 0x00850 + i*0x1, i<64 | CP_PROTECT_GLOBAL[i] | 32 |  | `17:0` BASE_ADDR<br>`30:18` MASK_LEN<br>`31` READ : boolean |
| 0x008a0 + i*0x1, i<16 | CP_PROTECT_PIPE[i] | 32 |  | `17:0` BASE_ADDR<br>`30:18` MASK_LEN<br>`31` READ : boolean |
| 0x008b0 | CP_SQE_ICACHE_CNTL_PIPE | 32 |  |  |
| 0x008b1 | CP_SQE_DCACHE_CNTL_PIPE | 32 |  |  |
| 0x008b2 | CP_CHICKEN_DBG_PIPE | 32 |  |  |
| 0x008b3 | CP_HW_FAULT_STATUS_PIPE | 32 |  |  |
| 0x008b4 | CP_HW_FAULT_STATUS_MASK_PIPE | 32 |  |  |
| 0x008b5 | CP_INTERRUPT_STATUS_GLOBAL | 32 |  | layout `A8XX_CP_GLOBAL_INT_MASK` (see "Shared bit layouts") |
| 0x008b6 | CP_INTERRUPT_STATUS_MASK_GLOBAL | 32 |  | layout `A8XX_CP_GLOBAL_INT_MASK` (see "Shared bit layouts") |
| 0x008b7 | CP_INTERRUPT_STATUS_PIPE | 32 |  | `0` CSFRBWRAP : boolean<br>`1` CSFIB1WRAP : boolean<br>`2` CSFIB2WRAP : boolean<br>`3` CSFIB3WRAP : boolean<br>`4` CSFSDSWRAP : boolean<br>`5` CSFMRBWRAP : boolean<br>`6` CSFVSDWRAP : boolean<br>`8` OPCODEERROR : boolean<br>`9` VSDPARITYERROR : boolean<br>`10` REGISTERPROTECTIONERROR : boolean<br>`11` ILLEGALINSTRUCTION : boolean<br>`12` SMMUFAULT : boolean<br>`13` VBIFRESPCLIENT : boolean<br>`19` VBIFRESPTYPE : boolean<br>`21` VBIFRESPREAD : boolean<br>`22` VBIFRESP : boolean<br>`23` RTWROVF : boolean<br>`24` LRZRTWROVF : boolean<br>`25` LRZRTREFCNTOVF : boolean<br>`26` LRZRTCLRRESMISS : boolean |
| 0x008b8 | CP_INTERRUPT_STATUS_MASK_PIPE | 32 |  |  |
| 0x008b9 | CP_PIPE_STATUS_PIPE | 32 |  |  |
| 0x008ba | CP_GPU_BATCH_ID_PIPE | 32 |  |  |
| 0x008bb | CP_SQE_STATUS_PIPE | 32 |  |  |
| 0x008c0 | CP_CONTEXT_SWITCH_CNTL | 32 |  | `0` STOP : boolean<br>`7:6` LEVEL<br>`8` USES_GMEM : boolean<br>`9` SKIP_SAVE_RESTORE : boolean |
| 0x008c1 | CP_CONTEXT_SWITCH_SMMU_INFO | 64 |  |  |
| 0x008c3 | CP_CONTEXT_SWITCH_PRIV_NON_SECURE_RESTORE_ADDR | 64 |  |  |
| 0x008c5 | CP_CONTEXT_SWITCH_PRIV_SECURE_RESTORE_ADDR | 64 |  |  |
| 0x008c7 | CP_CONTEXT_SWITCH_NON_PRIV_RESTORE_ADDR | 64 |  |  |
| 0x008cb | CP_CONTEXT_SWITCH_LEVEL_STATUS | 32 |  |  |
| 0x008d0 + i*0x1, i<21 | CP_PERFCTR_CP_SEL[i] | 32 |  |  |
| 0x008e7 | CP_ALWAYS_ON_COUNTER | 64 |  |  |
| 0x008e9 | CP_ALWAYS_ON_CONTEXT | 64 |  |  |
| 0x008ec | CP_PREEMPT_THRESHOLD | 32 |  |  |
| 0x008f0 | CP_SQE_STAT_ADDR_PIPE | 32 |  |  |
| 0x008f1 | CP_SQE_STAT_DATA_PIPE | 32 |  |  |
| 0x008f2 | CP_DRAW_STATE_ADDR_PIPE | 32 |  |  |
| 0x008f3 | CP_DRAW_STATE_DATA_PIPE | 32 |  |  |
| 0x008f4 | CP_ROQ_DBG_ADDR_PIPE | 32 |  |  |
| 0x008f5 | CP_ROQ_DBG_DATA_PIPE | 32 |  |  |
| 0x008f6 | CP_MEM_POOL_DBG_ADDR_PIPE | 32 |  |  |
| 0x008f7 | CP_MEM_POOL_DBG_DATA_PIPE | 32 |  |  |
| 0x008f8 | CP_SQE_UCODE_DBG_ADDR_PIPE | 32 |  |  |
| 0x008f9 | CP_SQE_UCODE_DBG_DATA_PIPE | 32 |  |  |
| 0x008fa | CP_RESOURCE_TABLE_DBG_ADDR_BV | 32 |  |  |
| 0x008fb | CP_RESOURCE_TABLE_DBG_DATA_BV | 32 |  |  |
| 0x008fc | CP_FIFO_DBG_ADDR_LPAC | 32 |  |  |
| 0x008fd | CP_FIFO_DBG_DATA_LPAC | 32 |  |  |
| 0x008fe | CP_FIFO_DBG_ADDR_DDE_PIPE | 32 |  |  |
| 0x008ff | CP_FIFO_DBG_DATA_DDE_PIPE | 32 |  |  |
| 0x00900 | CP_IB1_BASE | 64 |  |  |
| 0x00902 | CP_IB1_REM_SIZE | 32 |  |  |
| 0x00903 | CP_IB1_INIT_SIZE | 32 |  |  |
| 0x00904 | CP_IB2_BASE | 64 |  |  |
| 0x00906 | CP_IB2_REM_SIZE | 32 |  |  |
| 0x00907 | CP_IB2_INIT_SIZE | 32 |  |  |
| 0x00908 | CP_IB3_BASE | 64 |  |  |
| 0x0090a | CP_IB3_REM_SIZE | 32 |  |  |
| 0x0090b | CP_IB3_INIT_SIZE | 32 |  |  |
| 0x0090c | CP_SDS_BASE | 64 |  |  |
| 0x0090e | CP_SDS_REM_SIZE | 32 |  |  |
| 0x0090f | CP_SDS_INIT_SIZE | 32 |  |  |
| 0x00910 | CP_MRB_BASE | 64 |  |  |
| 0x00912 | CP_MRB_REM_SIZE | 32 |  |  |
| 0x00913 | CP_MRB_INIT_SIZE | 32 |  |  |
| 0x00914 | CP_VSD_BASE | 64 |  |  |
| 0x00916 | CP_VSD_REM_SIZE | 32 |  |  |
| 0x00917 | CP_VSD_INIT_SIZE | 32 |  |  |
| 0x00918 | CP_ROQ_AVAIL_RB | 32 |  | `31:16` REM |
| 0x00919 | CP_ROQ_AVAIL_IB1 | 32 |  | `31:16` REM |
| 0x0091a | CP_ROQ_AVAIL_IB2 | 32 |  | `31:16` REM |
| 0x0091b | CP_ROQ_AVAIL_IB3 | 32 |  | `31:16` REM |
| 0x0091c | CP_ROQ_AVAIL_SDS | 32 |  | `31:16` REM |
| 0x0091d | CP_ROQ_AVAIL_MRB | 32 |  | `31:16` REM |
| 0x0091e | CP_ROQ_AVAIL_VSD | 32 |  | `31:16` REM |
| 0x00920 | CP_ROQ_RB_STATUS | 32 |  | `9:0` RPTR<br>`25:16` WPTR |
| 0x00921 | CP_ROQ_IB1_STATUS | 32 |  | `9:0` RPTR<br>`25:16` WPTR |
| 0x00922 | CP_ROQ_IB2_STATUS | 32 |  | `9:0` RPTR<br>`25:16` WPTR |
| 0x00923 | CP_ROQ_IB3_STATUS | 32 |  | `9:0` RPTR<br>`25:16` WPTR |
| 0x00924 | CP_ROQ_SDS_STATUS | 32 |  | `9:0` RPTR<br>`25:16` WPTR |
| 0x00925 | CP_ROQ_MRB_STATUS | 32 |  | `9:0` RPTR<br>`25:16` WPTR |
| 0x00926 | CP_ROQ_VSD_STATUS | 32 |  | `9:0` RPTR<br>`25:16` WPTR |
| 0x00958 + i*0x1, i<4 | CP_RESERVED_REG[i] | 32 |  |  |
| 0x00b00 | CP_SLICE_MEM_POOL_DBG_ADDR_PIPE | 32 |  |  |
| 0x00b01 | CP_SLICE_MEM_POOL_DBG_DATA_PIPE | 32 |  |  |
| 0x00b93 | CP_SLICE_CHICKEN_DBG_PIPE | 32 |  |  |

### 0x00c00-0x00dff: VSC / UCHE / other non-context (0x0c00-0x0dff)

| Offset (dwords) | Register | Bits | Usage | Fields (bit range, name, type) |
|---|---|---|---|---|
| 0x00c00 | VSC_DBG_ECO_CNTL | 32 |  |  |
| 0x00c02 | VSC_BIN_SIZE | 32 | cmd | `9:0` BINW : uint (shr 5)<br>`26:16` BINH : uint (shr 4) |
| 0x00c03 | VSC_SIZE_BASE | 64 | cmd | value : waddress |
| 0x00c06 | VSC_EXPANDED_BIN_CNTL | 32 | cmd | `10:1` NX : uint<br>`20:11` NY : uint |
| 0x00c10 + i*0x1, i<32 | VSC_PIPE_CONFIG[i] | 32 | cmd | `9:0` X : uint<br>`19:10` Y : uint<br>`25:20` W : uint<br>`31:26` H : uint |
| 0x00c30 | VSC_PIPE_DATA_PRIM_BASE | 64 | cmd | value : waddress |
| 0x00c32 | VSC_PIPE_DATA_PRIM_STRIDE | 32 | cmd |  |
| 0x00c33 | VSC_PIPE_DATA_PRIM_LENGTH | 32 | cmd |  |
| 0x00c34 | VSC_PIPE_DATA_DRAW_BASE | 64 | cmd | value : waddress |
| 0x00c36 | VSC_PIPE_DATA_DRAW_STRIDE | 32 | cmd |  |
| 0x00c37 | VSC_PIPE_DATA_DRAW_LENGTH | 32 | cmd |  |
| 0x00c38 + i*0x1, i<32 | VSC_CHANNEL_VISIBILITY[i] | 32 | cmd |  |
| 0x00c58 + i*0x1, i<32 | VSC_PIPE_DATA_PRIM_SIZE[i] | 32 | cmd |  |
| 0x00c78 + i*0x1, i<32 | VSC_PIPE_DATA_DRAW_SIZE[i] | 32 | cmd |  |
| 0x00cd8 + i*0x1, i<2 | VSC_PERFCTR_VSC_SEL[i] | 32 |  |  |
| 0x00ce2 | SP_UNKNOWN_0CE2 | 64 | cmd |  |
| 0x00ce4 | SP_UNKNOWN_0CE4 | 64 | cmd |  |
| 0x00ce6 | SP_UNKNOWN_0CE6 | 64 | cmd |  |
| 0x00d08 | VSC_UNKNOWN_0D08 | 32 | cmd |  |
| 0x00df0 | VSC_KMD_DBG_ECO_CNTL | 32 |  |  |
| 0x00df8 | VSC_VISIBILITY_FLUSH_CNTL | 32 |  |  |

### 0x00e00-0x00fff: UCHE / CCHE

| Offset (dwords) | Register | Bits | Usage | Fields (bit range, name, type) |
|---|---|---|---|---|
| 0x00e01 | UCHE_MODE_CNTL | 32 |  |  |
| 0x00e04 | UCHE_CACHE_WAYS | 32 |  |  |
| 0x00e06 | UCHE_WRITE_THRU_BASE | 64 |  |  |
| 0x00e08 | UCHE_TRAP_BASE | 64 |  |  |
| 0x00e10 | UCHE_VARB_IDLE_TIMEOUT | 32 |  |  |
| 0x00e11 | UCHE_CLIENT_PF | 32 |  |  |
| 0x00e12 | UCHE_GBIF_GX_CONFIG | 32 |  |  |
| 0x00e15 | UCHE_DBG_ECO_CNTL_0 | 32 |  |  |
| 0x00e16 | UCHE_HW_DBG_CNTL | 32 |  |  |
| 0x00e18 | UCHE_FILTER_CNTL | 32 |  |  |
| 0x00e20 + i*0x1, i<24 | UCHE_PERFCTR_UCHE_SEL[i] | 32 |  |  |
| 0x00f01 | UCHE_CCHE_MODE_CNTL | 32 |  |  |
| 0x00f02 | UCHE_CCHE_CACHE_WAYS | 32 |  |  |
| 0x00f04 | UCHE_CCHE_WRITE_THRU_BASE | 64 |  |  |
| 0x00f06 | UCHE_CCHE_TRAP_BASE | 64 |  |  |
| 0x00f08 | UCHE_CCHE_GC_GMEM_RANGE_MIN | 64 |  |  |
| 0x00f0a | UCHE_CCHE_LPAC_GMEM_RANGE_MIN | 64 |  |  |
| 0x00f0c | UCHE_CCHE_HW_DBG_CNTL | 32 |  |  |

### 0x03c00-0x07fff: GBIF (GPU bus interface) and other non-context registers

| Offset (dwords) | Register | Bits | Usage | Fields (bit range, name, type) |
|---|---|---|---|---|
| 0x03c00 | GBIF_CX_CONFIG | 32 |  |  |
| 0x03c01 | GBIF_SCACHE_CNTL0 | 32 |  |  |
| 0x03c02 | GBIF_SCACHE_CNTL1 | 32 |  |  |
| 0x03c03 | GBIF_QSB_SIDE0 | 32 |  |  |
| 0x03c04 | GBIF_QSB_SIDE1 | 32 |  |  |
| 0x03c05 | GBIF_QSB_SIDE2 | 32 |  |  |
| 0x03c06 | GBIF_QSB_SIDE3 | 32 |  |  |
| 0x03c45 | GBIF_HALT | 32 |  |  |
| 0x03c46 | GBIF_HALT_ACK | 32 |  |  |
| 0x03c49 | GBIF_REINIT_ENABLE | 32 |  |  |
| 0x03c4a | GBIF_REINIT_DONE | 32 |  |  |
| 0x03cc0 | GBIF_PERF_PWR_CNT_EN | 32 |  |  |
| 0x03cc1 | GBIF_PERF_PWR_CNT_CLR | 32 |  |  |
| 0x03cc2 | GBIF_PERF_CNT_SEL | 32 |  |  |
| 0x03cc3 | GBIF_PERF_CNT_SEL_1 | 32 |  |  |
| 0x03cc4 | GBIF_PWR_CNT_SEL | 32 |  |  |
| 0x03cc6 | GBIF_PERF_CNT_LO_0 | 32 |  |  |
| 0x03cc7 | GBIF_PERF_CNT_HI_0 | 32 |  |  |
| 0x03cc8 | GBIF_PERF_CNT_LO_1 | 32 |  |  |
| 0x03cc9 | GBIF_PERF_CNT_HI_1 | 32 |  |  |
| 0x03cca | GBIF_PERF_CNT_LO_2 | 32 |  |  |
| 0x03ccb | GBIF_PERF_CNT_HI_2 | 32 |  |  |
| 0x03ccc | GBIF_PERF_CNT_LO_3 | 32 |  |  |
| 0x03ccd | GBIF_PERF_CNT_HI_3 | 32 |  |  |
| 0x03cce | GBIF_PERF_CNT_LO_4 | 32 |  |  |
| 0x03ccf | GBIF_PERF_CNT_HI_4 | 32 |  |  |
| 0x03cd0 | GBIF_PERF_CNT_LO_5 | 32 |  |  |
| 0x03cd1 | GBIF_PERF_CNT_HI_5 | 32 |  |  |
| 0x03cd2 | GBIF_PERF_CNT_LO_6 | 32 |  |  |
| 0x03cd3 | GBIF_PERF_CNT_HI_6 | 32 |  |  |
| 0x03cd4 | GBIF_PERF_CNT_LO_7 | 32 |  |  |
| 0x03cd5 | GBIF_PERF_CNT_HI_7 | 32 |  |  |
| 0x03ce0 | GBIF_PWR_CNT_LO_0 | 32 |  |  |
| 0x03ce1 | GBIF_PWR_CNT_LO_1 | 32 |  |  |
| 0x03ce2 | GBIF_PWR_CNT_LO_2 | 32 |  |  |
| 0x03ce3 | GBIF_PWR_CNT_HI_0 | 32 |  |  |
| 0x03ce4 | GBIF_PWR_CNT_HI_1 | 32 |  |  |
| 0x03ce5 | GBIF_PWR_CNT_HI_2 | 32 |  |  |

### 0x10000-0x1ffff: GMU and CX registers (offsets from the GPU register base)

| Offset (dwords) | Register | Bits | Usage | Fields (bit range, name, type) |
|---|---|---|---|---|
| 0x1a880 | GPU_GMU_GX_SPTPRAC_CLOCK_CONTROL | 32 |  |  |
| 0x1a881 | GMU_GX_SPTPRAC_POWER_CONTROL | 32 |  |  |
| 0x1b400 | GMU_CM3_ITCM_START | 32 |  |  |
| 0x1c400 | GMU_CM3_DTCM_START | 32 |  |  |
| 0x1cbf0 | GMU_NMI_CONTROL_STATUS | 32 |  |  |
| 0x1cbf8 | GMU_BOOT_SLUMBER_OPTION | 32 |  |  |
| 0x1cbf9 | GMU_GX_VOTE_IDX | 32 |  |  |
| 0x1cbfa | GMU_MX_VOTE_IDX | 32 |  |  |
| 0x1cbfc | GMU_DCVS_ACK_OPTION | 32 |  |  |
| 0x1cbfd | GMU_DCVS_PERF_SETTING | 32 |  |  |
| 0x1cbfe | GMU_DCVS_BW_SETTING | 32 |  |  |
| 0x1cbff | GMU_DCVS_RETURN | 32 |  |  |
| 0x1d3f8 | GMU_CORE_FW_VERSION | 32 |  | `15:0` STEP<br>`27:16` MINOR<br>`31:28` MAJOR |
| 0x1f400 | GMU_ICACHE_CONFIG | 32 |  |  |
| 0x1f401 | GMU_DCACHE_CONFIG | 32 |  |  |
| 0x1f40f | GMU_SYS_BUS_CONFIG | 32 |  |  |
| 0x1f50b | GMU_MRC_GBIF_QOS_CTRL | 32 |  |  |
| 0x1f7e4 | GMU_GMU_PWR_COL_KEEPALIVE | 32 |  |  |
| 0x1f7e5 | GMU_PWR_COL_PREEMPT_KEEPALIVE | 32 |  |  |
| 0x1f7e8 | GMU_PWR_CLK_STATUS | 32 |  | `0` GX_HM_GDSC_POWER_OFF : boolean<br>`1` GX_HM_CLK_OFF : boolean |
| 0x1f7e9 | GPU_GMU_CX_GMU_RPMH_POWER_STATE | 32 |  |  |
| 0x1f7ec | GPU_GMU_CX_GMU_CX_FAL_INTF | 32 |  |  |
| 0x1f7ed | GPU_GMU_CX_GMU_CX_FALNEXT_INTF | 32 |  |  |
| 0x1f800 | GMU_CM3_SYSRESET | 32 |  |  |
| 0x1f801 | GMU_CM3_BOOT_CONFIG | 32 |  |  |
| 0x1f81a | GMU_CM3_FW_BUSY | 32 |  |  |
| 0x1f81c | GMU_CM3_FW_INIT_RESULT | 32 |  |  |
| 0x1f82d | GMU_CM3_CFG | 32 |  |  |
| 0x1f840 | GMU_CX_GMU_POWER_COUNTER_ENABLE | 32 |  |  |
| 0x1f840 | GMU_ALWAYS_ON_COUNTER_L | 32 |  |  |
| 0x1f841 | GMU_CX_GMU_POWER_COUNTER_SELECT_0 | 32 |  |  |
| 0x1f841 | GMU_ALWAYS_ON_COUNTER_H | 32 |  |  |
| 0x1f842 | GMU_CX_GMU_POWER_COUNTER_SELECT_1 | 32 |  |  |
| 0x1f844 | GMU_CX_GMU_POWER_COUNTER_XOCLK_0_L | 32 |  |  |
| 0x1f845 | GMU_CX_GMU_POWER_COUNTER_XOCLK_0_H | 32 |  |  |
| 0x1f846 | GMU_CX_GMU_POWER_COUNTER_XOCLK_1_L | 32 |  |  |
| 0x1f847 | GMU_CX_GMU_POWER_COUNTER_XOCLK_1_H | 32 |  |  |
| 0x1f848 | GMU_CX_GMU_POWER_COUNTER_XOCLK_2_L | 32 |  |  |
| 0x1f849 | GMU_CX_GMU_POWER_COUNTER_XOCLK_2_H | 32 |  |  |
| 0x1f84a | GMU_CX_GMU_POWER_COUNTER_XOCLK_3_L | 32 |  |  |
| 0x1f84b | GMU_CX_GMU_POWER_COUNTER_XOCLK_3_H | 32 |  |  |
| 0x1f84c | GMU_CX_GMU_POWER_COUNTER_XOCLK_4_L | 32 |  |  |
| 0x1f84d | GMU_CX_GMU_POWER_COUNTER_XOCLK_4_H | 32 |  |  |
| 0x1f84e | GMU_CX_GMU_POWER_COUNTER_XOCLK_5_L | 32 |  |  |
| 0x1f84f | GMU_CX_GMU_POWER_COUNTER_XOCLK_5_H | 32 |  |  |
| 0x1f8c0 | GMU_PWR_COL_INTER_FRAME_CTRL | 32 |  | `0` IFPC_ENABLE : boolean<br>`1` HM_POWER_COLLAPSE_ENABLE : boolean<br>`2` SPTPRAC_POWER_CONTROL_ENABLE : boolean<br>`13:10` NUM_PASS_SKIPS<br>`31:14` MIN_PASS_LENGTH |
| 0x1f8c1 | GMU_PWR_COL_INTER_FRAME_HYST | 32 |  |  |
| 0x1f8c2 | GMU_PWR_COL_SPTPRAC_HYST | 32 |  |  |
| 0x1f8e4 | GMU_GPU_NAP_CTRL | 32 |  | `0` HW_NAP_ENABLE<br>`8:4` SID |
| 0x1f8e8 | GMU_RPMH_CTRL | 32 |  | `0` RPMH_INTERFACE_ENABLE : boolean<br>`4` LLC_VOTE_ENABLE : boolean<br>`8` DDR_VOTE_ENABLE : boolean<br>`9` MX_VOTE_ENABLE : boolean<br>`10` CX_VOTE_ENABLE : boolean<br>`11` GFX_VOTE_ENABLE : boolean<br>`12` DDR_MIN_VOTE_ENABLE : boolean<br>`13` MX_MIN_VOTE_ENABLE : boolean<br>`14` CX_MIN_VOTE_ENABLE : boolean<br>`15` GFX_MIN_VOTE_ENABLE : boolean |
| 0x1f8e9 | GMU_RPMH_HYST_CTRL | 32 |  |  |
| 0x1f900 | GPU_GMU_CX_GMU_PWR_COL_CP_MSG | 32 |  |  |
| 0x1f901 | GPU_GMU_CX_GMU_PWR_COL_CP_RESP | 32 |  |  |
| 0x1f94d | GPU_GMU_CX_GMU_PWR_THRESHOLD | 32 |  |  |
| 0x1f957 | GMU_LLM_GLM_SLEEP_CTRL | 32 |  |  |
| 0x1f958 | GMU_LLM_GLM_SLEEP_STATUS | 32 |  |  |
| 0x1f95d | GMU_ISENSE_CTRL | 32 |  |  |
| 0x1f95d | GPU_GMU_CX_GMU_ISENSE_CTRL | 32 |  |  |
| 0x1f980 | GMU_HFI_CTRL_STATUS | 32 |  |  |
| 0x1f981 | GMU_HFI_VERSION_INFO | 32 |  |  |
| 0x1f982 | GMU_HFI_SFR_ADDR | 32 |  |  |
| 0x1f983 | GMU_HFI_MMAP_ADDR | 32 |  |  |
| 0x1f984 | GMU_HFI_QTBL_INFO | 32 |  |  |
| 0x1f985 | GMU_HFI_QTBL_ADDR | 32 |  |  |
| 0x1f986 | GMU_HFI_CTRL_INIT | 32 |  |  |
| 0x1f990 | GMU_GMU2HOST_INTR_SET | 32 |  |  |
| 0x1f991 | GMU_GMU2HOST_INTR_CLR | 32 |  |  |
| 0x1f992 | GMU_GMU2HOST_INTR_INFO | 32 |  | `0` MSGQ : boolean<br>`23` CM3_FAULT : boolean |
| 0x1f993 | GMU_GMU2HOST_INTR_MASK | 32 |  |  |
| 0x1f994 | GMU_HOST2GMU_INTR_SET | 32 |  |  |
| 0x1f995 | GMU_HOST2GMU_INTR_CLR | 32 |  |  |
| 0x1f996 | GMU_HOST2GMU_INTR_RAW_INFO | 32 |  |  |
| 0x1f997 | GMU_HOST2GMU_INTR_EN_0 | 32 |  |  |
| 0x1f998 | GMU_HOST2GMU_INTR_EN_1 | 32 |  |  |
| 0x1f999 | GMU_HOST2GMU_INTR_EN_2 | 32 |  |  |
| 0x1f99a | GMU_HOST2GMU_INTR_EN_3 | 32 |  |  |
| 0x1f99b | GMU_HOST2GMU_INTR_INFO_0 | 32 |  |  |
| 0x1f99c | GMU_HOST2GMU_INTR_INFO_1 | 32 |  |  |
| 0x1f99d | GMU_HOST2GMU_INTR_INFO_2 | 32 |  |  |
| 0x1f99e | GMU_HOST2GMU_INTR_INFO_3 | 32 |  |  |
| 0x1f9c0 | GMU_GENERAL_0 | 32 |  |  |
| 0x1f9c1 | GMU_GENERAL_1 | 32 |  |  |
| 0x1f9c5 | GMU_GENERAL_0 | 32 |  |  |
| 0x1f9c6 | GMU_GENERAL_1 | 32 |  |  |
| 0x1f9c6 | GMU_GENERAL_6 | 32 |  |  |
| 0x1f9c7 | GMU_GENERAL_7 | 32 |  |  |
| 0x1f9c8 | GMU_GENERAL_8 | 32 |  |  |
| 0x1f9c9 | GMU_GENERAL_9 | 32 |  |  |
| 0x1f9ca | GMU_GENERAL_10 | 32 |  |  |
| 0x1f9cb | GMU_GENERAL_6 | 32 |  |  |
| 0x1f9cb | GMU_GENERAL_11 | 32 |  |  |
| 0x1f9cc | GMU_GENERAL_7 | 32 |  |  |
| 0x1f9f0 | GMU_BOOT_KMD_LM_HANDSHAKE | 32 |  |  |
| 0x1fc10 | GMU_CX_GMU_POWER_COUNTER_ENABLE | 32 |  |  |
| 0x1fc40 | GMU_CX_GMU_POWER_COUNTER_SELECT_XOCLK_0 | 32 |  |  |
| 0x1fc41 | GMU_CX_GMU_POWER_COUNTER_SELECT_XOCLK_1 | 32 |  |  |
| 0x1fca0 | GMU_CX_GMU_POWER_COUNTER_XOCLK_0_L | 32 |  |  |
| 0x1fca1 | GMU_CX_GMU_POWER_COUNTER_XOCLK_0_H | 32 |  |  |

### 0x20000-0xfffff: GMU always-on (AO), GPU clock controller and current-sensor registers (offsets from the GPU register base)

| Offset (dwords) | Register | Bits | Usage | Fields (bit range, name, type) |
|---|---|---|---|---|
| 0x22d58 | GPU_CS_AMP_CALIBRATION_CONTROL2 | 32 |  |  |
| 0x22d78 | GPU_CS_AMP_CALIBRATION_CONTROL3 | 32 |  |  |
| 0x22d80 | GPU_CS_A_SENSOR_CTRL_0 | 32 |  |  |
| 0x2301a | GPU_CS_SENSOR_GENERAL_STATUS | 32 |  |  |
| 0x2301d | GPU_CS_AMP_CALIBRATION_STATUS1_0 | 32 |  |  |
| 0x2301f | GPU_CS_AMP_CALIBRATION_STATUS1_2 | 32 |  |  |
| 0x23021 | GPU_CS_AMP_CALIBRATION_STATUS1_4 | 32 |  |  |
| 0x23120 | GPU_CS_ENABLE_REG | 32 |  |  |
| 0x23157 | GPU_CS_AMP_CALIBRATION_CONTROL1 | 32 |  |  |
| 0x23165 | GPU_CS_AMP_CALIBRATION_DONE | 32 |  |  |
| 0x2316d | GPU_CS_AMP_PERIOD_CTRL | 32 |  |  |
| 0x23b03 | GMU_AO_INTERRUPT_EN | 32 |  |  |
| 0x23b04 | GMU_AO_HOST_INTERRUPT_CLR | 32 |  |  |
| 0x23b05 | GMU_AO_HOST_INTERRUPT_STATUS | 32 |  | `0` WDOG_BITE : boolean<br>`1` RSCC_COMP : boolean<br>`2` VDROOP : boolean<br>`3` FENCE_ERR : boolean<br>`4` DBD_WAKEUP : boolean<br>`5` HOST_AHB_BUS_ERROR : boolean |
| 0x23b06 | GMU_AO_HOST_INTERRUPT_MASK | 32 |  |  |
| 0x23b07 | GMU_RSCC_CONTROL_REQ | 32 |  |  |
| 0x23b08 | GMU_RSCC_CONTROL_ACK | 32 |  |  |
| 0x23b09 | GPU_GMU_AO_GMU_CGC_MODE_CNTL | 32 |  |  |
| 0x23b0a | GPU_GMU_AO_GMU_CGC_DELAY_CNTL | 32 |  |  |
| 0x23b0b | GPU_GMU_AO_GMU_CGC_HYST_CNTL | 32 |  |  |
| 0x23b0c | GPU_GMU_AO_GPU_CX_BUSY_STATUS | 32 |  | `23` GPUBUSYIGNAHB : boolean |
| 0x23b0d | GPU_GMU_AO_GPU_CX_BUSY_STATUS2 | 32 |  |  |
| 0x23b0e | GPU_GMU_AO_GPU_CX_BUSY_MASK | 32 |  |  |
| 0x23b10 | GMU_AO_AHB_FENCE_CTRL | 32 |  |  |
| 0x23b11 | GMU_AHB_FENCE_RANGE_0 | 32 |  |  |
| 0x23b12 | GMU_AHB_FENCE_RANGE_1 | 32 |  |  |
| 0x23b13 | GMU_AHB_FENCE_STATUS | 32 |  |  |
| 0x23b14 | GMU_AHB_FENCE_STATUS_CLR | 32 |  |  |
| 0x23b15 | GMU_RBBM_INT_UNMASKED_STATUS | 32 |  |  |
| 0x23b16 | GMU_AO_SPARE_CNTL | 32 |  |  |
| 0x24403 | GPU_CC_GX_GDSCR | 32 |  |  |
| 0x24542 | GPU_CC_GX_DOMAIN_MISC | 32 |  |  |
| 0x26801 | GPU_CPR_FSM_CTL | 32 |  |  |
| 0x422da | GPU_CS_A_SENSOR_CTRL_2 | 32 |  |  |

### CX_MISC (`cx_mem` region)

Offsets in words from the start of the `cx_mem` region.

| Offset (dwords) | Register | Bits | Usage | Fields (bit range, name, type) |
|---|---|---|---|---|
| 0x00001 | SYSTEM_CACHE_CNTL_0 | 32 |  |  |
| 0x00002 | SYSTEM_CACHE_CNTL_1 | 32 |  |  |
| 0x00039 | CX_MISC_TCM_RET_CNTL | 32 |  |  |
| 0x00083 | CX_MISC_GFX_PWR_CLK_STATUS | 32 |  | `3` GX_GDSC_POWER_OFF : boolean<br>`4` GX_CLK_OFF : boolean |
| 0x00087 | CX_MISC_SLICE_ENABLE_FINAL | 32 |  |  |
| 0x00400 | CX_MISC_SW_FUSE_VALUE | 32 |  | `0` FASTBLEND : boolean<br>`1` LPAC : boolean<br>`2` RAYTRACING : boolean |
| 0x00405 | CX_MISC_SW_FUSE_FREQ_LIMIT_STATUS | 32 |  | `8:0` FINALFREQLIMIT<br>`24` SOFTSKUDISABLED : boolean |

### CX_DBGC (`cx_dbgc` region, A8xx layout)

Offsets in words from the start of the `cx_dbgc` region. The other CX_DBGC registers keep the A6xx layout.

| Offset (dwords) | Register | Bits | Usage | Fields (bit range, name, type) |
|---|---|---|---|---|
| 0x00000 | CFG_DBGBUS_SEL_A | 32 |  | `7:0` PING_INDEX<br>`27:16` PING_BLK_SEL |

### CX_DBGC (A6xx layout, still used for the other registers)

| Offset (dwords) | Register | Bits | Usage | Fields (bit range, name, type) |
|---|---|---|---|---|
| 0x00000 | CFG_DBGBUS_SEL_A | 32 |  | `7:0` PING_INDEX<br>`15:8` PING_BLK_SEL |
| 0x00001 | CFG_DBGBUS_SEL_B | 32 |  |  |
| 0x00002 | CFG_DBGBUS_SEL_C | 32 |  |  |
| 0x00003 | CFG_DBGBUS_SEL_D | 32 |  |  |
| 0x00004 | CFG_DBGBUS_CNTLT | 32 |  | `5:0` TRACEEN<br>`14:12` GRANU<br>`31:28` SEGT |
| 0x00005 | CFG_DBGBUS_CNTLM | 32 |  | `27:24` ENABLE |
| 0x00006 | CFG_DBGBUS_OPL | 32 |  |  |
| 0x00008 | CFG_DBGBUS_IVTL_0 | 32 |  |  |
| 0x00009 | CFG_DBGBUS_IVTL_1 | 32 |  |  |
| 0x0000a | CFG_DBGBUS_IVTL_2 | 32 |  |  |
| 0x0000b | CFG_DBGBUS_IVTL_3 | 32 |  |  |
| 0x0000c | CFG_DBGBUS_MASKL_0 | 32 |  |  |
| 0x0000d | CFG_DBGBUS_MASKL_1 | 32 |  |  |
| 0x0000e | CFG_DBGBUS_MASKL_2 | 32 |  |  |
| 0x0000f | CFG_DBGBUS_MASKL_3 | 32 |  |  |
| 0x00010 | CFG_DBGBUS_BYTEL_0 | 32 |  | `3:0` BYTEL0<br>`7:4` BYTEL1<br>`11:8` BYTEL2<br>`15:12` BYTEL3<br>`19:16` BYTEL4<br>`23:20` BYTEL5<br>`27:24` BYTEL6<br>`31:28` BYTEL7 |
| 0x00011 | CFG_DBGBUS_BYTEL_1 | 32 |  | `3:0` BYTEL8<br>`7:4` BYTEL9<br>`11:8` BYTEL10<br>`15:12` BYTEL11<br>`19:16` BYTEL12<br>`23:20` BYTEL13<br>`27:24` BYTEL14<br>`31:28` BYTEL15 |
| 0x0001e | CFG_DBGBUS_IDX | 32 |  |  |
| 0x00026 | CFG_DBGBUS_OVER | 32 |  |  |
| 0x0002f | CFG_DBGBUS_TRACE_BUF1 | 32 |  |  |
| 0x00030 | CFG_DBGBUS_TRACE_BUF2 | 32 |  |  |
| 0x00031 | CFG_DBGBUS_TRACE_BUF3 | 32 |  |  |

### RSCC (GPU RPMh client sequencer)

Offsets in words from the RSCC base. On A8xx the RSCC sits at byte offset 0x50000 from the GPU register base
(inside `kgsl_3d0_reg_memory`), not in a separate region. On A8xx (as on A740/A722) the `RSCC_TCSn_DRV0_STATUS`
registers are found 4 words above the offsets listed here.

| Offset (dwords) | Register | Bits | Usage | Fields (bit range, name, type) |
|---|---|---|---|---|
| 0x00004 | GPU_RSCC_RSC_STATUS0_DRV0 | 32 |  |  |
| 0x00008 | RSCC_PDC_SEQ_START_ADDR | 32 |  |  |
| 0x00009 | RSCC_PDC_MATCH_VALUE_LO | 32 |  |  |
| 0x0000a | RSCC_PDC_MATCH_VALUE_HI | 32 |  |  |
| 0x0000b | RSCC_PDC_SLAVE_ID_DRV0 | 32 |  |  |
| 0x0000d | RSCC_HIDDEN_TCS_CMD0_ADDR | 32 |  |  |
| 0x0000e | RSCC_HIDDEN_TCS_CMD0_DATA | 32 |  |  |
| 0x00082 | RSCC_TIMESTAMP_UNIT0_TIMESTAMP_L_DRV0 | 32 |  |  |
| 0x00083 | RSCC_TIMESTAMP_UNIT0_TIMESTAMP_H_DRV0 | 32 |  |  |
| 0x00089 | RSCC_TIMESTAMP_UNIT1_EN_DRV0 | 32 |  |  |
| 0x0008c | RSCC_TIMESTAMP_UNIT1_OUTPUT_DRV0 | 32 |  |  |
| 0x00100 | RSCC_OVERRIDE_START_ADDR | 32 |  |  |
| 0x00101 | RSCC_SEQ_BUSY_DRV0 | 32 |  |  |
| 0x00180 | RSCC_SEQ_MEM_0_DRV0 | 32 |  |  |
| 0x00346 | RSCC_TCS0_DRV0_STATUS | 32 |  |  |
| 0x003ee | RSCC_TCS1_DRV0_STATUS | 32 |  |  |
| 0x00496 | RSCC_TCS2_DRV0_STATUS | 32 |  |  |
| 0x0053e | RSCC_TCS3_DRV0_STATUS | 32 |  |  |
| 0x005e6 | RSCC_TCS4_DRV0_STATUS | 32 |  |  |
| 0x0068e | RSCC_TCS5_DRV0_STATUS | 32 |  |  |
| 0x00736 | RSCC_TCS6_DRV0_STATUS | 32 |  |  |
| 0x007de | RSCC_TCS7_DRV0_STATUS | 32 |  |  |
| 0x00886 | RSCC_TCS8_DRV0_STATUS | 32 |  |  |
| 0x0092e | RSCC_TCS9_DRV0_STATUS | 32 |  |  |


### Shared bit layouts

Bit layouts used by more than one register above.

#### A6XX_RBBM_INT_0_MASK

| Bits | Field |
|---|---|
| 0 | RBBM_GPU_IDLE : boolean |
| 1 | CP_AHB_ERROR : boolean |
| 4 | CP_IPC_INTR_0 : boolean |
| 5 | CP_IPC_INTR_1 : boolean |
| 6 | RBBM_ATB_ASYNCFIFO_OVERFLOW : boolean |
| 7 | RBBM_GPC_ERROR : boolean |
| 8 | CP_SW : boolean |
| 9 | CP_HW_ERROR : boolean |
| 10 | CP_CCU_FLUSH_DEPTH_TS : boolean |
| 11 | CP_CCU_FLUSH_COLOR_TS : boolean |
| 12 | CP_CCU_RESOLVE_TS : boolean |
| 13 | CP_IB2 : boolean |
| 14 | CP_IB1 : boolean |
| 15 | PM4CPINTERRUPT : boolean |
| 16 | PM4CPINTERRUPTLPAC : boolean |
| 17 | CP_RB_DONE_TS : boolean |
| 18 | CP_WT_DONE_TS : boolean |
| 20 | CP_CACHE_FLUSH_TS : boolean |
| 21 | CP_CACHE_FLUSH_TS_LPAC : boolean |
| 22 | RBBM_ATB_BUS_OVERFLOW : boolean |
| 23 | RBBM_HANG_DETECT : boolean |
| 24 | UCHE_OOB_ACCESS : boolean |
| 25 | UCHE_TRAP_INTR : boolean |
| 26 | DEBBUS_INTR_0 : boolean |
| 27 | DEBBUS_INTR_1 : boolean |
| 28 | TSBWRITEERROR : boolean |
| 29 | SWFUSEVIOLATION : boolean |
| 30 | ISDB_CPU_IRQ : boolean |
| 31 | ISDB_UNDER_DEBUG : boolean |

#### A8XX_CP_GLOBAL_INT_MASK

| Bits | Field |
|---|---|
| 0 | HWFAULTBR : boolean |
| 1 | HWFAULTBV : boolean |
| 2 | HWFAULTLPAC : boolean |
| 3 | HWFAULTAQE0 : boolean |
| 4 | HWFAULTAQE1 : boolean |
| 5 | HWFAULTDDEBR : boolean |
| 6 | HWFAULTDDEBV : boolean |
| 16 | SWFAULTBR : boolean |
| 17 | SWFAULTBV : boolean |
| 18 | SWFAULTLPAC : boolean |
| 19 | SWFAULTAQE0 : boolean |
| 20 | SWFAULTAQE1 : boolean |
| 21 | SWFAULTDDEBR : boolean |
| 22 | SWFAULTDDEBV : boolean |

#### a8xx_aperture_cntl

| Bits | Field |
|---|---|
| 5:4 | CONTEXTID3D |
| 11:8 | CLUSTERID |
| 15:12 | PIPEID |
| 18:16 | SLICEID |
| 23 | USESLICEID : boolean |
