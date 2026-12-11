/* mf.dll: topologies and their nodes. Included by mf.c. */

/* ---- IMFTopologyNode ----
 * A node is a source stream, a transform, a tee or an output (a stream sink). It has an object (what does the work), an identifier, attributes, and input
 * and output streams, which come into being when they are first named: by a link or by a preferred media type. A link joins one output stream to one
 * input stream of another node, and each end holds a reference to the other node, so linked nodes live until the link is broken (a topology breaks the
 * links of the nodes it lets go of).
 *
 * The kinds differ in what they allow: a source node has no inputs (it is never downstream, and has no preferred input type), an output node no outputs.
 * A tee has one input; its preferred input type can be set before that input exists. */
typedef struct Node Node;
typedef struct NodeStream {
  IMFMediaType *preferred;
  Node *peer;      /* the node at the other end of the link, with a reference; NULL: not linked */
  DWORD peer_stream;
} NodeStream;
typedef struct NodeStreams {
  NodeStream *items;
  DWORD count;
} NodeStreams;
struct Node {
  IMFTopologyNode iface;
  IMFAttributes *attributes;      /* (the two first: an AttrObject) */
  LONG ref;
  MF_TOPOLOGY_TYPE type;
  /* (the rest under g_links_cs) */
  TOPOID id;
  IUnknown *object;
  IMFMediaType *tee_input_type;      /* a tee's preferred input type while it has no input stream */
  NodeStreams inputs, outputs;
};

/* One lock for the streams and links of every node: a link is in two nodes at once. Nothing of another object is called with it held (what must be
 * released is collected and released after). */
static CRITICAL_SECTION g_links_cs;
static TOPOID g_next_node_id, g_next_topology_id;
/* The next identifier of a node or a topology: they count from one, each kind by itself. */
static TOPOID next_id(TOPOID *counter) {
  EnterCriticalSection(&g_links_cs);
  const TOPOID id = ++*counter;
  LeaveCriticalSection(&g_links_cs);
  return id;
}

typedef struct Releases {
  IUnknown *items[8];
  DWORD count;
} Releases;
static void release_later(Releases *later, void *object) {
  if (object) later->items[later->count++] = object;
}
static void release_now(Releases *later) {
  for (DWORD i = 0; i < later->count; ++i) IUnknown_Release(later->items[i]);
  later->count = 0;
}

static const IMFTopologyNodeVtbl node_vtbl;
/* The node behind an interface pointer, if it is one of this library's. */
static Node *node_of(IMFTopologyNode *iface) { return iface && iface->lpVtbl == &node_vtbl ? (Node *)iface : NULL; }

static HRESULT WINAPI node_QueryInterface(IMFTopologyNode *iface, REFIID riid, void **out) {
  if (!out) return E_POINTER;
  if (guid_equal(riid, &IID_IMFTopologyNode) || guid_equal(riid, &IID_IMFAttributes) || guid_equal(riid, &IID_IUnknown)) {
    *out = iface;
    IMFTopologyNode_AddRef(iface);
    return S_OK;
  }
  *out = NULL;
  return E_NOINTERFACE;
}
static ULONG WINAPI node_AddRef(IMFTopologyNode *iface) { return (ULONG)InterlockedIncrement(&((Node *)iface)->ref); }
static void node_streams_free(NodeStreams *streams) {
  for (DWORD i = 0; i < streams->count; ++i)
    if (streams->items[i].preferred) IMFMediaType_Release(streams->items[i].preferred);
  mf_free(streams->items);
}
static ULONG WINAPI node_Release(IMFTopologyNode *iface) {
  Node *me = (Node *)iface;
  const LONG ref = InterlockedDecrement(&me->ref);
  if (!ref) {      /* (no stream is linked: a link is a reference) */
    node_streams_free(&me->inputs);
    node_streams_free(&me->outputs);
    if (me->tee_input_type) IMFMediaType_Release(me->tee_input_type);
    if (me->object) IUnknown_Release(me->object);
    IMFAttributes_Release(me->attributes);
    mf_free(me);
  }
  return (ULONG)ref;
}
/* The object, and with it the class of an object that can say what it is (IPersist): the node's MF_TOPONODE_TRANSFORM_OBJECTID, by which a node that is
 * written out and read back finds its transform again. */
