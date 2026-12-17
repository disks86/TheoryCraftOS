# IOMMU: which memory devices reach

A device with bus mastering reads and writes memory on its own. Without an IOMMU it reaches all of it: a driver that programs a wrong address, a
device with bad firmware, or one that somebody plugs into a Thunderbolt port can overwrite the kernel or read it. The kernel uses the IOMMU of the
machine (AMD-Vi, Intel VT-d, ARM SMMUv3 or the RISC-V IOMMU) to let devices reach only the memory that was allocated for devices. The code is in `src/Hardware/Iommu`.

With the build option `TCOS_IOMMU=OFF` (the default is ON) the units are only switched off, as the firmware may have left them on.

## What a device reaches

| Device | Reaches |
|---|---|
| Any device, also one plugged in later | memory from `allocate_dma()` and `allocate_device()`, and the ranges the firmware reserves (RMRR, IVMD, RMR) |
| Any device on ARM and RISC-V | also the pages where interrupt messages go (GIC ITS, GICv2m, IMSIC) |
| A device of the platform that the ARM or RISC-V tables put behind a unit, outside PCI | all memory: the kernel does not see these devices |
| A function the firmware's drivers still run | all memory, until a driver here takes it |
| Any device, if the machine has no IOMMU or it cannot be used | all memory |

Addresses do not change: a device uses the physical address. So drivers work the same with and without an IOMMU.

If the firmware left its IOMMU translating, its drivers let go of every device that moves data before the units are set up anew, and do not get them
back (`release_devices_from_firmware`): they work through the firmware's own tables, and one that is stopped without those may never return.

The firmware's drivers stay alive beside ours (UEFI boot services), and their buffers can be anywhere. A function counts as theirs if one of their
drivers has its `EFI_PCI_IO_PROTOCOL` open, or if it was a bus master at boot. The boot log says how many there are, and after the drivers started,
which functions are left.

## Rules for drivers

- Memory that a device reads or writes comes from `allocate_dma()` (below 4 GiB) or `allocate_device()` (anywhere), or the views
  `allocate_dma_view` and `allocate_device_view`. Memory from `allocate()` is refused by the IOMMU.
- A driver that takes a device with `detach_firmware_drivers()` needs nothing more. One that does not calls `claim_device_dma(address)` before it
  gives the device its first address (`Hardware/Iommu/DmaOwnership.hpp`).
- The unit works in pages of 4 KiB. Allocations that share a page are reachable together.
- A request that was refused shows in the log: `IOMMU: stopped PCI 0x0:0x6.0 writing to 0x106253000, reason 5`.

## How it works

- `DmaProtection` finds the units in the ACPI tables (IVRS, DMAR; `DmaRemapping`), builds the tables and starts the units. It also turns ATS off in
  devices and ACS on in bridges, so that requests really go through the unit, and follows requester ids that bridges and the firmware's tables change.
- `IommuPageTable` writes the page tables of both makers (4 KiB and 2 MiB pages), `IommuDeviceTable` the table that gives a requester its page table,
  `AmdViUnit` and `VtdUnit` drive the registers and queues.
- The allocator tells `DmaProtection` when memory becomes device memory, and when it stops being that. Freed memory is used again only after the unit
  has confirmed that it forgot the translation. If a unit stops answering, the memory is never used again, and the log says so.
- ARM and RISC-V units know a device by a stream or device id. `IommuTopology` reads from the ACPI tables IORT and RIMT which PCI functions are behind
  which unit, and with which ids. `IommuStreamTable` writes the table of these ids, `SmmuV3Unit` and `RiscvIommuUnit` drive the units. A RISC-V
  machine without a RIMT may have its unit as a PCI function, as QEMU does.
- SMMUv3 uses stage 1 page tables where every unit has them, else stage 2. RISC-V uses the first of Sv48, Sv48x4, Sv39 and Sv39x4 that all units have
  and that reaches the end of memory.
- The AArch64 and RISC-V images start it in `src/Arch/DeviceProtection.cpp`. They have no PCI drivers yet, so today it guards against the devices
  themselves.
- If anything fails while it starts, all units are turned off and the log has a warning: every driver can work with that.
- At shutdown the protection ends, before the firmware gets its devices back.

## Tests

- `tests/run_host_tests.sh DmaProtectionTest DmaRemappingTest`: simulated units that walk the tables on their own and remember translations, so a
  missing flush is found. Also damaged ACPI tables, units that stop answering, and several threads that allocate and free.
- `tests/run_host_tests.sh IommuStreamTest`: the same for SMMUv3 and the RISC-V IOMMU. The simulated units act on each register access
  (`tests/simulated_mmio`) and check that the driver keeps the order the specifications ask for.
- AArch64 and RISC-V in QEMU: build with `-DTCOS_IOMMU_CHECK=ON` and start the machine with `-device edu,dma_mask=0xffffffff`, and with
  `-machine virt,iommu=smmuv3` or `-device riscv-iommu-pci`. At boot QEMU's `edu` device then tries to reach memory that is its own, is not, was
  freed, and while the firmware has the device; the log says `IOMMU: check passed` or what went wrong. Passed with QEMU 10.0.13: SMMUv3 with stage 1
  and with stage 2, at EL1 and EL2, GICv2 and GICv3 with ITS, 2 and 6 GiB; RISC-V with both stages and with either one. QEMU's RISC-V unit does not
  show a missing flush of freed memory (its SMMUv3 does); only the simulated unit does.
- QEMU (x86): `scripts/qemu-run.py ... -- -device intel-iommu` or `-device amd-iommu`. QEMU's virtio devices go around the IOMMU unless they have
  `iommu_platform=on,disable-legacy=on`. QEMU 10.0's AMD unit stops a refused request but did not log it, so there is no line for it there.

## Not done

- **VT-d, ARM's SMMUv3 and the RISC-V IOMMU have never run on a real machine**, only in QEMU and simulated. QEMU 10.0 gives RISC-V no RIMT, so that
  table was only tried with simulated units. AMD-Vi has: a Framework Desktop (Ryzen AI Max+ 395, December 2026) boots to the
  desktop with it. There it stopped one request: the USB4 router (PCI 0xc6:0x0.5) wrote to 0x3aa900 after our driver had reported that it does not
  answer. Not looked into yet.
- ARM and RISC-V: the images do not take devices from the firmware's drivers when the firmware left its IOMMU translating, as the x86 one does.
- Devices are not kept apart from each other: all share one set of device memory.
- Interrupts: a device can send any interrupt message. Interrupt remapping is not used for protection.
- Graphics cards that the firmware showed its picture with keep reaching all memory: their drivers copy from ordinary memory.
- Units of PCI segments other than 0 are turned off.
- SMMUv2 has no driver: it is turned off, and the log says so.
- ARM and RISC-V machines that describe themselves with a device tree and not with ACPI: their units are not found.
- Requests with a PASID. The AMD NPU driver uses PASID 0 only; if its device tags requests with it, they are refused.
