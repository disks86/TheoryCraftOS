# NVE0 Kepler: PGRAPH init and clock-gating tables

Generated from the Linux nouveau tables (see NVE0Kepler.md, Sources). Companion of [NVE0Kepler.md](NVE0Kepler.md), section
"Initialization" and "Power, clocks, thermal and reset".

Each block is a list of rows. For a PGRAPH mmio row, write Value to Address + i * Pitch for i = 0 .. Count - 1. The packs are
applied in the listed order during PGRAPH init, after the GPC MMU setup (see NVE0Kepler.md). For a BLCG row, write Value to
Address + i * 8 for i = 0 .. Count - 1; these are applied only when engine clock gating is enabled. Block labels are names given
here to identify each table; the prefix tells the chip generation that introduced it (gf100, gf108, gf117, gf119 are Fermi
tables that Kepler reuses unchanged).

## GK104 (NVE4, NVE6, NVE7)

- PGRAPH mmio init, in this order: `gk104/main_0`, `gf100/fe_0`, `gf100/pri_0`, `gf100/rstr2d_0`, `gf119/pd_0`, `gk104/ds_0`,
  `gf100/scc_0`, `gk104/sked_0`, `gk104/cwd_0`, `gf119/prop_0`, `gf108/gpc_unk_0`, `gf100/setup_0`, `gf100/crstr_0`, `gf108/setup_1`,
  `gf100/zcull_0`, `gf119/gpm_0`, `gk104/gpc_unk_1`, `gf100/gcc_0`, `gk104/gpc_unk_2`, `gk104/tpccs_0`, `gf119/tex_0`, `gk104/pe_0`,
  `gk104/l1c_0`, `gf100/mpc_0`, `gk104/sm_0`, `gf117/pes_0`, `gf117/wwdx_0`, `gf117/cbm_0`, `gk104/be_0`, `gf100/fe_1`
- PGRAPH BLCG clock gating, in this order: `gk104_blcg/main_0`, `gk104_blcg/rstr2d_0`, `gk104_blcg/unk_0`, `gk104_blcg/gcc_0`,
  `gk104_blcg/sked_0`, `gk104_blcg/unk_1`, `gk104_blcg/gpc_ctxctl_0`, `gk104_blcg/gpc_unk_0`, `gk104_blcg/gpc_esetup_0`,
  `gk104_blcg/gpc_tpbus_0`, `gk104_blcg/gpc_zcull_0`, `gk104_blcg/gpc_tpconf_0`, `gk104_blcg/gpc_unk_1`, `gk104_blcg/gpc_gcc_0`,
  `gk104_blcg/gpc_ffb_0`, `gk104_blcg/gpc_tex_0`, `gk104_blcg/gpc_poly_0`, `gk104_blcg/gpc_l1c_0`, `gk104_blcg/gpc_unk_2`,
  `gk104_blcg/gpc_mp_0`, `gk104_blcg/gpc_ppc_0`, `gk104_blcg/rop_zrop_0`, `gk104_blcg/rop_0`, `gk104_blcg/rop_crop_0`,
  `gk104_blcg/pxbar_0`
- FB BLCG clock gating, in this order: `gk104/blcg/unk_0`, `gk104/blcg/vm_0`, `gk104/blcg/main_0`, `gk104/blcg/bcast_0`

## GK110 (NVF0)

- PGRAPH mmio init, in this order: `gk104/main_0`, `gk110/fe_0`, `gf100/pri_0`, `gf100/rstr2d_0`, `gf119/pd_0`, `gk110/ds_0`,
  `gf100/scc_0`, `gk110/sked_0`, `gk110/cwd_0`, `gf119/prop_0`, `gf108/gpc_unk_0`, `gf100/setup_0`, `gf100/crstr_0`, `gf108/setup_1`,
  `gf100/zcull_0`, `gf119/gpm_0`, `gk110/gpc_unk_1`, `gf100/gcc_0`, `gk104/gpc_unk_2`, `gk104/tpccs_0`, `gk110/tex_0`, `gk104/pe_0`,
  `gk110/l1c_0`, `gf100/mpc_0`, `gk110/sm_0`, `gf117/pes_0`, `gf117/wwdx_0`, `gf117/cbm_0`, `gk104/be_0`, `gf100/fe_1`
