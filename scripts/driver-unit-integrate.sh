#!/usr/bin/env bash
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

#
# The integrator's step for one driver unit (docs/Hardware/DriverArchitecture.md):
#
#   scripts/driver-unit-integrate.sh <unit folder>            prints what the unit's manifest adds to the kernel build and the host tests
#   scripts/driver-unit-integrate.sh <unit folder> --apply    adds the unit to src/Hardware/Driver/Units.list (once; under a lock)
#
# Nothing else is edited: cmake/driver-units.cmake and tests/run_host_tests.sh read the list and the manifests.
exec python3 -I "$(dirname "$0")/driver_units.py" integrate "$@"
