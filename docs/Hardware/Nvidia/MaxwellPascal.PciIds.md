# Maxwell and Pascal: PCI device IDs

Companion of [MaxwellPascal.md](MaxwellPascal.md), section "Scope and identification". Two sources:

1. The Linux nouveau product-name table (vendor 0x10de), device IDs 0x1340 to 0x17ff, first section below. That table stops
   at Maxwell and lists no Pascal device IDs.
2. NVIDIA's released-name table carried by Mesa, which also lists the Pascal products (section "NVIDIA name table" at the
   end).

The driver binds every NVIDIA display-class device and identifies the chip from PMC_BOOT_0, never from the device ID; the ID
only selects a marketing name. The "Likely chip" columns group IDs by the ranges NVIDIA used for each die; neither source
states this mapping, so it is marked (unverified). Always read PMC_BOOT_0.

## nouveau name table

| Device ID | Product name | Likely chip |
|---|---|---|
| 0x1340 | GeForce 830M | GM108 (unverified) |
| 0x1341 | GeForce 840M | GM108 (unverified) |
| 0x1344 | GeForce 845M | GM108 (unverified) |
| 0x1346 | GeForce 930M | GM108 (unverified) |
| 0x1347 | GeForce 940M | GM108 (unverified) |
| 0x137a | (name from subsystem only) | GM107 (unverified) |
| 0x137d | (name from subsystem only) | GM107 (unverified) |
| 0x1380 | GeForce GTX 750 Ti | GM107 (unverified) |
| 0x1381 | GeForce GTX 750 | GM107 (unverified) |
| 0x1382 | GeForce GTX 745 | GM107 (unverified) |
| 0x1390 | GeForce 845M | GM107 (unverified) |
| 0x1391 | GeForce GTX 850M | GM107 (unverified) |
| 0x1392 | GeForce GTX 860M | GM107 (unverified) |
| 0x1393 | GeForce 840M | GM107 (unverified) |
| 0x1398 | GeForce 845M | GM107 (unverified) |
| 0x139a | GeForce GTX 950M | GM107 (unverified) |
| 0x139b | GeForce GTX 960M | GM107 (unverified) |
| 0x139c | GeForce 940M | GM107 (unverified) |
| 0x13b3 | Quadro K2200M | GM107 (unverified) |
| 0x13ba | Quadro K2200 | GM107 (unverified) |
| 0x13bb | Quadro K620 | GM107 (unverified) |
| 0x13bc | Quadro K1200 | GM107 (unverified) |
| 0x13c0 | GeForce GTX 980 | GM204 (unverified) |
| 0x13c2 | GeForce GTX 970 | GM204 (unverified) |
| 0x13d7 | GeForce GTX 980M | GM204 (unverified) |
| 0x13d8 | GeForce GTX 970M | GM204 (unverified) |
| 0x13d9 | GeForce GTX 965M | GM204 (unverified) |
| 0x1401 | GeForce GTX 960 | GM206 (unverified) |
| 0x1617 | GeForce GTX 980M | GM204 (unverified) |
| 0x1618 | GeForce GTX 970M | GM204 (unverified) |
| 0x1619 | GeForce GTX 965M | GM204 (unverified) |
| 0x17c2 | GeForce GTX TITAN X | GM200 (unverified) |
| 0x17c8 | GeForce GTX 980 Ti | GM200 (unverified) |
| 0x17f0 | Quadro M6000 | GM200 (unverified) |

## Names chosen by subsystem ID

Where a board vendor sells a different product under the same device ID, the name depends on the PCI subsystem vendor
and subsystem device.

| Device ID | Subsystem vendor | Subsystem device | Product name |
|---|---|---|---|
| 0x1340 | 0x103c | 0x2b2b | GeForce 830A |
| 0x1341 | 0x17aa | 0x3697 | GeForce 840A |
| 0x1341 | 0x17aa | 0x3699 | GeForce 840A |
| 0x1341 | 0x17aa | 0x369c | GeForce 840A |
| 0x1341 | 0x17aa | 0x36af | GeForce 840A |
| 0x1346 | 0x17aa | 0x30ba | GeForce 930A |
| 0x1346 | 0x17aa | 0x362c | GeForce 930A |
| 0x1347 | 0x17aa | 0x36b9 | GeForce 940A |
| 0x1347 | 0x17aa | 0x36ba | GeForce 940A |
| 0x137a | 0x17aa | 0x2225 | Quadro K620M |
| 0x137d | 0x17aa | 0x3699 | GeForce 940A |
| 0x1391 | 0x17aa | 0x3697 | GeForce GTX 850A |
| 0x1392 | 0x1028 | 0x066a | GeForce GPU |
| 0x1392 | 0x1043 | 0x861e | GeForce GTX 750 Ti |
| 0x139a | 0x17aa | 0x36b9 | GeForce GTX 950A |
| 0x139b | 0x1028 | 0x06a3 | GeForce GTX 860M |
| 0x139b | 0x19da | 0xc248 | GeForce GTX 750 Ti |