- PGRAPH BLCG clock gating, in this order: `gk104_blcg/main_0`, `gk104_blcg/rstr2d_0`, `gk104_blcg/unk_0`, `gk104_blcg/gcc_0`,
  `gk110_blcg/sked_0`, `gk104_blcg/unk_1`, `gk104_blcg/gpc_ctxctl_0`, `gk104_blcg/gpc_unk_0`, `gk104_blcg/gpc_esetup_0`,
  `gk104_blcg/gpc_tpbus_0`, `gk104_blcg/gpc_zcull_0`, `gk104_blcg/gpc_tpconf_0`, `gk104_blcg/gpc_unk_1`, `gk110_blcg/gpc_gcc_0`,
  `gk104_blcg/gpc_ffb_0`, `gk104_blcg/gpc_tex_0`, `gk104_blcg/gpc_poly_0`, `gk110_blcg/gpc_l1c_0`, `gk104_blcg/gpc_unk_2`,
  `gk110_blcg/gpc_mp_0`, `gk104_blcg/gpc_ppc_0`, `gk104_blcg/rop_zrop_0`, `gk104_blcg/rop_0`, `gk104_blcg/rop_crop_0`,
  `gk104_blcg/pxbar_0`, `gk110_clkgate_slcg_main_0`, `gk110_clkgate_slcg_unk_0`, `gk110_clkgate_slcg_sked_0`,
  `gk110_clkgate_slcg_gpc_ctxctl_0`, `gk110_clkgate_slcg_gpc_unk_0`, `gk110_clkgate_slcg_gpc_esetup_0`,
  `gk110_clkgate_slcg_gpc_zcull_0`, `gk110_clkgate_slcg_gpc_l1c_0`, `gk110_clkgate_slcg_gpc_unk_1`, `gk110_clkgate_slcg_gpc_mp_0`,
  `gk110_clkgate_slcg_gpc_ppc_0`, `gk110_clkgate_slcg_pcounter_0`
- FB BLCG clock gating, in this order: `gk110/blcg/unk_0`, `gk104/blcg/vm_0`, `gk104/blcg/main_0`, `gk104/blcg/bcast_0`

## GK110B (NVF1)

- PGRAPH mmio init, in this order: `gk104/main_0`, `gk110/fe_0`, `gf100/pri_0`, `gf100/rstr2d_0`, `gf119/pd_0`, `gk110/ds_0`,
  `gf100/scc_0`, `gk110/sked_0`, `gk110/cwd_0`, `gf119/prop_0`, `gf108/gpc_unk_0`, `gf100/setup_0`, `gf100/crstr_0`, `gf108/setup_1`,
  `gf100/zcull_0`, `gf119/gpm_0`, `gk110/gpc_unk_1`, `gf100/gcc_0`, `gk104/gpc_unk_2`, `gk104/tpccs_0`, `gk110/tex_0`, `gk104/pe_0`,
  `gk110b/l1c_0`, `gf100/mpc_0`, `gk110b/sm_0`, `gf117/pes_0`, `gf117/wwdx_0`, `gf117/cbm_0`, `gk104/be_0`, `gf100/fe_1`

## GK208 and GK208B (NV108, NV106)

- PGRAPH mmio init, in this order: `gk208/main_0`, `gk110/fe_0`, `gf100/pri_0`, `gf100/rstr2d_0`, `gf119/pd_0`, `gk208/ds_0`,
  `gf100/scc_0`, `gk110/sked_0`, `gk110/cwd_0`, `gf119/prop_0`, `gk208/gpc_unk_0`, `gf100/setup_0`, `gf100/crstr_0`, `gk208/setup_1`,
  `gf100/zcull_0`, `gf119/gpm_0`, `gk110/gpc_unk_1`, `gf100/gcc_0`, `gk104/gpc_unk_2`, `gk104/tpccs_0`, `gk208/tex_0`, `gk104/pe_0`,
  `gk208/l1c_0`, `gf100/mpc_0`, `gk110/sm_0`, `gf117/pes_0`, `gf117/wwdx_0`, `gf117/cbm_0`, `gk104/be_0`, `gf100/fe_1`

## Blocks

### `gk104/main_0`

| Address | Count | Pitch | Value |
|---|---|---|---|
| 0x400080 | 1 | 0x04 | 0x003083c2 |
| 0x400088 | 1 | 0x04 | 0x0001ffe7 |
| 0x40008c | 1 | 0x04 | 0x00000000 |
| 0x400090 | 1 | 0x04 | 0x00000030 |
| 0x40013c | 1 | 0x04 | 0x003901f7 |
| 0x400140 | 1 | 0x04 | 0x00000100 |
| 0x400144 | 1 | 0x04 | 0x00000000 |
| 0x400148 | 1 | 0x04 | 0x00000110 |
| 0x400138 | 1 | 0x04 | 0x00000000 |
| 0x400130 | 2 | 0x04 | 0x00000000 |
| 0x400124 | 1 | 0x04 | 0x00000002 |

### `gf100/fe_0`

| Address | Count | Pitch | Value |
|---|---|---|---|
| 0x40415c | 1 | 0x04 | 0x00000000 |
| 0x404170 | 1 | 0x04 | 0x00000000 |

### `gf100/pri_0`

| Address | Count | Pitch | Value |
|---|---|---|---|
| 0x404488 | 2 | 0x04 | 0x00000000 |

### `gf100/rstr2d_0`

| Address | Count | Pitch | Value |
|---|---|---|---|
| 0x407808 | 1 | 0x04 | 0x00000000 |

