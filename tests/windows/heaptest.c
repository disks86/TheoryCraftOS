/* TheoryCraftOS - a minimal UEFI x86_64 operating system.
 * Copyright (C) 2026 Christopher Schaefer
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU Affero General Public License as published
 * by the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU Affero General Public License for more details.
 *
 * You should have received a copy of the GNU Affero General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

/* The big blocks of a heap (a megabyte or more: blocks of their own pages), made and freed over and over as a program does that builds a buffer for every frame: what a block
 * holds, what HeapSize and HeapWalk say of it, zeros where they are asked for whatever the block before left in the pages, and heaps destroyed and compacted with freed blocks
 * behind them. Run with tests/d3d12_qemu.sh heaptest (the same program runs on Windows). */
#include <windows.h>
#include <stdio.h>

static int g_checks, g_failed;
static void check(int ok, const char *what) {
  ++g_checks;
  if (ok) return;
  ++g_failed;
  printf("FAIL: %s (error %lu)\n", what, GetLastError());
}

static int filled(const unsigned char *p, SIZE_T bytes, unsigned char with) {
  for (SIZE_T i = 0; i < bytes; ++i) if (p[i] != with) return 0;
  return 1;
}
/* How many busy blocks of `bytes` or more HeapWalk reports, and whether `wanted` is one of them. */
static int walk_big(HANDLE heap, SIZE_T bytes, const void *wanted, int *has_wanted) {
  PROCESS_HEAP_ENTRY e;
  int count = 0;
  e.lpData = NULL;
  *has_wanted = 0;
  while (HeapWalk(heap, &e)) {
    if (!(e.wFlags & PROCESS_HEAP_ENTRY_BUSY) || e.cbData < bytes) continue;
    ++count;
    if (e.lpData == wanted) *has_wanted = 1;
  }
  return count;
}

