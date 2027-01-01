/* Ranked's pages over the picture (gpu_set.c, gpu_set_pictures.c; what they draw in a frame: ovl_draw.h). Included by nvn_vk_draw.c after
 * nvn_vk_menu.c, whose pipeline, shaders and swapchain views it uses: render thread only, inside the present's command buffer.
 *
 * overlay_draw calls set_vk_draw first, so the keyboard and the settings menu are over the pages. As menu_vk_draw: the swapchain
 * image comes in TRANSFER_DST and goes back in it, with a dynamic-rendering pass that loads the game's picture in between. Three lists
 * of triangles: the parts of the page's one picture under the shapes, the shapes (one white texel), the parts over them.
 *
 * The picture is large (2025 x 2941 for a 1080p window) and most of its versions differ in a few places from the one before: then only those go
 * to the card (ovl_changed), all in one copy. One that comes soon (`warm`) goes a piece a frame into the second image, which then
 * becomes the first. An image, its sets and a whole picture's staging buffer are destroyed MU_RING + 1 presents after their last use.
 * Nothing of this runs, and nothing is made, unless ranked sets are on or SSBU_SET_PAGE_TEST=1 (ovl_on). */
#include "ovl_draw.h"

enum { SV_WARM_BYTES = 4 << 20, SV_OLD = 24, SV_SETS = 2 * (SV_OLD + 2) + 1 };
typedef struct {
    VkImage img; VMem mem; VkImageView view[2]; VkDescriptorSet set[2];   /* [1]: for an SRGB window, as the menu's Kirby has them */
    unsigned w, h, version, rows;                  /* rows: so many from the top are there */
    int filled;                                    /* it has been written to: its layout is SHADER_READ_ONLY, not UNDEFINED */
} SvPic;
static struct {
    int ready, too_large;
    VkDescriptorPool pool; VkSampler sampler; VkDescriptorSet white_set; VkImage white; VMem white_mem; VkImageView white_view;
    SvPic now, warm;
    struct { SvPic pic; VkBuffer buf; VMem buf_mem; LONG64 at; } old[SV_OLD]; int nold;   /* to be destroyed: a picture, or a buffer */
    LONG64 present;                                /* counts them: a ring slot is written again MU_RING presents later */
    VkBuffer vb[MU_RING], part[MU_RING]; VMem vbm[MU_RING], partm[MU_RING]; uint64_t vcap[MU_RING], pcap[MU_RING];
} g_sv;

static void sv_destroy(int i) {
    SvPic *p = &g_sv.old[i].pic;
    if (p->img) {
        VKC(vkFreeDescriptorSets(V.device, g_sv.pool, 2, p->set));
        for (int k = 0; k < 2; k++) vkDestroyImageView(V.device, p->view[k], NULL);
        vkDestroyImage(V.device, p->img, NULL);
        vmem_free(p->mem);
    }
    if (g_sv.old[i].buf) { vkDestroyBuffer(V.device, g_sv.old[i].buf, NULL); vmem_free(g_sv.old[i].buf_mem); }
    g_sv.old[i] = g_sv.old[--g_sv.nold];
}
/* What the card may still read, or this frame's own commands: destroyed later. Never waits, but for a list that is full of this many */
static void sv_retire(SvPic *p, VkBuffer buf, VMem buf_mem) {
    if (g_sv.nold == SV_OLD) {                     /* the oldest: not of this frame, unless a frame retires as many as there is room for (five at most) */
        int first = 0;
        for (int i = 1; i < g_sv.nold; i++) if (g_sv.old[i].at < g_sv.old[first].at) first = i;
        vkQueueWaitIdle_();
        sv_destroy(first);
    }
    memset(&g_sv.old[g_sv.nold], 0, sizeof g_sv.old[0]);
    if (p) { g_sv.old[g_sv.nold].pic = *p; memset(p, 0, sizeof *p); }
    g_sv.old[g_sv.nold].buf = buf; g_sv.old[g_sv.nold].buf_mem = buf_mem;
    g_sv.old[g_sv.nold++].at = g_sv.present;
}
static void sv_sweep(void) { for (int i = g_sv.nold - 1; i >= 0; i--) if (g_sv.present - g_sv.old[i].at > MU_RING + 1) sv_destroy(i); }

