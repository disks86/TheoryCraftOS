/*
 * TheoryCraftOS - a minimal UEFI x86_64 operating system.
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

/* d3d12.dll: queries (ID3D12QueryHeap), indirect execution (ID3D12CommandSignature), bundles and tiled (reserved) resources. Included by d3d12.c after the command lists.
 *
 * Queries are the kernel's (BeginQuery / EndQuery write 64-bit counts into a kAllocQueryResult buffer, the query heap): occlusion and binary occlusion, pipeline statistics (and
 * PIPELINE_STATISTICS1, whose amplification and mesh shader counts are 0: there are no such stages), stream output statistics of each stream, and timestamps (nanoseconds,
 * GetTimestampFrequency says 10^9; on copy lists into COPY_QUEUE_TIMESTAMP heaps). Any number may be open at once, of one type or several, across passes, clears,
 * copies and everything else of the list: the kernel's queries span its passes, and a query that goes on into the next chunk is begun again there with kQueryAccumulate, so the
 * chunks' counts add up - when more than GROUP_QUERIES go on into a chunk, those of each kind share one device query there (a QueryFan: the kernel takes CHUNK_QUERIES in a stream),
 * whose counts are added to each of them when the chunk has run; a query of a fan that ends, begins again or is resolved ends the chunk first. ResolveQueryData copies the results with CopyBuffer. BeginQuery, EndQuery and ResolveQueryData are not predicated (Direct3D 12 predicates draws,
 * dispatches, clears, copies, resolves and ExecuteIndirect): while predication is in force they go into a chunk of their own that is not.
 *
 * The kernel has no indirect draws, so ExecuteIndirect is made when the list is executed: the list keeps a copy of its state at the call, the argument buffer is read then (after
 * everything before it has run) and the commands it holds are recorded as a list of their own and run. The arguments may set root constants, root views, a vertex buffer and an index buffer.
 *
 * A bundle records the calls it gets (BUNDLE_LOG) and ExecuteBundle makes them on the list that executes it, so it takes the targets, viewport and the rest from that list.
 *
 * Tiled resources are the kernel's reserved allocations: buffers, and textures of the formats with D3D12_FORMAT_SUPPORT2_TILED (format_tiled) on Direct3D's standard tile shapes
 * (tile_layout: 256 x 256 texels of 8 bits down to 64 x 64 of 128), the levels below a tile in either direction packed after the others over as many tiles as they fill.
 * UpdateTileMappings maps their 64 KiB tiles to places in heaps at once (the queue is synchronous, so that is in order with the lists executed before) and keeps the mapping for
 * CopyTileMappings; CopyTiles moves the bytes of tiles to and from a buffer with CopyBuffer / CopyBufferImage (narrow for R8 / R8G8 / R16 / R16G16, which the kernel widens).
 * The video formats are not tiled (Direct3D has no tiles for them: CreateReservedResource refuses them as a format without the support).
 *
 * Predication (SetPredication) cuts the list into chunks that carry the predicate: when a chunk is run its 64-bit value is read and the chunk is skipped or not.
 *
 * Stream output (SOSetTargets): a target is a buffer made with the kernel's stream output flag; it is bound before the draws and starts at the view's offset. A draw with no render target
 * gets a 1 x 1 one of the device's, since the kernel's passes need one. After the list ran, BufferFilledSizeLocation gets the bytes written since the bind (kQueryStreamOutput). */

/* ---- reading a buffer ----------------------------------------------------------------------------------------------------------------------------------------------------- */

static int res_read(Resource *r, UINT64 offset, UINT64 n, void *dst) {
  if (!r || offset > r->desc.Width || n > r->desc.Width - offset) return 0;
  if (r->shadow) { memcpy(dst, r->shadow + offset, (SIZE_T)n); return 1; }
  void *data = NULL;
  if (!KMT_OK(kmt_lock(r->d.dev->kdev, r->alloc, 0, KMT_LOCK_READ_ONLY, &data))) return 0;
  memcpy(dst, (BYTE *)data + offset, (SIZE_T)n);
  kmt_unlock(r->d.dev->kdev, r->alloc);
  return 1;
}

static int res_write(Resource *r, UINT64 offset, const void *src, UINT64 n) {
  if (!r || offset > r->desc.Width || n > r->desc.Width - offset) return 0;
  if (r->shadow) { memcpy(r->shadow + offset, src, (SIZE_T)n); res_mark_written(r, offset, offset + n); return 1; }
  void *data = NULL;
  if (!KMT_OK(kmt_lock(r->d.dev->kdev, r->alloc, 0, 0, &data))) return 0;
  memcpy((BYTE *)data + offset, src, (SIZE_T)n);
  kmt_unlock(r->d.dev->kdev, r->alloc);
  return 1;
}

/* ---- queries ----------------------------------------------------------------------------------------------------------------------------------------------------------------- */

typedef struct QHeap {
  DObj d;
  D3D12_QUERY_HEAP_DESC desc;
  UINT alloc;
} QHeap;
static const GUID *const g_qheap_iids[] = {&IID_ID3D12Object, &IID_ID3D12DeviceChild, &IID_ID3D12Pageable, &IID_ID3D12QueryHeap, NULL};

static void qheap_destroy(DxObj *o) {
  QHeap *h = (QHeap *)o;
  if (h->alloc) kmt_destroy_allocation(h->d.dev->kdev, h->alloc);
  dobj_child_destroy(o);
}

/* The bytes of one query's result: 8 (occlusion counts, timestamps), a D3D12_QUERY_DATA_PIPELINE_STATISTICS (88), D3D12_QUERY_DATA_PIPELINE_STATISTICS1 (112),
 * D3D12_QUERY_DATA_SO_STATISTICS (16), a D3D12_QUERY_DATA_VIDEO_DECODE_STATISTICS (32: the kernel's DecodeFrame writes its first 16, video.inc). */
static UINT qheap_stride(D3D12_QUERY_HEAP_TYPE type) {
  switch (type) {
    case D3D12_QUERY_HEAP_TYPE_PIPELINE_STATISTICS: return sizeof(D3D12_QUERY_DATA_PIPELINE_STATISTICS);
    case D3D12_QUERY_HEAP_TYPE_PIPELINE_STATISTICS1: return sizeof(D3D12_QUERY_DATA_PIPELINE_STATISTICS1);
    case D3D12_QUERY_HEAP_TYPE_SO_STATISTICS: return sizeof(D3D12_QUERY_DATA_SO_STATISTICS);
    case D3D12_QUERY_HEAP_TYPE_VIDEO_DECODE_STATISTICS: return 32;
    default: return 8;
  }
}

static HRESULT STDMETHODCALLTYPE dev_CreateQueryHeap(Dev *This, const D3D12_QUERY_HEAP_DESC *desc, REFIID riid, void **out) {
  extern const ID3D12QueryHeapVtbl qheap_vtbl;
  if (out) *out = NULL;
  if (!desc || desc->Count == 0 || desc->Count > 131072) return E_INVALIDARG;
  const UINT features = This->caps.features;
  switch (desc->Type) {
    case D3D12_QUERY_HEAP_TYPE_OCCLUSION: case D3D12_QUERY_HEAP_TYPE_VIDEO_DECODE_STATISTICS: break;
    case D3D12_QUERY_HEAP_TYPE_TIMESTAMP: case D3D12_QUERY_HEAP_TYPE_COPY_QUEUE_TIMESTAMP:
      if (!(features & DEV_FEATURE_TIMESTAMP_QUERIES)) return DXGI_ERROR_UNSUPPORTED;      /* (an adapter whose GPU has no clock the kernel reads) */
      break;
    case D3D12_QUERY_HEAP_TYPE_PIPELINE_STATISTICS: case D3D12_QUERY_HEAP_TYPE_PIPELINE_STATISTICS1:
      if (!(features & DEV_FEATURE_STATISTICS_QUERIES)) return DXGI_ERROR_UNSUPPORTED;
      break;
    case D3D12_QUERY_HEAP_TYPE_SO_STATISTICS:
      if ((features & (DEV_FEATURE_STATISTICS_QUERIES | DEV_FEATURE_STREAM_OUTPUT)) != (DEV_FEATURE_STATISTICS_QUERIES | DEV_FEATURE_STREAM_OUTPUT)) return DXGI_ERROR_UNSUPPORTED;
      break;
    default: return E_INVALIDARG;
  }
  QHeap *h = dobj_new(sizeof *h, This, &qheap_vtbl, g_qheap_iids, qheap_destroy);
  if (!h) return E_OUTOFMEMORY;
  h->desc = *desc;
  KmtAllocDesc ad;
  memset(&ad, 0, sizeof ad);
  ad.flags = KA_QUERY;
  ad.size = (UINT64)desc->Count * qheap_stride(desc->Type);
  const NTSTATUS st = kmt_create_allocation(This->kdev, &ad, &h->alloc, NULL, NULL);
  if (!KMT_OK(st)) { dx_Release(OBJ(h)); return hr_from(st); }
  return query_out((IUnknown *)h, riid, out);
}

