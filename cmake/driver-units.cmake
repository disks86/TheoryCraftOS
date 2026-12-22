# TheoryCraftOS - a minimal UEFI operating system.
# Copyright (C) 2026 Christopher Schaefer
#
# This program is free software: you can redistribute it and/or modify
# it under the terms of the GNU Affero General Public License as published
# by the Free Software Foundation, either version 3 of the License, or
# (at your option) any later version.
#
# This program is distributed in the hope that it will be useful,
# but WITHOUT ANY WARRANTY; without even the implied warranty of
# MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
# GNU Affero General Public License for more details.
#
# You should have received a copy of the GNU Affero General Public License
# along with this program.  If not, see <https://www.gnu.org/licenses/>.

# The driver units (docs/Hardware/DriverArchitecture.md). Included by the top-level CMakeLists.txt before the image of any
# architecture is defined. Sets:
#   TCOS_DRIVER_SHARED_SOURCES  the shared driver layer (src/Hardware/Driver) of this architecture's kernel image
#   TCOS_DRIVER_UNIT_SOURCES    the sources of every unit listed in src/Hardware/Driver/Units.list whose manifest names this architecture
#   TCOS_DRIVER_UNIT_LIST_SOURCE  the generated register_all_units(), which calls each of those units' registration function
# Each image adds the three to its add_executable. Nothing here is edited to add a unit: the list and the unit's Driver.unit are read
# by scripts/driver_units.py at configure time, and a change to either configures the build again.
find_package(Python3 REQUIRED COMPONENTS Interpreter)
set(TCOS_DRIVER_UNITS_LIST ${CMAKE_SOURCE_DIR}/src/Hardware/Driver/Units.list CACHE FILEPATH "The list of driver units in the build")
set(TCOS_DRIVER_GENERATED_DIR ${CMAKE_BINARY_DIR}/generated/driver-units)
execute_process(
  COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_SOURCE_DIR}/scripts/driver_units.py cmake --arch ${TCOS_ARCH} --out ${TCOS_DRIVER_GENERATED_DIR}
          --units-list ${TCOS_DRIVER_UNITS_LIST}
  RESULT_VARIABLE TCOS_DRIVER_UNITS_RESULT
  ERROR_VARIABLE TCOS_DRIVER_UNITS_ERROR)
if(NOT TCOS_DRIVER_UNITS_RESULT EQUAL 0)
  message(FATAL_ERROR "The driver units could not be read:\n${TCOS_DRIVER_UNITS_ERROR}")
endif()
include(${TCOS_DRIVER_GENERATED_DIR}/DriverUnits.cmake)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${TCOS_DRIVER_UNIT_MANIFESTS} ${CMAKE_SOURCE_DIR}/scripts/driver_units.py)
set(TCOS_DRIVER_UNIT_LIST_SOURCE ${TCOS_DRIVER_GENERATED_DIR}/DriverUnitList.cpp)
list(LENGTH TCOS_DRIVER_UNIT_FOLDERS TCOS_DRIVER_UNIT_COUNT)
message(STATUS "Driver units for ${TCOS_ARCH}: ${TCOS_DRIVER_UNIT_COUNT}")

set(TCOS_DRIVER_SHARED_SOURCES
  ${CMAKE_SOURCE_DIR}/src/Hardware/Driver/Fdt.cpp
  ${CMAKE_SOURCE_DIR}/src/Hardware/Driver/FdtPlatformBus.cpp
  ${CMAKE_SOURCE_DIR}/src/Hardware/Driver/PageTableBuilder.cpp
  ${CMAKE_SOURCE_DIR}/src/Hardware/Driver/DriverRegistry.cpp
  ${CMAKE_SOURCE_DIR}/src/Hardware/Driver/KernelInterruptLines.cpp
  # The CPU reference of the quantized tensor operations (INeuralProcessingUnit): the software NPU computes with it, and NPU units take
  # their scale arithmetic from it, so it is in every image.
  ${CMAKE_SOURCE_DIR}/src/Hardware/NeuralProcessingUnit/QuantizedOps.cpp
)
if(TCOS_ARCH STREQUAL "x86_64")
  # ACPI devices need the AML interpreter, which only the x86-64 image has.
  list(APPEND TCOS_DRIVER_SHARED_SOURCES ${CMAKE_SOURCE_DIR}/src/Hardware/Driver/AcpiPlatformBus.cpp)
endif()