static HRESULT WINAPI node_SetObject(IMFTopologyNode *iface, IUnknown *object) {
  Node *me = (Node *)iface;
  IPersist *persist = NULL;
  CLSID clsid;
  BOOL has_class = FALSE;
  if (object && SUCCEEDED(IUnknown_QueryInterface(object, &IID_IPersist, (void **)&persist))) {
    has_class = SUCCEEDED(IPersist_GetClassID(persist, &clsid));
    IPersist_Release(persist);
  }
  if (object) IUnknown_AddRef(object);
  EnterCriticalSection(&g_links_cs);
  IUnknown *old = me->object;
  me->object = object;
  LeaveCriticalSection(&g_links_cs);
  if (old) IUnknown_Release(old);
  if (has_class) IMFAttributes_SetGUID(me->attributes, &MF_TOPONODE_TRANSFORM_OBJECTID, &clsid);
  return S_OK;
}
static HRESULT WINAPI node_GetObject(IMFTopologyNode *iface, IUnknown **object) {
  Node *me = (Node *)iface;
  if (!object) return E_POINTER;
  EnterCriticalSection(&g_links_cs);
  if ((*object = me->object)) IUnknown_AddRef(*object);
  LeaveCriticalSection(&g_links_cs);
  return *object ? S_OK : E_FAIL;
}
static HRESULT WINAPI node_GetNodeType(IMFTopologyNode *iface, MF_TOPOLOGY_TYPE *type) {
  if (!type) return E_POINTER;
  *type = ((Node *)iface)->type;
  return S_OK;
}
static HRESULT WINAPI node_GetTopoNodeID(IMFTopologyNode *iface, TOPOID *id) {
  Node *me = (Node *)iface;
  if (!id) return E_POINTER;
  EnterCriticalSection(&g_links_cs);
  *id = me->id;
  LeaveCriticalSection(&g_links_cs);
  return S_OK;
}
static HRESULT WINAPI node_SetTopoNodeID(IMFTopologyNode *iface, TOPOID id) {
  Node *me = (Node *)iface;
  EnterCriticalSection(&g_links_cs);
  me->id = id;
  LeaveCriticalSection(&g_links_cs);
  return S_OK;
}
static HRESULT node_stream_count(Node *me, const NodeStreams *streams, DWORD *count) {
  if (!count) return E_POINTER;
  EnterCriticalSection(&g_links_cs);
  *count = streams->count;
  LeaveCriticalSection(&g_links_cs);
  return S_OK;
}
static HRESULT WINAPI node_GetInputCount(IMFTopologyNode *iface, DWORD *count) { return node_stream_count((Node *)iface, &((Node *)iface)->inputs, count); }
static HRESULT WINAPI node_GetOutputCount(IMFTopologyNode *iface, DWORD *count) { return node_stream_count((Node *)iface, &((Node *)iface)->outputs, count); }