/* Whether a query type goes with a heap type (BeginQuery, EndQuery and ResolveQueryData take nothing else). */
static int query_fits_heap(D3D12_QUERY_TYPE t, D3D12_QUERY_HEAP_TYPE h) {
  switch (t) {
    case D3D12_QUERY_TYPE_OCCLUSION: case D3D12_QUERY_TYPE_BINARY_OCCLUSION: return h == D3D12_QUERY_HEAP_TYPE_OCCLUSION;
    case D3D12_QUERY_TYPE_TIMESTAMP: return h == D3D12_QUERY_HEAP_TYPE_TIMESTAMP || h == D3D12_QUERY_HEAP_TYPE_COPY_QUEUE_TIMESTAMP;
    case D3D12_QUERY_TYPE_PIPELINE_STATISTICS: return h == D3D12_QUERY_HEAP_TYPE_PIPELINE_STATISTICS;
    case D3D12_QUERY_TYPE_PIPELINE_STATISTICS1: return h == D3D12_QUERY_HEAP_TYPE_PIPELINE_STATISTICS1;
    case D3D12_QUERY_TYPE_SO_STATISTICS_STREAM0: case D3D12_QUERY_TYPE_SO_STATISTICS_STREAM1: case D3D12_QUERY_TYPE_SO_STATISTICS_STREAM2: case D3D12_QUERY_TYPE_SO_STATISTICS_STREAM3:
      return h == D3D12_QUERY_HEAP_TYPE_SO_STATISTICS;
    case D3D12_QUERY_TYPE_VIDEO_DECODE_STATISTICS: return h == D3D12_QUERY_HEAP_TYPE_VIDEO_DECODE_STATISTICS;
    default: return 0;
  }
}
/* Whether a list of `type` runs a query of type t: copy lists only timestamps (into COPY_QUEUE_TIMESTAMP heaps), compute lists timestamps and pipeline statistics, direct
 * lists all but the copy queue's timestamps and video decode statistics (a video list's: video.inc). */
static int query_fits_list(D3D12_COMMAND_LIST_TYPE type, D3D12_QUERY_TYPE t, D3D12_QUERY_HEAP_TYPE h) {
  if (t == D3D12_QUERY_TYPE_VIDEO_DECODE_STATISTICS) return 0;
  if (type == D3D12_COMMAND_LIST_TYPE_COPY) return t == D3D12_QUERY_TYPE_TIMESTAMP && h == D3D12_QUERY_HEAP_TYPE_COPY_QUEUE_TIMESTAMP;
  if (h == D3D12_QUERY_HEAP_TYPE_COPY_QUEUE_TIMESTAMP) return 0;
  if (type == D3D12_COMMAND_LIST_TYPE_COMPUTE) return t == D3D12_QUERY_TYPE_TIMESTAMP || t == D3D12_QUERY_TYPE_PIPELINE_STATISTICS || t == D3D12_QUERY_TYPE_PIPELINE_STATISTICS1;
  return 1;
}

/* The kernel's query kind of a Direct3D 12 one (CommandStream.hpp: 0 occlusion, 1 occlusion predicate, 6 timestamp, 11 pipeline statistics, 12 pipeline statistics 1, 13 stream output
 * statistics with the stream in bits 8-9). */
#define KQ_ACCUMULATE (1u << 16)      /* kQueryAccumulate: the counts are added to what the place holds */
static UINT query_kind(D3D12_QUERY_TYPE t) {
  switch (t) {
    case D3D12_QUERY_TYPE_OCCLUSION: return 0;
    case D3D12_QUERY_TYPE_BINARY_OCCLUSION: return 1;
    case D3D12_QUERY_TYPE_PIPELINE_STATISTICS: return 11;
    case D3D12_QUERY_TYPE_PIPELINE_STATISTICS1: return 12;
    case D3D12_QUERY_TYPE_SO_STATISTICS_STREAM0: case D3D12_QUERY_TYPE_SO_STATISTICS_STREAM1: case D3D12_QUERY_TYPE_SO_STATISTICS_STREAM2: case D3D12_QUERY_TYPE_SO_STATISTICS_STREAM3:
      return 13u | (UINT)(t - D3D12_QUERY_TYPE_SO_STATISTICS_STREAM0) << 8;
    default: return 6;
  }
}
/* The kernel's device queries a query of `kind` takes in a stream (a stream output statistics query two, the others one). */
static UINT query_weight(UINT kind) { return (kind & 0xFF) == 13 ? 2 : 1; }

/* While predication is in force, a command Direct3D 12 does not predicate goes into a chunk of its own without the predicate (returns whether it did: the caller ends it with
 * unpredicated_end, which goes back to a chunk that has it). */
static int unpredicated_begin(CmdList *l) {
  if (!l->pred) return 0;
  end_pass(l);
  Resource *p = l->pred;
  l->pred = NULL;
  chunk_new(l);
  l->pred = p;
  return 1;
}
static void unpredicated_end(CmdList *l, int split) {
  if (!split) return;
  end_pass(l);
  chunk_new(l);
}

static void begin_query_packet(CmdList *l, const struct OpenQuery *q, UINT flags) {
  UINT w[3] = {alloc_index(l, q->heap->alloc), q->index * qheap_stride(q->heap->desc.Type), q->kind | flags};
  packet(l, OP_BEGIN_QUERY, w, 3);
  chunk_cur(l)->queries += query_weight(q->kind);
}
static void end_query_packet(CmdList *l, const struct OpenQuery *q) {
  UINT w[2] = {alloc_index(l, q->heap->alloc), q->index * qheap_stride(q->heap->desc.Type)};
  packet(l, OP_END_QUERY, w, 2);
}
/* The end of a chunk the open queries go on after (chunk_new, ExecuteIndirect): their part in it ends - each one's own device query, and the groups'. The chunk has room
 * (CHUNK_BYTES leaves it for an EndQuery of every device query it has). */
static void queries_suspend(CmdList *l) {
  Chunk *c = chunk_cur(l);
  for (UINT i = 0; i < l->nopen_q; ++i)
    if (!l->open_q[i].grouped) end_query_packet(l, &l->open_q[i]);
  if (c && c->fans_open) {
    for (UINT f = 0; f < c->nfans; ++f) {
      UINT w[2] = {alloc_index(l, c->fan_scratch), c->fans[f].slot * QUERY_SCRATCH_STRIDE};
      packet(l, OP_END_QUERY, w, 2);
    }
    c->fans_open = 0;
  }
}
/* The list's scratch allocation of the groups' results (one slot of QUERY_SCRATCH_STRIDE bytes for each device query a chunk may have); 0 when it cannot be made. */
static UINT query_scratch(CmdList *l) {
  if (l->query_scratch) return l->query_scratch;
  KmtAllocDesc ad;
  memset(&ad, 0, sizeof ad);
  ad.flags = KA_QUERY;
  ad.size = (UINT64)CHUNK_QUERIES * QUERY_SCRATCH_STRIDE;
  if (!KMT_OK(kmt_create_allocation(l->d.dev->kdev, &ad, &l->query_scratch, NULL, NULL))) l->query_scratch = 0;
  return l->query_scratch;
}
/* The start of the next chunk: they begin again, adding to what they counted. Up to GROUP_QUERIES each with a device query of its own; with more, those of each kind
 * share one (a QueryFan of the chunk), whose count is added to each of them after the chunk ran (queue.inc: chunk_fan_out). */
