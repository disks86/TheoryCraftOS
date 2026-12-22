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
# Checks one driver unit by itself, without touching the shared build (docs/Hardware/DriverArchitecture.md):
#
#   scripts/driver-unit-check.sh <unit folder> [--arch x86_64|aarch64|riscv64|loongarch64]... [--no-compile] [--no-tests]
#                                              [--test Name]... [--clean] [--jobs N]
#
#   1. compile: every source of the unit's manifest (Driver.unit) is compiled to an object with the flags the kernel image of each
#      architecture is really built with (the command of src/Kernel/Sync.cpp in that build's compile_commands.json: build/ for
#      x86_64, build-<arch>/ for the others, which are configured here when they do not exist). Only the architectures the
#      manifest's `arch` line names, or those of them given with --arch. An architecture whose compiler is missing is skipped,
#      and says so.
#   2. tests: every `test:` of the manifest is built and run with the flags of tests/run_host_tests.sh (ASan and UBSan).
#
# Everything is written under build/hosttmp/<unit name>/ (obj-<arch>/, tests/, tmp/), so checks of different units can run at the
# same time; two checks of the same unit queue on a lock. --clean empties those folders first. Ends with one line per stage; the
# exit status is 0 only if every stage that ran passed (a skipped architecture does not fail the check).
set -uo pipefail
cd "$(dirname "$0")/.."
repo=$PWD
units="python3 -I $repo/scripts/driver_units.py"

unit=""; arches=(); tests=(); compile=1; run_tests=1; clean=0; jobs=$(nproc 2>/dev/null || echo 4)
while [ $# -gt 0 ]; do
  case $1 in
    --arch) [ $# -ge 2 ] || { echo "--arch needs a value" >&2; exit 2; }; arches+=("$2"); shift 2 ;;
    --test) [ $# -ge 2 ] || { echo "--test needs a value" >&2; exit 2; }; tests+=("$2"); shift 2 ;;
    --jobs) [ $# -ge 2 ] || { echo "--jobs needs a value" >&2; exit 2; }; jobs=$2; shift 2 ;;
    --no-compile) compile=0; shift ;;
    --no-tests) run_tests=0; shift ;;
    --clean) clean=1; shift ;;
    -h|--help) sed -n '18,33p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
    -*) echo "unknown option $1" >&2; exit 2 ;;
    *) [ -z "$unit" ] || { echo "one unit folder at a time" >&2; exit 2; }; unit=$1; shift ;;
  esac
done
[ -n "$unit" ] || { echo "usage: scripts/driver-unit-check.sh <unit folder> [options] (--help)" >&2; exit 2; }
case $jobs in ''|*[!0-9]*|0) echo "--jobs needs a number" >&2; exit 2 ;; esac