## NVIDIA name table (Maxwell and Pascal)

Generated from NVIDIA's released-name table that Mesa carries (`src/nouveau/headers/nvidia/g_nv_name_released.h`), restricted to device
IDs 0x1340..0x1d7f, the range in which the Maxwell and Pascal products lie (0x1d80 and later belong to Volta and newer; the exact
boundaries are unverified). 147 base entries (subsystem 0) and 162 subsystem-specific entries; the counts match the source table for this
range. The table gives names only. The "Likely chip" column is derived from the device-ID ranges NVIDIA used for each die and is not
stated by the source (unverified); identify the chip from PMC_BOOT_0.

| Device ID | Product name | Likely chip |
|---|---|---|
| 0x1340 | NVIDIA GeForce 830M | GM108 (unverified) |
| 0x1341 | NVIDIA GeForce 840M | GM108 (unverified) |
| 0x1344 | NVIDIA GeForce 845M | GM108 (unverified) |
| 0x1346 | NVIDIA GeForce 930M | GM108 (unverified) |
| 0x1347 | NVIDIA GeForce 940M | GM108 (unverified) |
| 0x1348 | NVIDIA GeForce 945M | GM108 (unverified) |
| 0x1349 | NVIDIA GeForce 930M | GM108 (unverified) |
| 0x134b | NVIDIA GeForce 940MX | GM108 (unverified) |
| 0x134d | NVIDIA GeForce 940MX | GM108 (unverified) |
| 0x134e | NVIDIA GeForce 930MX | GM108 (unverified) |
| 0x134f | NVIDIA GeForce 920MX | GM108 (unverified) |
| 0x137a | NVIDIA N15M-Q3 | GM108 (unverified) |
| 0x137b | Quadro M520 | GM108 (unverified) |
| 0x1380 | NVIDIA GeForce GTX 750 Ti | GM107 (unverified) |
| 0x1381 | NVIDIA GeForce GTX 750 | GM107 (unverified) |
| 0x1382 | NVIDIA GeForce GTX 745 | GM107 (unverified) |
| 0x1390 | NVIDIA GeForce 845M | GM107 (unverified) |
| 0x1391 | NVIDIA GeForce GTX 850M | GM107 (unverified) |
| 0x1392 | NVIDIA GeForce GTX 860M | GM107 (unverified) |
| 0x1393 | NVIDIA GeForce 840M | GM107 (unverified) |
| 0x1398 | NVIDIA GeForce 845M | GM107 (unverified) |
| 0x1399 | NVIDIA GeForce 945M | GM107 (unverified) |
| 0x139a | NVIDIA GeForce GTX 950M | GM107 (unverified) |
| 0x139b | NVIDIA GeForce GTX 960M | GM107 (unverified) |
| 0x139c | NVIDIA GeForce 940M | GM107 (unverified) |
| 0x139d | NVIDIA GeForce GTX 750 Ti | GM107 (unverified) |
| 0x13b0 | Quadro M2000M | GM107 (unverified) |
| 0x13b1 | Quadro M1000M | GM107 (unverified) |
| 0x13b2 | Quadro M600M | GM107 (unverified) |
| 0x13b3 | Quadro K2200M | GM107 (unverified) |
| 0x13b4 | Quadro M620 | GM107 (unverified) |
| 0x13b6 | Quadro M1200 | GM107 (unverified) |
| 0x13b9 | NVS 810 | GM107 (unverified) |
| 0x13ba | Quadro K2200 | GM107 (unverified) |
| 0x13bb | Quadro K620 | GM107 (unverified) |
| 0x13bc | Quadro K1200 | GM107 (unverified) |
| 0x13c0 | NVIDIA GeForce GTX 980 | GM204 (unverified) |
| 0x13c2 | NVIDIA GeForce GTX 970 | GM204 (unverified) |
| 0x13d7 | NVIDIA GeForce GTX 980M | GM204 (unverified) |
| 0x13d8 | NVIDIA GeForce GTX 970M | GM204 (unverified) |
| 0x13d9 | NVIDIA GeForce GTX 965M | GM204 (unverified) |
| 0x13da | NVIDIA GeForce GTX 980 | GM204 (unverified) |
| 0x13f0 | Quadro M5000 | GM204 (unverified) |
| 0x13f1 | Quadro M4000 | GM204 (unverified) |
| 0x13f2 | Tesla M60 | GM204 (unverified) |
| 0x13f3 | Tesla M6 | GM204 (unverified) |
| 0x13f8 | Quadro M5000M | GM204 (unverified) |
| 0x13f9 | Quadro M4000M | GM204 (unverified) |
| 0x13fa | Quadro M3000M | GM204 (unverified) |
| 0x13fb | Quadro M5500 | GM204 (unverified) |
| 0x1401 | NVIDIA GeForce GTX 960 | GM206 (unverified) |
| 0x1402 | NVIDIA GeForce GTX 950 | GM206 (unverified) |
| 0x1406 | NVIDIA GeForce GTX 960 | GM206 (unverified) |
| 0x1407 | NVIDIA GeForce GTX 750 | GM206 (unverified) |
| 0x1427 | NVIDIA GeForce GTX 965M | GM206 (unverified) |
| 0x1430 | Quadro M2000 | GM206 (unverified) |
| 0x1431 | Tesla M4 | GM206 (unverified) |
| 0x1436 | Quadro M2200 | GM206 (unverified) |
| 0x15f0 | Quadro GP100 | GP100 (unverified) |
| 0x15f7 | Tesla P100-PCIE-12GB | GP100 (unverified) |
| 0x15f8 | Tesla P100-PCIE-16GB | GP100 (unverified) |
| 0x15f9 | Tesla P100-SXM2-16GB | GP100 (unverified) |
| 0x1617 | NVIDIA GeForce GTX 980M | GM204 (unverified) |
| 0x1618 | NVIDIA GeForce GTX 970M | GM204 (unverified) |
| 0x1619 | NVIDIA GeForce GTX 965M | GM204 (unverified) |
| 0x161a | NVIDIA GeForce GTX 980 | GM204 (unverified) |
| 0x1667 | NVIDIA GeForce GTX 965M | GM204 (unverified) |
| 0x174d | NVIDIA GeForce MX130 | GM108 (unverified) |
| 0x174e | NVIDIA GeForce MX110 | GM108 (unverified) |
| 0x179c | NVIDIA GeForce 940MX | GM108 (unverified) |
| 0x17c2 | NVIDIA GeForce GTX TITAN X | GM200 (unverified) |
| 0x17c8 | NVIDIA GeForce GTX 980 Ti | GM200 (unverified) |
| 0x17f0 | Quadro M6000 | GM200 (unverified) |
| 0x17f1 | Quadro M6000 24GB | GM200 (unverified) |
| 0x17fd | Tesla M40 | GM200 (unverified) |
| 0x1b00 | NVIDIA TITAN X (Pascal) | GP102 (unverified) |
| 0x1b02 | NVIDIA TITAN Xp | GP102 (unverified) |
| 0x1b06 | NVIDIA GeForce GTX 1080 Ti | GP102 (unverified) |
| 0x1b30 | Quadro P6000 | GP102 (unverified) |
| 0x1b38 | Tesla P40 | GP102 (unverified) |
| 0x1b80 | NVIDIA GeForce GTX 1080 | GP104 (unverified) |
| 0x1b81 | NVIDIA GeForce GTX 1070 | GP104 (unverified) |
| 0x1b82 | NVIDIA GeForce GTX 1070 Ti | GP104 (unverified) |
| 0x1b83 | NVIDIA GeForce GTX 1060 6GB | GP104 (unverified) |
| 0x1b84 | NVIDIA GeForce GTX 1060 3GB | GP104 (unverified) |
| 0x1b87 | NVIDIA P104-100 | GP104 (unverified) |
| 0x1ba0 | NVIDIA GeForce GTX 1080 | GP104 (unverified) |
| 0x1ba1 | NVIDIA GeForce GTX 1070 | GP104 (unverified) |
| 0x1ba2 | NVIDIA GeForce GTX 1070 | GP104 (unverified) |
| 0x1bb0 | Quadro P5000 | GP104 (unverified) |
| 0x1bb1 | Quadro P4000 | GP104 (unverified) |
| 0x1bb4 | Tesla P6 | GP104 (unverified) |
| 0x1bb5 | Quadro P5200 | GP104 (unverified) |
| 0x1bb6 | Quadro P5000 | GP104 (unverified) |
| 0x1bb7 | Quadro P4000 | GP104 (unverified) |
| 0x1bb8 | Quadro P3000 | GP104 (unverified) |
| 0x1bb9 | Quadro P4200 | GP104 (unverified) |
| 0x1bbb | Quadro P3200 | GP104 (unverified) |
| 0x1bc7 | NVIDIA P104-101 | GP104 (unverified) |
| 0x1be0 | NVIDIA GeForce GTX 1080 | GP104 (unverified) |
| 0x1be1 | NVIDIA GeForce GTX 1070 | GP104 (unverified) |
| 0x1c02 | NVIDIA GeForce GTX 1060 3GB | GP106 (unverified) |
| 0x1c03 | NVIDIA GeForce GTX 1060 6GB | GP106 (unverified) |
| 0x1c04 | NVIDIA GeForce GTX 1060 5GB | GP106 (unverified) |
| 0x1c06 | NVIDIA GeForce GTX 1060 6GB | GP106 (unverified) |
| 0x1c07 | NVIDIA P106-100 | GP106 (unverified) |
| 0x1c09 | NVIDIA P106-090 | GP106 (unverified) |
| 0x1c20 | NVIDIA GeForce GTX 1060 | GP106 (unverified) |
| 0x1c21 | NVIDIA GeForce GTX 1050 Ti | GP106 (unverified) |
| 0x1c22 | NVIDIA GeForce GTX 1050 | GP106 (unverified) |
| 0x1c23 | NVIDIA GeForce GTX 1060 | GP106 (unverified) |
| 0x1c30 | Quadro P2000 | GP106 (unverified) |
| 0x1c31 | Quadro P2200 | GP106 (unverified) |
| 0x1c60 | NVIDIA GeForce GTX 1060 | GP106 (unverified) |
| 0x1c61 | NVIDIA GeForce GTX 1050 Ti | GP106 (unverified) |
| 0x1c62 | NVIDIA GeForce GTX 1050 | GP106 (unverified) |
| 0x1c81 | NVIDIA GeForce GTX 1050 | GP107 (unverified) |
| 0x1c82 | NVIDIA GeForce GTX 1050 Ti | GP107 (unverified) |
| 0x1c83 | NVIDIA GeForce GTX 1050 | GP107 (unverified) |
| 0x1c8c | NVIDIA GeForce GTX 1050 Ti | GP107 (unverified) |
| 0x1c8d | NVIDIA GeForce GTX 1050 | GP107 (unverified) |
| 0x1c8f | NVIDIA GeForce GTX 1050 Ti | GP107 (unverified) |
| 0x1c90 | NVIDIA GeForce MX150 | GP107 (unverified) |
| 0x1c91 | NVIDIA GeForce GTX 1050 | GP107 (unverified) |
| 0x1c92 | NVIDIA GeForce GTX 1050 | GP107 (unverified) |
| 0x1c94 | NVIDIA GeForce MX350 | GP107 (unverified) |
| 0x1c96 | NVIDIA GeForce MX350 | GP107 (unverified) |
| 0x1cb1 | Quadro P1000 | GP107 (unverified) |
| 0x1cb2 | Quadro P600 | GP107 (unverified) |
| 0x1cb3 | Quadro P400 | GP107 (unverified) |
| 0x1cb6 | Quadro P620 | GP107 (unverified) |
| 0x1cba | Quadro P2000 | GP107 (unverified) |
| 0x1cbb | Quadro P1000 | GP107 (unverified) |
| 0x1cbc | Quadro P600 | GP107 (unverified) |
| 0x1cbd | Quadro P620 | GP107 (unverified) |
| 0x1cfa | Quadro P2000 | GP107 (unverified) |
| 0x1cfb | Quadro P1000 | GP107 (unverified) |
| 0x1d01 | NVIDIA GeForce GT 1030 | GP108 (unverified) |
| 0x1d02 | NVIDIA GeForce GT 1010 | GP108 (unverified) |
| 0x1d10 | NVIDIA GeForce MX150 | GP108 (unverified) |
| 0x1d11 | NVIDIA GeForce MX230 | GP108 (unverified) |
| 0x1d12 | NVIDIA GeForce MX150 | GP108 (unverified) |
| 0x1d13 | NVIDIA GeForce MX250 | GP108 (unverified) |
| 0x1d16 | NVIDIA GeForce MX330 | GP108 (unverified) |
| 0x1d33 | Quadro P500 | GP108 (unverified) |
| 0x1d34 | Quadro P520 | GP108 (unverified) |
| 0x1d52 | NVIDIA GeForce MX250 | GP108 (unverified) |