/* The streams up to and with `index` exist after this. The lock is held. */
static HRESULT node_streams_reserve(NodeStreams *streams, DWORD index) {
  if (index < streams->count) return S_OK;
  if (index == 0xffffffffu) return E_INVALIDARG;
  NodeStream *items = mf_realloc_array(streams->items, (SIZE_T)index + 1, sizeof *items);
  if (!items) return E_OUTOFMEMORY;
  memset(&items[streams->count], 0, ((SIZE_T)index + 1 - streams->count) * sizeof *items);
  streams->items = items;
  streams->count = index + 1;
  return S_OK;
}
/* A tee's first input stream takes over the preferred type that was set before it existed. The lock is held. */
static HRESULT node_inputs_reserve(Node *me, DWORD index) {
  const DWORD before = me->inputs.count;
  const HRESULT hr = node_streams_reserve(&me->inputs, index);
  if (SUCCEEDED(hr) && !before && me->tee_input_type) {
    me->inputs.items[0].preferred = me->tee_input_type;
    me->tee_input_type = NULL;
  }
  return hr;
}
/* Breaks the link of an output stream, if it has one. The lock is held; the two references the link was go to `later`. */
static BOOL node_unlink_output(Node *me, DWORD index, Releases *later) {
  NodeStream *out = &me->outputs.items[index];
  Node *peer = out->peer;
  if (!peer) return FALSE;
  NodeStream *in = &peer->inputs.items[out->peer_stream];
  in->peer = NULL;
  in->peer_stream = 0;
  out->peer = NULL;
  out->peer_stream = 0;
  release_later(later, peer);      /* (the output's reference to the node downstream) */
  release_later(later, me);      /* (the input's reference to this node) */
  return TRUE;
}
/* Links an output of this node to an input of another. Whatever either stream was linked to before is unlinked first. */
static HRESULT WINAPI node_ConnectOutput(IMFTopologyNode *iface, DWORD output_index, IMFTopologyNode *downstream, DWORD input_index) {
  Node *me = (Node *)iface, *peer = node_of(downstream);
  Releases later = {0};
  HRESULT hr;
  if (!downstream) return E_POINTER;
  if (!peer) return E_INVALIDARG;      /* (a node of another implementation has no streams this one could link to) */
  if (me->type == MF_TOPOLOGY_OUTPUT_NODE || peer->type == MF_TOPOLOGY_SOURCESTREAM_NODE) return E_FAIL;
  EnterCriticalSection(&g_links_cs);
  if (SUCCEEDED(hr = node_streams_reserve(&me->outputs, output_index)) && SUCCEEDED(hr = node_inputs_reserve(peer, input_index))) {
    node_unlink_output(me, output_index, &later);
    NodeStream *in = &peer->inputs.items[input_index];
    if (in->peer) node_unlink_output(in->peer, in->peer_stream, &later);
    NodeStream *out = &me->outputs.items[output_index];
    out->peer = peer;
    out->peer_stream = input_index;
    in->peer = me;
    in->peer_stream = output_index;
    InterlockedIncrement(&peer->ref);
    InterlockedIncrement(&me->ref);
  }
  LeaveCriticalSection(&g_links_cs);
  release_now(&later);
  return hr;
}
static HRESULT WINAPI node_DisconnectOutput(IMFTopologyNode *iface, DWORD output_index) {
  Node *me = (Node *)iface;
  Releases later = {0};
  HRESULT hr = S_OK;
  EnterCriticalSection(&g_links_cs);
  if (output_index >= me->outputs.count) hr = E_INVALIDARG;
  else if (!node_unlink_output(me, output_index, &later)) hr = MF_E_NOT_FOUND;
  LeaveCriticalSection(&g_links_cs);
  release_now(&later);
  return hr;
}
static HRESULT node_get_peer(Node *me, const NodeStreams *streams, DWORD index, IMFTopologyNode **node, DWORD *peer_index) {
  HRESULT hr = S_OK;
  if (node) *node = NULL;
  if (peer_index) *peer_index = 0;
  if (!node || !peer_index) return E_POINTER;
  EnterCriticalSection(&g_links_cs);
  if (index >= streams->count) hr = E_INVALIDARG;
  else if (!streams->items[index].peer) hr = MF_E_NOT_FOUND;
  else {
    *node = &streams->items[index].peer->iface;
    IMFTopologyNode_AddRef(*node);
    *peer_index = streams->items[index].peer_stream;
  }
  LeaveCriticalSection(&g_links_cs);
  return hr;
}
static HRESULT WINAPI node_GetInput(IMFTopologyNode *iface, DWORD index, IMFTopologyNode **node, DWORD *output_index) {
  return node_get_peer((Node *)iface, &((Node *)iface)->inputs, index, node, output_index);
}
static HRESULT WINAPI node_GetOutput(IMFTopologyNode *iface, DWORD index, IMFTopologyNode **node, DWORD *input_index) {
  return node_get_peer((Node *)iface, &((Node *)iface)->outputs, index, node, input_index);
}
/* A preferred type names its stream into being. A null type takes the preference away. */
static HRESULT WINAPI node_SetOutputPrefType(IMFTopologyNode *iface, DWORD index, IMFMediaType *type) {
  Node *me = (Node *)iface;
  Releases later = {0};
  HRESULT hr;
  if (me->type == MF_TOPOLOGY_OUTPUT_NODE) return E_NOTIMPL;
  if (type) IMFMediaType_AddRef(type);
  EnterCriticalSection(&g_links_cs);
  if (SUCCEEDED(hr = node_streams_reserve(&me->outputs, index))) {
    release_later(&later, me->outputs.items[index].preferred);
    me->outputs.items[index].preferred = type;
  } else {
    release_later(&later, type);
  }
  LeaveCriticalSection(&g_links_cs);
  release_now(&later);
  return hr;
}
static HRESULT WINAPI node_GetOutputPrefType(IMFTopologyNode *iface, DWORD index, IMFMediaType **type) {
  Node *me = (Node *)iface;
  HRESULT hr = S_OK;
  if (!type) return E_POINTER;
  *type = NULL;
  if (me->type == MF_TOPOLOGY_OUTPUT_NODE) return E_NOTIMPL;
  EnterCriticalSection(&g_links_cs);
  if (index >= me->outputs.count) hr = E_INVALIDARG;
  else if (!(*type = me->outputs.items[index].preferred)) hr = E_FAIL;
  else IMFMediaType_AddRef(*type);
  LeaveCriticalSection(&g_links_cs);
  return hr;
}
static HRESULT WINAPI node_SetInputPrefType(IMFTopologyNode *iface, DWORD index, IMFMediaType *type) {
  Node *me = (Node *)iface;
  Releases later = {0};
  HRESULT hr = S_OK;
  if (me->type == MF_TOPOLOGY_SOURCESTREAM_NODE) return E_NOTIMPL;
  if (type) IMFMediaType_AddRef(type);
  EnterCriticalSection(&g_links_cs);
  if (me->type == MF_TOPOLOGY_TEE_NODE && !me->inputs.count) {
    /* (a tee has the one input, and this does not make it: the type waits for the stream) */
    if (index) {
      hr = MF_E_INVALIDTYPE;
      release_later(&later, type);
    } else {
      release_later(&later, me->tee_input_type);
      me->tee_input_type = type;
    }
  } else if (SUCCEEDED(hr = node_streams_reserve(&me->inputs, index))) {
    release_later(&later, me->inputs.items[index].preferred);
    me->inputs.items[index].preferred = type;
  } else {
    release_later(&later, type);
  }
  LeaveCriticalSection(&g_links_cs);
  release_now(&later);
  return hr;
}
static HRESULT WINAPI node_GetInputPrefType(IMFTopologyNode *iface, DWORD index, IMFMediaType **type) {
  Node *me = (Node *)iface;
  HRESULT hr = S_OK;
  if (!type) return E_POINTER;
  *type = NULL;
  if (me->type == MF_TOPOLOGY_SOURCESTREAM_NODE) return E_NOTIMPL;
  EnterCriticalSection(&g_links_cs);
  if (index < me->inputs.count) *type = me->inputs.items[index].preferred;
  else if (!index && me->tee_input_type) *type = me->tee_input_type;
  else hr = E_INVALIDARG;
  if (SUCCEEDED(hr)) {
    if (*type) IMFMediaType_AddRef(*type);
    else hr = E_FAIL;
  }
  LeaveCriticalSection(&g_links_cs);
  return hr;
}
/* Makes this node a copy of another of its kind: the identifier, the object, the preferred types and the attributes. The links are not copied, and
 * this node's own stay as they are. */