# The manifest is read (and checked) once here; a mistake in it ends the check.
name=$($units field "$unit" name) || exit 1
folder=$($units field "$unit" folder) || exit 1
manifest_arches=$($units field "$unit" arch) || exit 1
manifest_tests=$($units field "$unit" tests) || exit 1
mapfile -t sources < <($units sources "$unit")
[ ${#arches[@]} -gt 0 ] || read -r -a arches <<<"$manifest_arches"
[ ${#tests[@]} -gt 0 ] || read -r -a tests <<<"$manifest_tests"

work=$repo/build/hosttmp/$name
mkdir -p "$work" || exit 2
cd "$work" || exit 2
exec 9>.lock
if ! flock -n 9; then
  echo "another check of $name is running: waiting for it"
  flock 9
fi
if [ $clean -eq 1 ]; then
  # Only this unit's own output folders, by their fixed names, inside its work folder (where the shell now stands).
  [ "$PWD" = "$work" ] || exit 2
  rm -rf ./obj-x86_64 ./obj-aarch64 ./obj-riscv64 ./obj-loongarch64 ./tests ./tmp
fi
mkdir -p ./tests ./tmp
cd "$repo" || exit 2
export TMPDIR=$work/tmp

failed=0
summary=()

build_dir_of() { case $1 in x86_64) echo "$repo/build" ;; *) echo "$repo/build-$1" ;; esac; }

# Makes sure the build directory of an architecture has a compile_commands.json; prints why not when it cannot.
prepare_build_dir() {
  local arch=$1 dir; dir=$(build_dir_of "$arch")
  [ -f "$dir/compile_commands.json" ] && return 0
  if [ "$arch" = x86_64 ]; then
    command -v x86_64-w64-mingw32-g++ >/dev/null || { echo "x86_64-w64-mingw32-g++ is not installed"; return 1; }
  else
    command -v clang++ >/dev/null || { echo "clang++ is not installed"; return 1; }
  fi
  command -v cmake >/dev/null || { echo "cmake is not installed"; return 1; }
  # Configured once, under a lock of its own: several unit checks may get here together.
  (
    flock 8
    [ -f "$dir/compile_commands.json" ] && exit 0
    cmake -S "$repo" -B "$dir" -DTCOS_ARCH="$arch" >"$work/configure-$arch.log" 2>&1
  ) 8>"$repo/build/hosttmp/.configure-$arch.lock" || { echo "cmake could not configure $dir (see $work/configure-$arch.log)"; return 1; }
  [ -f "$dir/compile_commands.json" ] || { echo "$dir has no compile_commands.json"; return 1; }
}

object_of() { printf '%s/obj-%s/%s.o' "$work" "$1" "$(printf '%s' "${2#"$folder"/}" | tr '/' '_')"; }

compile_arch() {
  local arch=$1 dir reason command compiler status=0 count=0
  dir=$(build_dir_of "$arch")
  if ! reason=$(prepare_build_dir "$arch"); then
    echo "== compile $arch: skipped: $reason"
    summary+=("compile $arch: skipped ($reason)")
    return 0
  fi
  if ! command=$($units kernel-flags "$dir"); then
    echo "== compile $arch: skipped: no kernel compile command in $dir"
    summary+=("compile $arch: skipped (no kernel compile command in $dir)")
    return 0
  fi
  compiler=${command%% *}
  if ! command -v "$compiler" >/dev/null; then
    echo "== compile $arch: skipped: $compiler is not installed"
    summary+=("compile $arch: skipped ($compiler is not installed)")
    return 0
  fi
  mkdir -p "$work/obj-$arch"
  echo "== compile $arch (${#sources[@]} sources, flags of ${dir#"$repo"/})"
  # One compiler per source, $jobs at a time; each writes its own object and log.
  local source object pids=() names=() i
  for source in "${sources[@]}"; do
    object=$(object_of "$arch" "$source")
    ( cd "$dir" && eval "$command -c $(printf '%q' "$repo/$source") -o $(printf '%q' "$object")" ) >"$object.log" 2>&1 &
    pids+=($!); names+=("$source"); count=$((count + 1))
    if [ ${#pids[@]} -ge "$jobs" ]; then
      wait "${pids[0]}" || { status=1; echo "FAILED: ${names[0]}"; }
      pids=("${pids[@]:1}"); names=("${names[@]:1}")
    fi
  done
  for i in "${!pids[@]}"; do wait "${pids[$i]}" || { status=1; echo "FAILED: ${names[$i]}"; }; done
  # Warnings and errors, in source order.
  local warnings=0 log
  for source in "${sources[@]}"; do
    log=$(object_of "$arch" "$source").log
    if [ -s "$log" ]; then
      cat "$log"
      warnings=$((warnings + $(grep -c 'warning:' "$log" || true)))
    fi
  done
  if [ $status -eq 0 ]; then summary+=("compile $arch: ok ($count sources, $warnings warnings)")
  else summary+=("compile $arch: FAILED"); failed=1; fi
}

if [ $compile -eq 1 ]; then
  if [ ${#sources[@]} -eq 0 ]; then
    summary+=("compile: nothing to compile (the manifest lists no sources)")
  else
    for arch in "${arches[@]}"; do
      case " $manifest_arches " in
        *" $arch "*) compile_arch "$arch" ;;
        *) echo "== compile $arch: skipped: the manifest does not name this architecture"; summary+=("compile $arch: skipped (not in the manifest's arch line)") ;;
      esac
    done
  fi
fi

if [ $run_tests -eq 1 ]; then
  # The flags of tests/run_host_tests.sh, read from it so the two cannot drift apart.
  cxx=${CXX:-g++}
  flags=$(sed -n 's/^flags="\(.*\)"$/\1/p' tests/run_host_tests.sh | head -1)
  [ -n "$flags" ] || { echo "could not read the compiler flags from tests/run_host_tests.sh" >&2; exit 2; }
  if [ ${#tests[@]} -eq 0 ]; then summary+=("tests: none in the manifest"); fi
  for t in "${tests[@]}"; do
    echo "== $t"
    if ! answer=$($units test-command "$t" --unit "$unit"); then
      echo "FAILED: the manifest has no test $t"
      summary+=("test $t: FAILED (not in the manifest)"); failed=1
      continue
    fi
    test_sources=$(printf '%s\n' "$answer" | sed -n 1p)
    test_flags=$(printf '%s\n' "$answer" | sed -n 2p)
    # shellcheck disable=SC2086
    if ! $cxx $flags $test_sources $test_flags -o "$work/tests/$t"; then
      summary+=("test $t: FAILED (did not build)"); failed=1
      continue
    fi
    if "$work/tests/$t"; then summary+=("test $t: passed")
    else summary+=("test $t: FAILED"); failed=1; fi
  done
fi

echo "== $name ($folder)"
for line in "${summary[@]}"; do echo "$line"; done
if [ $failed -eq 0 ]; then echo "driver-unit-check: $name passed"; else echo "driver-unit-check: $name FAILED"; fi
exit $failed
