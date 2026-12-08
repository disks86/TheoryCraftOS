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

/* Part of d3d11.c: queries, predicates, predication and counters.
 *
 * The queue runs each command list before it returns, and End sends what was recorded, so a query is answered at its End: an event is done, a timestamp is the
 * time then (QueryPerformanceCounter, whose frequency TIMESTAMP_DISJOINT gives). What the GPU counts is measured by the kernel, with Direct3D 12 queries of
 * d3d12.dll: a measurement is open over a run of draws and dispatches while the queries that are active stay the same (Begin, End and the end of the list close
 * it), and it has a query for every kind the active queries need, all open at once - the samples that passed (occlusion queries and predicates), the pipeline
 * statistics, and the stream output statistics (primitives written and needed) of each stream a stream output query is of. What a measurement counted is added to
 * each query it was for. */

/* A measurement: the kinds it has (MEASURE_*: the samples, the pipeline statistics, the stream output statistics of stream n), and the queries its counts go to
 * (references). Its queries are slot `index` of the samples and statistics heaps, and slots 4 * index .. 4 * index + 3 of the stream output one. */
#define MEASURE_SAMPLES 1u
#define MEASURE_STATS 2u
#define MEASURE_STREAM(n) (4u << (n))
typedef struct Measure {
  UINT what;
  UINT count;
  Query *queries[ACTIVE_QUERIES];
} Measure;
/* Where the results of slot i are in the read-back buffer (measures_resolve). */
#define MEASURE_SAMPLES_AT(i) ((UINT64)(i) * 8)
#define MEASURE_STATS_AT(i) ((UINT64)MEASURES * 8 + (UINT64)(i) * sizeof(D3D11_QUERY_DATA_PIPELINE_STATISTICS))
#define MEASURE_STREAM_AT(i, n) ((UINT64)MEASURES * (8 + sizeof(D3D11_QUERY_DATA_PIPELINE_STATISTICS)) + ((UINT64)(i) * 4 + (n)) * 16)
#define MEASURE_READBACK_BYTES ((UINT64)MEASURES * (8 + sizeof(D3D11_QUERY_DATA_PIPELINE_STATISTICS) + 4 * 16))

/* (the queries of a stream come in pairs, statistics then overflow predicate: SO_STATISTICS_STREAM0 8, SO_OVERFLOW_PREDICATE_STREAM0 9, SO_STATISTICS_STREAM1 10 ...) */
static BOOL query_of_one_stream(D3D11_QUERY q) { return q >= D3D11_QUERY_SO_STATISTICS_STREAM0 && q <= D3D11_QUERY_SO_OVERFLOW_PREDICATE_STREAM3; }
static BOOL query_is_predicate(D3D11_QUERY q) {
  return q == D3D11_QUERY_OCCLUSION_PREDICATE || q == D3D11_QUERY_SO_OVERFLOW_PREDICATE || (query_of_one_stream(q) && (q - D3D11_QUERY_SO_STATISTICS_STREAM0) % 2 == 1);
}
static UINT query_data_size(D3D11_QUERY q) {
  switch (q) {
    case D3D11_QUERY_EVENT: return sizeof(BOOL);
    case D3D11_QUERY_OCCLUSION: case D3D11_QUERY_TIMESTAMP: return sizeof(UINT64);
    case D3D11_QUERY_TIMESTAMP_DISJOINT: return sizeof(D3D11_QUERY_DATA_TIMESTAMP_DISJOINT);
    case D3D11_QUERY_PIPELINE_STATISTICS: return sizeof(D3D11_QUERY_DATA_PIPELINE_STATISTICS);
    case D3D11_QUERY_OCCLUSION_PREDICATE: return sizeof(BOOL);
    case D3D11_QUERY_SO_STATISTICS: case D3D11_QUERY_SO_STATISTICS_STREAM0: case D3D11_QUERY_SO_STATISTICS_STREAM1: case D3D11_QUERY_SO_STATISTICS_STREAM2:
    case D3D11_QUERY_SO_STATISTICS_STREAM3: return sizeof(D3D11_QUERY_DATA_SO_STATISTICS);
    case D3D11_QUERY_SO_OVERFLOW_PREDICATE: case D3D11_QUERY_SO_OVERFLOW_PREDICATE_STREAM0: case D3D11_QUERY_SO_OVERFLOW_PREDICATE_STREAM1:
    case D3D11_QUERY_SO_OVERFLOW_PREDICATE_STREAM2: case D3D11_QUERY_SO_OVERFLOW_PREDICATE_STREAM3: return sizeof(BOOL);
    default: return 0;
  }
}
/* The stream a stream-output query is of; 4 for all of them (SO_STATISTICS, SO_OVERFLOW_PREDICATE); 5 for another query. */
static UINT query_stream(D3D11_QUERY q) {
  if (q == D3D11_QUERY_SO_STATISTICS || q == D3D11_QUERY_SO_OVERFLOW_PREDICATE) return 4;
  if (query_of_one_stream(q)) return (q - D3D11_QUERY_SO_STATISTICS_STREAM0) / 2;
  return 5;
}
/* What the kernel measures for a query (MEASURE_* bits); 0 for one it measures nothing for. */
static UINT query_measures(D3D11_QUERY q) {
  if (q == D3D11_QUERY_OCCLUSION || q == D3D11_QUERY_OCCLUSION_PREDICATE) return MEASURE_SAMPLES;
  if (q == D3D11_QUERY_PIPELINE_STATISTICS) return MEASURE_STATS;
  const UINT stream = query_stream(q);
  if (stream < 4) return MEASURE_STREAM(stream);
  if (stream == 4) return MEASURE_STREAM(0) | MEASURE_STREAM(1) | MEASURE_STREAM(2) | MEASURE_STREAM(3);      /* (all streams) */
  return 0;
}
/* Whether the device has the heaps a query's measurements need (an adapter without the kernel's queries, or without its statistics, has not). */
static BOOL query_measurable(const Dev *d, D3D11_QUERY q) {
  const UINT m = query_measures(q);
  return (!(m & MEASURE_SAMPLES) || d->measure_heap) && (!(m & MEASURE_STATS) || d->measure_stats_heap) && (!(m & ~(MEASURE_SAMPLES | MEASURE_STATS)) || d->measure_so_heap);
}

