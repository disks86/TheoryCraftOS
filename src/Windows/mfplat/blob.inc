/* mfplat.dll: the readers of serialized data - the attribute blob and the cursor the presentation descriptor's form is read with. Included by mfplat.c, and by
 * the host test (tests/MfplatBlobTest.cpp), which runs them over cut and damaged input under the sanitizers: nothing here calls Windows, and the only names
 * it needs are the fixed-width integer types, BOOL, GUID, SIZE_T and memcpy.
 *
 * ---- The attribute blob ----
 * A header (a signature and the number of items), then an entry for each item - its key, its kind and either the value itself (UINT32, UINT64, double) or the
 * size and the offset, from the start of the blob, of its data (GUID, string with its terminator, blob) - and the data of those items after the entries, the
 * first item's last. An IUnknown item has an entry and no data: an object cannot be written, and reading the blob back leaves the key out. */
#define BLOB_MAGIC 0x494d4641u      /* "AFMI" in the file: "IMFA" as a number */
typedef struct BlobHeader {
  UINT32 magic;
  UINT32 count;
} BlobHeader;
typedef struct BlobEntry {
  GUID key;
  UINT64 type;
  union {
    double number;
    UINT32 u32;
    UINT64 u64;
    struct { UINT64 size, offset; } data;
  } u;
} BlobEntry;
_Static_assert(sizeof(BlobHeader) == 8, "the blob header is 8 bytes");
_Static_assert(sizeof(BlobEntry) == 40, "a blob entry is 40 bytes");

/* The kinds, with the numbers of MF_ATTRIBUTE_TYPE (the VARTYPEs: attributes.inc asserts that they are the same). */
enum {
  BLOB_KIND_DOUBLE = 5, BLOB_KIND_IUNKNOWN = 13, BLOB_KIND_UINT32 = 19, BLOB_KIND_UINT64 = 21, BLOB_KIND_STRING = 31, BLOB_KIND_GUID = 72, BLOB_KIND_BLOB = 0x1011,
};
/* What a reader says: the blob is fine so far, it is cut short or points outside itself (E_INVALIDARG), or it is not an attribute blob (E_UNEXPECTED). */
enum { BLOB_OK, BLOB_INVALID, BLOB_UNEXPECTED };

/* One item of a blob: its data, when its kind has data, points into the blob (and is not aligned for anything). */
typedef struct BlobItem {
  GUID key;
  UINT32 kind;
  union {
    double number;
    UINT32 u32;
    UINT64 u64;
  } u;
  const UINT8 *data;
  SIZE_T bytes;
} BlobItem;

/* The number of items of a blob of `size` bytes: every entry it counts is inside the blob. */
static int blob_parse_header(const UINT8 *buffer, SIZE_T size, UINT32 *count) {
  BlobHeader header;
  *count = 0;
  if (size < sizeof header) return BLOB_INVALID;
  memcpy(&header, buffer, sizeof header);
  if (header.magic != BLOB_MAGIC) return BLOB_UNEXPECTED;
  if (header.count > (size - sizeof header) / sizeof(BlobEntry)) return BLOB_INVALID;
  *count = header.count;
  return BLOB_OK;
}
/* The item of an index below the header's count. Its data is checked to lie in the blob and to be what its kind needs: a GUID's 16 bytes, a string's whole
 * characters with the terminator last, a blob of at most 4 GiB. */
static int blob_parse_entry(const UINT8 *buffer, SIZE_T size, UINT32 index, BlobItem *item) {
  BlobEntry entry;
  memcpy(&entry, buffer + sizeof(BlobHeader) + (SIZE_T)index * sizeof entry, sizeof entry);
  item->key = entry.key;
  item->data = NULL;
  item->bytes = 0;
  item->u.u64 = 0;
  item->kind = 0;
  if (entry.type > 0xffffu) return BLOB_UNEXPECTED;
  item->kind = (UINT32)entry.type;
  switch (item->kind) {
    case BLOB_KIND_UINT32: item->u.u32 = entry.u.u32; return BLOB_OK;
    case BLOB_KIND_UINT64: item->u.u64 = entry.u.u64; return BLOB_OK;
    case BLOB_KIND_DOUBLE: item->u.number = entry.u.number; return BLOB_OK;
    case BLOB_KIND_IUNKNOWN: return BLOB_OK;
    case BLOB_KIND_GUID: case BLOB_KIND_STRING: case BLOB_KIND_BLOB: break;
    default: return BLOB_UNEXPECTED;
  }
  if (entry.u.data.offset > size || entry.u.data.size > size - entry.u.data.offset) return BLOB_INVALID;
  item->data = buffer + (SIZE_T)entry.u.data.offset;
  item->bytes = (SIZE_T)entry.u.data.size;
  if (item->kind == BLOB_KIND_GUID && item->bytes != sizeof(GUID)) return BLOB_UNEXPECTED;
  if (item->kind == BLOB_KIND_STRING && (item->bytes < 2 || item->bytes % 2 || item->data[item->bytes - 1] || item->data[item->bytes - 2])) return BLOB_UNEXPECTED;
  if (item->kind == BLOB_KIND_BLOB && item->bytes > 0xffffffffu) return BLOB_INVALID;
  return BLOB_OK;
}

/* ---- A cursor over bytes that are not trusted: every read says whether the bytes were there ---- */

typedef struct ByteCursor {
  const UINT8 *data;
  SIZE_T size, at;
} ByteCursor;
static BOOL cursor_read(ByteCursor *cursor, void *out, SIZE_T bytes) {
  if (bytes > cursor->size - cursor->at) return 0;
  memcpy(out, cursor->data + cursor->at, bytes);
  cursor->at += bytes;
  return 1;
}
/* `bytes` of the input in place. */
static BOOL cursor_take(ByteCursor *cursor, SIZE_T bytes, const UINT8 **out) {
  if (bytes > cursor->size - cursor->at) return 0;
  *out = cursor->data + cursor->at;
  cursor->at += bytes;
  return 1;
}
static BOOL cursor_read_u32(ByteCursor *cursor, UINT32 *out) { return cursor_read(cursor, out, sizeof *out); }