static HRESULT WINAPI node_CloneFrom(IMFTopologyNode *iface, IMFTopologyNode *source) {
  Node *me = (Node *)iface;
  MF_TOPOLOGY_TYPE type;
  TOPOID id;
  IUnknown *object = NULL;
  DWORD counts[2] = {0, 0};
  IMFMediaType **types[2] = {NULL, NULL}, *tee_type = NULL;
  Releases later = {0};
  HRESULT hr;
  if (!source) return E_POINTER;
  if (source == iface) return S_OK;
  if (FAILED(hr = IMFTopologyNode_GetNodeType(source, &type))) return hr;
  if (type != me->type) return MF_E_INVALIDTYPE;
  if (FAILED(hr = IMFTopologyNode_GetTopoNodeID(source, &id))) return hr;
  if (FAILED(IMFTopologyNode_GetObject(source, &object))) object = NULL;
  /* What the other node prefers, read through its interface (it may be changing; this is one moment of it). */
  if (SUCCEEDED(hr = IMFTopologyNode_GetInputCount(source, &counts[0]))) hr = IMFTopologyNode_GetOutputCount(source, &counts[1]);
  for (int side = 0; side < 2 && SUCCEEDED(hr); ++side) {
    if (!counts[side]) continue;
    if (!(types[side] = mf_realloc_array(NULL, counts[side], sizeof **types))) hr = E_OUTOFMEMORY;
    for (DWORD i = 0; SUCCEEDED(hr) && i < counts[side]; ++i) {
      types[side][i] = NULL;
      if (side == 0) IMFTopologyNode_GetInputPrefType(source, i, &types[side][i]);
      else IMFTopologyNode_GetOutputPrefType(source, i, &types[side][i]);
    }
  }
  if (SUCCEEDED(hr) && type == MF_TOPOLOGY_TEE_NODE && !counts[0]) IMFTopologyNode_GetInputPrefType(source, 0, &tee_type);
  if (SUCCEEDED(hr)) hr = IMFTopologyNode_CopyAllItems(source, me->attributes);
  if (SUCCEEDED(hr)) {
    EnterCriticalSection(&g_links_cs);
    if (counts[0]) hr = node_inputs_reserve(me, counts[0] - 1);
    if (SUCCEEDED(hr) && counts[1]) hr = node_streams_reserve(&me->outputs, counts[1] - 1);
    if (SUCCEEDED(hr)) {
      NodeStreams *streams[2] = {&me->inputs, &me->outputs};
      for (int side = 0; side < 2; ++side) {
        for (DWORD i = 0; i < streams[side]->count; ++i) {
          IMFMediaType *old = streams[side]->items[i].preferred;
          streams[side]->items[i].preferred = i < counts[side] ? types[side][i] : NULL;
          if (i < counts[side]) types[side][i] = old;      /* (released below with the rest) */
          else if (old) IMFMediaType_Release(old);      /* (a media type calls nothing back) */
        }
      }
      if (!me->inputs.count) {
        IMFMediaType *old = me->tee_input_type;
        me->tee_input_type = tee_type;
        tee_type = old;
      }
      me->id = id;
      release_later(&later, me->object);
      me->object = object;
      object = NULL;
    }
    LeaveCriticalSection(&g_links_cs);
  }
  release_now(&later);
  for (int side = 0; side < 2; ++side) {
    for (DWORD i = 0; types[side] && i < counts[side]; ++i)
      if (types[side][i]) IMFMediaType_Release(types[side][i]);
    mf_free(types[side]);
  }
  if (tee_type) IMFMediaType_Release(tee_type);
  if (object) IUnknown_Release(object);
  return hr;
}
static const IMFTopologyNodeVtbl node_vtbl = {
  node_QueryInterface, node_AddRef, node_Release, ATTR_METHODS(IMFTopologyNode), node_SetObject, node_GetObject, node_GetNodeType, node_GetTopoNodeID,
  node_SetTopoNodeID, node_GetInputCount, node_GetOutputCount, node_ConnectOutput, node_DisconnectOutput, node_GetInput, node_GetOutput, node_SetOutputPrefType,
  node_GetOutputPrefType, node_SetInputPrefType, node_GetInputPrefType, node_CloneFrom,
};
EXPORT HRESULT WINAPI MFCreateTopologyNode(MF_TOPOLOGY_TYPE type, IMFTopologyNode **node) {
  HRESULT hr = E_OUTOFMEMORY;
  if (!node) return E_POINTER;
  *node = NULL;
  if ((DWORD)type > MF_TOPOLOGY_TEE_NODE) return E_INVALIDARG;
  Node *me = mf_calloc(sizeof *me);
  if (!me || FAILED(hr = MFCreateAttributes(&me->attributes, 0))) {
    mf_free(me);
    return hr;
  }
  me->iface.lpVtbl = (IMFTopologyNodeVtbl *)&node_vtbl;
  me->ref = 1;
  me->type = type;
  me->id = next_id(&g_next_node_id);
  *node = &me->iface;
  return S_OK;
}