static void query_destroy(DxObj *o) { child_destroy(o); }
static HRESULT query_make(Dev *d, const D3D11_QUERY_DESC *desc, BOOL predicate, void **out) {
  static const GUID *const pred_iids[] = {&IID_ID3D11DeviceChild, &IID_ID3D11Asynchronous, &IID_ID3D11Query, &IID_ID3D11Query1, &IID_ID3D11Predicate, NULL};
  if (out) *out = NULL;
  if (!desc || (desc->MiscFlags & ~(UINT)D3D11_QUERY_MISC_PREDICATEHINT) || query_data_size(desc->Query) == 0) return E_INVALIDARG;
  /* (CreatePredicate makes the two predicates of Direct3D 10's: occlusion, and the overflow of any stream. A stream's own overflow predicate is CreateQuery's - it is an
   * ID3D11Predicate all the same -, as Windows) */
  if (predicate && desc->Query != D3D11_QUERY_OCCLUSION_PREDICATE && desc->Query != D3D11_QUERY_SO_OVERFLOW_PREDICATE) return E_INVALIDARG;
  if ((desc->MiscFlags & D3D11_QUERY_MISC_PREDICATEHINT) && !query_is_predicate(desc->Query)) return E_INVALIDARG;
  /* (what the kernel measures needs its queries: an adapter without them has none of these) */
  if (!query_measurable(d, desc->Query)) return DXGI_ERROR_UNSUPPORTED;
  if (!out) return S_FALSE;
  const BOOL is_predicate = query_is_predicate(desc->Query);
  /* (a predicate is a query with no methods of its own: the same table, ID3D11Query1's, serves it) */
  Query *q = child_new(sizeof *q, d, &query_vtbl, is_predicate ? pred_iids : g_query_iids, query_destroy);
  if (!q) return E_OUTOFMEMORY;
  q->desc = *desc;
  return give(q, out);
}
static HRESULT STDMETHODCALLTYPE dev_CreateQuery(Dev *d, const D3D11_QUERY_DESC *desc, ID3D11Query **out) { return query_make(d, desc, FALSE, (void **)out); }
static HRESULT STDMETHODCALLTYPE dev_CreatePredicate(Dev *d, const D3D11_QUERY_DESC *desc, ID3D11Predicate **out) { return query_make(d, desc, TRUE, (void **)out); }
static void STDMETHODCALLTYPE query_GetDesc(Query *q, D3D11_QUERY_DESC *desc) { if (desc) *desc = q->desc; }
static UINT STDMETHODCALLTYPE query_GetDataSize(Query *q) { return query_data_size(q->desc.Query); }
static UINT64 query_now(void) {
  LARGE_INTEGER t;
  QueryPerformanceCounter(&t);
  return (UINT64)t.QuadPart;
}