### `gf119/pd_0`

| Address | Count | Pitch | Value |
|---|---|---|---|
| 0x406024 | 1 | 0x04 | 0x00000000 |
| 0x4064f0 | 3 | 0x04 | 0x00000000 |

### `gk104/ds_0`

| Address | Count | Pitch | Value |
|---|---|---|---|
| 0x405844 | 1 | 0x04 | 0x00ffffff |
| 0x405850 | 1 | 0x04 | 0x00000000 |
| 0x405900 | 1 | 0x04 | 0x0000ff34 |
| 0x405908 | 1 | 0x04 | 0x00000000 |
| 0x405928 | 2 | 0x04 | 0x00000000 |

### `gf100/scc_0`

| Address | Count | Pitch | Value |
|---|---|---|---|
| 0x40803c | 1 | 0x04 | 0x00000000 |

### `gk104/sked_0`

| Address | Count | Pitch | Value |
|---|---|---|---|
| 0x407010 | 1 | 0x04 | 0x00000000 |

### `gk104/cwd_0`

| Address | Count | Pitch | Value |
|---|---|---|---|
| 0x405b50 | 1 | 0x04 | 0x00000000 |

### `gf119/prop_0`

| Address | Count | Pitch | Value |
|---|---|---|---|
| 0x418408 | 1 | 0x04 | 0x00000000 |
| 0x4184a0 | 3 | 0x04 | 0x00000000 |

### `gf108/gpc_unk_0`

| Address | Count | Pitch | Value |
|---|---|---|---|
| 0x418604 | 1 | 0x04 | 0x00000000 |
| 0x418680 | 1 | 0x04 | 0x00000000 |
| 0x418714 | 1 | 0x04 | 0x00000000 |
| 0x418384 | 1 | 0x04 | 0x00000000 |

### `gf100/setup_0`

| Address | Count | Pitch | Value |
|---|---|---|---|
| 0x418814 | 3 | 0x04 | 0x00000000 |

### `gf100/crstr_0`

| Address | Count | Pitch | Value |
|---|---|---|---|
| 0x418b04 | 1 | 0x04 | 0x00000000 |

### `gf108/setup_1`

| Address | Count | Pitch | Value |
|---|---|---|---|
| 0x4188c8 | 2 | 0x04 | 0x00000000 |
| 0x4188d0 | 1 | 0x04 | 0x00010000 |
| 0x4188d4 | 1 | 0x04 | 0x00000001 |

### `gf100/zcull_0`

| Address | Count | Pitch | Value |
|---|---|---|---|
| 0x418910 | 1 | 0x04 | 0x00010001 |
| 0x418914 | 1 | 0x04 | 0x00000301 |
| 0x418918 | 1 | 0x04 | 0x00800000 |
| 0x418980 | 1 | 0x04 | 0x77777770 |
| 0x418984 | 3 | 0x04 | 0x77777777 |

### `gf119/gpm_0`

| Address | Count | Pitch | Value |
|---|---|---|---|
| 0x418c04 | 1 | 0x04 | 0x00000000 |
| 0x418c64 | 2 | 0x04 | 0x00000000 |
| 0x418c88 | 1 | 0x04 | 0x00000000 |
| 0x418cb4 | 2 | 0x04 | 0x00000000 |

### `gk104/gpc_unk_1`

| Address | Count | Pitch | Value |
|---|---|---|---|
| 0x418d00 | 1 | 0x04 | 0x00000000 |
| 0x418d28 | 2 | 0x04 | 0x00000000 |
| 0x418f00 | 1 | 0x04 | 0x00000000 |
| 0x418f08 | 1 | 0x04 | 0x00000000 |
| 0x418f20 | 2 | 0x04 | 0x00000000 |
| 0x418e00 | 1 | 0x04 | 0x00000060 |
| 0x418e08 | 1 | 0x04 | 0x00000000 |
| 0x418e1c | 2 | 0x04 | 0x00000000 |

### `gf100/gcc_0`

| Address | Count | Pitch | Value |
|---|---|---|---|
| 0x41900c | 1 | 0x04 | 0x00000000 |
| 0x419018 | 1 | 0x04 | 0x00000000 |

### `gk104/gpc_unk_2`

| Address | Count | Pitch | Value |
|---|---|---|---|
| 0x418884 | 1 | 0x04 | 0x00000000 |

### `gk104/tpccs_0`

| Address | Count | Pitch | Value |
|---|---|---|---|
| 0x419d0c | 1 | 0x04 | 0x00000000 |
| 0x419d10 | 1 | 0x04 | 0x00000014 |

### `gf119/tex_0`

| Address | Count | Pitch | Value |
|---|---|---|---|
| 0x419ab0 | 1 | 0x04 | 0x00000000 |
| 0x419ac8 | 1 | 0x04 | 0x00000000 |
| 0x419ab8 | 1 | 0x04 | 0x000000e7 |
| 0x419abc | 2 | 0x04 | 0x00000000 |
| 0x419ab4 | 1 | 0x04 | 0x00000000 |

