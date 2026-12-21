# NVE0 Kepler: PCI device IDs

Companion of [NVE0Kepler.md](NVE0Kepler.md), section "Scope and identification". Generated from the Linux nouveau product
name table (vendor 0x10de). The driver binds every NVIDIA display-class device and identifies the chip from PMC_BOOT_0, not from
the device ID; the ID is only used to pick a marketing name. The "Likely chip" column groups the IDs by the ID ranges NVIDIA
used for each die; the source does not state this mapping, so it is marked (unverified). Always read PMC_BOOT_0.

Subsystem names: where a board vendor sells a different product under the same device ID, the name depends on the PCI
subsystem vendor and subsystem device ID listed under the entry.

| Device ID | Product name | Likely chip |
|---|---|---|
| 0x0fc0 | GeForce GT 640 | GK107 (unverified) |
| 0x0fc1 | GeForce GT 640 | GK107 (unverified) |
| 0x0fc2 | GeForce GT 630 | GK107 (unverified) |
| 0x0fc6 | GeForce GTX 650 | GK107 (unverified) |
| 0x0fc8 | GeForce GT 740 | GK107 (unverified) |
| 0x0fc9 | GeForce GT 730 | GK107 (unverified) |
| 0x0fcd | GeForce GT 755M | GK107 (unverified) |
| 0x0fce | GeForce GT 640M LE | GK107 (unverified) |
| 0x0fd1 | GeForce GT 650M | GK107 (unverified) |
| 0x0fd2 | GeForce GT 640M | GK107 (unverified) |
| 0x0fd3 | GeForce GT 640M LE | GK107 (unverified) |
| 0x0fd4 | GeForce GTX 660M | GK107 (unverified) |
| 0x0fd5 | GeForce GT 650M | GK107 (unverified) |
| 0x0fd8 | GeForce GT 640M | GK107 (unverified) |
| 0x0fd9 | GeForce GT 645M | GK107 (unverified) |
| 0x0fdf | GeForce GT 740M | GK107 (unverified) |
| 0x0fe0 | GeForce GTX 660M | GK107 (unverified) |
| 0x0fe1 | GeForce GT 730M | GK107 (unverified) |
| 0x0fe2 | GeForce GT 745M | GK107 (unverified) |
| 0x0fe3 | GeForce GT 745M | GK107 (unverified) |
| 0x0fe4 | GeForce GT 750M | GK107 (unverified) |
| 0x0fe9 | GeForce GT 750M | GK107 (unverified) |
| 0x0fea | GeForce GT 755M | GK107 (unverified) |
| 0x0fec | GeForce 710A | GK107 (unverified) |
| 0x0fef | GRID K340 | GK107 (unverified) |
| 0x0ff2 | GRID K1 | GK107 (unverified) |
| 0x0ff3 | Quadro K420 | GK107 (unverified) |
| 0x0ff6 | Quadro K1100M | GK107 (unverified) |
| 0x0ff8 | Quadro K500M | GK107 (unverified) |
| 0x0ff9 | Quadro K2000D | GK107 (unverified) |
| 0x0ffa | Quadro K600 | GK107 (unverified) |
| 0x0ffb | Quadro K2000M | GK107 (unverified) |
| 0x0ffc | Quadro K1000M | GK107 (unverified) |
| 0x0ffd | NVS 510 | GK107 (unverified) |
| 0x0ffe | Quadro K2000 | GK107 (unverified) |
| 0x0fff | Quadro 410 | GK107 (unverified) |
| 0x1001 | GeForce GTX TITAN Z | GK110/GK110B (unverified) |
| 0x1004 | GeForce GTX 780 | GK110/GK110B (unverified) |
| 0x1005 | GeForce GTX TITAN | GK110/GK110B (unverified) |
| 0x1007 | GeForce GTX 780 | GK110/GK110B (unverified) |
| 0x1008 | GeForce GTX 780 Ti | GK110/GK110B (unverified) |
| 0x100a | GeForce GTX 780 Ti | GK110/GK110B (unverified) |
| 0x100c | GeForce GTX TITAN Black | GK110/GK110B (unverified) |
| 0x1021 | Tesla K20Xm | GK110/GK110B (unverified) |
| 0x1022 | Tesla K20c | GK110/GK110B (unverified) |
| 0x1023 | Tesla K40m | GK110/GK110B (unverified) |
| 0x1024 | Tesla K40c | GK110/GK110B (unverified) |
| 0x1026 | Tesla K20s | GK110/GK110B (unverified) |
| 0x1027 | Tesla K40st | GK110/GK110B (unverified) |
| 0x1028 | Tesla K20m | GK110/GK110B (unverified) |
| 0x1029 | Tesla K40s | GK110/GK110B (unverified) |
| 0x102a | Tesla K40t | GK110/GK110B (unverified) |
| 0x102d | Tesla K80 | GK110/GK110B (unverified) |
| 0x103a | Quadro K6000 | GK110/GK110B (unverified) |
| 0x103c | Quadro K5200 | GK110/GK110B (unverified) |
| 0x1180 | GeForce GTX 680 | GK104 (unverified) |
| 0x1183 | GeForce GTX 660 Ti | GK104 (unverified) |
| 0x1184 | GeForce GTX 770 | GK104 (unverified) |
| 0x1185 | GeForce GTX 660 | GK104 (unverified) |
| 0x1187 | GeForce GTX 760 | GK104 (unverified) |
| 0x1188 | GeForce GTX 690 | GK104 (unverified) |
| 0x1189 | GeForce GTX 670 | GK104 (unverified) |
| 0x118a | GRID K520 | GK104 (unverified) |
| 0x118e | GeForce GTX 760 (192-bit) | GK104 (unverified) |
| 0x118f | Tesla K10 | GK104 (unverified) |
| 0x1193 | GeForce GTX 760 Ti OEM | GK104 (unverified) |
| 0x1194 | Tesla K8 | GK104 (unverified) |
| 0x1195 | GeForce GTX 660 | GK104 (unverified) |
| 0x1198 | GeForce GTX 880M | GK104 (unverified) |
| 0x1199 | GeForce GTX 870M | GK104 (unverified) |
| 0x119a | GeForce GTX 860M | GK104 (unverified) |
| 0x119d | GeForce GTX 775M | GK104 (unverified) |
| 0x119e | GeForce GTX 780M | GK104 (unverified) |
| 0x119f | GeForce GTX 780M | GK104 (unverified) |
| 0x11a0 | GeForce GTX 680M | GK104 (unverified) |
| 0x11a1 | GeForce GTX 670MX | GK104 (unverified) |
| 0x11a2 | GeForce GTX 675MX | GK104 (unverified) |
| 0x11a3 | GeForce GTX 680MX | GK104 (unverified) |
| 0x11a7 | GeForce GTX 675MX | GK104 (unverified) |
| 0x11b4 | Quadro K4200 | GK104 (unverified) |
| 0x11b6 | Quadro K3100M | GK104 (unverified) |
| 0x11b7 | Quadro K4100M | GK104 (unverified) |
| 0x11b8 | Quadro K5100M | GK104 (unverified) |
| 0x11ba | Quadro K5000 | GK104 (unverified) |
| 0x11bc | Quadro K5000M | GK104 (unverified) |
| 0x11bd | Quadro K4000M | GK104 (unverified) |
| 0x11be | Quadro K3000M | GK104 (unverified) |
| 0x11bf | GRID K2 | GK104 (unverified) |
| 0x11c0 | GeForce GTX 660 | GK106 (unverified) |
| 0x11c2 | GeForce GTX 650 Ti BOOST | GK106 (unverified) |
| 0x11c3 | GeForce GTX 650 Ti | GK106 (unverified) |
| 0x11c4 | GeForce GTX 645 | GK106 (unverified) |
| 0x11c5 | GeForce GT 740 | GK106 (unverified) |
| 0x11c6 | GeForce GTX 650 Ti | GK106 (unverified) |
| 0x11c8 | GeForce GTX 650 | GK106 (unverified) |
| 0x11cb | GeForce GT 740 | GK106 (unverified) |
| 0x11e0 | GeForce GTX 770M | GK106 (unverified) |
| 0x11e1 | GeForce GTX 765M | GK106 (unverified) |
| 0x11e2 | GeForce GTX 765M | GK106 (unverified) |
| 0x11e3 | GeForce GTX 760M | GK106 (unverified) |
| 0x11fa | Quadro K4000 | GK106 (unverified) |
| 0x11fc | Quadro K2100M | GK106 (unverified) |
| 0x1280 | GeForce GT 635 | GK208/GK208B (unverified) |
| 0x1281 | GeForce GT 710 | GK208/GK208B (unverified) |
| 0x1282 | GeForce GT 640 | GK208/GK208B (unverified) |
| 0x1284 | GeForce GT 630 | GK208/GK208B (unverified) |
| 0x1286 | GeForce GT 720 | GK208/GK208B (unverified) |
| 0x1287 | GeForce GT 730 | GK208/GK208B (unverified) |
| 0x1288 | GeForce GT 720 | GK208/GK208B (unverified) |
| 0x1289 | GeForce GT 710 | GK208/GK208B (unverified) |
| 0x1290 | GeForce GT 730M | GK208/GK208B (unverified) |
| 0x1291 | GeForce GT 735M | GK208/GK208B (unverified) |
| 0x1292 | GeForce GT 740M | GK208/GK208B (unverified) |
| 0x1293 | GeForce GT 730M | GK208/GK208B (unverified) |
| 0x1295 | GeForce 710M | GK208/GK208B (unverified) |
| 0x1296 | GeForce 825M | GK208/GK208B (unverified) |
| 0x1298 | GeForce GT 720M | GK208/GK208B (unverified) |
| 0x1299 | GeForce 920M | GK208/GK208B (unverified) |
| 0x129a | GeForce 910M | GK208/GK208B (unverified) |
| 0x12b9 | Quadro K610M | GK208/GK208B (unverified) |
| 0x12ba | Quadro K510M | GK208/GK208B (unverified) |

