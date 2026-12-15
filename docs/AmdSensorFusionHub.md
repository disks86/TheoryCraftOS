# Sensors (AMD Sensor Fusion Hub)

AMD Ryzen laptops run their sensors on the Sensor Fusion Hub (SFH), a small co-processor (the MP2) in the SoC. The Framework Laptop 13 (AMD) and
16 use it for the ambient light sensor; convertibles also have an accelerometer, gyroscope, magnetometer and a presence sensor behind it.

| PCI id    | Generation | Parts                         |
|-----------|------------|-------------------------------|
| 1022:15E4 | SFH 1.0    | Renoir, Cezanne, Rembrandt    |
| 1022:164A | SFH 1.1    | Phoenix, Hawk Point, Strix    |

The driver is `src/Hardware/Sensor/AmdSfh/` (`AmdSfhDriver`, register layout in `AmdSfhRegisters.hpp`). It maps BAR 2, finds the sensors the
firmware reports (SFH 1.0: the mask in P2C_MSG3; SFH 1.1: the sensor list in the firmware's shared memory), enables each one and adds it to the
system's `SensorHub` as an `ISensor`, next to the I2C HID, Intel ISH and ACPI sensors. Values are read from the per-sensor DMA buffers (1.0) or the
shared memory (1.1) when a program reads the sensor, or by `poll()`:

- ambient light in lux, accelerometer in g, gyroscope in degrees per second, magnetometer in gauss, presence as 1 or 0;
- values are untrusted: a sample that is not finite, out of any real sensor's range, or changed while it was read is dropped;
- a command the firmware does not answer times out after 1.6 s, and start-up stops at the first one;
- `suspend()` / `resume()` disable and re-enable the sensors; `stop()` disables them and frees only the buffers the firmware can no longer write.

Start-up is behind the CMake option `TCOS_AMD_SFH`, on by default. It has not run on a real machine yet.

**Checked against Linux.** The register offsets, the command and response bits, the sensor numbers, the 1.1 shared memory layout and the scales were compared one
by one with Linux 6.12's `amd_sfh` driver; they are in one table (`namespace amd_sfh_layout`). The host test (`tests/run_host_tests.sh AmdSfhTest`) has its own
numbers. Processors of family 1Ah (Zen 5) have the 1.1 mailbox at other addresses. Not done: interrupts (the driver polls and turns the legacy interrupt off), the models whose firmware lists the wrong sensors (two HP Envy x360, corrected by name in Linux),
the 1.1 lid/tablet-mode (SRA) sensor, ALS colour temperature, and anything that uses the ambient light value (there is no automatic
brightness yet).