### `gk104/pe_0`

| Address | Count | Pitch | Value |
|---|---|---|---|
| 0x41980c | 1 | 0x04 | 0x00000010 |
| 0x419844 | 1 | 0x04 | 0x00000000 |
| 0x419850 | 1 | 0x04 | 0x00000004 |
| 0x419854 | 2 | 0x04 | 0x00000000 |

### `gk104/l1c_0`

| Address | Count | Pitch | Value |
|---|---|---|---|
| 0x419c98 | 1 | 0x04 | 0x00000000 |
| 0x419ca8 | 1 | 0x04 | 0x00000000 |
| 0x419cb0 | 1 | 0x04 | 0x01000000 |
| 0x419cb4 | 1 | 0x04 | 0x00000000 |
| 0x419cb8 | 1 | 0x04 | 0x00b08bea |
| 0x419c84 | 1 | 0x04 | 0x00010384 |
| 0x419cbc | 1 | 0x04 | 0x28137646 |
| 0x419cc0 | 2 | 0x04 | 0x00000000 |
| 0x419c80 | 1 | 0x04 | 0x00020232 |

### `gf100/mpc_0`

| Address | Count | Pitch | Value |
|---|---|---|---|
| 0x419c0c | 1 | 0x04 | 0x00000000 |

### `gk104/sm_0`

| Address | Count | Pitch | Value |
|---|---|---|---|
| 0x419e00 | 1 | 0x04 | 0x00000000 |
| 0x419ea0 | 1 | 0x04 | 0x00000000 |
| 0x419ee4 | 1 | 0x04 | 0x00000000 |
| 0x419ea4 | 1 | 0x04 | 0x00000100 |
| 0x419ea8 | 1 | 0x04 | 0x00000000 |
| 0x419eb4 | 4 | 0x04 | 0x00000000 |
| 0x419edc | 1 | 0x04 | 0x00000000 |
| 0x419f00 | 1 | 0x04 | 0x00000000 |
| 0x419f74 | 1 | 0x04 | 0x00000555 |

### `gf117/pes_0`

| Address | Count | Pitch | Value |
|---|---|---|---|
| 0x41be04 | 1 | 0x04 | 0x00000000 |
| 0x41be08 | 1 | 0x04 | 0x00000004 |
| 0x41be0c | 1 | 0x04 | 0x00000000 |
| 0x41be10 | 1 | 0x04 | 0x003b8bc7 |
| 0x41be14 | 2 | 0x04 | 0x00000000 |

### `gf117/wwdx_0`

| Address | Count | Pitch | Value |
|---|---|---|---|
| 0x41bfd4 | 1 | 0x04 | 0x00800000 |
| 0x41bfdc | 1 | 0x04 | 0x00000000 |
| 0x41bff8 | 2 | 0x04 | 0x00000000 |

### `gf117/cbm_0`

| Address | Count | Pitch | Value |
|---|---|---|---|
| 0x41becc | 1 | 0x04 | 0x00000000 |
| 0x41bee8 | 2 | 0x04 | 0x00000000 |

### `gk104/be_0`

| Address | Count | Pitch | Value |
|---|---|---|---|
| 0x40880c | 1 | 0x04 | 0x00000000 |
| 0x408850 | 1 | 0x04 | 0x00000004 |
| 0x408910 | 9 | 0x04 | 0x00000000 |
| 0x408950 | 1 | 0x04 | 0x00000000 |
| 0x408954 | 1 | 0x04 | 0x0000ffff |
| 0x408958 | 1 | 0x04 | 0x00000034 |
| 0x408984 | 1 | 0x04 | 0x00000000 |
| 0x408988 | 1 | 0x04 | 0x08040201 |
| 0x40898c | 1 | 0x04 | 0x80402010 |

### `gf100/fe_1`

| Address | Count | Pitch | Value |
|---|---|---|---|
| 0x4040f0 | 1 | 0x04 | 0x00000000 |

### `gk104_blcg/main_0`

| Address | Count | Value (written to Address + i*8) |
|---|---|---|
| 0x4041f0 | 1 | 0x00004046 |
| 0x409890 | 1 | 0x00000045 |
| 0x4098b0 | 1 | 0x0000007f |

### `gk104_blcg/rstr2d_0`

| Address | Count | Value (written to Address + i*8) |
|---|---|---|
| 0x4078c0 | 1 | 0x00000042 |

### `gk104_blcg/unk_0`

| Address | Count | Value (written to Address + i*8) |
|---|---|---|
| 0x406000 | 1 | 0x00004044 |
| 0x405860 | 1 | 0x00004042 |
| 0x40590c | 1 | 0x00004042 |

### `gk104_blcg/gcc_0`

