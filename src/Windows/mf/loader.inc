/* mf.dll: the topology loader. Included by mf.c. */

/* ---- IMFTopoLoader: makes a full topology of a partial one ----
 * A partial topology says what is to be joined - source streams, the program's own transforms, tees, stream sinks - without saying how. The full topology
 * the loader answers with has a clone of every node (same identifier, same object), every link carrying a media type that both of its ends have accepted
 * (set on the stream descriptor's handler, the transforms and the stream sink's handler), and, where two ends could not agree, transforms of the registry
 * between them: a converter (an audio effect such as a resampler, a video processor or video effect such as a colour converter) or a decoder, alone or
 * followed by a converter. The full topology has the identifier and the attributes of the partial one.
 *
 * What steers it:
 *  - MF_TOPONODE_CONNECT_METHOD of the node a link leads into says what may be put in front of it: nothing (MF_CONNECT_DIRECT), a converter
 *    (MF_CONNECT_ALLOW_CONVERTER), or a decoder too (MF_CONNECT_ALLOW_DECODER, also what a node without the attribute gets). MF_CONNECT_AS_OPTIONAL on a
 *    transform node lets the loader leave the node out when it cannot be linked in; MF_CONNECT_AS_OPTIONAL_BRANCH on a node lets the loader drop the node
 *    and everything downstream of it when the link into it cannot be made.
 *  - The types a source stream offers: its current type alone, or, with the topology's MF_TOPOLOGY_ENUMERATE_SOURCE_TYPES, each of its types in turn. All of
 *    them are tried directly, then all with a converter, then all with a decoder; with MF_CONNECT_RESOLVE_INDEPENDENT_OUTPUTTYPES on the source node each
 *    type is tried in all three ways before the next one.
 *  - MF_TOPONODE_LOCKED: the types of the node's object are left as they are, and the link must fit them.
 *  - A transform node without an object gets the transform of its MF_TOPONODE_TRANSFORM_OBJECTID (the one of the node with the same identifier in the
 *    previous full topology, if the caller gave one; else a new one), and one with an activation object the transform that makes.
 *  - MF_TOPOLOGY_HARDWARE_MODE: whether hardware transforms are looked for too (or alone). MF_TOPOLOGY_DXVA_MODE: unless it is "none", a transform that
 *    says it can work on Direct3D surfaces (MF_SA_D3D_AWARE) and feeds a stream sink with a Direct3D device manager is given that manager before its
 *    types are set (MFT_MESSAGE_SET_D3D_MANAGER), and its node is marked MF_TOPONODE_D3DAWARE.
 * What it leaves behind: MF_TOPONODE_DECODER and MF_TOPONODE_TRANSFORM_OBJECTID on the nodes it inserted, MF_TOPOLOGY_RESOLUTION_STATUS on the full
 * topology (whether an optional node was left out), and on failure MF_TOPONODE_ERRORCODE, MF_TOPONODE_ERROR_MAJORTYPE and MF_TOPONODE_ERROR_SUBTYPE on the
 * partial topology's node whose output could not be linked.
 *
 * As on Windows, an output node must hold a stream sink: the loader does not activate sinks (MF_E_TOPO_SINK_ACTIVATES_UNSUPPORTED); whoever calls it
 * directly binds the output nodes first, as the media session does for the topologies it is given. */

typedef struct LoadNode LoadNode;
struct LoadNode {
  IMFTopologyNode *in;      /* the node of the partial topology (no reference: the snapshot holds it); NULL for a node the loader inserted */
  IMFTopologyNode *out;      /* the node of the full topology */
  MF_TOPOLOGY_TYPE type;
  UINT32 method;      /* MF_TOPONODE_CONNECT_METHOD */
  DWORD pending;      /* linked inputs that have no media type yet */
  BOOL done;      /* its outputs have been dealt with */
  BOOL removed;      /* left out of the full topology (an optional node or branch) */
  BOOL first_output_done;      /* an optional node's output was resolved together with its input */
  BOOL d3d_offered;
  LoadNode *toward;      /* an inserted node: what it was inserted in front of */
  IMFMediaType *tee_type;      /* what flows through a tee */
};
typedef struct Load {
  IMFTopology *output, *current;
  LoadNode **nodes;
  DWORD count, capacity;
  BOOL enumerate_source_types;
  UINT32 hardware_mode, dxva_mode, status;
} Load;

static HRESULT load_resolve(Load *load, LoadNode *up, DWORD up_stream, LoadNode *down, DWORD down_stream, UINT32 allowed);