/* ---- counters ---------------------------------------------------------------------------------------------------------------------------------------------- */
/* Direct3D 11 has no counters of its own, only those a driver adds after D3D11_COUNTER_DEVICE_DEPENDENT_0; this device adds none. */

static void STDMETHODCALLTYPE dev_CheckCounterInfo(Dev *d, D3D11_COUNTER_INFO *info) {
  (void)d;
  if (!info) return;
  info->LastDeviceDependentCounter = 0;      /* (0: there are none) */
  info->NumSimultaneousCounters = 0;
  info->NumDetectableParallelUnits = 1;
}
static HRESULT STDMETHODCALLTYPE dev_CheckCounter(Dev *d, const D3D11_COUNTER_DESC *desc, D3D11_COUNTER_TYPE *type, UINT *active, LPSTR name, UINT *name_length,
                                                  LPSTR units, UINT *units_length, LPSTR description, UINT *description_length) {
  (void)d; (void)type; (void)active; (void)name; (void)name_length; (void)units; (void)units_length; (void)description; (void)description_length;
  if (!desc) return E_INVALIDARG;
  return desc->Counter >= D3D11_COUNTER_DEVICE_DEPENDENT_0 ? DXGI_ERROR_UNSUPPORTED : E_INVALIDARG;
}
static HRESULT STDMETHODCALLTYPE dev_CreateCounter(Dev *d, const D3D11_COUNTER_DESC *desc, ID3D11Counter **out) {
  (void)d;
  if (out) *out = NULL;
  if (!desc || desc->MiscFlags) return E_INVALIDARG;
  return desc->Counter >= D3D11_COUNTER_DEVICE_DEPENDENT_0 ? DXGI_ERROR_UNSUPPORTED : E_INVALIDARG;
}

/* ---- what the kernel measures ---------------------------------------------------------------------------------------------------------------------------- */

static void measure_close(Dev *d);
static struct MeasureSlab *slab_newest(Dev *d) { return d->slab_count ? &d->slabs[(d->slab_first + d->slab_count - 1) % MEASURE_SLABS] : NULL; }
/* How many measurements the list being recorded may have: the slots left in the buffer its counts will go to. */
static UINT measure_slots(Dev *d) {
  if (d->measure_count) return MEASURES - d->measure_base;      /* (its buffer is chosen: measure_draw) */
  const struct MeasureSlab *s = slab_newest(d);
  return s && !s->sealed ? MEASURES - s->used : MEASURES;
}
/* What one list's measurements counted (`values`: its buffer, read) added to their queries. NULL: the buffer could not be read, and they count nothing. */
static void batch_apply(struct MeasureBatch *b, const BYTE *values) {
  for (UINT i = 0; i < b->count; ++i) {
    Measure *m = &b->measures[i];
    const UINT slot = b->base + i;
    UINT64 samples = 0;
    D3D11_QUERY_DATA_PIPELINE_STATISTICS stats;
    D3D12_QUERY_DATA_SO_STATISTICS so[4];
    memset(&stats, 0, sizeof stats);
    memset(so, 0, sizeof so);
    if (values) {
      if (m->what & MEASURE_SAMPLES) memcpy(&samples, values + MEASURE_SAMPLES_AT(slot), 8);
      if (m->what & MEASURE_STATS) memcpy(&stats, values + MEASURE_STATS_AT(slot), sizeof stats);      /* (D3D12_QUERY_DATA_PIPELINE_STATISTICS has the same fields) */
      for (UINT n = 0; n < 4; ++n)
        if (m->what & MEASURE_STREAM(n)) memcpy(&so[n], values + MEASURE_STREAM_AT(slot, n), sizeof so[n]);
    }
    for (UINT k = 0; k < m->count; ++k) {
      Query *q = m->queries[k];
      const UINT wants = query_measures(q->desc.Query) & m->what;
      if (wants & MEASURE_SAMPLES) q->samples += samples;
      if (wants & MEASURE_STATS) {
        D3D11_QUERY_DATA_PIPELINE_STATISTICS *s = &q->stats;
        s->IAVertices += stats.IAVertices, s->IAPrimitives += stats.IAPrimitives, s->VSInvocations += stats.VSInvocations;
        s->GSInvocations += stats.GSInvocations, s->GSPrimitives += stats.GSPrimitives, s->CInvocations += stats.CInvocations, s->CPrimitives += stats.CPrimitives;
        s->PSInvocations += stats.PSInvocations, s->HSInvocations += stats.HSInvocations, s->DSInvocations += stats.DSInvocations, s->CSInvocations += stats.CSInvocations;
      }
      for (UINT n = 0; n < 4; ++n)
        if (wants & MEASURE_STREAM(n)) { q->so_written[n] += so[n].NumPrimitivesWritten; q->so_needed[n] += so[n].PrimitivesStorageNeeded; }
      if (q->outstanding) --q->outstanding;
      unhold(q);
    }
    m->count = 0;
  }
  b->count = 0;
}
/* Maps a read-back buffer to read the results of its first `used` slots that the kinds `what` have (from the start to the end of the last kind's - the samples,
 * the statistics after all the samples, the streams after all the statistics -; the rest is not read back). It waits for the lists that write the buffer. */