/* Breaks every link of a node, through its interface (so that it works for a node of any implementation). */
static void node_break_links(IMFTopologyNode *node) {
  DWORD count = 0;
  if (SUCCEEDED(IMFTopologyNode_GetOutputCount(node, &count)))
    for (DWORD i = 0; i < count; ++i) IMFTopologyNode_DisconnectOutput(node, i);
  if (SUCCEEDED(IMFTopologyNode_GetInputCount(node, &count))) {
    for (DWORD i = 0; i < count; ++i) {
      IMFTopologyNode *upstream;
      DWORD output;
      if (FAILED(IMFTopologyNode_GetInput(node, i, &upstream, &output))) continue;
      IMFTopologyNode_DisconnectOutput(upstream, output);
      IMFTopologyNode_Release(upstream);
    }
  }
}

/* ---- IMFTopology: a set of nodes, with an identifier and attributes ---- */
typedef struct Topology {
  IMFTopology iface;
  IMFAttributes *attributes;      /* (the two first: an AttrObject) */
  LONG ref;
  CRITICAL_SECTION cs;
  TOPOID id;
  IMFTopologyNode **nodes;
  DWORD count, capacity;
} Topology;

static const IMFTopologyVtbl topology_vtbl;
static Topology *topology_of(IMFTopology *iface) { return iface && iface->lpVtbl == &topology_vtbl ? (Topology *)iface : NULL; }