static void queries_resume(CmdList *l) {
  Chunk *c = chunk_cur(l);
  for (UINT i = 0; i < l->nopen_q; ++i) l->open_q[i].grouped = 0;
  if (l->nopen_q <= GROUP_QUERIES || !c || !query_scratch(l)) {
    for (UINT i = 0; i < l->nopen_q; ++i) begin_query_packet(l, &l->open_q[i], KQ_ACCUMULATE);
    return;
  }
  for (UINT i = 0; i < l->nopen_q; ++i) {
    struct OpenQuery *q = &l->open_q[i];
    if (q->grouped) continue;
    /* (a fan for q's kind, with every open query of the kind) */
    UINT n = 0;
    for (UINT k = i; k < l->nopen_q; ++k) n += l->open_q[k].kind == q->kind;
    QueryFan *grown = mem_grow(c->fans, (SIZE_T)(c->nfans + 1) * sizeof *grown);
    FanMember *members = mem_alloc((SIZE_T)n * sizeof *members);
    if (grown) c->fans = grown;
    if (!grown || !members) {
      mem_free(members);
      for (UINT k = i; k < l->nopen_q; ++k)      /* (no memory: the rest each with their own) */
        if (!l->open_q[k].grouped) begin_query_packet(l, &l->open_q[k], KQ_ACCUMULATE);
      break;
    }
    QueryFan *f = &c->fans[c->nfans];
    f->kind = q->kind, f->slot = c->nfans, f->members = members, f->nmembers = 0;
    ++c->nfans;
    for (UINT k = i; k < l->nopen_q; ++k) {
      struct OpenQuery *m = &l->open_q[k];
      if (m->kind != q->kind) continue;
      m->grouped = 1;
      f->members[f->nmembers].alloc = m->heap->alloc;
      f->members[f->nmembers].offset = m->index * qheap_stride(m->heap->desc.Type);
      ++f->nmembers;
    }
    c->fan_scratch = l->query_scratch;
    c->fans_open = 1;
    UINT w[3] = {alloc_index(l, l->query_scratch), f->slot * QUERY_SCRATCH_STRIDE, q->kind};
    packet(l, OP_BEGIN_QUERY, w, 3);
    c->queries += query_weight(q->kind);
  }
}
static void queries_end_all(CmdList *l) {
  if (!l->nopen_q || !chunk_cur(l)) return;
  queries_suspend(l);
  l->nopen_q = 0;
}
/* Room in the chunk for a query of `weight` more device queries and its packets (a new chunk when there is none: the open queries take theirs again in it). 0 when there is none. */
static int query_room(CmdList *l, UINT weight) {
  ensure_room(l, 512, 4);
  if (chunk_cur(l)->queries + weight > CHUNK_QUERIES) { end_pass(l); chunk_new(l); }
  return chunk_cur(l) && chunk_cur(l)->queries + weight <= CHUNK_QUERIES;
}
/* Whether a fan of the current chunk adds to the result at (alloc, offset) after the chunk ran. */
static int fan_member(CmdList *l, UINT alloc, UINT offset) {
  const Chunk *c = chunk_cur(l);
  if (!c) return 0;
  for (UINT f = 0; f < c->nfans; ++f)
    for (UINT m = 0; m < c->fans[f].nmembers; ++m)
      if (c->fans[f].members[m].alloc == alloc && c->fans[f].members[m].offset == offset) return 1;
  return 0;
}

static void begin_query(CmdList *l, QHeap *h, UINT index, D3D12_QUERY_TYPE type, UINT kind) {
  for (UINT i = 0; i < l->nopen_q; ++i)
    if (l->open_q[i].heap == h && l->open_q[i].index == index) return;      /* (begun already: an error the runtime leaves to the debug layer; it goes on as it was) */
  if (l->nopen_q == l->cap_open_q) {
    const UINT cap = l->cap_open_q ? l->cap_open_q * 2 : 16;
    struct OpenQuery *n = mem_grow(l->open_q, (SIZE_T)cap * sizeof *n);
    if (!n) return;      /* (no memory: not begun, and its End finds nothing) */
    l->open_q = n;
    l->cap_open_q = cap;
  }
  const int split = unpredicated_begin(l);
  /* (the place a fan of this chunk adds to after it ran: the query begins in a chunk after it, or the fan would add the last query's count to this one's) */
  if (fan_member(l, h->alloc, index * qheap_stride(h->desc.Type))) { end_pass(l); chunk_new(l); }
  if (query_room(l, query_weight(kind))) {
    struct OpenQuery *q = &l->open_q[l->nopen_q];
    q->heap = h, q->index = index, q->type = type, q->kind = kind, q->grouped = 0;
    begin_query_packet(l, q, 0);
    ++l->nopen_q;
  }
  unpredicated_end(l, split);
}

static void STDMETHODCALLTYPE list_BeginQuery(CmdList *l, ID3D12QueryHeap *heap, D3D12_QUERY_TYPE type, UINT index) {
  QHeap *h = (QHeap *)heap;
  /* (a timestamp only ends; a query whose type is not the heap's, past its end or on a list that does not run it is an error the runtime ignores) */
  if (l->bundle || !h || index >= h->desc.Count || type == D3D12_QUERY_TYPE_TIMESTAMP || !query_fits_heap(type, h->desc.Type) || !query_fits_list(l->type, type, h->desc.Type)) return;
  begin_query(l, h, index, type, query_kind(type));
}

/* A query of one of the kernel's kinds of one 64-bit value (graphics::QueryKind 0 .. 10: 0 occlusion, 1 occlusion predicate, 5 pixel shader invocations, 8 | stream << 8
 * stream output primitives needed ...) into slot `index` of an occlusion heap, for the runtimes layered on this one (TcosD3D12BeginQueryKind). EndQuery with
 * D3D12_QUERY_TYPE_OCCLUSION ends it. */
static void list_begin_query_kind(CmdList *l, QHeap *h, UINT index, UINT kind) {
  if (l->bundle || !h || h->desc.Type != D3D12_QUERY_HEAP_TYPE_OCCLUSION || index >= h->desc.Count || (kind & 0xFF) > 10 || (kind & ~0x3FFu)) return;
  begin_query(l, h, index, D3D12_QUERY_TYPE_OCCLUSION, kind);
}

static void STDMETHODCALLTYPE list_EndQuery(CmdList *l, ID3D12QueryHeap *heap, D3D12_QUERY_TYPE type, UINT index) {
  QHeap *h = (QHeap *)heap;
  if (l->bundle || !h || index >= h->desc.Count || !query_fits_heap(type, h->desc.Type) || !query_fits_list(l->type, type, h->desc.Type)) return;
  if (type == D3D12_QUERY_TYPE_TIMESTAMP) {
    /* (the time it is run: begun and ended at once) */
    const int split = unpredicated_begin(l);
    if (query_room(l, 1)) {
      const struct OpenQuery q = {h, index, type, 6, 0};
      begin_query_packet(l, &q, 0);
      end_query_packet(l, &q);
    }
    unpredicated_end(l, split);
    return;
  }
  for (UINT i = 0; i < l->nopen_q; ++i) {
    if (l->open_q[i].heap != h || l->open_q[i].index != index || l->open_q[i].type != type) continue;
    const int split = unpredicated_begin(l);
    ensure_room(l, 64, 4);
    if (l->open_q[i].grouped) {
      /* (counted in this chunk by its kind's fan: the chunk ends here, the fan adds its part after it ran, and the next chunk goes on without it) */
      l->open_q[i] = l->open_q[--l->nopen_q];
      end_pass(l);
      chunk_new(l);
    } else {
      end_query_packet(l, &l->open_q[i]);
      l->open_q[i] = l->open_q[--l->nopen_q];
    }
    unpredicated_end(l, split);
    return;
  }
  /* (one that was not begun in this list: nothing to end) */
}

/* The results of queries into a buffer, `offset` a multiple of 8: what each query wrote (a binary occlusion query 0 or 1, the statistics structures as they are). The type must be
 * the heap's, the queries inside it and the range inside the buffer; anything else is an error the runtime ignores. */