static HRESULT load_add(Load *load, LoadNode *node) {
  if (load->count == load->capacity) {
    const DWORD capacity = load->capacity ? load->capacity * 2 : 16;
    LoadNode **nodes = mf_realloc_array(load->nodes, capacity, sizeof *nodes);
    if (!nodes) return E_OUTOFMEMORY;
    load->nodes = nodes;
    load->capacity = capacity;
  }
  load->nodes[load->count++] = node;
  return S_OK;
}
static void load_node_free(LoadNode *node) {
  if (node->tee_type) IMFMediaType_Release(node->tee_type);
  if (node->out) IMFTopologyNode_Release(node->out);
  mf_free(node);
}
static LoadNode *load_find(Load *load, IMFTopologyNode *in) {
  for (DWORD i = 0; i < load->count; ++i)
    if (load->nodes[i]->in == in) return load->nodes[i];
  return NULL;
}
/* The node an output of a node of the partial topology leads to, and the input it leads into. */
static LoadNode *load_downstream(Load *load, LoadNode *node, DWORD output, DWORD *input) {
  IMFTopologyNode *downstream;
  if (!node->in || FAILED(IMFTopologyNode_GetOutput(node->in, output, &downstream, input))) return NULL;
  LoadNode *found = load_find(load, downstream);
  IMFTopologyNode_Release(downstream);
  return found;
}
/* Takes the nodes inserted since `mark` out again. */
static void load_rollback(Load *load, DWORD mark) {
  while (load->count > mark) {
    LoadNode *node = load->nodes[--load->count];
    if (FAILED(IMFTopology_RemoveNode(load->output, node->out))) node_break_links(node->out);      /* (not added yet: its links are still to break) */
    load_node_free(node);
  }
}
static BOOL load_node_flag(LoadNode *node, REFGUID key) {
  UINT32 value = 0;
  return SUCCEEDED(IMFTopologyNode_GetUINT32(node->out, key, &value)) && value;
}

/* A Direct3D-aware transform in front of a stream sink that has a device manager is given the manager, before its types are set. */
static void load_offer_d3d(Load *load, LoadNode *node, IMFTransform *transform) {
  DWORD input;
  IMFStreamSink *sink;
  IUnknown *manager;
  IMFAttributes *attributes;
  UINT32 aware = 0;
  if (node->d3d_offered || load->dxva_mode == kDxvaNone) return;
  node->d3d_offered = TRUE;
  LoadNode *down = node->in ? load_downstream(load, node, 0, &input) : node->toward;
  if (!down || down->type != MF_TOPOLOGY_OUTPUT_NODE || FAILED(node_object(down->out, &IID_IMFStreamSink, (void **)&sink))) return;
  if (SUCCEEDED(MFGetService((IUnknown *)sink, &MR_VIDEO_ACCELERATION_SERVICE, &IID_IDirect3DDeviceManager9, (void **)&manager)) && manager) {
    if (SUCCEEDED(IMFTransform_GetAttributes(transform, &attributes)) && attributes) {
      if (SUCCEEDED(IMFAttributes_GetUINT32(attributes, &MF_SA_D3D_AWARE, &aware)) && aware &&
          SUCCEEDED(IMFTransform_ProcessMessage(transform, MFT_MESSAGE_SET_D3D_MANAGER, (ULONG_PTR)manager)))
        IMFTopologyNode_SetUINT32(node->out, &MF_TOPONODE_D3DAWARE, 1);
      IMFAttributes_Release(attributes);
    }
    IUnknown_Release(manager);
  }
  IMFStreamSink_Release(sink);
}

/* ---- The two ends of a link ---- */

