# msvcp90.dll and msvcp80.dll

The C++ standard libraries of Visual C++ 2008 and 2005, for System32 (x86_64) and SysWOW64 (i386). Built by `scripts/build-msvcp.sh`, which compiles this
one set of sources twice, with `_MSVCP_VER=90` and `_MSVCP_VER=80`, as Wine builds its `dlls/msvcp80` from `dlls/msvcp90`. They import msvcr90.dll and
msvcr80.dll (`src/Windows/msvcr90`) through `msvcr90.def`.

## Sources

- `*.c`, `cxx.h`, `msvcp90.h`, `msvcp80.spec`, `msvcp90.spec`: Wine's `dlls/msvcp90` (and `dlls/msvcp80/msvcp80.spec`), Wine commit
  `42c95e676ec8d00245af5839d39ba330dc6576d0` (2026-12-04), adapted only where a comment says so.
- `compat/wine/asm.h`, `compat/wine/list.h`: Wine's headers of the same commit; `compat/wine/debug.h`, `compat/tcos_wine_compat.h`,
  `compat/rtlsupportapi.h`: written for this OS, the parts of Wine's build environment these sources expect.
- Written for this OS (AGPL, see each file): the `tcos_*.inc` files, included at the end of the Wine source they extend, and `tcos_exports80.spec` /
  `tcos_exports90.spec`, which implement every export Wine leaves as a stub or comments out (scripts/gen-msvcp-def.py).

## Licences

Wine's files are under the GNU Lesser General Public License 2.1 or later (`COPYING.LIB`), which allows their use in this AGPL program; each keeps its
copyright notice.

## Tests

Wine's `dlls/msvcp90/tests` and this OS's `tcos_facets.c` are in `tests/windows/wine/msvcp90`; `scripts/winetest.sh msvcp90` runs them in the OS.