static void STDMETHODCALLTYPE list_ResolveQueryData(CmdList *l, ID3D12QueryHeap *heap, D3D12_QUERY_TYPE type, UINT start, UINT count, ID3D12Resource *dst, UINT64 offset) {
  QHeap *h = (QHeap *)heap;
  Resource *d = (Resource *)dst;
  if (l->bundle || !h || !d || !count || start > h->desc.Count || count > h->desc.Count - start || offset % 8 || !query_fits_heap(type, h->desc.Type)) return;
  if (d->desc.Dimension != D3D12_RESOURCE_DIMENSION_BUFFER || !d->alloc) return;
  const UINT stride = qheap_stride(h->desc.Type);
  const UINT64 bytes = (UINT64)count * stride;
  if (offset > d->desc.Width || bytes > d->desc.Width - offset || offset > 0xFFFFFFFFu) return;
  const int split = unpredicated_begin(l);
  end_pass(l);
  /* (a fan of this chunk adds to the results after the chunk ran: the copy goes into the next one) */
  int fanned = 0;
  for (UINT i = start; i < start + count && !fanned; ++i) fanned = fan_member(l, h->alloc, i * stride);
  if (fanned) chunk_new(l);
  ensure_room(l, 256, 4);
  UINT w[5] = {alloc_index(l, d->alloc), (UINT)offset, alloc_index(l, h->alloc), start * stride, (UINT)bytes};
  packet(l, OP_COPY_BUFFER, w, 5);
  unpredicated_end(l, split);
}

/* ---- command signatures and indirect execution ------------------------------------------------------------------------------------------------------------------------- */

typedef struct CmdSig {
  DObj d;
  UINT stride, nargs;
  D3D12_INDIRECT_ARGUMENT_DESC args[8];
  RootSig *rs;
} CmdSig;
static const GUID *const g_sig_iids[] = {&IID_ID3D12Object, &IID_ID3D12DeviceChild, &IID_ID3D12Pageable, &IID_ID3D12CommandSignature, NULL};

static void sig_destroy(DxObj *o) {
  CmdSig *s = (CmdSig *)o;
  if (s->rs) dx_Release(OBJ(s->rs));
  dobj_child_destroy(o);
}

static HRESULT STDMETHODCALLTYPE dev_CreateCommandSignature(Dev *This, const D3D12_COMMAND_SIGNATURE_DESC *desc, ID3D12RootSignature *rs, REFIID riid, void **out) {
  extern const ID3D12CommandSignatureVtbl sig_vtbl;
  if (!desc || desc->NumArgumentDescs == 0 || desc->NumArgumentDescs > 8 || !desc->pArgumentDescs || desc->ByteStride == 0) return E_INVALIDARG;
  int needs_signature = 0;
  for (UINT i = 0; i < desc->NumArgumentDescs; ++i) {
    const D3D12_INDIRECT_ARGUMENT_TYPE t = desc->pArgumentDescs[i].Type;
    if (t > D3D12_INDIRECT_ARGUMENT_TYPE_UNORDERED_ACCESS_VIEW) return DXGI_ERROR_UNSUPPORTED;
    if (t >= D3D12_INDIRECT_ARGUMENT_TYPE_CONSTANT && t != D3D12_INDIRECT_ARGUMENT_TYPE_VERTEX_BUFFER_VIEW && t != D3D12_INDIRECT_ARGUMENT_TYPE_INDEX_BUFFER_VIEW) needs_signature = 1;
    if (t == D3D12_INDIRECT_ARGUMENT_TYPE_VERTEX_BUFFER_VIEW && desc->pArgumentDescs[i].VertexBuffer.Slot >= This->caps.max_vertex_buffers) return DXGI_ERROR_UNSUPPORTED;
  }
  const D3D12_INDIRECT_ARGUMENT_TYPE last = desc->pArgumentDescs[desc->NumArgumentDescs - 1].Type;
  if (last != D3D12_INDIRECT_ARGUMENT_TYPE_DRAW && last != D3D12_INDIRECT_ARGUMENT_TYPE_DRAW_INDEXED && last != D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH) return E_INVALIDARG;
  if (needs_signature && !rs) return E_INVALIDARG;
  CmdSig *s = dobj_new(sizeof *s, This, &sig_vtbl, g_sig_iids, sig_destroy);
  if (!s) return E_OUTOFMEMORY;
  s->stride = desc->ByteStride;
  s->nargs = desc->NumArgumentDescs;
  memcpy(s->args, desc->pArgumentDescs, s->nargs * sizeof s->args[0]);
  if (rs) { s->rs = (RootSig *)rs; dx_AddRef(OBJ(rs)); }
  return query_out((IUnknown *)s, riid, out);
}

typedef struct Indirect {
  CmdList *state;           /* a copy of the list at the call */
  CmdSig *sig;
  Resource *args, *count;
  UINT64 args_offset, count_offset;
  UINT max;
} Indirect;

static void indirect_free(struct Indirect *i) {
  if (i->state) mem_free(i->state->open_q);      /* (its own copy of the open queries) */
  mem_free(i->state);
  mem_free(i);
}

static void chunk_item(CmdList *l, Indirect *in) {
  if (l->nchunks == l->cap_chunks) {
    const UINT cap = l->cap_chunks ? l->cap_chunks * 2 : 4;
    Chunk **n = mem_grow(l->chunks, cap * sizeof *n);
    if (!n) { indirect_free(in); return; }
    l->chunks = n;
    l->cap_chunks = cap;
  }
  Chunk *c = mem_alloc(sizeof *c);
  if (!c) { indirect_free(in); return; }
  c->indirect = in;
  c->pred = l->pred;
  c->pred_off = l->pred_off;
  c->pred_op = l->pred_op;
  l->chunks[l->nchunks++] = c;
}

static void STDMETHODCALLTYPE list_ExecuteIndirect(CmdList *l, ID3D12CommandSignature *sig, UINT max, ID3D12Resource *args, UINT64 args_offset, ID3D12Resource *count, UINT64 count_offset) {
  keep(l, (IUnknown *)sig);
  BUNDLE_LOG(l, B_INDIRECT, (UINT64)(UINT_PTR)sig, max, (UINT64)(UINT_PTR)args, args_offset, (UINT64)(UINT_PTR)count, count_offset);
  if (!sig || !args || !max) return;
  end_pass(l);
  if (l->nopen_q) queries_suspend(l);      /* (the open queries go on in the commands made from the call, and in the chunk after it) */
  Indirect *in = mem_alloc(sizeof *in);
  if (!in) return;
  in->state = mem_alloc(sizeof(CmdList));
  if (!in->state) { mem_free(in); return; }
  memcpy(in->state, l, sizeof *l);
  CmdList *s = in->state;
  s->chunks = NULL; s->nchunks = s->cap_chunks = 0;
  s->refs = NULL; s->nrefs = s->cap_refs = 0;
  s->log = NULL; s->nlog = s->cap_log = 0;
  s->bundle = 0; s->pass_open = 0; s->closed = 0;      /* (the open queries stay: the commands made from the call go on with them) */
  s->open_q = NULL; s->cap_open_q = 0; s->nopen_q = 0;
  s->query_scratch = 0;      /* (the list's: the expansion uses it, but does not own it) */
  if (l->nopen_q) {
    s->open_q = mem_alloc((SIZE_T)l->nopen_q * sizeof *s->open_q);
    if (!s->open_q) { indirect_free(in); return; }
    memcpy(s->open_q, l->open_q, (SIZE_T)l->nopen_q * sizeof *s->open_q);
    s->cap_open_q = s->nopen_q = l->nopen_q;
  }
  if (l->nopen_q > GROUP_QUERIES) (void)query_scratch(l);      /* (the expansion groups them as the list does, with the list's scratch) */
  s->query_scratch = l->query_scratch;
  in->sig = (CmdSig *)sig;
  in->args = (Resource *)args;
  in->count = (Resource *)count;
  in->args_offset = args_offset;
  in->count_offset = count_offset;
  in->max = max;
  l->pending_clear = 0;      /* (the copy has it: it is applied by the first pass made from it) */
  chunk_item(l, in);
  chunk_new(l);
}