typedef struct TypeList {
  IMFMediaType **items;
  DWORD count;
} TypeList;
static BOOL types_add(TypeList *list, IMFMediaType *type) {      /* (takes the reference) */
  IMFMediaType **items = mf_realloc_array(list->items, (SIZE_T)list->count + 1, sizeof *items);
  if (!items) {
    IMFMediaType_Release(type);
    return FALSE;
  }
  list->items = items;
  list->items[list->count++] = type;
  return TRUE;
}
static void types_free(TypeList *list) {
  for (DWORD i = 0; i < list->count; ++i) IMFMediaType_Release(list->items[i]);
  mf_free(list->items);
  list->items = NULL;
  list->count = 0;
}
/* The media types an output stream of a node can give, in the order to try them. An empty list comes with the reason as the result. */
static HRESULT load_up_types(Load *load, LoadNode *up, DWORD stream, TypeList *list) {
  IMFMediaType *type;
  HRESULT hr = S_OK;
  list->items = NULL;
  list->count = 0;
  switch (up->type) {
    case MF_TOPOLOGY_SOURCESTREAM_NODE: {
      IMFMediaTypeHandler *handler;
      DWORD count = 0;
      if (stream) return MF_E_INVALIDSTREAMNUMBER;
      if (FAILED(hr = node_type_handler(up->out, up->type, &handler))) return hr;
      if (load->enumerate_source_types) {
        hr = IMFMediaTypeHandler_GetMediaTypeCount(handler, &count);
        for (DWORD i = 0; SUCCEEDED(hr) && i < count; ++i)
          if (SUCCEEDED(IMFMediaTypeHandler_GetMediaTypeByIndex(handler, i, &type)) && type && !types_add(list, type)) hr = E_OUTOFMEMORY;
      } else if ((SUCCEEDED(IMFMediaTypeHandler_GetCurrentMediaType(handler, &type)) && type) ||
                 (SUCCEEDED(hr = IMFMediaTypeHandler_GetMediaTypeByIndex(handler, 0, &type)) && type)) {
        if (!types_add(list, type)) hr = E_OUTOFMEMORY;
      }
      IMFMediaTypeHandler_Release(handler);
      break;
    }
    case MF_TOPOLOGY_TRANSFORM_NODE: {
      IMFTransform *transform;
      DWORD id;
      if (FAILED(hr = node_object(up->out, &IID_IMFTransform, (void **)&transform))) return hr;
      if (SUCCEEDED(hr = transform_stream_id(transform, TRUE, stream, &id))) {
        if (SUCCEEDED(IMFTransform_GetOutputCurrentType(transform, id, &type)) && type && !types_add(list, type)) hr = E_OUTOFMEMORY;
        if (SUCCEEDED(hr) && !load_node_flag(up, &MF_TOPONODE_LOCKED)) {
          for (DWORD i = 0; i < 1024; ++i) {      /* (no transform has that many; one that never says "no more" must not hold the loader for ever) */
            const HRESULT got = IMFTransform_GetOutputAvailableType(transform, id, i, &type);
            if (FAILED(got) || !type) {
              if (!list->count && got != MF_E_NO_MORE_TYPES) hr = got;
              break;
            }
            if (!types_add(list, type)) { hr = E_OUTOFMEMORY; break; }
          }
        }
      }
      IMFTransform_Release(transform);
      break;
    }
    case MF_TOPOLOGY_TEE_NODE:
      if (up->tee_type) {
        IMFMediaType_AddRef(up->tee_type);
        if (!types_add(list, up->tee_type)) hr = E_OUTOFMEMORY;
      }
      break;
    default:
      return MF_E_TOPO_UNSUPPORTED;
  }
  if (FAILED(hr)) types_free(list);
  else if (!list->count) hr = MF_E_INVALIDMEDIATYPE;
  return hr;
}
/* Makes `type` what the output stream gives. */
static HRESULT load_up_commit(LoadNode *up, DWORD stream, IMFMediaType *type) {
  HRESULT hr;
  if (up->type == MF_TOPOLOGY_SOURCESTREAM_NODE) {
    IMFMediaTypeHandler *handler;
    if (FAILED(hr = node_type_handler(up->out, up->type, &handler))) return hr;
    hr = IMFMediaTypeHandler_SetCurrentMediaType(handler, type);
    IMFMediaTypeHandler_Release(handler);
    return hr;
  }
  if (up->type == MF_TOPOLOGY_TRANSFORM_NODE) {
    IMFTransform *transform;
    IMFMediaType *current = NULL;
    DWORD id;
    if (FAILED(hr = node_object(up->out, &IID_IMFTransform, (void **)&transform))) return hr;
    if (SUCCEEDED(hr = transform_stream_id(transform, TRUE, stream, &id))) {
      /* (the type it has already is left alone: setting a type again makes some transforms start over) */
      const BOOL same = SUCCEEDED(IMFTransform_GetOutputCurrentType(transform, id, &current)) && current && media_types_match(current, type);
      if (current) IMFMediaType_Release(current);
      if (!same) hr = load_node_flag(up, &MF_TOPONODE_LOCKED) ? MF_E_INVALIDMEDIATYPE : IMFTransform_SetOutputType(transform, id, type, 0);
    }
    IMFTransform_Release(transform);
    return hr;
  }
  return S_OK;      /* (a tee passes on what it was given) */
}
/* Whether the input stream of a node takes `type`; unless this is only a test, the type is then set there. */
static HRESULT load_down_accept(Load *load, LoadNode *down, DWORD stream, IMFMediaType *type, BOOL test) {
  const BOOL locked = load_node_flag(down, &MF_TOPONODE_LOCKED);
  IMFMediaType *current = NULL;
  HRESULT hr;
  switch (down->type) {
    case MF_TOPOLOGY_OUTPUT_NODE: {
      IMFMediaTypeHandler *handler;
      if (stream) return MF_E_INVALIDSTREAMNUMBER;
      if (FAILED(hr = node_type_handler(down->out, down->type, &handler))) return hr;
      if (locked) {
        hr = SUCCEEDED(IMFMediaTypeHandler_GetCurrentMediaType(handler, &current)) && current && media_types_match(current, type) ? S_OK : MF_E_INVALIDMEDIATYPE;
      } else if (SUCCEEDED(hr = IMFMediaTypeHandler_IsMediaTypeSupported(handler, type, NULL)) && !test) {
        hr = IMFMediaTypeHandler_SetCurrentMediaType(handler, type);
      }
      IMFMediaTypeHandler_Release(handler);
      break;
    }
    case MF_TOPOLOGY_TRANSFORM_NODE: {
      IMFTransform *transform;
      DWORD id;
      if (FAILED(hr = node_object(down->out, &IID_IMFTransform, (void **)&transform))) return hr;
      if (SUCCEEDED(hr = transform_stream_id(transform, FALSE, stream, &id))) {
        if (locked) {
          hr = SUCCEEDED(IMFTransform_GetInputCurrentType(transform, id, &current)) && current && media_types_match(current, type) ? S_OK : MF_E_INVALIDMEDIATYPE;
        } else {
          load_offer_d3d(load, down, transform);
          hr = IMFTransform_SetInputType(transform, id, type, test ? MFT_SET_TYPE_TEST_ONLY : 0);
        }
      }
      IMFTransform_Release(transform);
      break;
    }
    case MF_TOPOLOGY_TEE_NODE:
      if (stream) return MF_E_INVALIDSTREAMNUMBER;
      hr = S_OK;
      if (!test) {
        set_unknown(&down->tee_type, type);
        IMFTopologyNode_SetInputPrefType(down->out, 0, type);      /* (so that who reads the full topology sees what the tee carries) */
      }
      break;
    default:
      return MF_E_TOPO_UNSUPPORTED;      /* (nothing leads into a source) */
  }
  if (current) IMFMediaType_Release(current);
  return hr;
}

