# msvcr90.dll and msvcr80.dll

The C runtimes of Visual C++ 2008 and 2005, for System32 (x86_64) and SysWOW64 (i386). Built by `scripts/build-msvcr.sh`, which compiles this one set of
sources twice, with `_MSVCR_VER=90` and `_MSVCR_VER=80`, as Wine builds its `dlls/msvcr90` and `dlls/msvcr80` from `dlls/msvcrt`.

## Sources

- `*.c`, `*.h`, `msvcr80.spec`, `msvcr90.spec`: Wine's `dlls/msvcrt` (and the two `.spec` files of `dlls/msvcr80`, `dlls/msvcr90`), Wine commit
  `42c95e676ec8d00245af5839d39ba330dc6576d0` (2026-12-04). Unchanged except where a comment says `TheoryCraftOS:` (`except_x86_64.c`: `_setjmp`,
  which Wine's PE build takes from its own ntdll).
- `include/`: the Wine headers those sources are written against (`include/msvcrt` for the C library, the rest for the Windows API), from the same commit.
- `winecrt0/exception.c`, `winecrt0/setjmp.c`: Wine's `dlls/winecrt0` (the `__TRY` handlers of i386 and `__wine_setjmpex`).
- `musl/`: Wine's copy of musl 1.2.3 (`libs/musl`), the math library Wine links into msvcrt; `musl/sources.txt` lists the files built.
- Written for this OS (AGPL, see each file): `compat/wine/debug.h` (the debug channels, compiled out), `compat/wine/exception.h` and
  `winecrt0/tcos_frames_x86_64.c` (on x86_64, Wine's `__TRY` frames run from a language handler, since only Wine's ntdll walks them there),
  `kernel32_forwarded.def`, the `tcos_*.c` files and `tcos_exports80.spec`/`tcos_exports90.spec` (the exports Wine leaves as stubs).

## Licences

Wine's files are under the GNU Lesser General Public License 2.1 or later (`COPYING.LIB`), which allows their use in this AGPL program; each keeps its
copyright notice. musl is under the MIT licence (`musl/COPYRIGHT`).

## Tests

Wine's own `dlls/msvcr90/tests` and `dlls/msvcr80/tests` are in `tests/windows/wine/msvcr90` and `msvcr80` (built for that runtime, `defines.txt`);
`scripts/winetest.sh msvcr90` runs them in the OS.