/* The commands of the call as a list of their own (the caller runs its chunks and frees it); NULL if the arguments cannot be read. */
static CmdList *indirect_expand(Indirect *in) {
  const CmdSig *sig = in->sig;
  UINT n = in->max;
  if (in->count) {
    UINT c = 0;
    if (!res_read(in->count, in->count_offset, 4, &c)) return NULL;
    if (c < n) n = c;
  }
  if (!n) return NULL;
  if ((UINT64)n * sig->stride > (1u << 22)) return NULL;
  BYTE *data = mem_alloc((SIZE_T)n * sig->stride);
  if (!data) return NULL;
  if (!res_read(in->args, in->args_offset, (UINT64)n * sig->stride, data)) { mem_free(data); return NULL; }
  CmdList *t = mem_alloc(sizeof *t);
  if (!t) { mem_free(data); return NULL; }
  memcpy(t, in->state, sizeof *t);
  t->dirty_gfx = t->dirty_cs = t->dirty_heaps = 1;
  t->pred = NULL;      /* (the call as a whole is the predicated thing) */
  if (!chunk_new(t)) { mem_free(t); mem_free(data); return NULL; }
  const int compute = sig->args[sig->nargs - 1].Type == D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH;
  Binding *binding = compute ? &t->cs : &t->gfx;
  int *dirty = compute ? &t->dirty_cs : &t->dirty_gfx;
  for (UINT i = 0; i < n; ++i) {
    const BYTE *p = data + (SIZE_T)i * sig->stride;
    for (UINT k = 0; k < sig->nargs; ++k) {
      const D3D12_INDIRECT_ARGUMENT_DESC *a = &sig->args[k];
      const UINT *w = (const UINT *)p;
      switch (a->Type) {
        case D3D12_INDIRECT_ARGUMENT_TYPE_DRAW: list_DrawInstanced(t, w[0], w[1], w[2], w[3]); p += 16; break;
        case D3D12_INDIRECT_ARGUMENT_TYPE_DRAW_INDEXED: list_DrawIndexedInstanced(t, w[0], w[1], w[2], (INT)w[3], w[4]); p += 20; break;
        case D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH: list_Dispatch(t, w[0], w[1], w[2]); p += 12; break;
        case D3D12_INDIRECT_ARGUMENT_TYPE_CONSTANT:
          set_constants(t, binding, dirty, a->Constant.RootParameterIndex, a->Constant.Num32BitValuesToSet, w, a->Constant.DestOffsetIn32BitValues);
          p += 4 * a->Constant.Num32BitValuesToSet;
          break;
        case D3D12_INDIRECT_ARGUMENT_TYPE_VERTEX_BUFFER_VIEW: {
          const D3D12_VERTEX_BUFFER_VIEW v = {*(const UINT64 *)p, w[2], w[3]};
          list_IASetVertexBuffers(t, a->VertexBuffer.Slot, 1, &v);
          p += 16;
          break;
        }
        case D3D12_INDIRECT_ARGUMENT_TYPE_INDEX_BUFFER_VIEW: {
          const D3D12_INDEX_BUFFER_VIEW v = {*(const UINT64 *)p, w[2], (DXGI_FORMAT)w[3]};
          list_IASetIndexBuffer(t, &v);
          p += 16;
          break;
        }
        case D3D12_INDIRECT_ARGUMENT_TYPE_CONSTANT_BUFFER_VIEW: set_view(binding, dirty, a->ConstantBufferView.RootParameterIndex, 2, *(const UINT64 *)p); p += 8; break;
        case D3D12_INDIRECT_ARGUMENT_TYPE_SHADER_RESOURCE_VIEW: set_view(binding, dirty, a->ShaderResourceView.RootParameterIndex, 3, *(const UINT64 *)p); p += 8; break;
        case D3D12_INDIRECT_ARGUMENT_TYPE_UNORDERED_ACCESS_VIEW: set_view(binding, dirty, a->UnorderedAccessView.RootParameterIndex, 4, *(const UINT64 *)p); p += 8; break;
        default: break;
      }
    }
  }
  mem_free(data);
  end_pass(t);
  if (t->nopen_q) queries_suspend(t);
  return t;
}

/* ---- bundles ---------------------------------------------------------------------------------------------------------------------------------------------------------------- */

static void bundle_log(CmdList *l, UINT id, const UINT64 a[6], const UINT *data, UINT ndata) {
  if (l->nlog == l->cap_log) {
    const UINT cap = l->cap_log ? l->cap_log * 2 : 32;
    LogEntry *n = mem_grow(l->log, cap * sizeof *n);
    if (!n) return;
    l->log = n;
    l->cap_log = cap;
  }
  LogEntry *e = &l->log[l->nlog];
  memset(e, 0, sizeof *e);
  e->id = id;
  memcpy(e->a, a, sizeof e->a);
  if (data && ndata && ndata <= 64) {
    e->data = mem_alloc((SIZE_T)ndata * 4);
    if (!e->data) return;
    memcpy(e->data, data, (SIZE_T)ndata * 4);
    e->ndata = ndata;
  }
  l->nlog++;
}

static void STDMETHODCALLTYPE list_ExecuteBundle(CmdList *l, ID3D12GraphicsCommandList *bundle) {
  CmdList *b = (CmdList *)bundle;
  if (!b || !b->bundle || !b->closed || l->bundle) return;
  keep(l, (IUnknown *)bundle);
  /* (the view instance mask: a bundle starts with 0, not its caller's, and the caller has the bundle's last mask after it - its own if the bundle set none) */
  const UINT caller_mask = l->view_mask;
  int mask_set = 0;
  l->view_mask = 0;
  for (UINT i = 0; i < b->nlog; ++i) {
    const LogEntry *e = &b->log[i];
    const UINT64 *a = e->a;
    switch (e->id) {
      case B_PSO: list_SetPipelineState(l, (ID3D12PipelineState *)(UINT_PTR)a[0]); break;
      case B_TOPOLOGY: list_IASetPrimitiveTopology(l, (D3D12_PRIMITIVE_TOPOLOGY)a[0]); break;
      case B_STRIP_CUT: list_IASetIndexBufferStripCutValue(l, (D3D12_INDEX_BUFFER_STRIP_CUT_VALUE)a[0]); break;
      case B_STENCIL_REF: list_OMSetStencilRef(l, (UINT)a[0]); break;
      case B_STENCIL_REFS: list_OMSetFrontAndBackStencilRef(l, (UINT)a[0], (UINT)a[1]); break;
      case B_DEPTH_BIAS: {
        float f[3];
        for (UINT c = 0; c < 3; ++c) { const UINT bits = (UINT)a[c]; memcpy(&f[c], &bits, 4); }
        list_RSSetDepthBias(l, f[0], f[1], f[2]);
        break;
      }
      case B_BLEND_FACTOR: {
        float f[4];
        for (UINT c = 0; c < 4; ++c) { const UINT bits = (UINT)a[c]; memcpy(&f[c], &bits, 4); }
        list_OMSetBlendFactor(l, f);
        break;
      }
      case B_INDEX_BUFFER: {
        const D3D12_INDEX_BUFFER_VIEW v = {a[0], (UINT)a[1], (DXGI_FORMAT)a[2]};
        list_IASetIndexBuffer(l, a[0] ? &v : NULL);
        break;
      }
      case B_VERTEX_BUFFERS: {
        D3D12_VERTEX_BUFFER_VIEW v[8];
        const UINT n = e->ndata / 4 < 8 ? e->ndata / 4 : 8;
        for (UINT k = 0; k < n; ++k) {
          v[k].BufferLocation = e->data[4 * k] | ((UINT64)e->data[4 * k + 1] << 32);
          v[k].SizeInBytes = e->data[4 * k + 2];
          v[k].StrideInBytes = e->data[4 * k + 3];
        }
        if (n) list_IASetVertexBuffers(l, (UINT)a[0], n, v);
        break;
      }
      case B_HEAPS: {
        ID3D12DescriptorHeap *hs[2] = {(ID3D12DescriptorHeap *)(UINT_PTR)a[1], (ID3D12DescriptorHeap *)(UINT_PTR)a[2]};
        list_SetDescriptorHeaps(l, (UINT)a[0], hs);
        break;
      }
      case B_GRAPHICS_SIGNATURE: list_SetGraphicsRootSignature(l, (ID3D12RootSignature *)(UINT_PTR)a[0]); break;
      case B_COMPUTE_SIGNATURE: list_SetComputeRootSignature(l, (ID3D12RootSignature *)(UINT_PTR)a[0]); break;
      case B_GRAPHICS_CONSTANTS: list_SetGraphicsRoot32BitConstants(l, (UINT)a[0], e->ndata, e->data, (UINT)a[1]); break;
      case B_COMPUTE_CONSTANTS: list_SetComputeRoot32BitConstants(l, (UINT)a[0], e->ndata, e->data, (UINT)a[1]); break;
      case B_GRAPHICS_CBV: list_SetGraphicsRootConstantBufferView(l, (UINT)a[0], a[1]); break;
      case B_GRAPHICS_SRV: list_SetGraphicsRootShaderResourceView(l, (UINT)a[0], a[1]); break;
      case B_GRAPHICS_UAV: list_SetGraphicsRootUnorderedAccessView(l, (UINT)a[0], a[1]); break;
      case B_COMPUTE_CBV: list_SetComputeRootConstantBufferView(l, (UINT)a[0], a[1]); break;
      case B_COMPUTE_SRV: list_SetComputeRootShaderResourceView(l, (UINT)a[0], a[1]); break;
      case B_COMPUTE_UAV: list_SetComputeRootUnorderedAccessView(l, (UINT)a[0], a[1]); break;
      case B_GRAPHICS_TABLE: list_SetGraphicsRootDescriptorTable(l, (UINT)a[0], (D3D12_GPU_DESCRIPTOR_HANDLE){a[1]}); break;
      case B_COMPUTE_TABLE: list_SetComputeRootDescriptorTable(l, (UINT)a[0], (D3D12_GPU_DESCRIPTOR_HANDLE){a[1]}); break;
      case B_DRAW: list_DrawInstanced(l, (UINT)a[0], (UINT)a[1], (UINT)a[2], (UINT)a[3]); break;
      case B_DRAW_INDEXED: list_DrawIndexedInstanced(l, (UINT)a[0], (UINT)a[1], (UINT)a[2], (INT)(UINT)a[3], (UINT)a[4]); break;
      case B_DISPATCH: list_Dispatch(l, (UINT)a[0], (UINT)a[1], (UINT)a[2]); break;
      case B_INDIRECT:
        list_ExecuteIndirect(l, (ID3D12CommandSignature *)(UINT_PTR)a[0], (UINT)a[1], (ID3D12Resource *)(UINT_PTR)a[2], a[3], (ID3D12Resource *)(UINT_PTR)a[4], a[5]);
        break;
      case B_DEPTH_BOUNDS: {
        float f[2];
        for (UINT c = 0; c < 2; ++c) { const UINT bits = (UINT)a[c]; memcpy(&f[c], &bits, 4); }
        list_OMSetDepthBounds(l, f[0], f[1]);
        break;
      }
      case B_VIEW_MASK: list_SetViewInstanceMask(l, (UINT)a[0]); mask_set = 1; break;
      case B_SHADING_RATE: {
        const D3D12_SHADING_RATE_COMBINER c[2] = {(D3D12_SHADING_RATE_COMBINER)a[1], (D3D12_SHADING_RATE_COMBINER)a[2]};
        list_RSSetShadingRate(l, (D3D12_SHADING_RATE)a[0], c);
        break;
      }
      case B_SHADING_RATE_IMAGE: list_RSSetShadingRateImage(l, (ID3D12Resource *)(UINT_PTR)a[0]); break;
      default: break;
    }
  }
  if (!mask_set) l->view_mask = caller_mask;
}