/* ---- Making one link ---- */

static HRESULT load_connect_direct(Load *load, LoadNode *up, DWORD up_stream, LoadNode *down, DWORD down_stream, IMFMediaType *type) {
  HRESULT hr;
  if (FAILED(hr = load_down_accept(load, down, down_stream, type, TRUE))) return hr;
  if (FAILED(hr = load_up_commit(up, up_stream, type))) return hr;
  if (FAILED(hr = load_down_accept(load, down, down_stream, type, FALSE))) return hr;
  return IMFTopologyNode_ConnectOutput(up->out, up_stream, down->out, down_stream);
}
/* Puts a transform of the registry between the two streams: a decoder (whose output may need a converter after it) or a converter for `type`. */
static HRESULT load_insert_transform(Load *load, LoadNode *up, DWORD up_stream, LoadNode *down, DWORD down_stream, IMFMediaType *type, BOOL decoder) {
  const HRESULT none = decoder ? MF_E_TOPO_CODEC_NOT_FOUND : MF_E_TRANSFORM_NOT_POSSIBLE_FOR_CURRENT_MEDIATYPE_COMBINATION;
  MFT_REGISTER_TYPE_INFO info;
  const GUID *categories[2] = {NULL, NULL};
  UINT32 flags = MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_LOCALMFT | MFT_ENUM_FLAG_SORTANDFILTER;
  BOOL linked = FALSE;
  HRESULT hr;
  if (FAILED(IMFMediaType_GetGUID(type, &MF_MT_MAJOR_TYPE, &info.guidMajorType)) || FAILED(IMFMediaType_GetGUID(type, &MF_MT_SUBTYPE, &info.guidSubtype))) return none;
  if (guid_equal(&info.guidMajorType, &MFMediaType_Audio)) {
    categories[0] = decoder ? &MFT_CATEGORY_AUDIO_DECODER : &MFT_CATEGORY_AUDIO_EFFECT;
  } else if (guid_equal(&info.guidMajorType, &MFMediaType_Video)) {
    categories[0] = decoder ? &MFT_CATEGORY_VIDEO_DECODER : &MFT_CATEGORY_VIDEO_PROCESSOR;
    if (!decoder) categories[1] = &MFT_CATEGORY_VIDEO_EFFECT;
  } else {
    return none;
  }
  if (load->hardware_mode == kHardwareUse) flags |= MFT_ENUM_FLAG_HARDWARE;
  else if (load->hardware_mode == kHardwareOnly) flags = MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_SORTANDFILTER;
  if (FAILED(hr = load_up_commit(up, up_stream, type))) return hr;
  for (int c = 0; c < 2 && categories[c] && !linked; ++c) {
    IMFActivate **activates = NULL;
    UINT32 count = 0;
    if (FAILED(MFTEnumEx(*categories[c], flags, &info, NULL, &activates, &count))) continue;
    for (UINT32 i = 0; i < count; ++i) {
      IMFTransform *transform = NULL;
      IMFAttributes *attributes = NULL;
      IMFTopologyNode *made = NULL;
      LoadNode *node = NULL;
      UINT32 async = 0;
      CLSID clsid;
      if (!linked && SUCCEEDED(IMFActivate_ActivateObject(activates[i], &IID_IMFTransform, (void **)&transform)) && transform) {
        /* (an asynchronous transform works only for a caller that says it knows how to drive one) */
        if (SUCCEEDED(IMFTransform_GetAttributes(transform, &attributes)) && attributes) {
          if (SUCCEEDED(IMFAttributes_GetUINT32(attributes, &MF_TRANSFORM_ASYNC, &async)) && async) IMFAttributes_SetUINT32(attributes, &MF_TRANSFORM_ASYNC_UNLOCK, 1);
          IMFAttributes_Release(attributes);
        }
        const DWORD mark = load->count;
        if (SUCCEEDED(hr = MFCreateTopologyNode(MF_TOPOLOGY_TRANSFORM_NODE, &made)) && SUCCEEDED(hr = IMFTopologyNode_SetObject(made, (IUnknown *)transform))) {
          if (SUCCEEDED(IMFActivate_GetGUID(activates[i], &MFT_TRANSFORM_CLSID_Attribute, &clsid))) IMFTopologyNode_SetGUID(made, &MF_TOPONODE_TRANSFORM_OBJECTID, &clsid);
          if (decoder) IMFTopologyNode_SetUINT32(made, &MF_TOPONODE_DECODER, 1);
          if (!(node = mf_calloc(sizeof *node))) hr = E_OUTOFMEMORY;
        }
        if (SUCCEEDED(hr)) {
          node->out = made;
          made = NULL;
          node->type = MF_TOPOLOGY_TRANSFORM_NODE;
          node->toward = down;
          if (FAILED(hr = load_add(load, node))) load_node_free(node);
        }
        if (SUCCEEDED(hr)) {
          if (SUCCEEDED(hr = load_down_accept(load, node, 0, type, FALSE)) &&
              SUCCEEDED(hr = load_resolve(load, node, 0, down, down_stream, decoder ? MF_CONNECT_ALLOW_CONVERTER : MF_CONNECT_DIRECT)) &&
              SUCCEEDED(hr = IMFTopologyNode_ConnectOutput(up->out, up_stream, node->out, 0)))
            hr = IMFTopology_AddNode(load->output, node->out);
          if (SUCCEEDED(hr)) linked = TRUE;
          else load_rollback(load, mark);
        }
        if (made) IMFTopologyNode_Release(made);
        IMFTransform_Release(transform);
        if (!linked) IMFActivate_ShutdownObject(activates[i]);
      }
      IMFActivate_Release(activates[i]);
    }
    CoTaskMemFree(activates);
  }
  return linked ? S_OK : none;
}
/* Links an output stream to an input stream: finds a media type of the one that the other takes, with whatever of `allowed` (MF_CONNECT_DIRECT,
 * MF_CONNECT_ALLOW_CONVERTER, MF_CONNECT_ALLOW_DECODER) it needs in between. */