int main(void) {
  const SIZE_T mb = 1024 * 1024;
  HANDLE heap = HeapCreate(0, 0, 0);
  check(heap != NULL, "HeapCreate");

  /* A block made, written, freed; the next ones of sizes around it: each is as big as asked, writable to its last byte, and zero where zeros were asked for. */
  unsigned char *a = HeapAlloc(heap, 0, mb + 300000);
  check(a != NULL && HeapSize(heap, 0, a) == mb + 300000, "a big block and its size");
  if (a) memset(a, 0xA5, mb + 300000);
  int has = 0;
  check(walk_big(heap, mb, a, &has) == 1 && has, "HeapWalk reports the big block");
  check(HeapFree(heap, 0, a), "HeapFree of a big block");
  check(walk_big(heap, mb, a, &has) == 0 && !has, "HeapWalk does not report a freed big block");
  check(HeapSize(heap, 0, a) == (SIZE_T)-1 || GetLastError() != 0, "HeapSize of a freed big block");
  check(!HeapFree(heap, 0, a), "a big block is not freed twice");

  unsigned char *z = HeapAlloc(heap, HEAP_ZERO_MEMORY, mb + 200000);
  check(z != NULL && filled(z, mb + 200000, 0), "a zeroed big block after a freed one that was written");
  check(z != NULL && HeapSize(heap, 0, z) == mb + 200000, "its size is what was asked");
  if (z) memset(z, 0x5A, mb + 200000);
  unsigned char *grown = z ? HeapReAlloc(heap, HEAP_ZERO_MEMORY, z, mb + 250000) : NULL;
  check(grown != NULL && filled(grown, mb + 200000, 0x5A) && filled(grown + mb + 200000, 50000, 0), "a big block grown: its bytes kept, zeros after them");
  check(grown != NULL && HeapFree(heap, 0, grown), "HeapFree of the grown block");

  /* A frame's buffer of another size each time, as a program makes it: every one is its own block while it lives. */
  int ok = 1;
  for (int frame = 0; frame < 200 && ok; ++frame) {
    const SIZE_T bytes = mb + (SIZE_T)(frame * 7919 % 400000);
    unsigned char *p = HeapAlloc(heap, (frame & 1) ? HEAP_ZERO_MEMORY : 0, bytes);
    unsigned char *q = HeapAlloc(heap, 0, mb + 4096);
    ok = p && q && p != q && HeapSize(heap, 0, p) == bytes;
    if (ok && (frame & 1)) ok = filled(p, bytes, 0);
    if (ok) {
      memset(p, (unsigned char)(frame + 1), bytes);
      memset(q, 0xEE, mb + 4096);
      ok = filled(p, bytes, (unsigned char)(frame + 1)) && HeapValidate(heap, 0, p) && HeapValidate(heap, 0, NULL);
    }
    ok = ok && HeapFree(heap, 0, p) && HeapFree(heap, 0, q);
  }
  check(ok, "200 frames of big blocks of changing sizes");

  /* Several at a time, more than a heap keeps freed; a very big one; a small one after them. */
  unsigned char *many[12];
  ok = 1;
  for (int i = 0; i < 12; ++i) { many[i] = HeapAlloc(heap, 0, mb + (SIZE_T)i * 65536); ok = ok && many[i]; if (many[i]) memset(many[i], i, mb); }
  for (int i = 0; i < 12; ++i) for (int j = 0; j < i; ++j) ok = ok && many[i] != many[j];
  for (int i = 0; i < 12; ++i) ok = ok && many[i] && filled(many[i], mb, (unsigned char)i);
  check(ok && walk_big(heap, mb, many[11], &has) == 12 && has, "twelve big blocks at once");
  for (int i = 0; i < 12; ++i) ok = ok && HeapFree(heap, 0, many[i]);
  check(ok && walk_big(heap, mb, NULL, &has) == 0, "all of them freed");
  unsigned char *huge = HeapAlloc(heap, HEAP_ZERO_MEMORY, 24 * mb);
  check(huge != NULL && filled(huge, 24 * mb, 0), "a 24 MiB zeroed block");
  check(huge != NULL && HeapFree(heap, 0, huge), "and its free");
  unsigned char *small = HeapAlloc(heap, HEAP_ZERO_MEMORY, 100);
  check(small != NULL && filled(small, 100, 0) && HeapFree(heap, 0, small), "a small block afterwards");

  /* Compacting and destroying a heap that has freed big blocks behind it. */
  unsigned char *last = HeapAlloc(heap, 0, 2 * mb);
  check(last != NULL && HeapFree(heap, 0, last), "a 2 MiB block made and freed");
  HeapCompact(heap, 0);
  unsigned char *after = HeapAlloc(heap, HEAP_ZERO_MEMORY, 2 * mb);
  check(after != NULL && filled(after, 2 * mb, 0), "a zeroed big block after HeapCompact");
  check(after != NULL && HeapFree(heap, 0, after), "its free");
  check(HeapDestroy(heap), "HeapDestroy with freed big blocks");

  /* The process heap, through the C library as programs use it. */
  ok = 1;
  for (int frame = 0; frame < 50 && ok; ++frame) {
    const size_t bytes = mb + (size_t)(frame * 104729 % 300000);
    unsigned char *p = calloc(1, bytes);
    ok = p && filled(p, bytes, 0);
    if (ok) memset(p, 0xC3, bytes);
    free(p);
    unsigned char *m = malloc(bytes + 5000);
    ok = ok && m;
    if (m) { memset(m, 0x3C, bytes + 5000); m = realloc(m, bytes + 900000); ok = ok && m && filled(m, bytes + 5000, 0x3C); }
    free(m);
  }
  check(ok, "calloc, malloc, realloc and free of big blocks");

  if (g_failed) printf("heaptest: %d of %d checks FAILED\n", g_failed, g_checks);
  else printf("heaptest: all %d checks passed\n", g_checks);
  return g_failed ? 1 : 0;
}