static const BYTE *slab_map(ID3D12Resource *readback, UINT used, UINT what) {
  const BYTE *values = NULL;
  UINT64 end = MEASURE_SAMPLES_AT(used);
  if (what & MEASURE_STATS) end = MEASURE_STATS_AT(used);
  if (what & (MEASURE_STREAM(0) | MEASURE_STREAM(1) | MEASURE_STREAM(2) | MEASURE_STREAM(3))) end = MEASURE_STREAM_AT(used, 0);
  const D3D12_RANGE read = {0, (SIZE_T)end};
  return SUCCEEDED(ID3D12Resource_Map(readback, 0, &read, (void **)&values)) ? values : NULL;
}
/* Reads the oldest buffer - one call for all its lists, which waits for them if the device has not run them yet - and frees it for another turn. */
static void measures_collect_oldest(Dev *d) {
  if (!d->slab_count) return;
  struct MeasureSlab *s = &d->slabs[d->slab_first];
  UINT what = 0;
  for (UINT j = 0; j < d->batch_count; ++j) {
    const struct MeasureBatch *b = &d->batches[(d->batch_first + j) % MEASURE_BATCHES];
    if (b->slab != s) break;
    for (UINT i = 0; i < b->count; ++i) what |= b->measures[i].what;
  }
  const BYTE *values = s->pending ? slab_map(s->readback, s->used, what) : NULL;
  while (d->batch_count && d->batches[d->batch_first].slab == s) {
    struct MeasureBatch *b = &d->batches[d->batch_first];
    batch_apply(b, values);
    mem_free(b->measures);
    b->measures = NULL;
    d->batch_first = (d->batch_first + 1) % MEASURE_BATCHES;
    --d->batch_count;
  }
  const D3D12_RANGE none = {0, 0};      /* (nothing written) */
  if (values) ID3D12Resource_Unmap(s->readback, 0, &none);
  if (s->last > d->measure_done) d->measure_done = s->last;      /* (the read waited for them) */
  s->pending = 0;
  if (s == d->measure_slab && d->measure_count) return;      /* (the list being recorded has its slots in it: it stays for that list) */
  d->free_readbacks[d->free_readback_count++] = s->readback;
  s->readback = NULL;
  d->slab_first = (d->slab_first + 1) % MEASURE_SLABS;
  --d->slab_count;
}
/* The buffer the recorded list's counts go to: the newest, or - it is sealed, or there is none - another one. */
static struct MeasureSlab *slab_open(Dev *d) {
  struct MeasureSlab *s = slab_newest(d);
  if (s && !s->sealed) return s;
  if (d->slab_count == MEASURE_SLABS) measures_collect_oldest(d);
  ID3D12Resource *readback = d->free_readback_count ? d->free_readbacks[--d->free_readback_count] : make_buffer(d, D3D12_HEAP_TYPE_READBACK, MEASURE_READBACK_BYTES);
  if (!readback) {      /* (no more can be made: the ones there are read, which frees them) */
    while (d->slab_count) measures_collect_oldest(d);
    readback = d->free_readbacks[--d->free_readback_count];      /* (the device always has one: device.inc) */
  }
  s = &d->slabs[(d->slab_first + d->slab_count) % MEASURE_SLABS];
  ++d->slab_count;
  s->readback = readback;
  s->used = s->pending = 0;
  s->last = 0;
  s->sealed = FALSE;
  return s;
}
/* After the list's last command: the results of its measurements into memory the CPU reads - the slots of the read-back buffer that are theirs in the query
 * heaps too (measure_draw). */