| Address | Count | Value (written to Address + i*8) |
|---|---|---|
| 0x408040 | 1 | 0x00004044 |

### `gk104_blcg/sked_0`

| Address | Count | Value (written to Address + i*8) |
|---|---|---|
| 0x407000 | 1 | 0x00004044 |

### `gk104_blcg/unk_1`

| Address | Count | Value (written to Address + i*8) |
|---|---|---|
| 0x405bf0 | 1 | 0x00004044 |

### `gk104_blcg/gpc_ctxctl_0`

| Address | Count | Value (written to Address + i*8) |
|---|---|---|
| 0x41a890 | 1 | 0x00000042 |
| 0x41a8b0 | 1 | 0x0000007f |

### `gk104_blcg/gpc_unk_0`

| Address | Count | Value (written to Address + i*8) |
|---|---|---|
| 0x418500 | 1 | 0x00004042 |
| 0x418608 | 1 | 0x00004042 |
| 0x418688 | 1 | 0x00004042 |
| 0x418718 | 1 | 0x00000042 |

### `gk104_blcg/gpc_esetup_0`

| Address | Count | Value (written to Address + i*8) |
|---|---|---|
| 0x418828 | 1 | 0x00000044 |

### `gk104_blcg/gpc_tpbus_0`

| Address | Count | Value (written to Address + i*8) |
|---|---|---|
| 0x418bbc | 1 | 0x00004042 |

### `gk104_blcg/gpc_zcull_0`

| Address | Count | Value (written to Address + i*8) |
|---|---|---|
| 0x418970 | 1 | 0x00004042 |

### `gk104_blcg/gpc_tpconf_0`

| Address | Count | Value (written to Address + i*8) |
|---|---|---|
| 0x418c70 | 1 | 0x00004042 |

### `gk104_blcg/gpc_unk_1`

| Address | Count | Value (written to Address + i*8) |
|---|---|---|
| 0x418cf0 | 1 | 0x00004042 |
| 0x418d70 | 1 | 0x00004042 |
| 0x418f0c | 1 | 0x00004042 |
| 0x418e0c | 1 | 0x00004042 |

### `gk104_blcg/gpc_gcc_0`

| Address | Count | Value (written to Address + i*8) |
|---|---|---|
| 0x419020 | 1 | 0x00004042 |
| 0x419038 | 1 | 0x00000042 |

### `gk104_blcg/gpc_ffb_0`

| Address | Count | Value (written to Address + i*8) |
|---|---|---|
| 0x418898 | 1 | 0x00000042 |

### `gk104_blcg/gpc_tex_0`

| Address | Count | Value (written to Address + i*8) |
|---|---|---|
| 0x419a40 | 9 | 0x00004042 |
| 0x419acc | 1 | 0x00004047 |

### `gk104_blcg/gpc_poly_0`

| Address | Count | Value (written to Address + i*8) |
|---|---|---|
| 0x419868 | 1 | 0x00000042 |

### `gk104_blcg/gpc_l1c_0`

| Address | Count | Value (written to Address + i*8) |
|---|---|---|
| 0x419ccc | 3 | 0x00000042 |

### `gk104_blcg/gpc_unk_2`

| Address | Count | Value (written to Address + i*8) |
|---|---|---|
| 0x419c70 | 1 | 0x00004045 |

### `gk104_blcg/gpc_mp_0`

| Address | Count | Value (written to Address + i*8) |
|---|---|---|
| 0x419fd0 | 1 | 0x00004043 |
| 0x419fd8 | 1 | 0x00004049 |
| 0x419fe0 | 2 | 0x00004042 |
| 0x419ff0 | 1 | 0x00004046 |
| 0x419ff8 | 1 | 0x00004042 |

### `gk104_blcg/gpc_ppc_0`

| Address | Count | Value (written to Address + i*8) |
|---|---|---|
| 0x41be28 | 1 | 0x00000042 |
| 0x41bfe8 | 1 | 0x00004042 |
| 0x41bed0 | 1 | 0x00004042 |

### `gk104_blcg/rop_zrop_0`

| Address | Count | Value (written to Address + i*8) |
|---|---|---|
| 0x408810 | 2 | 0x00004042 |

### `gk104_blcg/rop_0`

| Address | Count | Value (written to Address + i*8) |
|---|---|---|
| 0x408a80 | 6 | 0x00004042 |

### `gk104_blcg/rop_crop_0`

| Address | Count | Value (written to Address + i*8) |
|---|---|---|
| 0x4089a8 | 1 | 0x00004042 |
| 0x4089b0 | 1 | 0x00000042 |
| 0x4089b8 | 1 | 0x00004042 |

### `gk104_blcg/pxbar_0`

| Address | Count | Value (written to Address + i*8) |
|---|---|---|
| 0x13c820 | 1 | 0x0001007f |
| 0x13cbe0 | 1 | 0x00000042 |