static HRESULT WINAPI topology_QueryInterface(IMFTopology *iface, REFIID riid, void **out) {
  if (!out) return E_POINTER;
  if (guid_equal(riid, &IID_IMFTopology) || guid_equal(riid, &IID_IMFAttributes) || guid_equal(riid, &IID_IUnknown)) {
    *out = iface;
    IMFTopology_AddRef(iface);
    return S_OK;
  }
  *out = NULL;
  return E_NOINTERFACE;
}
static ULONG WINAPI topology_AddRef(IMFTopology *iface) { return (ULONG)InterlockedIncrement(&((Topology *)iface)->ref); }
/* Takes every node out under the lock, then breaks their links and releases them outside it. */
static void topology_clear(Topology *me) {
  EnterCriticalSection(&me->cs);
  IMFTopologyNode **nodes = me->nodes;
  const DWORD count = me->count;
  me->nodes = NULL;
  me->count = me->capacity = 0;
  LeaveCriticalSection(&me->cs);
  for (DWORD i = 0; i < count; ++i) node_break_links(nodes[i]);
  for (DWORD i = 0; i < count; ++i) IMFTopologyNode_Release(nodes[i]);
  mf_free(nodes);
}
static ULONG WINAPI topology_Release(IMFTopology *iface) {
  Topology *me = (Topology *)iface;
  const LONG ref = InterlockedDecrement(&me->ref);
  if (!ref) {
    topology_clear(me);
    IMFAttributes_Release(me->attributes);
    DeleteCriticalSection(&me->cs);
    mf_free(me);
  }
  return (ULONG)ref;
}
static HRESULT WINAPI topology_GetTopologyID(IMFTopology *iface, TOPOID *id) {
  Topology *me = (Topology *)iface;
  if (!id) return E_POINTER;
  EnterCriticalSection(&me->cs);
  *id = me->id;
  LeaveCriticalSection(&me->cs);
  return S_OK;
}
/* A node is in a topology once, and no two nodes of a topology have the same identifier. */
static HRESULT WINAPI topology_AddNode(IMFTopology *iface, IMFTopologyNode *node) {
  Topology *me = (Topology *)iface;
  TOPOID id, other;
  HRESULT hr;
  if (!node) return E_POINTER;
  if (FAILED(hr = IMFTopologyNode_GetTopoNodeID(node, &id))) return hr;
  EnterCriticalSection(&me->cs);
  for (DWORD i = 0; i < me->count && SUCCEEDED(hr); ++i)
    if (me->nodes[i] == node || (SUCCEEDED(IMFTopologyNode_GetTopoNodeID(me->nodes[i], &other)) && other == id)) hr = E_INVALIDARG;
  if (SUCCEEDED(hr) && me->count == me->capacity) {
    const DWORD capacity = me->capacity ? me->capacity * 2 : 8;
    IMFTopologyNode **nodes = me->count >= 0xffffu ? NULL : mf_realloc_array(me->nodes, capacity, sizeof *nodes);      /* (GetNodeCount counts in 16 bits) */
    if (!nodes) hr = E_OUTOFMEMORY;
    else {
      me->nodes = nodes;
      me->capacity = capacity;
    }
  }
  if (SUCCEEDED(hr)) {
    me->nodes[me->count++] = node;
    IMFTopologyNode_AddRef(node);
  }
  LeaveCriticalSection(&me->cs);
  return hr;
}
/* The node leaves the topology and its links are broken; it stays a valid node for whoever holds it. */
static HRESULT WINAPI topology_RemoveNode(IMFTopology *iface, IMFTopologyNode *node) {
  Topology *me = (Topology *)iface;
  HRESULT hr = E_INVALIDARG;
  if (!node) return E_POINTER;
  EnterCriticalSection(&me->cs);
  for (DWORD i = 0; i < me->count; ++i) {
    if (me->nodes[i] != node) continue;
    memmove(&me->nodes[i], &me->nodes[i + 1], (SIZE_T)(me->count - i - 1) * sizeof *me->nodes);
    --me->count;
    hr = S_OK;
    break;
  }
  LeaveCriticalSection(&me->cs);
  if (SUCCEEDED(hr)) {
    node_break_links(node);
    IMFTopologyNode_Release(node);
  }
  return hr;
}
static HRESULT WINAPI topology_GetNodeCount(IMFTopology *iface, WORD *count) {
  Topology *me = (Topology *)iface;
  if (!count) return E_POINTER;
  EnterCriticalSection(&me->cs);
  *count = (WORD)me->count;
  LeaveCriticalSection(&me->cs);
  return S_OK;
}
static HRESULT WINAPI topology_GetNode(IMFTopology *iface, WORD index, IMFTopologyNode **node) {
  Topology *me = (Topology *)iface;
  HRESULT hr = S_OK;
  if (!node) return E_POINTER;
  *node = NULL;
  EnterCriticalSection(&me->cs);
  if (index >= me->count) hr = MF_E_INVALIDINDEX;
  else { *node = me->nodes[index]; IMFTopologyNode_AddRef(*node); }
  LeaveCriticalSection(&me->cs);
  return hr;
}
static HRESULT WINAPI topology_Clear(IMFTopology *iface) {
  topology_clear((Topology *)iface);
  return S_OK;
}
/* The nodes of a topology at this moment, each with a reference: `*nodes` is freed with mf_free. */
static HRESULT topology_snapshot(IMFTopology *topology, IMFTopologyNode ***nodes, DWORD *count) {
  WORD total = 0;
  HRESULT hr;
  *nodes = NULL;
  *count = 0;
  if (FAILED(hr = IMFTopology_GetNodeCount(topology, &total)) || !total) return hr;
  if (!(*nodes = mf_realloc_array(NULL, total, sizeof **nodes))) return E_OUTOFMEMORY;
  for (WORD i = 0; i < total; ++i) {
    if (FAILED(IMFTopology_GetNode(topology, i, &(*nodes)[*count]))) break;      /* (it shrank meanwhile) */
    ++*count;
  }
  return S_OK;
}
static void snapshot_free(IMFTopologyNode **nodes, DWORD count) {
  for (DWORD i = 0; i < count; ++i) IMFTopologyNode_Release(nodes[i]);
  mf_free(nodes);
}
/* Makes this topology a copy of another: its nodes are let go of, a clone of every node of the other is added, the clones are linked as the originals
 * are, and the attributes are copied. The topology keeps its own identifier. */