static void measures_resolve(Dev *d) {
  measure_close(d);
  if (!d->measure_count) return;
  const struct MeasureSlab *s = d->measure_slab;
  const UINT base = d->measure_base;
  if (d->measure_heap) ID3D12GraphicsCommandList_ResolveQueryData(d->list, d->measure_heap, D3D12_QUERY_TYPE_OCCLUSION, base, d->measure_count, s->readback, MEASURE_SAMPLES_AT(base));
  if (d->measure_stats_heap)
    ID3D12GraphicsCommandList_ResolveQueryData(d->list, d->measure_stats_heap, D3D12_QUERY_TYPE_PIPELINE_STATISTICS, base, d->measure_count, s->readback, MEASURE_STATS_AT(base));
  if (d->measure_so_heap)
    for (UINT n = 0; n < 4; ++n) {
      /* (each stream's slots are every fourth one: resolved one by one where their measurement has them) */
      for (UINT i = 0; i < d->measure_count; ++i)
        if (d->measures[i].what & MEASURE_STREAM(n))
          ID3D12GraphicsCommandList_ResolveQueryData(d->list, d->measure_so_heap, (D3D12_QUERY_TYPE)(D3D12_QUERY_TYPE_SO_STATISTICS_STREAM0 + n), 4 * (base + i) + n, 1, s->readback,
                                                    MEASURE_STREAM_AT(base + i, n));
    }
}
/* After a list was sent: its measurements wait, read when one of their queries is asked for (GetData) and the device has counted them, not now - asking the device
 * for its counts right after every list would have it finish its work each time (Direct3D 11's End does not wait either). The queue signals the fence after the
 * list, which is how GetData knows that it has run. */
static void measures_send(Dev *d) {
  if (!d->measure_count) return;
  struct MeasureSlab *s = d->measure_slab;      /* (measure_draw chose it) */
  const UINT64 serial = ++d->measure_sent;
  ID3D12CommandQueue_Signal(d->queue, d->measure_fence, serial);
  s->last = serial;
  Measure *measures = mem_alloc(sizeof(Measure) * d->measure_count);
  if (!measures) {      /* (nowhere to keep them: this list's are read now, on their own) */
    UINT what = 0;
    for (UINT i = 0; i < d->measure_count; ++i) what |= d->measures[i].what;
    struct MeasureBatch now = {s, d->measures, d->measure_base, d->measure_count, serial};
    const BYTE *values = slab_map(s->readback, s->used + d->measure_count, what);
    batch_apply(&now, values);
    const D3D12_RANGE none = {0, 0};
    if (values) ID3D12Resource_Unmap(s->readback, 0, &none);
  } else {
    memcpy(measures, d->measures, sizeof(Measure) * d->measure_count);
    for (UINT i = 0; i < d->measure_count; ++i) {
      for (UINT k = 0; k < measures[i].count; ++k) measures[i].queries[k]->measured = serial;
      d->measures[i].count = 0;      /* (the references went with the copy) */
    }
    struct MeasureBatch *b = &d->batches[(d->batch_first + d->batch_count) % MEASURE_BATCHES];
    b->slab = s, b->measures = measures, b->base = d->measure_base, b->count = d->measure_count, b->serial = serial;
    ++d->batch_count;
    ++s->pending;
  }
  s->used += d->measure_count;      /* (read or not, the slots were written) */
  if (s->used == MEASURES) s->sealed = TRUE;
  d->measure_count = 0;
}
/* Whether a measurement of the list being recorded is for `q`. */
static BOOL measured_in_list(const Dev *d, const Query *q) {
  for (UINT i = 0; i < d->measure_count; ++i)
    for (UINT k = 0; k < d->measures[i].count; ++k)
      if (d->measures[i].queries[k] == q) return TRUE;
  return FALSE;
}
/* The counts of `q` are all in: the list it was measured in sent (unless `no_flush`: then FALSE) and the buffers up to the one its last counts are in read. That
 * buffer takes no more lists from now on, so nothing sent later keeps it from being read. Unless `wait`, FALSE when the device has not run the buffer's lists yet
 * (GetData's S_FALSE: Windows does not wait there either, and a program that asks again every frame is not held up by the frame it has just sent). */