/* ---- tiled resources ----------------------------------------------------------------------------------------------------------------------------------------------------- */

static HRESULT STDMETHODCALLTYPE dev_CreateReservedResource(Dev *This, const D3D12_RESOURCE_DESC *desc, D3D12_RESOURCE_STATES state, const D3D12_CLEAR_VALUE *clear, REFIID riid, void **out) {
  D3D12_HEAP_PROPERTIES props;
  Resource *r = NULL;
  if (!desc) return E_INVALIDARG;
  memset(&props, 0, sizeof props);
  props.Type = D3D12_HEAP_TYPE_DEFAULT;
  props.CreationNodeMask = props.VisibleNodeMask = 1;
  const HRESULT hr = resource_make(This, &props, D3D12_HEAP_FLAG_NONE, desc, NULL, 0, 2, &r);
  if (FAILED(hr)) return hr;
  return query_out((IUnknown *)r, riid, out);
}

/* GetResourceTiling: the numbering tile_layout gives (the kernel's). A buffer is one subresource of 64 KiB x 1 x 1 tiles; a texture has a subresource per level and slice (a
 * volume's levels), the standard ones with their tiles in x, y and z and the first tile's number, the packed ones D3D12_PACKED_TILE with the rest zero - D3D12_PACKED_MIP_INFO
 * says where the packed tiles of the first slice start (each slice's are that far into its tiles) and how many each slice has. The tile shape is the format's standard one
 * (as drivers give it, even when every level is packed). `*count` in: how many subresource tilings fit from `first` on; out: how many were written. A resource that is not reserved has no tiles: zeros. */
static void STDMETHODCALLTYPE dev_GetResourceTiling(Dev *This, ID3D12Resource *resource, UINT *total, D3D12_PACKED_MIP_INFO *packed, D3D12_TILE_SHAPE *shape, UINT *count, UINT first,
                                                    D3D12_SUBRESOURCE_TILING *tilings) {
  const Resource *r = (const Resource *)resource;
  const int reserved = r && r->reserved;
  TileLayout t;
  memset(&t, 0, sizeof t);
  if (reserved) tile_layout(&r->desc, &t);
  if (total) *total = t.total;
  if (packed) {
    memset(packed, 0, sizeof *packed);
    if (reserved && !t.buffer) {
      packed->NumStandardMips = (UINT8)t.standard;
      packed->NumPackedMips = (UINT8)(t.mips - t.standard);
      packed->NumTilesForPackedMips = t.mips > t.standard ? t.tail_tiles : 0;
      packed->StartTileIndexInOverallResource = t.mips > t.standard ? t.tail_first : 0;
    }
  }
  if (shape) {
    memset(shape, 0, sizeof *shape);
    if (reserved && t.buffer) { shape->WidthInTexels = KTILE_BYTES; shape->HeightInTexels = 1; shape->DepthInTexels = 1; }
    /* (the standard tile shape also when every level is packed: the documentation says zeros, the drivers - and vkd3d-proton's conformance test of them - give the shape) */
    else if (reserved && t.tile_w) { shape->WidthInTexels = t.tile_w; shape->HeightInTexels = t.tile_h; shape->DepthInTexels = t.tile_d; }
  }
  if (count) {
    const UINT subresources = reserved ? t.mips * t.slices : 0;
    const UINT room = *count;
    UINT n = room == 0 || first >= subresources ? 0 : subresources - first;
    if (n > room) n = room;
    if (tilings)
      for (UINT i = 0; i < n; ++i) {
        const UINT sub = first + i, level = sub % t.mips, slice = sub / t.mips;
        memset(&tilings[i], 0, sizeof tilings[i]);
        if (level < t.standard) {
          tilings[i].WidthInTiles = t.across[level];
          tilings[i].HeightInTiles = (UINT16)t.down[level];
          tilings[i].DepthInTiles = (UINT16)t.deep[level];
          tilings[i].StartTileIndexInOverallResource = slice * t.per_slice + t.first[level];
        } else {
          tilings[i].StartTileIndexInOverallResource = D3D12_PACKED_TILE;      /* (packed: the packed mip info says where) */
        }
      }
    *count = n;
  }
}

/* Maps `count` tiles of the resource from `first` to the heap from heap tile `heap_tile` on (a NULL heap: nowhere), in the kernel and in the copy kept here. */
static void tile_flush(Dev *dev, Resource *r, UINT64 first, HeapObj *heap, UINT64 heap_tile, UINT64 count) {
  UINT request[7] = {ESC_UPDATE_TILE_MAPPINGS, r->alloc, (UINT)first, heap ? heap->alloc : 0, (UINT)(heap_tile * KTILE_BYTES), (UINT)((heap_tile * KTILE_BYTES) >> 32), (UINT)count};
  if (!KMT_OK(dev_escape(dev, request, 7, NULL, 0))) return;
  for (UINT64 k = 0; k < count && first + k < r->tile_count; ++k) {
    r->tile_map[first + k].heap = heap;
    r->tile_map[first + k].tile = heap_tile + k;
  }
}

#define MAX_REGION_TILES (1u << 24)      /* (the tiles one call may name: past this, a call is refused) */
#define OP_COPY_TILES 48                 /* the kernel's Op::CopyTiles: tiles' heap bytes to or from a buffer */

/* The tiles a region covers (D3D12_TILE_REGION_SIZE: a box of tiles, or a run of NumTiles), 0 for an empty one. */
static UINT64 region_size(const D3D12_TILE_REGION_SIZE *sz) { return sz->UseBox ? (UINT64)sz->Width * sz->Height * sz->Depth : sz->NumTiles; }

/* The tiles of UpdateTileMappings' regions, in order (`*out`, mem_free it; (UINT)-1 for a coordinate outside the resource). NULL sizes: the whole resource for one region
 * whose start is also NULL, one tile for each region otherwise; NULL starts: (0, 0, 0, 0). 0: no regions, or more tiles than MAX_REGION_TILES. */