### `gk104/blcg/unk_0`

| Address | Count | Value (written to Address + i*8) |
|---|---|---|
| 0x100d10 | 1 | 0x0000c244 |
| 0x100d30 | 1 | 0x0000c242 |
| 0x100d3c | 1 | 0x00000242 |
| 0x100d48 | 1 | 0x00000242 |
| 0x100d1c | 1 | 0x00000042 |

### `gk104/blcg/vm_0`

| Address | Count | Value (written to Address + i*8) |
|---|---|---|
| 0x100c98 | 1 | 0x00000242 |

### `gk104/blcg/main_0`

| Address | Count | Value (written to Address + i*8) |
|---|---|---|
| 0x10f000 | 1 | 0x00000042 |
| 0x17e030 | 1 | 0x00000044 |
| 0x17e040 | 1 | 0x00000044 |

### `gk104/blcg/bcast_0`

| Address | Count | Value (written to Address + i*8) |
|---|---|---|
| 0x17ea60 | 4 | 0x00000044 |

### `gk110/fe_0`

| Address | Count | Pitch | Value |
|---|---|---|---|
| 0x40415c | 1 | 0x04 | 0x00000000 |
| 0x404170 | 1 | 0x04 | 0x00000000 |
| 0x4041b4 | 1 | 0x04 | 0x00000000 |

### `gk110/ds_0`

| Address | Count | Pitch | Value |
|---|---|---|---|
| 0x405844 | 1 | 0x04 | 0x00ffffff |
| 0x405850 | 1 | 0x04 | 0x00000000 |
| 0x405900 | 1 | 0x04 | 0x0000ff00 |
| 0x405908 | 1 | 0x04 | 0x00000000 |
| 0x405928 | 2 | 0x04 | 0x00000000 |

### `gk110/sked_0`

| Address | Count | Pitch | Value |
|---|---|---|---|
| 0x407010 | 1 | 0x04 | 0x00000000 |
| 0x407040 | 1 | 0x04 | 0x80440424 |
| 0x407048 | 1 | 0x04 | 0x0000000a |

### `gk110/cwd_0`

| Address | Count | Pitch | Value |
|---|---|---|---|
| 0x405b44 | 1 | 0x04 | 0x00000000 |
| 0x405b50 | 1 | 0x04 | 0x00000000 |

### `gk110/gpc_unk_1`

| Address | Count | Pitch | Value |
|---|---|---|---|
| 0x418d00 | 1 | 0x04 | 0x00000000 |
| 0x418d28 | 2 | 0x04 | 0x00000000 |
| 0x418f00 | 1 | 0x04 | 0x00000400 |
| 0x418f08 | 1 | 0x04 | 0x00000000 |
| 0x418f20 | 2 | 0x04 | 0x00000000 |
| 0x418e00 | 1 | 0x04 | 0x00000000 |
| 0x418e08 | 1 | 0x04 | 0x00000000 |
| 0x418e1c | 2 | 0x04 | 0x00000000 |

### `gk110/tex_0`

| Address | Count | Pitch | Value |
|---|---|---|---|
| 0x419ab0 | 1 | 0x04 | 0x00000000 |
| 0x419ac8 | 1 | 0x04 | 0x00000000 |
| 0x419ab8 | 1 | 0x04 | 0x000000e7 |
| 0x419aec | 1 | 0x04 | 0x00000000 |
| 0x419abc | 2 | 0x04 | 0x00000000 |
| 0x419ab4 | 1 | 0x04 | 0x00000000 |
| 0x419aa8 | 2 | 0x04 | 0x00000000 |

### `gk110/l1c_0`

| Address | Count | Pitch | Value |
|---|---|---|---|
| 0x419c98 | 1 | 0x04 | 0x00000000 |
| 0x419ca8 | 1 | 0x04 | 0x00000000 |
| 0x419cb0 | 1 | 0x04 | 0x01000000 |
| 0x419cb4 | 1 | 0x04 | 0x00000000 |
| 0x419cb8 | 1 | 0x04 | 0x00b08bea |
| 0x419c84 | 1 | 0x04 | 0x00010384 |
| 0x419cbc | 1 | 0x04 | 0x281b3646 |
| 0x419cc0 | 2 | 0x04 | 0x00000000 |
| 0x419c80 | 1 | 0x04 | 0x00020230 |
| 0x419ccc | 2 | 0x04 | 0x00000000 |

### `gk110/sm_0`

| Address | Count | Pitch | Value |
|---|---|---|---|
| 0x419e00 | 1 | 0x04 | 0x00000080 |
| 0x419ea0 | 1 | 0x04 | 0x00000000 |
| 0x419ee4 | 1 | 0x04 | 0x00000000 |
| 0x419ea4 | 1 | 0x04 | 0x00000100 |
| 0x419ea8 | 1 | 0x04 | 0x00000000 |
| 0x419eb4 | 1 | 0x04 | 0x00000000 |
| 0x419ebc | 2 | 0x04 | 0x00000000 |
| 0x419edc | 1 | 0x04 | 0x00000000 |
| 0x419f00 | 1 | 0x04 | 0x00000000 |
| 0x419ed0 | 1 | 0x04 | 0x00003234 |
| 0x419f74 | 1 | 0x04 | 0x00015555 |
| 0x419f80 | 4 | 0x04 | 0x00000000 |