Subsystem-specific names from the same table:

| Device ID | Subsystem vendor | Subsystem device | Product name |
|---|---|---|---|
| 0x1340 | 0x103c | 0x2b2b | NVIDIA GeForce 830A |
| 0x1341 | 0x17aa | 0x3697 | NVIDIA GeForce 840A |
| 0x1341 | 0x17aa | 0x3699 | NVIDIA GeForce 840A |
| 0x1341 | 0x17aa | 0x369c | NVIDIA GeForce 840A |
| 0x1341 | 0x17aa | 0x36af | NVIDIA GeForce 840A |
| 0x1346 | 0x17aa | 0x30ba | NVIDIA GeForce 930A |
| 0x1346 | 0x17aa | 0x362c | NVIDIA GeForce 930A |
| 0x1346 | 0x17aa | 0x362f | NVIDIA GeForce 930A |
| 0x1346 | 0x17aa | 0x3636 | NVIDIA GeForce 930A |
| 0x1347 | 0x17aa | 0x36b9 | NVIDIA GeForce 940A |
| 0x1347 | 0x17aa | 0x36ba | NVIDIA GeForce 940A |
| 0x1348 | 0x103c | 0x2b5c | NVIDIA GeForce 945A |
| 0x1349 | 0x17aa | 0x3124 | NVIDIA GeForce 930A |
| 0x1349 | 0x17aa | 0x364b | NVIDIA GeForce 930A |
| 0x1349 | 0x17aa | 0x36c3 | NVIDIA GeForce 930A |
| 0x1349 | 0x17aa | 0x36d1 | NVIDIA GeForce 930A |
| 0x1349 | 0x17aa | 0x36d8 | NVIDIA GeForce 930A |
| 0x137a | 0x17aa | 0x2225 | Quadro K620M |
| 0x137a | 0x17aa | 0x2232 | Quadro M500M |
| 0x137a | 0x17aa | 0x505a | Quadro M500M |
| 0x1391 | 0x17aa | 0x3697 | NVIDIA GeForce GTX 850A |
| 0x1392 | 0x1028 | 0x066a | NVIDIA GeForce GPU |
| 0x1392 | 0x1043 | 0x861e | NVIDIA GeForce GTX 750 Ti |
| 0x1392 | 0x1043 | 0x86d9 | NVIDIA GeForce GTX 750 Ti |
| 0x139a | 0x17aa | 0x362c | NVIDIA GeForce GTX 950A |
| 0x139a | 0x17aa | 0x362f | NVIDIA GeForce GTX 950A |
| 0x139a | 0x17aa | 0x363f | NVIDIA GeForce GTX 950A |
| 0x139a | 0x17aa | 0x3640 | NVIDIA GeForce GTX 950A |
| 0x139a | 0x17aa | 0x3647 | NVIDIA GeForce GTX 950A |
| 0x139a | 0x17aa | 0x36b9 | NVIDIA GeForce GTX 950A |
| 0x139b | 0x1025 | 0x107a | NVIDIA GeForce GTX 750 Ti |
| 0x139b | 0x1028 | 0x06a3 | NVIDIA GeForce GTX 860M |
| 0x139b | 0x103c | 0x2b4c | NVIDIA GeForce GTX 960A |
| 0x139b | 0x17aa | 0x3649 | NVIDIA GeForce GTX 750Ti |
| 0x139b | 0x17aa | 0x36bf | NVIDIA GeForce GTX 960A |
| 0x139b | 0x19da | 0xc248 | NVIDIA GeForce GTX 750 Ti |
| 0x139b | 0x1afa | 0x8a75 | NVIDIA GeForce GTX 750Ti |
| 0x13bc | 0x15c3 | 0x1140 | EIZO Quadro MED-XN50LP |
| 0x13d8 | 0x1462 | 0x1198 | NVIDIA GeForce GTX 960 |
| 0x13d8 | 0x1462 | 0x1199 | NVIDIA GeForce GTX 960 |
| 0x13d8 | 0x19da | 0xb282 | NVIDIA GeForce GTX 960 |
| 0x13d8 | 0x19da | 0xb284 | NVIDIA GeForce GTX 960 |
| 0x13d8 | 0x19da | 0xb286 | NVIDIA GeForce GTX 960 |
| 0x13f1 | 0x15c3 | 0x1153 | EIZO Quadro MED-XN90 |
| 0x13f8 | 0x10de | 0x11dd | Quadro M5000 SE |
| 0x13fa | 0x10de | 0x11c9 | Quadro M3000 SE |
| 0x1427 | 0x1458 | 0xd003 | NVIDIA GeForce GTX 950 |
| 0x1430 | 0x15c3 | 0x1190 | EIZO Quadro MED-XN70 |
| 0x17fd | 0x10de | 0x1173 | Tesla M40 24GB |
| 0x1b02 | 0x10de | 0x123e | NVIDIA TITAN Xp COLLECTORS EDITION |
| 0x1b02 | 0x10de | 0x123f | NVIDIA TITAN Xp COLLECTORS EDITION |
| 0x1ba0 | 0x1028 | 0x0887 | NVIDIA GeForce GTX 1080 with Max-Q Design |
| 0x1ba1 | 0x1028 | 0x08a1 | NVIDIA GeForce GTX 1070 with Max-Q Design |
| 0x1ba1 | 0x1028 | 0x08a2 | NVIDIA GeForce GTX 1070 with Max-Q Design |
| 0x1ba1 | 0x1043 | 0x1cce | NVIDIA GeForce GTX 1070 with Max-Q Design |
| 0x1ba1 | 0x1458 | 0x1651 | NVIDIA GeForce GTX 1070 with Max-Q Design |
| 0x1ba1 | 0x1458 | 0x1653 | NVIDIA GeForce GTX 1070 with Max-Q Design |
| 0x1ba1 | 0x1462 | 0x11e8 | NVIDIA GeForce GTX 1070 with Max-Q Design |
| 0x1ba1 | 0x1462 | 0x11e9 | NVIDIA GeForce GTX 1070 with Max-Q Design |
| 0x1ba1 | 0x1462 | 0x1225 | NVIDIA GeForce GTX 1070 with Max-Q Design |
| 0x1ba1 | 0x1462 | 0x1226 | NVIDIA GeForce GTX 1070 with Max-Q Design |
| 0x1ba1 | 0x1462 | 0x1227 | NVIDIA GeForce GTX 1070 with Max-Q Design |
| 0x1ba1 | 0x1558 | 0x9501 | NVIDIA GeForce GTX 1070 with Max-Q Design |
| 0x1ba1 | 0x1558 | 0x95e1 | NVIDIA GeForce GTX 1070 with Max-Q Design |
| 0x1ba1 | 0x1a58 | 0x2000 | NVIDIA GeForce GTX 1070 with Max-Q Design |
| 0x1ba1 | 0x1d05 | 0x1032 | NVIDIA GeForce GTX 1070 with Max-Q Design |
| 0x1bb1 | 0x15c3 | 0x11a3 | EIZO Quadro MED-XN91 |
| 0x1bb3 | 0x10de | 0x11d8 | Tesla P4 |
| 0x1bb3 | 0x10de | 0x11e0 | Tesla P4 |
| 0x1bb5 | 0x17aa | 0x2268 | Quadro P5200 with Max-Q Design |
| 0x1bb5 | 0x17aa | 0x2269 | Quadro P5200 with Max-Q Design |
| 0x1bb7 | 0x1462 | 0x11e9 | Quadro P4000 with Max-Q Design |
| 0x1bb7 | 0x1558 | 0x9501 | Quadro P4000 with Max-Q Design |
| 0x1bb9 | 0x1558 | 0x95e1 | Quadro P4200 with Max-Q Design |
| 0x1bb9 | 0x17aa | 0x2268 | Quadro P4200 with Max-Q Design |
| 0x1bb9 | 0x17aa | 0x2269 | Quadro P4200 with Max-Q Design |
| 0x1bbb | 0x17aa | 0x225f | Quadro P3200 with Max-Q Design |
| 0x1bbb | 0x17aa | 0x2262 | Quadro P3200 with Max-Q Design |
| 0x1be0 | 0x1025 | 0x1221 | NVIDIA GeForce GTX 1080 with Max-Q Design |
| 0x1be0 | 0x1025 | 0x123e | NVIDIA GeForce GTX 1080 with Max-Q Design |
| 0x1be0 | 0x1028 | 0x07c0 | NVIDIA GeForce GTX 1080 with Max-Q Design |
| 0x1be0 | 0x1028 | 0x0876 | NVIDIA GeForce GTX 1080 with Max-Q Design |
| 0x1be0 | 0x1028 | 0x088b | NVIDIA GeForce GTX 1080 with Max-Q Design |
| 0x1be0 | 0x1043 | 0x1031 | NVIDIA GeForce GTX 1080 with Max-Q Design |
| 0x1be0 | 0x1043 | 0x1bf0 | NVIDIA GeForce GTX 1080 with Max-Q Design |
| 0x1be0 | 0x1458 | 0x355b | NVIDIA GeForce GTX 1080 with Max-Q Design |
| 0x1be1 | 0x103c | 0x84db | NVIDIA GeForce GTX 1070 with Max-Q Design |
| 0x1be1 | 0x1043 | 0x16f0 | NVIDIA GeForce GTX 1070 with Max-Q Design |
| 0x1be1 | 0x3842 | 0x2009 | NVIDIA GeForce GTX 1070 with Max-Q Design |
| 0x1c20 | 0x1028 | 0x0802 | NVIDIA GeForce GTX 1060 with Max-Q Design |
| 0x1c20 | 0x1028 | 0x0803 | NVIDIA GeForce GTX 1060 with Max-Q Design |
| 0x1c20 | 0x1028 | 0x0825 | NVIDIA GeForce GTX 1060 with Max-Q Design |
| 0x1c20 | 0x1028 | 0x0827 | NVIDIA GeForce GTX 1060 with Max-Q Design |
| 0x1c20 | 0x1028 | 0x0885 | NVIDIA GeForce GTX 1060 with Max-Q Design |
| 0x1c20 | 0x1028 | 0x0886 | NVIDIA GeForce GTX 1060 with Max-Q Design |
| 0x1c20 | 0x103c | 0x8467 | NVIDIA GeForce GTX 1060 with Max-Q Design |
| 0x1c20 | 0x103c | 0x8478 | NVIDIA GeForce GTX 1060 with Max-Q Design |
| 0x1c20 | 0x103c | 0x8581 | NVIDIA GeForce GTX 1060 with Max-Q Design |
| 0x1c20 | 0x1462 | 0x1244 | NVIDIA GeForce GTX 1060 with Max-Q Design |
| 0x1c20 | 0x1558 | 0x95e5 | NVIDIA GeForce GTX 1060 with Max-Q Design |
| 0x1c20 | 0x17aa | 0x39b9 | NVIDIA GeForce GTX 1060 with Max-Q Design |
| 0x1c20 | 0x1a58 | 0x2000 | NVIDIA GeForce GTX 1060 with Max-Q Design |
| 0x1c20 | 0x1a58 | 0x2001 | NVIDIA GeForce GTX 1060 with Max-Q Design |
| 0x1c20 | 0x1d05 | 0x1059 | NVIDIA GeForce GTX 1060 with Max-Q Design |
| 0x1c30 | 0x15c3 | 0x11b3 | EIZO Quadro MED-XN71 |
| 0x1c31 | 0x15c3 | 0x131b | EIZO Quadro MED-XN72 |
| 0x1c60 | 0x103c | 0x8390 | NVIDIA GeForce GTX 1060 with Max-Q Design |
| 0x1c60 | 0x103c | 0x8467 | NVIDIA GeForce GTX 1060 with Max-Q Design |
| 0x1c8c | 0x1028 | 0x087c | NVIDIA GeForce GTX 1050 Ti with Max-Q Design |
| 0x1c8c | 0x103c | 0x8519 | NVIDIA GeForce GTX 1050 Ti with Max-Q Design |
| 0x1c8c | 0x103c | 0x856a | NVIDIA GeForce GTX 1050 Ti with Max-Q Design |
| 0x1c8c | 0x1462 | 0x123c | NVIDIA GeForce GTX 1050 Ti with Max-Q Design |
| 0x1c8c | 0x1462 | 0x126c | NVIDIA GeForce GTX 1050 Ti with Max-Q Design |
| 0x1c8c | 0x17aa | 0x2266 | NVIDIA GeForce GTX 1050 Ti with Max-Q Design |
| 0x1c8c | 0x17aa | 0x2267 | NVIDIA GeForce GTX 1050 Ti with Max-Q Design |
| 0x1c8c | 0x17aa | 0x39ff | NVIDIA GeForce GTX 1050 Ti with Max-Q Design |
| 0x1c8d | 0x103c | 0x84e9 | NVIDIA GeForce GTX 1050 with Max-Q Design |
| 0x1c8d | 0x103c | 0x84eb | NVIDIA GeForce GTX 1050 with Max-Q Design |
| 0x1c8d | 0x103c | 0x856a | NVIDIA GeForce GTX 1050 with Max-Q Design |
| 0x1c8d | 0x1043 | 0x114f | NVIDIA GeForce GTX 1050 with Max-Q Design |
| 0x1c8d | 0x1043 | 0x1341 | NVIDIA GeForce GTX 1050 with Max-Q Design |
| 0x1c8d | 0x1043 | 0x1351 | NVIDIA GeForce GTX 1050 with Max-Q Design |
| 0x1c8d | 0x1043 | 0x1481 | NVIDIA GeForce GTX 1050 with Max-Q Design |
| 0x1c8d | 0x1043 | 0x14a1 | NVIDIA GeForce GTX 1050 with Max-Q Design |
| 0x1c8d | 0x1043 | 0x18c1 | NVIDIA GeForce GTX 1050 with Max-Q Design |
| 0x1c8d | 0x1043 | 0x1b5e | NVIDIA GeForce GTX 1050 with Max-Q Design |
| 0x1c8d | 0x1462 | 0x126c | NVIDIA GeForce GTX 1050 with Max-Q Design |
| 0x1c8d | 0x152d | 0x1217 | NVIDIA GeForce GTX 1050 with Max-Q Design |
| 0x1c8d | 0x1d72 | 0x1707 | NVIDIA GeForce GTX 1050 with Max-Q Design |
| 0x1c8f | 0x1462 | 0x123c | NVIDIA GeForce GTX 1050 Ti with Max-Q Design |
| 0x1c8f | 0x1462 | 0x126c | NVIDIA GeForce GTX 1050 Ti with Max-Q Design |
| 0x1c8f | 0x1462 | 0x126d | NVIDIA GeForce GTX 1050 Ti with Max-Q Design |
| 0x1c8f | 0x1462 | 0x1284 | NVIDIA GeForce GTX 1050 Ti with Max-Q Design |
| 0x1c8f | 0x1462 | 0x1297 | NVIDIA GeForce GTX 1050 Ti with Max-Q Design |
| 0x1c90 | 0x1028 | 0x09c1 | NVIDIA GeForce MX250 |
| 0x1c91 | 0x103c | 0x856a | NVIDIA GeForce GTX 1050 with Max-Q Design |
| 0x1c91 | 0x103c | 0x86e3 | NVIDIA GeForce GTX 1050 with Max-Q Design |
| 0x1c91 | 0x152d | 0x1232 | NVIDIA GeForce GTX 1050 with Max-Q Design |
| 0x1c92 | 0x1043 | 0x149f | NVIDIA GeForce GTX 1050 with Max-Q Design |
| 0x1c92 | 0x1043 | 0x1b31 | NVIDIA GeForce GTX 1050 with Max-Q Design |
| 0x1c92 | 0x1462 | 0x1245 | NVIDIA GeForce GTX 1050 with Max-Q Design |
| 0x1c92 | 0x1462 | 0x126c | NVIDIA GeForce GTX 1050 with Max-Q Design |
| 0x1cb1 | 0x15c3 | 0x11bc | EIZO Quadro MED-XN51LP |
| 0x1cb3 | 0x15c3 | 0x11be | EIZO Quadro MED-XN31LP |
| 0x1cba | 0x17aa | 0x2266 | Quadro P2000 with Max-Q Design |
| 0x1cba | 0x17aa | 0x2267 | Quadro P2000 with Max-Q Design |
| 0x1cfb | 0x102b | 0x2600 | Matrox D-Series D1480 |
| 0x1cfb | 0x102b | 0x2700 | Matrox D-Series D1450 |
| 0x13bd | 0x10de | 0x11cc | GRID M10-0B |
| 0x13bd | 0x10de | 0x11cd | GRID M10-1B |
| 0x13bd | 0x10de | 0x11ce | GRID M10-0Q |
| 0x13bd | 0x10de | 0x11cf | GRID M10-1Q |
| 0x13bd | 0x10de | 0x11d0 | GRID M10-2Q |
| 0x13bd | 0x10de | 0x11d1 | GRID M10-4Q |
| 0x13bd | 0x10de | 0x11d2 | GRID M10-8Q |
| 0x13bd | 0x10de | 0x11d3 | GRID M10-1A |
| 0x13bd | 0x10de | 0x11d4 | GRID M10-2A |
| 0x13bd | 0x10de | 0x11d5 | GRID M10-4A |
| 0x13bd | 0x10de | 0x11d6 | GRID M10-8A |
| 0x13bd | 0x10de | 0x1286 | GRID M10-2B |
| 0x13bd | 0x10de | 0x12ee | GRID M10-2B4 |
| 0x13bd | 0x10de | 0x1339 | GRID M10-1B4 |