static UINT update_region_tiles(const TileLayout *layout, UINT regions, const D3D12_TILED_RESOURCE_COORDINATE *starts, const D3D12_TILE_REGION_SIZE *sizes, UINT **out) {
  *out = NULL;
  const D3D12_TILE_REGION_SIZE whole = {layout->total, FALSE, 0, 0, 0}, one = {1, FALSE, 0, 0, 0};
  UINT64 count = 0;
  for (UINT i = 0; i < regions; ++i) count += region_size(sizes ? &sizes[i] : !starts && regions == 1 ? &whole : &one);
  if (count == 0 || count > MAX_REGION_TILES) return 0;
  UINT *tiles = mem_alloc((SIZE_T)count * sizeof(UINT));
  if (!tiles) return 0;
  UINT n = 0;
  for (UINT i = 0; i < regions; ++i) {
    const D3D12_TILED_RESOURCE_COORDINATE c = starts ? starts[i] : (D3D12_TILED_RESOURCE_COORDINATE){0, 0, 0, 0};
    n = region_tiles(layout, c, sizes ? sizes[i] : !starts && regions == 1 ? whole : one, tiles, n, (UINT)count);
  }
  *out = tiles;
  return n;
}

/* UpdateTileMappings: the regions' tiles, in order, get the ranges' places, in order - a range of sequential heap tiles (NONE), one heap tile for all of its tiles
 * (REUSE_SINGLE_TILE), nowhere (NULL) or their mappings left as they are (SKIP); NULL range flags are all NONE, NULL tile counts (one range) the regions' whole count, NULL heap
 * starts 0. A later region over the same tiles wins. Mapped at once in the kernel (the queue runs what it was given before synchronously) and kept for CopyTileMappings. The
 * runtime checks nothing here that Windows' does not (its debug layer's checks): a tile outside the resource or a range past the heap is left out. */
static void STDMETHODCALLTYPE queue_UpdateTileMappings(void *This, ID3D12Resource *resource, UINT regions, const D3D12_TILED_RESOURCE_COORDINATE *starts, const D3D12_TILE_REGION_SIZE *sizes,
                                                       ID3D12Heap *heap, UINT ranges, const D3D12_TILE_RANGE_FLAGS *flags, const UINT *heap_starts, const UINT *counts, D3D12_TILE_MAPPING_FLAGS mapping) {
  Resource *r = (Resource *)resource;
  HeapObj *h = (HeapObj *)heap;
  (void)mapping;      /* (NO_HAZARD: a promise - the queue is synchronous anyway) */
  if (!r || !r->reserved || !regions || !ranges || (!counts && ranges != 1)) return;
  TileLayout layout;
  tile_layout(&r->desc, &layout);
  UINT *tiles = NULL;
  const UINT n = update_region_tiles(&layout, regions, starts, sizes, &tiles);
  if (!tiles) return;
  UINT pos = 0;
  UINT64 run_first = 0, run_heap = 0, run_len = 0;
  int run_unmap = 0;
  for (UINT j = 0; j < ranges && pos < n; ++j) {
    const UINT f = flags ? (UINT)flags[j] : D3D12_TILE_RANGE_FLAG_NONE;
    const UINT c = counts ? counts[j] : n;
    const UINT start = heap_starts ? heap_starts[j] : 0;
    for (UINT k = 0; k < c && pos < n; ++k, ++pos) {
      const UINT tile = tiles[pos];
      const int skip = tile >= layout.total || (f & D3D12_TILE_RANGE_FLAG_SKIP) || (!(f & D3D12_TILE_RANGE_FLAG_NULL) && !h);
      if (skip) {
        if (run_len) { tile_flush(r->d.dev, r, run_first, run_unmap ? NULL : h, run_heap, run_len); run_len = 0; }
        continue;
      }
      const int unmap = (f & D3D12_TILE_RANGE_FLAG_NULL) != 0;
      const UINT64 heap_tile = (f & D3D12_TILE_RANGE_FLAG_REUSE_SINGLE_TILE) ? start : (UINT64)start + k;
      const int joins = run_len && run_unmap == unmap && tile == run_first + run_len && (unmap || (!(f & D3D12_TILE_RANGE_FLAG_REUSE_SINGLE_TILE) && heap_tile == run_heap + run_len));
      if (joins) { run_len++; continue; }
      if (run_len) tile_flush(r->d.dev, r, run_first, run_unmap ? NULL : h, run_heap, run_len);
      run_first = tile; run_heap = unmap ? 0 : heap_tile; run_len = 1; run_unmap = unmap;
    }
  }
  if (run_len) tile_flush(r->d.dev, r, run_first, run_unmap ? NULL : h, run_heap, run_len);
  mem_free(tiles);
}

/* CopyTileMappings: the destination region's tiles get the source region's mappings, tile for tile (the source's read first: the regions may overlap). */
static void STDMETHODCALLTYPE queue_CopyTileMappings(void *This, ID3D12Resource *dst, const D3D12_TILED_RESOURCE_COORDINATE *dst_start, ID3D12Resource *src,
                                                     const D3D12_TILED_RESOURCE_COORDINATE *src_start, const D3D12_TILE_REGION_SIZE *size, D3D12_TILE_MAPPING_FLAGS flags) {
  Resource *d = (Resource *)dst, *s = (Resource *)src;
  (void)flags;
  if (!d || !s || !d->reserved || !s->reserved || !dst_start || !src_start || !size) return;
  const UINT64 count = region_size(size);
  if (count == 0 || count > MAX_REGION_TILES) return;
  TileLayout dl, sl;
  tile_layout(&d->desc, &dl);
  tile_layout(&s->desc, &sl);
  UINT *a = mem_alloc((SIZE_T)count * 8);
  TileBind *copy = mem_alloc((SIZE_T)count * sizeof(TileBind));
  if (a && copy) {
    UINT *b = a + count;
    const UINT na = region_tiles(&dl, *dst_start, *size, a, 0, (UINT)count), nb = region_tiles(&sl, *src_start, *size, b, 0, (UINT)count);
    const UINT n = na < nb ? na : nb;
    for (UINT k = 0; k < n; ++k) copy[k] = b[k] < s->tile_count ? s->tile_map[b[k]] : (TileBind){0, 0};
    for (UINT k = 0; k < n; ++k)
      if (a[k] < d->tile_count && b[k] < s->tile_count) tile_flush(d->d.dev, d, a[k], copy[k].heap, copy[k].tile, 1);
  }
  mem_free(copy);
  mem_free(a);
}

/* CopyTiles: the region's tiles, each the 64 KiB its heap holds for it (the elements in the tile's rows - the "swizzled" layout of this driver), to or from the buffer from
 * `buffer_offset` on, one after the other (the kernel's CopyTiles: an unmapped tile reads as zeros, what is copied into one is dropped). Exactly one direction. */
static void STDMETHODCALLTYPE list_CopyTiles(CmdList *l, ID3D12Resource *resource, const D3D12_TILED_RESOURCE_COORDINATE *start, const D3D12_TILE_REGION_SIZE *size, ID3D12Resource *buffer,
                                             UINT64 buffer_offset, D3D12_TILE_COPY_FLAGS flags) {
  Resource *r = (Resource *)resource, *b = (Resource *)buffer;
  if (l->bundle || !r || !b || !r->reserved || !start || !size || b->desc.Dimension != D3D12_RESOURCE_DIMENSION_BUFFER || b->reserved) return;
  const int to_resource = (flags & D3D12_TILE_COPY_FLAG_LINEAR_BUFFER_TO_SWIZZLED_TILED_RESOURCE) != 0, to_buffer = (flags & D3D12_TILE_COPY_FLAG_SWIZZLED_TILED_RESOURCE_TO_LINEAR_BUFFER) != 0;
  if (to_resource == to_buffer) return;
  const UINT64 count = region_size(size);
  if (count == 0 || count > MAX_REGION_TILES || buffer_offset > b->desc.Width || count * KTILE_BYTES > b->desc.Width - buffer_offset || buffer_offset + count * KTILE_BYTES > 0xFFFFFFFFull) return;
  TileLayout layout;
  tile_layout(&r->desc, &layout);
  UINT *tiles = mem_alloc((SIZE_T)count * sizeof(UINT));
  if (!tiles) return;
  const UINT n = region_tiles(&layout, *start, *size, tiles, 0, (UINT)count);
  if (l->pending_clear) flush_pending_clear(l);      /* (a depth clear recorded before - of a reserved depth buffer - comes first) */
  end_pass(l);
  /* (runs of tiles that follow each other in the numbering become one copy each) */
  for (UINT k = 0; k < n;) {
    UINT run = 1;
    while (k + run < n && tiles[k] != (UINT)-1 && tiles[k + run] == tiles[k] + run) ++run;
    if (tiles[k] != (UINT)-1) {
      ensure_room(l, 64, 2);      /* (before the allocations are numbered in the chunk) */
      UINT w[6] = {to_resource ? 0u : 1u, alloc_index(l, r->alloc), tiles[k], run, alloc_index(l, b->alloc), (UINT)(buffer_offset + (UINT64)k * KTILE_BYTES)};
      packet(l, OP_COPY_TILES, w, 6);
    }
    k += run;
  }
  mem_free(tiles);
}