### `gk110_blcg/sked_0`

| Address | Count | Value (written to Address + i*8) |
|---|---|---|
| 0x407000 | 1 | 0x00004041 |

### `gk110_blcg/gpc_gcc_0`

| Address | Count | Value (written to Address + i*8) |
|---|---|---|
| 0x419020 | 1 | 0x00000042 |
| 0x419038 | 1 | 0x00000042 |

### `gk110_blcg/gpc_l1c_0`

| Address | Count | Value (written to Address + i*8) |
|---|---|---|
| 0x419cd4 | 2 | 0x00004042 |

### `gk110_blcg/gpc_mp_0`

| Address | Count | Value (written to Address + i*8) |
|---|---|---|
| 0x419fd0 | 1 | 0x00004043 |
| 0x419fd8 | 1 | 0x00004049 |
| 0x419fe0 | 2 | 0x00004042 |
| 0x419ff0 | 1 | 0x00000046 |
| 0x419ff8 | 1 | 0x00004042 |
| 0x419f90 | 1 | 0x00004042 |

### `gk110_clkgate_slcg_main_0`

| Address | Count | Value (written to Address + i*8) |
|---|---|---|
| 0x4041f4 | 1 | 0x00000000 |
| 0x409894 | 1 | 0x00000000 |

### `gk110_clkgate_slcg_unk_0`

| Address | Count | Value (written to Address + i*8) |
|---|---|---|
| 0x406004 | 1 | 0x00000000 |

### `gk110_clkgate_slcg_sked_0`

| Address | Count | Value (written to Address + i*8) |
|---|---|---|
| 0x407004 | 1 | 0x00000000 |

### `gk110_clkgate_slcg_gpc_ctxctl_0`

| Address | Count | Value (written to Address + i*8) |
|---|---|---|
| 0x41a894 | 1 | 0x00000000 |

### `gk110_clkgate_slcg_gpc_unk_0`

| Address | Count | Value (written to Address + i*8) |
|---|---|---|
| 0x418504 | 1 | 0x00000000 |
| 0x41860c | 1 | 0x00000000 |
| 0x41868c | 1 | 0x00000000 |

### `gk110_clkgate_slcg_gpc_esetup_0`

| Address | Count | Value (written to Address + i*8) |
|---|---|---|
| 0x41882c | 1 | 0x00000000 |

### `gk110_clkgate_slcg_gpc_zcull_0`

| Address | Count | Value (written to Address + i*8) |
|---|---|---|
| 0x418974 | 1 | 0x00000000 |

### `gk110_clkgate_slcg_gpc_l1c_0`

| Address | Count | Value (written to Address + i*8) |
|---|---|---|
| 0x419cd8 | 2 | 0x00000000 |

### `gk110_clkgate_slcg_gpc_unk_1`

| Address | Count | Value (written to Address + i*8) |
|---|---|---|
| 0x419c74 | 1 | 0x00000000 |

### `gk110_clkgate_slcg_gpc_mp_0`

| Address | Count | Value (written to Address + i*8) |
|---|---|---|
| 0x419fd4 | 1 | 0x00004a4a |
| 0x419fdc | 1 | 0x00000014 |
| 0x419fe4 | 1 | 0x00000000 |
| 0x419ff4 | 1 | 0x00001724 |

### `gk110_clkgate_slcg_gpc_ppc_0`

| Address | Count | Value (written to Address + i*8) |
|---|---|---|
| 0x41be2c | 1 | 0x00000000 |

### `gk110_clkgate_slcg_pcounter_0`

| Address | Count | Value (written to Address + i*8) |
|---|---|---|
| 0x1be018 | 1 | 0x000001ff |
| 0x1bc018 | 1 | 0x000001ff |
| 0x1b8018 | 1 | 0x000001ff |
| 0x1b4124 | 1 | 0x00000000 |

### `gk110/blcg/unk_0`

| Address | Count | Value (written to Address + i*8) |
|---|---|---|
| 0x100d10 | 1 | 0x0000c242 |
| 0x100d30 | 1 | 0x0000c242 |
| 0x100d3c | 1 | 0x00000242 |
| 0x100d48 | 1 | 0x0000c242 |
| 0x100d1c | 1 | 0x00000042 |

### `gk110b/l1c_0`