static HRESULT load_resolve(Load *load, LoadNode *up, DWORD up_stream, LoadNode *down, DWORD down_stream, UINT32 allowed) {
  const BOOL converter = (allowed & MF_CONNECT_ALLOW_CONVERTER) != 0, decoder = (allowed & MF_CONNECT_ALLOW_DECODER) == MF_CONNECT_ALLOW_DECODER;
  const BOOL each_type_alone = up->type == MF_TOPOLOGY_SOURCESTREAM_NODE && (up->method & MF_CONNECT_RESOLVE_INDEPENDENT_OUTPUTTYPES);
  const BOOL ways[3] = {TRUE, converter, decoder};
  TypeList types;
  HRESULT hr, direct = S_OK;
  BOOL linked = FALSE;
  if (FAILED(hr = load_up_types(load, up, up_stream, &types))) return hr;
  /* (the two orders: every type one way before the next way, or every way for one type before the next type) */
  const DWORD outer = each_type_alone ? types.count : 3, inner = each_type_alone ? 3 : types.count;
  for (DWORD a = 0; a < outer && !linked; ++a) {
    for (DWORD b = 0; b < inner && !linked; ++b) {
      const DWORD way = each_type_alone ? b : a;
      IMFMediaType *type = types.items[each_type_alone ? a : b];
      if (!ways[way]) continue;
      if (way == 0) {
        hr = load_connect_direct(load, up, up_stream, down, down_stream, type);
        if (FAILED(hr) && SUCCEEDED(direct)) direct = hr;
      } else {
        hr = load_insert_transform(load, up, up_stream, down, down_stream, type, way == 2);
      }
      linked = SUCCEEDED(hr);
    }
  }
  types_free(&types);
  if (linked) return S_OK;
  return decoder ? MF_E_TOPO_CODEC_NOT_FOUND : converter ? MF_E_TRANSFORM_NOT_POSSIBLE_FOR_CURRENT_MEDIATYPE_COMBINATION : FAILED(direct) ? direct : MF_E_INVALIDMEDIATYPE;
}
/* Links an output of a node to what the partial topology says it leads into. An optional transform node there is linked in if both of its sides can be;
 * otherwise it is left out and the output goes to what was behind it. */