/* ---- predication ------------------------------------------------------------------------------------------------------------------------------------------------------------ */

/* D3D12_PREDICATION_OP_EQUAL_ZERO skips the commands when the 64-bit value is zero, NOT_EQUAL_ZERO when it is not. */
static int chunk_skipped(const Chunk *c) {
  UINT64 v = 1;
  if (!c->pred) return 0;
  if (!res_read(c->pred, c->pred_off, 8, &v)) return 0;
  return c->pred_op == D3D12_PREDICATION_OP_EQUAL_ZERO ? v == 0 : v != 0;
}

/* SetPredication: the commands Direct3D 12 predicates that follow (draws, dispatches, clears, copies, resolves, ExecuteIndirect) are left out when the 64-bit value at `offset`
 * of the buffer is zero (EQUAL_ZERO) or is not (NOT_EQUAL_ZERO), read when they run; NULL ends predication. An offset that is not a multiple of 8, past the buffer, or an
 * operation that is neither is an error the runtime ignores. */
static void STDMETHODCALLTYPE list_SetPredication(CmdList *l, ID3D12Resource *buffer, UINT64 offset, D3D12_PREDICATION_OP op) {
  if (l->bundle) return;
  const Resource *r = (const Resource *)buffer;
  if (r && (offset % 8 || r->desc.Dimension != D3D12_RESOURCE_DIMENSION_BUFFER || offset > r->desc.Width || r->desc.Width - offset < 8)) return;
  if (r && op != D3D12_PREDICATION_OP_EQUAL_ZERO && op != D3D12_PREDICATION_OP_NOT_EQUAL_ZERO) return;
  end_pass(l);
  l->pred = (Resource *)buffer;
  l->pred_off = offset;
  l->pred_op = (int)op;
  chunk_new(l);      /* (the chunk is the unit that is skipped) */
}

/* ---- stream output ------------------------------------------------------------------------------------------------------------------------------------------------------- */

/* A view's writes start at BufferLocation plus the filled size at BufferFilledSizeLocation when its draws run (the value then: read as the chunk is run, which the binding
 * begins - so the copies that set it before are done), and stop at SizeInBytes after BufferLocation (the kernel's end of the binding: a primitive that does not fit is not
 * written, nor any after it, and it counts as needed and not written in the stream output statistics). The filled size is the bytes after BufferLocation the draws reached:
 * written after each chunk from the one that sent the binding on (list_apply_fills), so the copies of it in the list that come after the draws (in a chunk after them:
 * so_copy_order) and the next binding read it. A view with no BufferFilledSizeLocation starts at BufferLocation. The views' SizeInBytes past the buffer's end is cut there. */
static void STDMETHODCALLTYPE list_SOSetTargets(CmdList *l, UINT start, UINT count, const D3D12_STREAM_OUTPUT_BUFFER_VIEW *views) {
  if (l->bundle) return;
  int filled_sizes = 0;
  for (UINT i = 0; i < count && start + i < 4; ++i) filled_sizes |= views && views[i].BufferLocation && views[i].BufferFilledSizeLocation;
  for (UINT i = 0; i < count && start + i < 4; ++i) {      /* (the bindings replaced: their draws end in this chunk) */
    const UINT entry = l->so[start + i].alloc ? l->so[start + i].fill_entry : 0xFFFFFFFFu;
    if (entry < l->nfills && l->fills[entry].retired_chunk == 0xFFFFFFFFu) l->fills[entry].retired_chunk = l->nchunks ? l->nchunks - 1 : 0;
  }
  if (filled_sizes && chunk_cur(l)) { end_pass(l); chunk_new(l); }      /* (the draws after it read the filled sizes as they are when their chunk runs) */
  for (UINT i = 0; i < count && start + i < 4; ++i) {
    SoTarget *t = &l->so[start + i];
    memset(t, 0, sizeof *t);
    t->fill_entry = 0xFFFFFFFFu;
    if (!views || !views[i].BufferLocation) continue;
    UINT64 offset = 0;
    Resource *r = va_find(views[i].BufferLocation, &offset);
    if (!r) continue;
    t->alloc = r->alloc;
    t->offset = offset;
    const UINT64 room = r->desc.Width > offset ? r->desc.Width - offset : 0;
    t->size = views[i].SizeInBytes < room ? views[i].SizeInBytes & ~(UINT64)3 : room & ~(UINT64)3;
    if (t->offset > 0xFFFFFFFFu || t->offset + t->size > 0xFFFFFFFFu) { memset(t, 0, sizeof *t); t->fill_entry = 0xFFFFFFFFu; continue; }
    UINT64 fill_offset = 0;
    t->fill = views[i].BufferFilledSizeLocation ? va_find(views[i].BufferFilledSizeLocation, &fill_offset) : NULL;
    t->fill_offset = fill_offset;
    t->sent_chunk = t->retired_chunk = 0xFFFFFFFFu;
    if (t->fill && l->nfills < 16) {
      t->fill_entry = l->nfills;
      l->fills[l->nfills++] = *t;
    }
  }
  l->so_dirty = 1;
}

/* The bytes of each target the draws reached, into the places the program named: after chunk `chunk` ran, for each binding sent in it or before (the last of a buffer's). */
static void list_apply_fills(CmdList *l, UINT chunk) {
  for (UINT i = 0; i < l->nfills; ++i) {
    const SoTarget *t = &l->fills[i];
    if (t->sent_chunk == 0xFFFFFFFFu || t->sent_chunk > chunk || (t->retired_chunk != 0xFFFFFFFFu && chunk > t->retired_chunk)) continue;
    int later = 0;      /* (a later binding of the buffer that was sent: the buffer's end is that one's) */
    for (UINT k = i + 1; k < l->nfills && !later; ++k) later = l->fills[k].alloc == t->alloc && l->fills[k].sent_chunk <= chunk;
    if (later) continue;
    UINT request[2] = {ESC_QUERY_STREAM_OUTPUT, t->alloc}, reply[2] = {0, 0};
    if (!KMT_OK(dev_escape(l->d.dev, request, 2, reply, 2))) continue;
    UINT64 filled = reply[0] | ((UINT64)reply[1] << 32);
    filled = filled > t->offset ? filled - t->offset : 0;
    if (filled > t->size) filled = t->size;
    res_write(t->fill, t->fill_offset, &filled, 8);
  }
}

/* A copy in the list that reads a filled size the draws of this chunk write (after the chunk): it goes into the next chunk. One that writes the filled size of a bound
 * target: the binding is sent again after it (in a chunk of its own), starting where the value says. */
static void so_copy_order(CmdList *l, const ID3D12Resource *dst, const ID3D12Resource *src, int after) {
  if (!after) {      /* (before the copy: one that reads a filled size of this chunk's draws goes into the next) */
    const UINT current = l->nchunks ? l->nchunks - 1 : 0;
    for (UINT i = 0; i < l->nfills; ++i)
      if ((const ID3D12Resource *)l->fills[i].fill == src && l->fills[i].sent_chunk == current) { end_pass(l); chunk_new(l); break; }
    return;
  }
  for (UINT s = 0; s < 4; ++s)      /* (after it: one that wrote a bound target's filled size ends the chunk, and the binding is sent again from the value) */
    if (l->so[s].alloc && (const ID3D12Resource *)l->so[s].fill == dst) {
      end_pass(l);
      chunk_new(l);
      l->so_dirty = 1;
      break;
    }
}