## Subsystem-specific names

### 0x0fd2 (GeForce GT 640M)

| Subsystem vendor | Subsystem device | Product name |
|---|---|---|
| 0x1028 | 0x0595 | GeForce GT 640M LE |
| 0x1028 | 0x05b2 | GeForce GT 640M LE |

### 0x0fe3 (GeForce GT 745M)

| Subsystem vendor | Subsystem device | Product name |
|---|---|---|
| 0x103c | 0x2b16 | GeForce GT 745A |
| 0x17aa | 0x3675 | GeForce GT 745A |

### 0x1185 (GeForce GTX 660)

| Subsystem vendor | Subsystem device | Product name |
|---|---|---|
| 0x10de | 0x106f | GeForce GTX 760 |

### 0x1189 (GeForce GTX 670)

| Subsystem vendor | Subsystem device | Product name |
|---|---|---|
| 0x10de | 0x1074 | GeForce GTX 760 Ti OEM |

### 0x1199 (GeForce GTX 870M)

| Subsystem vendor | Subsystem device | Product name |
|---|---|---|
| 0x1458 | 0xd001 | GeForce GTX 760 |

### 0x11e3 (GeForce GTX 760M)

| Subsystem vendor | Subsystem device | Product name |
|---|---|---|
| 0x17aa | 0x3683 | GeForce GTX 760A |

### 0x1290 (GeForce GT 730M)

| Subsystem vendor | Subsystem device | Product name |
|---|---|---|
| 0x103c | 0x2afa | GeForce 730A |

### 0x1292 (GeForce GT 740M)

| Subsystem vendor | Subsystem device | Product name |
|---|---|---|
| 0x17aa | 0x3675 | GeForce GT 740A |
| 0x17aa | 0x367c | GeForce GT 740A |
| 0x17aa | 0x3684 | GeForce GT 740A |

### 0x1295 (GeForce 710M)

| Subsystem vendor | Subsystem device | Product name |
|---|---|---|
| 0x103c | 0x2b0d | GeForce 710A |
| 0x103c | 0x2b0f | GeForce 710A |
| 0x103c | 0x2b20 | GeForce 810A |
| 0x103c | 0x2b21 | GeForce 810A |

### 0x1299 (GeForce 920M)

| Subsystem vendor | Subsystem device | Product name |
|---|---|---|
| 0x17aa | 0x369b | GeForce 920A |