static HRESULT load_resolve_into(Load *load, LoadNode *up, DWORD up_stream, LoadNode *down, DWORD down_stream) {
  HRESULT hr;
  DWORD behind_stream;
  LoadNode *behind;
  while (down->removed) {      /* (an optional node that was left out before: on to what is behind it) */
    if (!(down->method & MF_CONNECT_AS_OPTIONAL) || !(down = load_downstream(load, down, 0, &down_stream))) return MF_E_TOPO_UNSUPPORTED;
  }
  if (!(down->method & MF_CONNECT_AS_OPTIONAL) || !(behind = load_downstream(load, down, 0, &behind_stream))) {
    if (SUCCEEDED(hr = load_resolve(load, up, up_stream, down, down_stream, down->method)) && down->pending) --down->pending;
    return hr;
  }
  const DWORD mark = load->count;
  if (SUCCEEDED(hr = load_resolve(load, up, up_stream, down, down_stream, down->method))) {
    if (down->pending) --down->pending;
    if (SUCCEEDED(hr = load_resolve_into(load, down, 0, behind, behind_stream))) {
      down->first_output_done = TRUE;
      return S_OK;
    }
  }
  load_rollback(load, mark);
  down->removed = TRUE;
  IMFTopology_RemoveNode(load->output, down->out);
  load->status |= MF_OPTIONAL_NODE_REJECTED_MEDIA_TYPE;
  return load_resolve_into(load, up, up_stream, behind, behind_stream);
}
/* Leaves a node and everything downstream of it out of the full topology. */
static void load_remove_branch(Load *load, LoadNode *node, int depth) {
  DWORD outputs = 0, input;
  if (node->removed || depth > 64) return;
  node->removed = TRUE;
  IMFTopology_RemoveNode(load->output, node->out);
  IMFTopologyNode_GetOutputCount(node->in, &outputs);
  for (DWORD i = 0; i < outputs; ++i) {
    LoadNode *down = load_downstream(load, node, i, &input);
    if (down) load_remove_branch(load, down, depth + 1);
  }
}
/* Says on the partial topology's node what could not be linked: the error and the media type of the output. */
static void load_note_failure(Load *load, LoadNode *up, DWORD stream, HRESULT error) {
  TypeList types;
  GUID guid;
  IMFTopologyNode_SetUINT32(up->in, &MF_TOPONODE_ERRORCODE, (UINT32)error);
  if (FAILED(load_up_types(load, up, stream, &types))) return;
  if (SUCCEEDED(IMFMediaType_GetGUID(types.items[0], &MF_MT_MAJOR_TYPE, &guid))) IMFTopologyNode_SetGUID(up->in, &MF_TOPONODE_ERROR_MAJORTYPE, &guid);
  if (SUCCEEDED(IMFMediaType_GetGUID(types.items[0], &MF_MT_SUBTYPE, &guid))) IMFTopologyNode_SetGUID(up->in, &MF_TOPONODE_ERROR_SUBTYPE, &guid);
  types_free(&types);
}

/* ---- The nodes of the partial topology ---- */

