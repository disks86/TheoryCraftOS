/* The Vulkan driver, part 5: command buffers. vkCmd* record into a list; vkQueueSubmit runs the list: the draws and dispatches become the kernel's command stream (CommandStream.hpp), the
 * copies and clears that the CPU can do are done in order with it. What the GPU writes into storage buffers is copied back into their memory when the stream has run (buf_readback), so
 * the memory always holds what the commands before have left there: a dispatch is run on its own for that. */

enum {
  C_BEGIN_PASS = 1, C_NEXT_SUBPASS, C_END_PASS, C_BIND_PIPE, C_BIND_VB, C_BIND_IB, C_BIND_SETS, C_PUSH, C_VIEWPORT, C_SCISSOR, C_DRAW, C_DRAW_INDEXED, C_COPY_BUF, C_COPY_BUF2IMG,
  C_COPY_IMG2BUF, C_COPY_IMG, C_BLIT, C_CLEAR_COLOR, C_CLEAR_DS, C_CLEAR_ATT, C_FILL, C_UPDATE, C_EXEC, C_RESOLVE, C_DISPATCH, C_DISPATCH_INDIRECT, C_TIMESTAMP, C_RESET_QUERIES,
  C_COPY_QUERIES, C_SET_LINE_WIDTH, C_SET_DEPTH_BIAS, C_SET_BLEND_CONSTANTS, C_SET_DEPTH_BOUNDS, C_SET_STENCIL, C_SET_EVENT, C_RESET_EVENT, C_WAIT_EVENTS, C_DRAW_INDIRECT,
  C_DRAW_INDEXED_INDIRECT, C_DRAW_INDIRECT_COUNT, C_DRAW_INDEXED_INDIRECT_COUNT, C_BEGIN_QUERY, C_END_QUERY
};
/* The bind points: graphics and compute have pipelines and descriptor sets of their own. */
enum { BP_GRAPHICS = 0, BP_COMPUTE = 1 };

typedef struct Cmd {
  uint32_t op, n;
  uint64_t a, b, c, d, e;
  void *p;
} Cmd;

typedef struct CmdBuf {
  Hdr h;
  Device *dev;
  Cmd *cmds;
  uint32_t n, cap;
  bool failed;
  VkResult error;
  struct CmdPool *pool;
} CmdBuf;

typedef struct CmdPool {
  Device *dev;
  CmdBuf **bufs;
  uint32_t n, cap;
} CmdPool;

static void cmdbuf_reset(CmdBuf *cb) {
  for (uint32_t i = 0; i < cb->n; ++i) vk_free(cb->cmds[i].p);
  cb->n = 0;
  cb->failed = false;
  cb->error = VK_SUCCESS;
}

static Cmd *record(VkCommandBuffer buffer, uint32_t op) {
  CmdBuf *cb = (CmdBuf *)buffer;
  Cmd c;
  memset(&c, 0, sizeof c);
  c.op = op;
  if (!LIST_PUSH(cb->cmds, cb->n, cb->cap, c)) {
    cb->failed = true;
    static Cmd dummy;
    return &dummy;
  }
  return &cb->cmds[cb->n - 1];
}
/* A copy of an array for the command to read at submit time. */
static void *keep(VkCommandBuffer buffer, const void *src, size_t bytes) {
  void *p = vk_alloc(bytes ? bytes : 1);
  if (!p) {
    ((CmdBuf *)buffer)->failed = true;
    return NULL;
  }
  if (src) memcpy(p, src, bytes);
  return p;
}