static HRESULT WINAPI topology_CloneFrom(IMFTopology *iface, IMFTopology *source) {
  Topology *me = (Topology *)iface;
  IMFTopologyNode **theirs = NULL, **clones = NULL;
  DWORD count = 0;
  HRESULT hr;
  if (!source) return E_POINTER;
  if (source == iface) return S_OK;
  if (FAILED(hr = topology_snapshot(source, &theirs, &count))) return hr;
  topology_clear(me);
  if (count && !(clones = mf_calloc((SIZE_T)count * sizeof *clones))) hr = E_OUTOFMEMORY;
  for (DWORD i = 0; i < count && SUCCEEDED(hr); ++i) {
    MF_TOPOLOGY_TYPE type;
    if (SUCCEEDED(hr = IMFTopologyNode_GetNodeType(theirs[i], &type)) && SUCCEEDED(hr = MFCreateTopologyNode(type, &clones[i])) &&
        SUCCEEDED(hr = IMFTopologyNode_CloneFrom(clones[i], theirs[i])))
      hr = topology_AddNode(iface, clones[i]);
  }
  for (DWORD i = 0; i < count && SUCCEEDED(hr); ++i) {
    DWORD outputs = 0;
    IMFTopologyNode_GetOutputCount(theirs[i], &outputs);
    for (DWORD output = 0; output < outputs && SUCCEEDED(hr); ++output) {
      IMFTopologyNode *downstream;
      DWORD input;
      if (FAILED(IMFTopologyNode_GetOutput(theirs[i], output, &downstream, &input))) continue;
      for (DWORD k = 0; k < count; ++k) {      /* (a link to a node outside the topology has no clone to go to) */
        if (theirs[k] != downstream) continue;
        hr = IMFTopologyNode_ConnectOutput(clones[i], output, clones[k], input);
        break;
      }
      IMFTopologyNode_Release(downstream);
    }
  }
  if (SUCCEEDED(hr)) hr = IMFTopology_CopyAllItems(source, me->attributes);
  if (clones) snapshot_free(clones, count);
  snapshot_free(theirs, count);
  return hr;
}
/* A collection of the topology's nodes of one kind. */
static HRESULT topology_nodes_of_kind(Topology *me, MF_TOPOLOGY_TYPE kind, IMFCollection **collection) {
  IMFTopologyNode **nodes;
  DWORD count;
  HRESULT hr;
  if (!collection) return E_POINTER;
  *collection = NULL;
  if (FAILED(hr = topology_snapshot(&me->iface, &nodes, &count))) return hr;
  if (SUCCEEDED(hr = MFCreateCollection(collection))) {
    for (DWORD i = 0; i < count && SUCCEEDED(hr); ++i) {
      MF_TOPOLOGY_TYPE type;
      if (SUCCEEDED(IMFTopologyNode_GetNodeType(nodes[i], &type)) && type == kind) hr = IMFCollection_AddElement(*collection, (IUnknown *)nodes[i]);
    }
    if (FAILED(hr)) {
      IMFCollection_Release(*collection);
      *collection = NULL;
    }
  }
  snapshot_free(nodes, count);
  return hr;
}
static HRESULT WINAPI topology_GetSourceNodeCollection(IMFTopology *iface, IMFCollection **collection) {
  return topology_nodes_of_kind((Topology *)iface, MF_TOPOLOGY_SOURCESTREAM_NODE, collection);
}
static HRESULT WINAPI topology_GetOutputNodeCollection(IMFTopology *iface, IMFCollection **collection) {
  return topology_nodes_of_kind((Topology *)iface, MF_TOPOLOGY_OUTPUT_NODE, collection);
}
static HRESULT WINAPI topology_GetNodeByID(IMFTopology *iface, TOPOID id, IMFTopologyNode **node) {
  Topology *me = (Topology *)iface;
  TOPOID other;
  if (!node) return E_POINTER;
  *node = NULL;
  EnterCriticalSection(&me->cs);
  for (DWORD i = 0; i < me->count && !*node; ++i)
    if (SUCCEEDED(IMFTopologyNode_GetTopoNodeID(me->nodes[i], &other)) && other == id) { *node = me->nodes[i]; IMFTopologyNode_AddRef(*node); }
  LeaveCriticalSection(&me->cs);
  return *node ? S_OK : MF_E_NOT_FOUND;
}
static const IMFTopologyVtbl topology_vtbl = {
  topology_QueryInterface, topology_AddRef, topology_Release, ATTR_METHODS(IMFTopology), topology_GetTopologyID, topology_AddNode, topology_RemoveNode,
  topology_GetNodeCount, topology_GetNode, topology_Clear, topology_CloneFrom, topology_GetNodeByID, topology_GetSourceNodeCollection,
  topology_GetOutputNodeCollection,
};
EXPORT HRESULT WINAPI MFCreateTopology(IMFTopology **topology) {
  HRESULT hr = E_OUTOFMEMORY;
  if (!topology) return E_POINTER;
  *topology = NULL;
  Topology *me = mf_calloc(sizeof *me);
  if (!me || FAILED(hr = MFCreateAttributes(&me->attributes, 0))) {
    mf_free(me);
    return hr;
  }
  me->iface.lpVtbl = (IMFTopologyVtbl *)&topology_vtbl;
  me->ref = 1;
  me->id = next_id(&g_next_topology_id);
  InitializeCriticalSection(&me->cs);
  *topology = &me->iface;
  return S_OK;
}

/* ---- What flows through a node's stream ---- */