/* A transform node of the full topology gets its transform: the one it has, the one its activation object makes, or the one of its class. */
static HRESULT load_bind_transform(Load *load, LoadNode *node) {
  IMFTransform *transform = NULL;
  IMFActivate *activate;
  IMFTopologyNode *previous;
  CLSID clsid, other;
  TOPOID id;
  HRESULT hr;
  if (SUCCEEDED(node_object(node->out, &IID_IMFTransform, (void **)&transform))) {
    IMFTransform_Release(transform);
    return S_OK;
  }
  if (SUCCEEDED(node_object(node->out, &IID_IMFActivate, (void **)&activate))) {
    hr = IMFActivate_ActivateObject(activate, &IID_IMFTransform, (void **)&transform);
    IMFActivate_Release(activate);
  } else if (FAILED(IMFTopologyNode_GetGUID(node->out, &MF_TOPONODE_TRANSFORM_OBJECTID, &clsid))) {
    return MF_E_TOPO_UNSUPPORTED;
  } else {
    if (load->current && SUCCEEDED(IMFTopologyNode_GetTopoNodeID(node->out, &id)) && SUCCEEDED(IMFTopology_GetNodeByID(load->current, id, &previous))) {
      if (SUCCEEDED(IMFTopologyNode_GetGUID(previous, &MF_TOPONODE_TRANSFORM_OBJECTID, &other)) && guid_equal(&other, &clsid))
        node_object(previous, &IID_IMFTransform, (void **)&transform);
      IMFTopologyNode_Release(previous);
    }
    hr = transform ? S_OK : CoCreateInstance(&clsid, NULL, CLSCTX_INPROC_SERVER, &IID_IMFTransform, (void **)&transform);
  }
  if (SUCCEEDED(hr) && !transform) hr = E_UNEXPECTED;
  if (FAILED(hr)) return hr;
  hr = IMFTopologyNode_SetObject(node->out, (IUnknown *)transform);
  IMFTransform_Release(transform);
  return hr;
}
/* Makes the node of the full topology for a node of the partial one, after checking that the node has what its kind needs. */
static HRESULT load_take_node(Load *load, IMFTopologyNode *in) {
  IUnknown *object;
  LoadNode *node;
  HRESULT hr;
  if (!(node = mf_calloc(sizeof *node))) return E_OUTOFMEMORY;
  node->in = in;
  if (FAILED(hr = IMFTopologyNode_GetNodeType(in, &node->type)) || FAILED(hr = MFCreateTopologyNode(node->type, &node->out)) ||
      FAILED(hr = IMFTopologyNode_CloneFrom(node->out, in))) {
    load_node_free(node);
    return hr;
  }
  if (FAILED(IMFTopologyNode_GetUINT32(in, &MF_TOPONODE_CONNECT_METHOD, &node->method)))
    node->method = node->type == MF_TOPOLOGY_SOURCESTREAM_NODE ? MF_CONNECT_DIRECT : MF_CONNECT_ALLOW_DECODER;
  switch (node->type) {
    case MF_TOPOLOGY_OUTPUT_NODE:
      if (SUCCEEDED(node_object(in, &IID_IMFStreamSink, (void **)&object))) IUnknown_Release(object);
      else if (SUCCEEDED(node_object(in, &IID_IMFActivate, (void **)&object))) {
        IUnknown_Release(object);
        hr = MF_E_TOPO_SINK_ACTIVATES_UNSUPPORTED;
      } else {
        hr = MF_E_TOPO_UNSUPPORTED;
      }
      break;
    case MF_TOPOLOGY_SOURCESTREAM_NODE:
      hr = IMFTopologyNode_GetItem(in, &MF_TOPONODE_STREAM_DESCRIPTOR, NULL);
      break;
    case MF_TOPOLOGY_TRANSFORM_NODE:
      hr = load_bind_transform(load, node);
      break;
    default:
      break;
  }
  if ((node->method & MF_CONNECT_AS_OPTIONAL) && node->type != MF_TOPOLOGY_TRANSFORM_NODE && SUCCEEDED(hr)) hr = MF_E_TOPO_INVALID_OPTIONAL_NODE;
  if (SUCCEEDED(hr)) hr = IMFTopology_AddNode(load->output, node->out);
  if (SUCCEEDED(hr)) hr = load_add(load, node);
  if (FAILED(hr)) load_node_free(node);
  return hr;
}
/* Counts the links of a node and checks them: every link stays inside the topology, a source leads somewhere, a sink is led into, an optional node has
 * the one way in and the one way out it can be taken out of. */
static HRESULT load_check_links(Load *load, LoadNode *node) {
  DWORD inputs = 0, outputs = 0, linked_outputs = 0, stream;
  IMFTopologyNode *other;
  IMFTopologyNode_GetInputCount(node->in, &inputs);
  IMFTopologyNode_GetOutputCount(node->in, &outputs);
  for (DWORD i = 0; i < inputs; ++i) {
    if (FAILED(IMFTopologyNode_GetInput(node->in, i, &other, &stream))) continue;
    const BOOL inside = load_find(load, other) != NULL;
    IMFTopologyNode_Release(other);
    if (!inside) return MF_E_TOPO_UNSUPPORTED;
    ++node->pending;
  }
  for (DWORD i = 0; i < outputs; ++i) {
    if (FAILED(IMFTopologyNode_GetOutput(node->in, i, &other, &stream))) continue;
    const BOOL inside = load_find(load, other) != NULL;
    IMFTopologyNode_Release(other);
    if (!inside) return MF_E_TOPO_UNSUPPORTED;
    ++linked_outputs;
  }
  if (node->type == MF_TOPOLOGY_SOURCESTREAM_NODE && !linked_outputs) return MF_E_TOPO_UNSUPPORTED;
  if (node->type == MF_TOPOLOGY_OUTPUT_NODE && !node->pending) return MF_E_TOPO_UNSUPPORTED;
  if ((node->method & MF_CONNECT_AS_OPTIONAL) && (node->pending != 1 || linked_outputs != 1 || !load_downstream(load, node, 0, &stream)))
    return MF_E_TOPO_INVALID_OPTIONAL_NODE;
  return S_OK;
}

