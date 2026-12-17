# IOMMU: which memory devices reach

A device with bus mastering reads and writes memory on its own. Without an IOMMU it reaches all of it: a driver that programs a wrong address, a
device with bad firmware, or one that somebody plugs into a Thunderbolt port can overwrite the kernel or read it. The kernel uses the IOMMU of the
machine, AMD-Vi or Intel VT-d, to let devices reach only the memory that was allocated for devices. The code is in `src/Hardware/Iommu`.

The build option `TCOS_IOMMU` (default ON) turns it off: then the unit is only switched off, as the firmware may have left it on.

## What a device reaches

| Device | Reaches |
|---|---|
| Any device, also one plugged in later | memory from `allocate_dma()` and `allocate_device()`, and the ranges the firmware reserves (RMRR, IVMD) |
| A function the firmware's drivers still run | all memory, until a driver here takes it |
| Any device, if the machine has no IOMMU or it cannot be used | all memory |

Addresses do not change: a device uses the physical address. So drivers work the same with and without an IOMMU.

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
- If anything fails while it starts, all units are turned off and the log has a warning: every driver can work with that.
- At shutdown the protection ends, before the firmware gets its devices back.

## Tests

- `tests/run_host_tests.sh DmaProtectionTest DmaRemappingTest`: simulated units that walk the tables on their own and remember translations, so a
  missing flush is found. Also damaged ACPI tables, units that stop answering, and several threads that allocate and free.
- QEMU: `scripts/qemu-run.py ... -- -device intel-iommu` or `-device amd-iommu`. QEMU's virtio devices go around the IOMMU unless they have
  `iommu_platform=on,disable-legacy=on`. QEMU 10.0's AMD unit stops a refused request but did not log it, so there is no line for it there.

## Not done

- **Never run on a real machine.** Only simulated units and QEMU's have been tried.
- Devices are not kept apart from each other: all share one set of device memory.
- Interrupts: a device can send any interrupt message. Interrupt remapping is not used for protection.
- Graphics cards that the firmware showed its picture with keep reaching all memory: their drivers copy from ordinary memory.
- Units of PCI segments other than 0 are turned off.
- Requests with a PASID. The AMD NPU driver uses PASID 0 only; if its device tags requests with it, they are refused.
- ARM's SMMU and the RISC-V IOMMU.