VKAPI VkResult VKAPI_CALL vkCreateCommandPool(VkDevice device, const VkCommandPoolCreateInfo *ci, const VkAllocationCallbacks *alloc, VkCommandPool *out) {
  (void)ci, (void)alloc;
  CmdPool *p = vk_alloc(sizeof(CmdPool));
  if (!p) return VK_ERROR_OUT_OF_HOST_MEMORY;
  p->dev = (Device *)device;
  *out = (VkCommandPool)p;
  return VK_SUCCESS;
}
static void free_cmdbuf(CmdBuf *cb) {
  cmdbuf_reset(cb);
  vk_free(cb->cmds);
  vk_free(cb);
}
VKAPI void VKAPI_CALL vkDestroyCommandPool(VkDevice device, VkCommandPool pool, const VkAllocationCallbacks *alloc) {
  CmdPool *p = (CmdPool *)pool;
  (void)device, (void)alloc;
  if (!p) return;
  for (uint32_t i = 0; i < p->n; ++i) free_cmdbuf(p->bufs[i]);
  vk_free(p->bufs);
  vk_free(p);
}
VKAPI VkResult VKAPI_CALL vkResetCommandPool(VkDevice device, VkCommandPool pool, VkCommandPoolResetFlags flags) {
  CmdPool *p = (CmdPool *)pool;
  (void)device, (void)flags;
  for (uint32_t i = 0; i < p->n; ++i) cmdbuf_reset(p->bufs[i]);
  return VK_SUCCESS;
}
VKAPI void VKAPI_CALL vkTrimCommandPool(VkDevice device, VkCommandPool pool, VkCommandPoolTrimFlags flags) {
  (void)device, (void)pool, (void)flags;
}
VKAPI VkResult VKAPI_CALL vkAllocateCommandBuffers(VkDevice device, const VkCommandBufferAllocateInfo *ai, VkCommandBuffer *out) {
  CmdPool *p = (CmdPool *)ai->commandPool;
  for (uint32_t i = 0; i < ai->commandBufferCount; ++i) {
    CmdBuf *cb = vk_alloc(sizeof(CmdBuf));
    if (!cb || !LIST_PUSH(p->bufs, p->n, p->cap, cb)) {
      vk_free(cb);
      for (uint32_t k = 0; k < i; ++k) out[k] = NULL;
      return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    cb->h.magic = MAGIC_CMD;
    cb->h.dispatch = ICD_LOADER_MAGIC;
    cb->dev = (Device *)device;
    cb->pool = p;
    out[i] = (VkCommandBuffer)cb;
  }
  return VK_SUCCESS;
}
VKAPI void VKAPI_CALL vkFreeCommandBuffers(VkDevice device, VkCommandPool pool, uint32_t count, const VkCommandBuffer *bufs) {
  CmdPool *p = (CmdPool *)pool;
  (void)device;
  for (uint32_t i = 0; i < count; ++i)
    for (uint32_t k = 0; k < p->n; ++k)
      if (p->bufs[k] == (CmdBuf *)bufs[i]) {
        free_cmdbuf(p->bufs[k]);
        p->bufs[k] = p->bufs[--p->n];
        break;
      }
}
VKAPI VkResult VKAPI_CALL vkBeginCommandBuffer(VkCommandBuffer buffer, const VkCommandBufferBeginInfo *bi) {
  (void)bi;
  cmdbuf_reset((CmdBuf *)buffer);
  return VK_SUCCESS;
}
VKAPI VkResult VKAPI_CALL vkEndCommandBuffer(VkCommandBuffer buffer) {
  CmdBuf *cb = (CmdBuf *)buffer;
  if (cb->failed) return VK_ERROR_OUT_OF_HOST_MEMORY;
  return cb->error;
}
VKAPI VkResult VKAPI_CALL vkResetCommandBuffer(VkCommandBuffer buffer, VkCommandBufferResetFlags flags) {
  (void)flags;
  cmdbuf_reset((CmdBuf *)buffer);
  return VK_SUCCESS;
}

/* ---- recording ------------------------------------------------------------------------------------------------------------------------------------------------------------- */
VKAPI void VKAPI_CALL vkCmdBeginRenderPass(VkCommandBuffer b, const VkRenderPassBeginInfo *bi, VkSubpassContents contents) {
  (void)contents;
  Cmd *c = record(b, C_BEGIN_PASS);
  c->a = (uint64_t)(uintptr_t)bi->renderPass, c->b = (uint64_t)(uintptr_t)bi->framebuffer;
  c->c = ((uint64_t)(uint32_t)bi->renderArea.offset.x & 0xFFFFFFFFull) | ((uint64_t)(uint32_t)bi->renderArea.offset.y << 32);
  c->d = (uint64_t)bi->renderArea.extent.width | ((uint64_t)bi->renderArea.extent.height << 32);
  c->n = bi->clearValueCount;
  c->p = keep(b, bi->pClearValues, sizeof(VkClearValue) * bi->clearValueCount);
}
VKAPI void VKAPI_CALL vkCmdNextSubpass(VkCommandBuffer b, VkSubpassContents contents) {
  (void)contents;
  record(b, C_NEXT_SUBPASS);
}
VKAPI void VKAPI_CALL vkCmdEndRenderPass(VkCommandBuffer b) { record(b, C_END_PASS); }
VKAPI void VKAPI_CALL vkCmdBindPipeline(VkCommandBuffer b, VkPipelineBindPoint point, VkPipeline pipeline) {
  if (point != VK_PIPELINE_BIND_POINT_GRAPHICS && point != VK_PIPELINE_BIND_POINT_COMPUTE) return;
  Cmd *c = record(b, C_BIND_PIPE);
  c->a = (uint64_t)(uintptr_t)pipeline, c->d = point == VK_PIPELINE_BIND_POINT_COMPUTE ? BP_COMPUTE : BP_GRAPHICS;
}
VKAPI void VKAPI_CALL vkCmdBindVertexBuffers(VkCommandBuffer b, uint32_t first, uint32_t count, const VkBuffer *bufs, const VkDeviceSize *offsets) {
  for (uint32_t i = 0; i < count; ++i) {
    Cmd *c = record(b, C_BIND_VB);
    c->a = first + i, c->b = (uint64_t)(uintptr_t)bufs[i], c->c = offsets[i];
  }
}
VKAPI void VKAPI_CALL vkCmdBindIndexBuffer(VkCommandBuffer b, VkBuffer buffer, VkDeviceSize offset, VkIndexType type) {
  Cmd *c = record(b, C_BIND_IB);
  c->a = (uint64_t)(uintptr_t)buffer, c->b = offset, c->c = type;
}
VKAPI void VKAPI_CALL vkCmdBindDescriptorSets(VkCommandBuffer b, VkPipelineBindPoint point, VkPipelineLayout layout, uint32_t first, uint32_t count, const VkDescriptorSet *sets, uint32_t ndyn,
                                              const uint32_t *dyn) {
  (void)layout;
  if (point != VK_PIPELINE_BIND_POINT_GRAPHICS && point != VK_PIPELINE_BIND_POINT_COMPUTE) return;
  Cmd *c = record(b, C_BIND_SETS);
  c->a = first, c->n = count, c->b = ndyn, c->d = point == VK_PIPELINE_BIND_POINT_COMPUTE ? BP_COMPUTE : BP_GRAPHICS;
  c->p = keep(b, NULL, sizeof(void *) * count + sizeof(uint32_t) * ndyn);
  if (!c->p) return;
  if (count) memcpy(c->p, sets, sizeof(void *) * count);
  if (ndyn) memcpy((uint8_t *)c->p + sizeof(void *) * count, dyn, sizeof(uint32_t) * ndyn);
}
VKAPI void VKAPI_CALL vkCmdPushConstants(VkCommandBuffer b, VkPipelineLayout layout, VkShaderStageFlags stages, uint32_t offset, uint32_t size, const void *values) {
  (void)layout, (void)stages;
  Cmd *c = record(b, C_PUSH);
  c->a = offset, c->n = size;
  c->p = keep(b, values, size);
}
VKAPI void VKAPI_CALL vkCmdSetViewport(VkCommandBuffer b, uint32_t first, uint32_t count, const VkViewport *v) {
  CmdBuf *cb = (CmdBuf *)b;
  if (count == 0) return;
  if (first >= 16 || count > 16 - first || (count > 1 && !(cb->dev->pd->caps.features2 & FEAT2_VIEWPORTS))) {
    if (!cb->error) cb->error = VK_ERROR_FEATURE_NOT_PRESENT;
    return;
  }
  Cmd *c = record(b, C_VIEWPORT);
  c->a = first, c->n = count;
  c->p = keep(b, v, sizeof(VkViewport) * count);
}
VKAPI void VKAPI_CALL vkCmdSetScissor(VkCommandBuffer b, uint32_t first, uint32_t count, const VkRect2D *r) {
  CmdBuf *cb = (CmdBuf *)b;
  if (count == 0) return;
  if (first >= 16 || count > 16 - first || (count > 1 && !(cb->dev->pd->caps.features2 & FEAT2_VIEWPORTS))) {
    if (!cb->error) cb->error = VK_ERROR_FEATURE_NOT_PRESENT;
    return;
  }
  Cmd *c = record(b, C_SCISSOR);
  c->a = first, c->n = count;
  c->p = keep(b, r, sizeof(VkRect2D) * count);
}
VKAPI void VKAPI_CALL vkCmdSetLineWidth(VkCommandBuffer b, float w) {
  Cmd *c = record(b, C_SET_LINE_WIDTH);
  c->a = fbits(w);
}
VKAPI void VKAPI_CALL vkCmdSetDepthBias(VkCommandBuffer b, float a, float c, float d) {
  Cmd *cmd = record(b, C_SET_DEPTH_BIAS);
  cmd->a = fbits(a), cmd->b = fbits(c), cmd->c = fbits(d);
}
VKAPI void VKAPI_CALL vkCmdSetBlendConstants(VkCommandBuffer b, const float c[4]) {
  Cmd *cmd = record(b, C_SET_BLEND_CONSTANTS);
  cmd->p = keep(b, c, sizeof(float) * 4);
}
VKAPI void VKAPI_CALL vkCmdSetDepthBounds(VkCommandBuffer b, float lo, float hi) {
  Cmd *cmd = record(b, C_SET_DEPTH_BOUNDS);
  cmd->a = fbits(lo), cmd->b = fbits(hi);
}
VKAPI void VKAPI_CALL vkCmdSetStencilCompareMask(VkCommandBuffer b, VkStencilFaceFlags f, uint32_t m) {
  Cmd *cmd = record(b, C_SET_STENCIL);
  cmd->a = f, cmd->b = m, cmd->c = 0;
}
VKAPI void VKAPI_CALL vkCmdSetStencilWriteMask(VkCommandBuffer b, VkStencilFaceFlags f, uint32_t m) {
  Cmd *cmd = record(b, C_SET_STENCIL);
  cmd->a = f, cmd->b = m, cmd->c = 1;
}
VKAPI void VKAPI_CALL vkCmdSetStencilReference(VkCommandBuffer b, VkStencilFaceFlags f, uint32_t m) {
  Cmd *cmd = record(b, C_SET_STENCIL);
  cmd->a = f, cmd->b = m, cmd->c = 2;
}
VKAPI void VKAPI_CALL vkCmdDraw(VkCommandBuffer b, uint32_t vertices, uint32_t instances, uint32_t first_vertex, uint32_t first_instance) {
  Cmd *c = record(b, C_DRAW);
  c->a = vertices, c->b = instances, c->c = first_vertex, c->d = first_instance;
}
VKAPI void VKAPI_CALL vkCmdDrawIndexed(VkCommandBuffer b, uint32_t indices, uint32_t instances, uint32_t first_index, int32_t vertex_offset, uint32_t first_instance) {
  Cmd *c = record(b, C_DRAW_INDEXED);
  c->a = indices, c->b = instances, c->c = first_index, c->d = (uint64_t)(uint32_t)vertex_offset, c->e = first_instance;
}
VKAPI void VKAPI_CALL vkCmdDrawIndirect(VkCommandBuffer b, VkBuffer buffer, VkDeviceSize offset, uint32_t count, uint32_t stride) {
  if (!buffer || count == 0 || stride < sizeof(VkDrawIndirectCommand)) return;
  Cmd *c = record(b, C_DRAW_INDIRECT);
  c->a = (uint64_t)(uintptr_t)buffer, c->b = offset, c->c = count, c->d = stride;
}
VKAPI void VKAPI_CALL vkCmdDrawIndexedIndirect(VkCommandBuffer b, VkBuffer buffer, VkDeviceSize offset, uint32_t count, uint32_t stride) {
  if (!buffer || count == 0 || stride < sizeof(VkDrawIndexedIndirectCommand)) return;
  Cmd *c = record(b, C_DRAW_INDEXED_INDIRECT);
  c->a = (uint64_t)(uintptr_t)buffer, c->b = offset, c->c = count, c->d = stride;
}
VKAPI void VKAPI_CALL vkCmdDrawIndirectCount(VkCommandBuffer b, VkBuffer buffer, VkDeviceSize offset, VkBuffer countBuffer, VkDeviceSize countBufferOffset, uint32_t maxDrawCount,
                                             uint32_t stride) {
  if (!buffer || !countBuffer || maxDrawCount == 0 || stride < sizeof(VkDrawIndirectCommand)) return;
  Cmd *c = record(b, C_DRAW_INDIRECT_COUNT);
  c->a = (uint64_t)(uintptr_t)buffer, c->b = offset, c->c = (uint64_t)(uintptr_t)countBuffer;
  c->d = countBufferOffset, c->e = maxDrawCount, c->n = stride;
}
VKAPI void VKAPI_CALL vkCmdDrawIndexedIndirectCount(VkCommandBuffer b, VkBuffer buffer, VkDeviceSize offset, VkBuffer countBuffer, VkDeviceSize countBufferOffset,
                                                    uint32_t maxDrawCount, uint32_t stride) {
  if (!buffer || !countBuffer || maxDrawCount == 0 || stride < sizeof(VkDrawIndexedIndirectCommand)) return;
  Cmd *c = record(b, C_DRAW_INDEXED_INDIRECT_COUNT);
  c->a = (uint64_t)(uintptr_t)buffer, c->b = offset, c->c = (uint64_t)(uintptr_t)countBuffer;
  c->d = countBufferOffset, c->e = maxDrawCount, c->n = stride;
}
VKAPI void VKAPI_CALL vkCmdDispatch(VkCommandBuffer b, uint32_t x, uint32_t y, uint32_t z) {
  Cmd *c = record(b, C_DISPATCH);
  c->a = x, c->b = y, c->c = z;
}
VKAPI void VKAPI_CALL vkCmdDispatchIndirect(VkCommandBuffer b, VkBuffer buffer, VkDeviceSize offset) {
  Cmd *c = record(b, C_DISPATCH_INDIRECT);
  c->a = (uint64_t)(uintptr_t)buffer, c->b = offset;
}

VKAPI void VKAPI_CALL vkCmdCopyBuffer(VkCommandBuffer b, VkBuffer src, VkBuffer dst, uint32_t count, const VkBufferCopy *regions) {
  Cmd *c = record(b, C_COPY_BUF);
  c->a = (uint64_t)(uintptr_t)src, c->b = (uint64_t)(uintptr_t)dst, c->n = count;
  c->p = keep(b, regions, sizeof(VkBufferCopy) * count);
}
VKAPI void VKAPI_CALL vkCmdCopyBufferToImage(VkCommandBuffer b, VkBuffer src, VkImage dst, VkImageLayout layout, uint32_t count, const VkBufferImageCopy *regions) {
  (void)layout;
  Cmd *c = record(b, C_COPY_BUF2IMG);
  c->a = (uint64_t)(uintptr_t)src, c->b = (uint64_t)(uintptr_t)dst, c->n = count;
  c->p = keep(b, regions, sizeof(VkBufferImageCopy) * count);
}
VKAPI void VKAPI_CALL vkCmdCopyImageToBuffer(VkCommandBuffer b, VkImage src, VkImageLayout layout, VkBuffer dst, uint32_t count, const VkBufferImageCopy *regions) {
  (void)layout;
  Cmd *c = record(b, C_COPY_IMG2BUF);
  c->a = (uint64_t)(uintptr_t)src, c->b = (uint64_t)(uintptr_t)dst, c->n = count;
  c->p = keep(b, regions, sizeof(VkBufferImageCopy) * count);
}
VKAPI void VKAPI_CALL vkCmdCopyImage(VkCommandBuffer b, VkImage src, VkImageLayout sl, VkImage dst, VkImageLayout dl, uint32_t count, const VkImageCopy *regions) {
  (void)sl, (void)dl;
  Cmd *c = record(b, C_COPY_IMG);
  c->a = (uint64_t)(uintptr_t)src, c->b = (uint64_t)(uintptr_t)dst, c->n = count;
  c->p = keep(b, regions, sizeof(VkImageCopy) * count);
}
VKAPI void VKAPI_CALL vkCmdBlitImage(VkCommandBuffer b, VkImage src, VkImageLayout sl, VkImage dst, VkImageLayout dl, uint32_t count, const VkImageBlit *regions, VkFilter filter) {
  (void)sl, (void)dl;
  Cmd *c = record(b, C_BLIT);
  c->a = (uint64_t)(uintptr_t)src, c->b = (uint64_t)(uintptr_t)dst, c->n = count, c->d = (uint64_t)filter;
  c->p = keep(b, regions, sizeof(VkImageBlit) * count);
}
VKAPI void VKAPI_CALL vkCmdResolveImage(VkCommandBuffer b, VkImage src, VkImageLayout sl, VkImage dst, VkImageLayout dl, uint32_t count, const VkImageResolve *regions) {
  (void)sl, (void)dl;
  Cmd *c = record(b, C_RESOLVE);
  c->a = (uint64_t)(uintptr_t)src, c->b = (uint64_t)(uintptr_t)dst, c->n = count;
  c->p = keep(b, regions, sizeof(VkImageResolve) * count);
}
VKAPI void VKAPI_CALL vkCmdClearColorImage(VkCommandBuffer b, VkImage image, VkImageLayout layout, const VkClearColorValue *color, uint32_t count, const VkImageSubresourceRange *ranges) {
  (void)layout;
  Cmd *c = record(b, C_CLEAR_COLOR);
  c->a = (uint64_t)(uintptr_t)image, c->n = count;
  c->p = keep(b, NULL, sizeof(VkClearColorValue) + sizeof(VkImageSubresourceRange) * count);
  if (!c->p) return;
  memcpy(c->p, color, sizeof(VkClearColorValue));
  memcpy((uint8_t *)c->p + sizeof(VkClearColorValue), ranges, sizeof(VkImageSubresourceRange) * count);
}
VKAPI void VKAPI_CALL vkCmdClearDepthStencilImage(VkCommandBuffer b, VkImage image, VkImageLayout layout, const VkClearDepthStencilValue *value, uint32_t count, const VkImageSubresourceRange *ranges) {
  (void)layout;
  Cmd *c = record(b, C_CLEAR_DS);
  c->a = (uint64_t)(uintptr_t)image, c->n = count;
  c->p = keep(b, NULL, sizeof(VkClearDepthStencilValue) + sizeof(VkImageSubresourceRange) * count);
  if (!c->p) return;
  memcpy(c->p, value, sizeof(VkClearDepthStencilValue));
  memcpy((uint8_t *)c->p + sizeof(VkClearDepthStencilValue), ranges, sizeof(VkImageSubresourceRange) * count);
}
VKAPI void VKAPI_CALL vkCmdClearAttachments(VkCommandBuffer b, uint32_t count, const VkClearAttachment *atts, uint32_t nrects, const VkClearRect *rects) {
  Cmd *c = record(b, C_CLEAR_ATT);
  c->n = count, c->a = nrects;
  c->p = keep(b, NULL, sizeof(VkClearAttachment) * count + sizeof(VkClearRect) * nrects);
  if (!c->p) return;
  memcpy(c->p, atts, sizeof(VkClearAttachment) * count);
  memcpy((uint8_t *)c->p + sizeof(VkClearAttachment) * count, rects, sizeof(VkClearRect) * nrects);
}
VKAPI void VKAPI_CALL vkCmdFillBuffer(VkCommandBuffer b, VkBuffer dst, VkDeviceSize offset, VkDeviceSize size, uint32_t data) {
  Cmd *c = record(b, C_FILL);
  c->a = (uint64_t)(uintptr_t)dst, c->b = offset, c->c = size, c->d = data;
}
VKAPI void VKAPI_CALL vkCmdUpdateBuffer(VkCommandBuffer b, VkBuffer dst, VkDeviceSize offset, VkDeviceSize size, const void *data) {
  Cmd *c = record(b, C_UPDATE);
  c->a = (uint64_t)(uintptr_t)dst, c->b = offset, c->c = size;
  c->p = keep(b, data, (size_t)size);
}
VKAPI void VKAPI_CALL vkCmdExecuteCommands(VkCommandBuffer b, uint32_t count, const VkCommandBuffer *bufs) {
  for (uint32_t i = 0; i < count; ++i) record(b, C_EXEC)->a = (uint64_t)(uintptr_t)bufs[i];
}
VKAPI void VKAPI_CALL vkCmdPipelineBarrier(VkCommandBuffer b, VkPipelineStageFlags s, VkPipelineStageFlags d, VkDependencyFlags f, uint32_t nm, const VkMemoryBarrier *m, uint32_t nb,
                                           const VkBufferMemoryBarrier *bb, uint32_t ni, const VkImageMemoryBarrier *ib) {
  (void)b, (void)s, (void)d, (void)f, (void)nm, (void)m, (void)nb, (void)bb, (void)ni, (void)ib;   /* (every command has run before the next starts) */
}
VKAPI void VKAPI_CALL vkCmdSetEvent(VkCommandBuffer b, VkEvent e, VkPipelineStageFlags s) {
  (void)s;
  record(b, C_SET_EVENT)->a = (uint64_t)(uintptr_t)e;
}
VKAPI void VKAPI_CALL vkCmdResetEvent(VkCommandBuffer b, VkEvent e, VkPipelineStageFlags s) {
  (void)s;
  record(b, C_RESET_EVENT)->a = (uint64_t)(uintptr_t)e;
}
VKAPI void VKAPI_CALL vkCmdWaitEvents(VkCommandBuffer b, uint32_t n, const VkEvent *e, VkPipelineStageFlags s, VkPipelineStageFlags d, uint32_t nm, const VkMemoryBarrier *m, uint32_t nb,
                                      const VkBufferMemoryBarrier *bb, uint32_t ni, const VkImageMemoryBarrier *ib) {
  (void)s, (void)d, (void)nm, (void)m, (void)nb, (void)bb, (void)ni, (void)ib;
  Cmd *c = record(b, C_WAIT_EVENTS);
  c->n = n;
  c->p = keep(b, e, sizeof(VkEvent) * n);
}
VKAPI void VKAPI_CALL vkCmdBeginQuery(VkCommandBuffer b, VkQueryPool p, uint32_t q, VkQueryControlFlags f) {
  Cmd *c = record(b, C_BEGIN_QUERY);
  c->a = (uint64_t)(uintptr_t)p, c->b = q, c->n = f;
}
VKAPI void VKAPI_CALL vkCmdEndQuery(VkCommandBuffer b, VkQueryPool p, uint32_t q) {
  Cmd *c = record(b, C_END_QUERY);
  c->a = (uint64_t)(uintptr_t)p, c->b = q;
}
VKAPI void VKAPI_CALL vkCmdResetQueryPool(VkCommandBuffer b, VkQueryPool p, uint32_t f, uint32_t c) {
  Cmd *cmd = record(b, C_RESET_QUERIES);
  cmd->a = (uint64_t)(uintptr_t)p, cmd->b = f, cmd->c = c;
}
VKAPI void VKAPI_CALL vkCmdWriteTimestamp(VkCommandBuffer b, VkPipelineStageFlagBits s, VkQueryPool p, uint32_t q) {
  (void)s;
  Cmd *cmd = record(b, C_TIMESTAMP);
  cmd->a = (uint64_t)(uintptr_t)p, cmd->b = q;
}
VKAPI void VKAPI_CALL vkCmdCopyQueryPoolResults(VkCommandBuffer b, VkQueryPool p, uint32_t f, uint32_t c, VkBuffer d, VkDeviceSize o, VkDeviceSize s, VkQueryResultFlags fl) {
  Cmd *cmd = record(b, C_COPY_QUERIES);
  cmd->a = (uint64_t)(uintptr_t)p, cmd->b = f, cmd->c = c, cmd->d = o, cmd->e = s, cmd->n = fl;
  cmd->p = keep(b, &d, sizeof d);
}

/* ---- running a command buffer ---------------------------------------------------------------------------------------------------------------------------------------- */
/* A query begun in the command buffer being run and not ended yet: the kernel query kind (0 occlusion count, 11 pipeline statistics) and where its result goes in
 * the pool's kAllocQueryResult allocation. flush() ends it in the stream being run and begins it again in the next one with kQueryAccumulate. */
typedef struct ActiveQuery {
  QueryPool *pool;
  uint32_t query, kind, offset;
} ActiveQuery;
typedef struct Exec {
  Device *d;
  const Caps *caps;
  uint32_t bytes;                  /* of the stream so far */
  uint32_t nalloc;
  KMT_HANDLE temps[256];
  uint32_t ntemps;
  bool stream_open;            /* a pass is open in the stream */
  RenderPass *rp;
  Framebuffer *fb;
  uint32_t subpass;
  const VkClearValue *clears;
  uint32_t nclears;
  bool attachment_used[9];
  Pipe *pipe;
  DescSet *sets[8];
  uint32_t dyn[8][8];
  uint8_t push[256];
  Pipe *cpipe;                 /* the compute pipeline (the graphics one is `pipe`) */
  DescSet *csets[8];
  uint32_t cdyn[8][8];
  struct {                     /* storage buffers the stream writes: copied back into their memory once it has run */
    Buf *b;
    uint64_t off, size;
  } written[UAV_SLOTS * 4];
  uint32_t nwritten;
  struct {
    Buf *b;
    uint64_t off;
  } vb[8];
  Buf *ib;
  uint64_t ib_off;
  uint32_t ib_type;
  VkViewport vp[16];
  VkRect2D sc[16];
  bool vp_set[16], sc_set[16];
  uint32_t vp_high, sc_high;
  bool line_width_set;
  float line_width;
  bool depth_bias_set;
  float depth_bias_constant, depth_bias_clamp, depth_bias_slope;
  bool blend_constants_set;
  float blend_constants[4];
  bool depth_bounds_set;
  float depth_bounds_min, depth_bounds_max;
  bool depth_bounds_on;
  uint32_t stencil_compare_mask[2], stencil_write_mask[2], stencil_reference[2];
  bool stencil_compare_set[2], stencil_write_set[2], stencil_reference_set[2];
  KMT_HANDLE bound_pipe;
  bool dirty_pipe, dirty_state, dirty_vb, dirty_ib;
  uint32_t topology_sent;
  ActiveQuery *active_q;       /* the queries begun and not ended (ended across a flush, then begun again adding to their count) */
  uint32_t nactive_q, cap_active_q;
  uint32_t queries_in_stream;  /* (the kernel takes kMaxOcclusionQueries BeginQuery in a stream: the stream is flushed before the limit) */
  bool finishing;              /* (the last flush of the submission: open queries end there and are not begun again) */
  bool failed;
  VkResult error;
} Exec;

static uint32_t *stream_words(Exec *x, uint32_t n) {
  if (x->bytes + n * 4 > x->d->dma_bytes) return NULL;
  uint32_t *w = (uint32_t *)(x->d->dma + x->bytes);
  x->bytes += n * 4;
  return w;
}
/* One packet: the op and the payload words. */
static bool packet(Exec *x, uint32_t op, const uint32_t *payload, uint32_t n) {
  uint32_t *w = stream_words(x, n + 1);
  if (!w) return false;
  w[0] = op | ((n + 1) << 16);
  for (uint32_t i = 0; i < n; ++i) w[i + 1] = payload[i];
  return true;
}
enum { OP_BEGIN_PASS = 1, OP_END_PASS, OP_BIND_PIPELINE, OP_BIND_VB, OP_BIND_IB, OP_PUSH, OP_BIND_TEXTURE, OP_VIEWPORT, OP_SCISSOR, OP_DRAW, OP_DRAW_INDEXED, OP_COPY, OP_MIPMAPS, OP_TOPOLOGY,
       OP_DRAW_INSTANCED, OP_DRAW_INDEXED_INSTANCED, OP_BEGIN_QUERY, OP_END_QUERY, OP_BIND_UAV, OP_DISPATCH, OP_RESOLVE, OP_SET_DEPTH_BOUNDS = 56 };
#define NO_ALLOC 0xFFFFFFFFu

/* The index of an allocation in the stream's allocation list. */
static int alloc_index(Exec *x, KMT_HANDLE a) {
  for (uint32_t i = 0; i < x->nalloc; ++i)
    if (get32(x->d->alloc_list, i * 8) == a) return (int)i;
  if (x->nalloc >= x->d->alloc_entries) return -1;
  put32(x->d->alloc_list, x->nalloc * 8, a);
  put32(x->d->alloc_list, x->nalloc * 8 + 4, 0);
  return (int)x->nalloc++;
}

/* Runs the stream written so far. Queries still open end in it (their counts are written) and, unless this is the last flush of the submission, begin again in the fresh
 * stream adding to what they counted (kQueryAccumulate). */
static void flush(Exec *x) {
  if (x->bytes == 0) return;
  for (uint32_t i = 0; i < x->nactive_q; ++i) {
    ActiveQuery *q = &x->active_q[i];
    int idx = alloc_index(x, q->pool->alloc);
    if (idx < 0) continue;
    uint32_t w[2] = {(uint32_t)idx, q->offset};
    if (!packet(x, OP_END_QUERY, w, 2)) x->failed = true;
  }
  uint8_t args[128];
  memset(args, 0, sizeof args);
  put32(args, 0, x->d->ctx);
  put32(args, 4, 0);
  put32(args, 8, x->bytes);
  put32(args, 12, x->nalloc);
  KmtStatus st = kmt(TCOS_DXG_RENDER, args);
  if (!STATUS_OK(st)) {
    x->failed = true;
    trace_status("D3DKMTRender", (uint32_t)st);
  } else {
    for (uint32_t i = 0; i < x->nwritten; ++i) buf_readback(x->written[i].b, x->written[i].off, x->written[i].size);
    /* The stream has run (or been refused) when Render returns; a context that lost a submission says so in the device state (a lost device). */
    uint8_t state[16];
    memset(state, 0, sizeof state);
    put32(state, 0, x->d->dev);
    put32(state, 4, 3);   /* TdrReset */
    if (STATUS_OK(kmt(TCOS_DXG_GET_DEVICE_STATE, state)) && get32(state, 8)) {
      x->failed = true;
      trace("the adapter refused a command stream: the device is lost");
    }
  }
  x->bytes = 0;
  x->nalloc = 0;
  x->nwritten = 0;
  x->stream_open = false;
  x->dirty_pipe = x->dirty_state = x->dirty_vb = x->dirty_ib = true;
  x->topology_sent = 0xFFFFFFFFu;
  x->bound_pipe = 0;
  x->depth_bounds_on = false;
  x->queries_in_stream = 0;
  if (x->nactive_q && !x->finishing) {
    for (uint32_t i = 0; i < x->nactive_q; ++i) {
      ActiveQuery *q = &x->active_q[i];
      int idx = alloc_index(x, q->pool->alloc);
      if (idx < 0) {
        if (!x->error) x->error = VK_ERROR_FEATURE_NOT_PRESENT;
        continue;
      }
      uint32_t w[3] = {(uint32_t)idx, q->offset, q->kind | (1u << 16)};      /* kQueryAccumulate */
      if (!packet(x, OP_BEGIN_QUERY, w, 3)) {
        x->failed = true;
        continue;
      }
      ++x->queries_in_stream;
    }
  }
}

static bool ensure_room(Exec *x, uint32_t words) {
  /* (the margin leaves room for the EndQuery packets flush() writes for the open queries: 3 words each) */
  if (x->bytes + words * 4 + 256 + x->nactive_q * 12 <= x->d->dma_bytes && x->nalloc + 8 <= x->d->alloc_entries) return true;
  if (!x->stream_open) {
    flush(x);
    return true;
  }
  return false;
}

/* Starts the pass of the current subpass in the stream. */
static void begin_stream_pass(Exec *x) {
  const Subpass *sp = &x->rp->sub[x->subpass];
  uint32_t color[4] = {NO_ALLOC, NO_ALLOC, NO_ALLOC, NO_ALLOC};
  uint32_t flags = 0;
  float clear_color[4] = {0, 0, 0, 0}, clear_depth = 1.0f;
  uint32_t clear_stencil = 0;
  uint32_t depth = NO_ALLOC;
  for (uint32_t c = 0; c < sp->ncolor; ++c) {
    uint32_t att = sp->color[c];
    if (att >= x->fb->nview) continue;
    Img *img = x->fb->view[att]->img;
    int idx = alloc_index(x, img->alloc);
    color[c] = idx < 0 ? NO_ALLOC : (uint32_t)idx;
    img->gpu_written = true;
    if (x->rp->att[att].load == VK_ATTACHMENT_LOAD_OP_CLEAR && !x->attachment_used[att] && att < x->nclears) {
      flags |= 1;
      for (int k = 0; k < 4; ++k) clear_color[k] = x->clears[att].color.float32[k];
    }
    x->attachment_used[att] = true;
  }
  if (sp->depth != 0xFFFFFFFFu && sp->depth < x->fb->nview) {
    uint32_t att = sp->depth;
    Img *img = x->fb->view[att]->img;
    int idx = alloc_index(x, img->alloc);
    depth = idx < 0 ? NO_ALLOC : (uint32_t)idx;
    img->gpu_written = true;
    if (!x->attachment_used[att] && att < x->nclears) {
      if (x->rp->att[att].load == VK_ATTACHMENT_LOAD_OP_CLEAR) flags |= 2, clear_depth = x->clears[att].depthStencil.depth;
      if (x->rp->att[att].stencil_load == VK_ATTACHMENT_LOAD_OP_CLEAR) flags |= 4, clear_stencil = x->clears[att].depthStencil.stencil;
    }
    x->attachment_used[att] = true;
  }
  uint32_t nextra = 0;
  for (uint32_t c = 1; c < 4; ++c)
    if (color[c] != NO_ALLOC) nextra = c;
  uint32_t payload[12];
  payload[0] = color[0], payload[1] = depth, payload[2] = flags;
  for (int k = 0; k < 4; ++k) payload[3 + k] = fbits(clear_color[k]);
  payload[7] = fbits(clear_depth), payload[8] = clear_stencil;
  for (uint32_t c = 1; c <= nextra; ++c) payload[8 + c] = color[c];
  if (!packet(x, OP_BEGIN_PASS, payload, 9 + nextra)) x->failed = true;
  x->stream_open = true;
  x->dirty_pipe = x->dirty_state = x->dirty_vb = x->dirty_ib = true;
  x->topology_sent = 0xFFFFFFFFu;
}

static void end_stream_pass(Exec *x) {
  if (!x->stream_open) return;
  packet(x, OP_END_PASS, NULL, 0);
  x->stream_open = false;
}

/* After a subpass: the multisample resolve attachments. */
static void resolve_subpass(Exec *x) {
  const Subpass *sp = &x->rp->sub[x->subpass];
  if (!sp->nresolve) return;
  for (uint32_t c = 0; c < sp->ncolor && c < sp->nresolve; ++c) {
    uint32_t from = sp->color[c], to = sp->resolve[c];
    if (from >= x->fb->nview || to >= x->fb->nview) continue;
    int di = alloc_index(x, x->fb->view[to]->img->alloc), si = alloc_index(x, x->fb->view[from]->img->alloc);
    if (di < 0 || si < 0) continue;
    uint32_t payload[2] = {(uint32_t)di, (uint32_t)si};
    packet(x, OP_RESOLVE, payload, 2);
    x->fb->view[to]->img->gpu_written = true;
  }
}

/* The descriptor sets and dynamic offsets of the bind point a pipeline is used at. */
static DescSet **bound_sets(Exec *x, const Pipe *p) { return p->compute ? x->csets : x->sets; }
static uint32_t dynamic_offset(Exec *x, const Pipe *p, uint32_t set, const DescSet *s, uint32_t binding, uint32_t element) {
  uint32_t di = dynamic_index(s->layout, binding, element);
  return di < 8 ? (p->compute ? x->cdyn : x->dyn)[set][di] : 0;
}

/* The constant data of the pipeline's constant buffer slots, in the order the shaders declared them. Returns the number of bytes. */
static uint32_t gather_constants(Exec *x, Pipe *p, uint8_t *out, uint32_t cap) {
  DescSet **sets = bound_sets(x, p);
  uint32_t total = 0;
  for (uint32_t i = 0; i < p->ncb; ++i) {
    uint32_t bytes = p->cb[i].vec4 * 16;
    if (total + bytes > cap) break;
    uint8_t *dst = out + total;
    memset(dst, 0, bytes);
    if (p->cb[i].kind == SPV_RES_PUSH) {
      memcpy(dst, x->push, MIN(bytes, (uint32_t)sizeof x->push));
    } else if (p->cb[i].set < 8 && sets[p->cb[i].set]) {
      DescSet *s = sets[p->cb[i].set];
      int bi = layout_binding_index(s->layout, p->cb[i].binding);
      if (bi >= 0 && s->layout->b[bi].count > 0 && s->d[s->first[bi]].buf) {
        Descr *d = &s->d[s->first[bi]];
        uint64_t off = d->off;
        if (is_dynamic(s->layout->b[bi].type)) off += dynamic_offset(x, p, p->cb[i].set, s, p->cb[i].binding, 0);
        Buf *buf = d->buf;
        if (buf->mem && off < buf->size) {
          uint64_t n = MIN((uint64_t)bytes, MIN(d->range, buf->size - off));
          memcpy(dst, buf->mem->data + buf->off + off, (size_t)n);
        }
      }
    }
    total += bytes;
  }
  return total;
}

static void bind_textures(Exec *x, Pipe *p) {
  DescSet **sets = bound_sets(x, p);
  for (uint32_t u = 0; u < p->nunit; ++u) {
    TexUnit *tu = &p->unit[u];
    if (tu->set >= 8 || !sets[tu->set]) continue;
    DescSet *s = sets[tu->set];
    int bi = layout_binding_index(s->layout, tu->binding);
    if (bi < 0) continue;
    uint32_t index = s->first[bi] + tu->element;
    if (index >= s->nd) continue;
    Descr *d = &s->d[index];
    Sampler *smp = d->sampler;
    if (tu->sampler_set < 8 && sets[tu->sampler_set]) {
      DescSet *ss = sets[tu->sampler_set];
      int sb = layout_binding_index(ss->layout, tu->sampler_binding);
      if (sb >= 0 && ss->first[sb] < ss->nd) smp = ss->d[ss->first[sb]].sampler;
    }
    if (!d->view || !smp) continue;
    Img *img = d->view->img;
    image_sync_up(img);
    int idx = alloc_index(x, img->alloc);
    if (idx < 0) continue;
    if (smp->max_anisotropy > 1) {
      /* (the 20-word form: with the whole view and the sampler's anisotropy; kFeature2SamplerState, which vkCreateSampler required) */
      uint32_t payload[20] = {u, (uint32_t)idx, smp->filter, smp->addr_u, smp->addr_v, smp->mip_filter, fbits(smp->lod_bias), fbits(smp->min_lod), fbits(smp->max_lod),
                              0, 0, 0, 0, 0, smp->max_anisotropy, 0, 0, 0, 0, 0};
      packet(x, OP_BIND_TEXTURE, payload, 20);
    } else {
      uint32_t payload[9] = {u, (uint32_t)idx, smp->filter, smp->addr_u, smp->addr_v, smp->mip_filter, fbits(smp->lod_bias), fbits(smp->min_lod), fbits(smp->max_lod)};
      packet(x, OP_BIND_TEXTURE, payload, 9);
    }
  }
}

/* The pipeline's storage buffers into the kernel's slots (BindUav). The written ones are noted for the copy back. false when one is not there: the kernel refuses a dispatch or a
 * draw without every slot its shader uses. */
static bool bind_storage(Exec *x, Pipe *p) {
  DescSet **sets = bound_sets(x, p);
  for (uint32_t k = 0; k < p->nstorage; ++k) {
    const StorageSlot *ss = &p->storage[k];
    DescSet *s = ss->set < 8 ? sets[ss->set] : NULL;
    int bi = s ? layout_binding_index(s->layout, ss->binding) : -1;
    if (bi < 0 || ss->element >= s->layout->b[bi].count) return false;
    Descr *d = &s->d[s->first[bi] + ss->element];
    Buf *buf = d->buf;
    uint32_t alloc;
    if (!buf || !buf_sync(buf, &alloc)) return false;
    uint64_t off = d->off;
    if (is_dynamic(s->layout->b[bi].type)) off += dynamic_offset(x, p, ss->set, s, ss->binding, ss->element);
    if (off >= buf->size) return false;
    uint64_t range = MIN(d->range, buf->size - off);
    range = (range + 3) & ~3ull;   /* (the kernel binds whole words; the allocation is rounded up to 16 bytes) */
    int idx = alloc_index(x, alloc);
    if (idx < 0 || off % 4 || range == 0 || range > 0xFFFFFFFFull) return false;
    uint32_t payload[4] = {ss->slot, (uint32_t)idx, (uint32_t)off, (uint32_t)range};
    if (!packet(x, OP_BIND_UAV, payload, 4)) return false;
    if (ss->slot < UAV_SLOTS) {
      bool noted = false;
      for (uint32_t i = 0; i < x->nwritten; ++i) noted |= x->written[i].b == buf && x->written[i].off == off && x->written[i].size == range;
      if (noted) continue;
      if (x->nwritten == sizeof x->written / sizeof x->written[0]) return false;
      x->written[x->nwritten].b = buf, x->written[x->nwritten].off = off, x->written[x->nwritten].size = range;
      ++x->nwritten;
    }
  }
  return true;
}

/* A dispatch: the compute pipeline, its constants, textures and storage buffers, run on its own so that what it writes is back in memory for the commands after it. */
static void do_dispatch(Exec *x, uint32_t gx, uint32_t gy, uint32_t gz) {
  Pipe *p = x->cpipe;
  if (!p || x->stream_open || gx == 0 || gy == 0 || gz == 0) return;
  if (gx > 65535 || gy > 65535 || gz > 65535) {
    trace("a dispatch of more work groups than maxComputeWorkGroupCount");
    x->failed = true;
    return;
  }
  flush(x);
  packet(x, OP_BIND_PIPELINE, &p->pipe, 1);
  uint8_t constants[4096];
  uint32_t bytes = gather_constants(x, p, constants, MIN((uint32_t)sizeof constants, x->caps->max_push_constant_bytes));
  if (bytes) {
    uint32_t words = bytes / 4;
    uint32_t *w = stream_words(x, 2 + words);
    if (w) {
      w[0] = OP_PUSH | ((2 + words) << 16);
      w[1] = bytes;
      memcpy(w + 2, constants, bytes);
    }
  }
  bind_textures(x, p);
  if (!bind_storage(x, p)) {
    trace("a dispatch without a storage buffer its pipeline uses");
    x->bytes = 0, x->nalloc = 0, x->nwritten = 0;
    return;
  }
  uint32_t payload[3] = {gx, gy, gz};
  packet(x, OP_DISPATCH, payload, 3);
  flush(x);
  /* (the graphics state is sent again for the next draw) */
  x->dirty_pipe = x->dirty_state = true;
}

static bool vertex_direct(Pipe *p) {
  if (p->nattrs == 0) return true;
  uint32_t binding = p->attrs[0].binding;
  for (uint32_t i = 0; i < p->nattrs; ++i) {
    const VtxFormat *vf = vertex_format(p->attrs[i].format);
    if (!vf || vf->kind != 0 || p->attrs[i].binding != binding || p->attrs[i].offset != p->out_offset[i]) return false;
  }
  for (uint32_t b = 0; b < p->nbindings; ++b)
    if (p->bindings[b].binding == binding) return !p->bindings[b].per_instance && p->bindings[b].stride == p->out_stride;
  return false;
}

static const VtxBinding *find_vtx_binding(Pipe *p, uint32_t binding) {
  for (uint32_t b = 0; b < p->nbindings; ++b)
    if (p->bindings[b].binding == binding) return &p->bindings[b];
  return NULL;
}

/* Vertices lo .. lo + count - 1 of the bound buffers as one buffer of the layout the pipeline was made with. Returns the allocation (temporary) or 0. */
static KMT_HANDLE gather_vertices(Exec *x, uint32_t lo, uint32_t count, uint32_t first_instance, uint32_t instances) {
  Pipe *p = x->pipe;
  uint32_t elements = MAX(count, first_instance + instances);
  if (elements == 0 || p->out_stride == 0) return 0;
  uint64_t bytes = (uint64_t)elements * p->out_stride;
  if (bytes > (64u << 20)) return 0;
  uint8_t *tmp = vk_alloc((size_t)bytes);
  if (!tmp) return 0;
  for (uint32_t e = 0; e < elements; ++e) {
    for (uint32_t a = 0; a < p->nattrs; ++a) {
      const VtxBinding *vb = find_vtx_binding(p, p->attrs[a].binding);
      const VtxFormat *vf = vertex_format(p->attrs[a].format);
      if (!vb || !vf) continue;
      uint32_t src_element = vb->per_instance ? e : lo + e;
      if (vb->per_instance ? e >= first_instance + instances : e >= count) continue;
      Buf *buf = p->attrs[a].binding < 8 ? x->vb[p->attrs[a].binding].b : NULL;
      if (!buf || !buf->mem) continue;
      uint64_t at = x->vb[p->attrs[a].binding].off + (uint64_t)src_element * vb->stride + p->attrs[a].offset;
      if (at + vf->bytes > buf->size) continue;
      const uint8_t *src = buf->mem->data + buf->off + at;
      float *dst = (float *)(tmp + (uint64_t)e * p->out_stride + p->out_offset[a]);
      for (uint32_t c = 0; c < vf->comps; ++c) dst[c] = read_component(vf, src, c);
    }
  }
  KMT_HANDLE a = 0;
  uint64_t alloc_bytes = (bytes + 15) & ~15ull;
  if (kmt_make_buffer(x->d, alloc_bytes, A_VERTEX, &a)) {
    uint8_t *dst = kmt_lock(x->d, a, 0, LOCK_DISCARD);
    if (dst) {
      memcpy(dst, tmp, (size_t)bytes);
      kmt_unlock(x->d, a);
      if (x->ntemps < 256) x->temps[x->ntemps++] = a;
      else a = 0;
    } else {
      kmt_free(x->d, a);
      a = 0;
    }
  }
  vk_free(tmp);
  return a;
}

static uint32_t map_topology(uint32_t t) {
  switch (t) {
    case VK_PRIMITIVE_TOPOLOGY_POINT_LIST: return 5;
    case VK_PRIMITIVE_TOPOLOGY_LINE_LIST: return 3;
    case VK_PRIMITIVE_TOPOLOGY_LINE_STRIP: return 4;
    case VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP: return 1;
    case VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN: return 2;
    default: return 0;
  }
}

static void pipeline_key(const Pipe *p, const uint32_t *w, uint32_t *key) {
  key[0] = p->off_bias_constant ? w[p->off_bias_constant] : 0;
  key[1] = p->off_bias_slope ? w[p->off_bias_slope] : 0;
  key[2] = p->off_bias_clamp ? w[p->off_bias_clamp] : 0;
  for (uint32_t i = 0; i < 4; ++i) key[3 + i] = w[p->off_blend_constants + i];
  key[7] = w[p->off_compare_mask];
  key[8] = w[p->off_write_mask];
  key[9] = w[p->off_reference];
  key[10] = p->off_back_compare_mask ? w[p->off_back_compare_mask] : 0;
  key[11] = p->off_back_write_mask ? w[p->off_back_write_mask] : 0;
  key[12] = p->off_back_reference ? w[p->off_back_reference] : 0;
}

/* The kernel pipeline for the dynamic state of this draw: the base pipeline when none of the pipeline's dynamic states differs, else a cached variant. */
static KMT_HANDLE pipeline_for_draw(Exec *x, Pipe *p) {
  if (!p || !p->npipe_words) return p ? p->pipe : 0;
  uint32_t w[PIPE_WORDS_MAX];
  memcpy(w, p->pipe_words, p->npipe_words * 4);
  if (p->dyn_depth_bias && x->depth_bias_set) {
    if (p->off_bias_constant) w[p->off_bias_constant] = fbits(x->depth_bias_constant);
    if (p->off_bias_slope) w[p->off_bias_slope] = fbits(x->depth_bias_slope);
    if (p->off_bias_clamp) w[p->off_bias_clamp] = fbits(x->depth_bias_clamp);
  }
  if (p->dyn_blend_constants && x->blend_constants_set)
    for (uint32_t i = 0; i < 4; ++i) w[p->off_blend_constants + i] = fbits(x->blend_constants[i]);
  if (p->dyn_stencil_compare) {
    if (x->stencil_compare_set[0]) w[p->off_compare_mask] = x->stencil_compare_mask[0] & 0xFF;
    if (x->stencil_compare_set[1] && p->off_back_compare_mask) w[p->off_back_compare_mask] = x->stencil_compare_mask[1] & 0xFF;
  }
  if (p->dyn_stencil_write) {
    if (x->stencil_write_set[0]) w[p->off_write_mask] = x->stencil_write_mask[0] & 0xFF;
    if (x->stencil_write_set[1] && p->off_back_write_mask) w[p->off_back_write_mask] = x->stencil_write_mask[1] & 0xFF;
  }
  if (p->dyn_stencil_ref) {
    if (x->stencil_reference_set[0]) w[p->off_reference] = x->stencil_reference[0] & 0xFF;
    if (x->stencil_reference_set[1] && p->off_back_reference) w[p->off_back_reference] = x->stencil_reference[1] & 0xFF;
  }
  uint32_t key[13], base[13];
  pipeline_key(p, w, key);
  pipeline_key(p, p->pipe_words, base);
  if (memcmp(key, base, sizeof key) == 0) return p->pipe;
  for (uint32_t i = 0; i < p->nvariants; ++i)
    if (memcmp(p->variants[i].key, key, sizeof key) == 0) return p->variants[i].handle;
  if (p->nvariants >= 8) return 0;
  uint32_t req[PIPE_WORDS_MAX];
  memcpy(req, w, p->npipe_words * 4);
  if (!STATUS_OK(kmt_escape(p->dev, req, p->npipe_words * 4)) || !req[0]) return 0;
  PipeVariant *v = &p->variants[p->nvariants++];
  memcpy(v->key, key, sizeof key);
  v->handle = req[0];
  (void)x;
  return v->handle;
}

static void do_draw(Exec *x, uint32_t count, uint32_t instances, uint32_t first, int vertex_offset, uint32_t first_instance, bool indexed) {
  Pipe *p = x->pipe;
  if (!p || !x->rp || count == 0 || instances == 0) return;
  if (!ensure_room(x, 64 + p->nunit * 10)) {
    /* The stream is full in the middle of a pass: run it and start the pass again where it left off (without clearing). */
    end_stream_pass(x);
    flush(x);
    begin_stream_pass(x);
  }
  bool direct = vertex_direct(p) && p->nattrs > 0 && p->attrs[0].binding < 8 && x->vb[p->attrs[0].binding].b && instances == 1 && first_instance == 0;
  KMT_HANDLE gathered = 0;
  uint32_t draw_first = first;
  int draw_offset = vertex_offset;
  if (!direct && p->nattrs > 0) {
    uint32_t lo = 0, hi = 0;
    if (indexed) {
      Buf *ib = x->ib;
      if (!ib || !ib->mem) return;
      uint32_t isz = x->ib_type == VK_INDEX_TYPE_UINT32 ? 4 : 2;
      uint64_t at = x->ib_off + (uint64_t)first * isz;
      if (at + (uint64_t)count * isz > ib->size) return;
      const uint8_t *src = ib->mem->data + ib->off + at;
      uint32_t mn = 0xFFFFFFFFu, mx = 0;
      for (uint32_t i = 0; i < count; ++i) {
        uint32_t v = isz == 4 ? ((const uint32_t *)src)[i] : ((const uint16_t *)src)[i];
        if (v == (isz == 4 ? 0xFFFFFFFFu : 0xFFFFu)) continue;
        mn = MIN(mn, v), mx = MAX(mx, v);
      }
      if (mn > mx) return;
      int base = vertex_offset;
      lo = (uint32_t)((int)mn + base);
      hi = (uint32_t)((int)mx + base);
      draw_offset = base - (int)lo;
    } else {
      lo = first;
      hi = first + count - 1;
      draw_first = 0;
    }
    gathered = gather_vertices(x, lo, hi - lo + 1, first_instance, instances);
    if (!gathered) return;
  }
  /* state */
  KMT_HANDLE pipe_handle = pipeline_for_draw(x, p);
  if (!pipe_handle) {
    if (!x->error) x->error = VK_ERROR_FEATURE_NOT_PRESENT;
    return;
  }
  if (x->dirty_pipe || x->bound_pipe != pipe_handle) {
    uint32_t h = pipe_handle;
    packet(x, OP_BIND_PIPELINE, &h, 1);
    x->dirty_pipe = false;
    x->bound_pipe = pipe_handle;
    x->dirty_state = true;
  }
  if (x->dirty_state) {
    uint8_t constants[4096];
    uint32_t bytes = gather_constants(x, p, constants, MIN((uint32_t)sizeof constants, x->caps->max_push_constant_bytes));
    if (bytes) {
      uint32_t words = bytes / 4;
      uint32_t *w = stream_words(x, 2 + words);
      if (w) {
        w[0] = OP_PUSH | ((2 + words) << 16);
        w[1] = bytes;
        memcpy(w + 2, constants, bytes);
      }
    }
    bind_textures(x, p);
    if (!bind_storage(x, p)) {
      trace("a draw without a storage buffer its pipeline uses");
      return;
    }
    x->dirty_state = false;
  }
  {
    VkViewport vps[16];
    uint32_t vpc = 0;
    if (p->dyn_viewport) {
      vpc = MAX(x->vp_high, p->viewport_count);
      if (vpc == 0) vpc = 1;
      for (uint32_t i = 0; i < vpc; ++i) {
        if (x->vp_set[i]) vps[i] = x->vp[i];
        else if (i < p->viewport_count) vps[i] = p->viewports[i];
        else memset(&vps[i], 0, sizeof vps[i]);
      }
    } else {
      vpc = p->viewport_count ? p->viewport_count : 1;
      for (uint32_t i = 0; i < vpc; ++i) vps[i] = i < p->viewport_count ? p->viewports[i] : (VkViewport){0};
    }
    if (vpc > 1 && !(x->caps->features2 & FEAT2_VIEWPORTS)) {
      if (!x->error) x->error = VK_ERROR_FEATURE_NOT_PRESENT;
      return;
    }
    for (uint32_t i = 0; i < vpc; ++i)
      if (vps[i].width == 0 && vps[i].height == 0 && x->fb) vps[i].x = 0, vps[i].y = 0, vps[i].width = (float)x->fb->w, vps[i].height = (float)x->fb->h, vps[i].minDepth = 0, vps[i].maxDepth = 1;
    uint32_t vp_words[16 * 6];
    for (uint32_t i = 0; i < vpc; ++i) {
      uint32_t *q = vp_words + i * 6;
      q[0] = fbits(vps[i].x), q[1] = fbits(vps[i].y), q[2] = fbits(vps[i].width), q[3] = fbits(vps[i].height), q[4] = fbits(vps[i].minDepth), q[5] = fbits(vps[i].maxDepth);
    }
    packet(x, OP_VIEWPORT, vp_words, 6 * vpc);
    VkRect2D scs[16];
    uint32_t scc = 0;
    if (p->dyn_scissor) {
      scc = MAX(x->sc_high, p->scissor_count);
      if (scc == 0) scc = 1;
      for (uint32_t i = 0; i < scc; ++i) {
        if (x->sc_set[i]) scs[i] = x->sc[i];
        else if (i < p->scissor_count) scs[i] = p->scissors[i];
        else memset(&scs[i], 0, sizeof scs[i]);
      }
    } else {
      scc = p->scissor_count ? p->scissor_count : 1;
      for (uint32_t i = 0; i < scc; ++i) scs[i] = i < p->scissor_count ? p->scissors[i] : (VkRect2D){0};
    }
    if (scc > 1 && !(x->caps->features2 & FEAT2_VIEWPORTS)) {
      if (!x->error) x->error = VK_ERROR_FEATURE_NOT_PRESENT;
      return;
    }
    for (uint32_t i = 0; i < scc; ++i)
      if (scs[i].extent.width == 0 && scs[i].extent.height == 0 && x->fb) scs[i].offset.x = scs[i].offset.y = 0, scs[i].extent.width = x->fb->w, scs[i].extent.height = x->fb->h;
    uint32_t sc_words[16 * 4];
    for (uint32_t i = 0; i < scc; ++i) {
      uint32_t *q = sc_words + i * 4;
      q[0] = (uint32_t)scs[i].offset.x, q[1] = (uint32_t)scs[i].offset.y, q[2] = scs[i].extent.width, q[3] = scs[i].extent.height;
    }
    packet(x, OP_SCISSOR, sc_words, 4 * scc);
  }
  if (p->depth_bounds_enable) {
    if (!(x->caps->features2 & FEAT2_DEPTH_BOUNDS)) {
      if (!x->error) x->error = VK_ERROR_FEATURE_NOT_PRESENT;
      return;
    }
    float lo = p->dyn_depth_bounds && x->depth_bounds_set ? x->depth_bounds_min : 0.0f;
    float hi = p->dyn_depth_bounds && x->depth_bounds_set ? x->depth_bounds_max : 1.0f;
    uint32_t bp[3] = {1, fbits(lo), fbits(hi)};
    packet(x, OP_SET_DEPTH_BOUNDS, bp, 3);
    x->depth_bounds_on = true;
  } else if (x->depth_bounds_on) {
    uint32_t bp[3] = {0, fbits(0.0f), fbits(1.0f)};
    packet(x, OP_SET_DEPTH_BOUNDS, bp, 3);
    x->depth_bounds_on = false;
  }
  uint32_t topo = map_topology(p->topology);
  if (topo != x->topology_sent) {
    packet(x, OP_TOPOLOGY, &topo, 1);
    x->topology_sent = topo;
  }
  if (p->nattrs > 0) {
    uint32_t alloc, off = 0;
    int idx;
    if (direct) {
      if (!buf_sync(x->vb[p->attrs[0].binding].b, &alloc)) return;
      idx = alloc_index(x, alloc);
      off = (uint32_t)x->vb[p->attrs[0].binding].off;
    } else {
      idx = alloc_index(x, gathered);
    }
    if (idx < 0) return;
    uint32_t payload[2] = {(uint32_t)idx, off};
    packet(x, OP_BIND_VB, payload, 2);
  }
  if (indexed) {
    Buf *ib = x->ib;
    uint32_t alloc;
    if (!ib || !buf_sync(ib, &alloc)) return;
    int idx = alloc_index(x, alloc);
    if (idx < 0) return;
    uint32_t payload[3] = {(uint32_t)idx, x->ib_type == VK_INDEX_TYPE_UINT32 ? 1u : 0u, (uint32_t)x->ib_off};
    packet(x, OP_BIND_IB, payload, 3);
  }
  if (indexed) {
    if (instances == 1 && first_instance == 0) {
      uint32_t payload[3] = {count, first, (uint32_t)draw_offset};
      packet(x, OP_DRAW_INDEXED, payload, 3);
    } else {
      uint32_t payload[5] = {count, first, (uint32_t)draw_offset, instances, first_instance};
      packet(x, OP_DRAW_INDEXED_INSTANCED, payload, 5);
    }
  } else if (instances == 1 && first_instance == 0) {
    uint32_t payload[2] = {count, direct ? first : draw_first};
    packet(x, OP_DRAW, payload, 2);
  } else {
    uint32_t payload[4] = {count, direct ? first : draw_first, instances, first_instance};
    packet(x, OP_DRAW_INSTANCED, payload, 4);
  }
}

/* ---- the copies and clears the CPU does ---------------------------------------------------------------------------------------------------------------------------- */
static uint8_t *level_pointer(Img *img, uint32_t level, bool write, uint32_t *pitch_out) {
  uint8_t *p = kmt_lock(img->dev, img->alloc, level, write ? 0 : LOCK_READ_ONLY);
  *pitch_out = level_extent(img->w, level) * img->bpp;
  return p;
}

static void copy_buffer_image(Exec *x, const VkBufferImageCopy *r, Buf *buf, Img *img, bool to_image) {
  if (!buf->mem || img->is_depth) return;
  uint32_t layers_in_alloc = img->kind == 1 ? img->depth : img->kind == 3 ? 6 : img->kind == 2 ? img->layers : 1;
  uint32_t pitch;
  uint8_t *level = level_pointer(img, r->imageSubresource.mipLevel, to_image, &pitch);
  if (!level) return;
  uint32_t lw = level_extent(img->w, r->imageSubresource.mipLevel), lh = level_extent(img->h, r->imageSubresource.mipLevel);
  uint32_t row_len = r->bufferRowLength ? r->bufferRowLength : r->imageExtent.width;
  uint32_t img_h = r->bufferImageHeight ? r->bufferImageHeight : r->imageExtent.height;
  uint32_t slices = MAX(r->imageExtent.depth, r->imageSubresource.layerCount);
  for (uint32_t z = 0; z < slices; ++z) {
    uint32_t slice = (img->kind == 1 ? (uint32_t)r->imageOffset.z : r->imageSubresource.baseArrayLayer) + z;
    if (slice >= layers_in_alloc) break;
    for (uint32_t y = 0; y < r->imageExtent.height; ++y) {
      int iy = r->imageOffset.y + (int)y, ix = r->imageOffset.x;
      if (iy < 0 || (uint32_t)iy >= lh || ix < 0 || (uint32_t)ix + r->imageExtent.width > lw) continue;
      uint64_t boff = buf->off + r->bufferOffset + ((uint64_t)z * img_h + y) * row_len * img->bpp;
      uint64_t ioff = (uint64_t)slice * lh * pitch + (uint64_t)iy * pitch + (uint64_t)ix * img->bpp;
      uint64_t n = (uint64_t)r->imageExtent.width * img->bpp;
      if (boff + n > buf->mem->size) continue;
      if (to_image) {
        memcpy(level + ioff, buf->mem->data + boff, (size_t)n);
        if (img->swap_rb) swap_rb_pixels(level + ioff, r->imageExtent.width);
      } else {
        memcpy(buf->mem->data + boff, level + ioff, (size_t)n);
        if (img->swap_rb) swap_rb_pixels(buf->mem->data + boff, r->imageExtent.width);
      }
    }
  }
  kmt_unlock(img->dev, img->alloc);
  if (!to_image) ++buf->mem->version;
}

static void exec_copy_image(const VkImageCopy *r, Img *src, Img *dst) {
  if (src->is_depth || dst->is_depth || src->bpp != dst->bpp) return;
  uint32_t sp, dp;
  uint8_t *s = level_pointer(src, r->srcSubresource.mipLevel, false, &sp);
  if (!s) return;
  uint8_t *d = src == dst && r->srcSubresource.mipLevel == r->dstSubresource.mipLevel ? s : level_pointer(dst, r->dstSubresource.mipLevel, true, &dp);
  if (!d) {
    kmt_unlock(src->dev, src->alloc);
    return;
  }
  dp = level_extent(dst->w, r->dstSubresource.mipLevel) * dst->bpp;
  uint32_t sh = level_extent(src->h, r->srcSubresource.mipLevel), dh = level_extent(dst->h, r->dstSubresource.mipLevel);
  for (uint32_t y = 0; y < r->extent.height; ++y) {
    int sy = r->srcOffset.y + (int)y, dy = r->dstOffset.y + (int)y;
    if (sy < 0 || dy < 0 || (uint32_t)sy >= sh || (uint32_t)dy >= dh) continue;
    uint8_t *row = d + (uint64_t)dy * dp + (uint64_t)r->dstOffset.x * dst->bpp;
    memmove(row, s + (uint64_t)sy * sp + (uint64_t)r->srcOffset.x * src->bpp, (size_t)r->extent.width * src->bpp);
    if (src->swap_rb != dst->swap_rb && src->bpp == 4) swap_rb_pixels(row, r->extent.width);
  }
  if (d != s) kmt_unlock(dst->dev, dst->alloc);
  kmt_unlock(src->dev, src->alloc);
}

static void exec_blit(const VkImageBlit *r, Img *src, Img *dst, VkFilter filter) {
  if (src->is_depth || dst->is_depth || src->bpp != dst->bpp || src == dst) return;
  uint32_t sp, dp;
  uint8_t *s = level_pointer(src, r->srcSubresource.mipLevel, false, &sp);
  if (!s) return;
  uint8_t *d = level_pointer(dst, r->dstSubresource.mipLevel, true, &dp);
  if (!d) {
    kmt_unlock(src->dev, src->alloc);
    return;
  }
  uint32_t slw = level_extent(src->w, r->srcSubresource.mipLevel), slh = level_extent(src->h, r->srcSubresource.mipLevel);
  uint32_t dlw = level_extent(dst->w, r->dstSubresource.mipLevel), dlh = level_extent(dst->h, r->dstSubresource.mipLevel);
  int sx0 = r->srcOffsets[0].x, sy0 = r->srcOffsets[0].y, sx1 = r->srcOffsets[1].x, sy1 = r->srcOffsets[1].y;
  int dx0 = r->dstOffsets[0].x, dy0 = r->dstOffsets[0].y, dx1 = r->dstOffsets[1].x, dy1 = r->dstOffsets[1].y;
  int dw = dx1 - dx0, dh = dy1 - dy0, sw = sx1 - sx0, sh = sy1 - sy0;
  if (dw == 0 || dh == 0) {
    kmt_unlock(dst->dev, dst->alloc);
    kmt_unlock(src->dev, src->alloc);
    return;
  }
  uint32_t layers = r->srcSubresource.layerCount < r->dstSubresource.layerCount ? r->srcSubresource.layerCount : r->dstSubresource.layerCount;
  if (layers == 0) layers = 1;
  uint32_t bpp = src->bpp;
  for (uint32_t layer = 0; layer < layers; ++layer) {
    uint32_t sl = r->srcSubresource.baseArrayLayer + layer, dl = r->dstSubresource.baseArrayLayer + layer;
    if (src->kind == 2 && sl >= src->layers) break;
    if (dst->kind == 2 && dl >= dst->layers) break;
    const uint8_t *sbase = s + (uint64_t)sl * slh * sp;
    uint8_t *dbase = d + (uint64_t)dl * dlh * dp;
    for (int y = 0; y < (dh < 0 ? -dh : dh); ++y)
      for (int xx = 0; xx < (dw < 0 ? -dw : dw); ++xx) {
        int dxp = dw < 0 ? dx0 - 1 - xx : dx0 + xx, dyp = dh < 0 ? dy0 - 1 - y : dy0 + y;
        if (dxp < 0 || dyp < 0 || (uint32_t)dxp >= dlw || (uint32_t)dyp >= dlh) continue;
        int adw = dw < 0 ? -dw : dw, adh = dh < 0 ? -dh : dh, asw = sw < 0 ? -sw : sw, ash = sh < 0 ? -sh : sh;
        uint8_t *px = dbase + (uint64_t)dyp * dp + (uint64_t)dxp * bpp;
        if (filter == VK_FILTER_LINEAR && bpp == 4) {
          float tx = (xx + 0.5f) / adw, ty = (y + 0.5f) / adh;
          float u = sx0 + (sw < 0 ? (1.0f - tx) * asw : tx * asw) - 0.5f;
          float v = sy0 + (sh < 0 ? (1.0f - ty) * ash : ty * ash) - 0.5f;
          int ix = (int)(u < 0 ? u - 1 : u), iy = (int)(v < 0 ? v - 1 : v);
          float fx = u - ix, fy = v - iy;
          int x0 = ix, y0 = iy, x1 = ix + 1, y1 = iy + 1;
          if (x0 < 0) x0 = 0;
          if (y0 < 0) y0 = 0;
          if (x0 >= (int)slw) x0 = (int)slw - 1;
          if (y0 >= (int)slh) y0 = (int)slh - 1;
          if (x1 < 0) x1 = 0;
          if (y1 < 0) y1 = 0;
          if (x1 >= (int)slw) x1 = (int)slw - 1;
          if (y1 >= (int)slh) y1 = (int)slh - 1;
          const uint8_t *p00 = sbase + (uint64_t)y0 * sp + (uint64_t)x0 * bpp;
          const uint8_t *p10 = sbase + (uint64_t)y0 * sp + (uint64_t)x1 * bpp;
          const uint8_t *p01 = sbase + (uint64_t)y1 * sp + (uint64_t)x0 * bpp;
          const uint8_t *p11 = sbase + (uint64_t)y1 * sp + (uint64_t)x1 * bpp;
          for (uint32_t c = 0; c < bpp; ++c) {
            float v0 = p00[c] * (1 - fx) + p10[c] * fx, v1 = p01[c] * (1 - fx) + p11[c] * fx;
            float out = v0 * (1 - fy) + v1 * fy;
            px[c] = (uint8_t)(out < 0 ? 0 : out > 255 ? 255 : (int)(out + 0.5f));
          }
        } else {
          int fx = (int)(((long long)(2 * xx + 1) * asw) / (2 * adw)), fy = (int)(((long long)(2 * y + 1) * ash) / (2 * adh));
          int sxp = sw < 0 ? sx0 - 1 - fx : sx0 + fx, syp = sh < 0 ? sy0 - 1 - fy : sy0 + fy;
          if (sxp < 0 || syp < 0 || (uint32_t)sxp >= slw || (uint32_t)syp >= slh) continue;
          memcpy(px, sbase + (uint64_t)syp * sp + (uint64_t)sxp * bpp, bpp);
        }
        if (src->swap_rb != dst->swap_rb && bpp == 4) swap_rb_pixels(px, 1);
      }
  }
  kmt_unlock(dst->dev, dst->alloc);
  kmt_unlock(src->dev, src->alloc);
}

static uint32_t float_to_half(float f) {
  union { float f; uint32_t u; } v;
  v.f = f;
  uint32_t sign = (v.u >> 16) & 0x8000, exp = (v.u >> 23) & 0xFF, man = v.u & 0x7FFFFF;
  if (exp == 0xFF) return sign | 0x7C00 | (man ? 0x200 : 0);
  int e = (int)exp - 127 + 15;
  if (e >= 31) return sign | 0x7C00;
  if (e <= 0) return e < -10 ? sign : sign | ((man | 0x800000) >> (14 - e));
  return sign | ((uint32_t)e << 10) | (man >> 13);
}
static uint8_t unorm8(float f) { return (uint8_t)(f <= 0 ? 0 : f >= 1 ? 255 : (int)(f * 255.0f + 0.5f)); }

/* The bytes of a pixel of a format with a clear colour. */
static void clear_pixel(const Img *img, const VkClearColorValue *c, uint8_t *out) {
  switch (img->dfmt) {
    case DF_A8R8G8B8: case DF_A8R8G8B8_SRGB: out[0] = unorm8(c->float32[2]), out[1] = unorm8(c->float32[1]), out[2] = unorm8(c->float32[0]), out[3] = unorm8(c->float32[3]); break;
    case DF_A8B8G8R8: case DF_A8B8G8R8_SRGB: out[0] = unorm8(c->float32[0]), out[1] = unorm8(c->float32[1]), out[2] = unorm8(c->float32[2]), out[3] = unorm8(c->float32[3]); break;
    case DF_RGBA8UI: for (int i = 0; i < 4; ++i) out[i] = (uint8_t)c->uint32[i]; break;
    case DF_RGBA16F: for (int i = 0; i < 4; ++i) { uint16_t h = (uint16_t)float_to_half(c->float32[i]); memcpy(out + 2 * i, &h, 2); } break;
    case DF_RGBA32F: case DF_RGBA32UI: case DF_RGBA32SI: memcpy(out, c, 16); break;
    case DF_RGBA16: for (int i = 0; i < 4; ++i) { uint16_t h = (uint16_t)(c->float32[i] <= 0 ? 0 : c->float32[i] >= 1 ? 65535 : (int)(c->float32[i] * 65535.0f + 0.5f)); memcpy(out + 2 * i, &h, 2); } break;
    case DF_RGBA16UI: case DF_RGBA16SI: for (int i = 0; i < 4; ++i) { uint16_t h = (uint16_t)c->uint32[i]; memcpy(out + 2 * i, &h, 2); } break;
    default: memset(out, 0, img->bpp); break;
  }
}

static void exec_clear_color(const Img *img_c, const void *payload, uint32_t nranges) {
  Img *img = (Img *)img_c;
  const VkClearColorValue *color = payload;
  const VkImageSubresourceRange *ranges = (const VkImageSubresourceRange *)((const uint8_t *)payload + sizeof(VkClearColorValue));
  uint8_t pixel[16];
  clear_pixel(img, color, pixel);
  for (uint32_t r = 0; r < nranges; ++r) {
    uint32_t levels = ranges[r].levelCount == VK_REMAINING_MIP_LEVELS ? img->mips - ranges[r].baseMipLevel : ranges[r].levelCount;
    for (uint32_t l = ranges[r].baseMipLevel; l < ranges[r].baseMipLevel + levels && l < img->mips; ++l) {
      uint8_t *p = kmt_lock(img->dev, img->alloc, l, LOCK_DISCARD);
      if (!p) continue;
      uint32_t total_layers = img->kind == 1 ? img->depth : img->kind == 3 ? 6 : img->kind == 2 ? img->layers : 1;
      uint32_t first_layer = ranges[r].baseArrayLayer;
      uint32_t layer_count = ranges[r].layerCount == VK_REMAINING_ARRAY_LAYERS ? total_layers - first_layer : ranges[r].layerCount;
      if (first_layer >= total_layers) { kmt_unlock(img->dev, img->alloc); continue; }
      if (layer_count > total_layers - first_layer) layer_count = total_layers - first_layer;
      uint64_t plane = (uint64_t)level_extent(img->w, l) * level_extent(img->h, l) * img->bpp;
      for (uint32_t ly = 0; ly < layer_count; ++ly) {
        uint8_t *lp = p + (uint64_t)(first_layer + ly) * plane;
        for (uint64_t i = 0; i < plane; i += img->bpp) memcpy(lp + i, pixel, img->bpp);
      }
      kmt_unlock(img->dev, img->alloc);
    }
  }
}

/* A clear of a whole image that can be drawn into (one level, one layer, one sample) done by the GPU: a pass that only clears it, in the stream with the other commands, instead of
 * the CPU filling the image's memory (which waits for the GPU first and then has the whole image uploaded again). false: not such an image or range, the CPU does it. */
static bool gpu_clear_color(Exec *x, Img *img, const VkClearColorValue *color, const VkImageSubresourceRange *ranges, uint32_t nranges) {
  if (img->is_depth || !(img->usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) || img->mips != 1 || img->samples != 1 || img->kind != 0 || img->layers > 1) return false;
  if (img->tiling == VK_IMAGE_TILING_LINEAR && img->mem) return false;   /* (a linear image's memory is what the program sees: the CPU keeps it) */
  bool covered = false;
  for (uint32_t r = 0; r < nranges; ++r) covered |= ranges[r].baseMipLevel == 0 && ranges[r].levelCount != 0 && ranges[r].baseArrayLayer == 0 && ranges[r].layerCount != 0;
  if (!covered) return true;   /* (nothing of the one level and layer: nothing to do) */
  int idx = alloc_index(x, img->alloc);
  if (idx < 0) return false;
  uint32_t payload[9] = {(uint32_t)idx, NO_ALLOC, 1, color->uint32[0], color->uint32[1], color->uint32[2], color->uint32[3], fbits(1.0f), 0};   /* (the colour's words as they are: floats, or the integers of an integer image) */
  if (!packet(x, OP_BEGIN_PASS, payload, 9) || !packet(x, OP_END_PASS, NULL, 0)) return false;
  img->gpu_written = true;
  x->dirty_pipe = x->dirty_state = x->dirty_vb = x->dirty_ib = true;
  return true;
}

/* A resolve region on the CPU: the samples of the source subresource averaged into the destination region. */
static void exec_resolve_region(const VkImageResolve *r, Img *src, Img *dst) {
  if (src->is_depth || dst->is_depth || src->bpp != dst->bpp) return;
  uint32_t sp, dp;
  uint8_t *s = level_pointer(src, r->srcSubresource.mipLevel, false, &sp);
  if (!s) return;
  uint8_t *d = level_pointer(dst, r->dstSubresource.mipLevel, true, &dp);
  if (!d) {
    kmt_unlock(src->dev, src->alloc);
    return;
  }
  uint32_t slw = level_extent(src->w, r->srcSubresource.mipLevel), slh = level_extent(src->h, r->srcSubresource.mipLevel);
  uint32_t dlw = level_extent(dst->w, r->dstSubresource.mipLevel), dlh = level_extent(dst->h, r->dstSubresource.mipLevel);
  uint32_t samples = src->samples ? src->samples : 1;
  uint32_t layers = r->srcSubresource.layerCount < r->dstSubresource.layerCount ? r->srcSubresource.layerCount : r->dstSubresource.layerCount;
  if (layers == 0) layers = 1;
  uint64_t splane = (uint64_t)slw * slh * src->bpp;
  uint64_t dplane = (uint64_t)dlw * dlh * dst->bpp;
  for (uint32_t ly = 0; ly < layers; ++ly) {
    uint32_t sl = r->srcSubresource.baseArrayLayer + ly, dl = r->dstSubresource.baseArrayLayer + ly;
    const uint8_t *sbase = s + (uint64_t)sl * samples * splane;
    uint8_t *dbase = d + (uint64_t)dl * dplane;
    for (uint32_t y = 0; y < r->extent.height; ++y) {
      uint32_t sy = (uint32_t)r->srcOffset.y + y, dy = (uint32_t)r->dstOffset.y + y;
      if (sy >= slh || dy >= dlh) continue;
      for (uint32_t x = 0; x < r->extent.width; ++x) {
        uint32_t sx = (uint32_t)r->srcOffset.x + x, dx = (uint32_t)r->dstOffset.x + x;
        if (sx >= slw || dx >= dlw) continue;
        uint8_t *out = dbase + (uint64_t)dy * dp + (uint64_t)dx * dst->bpp;
        for (uint32_t c = 0; c < dst->bpp; ++c) {
          uint32_t sum = 0;
          for (uint32_t sm = 0; sm < samples; ++sm) sum += sbase[(uint64_t)sm * splane + (uint64_t)sy * sp + (uint64_t)sx * src->bpp + c];
          out[c] = (uint8_t)((sum + samples / 2) / samples);
        }
      }
    }
  }
  kmt_unlock(dst->dev, dst->alloc);
  kmt_unlock(src->dev, src->alloc);
}

/* vkCmdDrawIndirect / vkCmdDrawIndexedIndirect: the argument array is read when the command buffer runs, after the stream before it has run (so what the GPU
 * commands before wrote into the buffer is in its memory). Bounds (offset, count, stride) are checked before a single byte is read. */
static void exec_indirect_draw(Exec *x, const Cmd *c, bool indexed) {
  Buf *b = (Buf *)(uintptr_t)c->a;
  const uint64_t off = c->b, stride = c->d, count = c->c;
  const uint64_t arg = indexed ? sizeof(VkDrawIndexedIndirectCommand) : sizeof(VkDrawIndirectCommand);
  if (!b || !b->mem || count == 0 || stride < arg) return;
  if (off > b->size || count > (b->size - off) / stride) return;      /* (count * stride cannot wrap: it is at most b->size - off) */
  bool reopen = x->stream_open;
  if (reopen) end_stream_pass(x);
  flush(x);
  if (reopen && x->rp) begin_stream_pass(x);
  const uint8_t *base = b->mem->data + b->off + off;
  for (uint64_t i = 0; i < count; ++i) {
    const uint8_t *at = base + i * stride;
    if (indexed) {
      VkDrawIndexedIndirectCommand cmd;
      memcpy(&cmd, at, sizeof cmd);
      do_draw(x, cmd.indexCount, cmd.instanceCount, cmd.firstIndex, cmd.vertexOffset, cmd.firstInstance, true);
    } else {
      VkDrawIndirectCommand cmd;
      memcpy(&cmd, at, sizeof cmd);
      do_draw(x, cmd.vertexCount, cmd.instanceCount, cmd.firstVertex, 0, cmd.firstInstance, false);
    }
  }
}

/* vkCmdDrawIndirectCount / vkCmdDrawIndexedIndirectCount: the draw count is the 32-bit value in countBuffer at countBufferOffset, clamped to maxDrawCount and
 * to what the argument buffer holds. */
static void exec_indirect_draw_count(Exec *x, const Cmd *c, bool indexed) {
  Buf *b = (Buf *)(uintptr_t)c->a, *cbuf = (Buf *)(uintptr_t)c->c;
  const uint64_t off = c->b, stride = c->n, count_off = c->d, max = c->e;
  const uint64_t arg = indexed ? sizeof(VkDrawIndexedIndirectCommand) : sizeof(VkDrawIndirectCommand);
  if (!b || !b->mem || !cbuf || !cbuf->mem || max == 0 || stride < arg) return;
  if (count_off > cbuf->size || cbuf->size - count_off < 4) return;
  if (off > b->size) return;
  bool reopen = x->stream_open;
  if (reopen) end_stream_pass(x);
  flush(x);
  if (reopen && x->rp) begin_stream_pass(x);
  uint32_t n = 0;
  memcpy(&n, cbuf->mem->data + cbuf->off + count_off, 4);
  if ((uint64_t)n > max) n = (uint32_t)max;
  if ((uint64_t)n > (b->size - off) / stride) n = (uint32_t)((b->size - off) / stride);
  const uint8_t *base = b->mem->data + b->off + off;
  for (uint32_t i = 0; i < n; ++i) {
    const uint8_t *at = base + (uint64_t)i * stride;
    if (indexed) {
      VkDrawIndexedIndirectCommand cmd;
      memcpy(&cmd, at, sizeof cmd);
      do_draw(x, cmd.indexCount, cmd.instanceCount, cmd.firstIndex, cmd.vertexOffset, cmd.firstInstance, true);
    } else {
      VkDrawIndirectCommand cmd;
      memcpy(&cmd, at, sizeof cmd);
      do_draw(x, cmd.vertexCount, cmd.instanceCount, cmd.firstVertex, 0, cmd.firstInstance, false);
    }
  }
}

static void run_cmds(Exec *x, CmdBuf *cb);

static void exec_one(Exec *x, const Cmd *c) {
  Device *d = x->d;
  switch (c->op) {
    case C_BEGIN_PASS: {
      x->rp = (RenderPass *)(uintptr_t)c->a;
      x->fb = (Framebuffer *)(uintptr_t)c->b;
      x->clears = c->p;
      x->nclears = c->n;
      x->subpass = 0;
      memset(x->attachment_used, 0, sizeof x->attachment_used);
      if (!x->rp || !x->fb || x->rp->nsub == 0) break;
      for (uint32_t i = 0; i < x->fb->nview; ++i) image_sync_up(x->fb->view[i]->img);
      begin_stream_pass(x);
      break;
    }
    case C_NEXT_SUBPASS:
      if (!x->rp) break;
      end_stream_pass(x);
      resolve_subpass(x);
      if (x->subpass + 1 < x->rp->nsub) ++x->subpass;
      begin_stream_pass(x);
      break;
    case C_END_PASS:
      if (!x->rp) break;
      end_stream_pass(x);
      resolve_subpass(x);
      flush(x);
      x->rp = NULL;
      x->fb = NULL;
      break;
    case C_BIND_PIPE:
      if (c->d == BP_COMPUTE) {
        x->cpipe = (Pipe *)(uintptr_t)c->a;
        break;
      }
      x->pipe = (Pipe *)(uintptr_t)c->a;
      x->dirty_pipe = true;
      break;
    case C_BIND_VB:
      if (c->a < 8) x->vb[c->a].b = (Buf *)(uintptr_t)c->b, x->vb[c->a].off = c->c;
      x->dirty_vb = true;
      break;
    case C_BIND_IB:
      x->ib = (Buf *)(uintptr_t)c->a, x->ib_off = c->b, x->ib_type = (uint32_t)c->c;
      x->dirty_ib = true;
      break;
    case C_BIND_SETS: {
      DescSet **sets = c->p;
      const uint32_t *dyn = (const uint32_t *)((uint8_t *)c->p + sizeof(void *) * c->n);
      uint32_t used = 0;
      DescSet **bound = c->d == BP_COMPUTE ? x->csets : x->sets;
      uint32_t (*offsets)[8] = c->d == BP_COMPUTE ? x->cdyn : x->dyn;
      for (uint32_t i = 0; i < c->n && c->a + i < 8; ++i) {
        bound[c->a + i] = sets[i];
        uint32_t count = 0;
        for (uint32_t k = 0; sets[i] && k < sets[i]->layout->nb; ++k)
          if (is_dynamic(sets[i]->layout->b[k].type)) count += sets[i]->layout->b[k].count;
        for (uint32_t k = 0; k < count && used < c->b; ++k, ++used)
          if (k < 8) offsets[c->a + i][k] = dyn[used];
      }
      if (c->d == BP_GRAPHICS) x->dirty_state = true;
      break;
    }
    case C_DISPATCH:
      do_dispatch(x, (uint32_t)c->a, (uint32_t)c->b, (uint32_t)c->c);
      break;
    case C_DISPATCH_INDIRECT: {
      /* (the group counts are read from the buffer's memory: what the commands before have left there) */
      Buf *b = (Buf *)(uintptr_t)c->a;
      if (!b || !b->mem || c->b > b->size || b->size - c->b < 12) break;
      flush(x);
      uint32_t g[3];
      memcpy(g, b->mem->data + b->off + c->b, 12);
      do_dispatch(x, g[0], g[1], g[2]);
      break;
    }
    case C_PUSH:
      if (c->a + c->n <= sizeof x->push) memcpy(x->push + c->a, c->p, c->n);
      x->dirty_state = true;
      break;
    case C_VIEWPORT: {
      const VkViewport *v = c->p;
      for (uint32_t i = 0; i < c->n && c->a + i < 16; ++i) x->vp[c->a + i] = v[i], x->vp_set[c->a + i] = true;
      if (c->a + c->n > x->vp_high) x->vp_high = c->a + c->n;
      break;
    }
    case C_SCISSOR: {
      const VkRect2D *r = c->p;
      for (uint32_t i = 0; i < c->n && c->a + i < 16; ++i) x->sc[c->a + i] = r[i], x->sc_set[c->a + i] = true;
      if (c->a + c->n > x->sc_high) x->sc_high = c->a + c->n;
      break;
    }
    case C_SET_LINE_WIDTH:
      memcpy(&x->line_width, &c->a, 4), x->line_width_set = true;
      break;
    case C_SET_DEPTH_BIAS:
      memcpy(&x->depth_bias_constant, &c->a, 4), memcpy(&x->depth_bias_clamp, &c->b, 4), memcpy(&x->depth_bias_slope, &c->c, 4), x->depth_bias_set = true;
      break;
    case C_SET_BLEND_CONSTANTS:
      memcpy(x->blend_constants, c->p, sizeof x->blend_constants), x->blend_constants_set = true;
      break;
    case C_SET_DEPTH_BOUNDS:
      memcpy(&x->depth_bounds_min, &c->a, 4), memcpy(&x->depth_bounds_max, &c->b, 4), x->depth_bounds_set = true;
      break;
    case C_SET_STENCIL: {
      uint32_t faces = (uint32_t)c->a, value = (uint32_t)c->b, kind = (uint32_t)c->c;
      for (uint32_t face = 0; face < 2; ++face)
        if (faces & (face == 0 ? VK_STENCIL_FACE_FRONT_BIT : VK_STENCIL_FACE_BACK_BIT)) {
          if (kind == 0) x->stencil_compare_mask[face] = value, x->stencil_compare_set[face] = true;
          else if (kind == 1) x->stencil_write_mask[face] = value, x->stencil_write_set[face] = true;
          else x->stencil_reference[face] = value, x->stencil_reference_set[face] = true;
        }
      break;
    }
    case C_SET_EVENT: {
      bool reopen = x->stream_open;
      if (reopen) end_stream_pass(x);
      flush(x);
      if (c->a) *(uint32_t *)(uintptr_t)c->a = 1;
      if (reopen && x->rp) begin_stream_pass(x);
      break;
    }
    case C_RESET_EVENT: {
      bool reopen = x->stream_open;
      if (reopen) end_stream_pass(x);
      flush(x);
      if (c->a) *(uint32_t *)(uintptr_t)c->a = 0;
      if (reopen && x->rp) begin_stream_pass(x);
      break;
    }
    case C_WAIT_EVENTS: {
      bool reopen = x->stream_open;
      if (reopen) end_stream_pass(x);
      flush(x);
      VkEvent *events = c->p;
      for (uint32_t i = 0; i < c->n; ++i)
        if (events[i]) while (!__atomic_load_n((uint32_t *)events[i], __ATOMIC_ACQUIRE)) vk_os_sleep_ns(1000);
      if (reopen && x->rp) begin_stream_pass(x);
      break;
    }
    case C_DRAW:
      do_draw(x, (uint32_t)c->a, (uint32_t)c->b, (uint32_t)c->c, 0, (uint32_t)c->d, false);
      break;
    case C_DRAW_INDEXED:
      do_draw(x, (uint32_t)c->a, (uint32_t)c->b, (uint32_t)c->c, (int)(uint32_t)c->d, (uint32_t)c->e, true);
      break;
    case C_DRAW_INDIRECT:
      exec_indirect_draw(x, c, false);
      break;
    case C_DRAW_INDEXED_INDIRECT:
      exec_indirect_draw(x, c, true);
      break;
    case C_DRAW_INDIRECT_COUNT:
      exec_indirect_draw_count(x, c, false);
      break;
    case C_DRAW_INDEXED_INDIRECT_COUNT:
      exec_indirect_draw_count(x, c, true);
      break;
    case C_BEGIN_QUERY: {
      QueryPool *p = (QueryPool *)(uintptr_t)c->a;
      const uint32_t q = (uint32_t)c->b;
      if (!p || p->type == VK_QUERY_TYPE_TIMESTAMP || q >= p->count) break;
      bool open = false;
      for (uint32_t i = 0; i < x->nactive_q; ++i)
        if (x->active_q[i].pool == p && x->active_q[i].query == q) open = true;
      if (open) break;      /* (a query begun again while open: nothing to do) */
      /* The kernel takes kMaxOcclusionQueries BeginQuery packets in a stream: flush before the limit. (flush re-begins the open queries, adding them to the new stream.) */
      if (x->queries_in_stream + x->nactive_q + 8 >= 200) flush(x);
      if (x->queries_in_stream >= 250 || x->nactive_q >= 64) {
        if (!x->error) x->error = VK_ERROR_FEATURE_NOT_PRESENT;
        break;
      }
      if (x->nactive_q == x->cap_active_q) {
        uint32_t ncap = x->cap_active_q ? x->cap_active_q * 2 : 16;
        if (ncap > 64) ncap = 64;
        ActiveQuery *grown = vk_alloc(sizeof(ActiveQuery) * ncap);
        if (!grown) {
          if (!x->error) x->error = VK_ERROR_OUT_OF_HOST_MEMORY;
          break;
        }
        if (x->active_q) memcpy(grown, x->active_q, sizeof(ActiveQuery) * x->nactive_q);
        vk_free(x->active_q);
        x->active_q = grown, x->cap_active_q = ncap;
      }
      int idx = alloc_index(x, p->alloc);
      if (idx < 0) {
        if (!x->error) x->error = VK_ERROR_FEATURE_NOT_PRESENT;
        break;
      }
      ActiveQuery aq;
      aq.pool = p, aq.query = q, aq.kind = p->type == VK_QUERY_TYPE_PIPELINE_STATISTICS ? 11u : 0u, aq.offset = q * p->stride;
      uint32_t w[3] = {(uint32_t)idx, aq.offset, aq.kind};
      if (!packet(x, OP_BEGIN_QUERY, w, 3)) {
        x->failed = true;
        break;
      }
      ++x->queries_in_stream;
      x->active_q[x->nactive_q++] = aq;
      break;
    }
    case C_END_QUERY: {
      QueryPool *p = (QueryPool *)(uintptr_t)c->a;
      const uint32_t q = (uint32_t)c->b;
      if (!p || q >= p->count) break;
      uint32_t found = 0xFFFFFFFFu;
      for (uint32_t i = 0; i < x->nactive_q; ++i)
        if (x->active_q[i].pool == p && x->active_q[i].query == q) found = i;
      if (found == 0xFFFFFFFFu) break;      /* (a query that was not begun: nothing was counted) */
      ActiveQuery aq = x->active_q[found];
      int idx = alloc_index(x, p->alloc);
      if (idx < 0) {
        if (!x->error) x->error = VK_ERROR_FEATURE_NOT_PRESENT;
        break;
      }
      uint32_t w[2] = {(uint32_t)idx, aq.offset};
      if (!packet(x, OP_END_QUERY, w, 2)) {
        x->failed = true;
        break;
      }
      p->available[q] = 1;
      x->active_q[found] = x->active_q[--x->nactive_q];
      break;
    }
    case C_COPY_BUF: {
      flush(x);
      Buf *src = (Buf *)(uintptr_t)c->a, *dst = (Buf *)(uintptr_t)c->b;
      const VkBufferCopy *r = c->p;
      if (!src->mem || !dst->mem) break;
      for (uint32_t i = 0; i < c->n; ++i)
        if (r[i].srcOffset + r[i].size <= src->size && r[i].dstOffset + r[i].size <= dst->size) memmove(dst->mem->data + dst->off + r[i].dstOffset, src->mem->data + src->off + r[i].srcOffset, (size_t)r[i].size);
      ++dst->mem->version;
      break;
    }
    case C_COPY_BUF2IMG: case C_COPY_IMG2BUF: {
      flush(x);
      bool to_image = c->op == C_COPY_BUF2IMG;
      Buf *buf = (Buf *)(uintptr_t)(to_image ? c->a : c->b);
      Img *img = (Img *)(uintptr_t)(to_image ? c->b : c->a);
      for (uint32_t i = 0; i < c->n; ++i) copy_buffer_image(x, &((const VkBufferImageCopy *)c->p)[i], buf, img, to_image);
      if (to_image) image_sync_down(img);
      break;
    }
    case C_COPY_IMG: {
      flush(x);
      for (uint32_t i = 0; i < c->n; ++i) exec_copy_image(&((const VkImageCopy *)c->p)[i], (Img *)(uintptr_t)c->a, (Img *)(uintptr_t)c->b);
      break;
    }
    case C_BLIT: {
      flush(x);
      for (uint32_t i = 0; i < c->n; ++i) exec_blit(&((const VkImageBlit *)c->p)[i], (Img *)(uintptr_t)c->a, (Img *)(uintptr_t)c->b, (VkFilter)c->d);
      break;
    }
    case C_RESOLVE: {
      Img *src = (Img *)(uintptr_t)c->a, *dst = (Img *)(uintptr_t)c->b;
      const VkImageResolve *regions = c->p;
      bool whole = c->n == 1 && regions[0].srcOffset.x == 0 && regions[0].srcOffset.y == 0 && regions[0].srcOffset.z == 0 && regions[0].dstOffset.x == 0 && regions[0].dstOffset.y == 0 &&
                   regions[0].dstOffset.z == 0 && regions[0].srcSubresource.mipLevel == 0 && regions[0].dstSubresource.mipLevel == 0 && regions[0].srcSubresource.baseArrayLayer == 0 &&
                   regions[0].dstSubresource.baseArrayLayer == 0 && regions[0].srcSubresource.layerCount == 1 && regions[0].dstSubresource.layerCount == 1 && regions[0].extent.width == src->w &&
                   regions[0].extent.height == src->h && regions[0].extent.width == dst->w && regions[0].extent.height == dst->h;
      if (whole) {
        int di = alloc_index(x, dst->alloc), si = alloc_index(x, src->alloc);
        if (di >= 0 && si >= 0) {
          uint32_t payload[2] = {(uint32_t)di, (uint32_t)si};
          packet(x, OP_RESOLVE, payload, 2);
          flush(x);
          dst->gpu_written = true;
          break;
        }
      }
      if (src->is_depth || dst->is_depth) {
        if (!x->error) x->error = VK_ERROR_FEATURE_NOT_PRESENT;
        break;
      }
      flush(x);
      for (uint32_t i = 0; i < c->n; ++i) exec_resolve_region(&regions[i], src, dst);
      break;
    }
    case C_CLEAR_COLOR: {
      Img *img = (Img *)(uintptr_t)c->a;
      const VkImageSubresourceRange *ranges = (const VkImageSubresourceRange *)((const uint8_t *)c->p + sizeof(VkClearColorValue));
      if (gpu_clear_color(x, img, c->p, ranges, c->n)) break;
      flush(x);
      exec_clear_color(img, c->p, c->n);
      break;
    }
    case C_CLEAR_DS: {
      /* A depth image has no CPU view: a pass for each requested level and layer range clears it. */
      Img *img = (Img *)(uintptr_t)c->a;
      const VkClearDepthStencilValue *v = c->p;
      const VkImageSubresourceRange *ranges = (const VkImageSubresourceRange *)((const uint8_t *)c->p + sizeof(VkClearDepthStencilValue));
      int idx = alloc_index(x, img->alloc);
      if (idx < 0) break;
      uint32_t total_layers = img->kind == 1 ? img->depth : img->kind == 3 ? 6 : img->kind == 2 ? img->layers : 1;
      for (uint32_t r = 0; r < c->n; ++r) {
        uint32_t levels = ranges[r].levelCount == VK_REMAINING_MIP_LEVELS ? img->mips - ranges[r].baseMipLevel : ranges[r].levelCount;
        uint32_t first_layer = ranges[r].baseArrayLayer;
        uint32_t layer_count = ranges[r].layerCount == VK_REMAINING_ARRAY_LAYERS ? total_layers - first_layer : ranges[r].layerCount;
        if (first_layer >= total_layers) continue;
        if (layer_count > total_layers - first_layer) layer_count = total_layers - first_layer;
        for (uint32_t l = ranges[r].baseMipLevel; l < ranges[r].baseMipLevel + levels && l < img->mips; ++l) {
          bool layered = img->kind != 0 || layer_count > 1 || first_layer != 0;
          bool leveled = l != 0 || img->mips > 1;
          if (layered && !(x->caps->features2 & FEAT2_LAYERED_TARGETS)) { if (!x->error) x->error = VK_ERROR_FEATURE_NOT_PRESENT; continue; }
          if (leveled && !(x->caps->features2 & FEAT2_MIPMAPPED_LAYERS)) { if (!x->error) x->error = VK_ERROR_FEATURE_NOT_PRESENT; continue; }
          uint32_t payload[24];
          uint32_t n = 0;
          payload[n++] = NO_ALLOC, payload[n++] = (uint32_t)idx, payload[n++] = 6 | (layered ? 8u : 0u) | (leveled ? 16u : 0u);
          for (int k = 0; k < 4; ++k) payload[n++] = 0;
          payload[n++] = fbits(v->depth), payload[n++] = v->stencil;
          if (layered) {
            payload[n++] = 0, payload[n++] = 1;
            payload[n++] = first_layer, payload[n++] = layer_count;
          }
          if (leveled) {
            payload[n++] = 0;
            payload[n++] = l;
          }
          packet(x, OP_BEGIN_PASS, payload, n);
          packet(x, OP_END_PASS, NULL, 0);
        }
      }
      img->gpu_written = true;
      flush(x);
      break;
    }
    case C_CLEAR_ATT: {
      if (!x->rp || !x->fb) break;
      const VkClearAttachment *a = c->p;
      const VkClearRect *rects = (const VkClearRect *)((const uint8_t *)c->p + sizeof(VkClearAttachment) * c->n);
      const Subpass *sp = &x->rp->sub[x->subpass];
      end_stream_pass(x);
      flush(x);
      for (uint32_t i = 0; i < c->n; ++i) {
        for (uint32_t ri = 0; ri < c->a; ++ri) {
          const VkRect2D *rect = &rects[ri].rect;
          if (rect->extent.width == 0 || rect->extent.height == 0) continue;
          uint32_t first_layer = rects[ri].baseArrayLayer, layer_count = rects[ri].layerCount;
          if (a[i].aspectMask & VK_IMAGE_ASPECT_COLOR_BIT) {
            if (a[i].colorAttachment >= sp->ncolor) continue;
            uint32_t att = sp->color[a[i].colorAttachment];
            if (att >= x->fb->nview) continue;
            View *view = x->fb->view[att];
            Img *img = view->img;
            if (img->is_depth) continue;
            uint8_t pixel[16];
            clear_pixel(img, &a[i].clearValue.color, pixel);
            uint32_t lw = level_extent(img->w, view->base_mip), lh = level_extent(img->h, view->base_mip);
            uint32_t pitch;
            uint8_t *base = kmt_lock(img->dev, img->alloc, view->base_mip, 0);
            if (!base) { if (!x->error) x->error = VK_ERROR_FEATURE_NOT_PRESENT; continue; }
            pitch = lw * img->bpp;
            uint32_t total_layers = img->kind == 1 ? img->depth : img->kind == 3 ? 6 : img->kind == 2 ? img->layers : 1;
            for (uint32_t ly = 0; ly < layer_count; ++ly) {
              uint32_t layer = view->base_layer + first_layer + ly;
              if (layer >= total_layers) break;
              for (uint32_t y = 0; y < rect->extent.height; ++y) {
                int iy = rect->offset.y + (int)y;
                if (iy < 0 || (uint32_t)iy >= lh) continue;
                for (uint32_t xx = 0; xx < rect->extent.width; ++xx) {
                  int ix = rect->offset.x + (int)xx;
                  if (ix < 0 || (uint32_t)ix >= lw) continue;
                  uint8_t *px = base + (uint64_t)layer * lh * pitch + (uint64_t)iy * pitch + (uint64_t)ix * img->bpp;
                  memcpy(px, pixel, img->bpp);
                }
              }
            }
            kmt_unlock(img->dev, img->alloc);
            img->gpu_written = true;
          }
          if ((a[i].aspectMask & (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT)) && sp->depth != 0xFFFFFFFFu && sp->depth < x->fb->nview) {
            View *view = x->fb->view[sp->depth];
            Img *img = view->img;
            if (!img->is_depth) continue;
            uint32_t lw = level_extent(img->w, view->base_mip), lh = level_extent(img->h, view->base_mip);
            uint8_t *base = kmt_lock(img->dev, img->alloc, view->base_mip, 0);
            if (!base) { if (!x->error) x->error = VK_ERROR_FEATURE_NOT_PRESENT; continue; }
            uint32_t pitch = lw * img->bpp;
            uint32_t total_layers = img->kind == 1 ? img->depth : img->kind == 3 ? 6 : img->kind == 2 ? img->layers : 1;
            for (uint32_t ly = 0; ly < layer_count; ++ly) {
              uint32_t layer = view->base_layer + first_layer + ly;
              if (layer >= total_layers) break;
              for (uint32_t y = 0; y < rect->extent.height; ++y) {
                int iy = rect->offset.y + (int)y;
                if (iy < 0 || (uint32_t)iy >= lh) continue;
                for (uint32_t xx = 0; xx < rect->extent.width; ++xx) {
                  int ix = rect->offset.x + (int)xx;
                  if (ix < 0 || (uint32_t)ix >= lw) continue;
                  uint8_t *px = base + (uint64_t)layer * lh * pitch + (uint64_t)iy * pitch + (uint64_t)ix * img->bpp;
                  if (img->dfmt == DF_D32F) {
                    if (a[i].aspectMask & VK_IMAGE_ASPECT_DEPTH_BIT) memcpy(px, &a[i].clearValue.depthStencil.depth, 4);
                  } else if (img->dfmt == DF_D24S8) {
                    uint32_t depth_bits = a[i].clearValue.depthStencil.depth <= 0 ? 0 : a[i].clearValue.depthStencil.depth >= 1 ? 0xFFFFFFu : (uint32_t)(a[i].clearValue.depthStencil.depth * 16777215.0f + 0.5f);
                    uint32_t v = depth_bits | ((uint32_t)(a[i].clearValue.depthStencil.stencil & 0xFF) << 24);
                    memcpy(px, &v, 4);
                  }
                }
              }
            }
            kmt_unlock(img->dev, img->alloc);
            img->gpu_written = true;
          }
        }
      }
      begin_stream_pass(x);
      break;
    }
    case C_FILL: {
      Buf *b = (Buf *)(uintptr_t)c->a;
      if (!b->mem || c->b >= b->size) break;
      uint64_t n = c->c == VK_WHOLE_SIZE ? b->size - c->b : MIN(c->c, b->size - c->b);
      uint32_t v = (uint32_t)c->d;
      for (uint64_t i = 0; i + 4 <= n; i += 4) memcpy(b->mem->data + b->off + c->b + i, &v, 4);
      ++b->mem->version;
      break;
    }
    case C_UPDATE: {
      Buf *b = (Buf *)(uintptr_t)c->a;
      if (!b->mem || c->b + c->c > b->size) break;
      memcpy(b->mem->data + b->off + c->b, c->p, (size_t)c->c);
      ++b->mem->version;
      break;
    }
    case C_EXEC:
      run_cmds(x, (CmdBuf *)(uintptr_t)c->a);
      break;
    case C_RESET_QUERIES: {
      QueryPool *p = (QueryPool *)(uintptr_t)c->a;
      if (p && c->b <= p->count && c->c <= p->count - c->b)
        for (uint64_t q = c->b; q < c->b + c->c; ++q) p->available[q] = 0;
      break;
    }
    case C_TIMESTAMP: {
      /* (inside a pass the stream is still being written: the time is when the draws before it have been sent, not run) */
      QueryPool *p = (QueryPool *)(uintptr_t)c->a;
      if (!x->stream_open) flush(x);
      if (p && p->type == VK_QUERY_TYPE_TIMESTAMP && c->b < p->count) p->value[c->b] = now_ns(), p->available[c->b] = 1;
      break;
    }
    case C_COPY_QUERIES: {
      QueryPool *p = (QueryPool *)(uintptr_t)c->a;
      Buf *b = c->p ? *(Buf **)c->p : NULL;
      flush(x);
      if (!p || !b || !b->mem || c->d >= b->size || c->b > p->count || c->c > p->count - c->b) break;
      query_results(p, (uint32_t)c->b, (uint32_t)c->c, b->mem->data + b->off + c->d, b->size - c->d, c->e, (VkQueryResultFlags)c->n);
      ++b->mem->version;
      break;
    }
    default: break;
  }
  (void)d;
}

static void run_cmds(Exec *x, CmdBuf *cb) {
  for (uint32_t i = 0; i < cb->n; ++i) exec_one(x, &cb->cmds[i]);
}

static VkResult submit_cmdbuf(Device *d, CmdBuf *cb) {
  if (cb->failed) return VK_ERROR_OUT_OF_HOST_MEMORY;
  if (cb->error != VK_SUCCESS) return cb->error;
  Exec *x = vk_alloc(sizeof(Exec));
  if (!x) return VK_ERROR_OUT_OF_HOST_MEMORY;
  x->d = d, x->caps = &d->pd->caps;
  x->dirty_pipe = x->dirty_state = true;
  x->topology_sent = 0xFFFFFFFFu;
  x->finishing = false;
  run_cmds(x, cb);
  x->finishing = true;      /* (queries left open end in the last stream but are not begun again) */
  end_stream_pass(x);
  flush(x);
  for (uint32_t i = 0; i < x->ntemps; ++i) kmt_free(d, x->temps[i]);
  vk_free(x->active_q);
  VkResult result = cb->error != VK_SUCCESS ? cb->error : x->error != VK_SUCCESS ? x->error : (x->failed || cb->failed) ? VK_ERROR_DEVICE_LOST : VK_SUCCESS;
  vk_free(x);
  return result;
}

VKAPI VkResult VKAPI_CALL vkQueueSubmit(VkQueue queue, uint32_t count, const VkSubmitInfo *submits, VkFence fence) {
  Queue *q = (Queue *)queue;
  VkResult result = VK_SUCCESS;
  ++g_submission;   /* (what the program wrote into mapped memory up to now is seen by these commands) */
  for (uint32_t i = 0; i < count && result == VK_SUCCESS; ++i)
    for (uint32_t k = 0; k < submits[i].commandBufferCount && result == VK_SUCCESS; ++k) result = submit_cmdbuf(q->dev, (CmdBuf *)submits[i].pCommandBuffers[k]);
  if (fence) ((Fence *)fence)->signaled = true;
  return result;
}