typedef struct Loader {
  IMFTopoLoader iface;
  LONG ref;
} Loader;
static HRESULT WINAPI loader_QueryInterface(IMFTopoLoader *iface, REFIID riid, void **out) {
  if (!out) return E_POINTER;
  if (guid_equal(riid, &IID_IMFTopoLoader) || guid_equal(riid, &IID_IUnknown)) {
    *out = iface;
    IMFTopoLoader_AddRef(iface);
    return S_OK;
  }
  *out = NULL;
  return E_NOINTERFACE;
}
static ULONG WINAPI loader_AddRef(IMFTopoLoader *iface) { return (ULONG)InterlockedIncrement(&((Loader *)iface)->ref); }
static ULONG WINAPI loader_Release(IMFTopoLoader *iface) {
  const LONG ref = InterlockedDecrement(&((Loader *)iface)->ref);
  if (!ref) mf_free(iface);
  return (ULONG)ref;
}
static HRESULT WINAPI loader_Load(IMFTopoLoader *iface, IMFTopology *input, IMFTopology **output, IMFTopology *current) {
  Load load = {0};
  IMFTopologyNode **nodes = NULL;
  DWORD count = 0, sources = 0;
  UINT32 value;
  TOPOID id;
  HRESULT hr;
  if (!output) return E_POINTER;
  *output = NULL;
  if (!input) return E_POINTER;
  if (FAILED(hr = topology_snapshot(input, &nodes, &count))) return hr;
  if (!count) return MF_E_TOPO_UNSUPPORTED;
  load.current = current;
  load.enumerate_source_types = SUCCEEDED(IMFTopology_GetUINT32(input, &MF_TOPOLOGY_ENUMERATE_SOURCE_TYPES, &value)) && value;
  if (FAILED(IMFTopology_GetUINT32(input, &MF_TOPOLOGY_HARDWARE_MODE, &load.hardware_mode))) load.hardware_mode = kHardwareSoftwareOnly;
  if (FAILED(IMFTopology_GetUINT32(input, &MF_TOPOLOGY_DXVA_MODE, &load.dxva_mode))) load.dxva_mode = kDxvaDefault;
  if (SUCCEEDED(hr = MFCreateTopology(&load.output)) && SUCCEEDED(hr = IMFTopology_CopyAllItems(input, (IMFAttributes *)load.output)) &&
      SUCCEEDED(hr = IMFTopology_GetTopologyID(input, &id)))
    topology_of(load.output)->id = id;
  for (DWORD i = 0; i < count && SUCCEEDED(hr); ++i) hr = load_take_node(&load, nodes[i]);
  for (DWORD i = 0; i < count && SUCCEEDED(hr); ++i) {
    hr = load_check_links(&load, load.nodes[i]);
    sources += load.nodes[i]->type == MF_TOPOLOGY_SOURCESTREAM_NODE;
  }
  if (SUCCEEDED(hr) && !sources) hr = MF_E_TOPO_UNSUPPORTED;
  /* From the sources on: a node's outputs are linked once all of its inputs have their types. */
  while (SUCCEEDED(hr)) {
    LoadNode *node = NULL;
    DWORD outputs = 0, input_stream;
    for (DWORD i = 0; i < count && !node; ++i)
      if (!load.nodes[i]->done && !load.nodes[i]->removed && !load.nodes[i]->pending) node = load.nodes[i];
    if (!node) break;
    node->done = TRUE;
    IMFTopologyNode_GetOutputCount(node->in, &outputs);
    for (DWORD o = node->first_output_done ? 1 : 0; o < outputs && SUCCEEDED(hr); ++o) {
      LoadNode *down = load_downstream(&load, node, o, &input_stream);
      if (!down || (down->removed && !(down->method & MF_CONNECT_AS_OPTIONAL))) continue;
      if (SUCCEEDED(hr = load_resolve_into(&load, node, o, down, input_stream))) continue;
      if (down->method & MF_CONNECT_AS_OPTIONAL_BRANCH) {
        load_remove_branch(&load, down, 0);
        hr = S_OK;
      } else {
        load_note_failure(&load, node, o, hr);
      }
    }
  }
  /* What is left has an input that waits for one of its own outputs. */
  for (DWORD i = 0; i < count && SUCCEEDED(hr); ++i)
    if (!load.nodes[i]->done && !load.nodes[i]->removed) hr = MF_E_TOPO_LOOPS_IN_TOPOLOGY;
  if (SUCCEEDED(hr)) hr = IMFTopology_SetUINT32(load.output, &MF_TOPOLOGY_RESOLUTION_STATUS, load.status);
  for (DWORD i = 0; i < load.count; ++i) load_node_free(load.nodes[i]);
  mf_free(load.nodes);
  snapshot_free(nodes, count);
  if (SUCCEEDED(hr)) *output = load.output;
  else if (load.output) IMFTopology_Release(load.output);
  return hr;
}
static const IMFTopoLoaderVtbl loader_vtbl = {loader_QueryInterface, loader_AddRef, loader_Release, loader_Load};
EXPORT HRESULT WINAPI MFCreateTopoLoader(IMFTopoLoader **loader) {
  if (!loader) return E_POINTER;
  *loader = NULL;
  Loader *me = mf_calloc(sizeof *me);
  if (!me) return E_OUTOFMEMORY;
  me->iface.lpVtbl = (IMFTopoLoaderVtbl *)&loader_vtbl;
  me->ref = 1;
  *loader = &me->iface;
  return S_OK;
}