static BOOL query_settle(Dev *d, Query *q, BOOL no_flush, BOOL wait) {
  if (!q->outstanding) return TRUE;
  if (measured_in_list(d, q)) {
    if (no_flush) return FALSE;
    flush(d);
  }
  if (!q->outstanding) return TRUE;
  UINT through = d->slab_count;      /* (how many buffers, from the oldest, its counts need) */
  for (UINT j = 0; j < d->slab_count; ++j)
    if (d->slabs[(d->slab_first + j) % MEASURE_SLABS].last >= q->measured) { through = j + 1; break; }
  if (through) {
    struct MeasureSlab *s = &d->slabs[(d->slab_first + through - 1) % MEASURE_SLABS];
    s->sealed = TRUE;
    if (!wait) {
      if (s->last > d->measure_done) d->measure_done = ID3D12Fence_GetCompletedValue(d->measure_fence);
      if (s->last > d->measure_done) return FALSE;
    }
  }
  for (; through && q->outstanding; --through) measures_collect_oldest(d);
  return TRUE;
}
/* At the device's end: every buffer read (its queries let go) and the buffers freed. */
static void measures_release(Dev *d) {
  while (d->slab_count) measures_collect_oldest(d);
  for (UINT i = 0; i < d->free_readback_count; ++i) ID3D12Resource_Release(d->free_readbacks[i]);
  d->free_readback_count = 0;
}

/* Ends the measurement that is open (Begin and End of a query change what one is for; the list's end ends it too). */
static void measure_close(Dev *d) {
  if (!d->measure_open) return;
  d->measure_open = FALSE;
  const UINT what = d->measures[d->measure_count - 1].what;
  const UINT i = d->measure_base + d->measure_count - 1;      /* (its slot in the heaps) */
  if (what & MEASURE_SAMPLES) ID3D12GraphicsCommandList_EndQuery(d->list, d->measure_heap, D3D12_QUERY_TYPE_OCCLUSION, i);
  if (what & MEASURE_STATS) ID3D12GraphicsCommandList_EndQuery(d->list, d->measure_stats_heap, D3D12_QUERY_TYPE_PIPELINE_STATISTICS, i);
  for (UINT n = 0; n < 4; ++n)
    if (what & MEASURE_STREAM(n)) ID3D12GraphicsCommandList_EndQuery(d->list, d->measure_so_heap, (D3D12_QUERY_TYPE)(D3D12_QUERY_TYPE_SO_STATISTICS_STREAM0 + n), 4 * i + n);
}
/* Before a draw or a dispatch is prepared: room for a measurement (the list is sent when its measurements are all used; not after the draw's state is recorded on it). */
static void measure_room(Dev *d) {
  if (!d->measure_open && d->active_count && d->measure_count >= measure_slots(d)) flush(d);
}
/* Before a draw or a dispatch: a measurement for the active queries is open (one that is open already goes on). */
static void measure_draw(Dev *d) {
  if (d->measure_open || !d->active_count) return;
  UINT what = 0;
  for (UINT i = 0; i < d->active_count; ++i) what |= query_measures(d->active[i]->desc.Query);
  if (!what || d->measure_count >= measure_slots(d)) return;      /* (measure_room left room: only a draw that cannot be measured comes here) */
  if (!d->measure_count) {
    /* (the list's first: the read-back buffer its counts go to, and its slots there, which are its slots in the query heaps too - a list that used the
     * slots of the list before would have the kernel finish that list's counts before its own could be written over them) */
    if (d->batch_count == MEASURE_BATCHES) measures_collect_oldest(d);      /* (room for this list among those that wait) */
    d->measure_slab = slab_open(d);
    d->measure_base = d->measure_slab->used;
  }
  Measure *m = &d->measures[d->measure_count];
  m->what = what;
  m->count = 0;
  for (UINT k = 0; k < d->active_count; ++k)
    if (query_measures(d->active[k]->desc.Query)) { hold(d->active[k]); ++d->active[k]->outstanding; m->queries[m->count++] = d->active[k]; }
  const UINT i = d->measure_base + d->measure_count;      /* (its slot in the heaps) */
  if (what & MEASURE_SAMPLES) ID3D12GraphicsCommandList_BeginQuery(d->list, d->measure_heap, D3D12_QUERY_TYPE_OCCLUSION, i);
  if (what & MEASURE_STATS) ID3D12GraphicsCommandList_BeginQuery(d->list, d->measure_stats_heap, D3D12_QUERY_TYPE_PIPELINE_STATISTICS, i);
  for (UINT n = 0; n < 4; ++n)
    if (what & MEASURE_STREAM(n)) ID3D12GraphicsCommandList_BeginQuery(d->list, d->measure_so_heap, (D3D12_QUERY_TYPE)(D3D12_QUERY_TYPE_SO_STATISTICS_STREAM0 + n), 4 * i + n);
  d->measure_count = d->measure_count + 1;
  d->measure_open = TRUE;
  d->recorded = 1;
}