static VkImage sv_image(unsigned w, unsigned h, VMem *mem) {
    VkImageCreateInfo ci = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    VkMemoryRequirements rq;
    VkImage img;
    ci.flags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
    ci.imageType = VK_IMAGE_TYPE_2D; ci.format = VK_FORMAT_R8G8B8A8_UNORM; ci.extent.width = w; ci.extent.height = h; ci.extent.depth = 1;
    ci.mipLevels = 1; ci.arrayLayers = 1; ci.samples = VK_SAMPLE_COUNT_1_BIT; ci.tiling = VK_IMAGE_TILING_OPTIMAL;
    ci.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT; ci.sharingMode = VK_SHARING_MODE_EXCLUSIVE; ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    VKC(vkCreateImage(V.device, &ci, NULL, &img));
    vkGetImageMemoryRequirements(V.device, img, &rq);
    *mem = vmem_alloc(rq, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0);
    VKC(vkBindImageMemory(V.device, img, mem->mem, mem->off));
    return img;
}
static VkImageView sv_view(VkImage img, VkFormat fmt) {
    VkImageViewCreateInfo vi = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    VkImageView view;
    vi.image = img; vi.viewType = VK_IMAGE_VIEW_TYPE_2D; vi.format = fmt;
    vi.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT; vi.subresourceRange.levelCount = 1; vi.subresourceRange.layerCount = 1;
    VKC(vkCreateImageView(V.device, &vi, NULL, &view));
    return view;
}
static VkDescriptorSet sv_set(VkImageView view) {
    VkDescriptorSet set;
    VkDescriptorSetAllocateInfo ai = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    ai.descriptorPool = g_sv.pool; ai.descriptorSetCount = 1; ai.pSetLayouts = &g_mu.dsl;
    VKC(vkAllocateDescriptorSets(V.device, &ai, &set));
    VkDescriptorImageInfo ii = {g_sv.sampler, view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkWriteDescriptorSet wr = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    wr.dstSet = set; wr.descriptorCount = 1; wr.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; wr.pImageInfo = &ii;
    vkUpdateDescriptorSets(V.device, 1, &wr, 0, NULL);
    return set;
}
static void sv_make(void) {                        /* once (after mu_pipeline: the menu's set layout) */
    if (g_sv.ready) return;
    VkDescriptorPoolSize ps = {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, SV_SETS};
    VkDescriptorPoolCreateInfo pi = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pi.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT; pi.maxSets = SV_SETS; pi.poolSizeCount = 1; pi.pPoolSizes = &ps;
    VKC(vkCreateDescriptorPool(V.device, &pi, NULL, &g_sv.pool));
    VkSamplerCreateInfo si = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    si.magFilter = si.minFilter = VK_FILTER_LINEAR; si.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE; si.maxLod = 0.25f;
    VKC(vkCreateSampler(V.device, &si, NULL, &g_sv.sampler));
    VkImageSubresourceRange sr = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkClearColorValue one = {{1, 1, 1, 1}};
    g_sv.white = sv_image(1, 1, &g_sv.white_mem);
    image_barrier(g_sv.white, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    vkCmdClearColorImage(R.cmd, g_sv.white, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &one, 1, &sr);
    image_barrier(g_sv.white, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    g_sv.white_view = sv_view(g_sv.white, VK_FORMAT_R8G8B8A8_UNORM);
    g_sv.white_set = sv_set(g_sv.white_view);
    g_sv.ready = 1;
    printf("[set] the pages' drawing is ready (window format %d)\n", (int)V.format.format);
}
/* A ring slot's buffer with room for `need` bytes: the one there was, when too small, goes later (mu_buf would wait for the card) */
static void sv_buf(VkBuffer *b, VMem *m, uint64_t *cap, uint64_t need, VkFlags usage) {
    if (*b && *cap >= need) return;
    if (*b) sv_retire(NULL, *b, *m);
    *cap = need < 256u << 10 ? 256u << 10 : need < 1u << 20 ? need + need / 2 : need;
    *b = vbuf_new(*cap, usage, m);
}
/* The parts of q's pixels, packed one after another, into p's image */
static void sv_copy(SvPic *p, const OvlPicture *q, const OvlPart *part, int n, int slot) {
    VkBufferImageCopy cp[OVL_IMAGE_CHANGES];
    uint64_t need = 0;
    if (n < 1 || n > OVL_IMAGE_CHANGES) return;
    memset(cp, 0, sizeof cp);
    for (int i = 0; i < n; i++) {
        cp[i].bufferOffset = need;
        cp[i].imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT; cp[i].imageSubresource.layerCount = 1;
        cp[i].imageOffset.x = (int32_t)part[i].x; cp[i].imageOffset.y = (int32_t)part[i].y;
        cp[i].imageExtent.width = part[i].w; cp[i].imageExtent.height = part[i].h; cp[i].imageExtent.depth = 1;
        need += (uint64_t)part[i].w * part[i].h * 4;
    }
    VkBuffer buf;
    VMem mem;
    int own = need > SV_WARM_BYTES;                /* a large picture whole: a buffer of its own, not one in each slot of the ring */
    if (own) buf = vbuf_new(need, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, &mem);
    else { sv_buf(&g_sv.part[slot], &g_sv.partm[slot], &g_sv.pcap[slot], need, VK_BUFFER_USAGE_TRANSFER_SRC_BIT); buf = g_sv.part[slot]; mem = g_sv.partm[slot]; }
    unsigned char *to = mem.map;
    for (int i = 0; i < n; i++) {
        const unsigned char *from = q->rgba + ((size_t)part[i].y * q->w + part[i].x) * 4;
        size_t row = (size_t)part[i].w * 4;
        if (part[i].w == q->w) { memcpy(to, from, row * part[i].h); to += row * part[i].h; }
        else for (unsigned y = 0; y < part[i].h; y++, from += (size_t)q->w * 4, to += row) memcpy(to, from, row);
    }
    CKPT_OP("ranked page upload (image, parts, bytes)", p->img, n, need, 0);
    image_barrier(p->img, VK_IMAGE_ASPECT_COLOR_BIT, p->filled ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    vkCmdCopyBufferToImage(R.cmd, buf, p->img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, (uint32_t)n, cp);
    image_barrier(p->img, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    p->filled = 1;
    if (own) sv_retire(NULL, buf, mem);
}
/* p comes to be q: by its changed parts when p is the version before it, else in a new image; whole now, or (piece) its next rows.
 * 1: something was sent. One frame sends one thing with a slot's buffer: sv_bring is called once with each slot */
static int sv_bring(SvPic *p, const OvlPicture *q, int piece, int slot) {
    if (p->img && (p->version != q->version || p->w != q->w || p->h != q->h)) {
        const OvlPart *part;
        int n = p->rows == p->h ? ovl_changed(q, p->version, p->w, p->h, &part) : 0;
        if (n) { sv_copy(p, q, part, n, slot); p->version = q->version; return 1; }
        sv_retire(p, NULL, g_sv.white_mem);        /* (no buffer: the memory isn't looked at) */
    }
    if (!p->img) {
        p->img = sv_image(q->w, q->h, &p->mem);
        p->view[0] = sv_view(p->img, VK_FORMAT_R8G8B8A8_UNORM); p->view[1] = sv_view(p->img, VK_FORMAT_R8G8B8A8_SRGB);
        for (int k = 0; k < 2; k++) p->set[k] = sv_set(p->view[k]);
        p->w = q->w; p->h = q->h; p->version = q->version; p->rows = 0; p->filled = 0;
    }
    if (p->rows >= p->h) return 0;
    unsigned rows = SV_WARM_BYTES / (p->w * 4), left = p->h - p->rows;
    if (!rows) rows = 1;
    if (!piece || rows > left) rows = left;
    OvlPart all = {0, p->rows, p->w, rows};
    sv_copy(p, q, &all, 1, slot);
    p->rows += rows;
    return 1;
}
static int sv_fits(const OvlPicture *q) {
    uint32_t most = V.props.limits.maxImageDimension2D;
    if (!q->rgba || !q->w || !q->h) return 0;
    if (q->w <= most && q->h <= most) return 1;
    if (!g_sv.too_large++) printf("[set] a page's picture (%u x %u) is larger than this card's images can be (%u): it isn't drawn\n", q->w, q->h, (unsigned)most);
    return 0;
}
static void sv_list(const VkDescriptorSet *set, unsigned first, unsigned n) {
    if (!n) return;
    vkCmdBindDescriptorSets(R.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, g_mu.layout, 0, 1, set, 0, NULL);
    vkCmdDraw(R.cmd, n, 1, first, 0);
}
static void set_vk_draw(uint32_t index) {
    if (g_mu.failed || !ovl_on()) return;
    if (g_ovl.screen || g_ovl.thick >= 8) return;  /* a loading or a progress picture, not the game's (thinner: a bar over the game's, which stays over ours) */
    int W = (int)V.extent.width, H = (int)V.extent.height, x = g_pic[0], y = g_pic[1], w = g_pic[2], h = g_pic[3];
    if (w <= 0 || h <= 0 || x < 0 || y < 0 || x > W - w || y > H - h) { x = y = 0; w = W; h = H; }   /* (none yet, or an older window's) */
    if (w < 16 || h < 16) return;
    OvlFrame f;
    g_sv.present++;
    if (g_sv.nold) sv_sweep();
    if (!ovl_frame((float)w, (float)h, &f)) return;
    mu_pipeline(V.format.format);
    sv_make();
    int slot = (int)(g_sv.present % MU_RING), has = sv_fits(&f.picture), srgb = V.format.format == VK_FORMAT_B8G8R8A8_SRGB || V.format.format == VK_FORMAT_R8G8B8A8_SRGB, sent = 0;
    if (has) {
        const OvlPicture *q = &f.picture;
        if (g_sv.warm.img && g_sv.warm.version == q->version && g_sv.warm.w == q->w && g_sv.warm.h == q->h && g_sv.now.version != q->version) {   /* it has come */
            if (g_sv.now.img) sv_retire(&g_sv.now, NULL, g_sv.white_mem);
            g_sv.now = g_sv.warm;
            memset(&g_sv.warm, 0, sizeof g_sv.warm);
        }
        sent = sv_bring(&g_sv.now, q, 0, slot);
    }
    if (!sent && sv_fits(&f.warm) && !(g_sv.now.img && g_sv.now.version == f.warm.version && g_sv.now.w == f.warm.w && g_sv.now.h == f.warm.h)) sv_bring(&g_sv.warm, &f.warm, 1, slot);
    unsigned under = has ? f.n_under : 0, over = has ? f.n_over : 0, all = under + f.n_quads + over;
    VkImageView view = all ? mu_view(index) : NULL;
    if (!view) return;
    sv_buf(&g_sv.vb[slot], &g_sv.vbm[slot], &g_sv.vcap[slot], (uint64_t)all * sizeof(OvlVertex), VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
    OvlVertex *to = (OvlVertex *)g_sv.vbm[slot].map;
    memcpy(to, f.under, under * sizeof *to);
    memcpy(to + under, f.quads, f.n_quads * sizeof *to);
    memcpy(to + under + f.n_quads, f.over, over * sizeof *to);
    image_barrier(V.images[index], VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    VkRenderingAttachmentInfo ca = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    ca.imageView = view; ca.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL; ca.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD; ca.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    VkRenderingInfo ri = {VK_STRUCTURE_TYPE_RENDERING_INFO};
    ri.renderArea.extent = V.extent; ri.layerCount = 1; ri.colorAttachmentCount = 1; ri.pColorAttachments = &ca;
    CKPT_OP("ranked page pass (swapchain image, index, vertices)", V.images[index], index, all, 0);
    vkCmdBeginRendering(R.cmd, &ri);
    vkCmdBindPipeline(R.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, g_mu.pipe);
    VkDeviceSize zero = 0;
    vkCmdBindVertexBuffers(R.cmd, 0, 1, &g_sv.vb[slot], &zero);
    VkViewport vp = {(float)x, (float)y, (float)w, (float)h, 0, 1};
    VkRect2D sc = {{x, y}, {(uint32_t)w, (uint32_t)h}};
    vkCmdSetViewport(R.cmd, 0, 1, &vp);
    vkCmdSetScissor(R.cmd, 0, 1, &sc);
    float pc[5] = {2.0f / (float)w, 2.0f / (float)h, -1.0f, -1.0f, srgb ? 1.0f : 0.0f};
    vkCmdPushConstants(R.cmd, g_mu.layout, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof pc, pc);
    sv_list(&g_sv.now.set[srgb], 0, under);
    sv_list(&g_sv.white_set, under, f.n_quads);
    sv_list(&g_sv.now.set[srgb], under + f.n_quads, over);
    vkCmdEndRendering(R.cmd);
    image_barrier(V.images[index], VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    R.pipe_bound = NULL; R.dyn_dirty = R.vi_dirty = 1; R.dyn3_dirty = 1;      /* the game's state tracking: nothing of ours stays bound for it */
}