| Address | Count | Pitch | Value |
|---|---|---|---|
| 0x419c98 | 1 | 0x04 | 0x00000000 |
| 0x419ca8 | 1 | 0x04 | 0x00000000 |
| 0x419cb0 | 1 | 0x04 | 0x09000000 |
| 0x419cb4 | 1 | 0x04 | 0x00000000 |
| 0x419cb8 | 1 | 0x04 | 0x00b08bea |
| 0x419c84 | 1 | 0x04 | 0x00010384 |
| 0x419cbc | 1 | 0x04 | 0x281b3646 |
| 0x419cc0 | 2 | 0x04 | 0x00000000 |
| 0x419c80 | 1 | 0x04 | 0x00020230 |
| 0x419ccc | 2 | 0x04 | 0x00000000 |

### `gk110b/sm_0`

| Address | Count | Pitch | Value |
|---|---|---|---|
| 0x419e00 | 1 | 0x04 | 0x00000080 |
| 0x419ea0 | 1 | 0x04 | 0x00000000 |
| 0x419ee4 | 1 | 0x04 | 0x00000000 |
| 0x419ea4 | 1 | 0x04 | 0x00000100 |
| 0x419ea8 | 1 | 0x04 | 0x00000000 |
| 0x419eb4 | 1 | 0x04 | 0x00000000 |
| 0x419ebc | 2 | 0x04 | 0x00000000 |
| 0x419edc | 1 | 0x04 | 0x00000000 |
| 0x419f00 | 1 | 0x04 | 0x00000000 |
| 0x419ed0 | 1 | 0x04 | 0x00002616 |
| 0x419f74 | 1 | 0x04 | 0x00015555 |
| 0x419f80 | 4 | 0x04 | 0x00000000 |

### `gk208/main_0`

| Address | Count | Pitch | Value |
|---|---|---|---|
| 0x400080 | 1 | 0x04 | 0x003083c2 |
| 0x400088 | 1 | 0x04 | 0x0001bfe7 |
| 0x40008c | 1 | 0x04 | 0x00000000 |
| 0x400090 | 1 | 0x04 | 0x00000030 |
| 0x40013c | 1 | 0x04 | 0x003901f7 |
| 0x400140 | 1 | 0x04 | 0x00000100 |
| 0x400144 | 1 | 0x04 | 0x00000000 |
| 0x400148 | 1 | 0x04 | 0x00000110 |
| 0x400138 | 1 | 0x04 | 0x00000000 |
| 0x400130 | 2 | 0x04 | 0x00000000 |
| 0x400124 | 1 | 0x04 | 0x00000002 |

### `gk208/ds_0`

| Address | Count | Pitch | Value |
|---|---|---|---|
| 0x405844 | 1 | 0x04 | 0x00ffffff |
| 0x405850 | 1 | 0x04 | 0x00000000 |
| 0x405900 | 1 | 0x04 | 0x00000000 |
| 0x405908 | 1 | 0x04 | 0x00000000 |
| 0x405928 | 2 | 0x04 | 0x00000000 |

### `gk208/gpc_unk_0`

| Address | Count | Pitch | Value |
|---|---|---|---|
| 0x418604 | 1 | 0x04 | 0x00000000 |
| 0x418680 | 1 | 0x04 | 0x00000000 |
| 0x418714 | 1 | 0x04 | 0x00000000 |
| 0x418384 | 2 | 0x04 | 0x00000000 |

### `gk208/setup_1`

| Address | Count | Pitch | Value |
|---|---|---|---|
| 0x4188c8 | 2 | 0x04 | 0x00000000 |
| 0x4188d0 | 1 | 0x04 | 0x00010000 |
| 0x4188d4 | 1 | 0x04 | 0x00000201 |

### `gk208/tex_0`

| Address | Count | Pitch | Value |
|---|---|---|---|
| 0x419ab0 | 1 | 0x04 | 0x00000000 |
| 0x419ac8 | 1 | 0x04 | 0x00000000 |
| 0x419ab8 | 1 | 0x04 | 0x000000e7 |
| 0x419abc | 2 | 0x04 | 0x00000000 |
| 0x419ab4 | 1 | 0x04 | 0x00000000 |
| 0x419aa8 | 2 | 0x04 | 0x00000000 |

### `gk208/l1c_0`

| Address | Count | Pitch | Value |
|---|---|---|---|
| 0x419c98 | 1 | 0x04 | 0x00000000 |
| 0x419ca8 | 1 | 0x04 | 0x00000000 |
| 0x419cb0 | 1 | 0x04 | 0x01000000 |
| 0x419cb4 | 1 | 0x04 | 0x00000000 |
| 0x419cb8 | 1 | 0x04 | 0x00b08bea |
| 0x419c84 | 1 | 0x04 | 0x00010384 |
| 0x419cbc | 1 | 0x04 | 0x281b3646 |
| 0x419cc0 | 2 | 0x04 | 0x00000000 |
| 0x419c80 | 1 | 0x04 | 0x00000230 |
| 0x419ccc | 2 | 0x04 | 0x00000000 |