/* ---- the context's methods ------------------------------------------------------------------------------------------------------------------------------ */

static Query *query_of(ID3D11Asynchronous *a) {
  extern const ID3D11PredicateVtbl pred_vtbl;
  static const void *const kinds[] = {&query_vtbl, &pred_vtbl};
  return (Query *)tcos_own_any(a, kinds, 2);      /* (this library makes no counters; tcos_object.h) */
}
static void query_deactivate(Dev *d, Query *q) {
  for (UINT i = 0; i < d->active_count; ++i)
    if (d->active[i] == q) {
      d->active[i] = d->active[--d->active_count];
      q->active = FALSE;
      unhold(q);
      return;
    }
}
static void STDMETHODCALLTYPE ctx_Begin(Ctx *c, ID3D11Asynchronous *async) {
  if (c->deferred) { deferred_record(c, &(RecArgs){.op = REC_BEGIN, .obj = {async}}); return; }
  Query *q = query_of(async);
  Dev *d = c->dev;
  if (!q || q->desc.Query == D3D11_QUERY_EVENT || q->desc.Query == D3D11_QUERY_TIMESTAMP) return;      /* (those only End) */
  EnterCriticalSection(&d->lock);
  /* (begun again: counting starts over) */
  if (!q->active && d->active_count == ACTIVE_QUERIES) { LeaveCriticalSection(&d->lock); return; }
  if (query_measures(q->desc.Query)) {
    /* (the draws from here on are measured for it too: a new measurement. Begun again while active, it starts over: what the measurements so far counted for it is not
     * added - they are for the queries they were made for, and it is taken out of them) */
    measure_close(d);
    for (UINT i = 0; i < d->measure_count; ++i) {
      Measure *m = &d->measures[i];
      for (UINT k = 0; k < m->count; ++k)
        if (m->queries[k] == q) { m->queries[k] = m->queries[--m->count]; --q->outstanding; unhold(q); --k; }
    }
    /* (... and so are those of lists sent before whose counts have not been read: they no longer go to it) */
    for (UINT j = 0; j < d->batch_count; ++j) {
      struct MeasureBatch *b = &d->batches[(d->batch_first + j) % MEASURE_BATCHES];
      for (UINT i = 0; i < b->count; ++i) {
        Measure *m = &b->measures[i];
        for (UINT k = 0; k < m->count; ++k)
          if (m->queries[k] == q) { m->queries[k] = m->queries[--m->count]; --q->outstanding; unhold(q); --k; }
      }
    }
  }
  if (!q->active) { hold(q); d->active[d->active_count++] = q; q->active = TRUE; }
  q->begun = TRUE;
  q->ended = FALSE;
  q->samples = 0;
  memset(&q->stats, 0, sizeof q->stats);
  memset(q->so_written, 0, sizeof q->so_written);
  memset(q->so_needed, 0, sizeof q->so_needed);
  q->start = query_now();
  LeaveCriticalSection(&d->lock);
}
static void STDMETHODCALLTYPE ctx_End(Ctx *c, ID3D11Asynchronous *async) {
  if (c->deferred) { deferred_record(c, &(RecArgs){.op = REC_END, .obj = {async}}); return; }
  Query *q = query_of(async);
  Dev *d = c->dev;
  if (!q) return;
  if (q->desc.Query != D3D11_QUERY_EVENT && q->desc.Query != D3D11_QUERY_TIMESTAMP && !q->active) return;      /* (an End without a Begin) */
  EnterCriticalSection(&d->lock);
  hold(q);
  if (query_measures(q->desc.Query)) measure_close(d);      /* (the draws after this are not its) */
  query_deactivate(d, q);
  /* (an event is done when what came before it is: that goes now. The counts of the others are read when they are asked for - GetData -, as Windows' End does not wait
   * for the device either) */
  if (q->desc.Query == D3D11_QUERY_EVENT) flush(d);
  q->stop = query_now();
  q->begun = FALSE;
  q->ended = TRUE;
  LeaveCriticalSection(&d->lock);
  unhold(q);
}
/* The result of a predicate: an occlusion predicate is true when some sample passed, a stream-output one when a stream needed more room than it had. */
static BOOL query_predicate_value(const Query *q) {
  if (q->desc.Query == D3D11_QUERY_OCCLUSION_PREDICATE) return q->samples != 0;
  const UINT stream = query_stream(q->desc.Query);
  for (UINT s = 0; s < 4; ++s)
    if ((stream == 4 || stream == s) && q->so_needed[s] > q->so_written[s]) return TRUE;
  return FALSE;
}
static HRESULT STDMETHODCALLTYPE ctx_GetData(Ctx *c, ID3D11Asynchronous *async, void *data, UINT size, UINT flags) {
  if (c->deferred) return DXGI_ERROR_INVALID_CALL;      /* (a deferred context answers no queries) */
  Query *q = query_of(async);
  if (!q || (flags & ~(UINT)D3D11_ASYNC_GETDATA_DONOTFLUSH)) return E_INVALIDARG;
  const UINT need = query_data_size(q->desc.Query);
  if ((data && size != need && size != 0) || (!data && size)) return E_INVALIDARG;
  if (q->begun && !q->ended) return DXGI_ERROR_INVALID_CALL;      /* (begun and not ended: being built, nothing to ask yet - as Windows answers) */
  if (!q->ended) return DXGI_ERROR_INVALID_CALL;  /* (never issued) */
  /* (its counts: the list it was measured in is sent unless DONOTFLUSH, and read back once the device has run it - until then the result is not there yet,
   * S_FALSE, as Windows answers) */
  Dev *d = c->dev;
  EnterCriticalSection(&d->lock);
  const BOOL settled = query_settle(d, q, (flags & D3D11_ASYNC_GETDATA_DONOTFLUSH) != 0, FALSE);
  LeaveCriticalSection(&d->lock);
  if (!settled) return S_FALSE;
  if (!data || size == 0) return S_OK;
  const UINT stream = query_stream(q->desc.Query);
  switch (q->desc.Query) {
    case D3D11_QUERY_EVENT: *(BOOL *)data = TRUE; break;
    case D3D11_QUERY_OCCLUSION: *(UINT64 *)data = q->samples; break;
    case D3D11_QUERY_TIMESTAMP: *(UINT64 *)data = q->stop; break;
    case D3D11_QUERY_TIMESTAMP_DISJOINT: {
      D3D11_QUERY_DATA_TIMESTAMP_DISJOINT *t = data;
      LARGE_INTEGER f;
      QueryPerformanceFrequency(&f);
      t->Frequency = (UINT64)f.QuadPart;
      t->Disjoint = FALSE;      /* (QueryPerformanceCounter is not interrupted) */
      break;
    }
    case D3D11_QUERY_PIPELINE_STATISTICS: memcpy(data, &q->stats, sizeof q->stats); break;
    default:
      if (query_is_predicate(q->desc.Query)) { *(BOOL *)data = query_predicate_value(q); break; }
      if (stream <= 4) {
        D3D11_QUERY_DATA_SO_STATISTICS *so = data;
        so->NumPrimitivesWritten = so->PrimitivesStorageNeeded = 0;
        for (UINT s = 0; s < 4; ++s)
          if (stream == 4 || stream == s) { so->NumPrimitivesWritten += q->so_written[s]; so->PrimitivesStorageNeeded += q->so_needed[s]; }
        break;
      }
      return E_INVALIDARG;
  }
  return S_OK;
}