/* The identifier a transform gives its stream number `index` (IMFTransform::GetStreamIDs); a transform that numbers its streams from zero says E_NOTIMPL. */
static HRESULT transform_stream_id(IMFTransform *transform, BOOL output, DWORD index, DWORD *id) {
  DWORD inputs = 0, outputs = 0, *ids;
  HRESULT hr;
  *id = index;
  if (FAILED(hr = IMFTransform_GetStreamCount(transform, &inputs, &outputs))) return hr;
  if (index >= (output ? outputs : inputs)) return MF_E_INVALIDSTREAMNUMBER;
  if (!(ids = mf_realloc_array(NULL, (SIZE_T)inputs + outputs, sizeof *ids))) return E_OUTOFMEMORY;
  hr = IMFTransform_GetStreamIDs(transform, inputs, ids, outputs, ids + inputs);
  if (SUCCEEDED(hr)) *id = output ? ids[inputs + index] : ids[index];
  mf_free(ids);
  return hr == E_NOTIMPL ? S_OK : hr;
}
static HRESULT node_object(IMFTopologyNode *node, REFIID riid, void **out) {
  IUnknown *object;
  HRESULT hr;
  *out = NULL;
  if (FAILED(hr = IMFTopologyNode_GetObject(node, &object))) return hr;
  hr = IUnknown_QueryInterface(object, riid, out);
  IUnknown_Release(object);
  return hr;
}
/* The media type handler of an output node's stream sink, or of a source node's stream descriptor. */
static HRESULT node_type_handler(IMFTopologyNode *node, MF_TOPOLOGY_TYPE type, IMFMediaTypeHandler **handler) {
  HRESULT hr;
  *handler = NULL;
  if (type == MF_TOPOLOGY_OUTPUT_NODE) {
    IMFStreamSink *sink;
    if (FAILED(hr = node_object(node, &IID_IMFStreamSink, (void **)&sink))) return hr;
    hr = IMFStreamSink_GetMediaTypeHandler(sink, handler);
    IMFStreamSink_Release(sink);
  } else {
    IMFStreamDescriptor *descriptor;
    if (FAILED(hr = IMFTopologyNode_GetUnknown(node, &MF_TOPONODE_STREAM_DESCRIPTOR, &IID_IMFStreamDescriptor, (void **)&descriptor))) return hr;
    hr = IMFStreamDescriptor_GetMediaTypeHandler(descriptor, handler);
    IMFStreamDescriptor_Release(descriptor);
  }
  if (SUCCEEDED(hr) && !*handler) hr = E_UNEXPECTED;
  return hr;
}
/* The media type the object of a node has on one of its streams: a stream sink's or a stream descriptor's current type, a transform's current input or
 * output type. A tee has no object; what flows through it is what flows into it. */
static HRESULT node_current_type(IMFTopologyNode *node, DWORD stream, BOOL output, IMFMediaType **type, int depth) {
  MF_TOPOLOGY_TYPE kind;
  HRESULT hr;
  if (FAILED(hr = IMFTopologyNode_GetNodeType(node, &kind))) return hr;
  switch (kind) {
    case MF_TOPOLOGY_OUTPUT_NODE:
    case MF_TOPOLOGY_SOURCESTREAM_NODE: {
      IMFMediaTypeHandler *handler;
      if (stream || output != (kind == MF_TOPOLOGY_SOURCESTREAM_NODE)) return MF_E_INVALIDSTREAMNUMBER;
      if (FAILED(hr = node_type_handler(node, kind, &handler))) return hr;
      hr = IMFMediaTypeHandler_GetCurrentMediaType(handler, type);
      IMFMediaTypeHandler_Release(handler);
      if (SUCCEEDED(hr) && !*type) hr = MF_E_NOT_INITIALIZED;
      return hr;
    }
    case MF_TOPOLOGY_TRANSFORM_NODE: {
      IMFTransform *transform;
      DWORD id;
      if (FAILED(hr = node_object(node, &IID_IMFTransform, (void **)&transform))) return hr;
      if (SUCCEEDED(hr = transform_stream_id(transform, output, stream, &id)))
        hr = output ? IMFTransform_GetOutputCurrentType(transform, id, type) : IMFTransform_GetInputCurrentType(transform, id, type);
      IMFTransform_Release(transform);
      return hr;
    }
    case MF_TOPOLOGY_TEE_NODE: {
      IMFTopologyNode *upstream;
      DWORD count = 0, upstream_output;
      if (output) {
        IMFTopologyNode_GetOutputCount(node, &count);
        if (stream >= count) return MF_E_INVALIDSTREAMNUMBER;
      } else if (stream) {
        return MF_E_INVALIDSTREAMNUMBER;
      }
      if (depth < 16 && SUCCEEDED(IMFTopologyNode_GetInput(node, 0, &upstream, &upstream_output))) {
        hr = node_current_type(upstream, upstream_output, TRUE, type, depth + 1);
        IMFTopologyNode_Release(upstream);
        if (SUCCEEDED(hr)) return hr;
      }
      return SUCCEEDED(IMFTopologyNode_GetInputPrefType(node, 0, type)) ? S_OK : MF_E_NOT_INITIALIZED;
    }
    default:
      return E_INVALIDARG;
  }
}
EXPORT HRESULT WINAPI MFGetTopoNodeCurrentType(IMFTopologyNode *node, DWORD stream, BOOL output, IMFMediaType **type) {
  if (!type) return E_POINTER;
  *type = NULL;
  if (!node) return E_POINTER;
  const HRESULT hr = node_current_type(node, stream, output, type, 0);
  if (FAILED(hr) && *type) {
    IMFMediaType_Release(*type);
    *type = NULL;
  }
  return hr;
}