/* ---- predication -------------------------------------------------------------------------------------------------------------------------------------------- */
/* Draws, dispatches, clears, copies, updates and resolves are left out while the predicate's result is `value`. The predicate's result is known once it has ended
 * (End sends the list); one still being built does not hold anything back. */

static void STDMETHODCALLTYPE ctx_SetPredication(Ctx *c, ID3D11Predicate *predicate, BOOL value) {
  Query *q = query_of((ID3D11Asynchronous *)predicate);
  if (predicate && (!q || !query_is_predicate(q->desc.Query))) q = NULL;
  bind(&c->predicate, q);
  c->predicate_value = value;
}
static void STDMETHODCALLTYPE ctx_GetPredication(Ctx *c, ID3D11Predicate **predicate, BOOL *value) {
  if (predicate) { *predicate = (ID3D11Predicate *)c->predicate; if (c->predicate) child_ref(c->predicate); }
  if (value) *value = c->predicate_value;
}
/* Whether the next predicated command of the immediate context is left out. */
static BOOL predicated_out(Dev *d) {
  Query *p = d->ctx->predicate;
  if (p && p->ended) (void)query_settle(d, p, FALSE, TRUE);      /* (its result is needed now) */
  return p && p->ended && query_predicate_value(p) == d->ctx->predicate_value;
}
