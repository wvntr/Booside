/* [hotelluigi] ray_tracing = path_tracing | hybrid (or HL_RAY_TRACING=1, EXPERIMENTAL, off by default): hardware ray-traced ambient occlusion,
 * shadows and bounce light.
 * Included at the end of nvn_vk.c. Needs VK_KHR_acceleration_structure, VK_KHR_ray_query and VK_EXT_transform_feedback.
 *
 * LM3 draws a frame as: shadow maps; a pre-pass (depth D24S8 + R32UI + RGBA8UI, about 80 draws); the lights into two
 * R11G11B10F images; its own ambient occlusion at half size (R32F depth, R8 occlusion, blurred down and up); then the
 * material pass, where every draw samples the two light images and that R8 occlusion at unit 2.
 *
 *  geometry: the game places and skins its vertices in its vertex stages, so the host has no triangles. Each pre-pass draw
 *            is noted (rt_record / rt_commit, as the motion vectors' velocity pass notes its draws) and drawn once more with
 *            the game's own vertex stage, translated again with one more output: the position in view space (inverse
 *            projection x gl_Position), caught by transform feedback into one buffer of plain triangles, rasteriser off.
 *  structure: one bottom-level structure over that buffer and a top level with one instance, both built again every frame.
 *  trace:    at the first material draw that samples the game's occlusion image, at that image's size: a ray from the eye
 *            finds the pixel's triangle (its face normal and exact place; where it does not agree with the depth buffer the
 *            visible surface is not in the structure, and the game's own value stays), then `rays` cosine-weighted rays of
 *            `radius`. A depth-aware 5 x 5 blur, and the result is blitted over the game's image: the game's own materials
 *            apply it, to the ambient light only, as they do their own.
 *
 *  shadows:  a shadowed light is one draw of the light pass whose fragment stage looks a shadow map up. Such a stage is translated
 *            again (Stage.rtsh, rt_shadow_text): each lookup's answer is replaced by a mask read at texture unit 31. Before each of
 *            its draws the light's shadow is traced into that mask at the scene's size (rt_light): rays from each pixel in the
 *            light's cone to the light. Where the light is comes from the shadow map's own pass, whose c3 is the light's
 *            view-projection. A light without one that is known (or an orthographic one) reads a 1 x 1 image of 2.0 and keeps
 *            its shadow map.
 *
 *  casters:  what a shadow can come from is what the game's own shadow maps hold: every shadow map's draws are noted like the
 *            pre-pass's and captured in world space (inverse of the draw's c3) into that map's own triangles and bottom level,
 *            placed in the top level by the camera's view matrix. So a caster outside the picture counts. A map's still part,
 *            which the game draws once and then copies, keeps its structure. The shadows' rays see these and the pre-pass
 *            (ray mask 0xff); the occlusion's rays see the pre-pass only (mask 1).
 *  cost:     a light's mask is traced only in the light's part of the picture (its frustum's corners), only where the surface
 *            faces the light, 2 rays a pixel; the light's stage reads it through a 3 x 3 tent, which takes the rays' dither
 *            out of the soft edge. All bottom levels of a frame are built in one call. Measured on an RX 9070 XT at 1080p,
 *            laundry room: casters 0.4 ms, structures 1.8 ms, 7 lights 2.1 ms, occlusion 2.1 ms.
 *
 *  bounce:   one bounce of diffuse light (more over frames), added to the game's diffuse light image (unit 0 of the material
 *            draws; unit 1 is the specular one) before the materials are drawn. See k_gi_trace for what a hit can and cannot
 *            give: the game has no colour for a surface out of the picture.
 *
 *  materials: every captured triangle of the pre-pass carries its texture coordinates (LM3's vertex stages give them in output 9)
 *            and the slot of its mesh's colour texture (LM3's material stages have it at texture unit 3; an sRGB format). The
 *            pre-pass does not bind that texture: a mesh's material draw of the frame before names it (rt_mesh_key, g_rtm).
 *            A ray's hit can so be given its own colour (albedo() of the passes). Used so far only for hits the picture does
 *            not show: they give the picture's average light in their colour, at a quarter (HL_RT_GI_HIDDEN): a guess, until
 *            the lights are known. HL_RT_DEBUG=7 with HL_RT_GIDUMP shows the colour the eye's ray finds.
 *            Not matched yet: characters (Luigi) and some props come out without a material (other stages, or another unit).
 *
 *  lights:   every light of the game's light pass is read from its draw's constants (rt_light_note): spots with their cones,
 *            projected patterns and falloff, points, the wall lamps' ramps. lamps() of the passes gives their light on any
 *            point as the game's own stages would; a hit of a bounce ray that the picture does not show is lit by it, with
 *            a shadow ray to each light the game shadows. Checked against the game's diffuse light image (HL_RT_DEBUG=8 with
 *            HL_RT_LBDUMP, HL_RT_LIGHT_ONLY): the two agree to within a tenth on average in the six rooms looked at.
 *
 * What stands between this and path tracing as the whole lighting: the picture's own direct light is still the game's light
 * pass (the same model as lamps(), with the ray-traced shadow masks: nothing to gain by drawing it twice); the game's ambient
 * term is still under the bounce light (where it comes from is not found: the 2384-byte blocks of the light pass, a box
 * each, are the suspect); the specular light and reflections are the game's; characters have no material yet.
 *
 * shortcut: the pre-pass's triangles and every shadow map that was drawn are built again each frame: the main lobby (627 000
 *   triangles) pays 4.9 ms for it. What does not move could keep its structure.
 * shortcut: casters are captured only while the shadows are on: after F6 turned them on, a map's still part that was drawn
 *   before is missing until the game draws it again (the pre-pass's triangles cover what is in the picture).
 * shortcut: triangle lists only, no tessellated or geometry-stage draws, no vertex stage that samples a texture or reads a
 *   storage buffer, alpha-tested triangles are solid; upgrade when a scene shows the gap (the log line counts what was left out).
 * shortcut: capture pipelines are made on the render thread, RT_PIPES_A_FRAME a frame (a first visit fills in over a few
 *   frames); move to a thread as fsr_mv_thread if the hitch shows.
 * shortcut: everything is built again each frame; static meshes could keep a structure of their own.
 * While the game runs, F6 steps through all three, occlusion only, shadows only, bounce light only, off (rt_mode).
 * TEST switches: HL_RT_AO=0, HL_RT_SHADOWS=0 (what F6 starts from), HL_RT_ALT=<n> (off in every second run of n frames), HL_RT_GI=0, HL_RT_SHADOW_RAYS (2), HL_RT_SHADOW_SOFT (the light's radius, 0.03),
 *   HL_RT_GI_RAYS (2), HL_RT_GI_DIST (8), HL_RT_GI_STRENGTH (1), HL_RT_GI_CLAMP (8 x the picture's average), HL_RT_GI_BLEND (0.05), HL_RT_GI_UNIT (0), HL_RT_GI_HIDDEN (1: the strength of hits out of the picture),
 *   HL_RT_LBDUMP=<run> and HL_RT_LIGHT_ONLY=<i> (rt_gi),
 *   HL_RT_RAYS (8), HL_RT_RADIUS (view units), HL_RT_POWER, HL_RT_DEBUG (1: no fallback to the game's value,
 *   2: the game's own (occlusion and shadows) left of the middle, 3: off but still captured and built, 4: writes how well the two normals agree, 5: face normals only, 6: the bounce light alone in the light image,
 *   7: the colour the eye's ray finds (with HL_RT_GIDUMP), 8: the lamps' light as worked out here in place of the game's diffuse light), HL_RT_DUMP=<run>: that run's images to HL_SHOT_DIR. */

#define RT_PIPES_A_FRAME 4
#define RT_PIPES 11
#define RT_VF 8                                    /* floats a captured vertex: x y z, the draw's culling rule; u v, the material's slot, 0 */
#define RT_LIGHTS 128                              /* lights a frame for the passes */
#define RT_LF 40                                   /* floats a light (rt_light_note) */
#define RT_MATS 256                                /* colour textures a frame (slot 0: none) */
#define RT_KEEP 16                                 /* frames a list written by the CPU stays as it is: the GPU may be as many command buffers behind as are in flight (8), and a stall (fresh stages being made) takes it there: with 4, the GPU read a later frame's textures and instances, hung and was lost */
#define RT_INST 72                                 /* the top level's instances: up to 6 pre-pass buckets (3 static + 3 dynamic) and 64 shadow maps' casters */
static VkPhysicalDeviceAccelerationStructureFeaturesKHR g_rt_as;
static VkPhysicalDeviceRayQueryFeaturesKHR g_rt_rq;
static VkPhysicalDeviceTransformFeedbackFeaturesEXT g_rt_xfb;
static PFN_vkCmdBindTransformFeedbackBuffersEXT rt_BindXfb;
static PFN_vkCmdBeginTransformFeedbackEXT rt_BeginXfb;
static PFN_vkCmdEndTransformFeedbackEXT rt_EndXfb;
static PFN_vkCreateAccelerationStructureKHR rt_CreateAs;
static PFN_vkDestroyAccelerationStructureKHR rt_DestroyAs;
static PFN_vkGetAccelerationStructureBuildSizesKHR rt_AsSizes;
static PFN_vkCmdBuildAccelerationStructuresKHR rt_BuildAs;
static PFN_vkGetAccelerationStructureDeviceAddressKHR rt_AsAddr;
static PFN_vkGetBufferDeviceAddress rt_BufAddr;
static PFN_vkCmdDispatchBase rt_DispatchBase;
static PFN_vkCmdFillBuffer rt_FillBuf;

typedef struct { VkBuffer buf; VkDeviceMemory mem; void *map; uint64_t size, addr; } RtBuf;
typedef struct { uint32_t id; int state; VkPipeline p; } RtPipe;      /* state: 0 free, 1 made, -1 this stage cannot be captured */
static RtPipe g_rtp[4096];                         /* shortcut: never emptied, as g_mvp */
enum { RT_A, RT_B, RT_N };                         /* traced (occlusion, view distance); blurred */
typedef struct { RtBuf vb, as_buf; VkAccelerationStructureKHR as; uint64_t as_addr, scratch; uint32_t room, tris; } RtGeo;      /* triangles (4 floats a vertex) and their bottom level */
struct RtLight;
typedef struct { MvDraw d; float m[16]; struct RtLight *l; uint64_t vkey, sig; uint8_t is_static; } RtDraw;      /* vkey: which mesh (rt_mesh_key); sig/is_static: static world-space cache key */
typedef struct { uint64_t key; Tex *t; LONG64 frame; } RtMat;      /* a mesh's colour texture, as its material draw had it bound */
static RtMat g_rtm[8192];      /* a noted draw; a caster's: m its world from its light's clip space (column major), l its shadow map */
typedef struct { uint64_t sig; LONG64 frame; uint32_t streak; } RtSig;
static RtSig g_rtsig[4096];                        /* stability filter for static world-space geometry caching */
typedef struct { uint64_t addr, size, stamp, hash; LONG64 cool, used; int valid; } RtVbCache;
static RtVbCache g_rtvb[4096];                     /* write-stamp + dirty-cooldown cache for VR_WATCH vertex/index streams */
typedef struct { RtDraw *d; int n, cap; uint32_t verts; } RtList;
/* a shadow map: the view-projection it was drawn with (the game's c3 of that pass: row vectors), the map it is a copy of, and
 * its casters: what its own draws drew, in world space. drawn / alive: the frame it was last drawn in / last drawn, copied from or looked up by a light */
typedef struct RtLight { Tex *t, *src; float vp[16]; float near_d; RtGeo geo; uint32_t verts, pend; int dirty, skip, steady, fast_trace, near_ok; LONG64 drawn, alive; } RtLight;
static RtLight g_rtl[64];                          /* shortcut: by the texture's address, never emptied (64 shadow maps a session); a texture made again at the same address keeps the old camera and casters until its shadow pass runs */
static struct {
    int ext, ok;                                   /* ext: the device was made with the extensions; ok: 0 not set up, 1 ready, -1 cannot run */
    RtList main, cast; LONG64 cast_frame; int open; LONG64 frame;      /* the pre-pass draws of this frame; the draws of the shadow map being drawn; open: the kind of the draw between rt_record and rt_commit */
    RtGeo geo, bvis[2], bback; RtBuf pos_vis, pos_back, em_buf; uint32_t b_off[2], b_cnt[2]; int casters; uint32_t cast_tris;    /* dynamic pre-pass triangles (view space, 3 opaque buckets); casters in TLAS */
    struct { RtGeo bvis[2], bback; RtBuf pos_vis, pos_back; uint32_t b_off[2], b_cnt[2], verts; uint64_t hash; int n, valid, steady, fast_trace, nslot; float split_cam[3]; Tex *slot[RT_MATS]; LONG64 hits, misses, upgrades; } st;
    uint64_t cam_c3_addr;
    uint64_t *cap_off; int *cap_ord, cap_cap;
    Tex *depth, *gbuf, *ao; LONG64 ao_frame, ran;         /* the pre-pass's depth; the game's occlusion image and the frame it was drawn in */
    uint32_t pipes_frame;
    RtBuf tlas_buf, scratch, inst; uint64_t tlas_scratch;
    VkAccelerationStructureKHR tlas;
    VkPipelineLayout cap_pl, pl, split_pl; VkDescriptorSetLayout cap_dl, dl, split_dl; VkPipeline pipe[RT_PIPES]; VkSampler smp, lin;
    /* the bounce light: traced, two histories, blurred (half size); the light image with it added (full size); last frame's finished scene (half size) */
    FImg gi[4], rf[3], pt[3], em, gic, rfc, prev; int gic_new, pt_new, gw, gh, cw, ch, prev_levels; Tex *scene; LONG64 scene_frame, prev_frame, keep_tried, gi_last, gi_runs, rf_runs, pt_runs; int pt_was; float pvp[16];
    FImg img[RT_N]; int w, h;
    /* materials: the colour textures of this frame's captured draws by slot; the set that holds their views (four, one a frame in turn);
       the texture a material draw has at unit 3, between rt_draw and rt_commit; 1 x 1 mid grey for a slot without a texture */
    Tex *slot[RT_MATS]; int nslot; VkDescriptorSetLayout mdl; VkDescriptorPool mpool; VkDescriptorSet mset[RT_KEEP], mset_cur; int mset_idx; VkImageView mset_v[RT_MATS]; VkImageLayout mset_l[RT_MATS]; VkSampler rep; Tex *mat_pending; FImg grey; int mats_known;
    /* the lights of this frame's light pass (rt_light_note), each RT_LF floats: place (view space) and reach; direction and where the falloff starts;
       colour and the cone's outer cosine; the cone's two inner cosines, kind (0 a point, 1 a spot, 2 a ramp) and how near an occluder counts (below 0: it casts
       no shadow); where the light fades in, the slot of the texture it projects (0 none) and that texture's scale; the light's clip space from view
       space (a mat4). lb_off, lb_n: their upload for the passes */
    float lamp[RT_LIGHTS][RT_LF]; int nl, nl_skip; LONG64 nl_frame; uint64_t lb_off; int lb_n;
    FImg mask, none, zero; int mw, mh;      /* zero: 1 x 1 black: what a material's stage takes off the game's ambient light while there is no bounce light */                   /* a light's shadow at the scene's size; 1 x 1 of 2.0 = "keep the shadow map's answer" */
    LONG64 built; uint32_t built_verts; int lights, lights_frame, marked, nolight; LONG64 tried; GameCam cam;      /* built: the frame whose structure stands; cam: its camera */
    LONG64 runs, left_out, stale, over; int pipes, bad;
} H;

static float rt_env(const char *name, float def) {
    static struct { const char *k; float v; } c[64]; static int n;
    for (int i = 0; i < n; i++) if (c[i].k == name || !strcmp(c[i].k, name)) return c[i].v;
    const char *e = getenv(name);
    float v = e && e[0] ? (float)atof(e) : def;
    if (n < 64) { c[n].k = name; c[n].v = v; n++; }
    return v;
}
static int rt_on(void) { return H.ext && H.ok >= 0; }
/* What runs now: bit 0 the occlusion, bit 1 the shadows, bit 2 the bounce light, bit 3 the reflections (only with the bounce light), bit 4 path
 * tracing (HL_RT_PT, on: with bits 2 and 3; the lamps' direct light is traced too and replaces the game's light image, so bits 0 and 1 are off). Else from
 * HL_RT_AO / HL_RT_SHADOWS / HL_RT_GI / HL_RT_REFL (all on); the F6 key steps through all, occlusion, shadows, bounce light, that with reflections, off, while the game runs (rt_present; the window's title says which, and a note at the top right of the picture for a few seconds: pcmenu_note).
 * F7 opens the light editor for the hand-placed lights (rt_edit, above rt_rooms_load).
 * TEST: HL_RT_ALT=<n>: off in every second run of n frames, so one run's pictures hold both.
 * Off is the game's own picture, but not a game that never had it on: a light stage translated for the mask stays, and reads
 * "keep the shadow map's answer" (H.none). */
extern const char *display_title_note;             /* display.c */
void pcmenu_note(const char *t);                   /* pcmenu.c: a few seconds at the top right of the picture */
extern volatile LONG pcmenu_rt_key;                /* pcmenu.c pcmenu_gate: F6 presses, read on the pad's thread */
static int g_rt_mode = -1, g_rt_alt;
static int rt_mode(void) {
    if (g_rt_mode < 0) {
        g_rt_mode = (rt_env("HL_RT_AO", 1.0f) != 0.0f) | (rt_env("HL_RT_SHADOWS", 1.0f) != 0.0f) << 1 | (rt_env("HL_RT_GI", 1.0f) != 0.0f) << 2 | (rt_env("HL_RT_REFL", 1.0f) != 0.0f) << 3;
        if (rt_env("HL_RT_PT", gfx_options()->ray_tracing == 2 ? 0.0f : 1.0f) != 0.0f) g_rt_mode = 28;
        g_rt_alt = (int)rt_env("HL_RT_ALT", 0.0f);
    }
    return g_rt_alt > 0 && (F.frame / g_rt_alt) % 2 ? 0 : g_rt_mode;
}
static void rt_off(const char *why) { printf("nvn_vk_rt: ray tracing is off: %s\n", why); fflush(stdout); H.ok = -1; }

/* nvn_vk_draw.c vkd_device_info, before the features are read: asked for only when ray_tracing is on (nobody else's device changes) */
static void **rt_device_exts(const VkExtensionProperties *dext, uint32_t ndext, void **tail) {
    static const char *const k[4] = {"VK_KHR_deferred_host_operations", "VK_KHR_acceleration_structure", "VK_KHR_ray_query", "VK_EXT_transform_feedback"};
    if (!gfx_options()->ray_tracing) return tail;
    for (int i = 0; i < 4; i++) if (!has_name(dext, ndext, k[i])) { printf("nvn_vk_rt: ray tracing requested, but the GPU or its driver has no %s: ray tracing is off\n", k[i]); return tail; }
    for (int i = 0; i < 4; i++) D.exts[D.next++] = k[i];
    g_rt_as.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR; *tail = &g_rt_as; tail = &g_rt_as.pNext;
    g_rt_rq.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR; *tail = &g_rt_rq; tail = &g_rt_rq.pNext;
    g_rt_xfb.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TRANSFORM_FEEDBACK_FEATURES_EXT; *tail = &g_rt_xfb; tail = &g_rt_xfb.pNext;
    H.ext = 1;
    return tail;
}

/* a buffer with memory of its own: vmem_alloc's blocks are not allocated for device addresses */
static RtBuf rt_buf(uint64_t size, VkFlags usage, int host) {
    RtBuf b; memset(&b, 0, sizeof b);
    VkBufferCreateInfo ci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    ci.size = size; ci.usage = usage | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT; ci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    VKC(vkCreateBuffer(V.device, &ci, NULL, &b.buf));
    VkMemoryRequirements rq; vkGetBufferMemoryRequirements(V.device, b.buf, &rq);
    VkFlags want = host ? VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT : VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    uint32_t type = 0;
    while (type < D.mp.memoryTypeCount && !((rq.memoryTypeBits >> type & 1) && (D.mp.memoryTypes[type].propertyFlags & want) == want)) type++;
    if (type == D.mp.memoryTypeCount) vkd_fail("ray tracing: no memory type for a buffer of %llu MB", (unsigned long long)(size >> 20));
    VkMemoryAllocateFlagsInfo fi = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO}; fi.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO}; ai.pNext = &fi; ai.allocationSize = rq.size; ai.memoryTypeIndex = type;
    VKC(vkAllocateMemory(V.device, &ai, NULL, &b.mem));
    VKC(vkBindBufferMemory(V.device, b.buf, b.mem, 0));
    if (host) VKC(vkMapMemory(V.device, b.mem, 0, VK_WHOLE_SIZE, 0, &b.map));
    VkBufferDeviceAddressInfo di = {VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO}; di.buffer = b.buf;
    b.addr = rt_BufAddr(V.device, &di); b.size = size;
    return b;
}
static void rt_buf_free(RtBuf *b) { if (b->buf) { vkDestroyBuffer(V.device, b->buf, NULL); vkFreeMemory(V.device, b->mem, NULL); } memset(b, 0, sizeof *b); }

static const char k_rt_head[] =
    "#version 460\n#extension GL_EXT_ray_query : require\n#extension GL_EXT_nonuniform_qualifier : require\nlayout(local_size_x = 8, local_size_y = 8) in;\n"
    "layout(set = 0, binding = 0) uniform sampler2D dep;\nlayout(set = 0, binding = 1) uniform sampler2D gao;\nlayout(set = 0, binding = 2) uniform sampler2D ta;\n"
    "layout(set = 0, binding = 3, $) writeonly uniform image2D o0;\n"      /* $: rg16f, or the bounce light's rgba16f (rt_setup) */
    "layout(set = 0, binding = 4) uniform accelerationStructureEXT tlas;\nlayout(std430, set = 0, binding = 5) readonly buffer VB { vec4 vb[]; };\nlayout(set = 0, binding = 6) uniform usampler2D gb;\nlayout(set = 1, binding = 0) uniform sampler2D mats[256];\n"
    "layout(std430, set = 0, binding = 7) readonly buffer LB { vec4 lhdr; vec4 lt[]; };\n"      /* lhdr.x: how many; ten vec4 a light (rt_light_note) */
    "layout(std430, set = 0, binding = 8) buffer EM { uint em_cnt, em_p0, em_p1, em_p2; vec4 em[]; };\n"      /* compacted active emissive tiles from k_em */
    /* pr: P00, P11, P02, P12; ab: P22, P23, frame, mode; sz: w, h, rays, 0; k: radius, power, 0, 0 */
    "layout(push_constant) uniform U { vec4 pr; vec4 ab; vec4 sz; @ } u;\n"
    /* Every ray starts through RT_TRACE: NaN/Inf fail the strict < / >= range tests in IEEE-754 so bad rays become zero-length. */
    "bool rt_bad(vec3 o, vec3 d, float t0, float t1) { float dd = dot(d, d); return !(dot(o, o) < 1e12 && dd > 0.25 && dd < 4.0 && t0 >= 0.0 && t1 >= t0 && t1 < 1e6); }\n"
    "#define RT_TRACE(q, fl, m, o, t0, d, t1) do { vec3 _ro = (o), _rd = (d); float _t0 = (t0), _t1 = (t1); bool _b = rt_bad(_ro, _rd, _t0, _t1); rayQueryInitializeEXT(q, tlas, fl, m, _b ? vec3(0.0) : _ro, _b ? 0.0 : _t0, _b ? vec3(0.0, 0.0, 1.0) : _rd, _b ? 0.0 : _t1); rayQueryProceedEXT(q); } while (false)\n"
    "#define RT_HIT_PRIM(q) (int(rayQueryGetIntersectionInstanceCustomIndexEXT(q, true)) + rayQueryGetIntersectionPrimitiveIndexEXT(q, true))\n"
    /* A hit's own colour (a triangle of the pre-pass's instance): the colour texture of its material (mats[slot]: the draw's
     * texture unit 3 in the material pass, sRGB so linear here) at the hit's texture coordinates (the vertex stage's output 9,
     * by the corners' weights). Slot 0: a draw whose material is not known (yet): mid grey. */
    /* The lamps' light on a point with normal n (view space), as the game's diffuse light image would hold it: each of the
     * game's lights (its place, cone and falloff read from its own draw's constants) that a ray from the point reaches. */
    "vec3 rt_jit = vec3(0.0);\n"      /* the path tracer's direct light: where in the lamp's own size this pixel's shadow ray ends (soft shadows over time) */
    "vec3 lamp_eval(int i, vec3 P, vec3 n, out vec3 ov, out float od, out float otm, out float osh) {\n"
    "  osh = -1.0; ov = vec3(0.0); od = 0.0; otm = 0.0;\n"
    "  vec4 lp = lt[i * 10];\n"
    "  vec3 v = lp.xyz - P;\n  float d2 = dot(v, v);\n  if (d2 >= lp.w * lp.w || d2 <= 0.0) return vec3(0.0);\n"
    "  float ndv_d = dot(n, v);\n  if (ndv_d <= 0.0) return vec3(0.0);\n"
    "  float d = sqrt(d2), invd = 1.0 / d;\n  v *= invd;\n  float ndv = ndv_d * invd;\n"
    "  vec4 ld = lt[i * 10 + 1], lc = lt[i * 10 + 2], lm = lt[i * 10 + 3];\n"
    "  float c = 0.0;\n"
    "  if (lm.y > 0.5) { c = dot(v, ld.xyz); if (lm.y < 1.5 && c < lc.w) return vec3(0.0); }\n"
    "  vec4 lf = lt[i * 10 + 4];\n"
    "  float x = max(d - ld.w, 0.0), t = min(x / max(lp.w - ld.w, 1e-4), 1.0), t4 = t * t * t * t;\n"
    "  float a = ndv * (1.0 - t4) * (1.0 - t4) / (x * x + 1.0);\n"
    "  if (lf.y > lf.x) { float f = clamp((d - lf.x) / (lf.y - lf.x), 0.0, 1.0); f *= f; a *= f * f; }\n"
    "  if (lm.y > 1.5) {\n"
    "    if (c < 0.0) c *= 1.0 - 2.0 * lf.w;\n"
    "    a *= textureLod(mats[nonuniformEXT(int(lf.z))], vec2(clamp(1.0 - c, 0.002, 0.998), 0.5), 0.0).r;\n"
    "  } else if (lm.y > 0.5) {\n"
    "    float da = lm.x - lm.z, db = lc.w - lm.x;\n"
    "    float A = da == 0.0 ? (c < lm.x ? 1e30 : 0.0) : max((lm.x - c) / da, 0.0), B = db == 0.0 ? 1e30 : (lc.w - c) / db;\n"
    "    float k = clamp(0.5 * (A + B), 0.0, 1.0);\n    a *= k * k;\n  }\n"
    "  if (a <= 0.0) return vec3(0.0);\n"
    "  vec3 col = lc.rgb * a;\n"
    "  if (max(col.r, max(col.g, col.b)) < 1e-4) return vec3(0.0);\n"
    "  if (lf.z > 0.5 && lm.y < 1.5) {\n"
    "    vec4 pc = mat4(lt[i * 10 + 6], lt[i * 10 + 7], lt[i * 10 + 8], lt[i * 10 + 9]) * vec4(P, 1.0);\n"
    "    vec2 pu = pc.xy / pc.w * lf.w * vec2(0.5, -0.5) + 0.5;\n"
    "    col *= pc.w > 0.0 && pu.x > 0.0 && pu.y > 0.0 && pu.x < 1.0 && pu.y < 1.0 ? textureLod(mats[nonuniformEXT(int(lf.z))], pu, 0.0).rgb : vec3(0.0);\n"
    "    if (max(col.r, max(col.g, col.b)) < 1e-4) return vec3(0.0);\n  }\n"
    "  ov = v; od = d; otm = d - lm.w; osh = lm.w;\n  return col;\n}\n"
    "vec3 lamps(vec3 P, vec3 n) {\n  vec3 s = vec3(0.0);\n  int nl = int(clamp(lhdr.x, 0.0, 128.0));\n"
    "  for (int i = 0; i < nl; i++) {\n    vec3 v; float d, tm, sh;\n    vec3 col = lamp_eval(i, P, n, v, d, tm, sh);\n"
    "    if (col == vec3(0.0)) continue;\n"
    "    if (sh >= 0.0 && tm > 0.0) {\n      rayQueryEXT q;\n      RT_TRACE(q, gl_RayFlagsOpaqueEXT | gl_RayFlagsTerminateOnFirstHitEXT, 0x03u, P + n * 0.01, 0.0, normalize(v * d + rt_jit), tm);\n"
    "      if (rayQueryGetIntersectionTypeEXT(q, true) != gl_RayQueryCommittedIntersectionNoneEXT) continue;\n    }\n"
    "    s += col;\n  }\n  return s;\n}\n"
    /* Secondary bounce/reflection lighting: unshadowed fill lights accumulated directly, shadowed lights reservoir-sampled to at most 1 shadow ray. */
    "vec3 lamps_one(vec3 P, vec3 n, float rng) {\n  vec3 unsh = vec3(0.0), bcol = vec3(0.0), bv = vec3(0.0);\n  float wsum = 0.0, bw = 0.0, btm = 0.0;\n"
    "  int nl = int(clamp(lhdr.x, 0.0, 128.0));\n"
    "  for (int i = 0; i < nl; i++) {\n    vec3 v; float d, tm, sh;\n    vec3 col = lamp_eval(i, P, n, v, d, tm, sh);\n"
    "    if (col == vec3(0.0)) continue;\n"
    "    if (sh < 0.0 || tm <= 0.0) { unsh += col; continue; }\n"
    "    float w = dot(col, vec3(0.3, 0.6, 0.1));\n    wsum += w;\n"
    "    if (fract(rng + float(i) * 0.6180339) * wsum < w) { bw = w; bcol = col; bv = v; btm = tm; }\n  }\n"
    "  if (bw > 0.0) {\n    rayQueryEXT q;\n    RT_TRACE(q, gl_RayFlagsOpaqueEXT | gl_RayFlagsTerminateOnFirstHitEXT, 0x03u, P + n * 0.01, 0.0, bv, btm);\n"
    "    if (rayQueryGetIntersectionTypeEXT(q, true) == gl_RayQueryCommittedIntersectionNoneEXT) unsh += bcol * (wsum / bw);\n  }\n  return unsh;\n}\n"
    "vec3 albedo(int prim, vec2 w, float f) {\n  int i = prim * 6;\n  vec4 ua = vb[i + 1];\n  int m = int(ua.z);\n  if (m <= 0) return vec3(0.5);\n  if (f < 0.0) w = w.yx;\n"
    "  vec2 t = ua.xy * (1.0 - w.x - w.y) + vb[i + 3].xy * w.x + vb[i + 5].xy * w.y;\n"
    "  return textureLod(mats[nonuniformEXT(m)], t, 2.0).rgb;\n}\n";

static const char k_rt_trace[] =
    "  float d = textureLod(dep, uv, 0.0).r, g = textureLod(gao, uv, 0.0).r;\n  int mode = int(u.ab.w);\n"
    "  if (d >= 1.0 || mode == 3 || (mode == 2 && uv.x < 0.5)) { imageStore(o0, p, vec4(g, 0.0, 0.0, 0.0)); return; }\n"
    "  float L = u.ab.y / (u.ab.x + d);\n"                                                      /* view distance of a device depth (0 .. 1) */
    "  vec3 e = vec3((uv.x * 2.0 - 1.0 + u.pr.z) / u.pr.x, (1.0 - uv.y * 2.0 + u.pr.w) / u.pr.y, -1.0);\n"
    "  float el = length(e), want = L * el;\n  vec3 dir = e / el;\n"
    "  rayQueryEXT q;\n  RT_TRACE(q, gl_RayFlagsOpaqueEXT, 0x01u, vec3(0.0), max(0.0, want * 0.975 - 0.005), dir, want * 1.025 + 0.005);\n"
    "  float t = rayQueryGetIntersectionTEXT(q, true);\n"
    "  if (rayQueryGetIntersectionTypeEXT(q, true) == gl_RayQueryCommittedIntersectionNoneEXT || abs(t - want) > 0.02 * want + 0.002) {\n"
    "    imageStore(o0, p, vec4(mode == 1 ? 1.0 : g, -L, 0.0, 0.0)); return;\n  }\n"         /* the visible surface is not in the structure: the game's own value */
    "  int i = RT_HIT_PRIM(q) * 6;\n"
    "  vec3 a = vb[i].xyz, b = vb[i + 2].xyz, c = vb[i + 4].xyz;\n"
    "  vec3 n = normalize(mat3(rayQueryGetIntersectionObjectToWorldEXT(q, true)) * cross(b - a, c - a));\n  if (dot(n, dir) > 0.0) n = -n;\n"
    "  vec3 o = dir * t + n * (0.002 * t + 0.0005);\n"
    /* the rays' hemisphere: the game's own smooth normal (the pre-pass's R32UI: 10 and 14 bits of a view-space normal, Lambert azimuthal, as the
     * game's occlusion stage reads it); the triangle's own where the two disagree (an edge pixel) */
    "  uint gv = textureLod(gb, uv, 0.0).r;\n  vec2 en = vec2(float(gv >> 22) * (2.0 / 1023.0), float((gv >> 8) & 0x3fffu) * (2.0 / 16383.0)) - 1.0;\n"
    "  float ef = clamp(1.0 - dot(en, en), 0.0, 1.0);\n  vec3 ns = normalize(vec3(2.0 * en * sqrt(ef), 2.0 * ef - 1.0));\n"
    "  if (mode == 4) { imageStore(o0, p, vec4(dot(ns, n), L, 0.0, 0.0)); return; }\n"      /* TEST: how well the two agree */
    "  if (dot(ns, n) > 0.3 && mode != 5) n = ns;\n"
    "  vec3 tx = normalize(abs(n.y) < 0.99 ? cross(n, vec3(0.0, 1.0, 0.0)) : cross(n, vec3(1.0, 0.0, 0.0))), ty = cross(n, tx);\n"
    "  float fr = u.ab.z, r0 = fract(52.9829189 * fract(dot(vec2(p) + 5.588238 * fr, vec2(0.06711056, 0.00583715))));\n"      /* interleaved gradient noise, moved each frame: the game's TAA averages it */
    "  int N = int(u.sz.z);\n  float vis = 0.0;\n"
    "  for (int s = 0; s < N; s++) {\n"
    "    float r1 = fract(r0 + float(s) * 0.618034), r2 = (float(s) + fract(r0 * 7.0 + 0.5)) / float(N), ph = 6.2831853 * r1, sr = sqrt(r2);\n"
    "    vec3 rd = tx * cos(ph) * sr + ty * sin(ph) * sr + n * sqrt(1.0 - r2);\n"
    "    rayQueryEXT a2;\n    RT_TRACE(a2, gl_RayFlagsOpaqueEXT | gl_RayFlagsTerminateOnFirstHitEXT, 0x01u, o, 0.0, rd, u.k.x);\n"
    "    if (rayQueryGetIntersectionTypeEXT(a2, true) == gl_RayQueryCommittedIntersectionNoneEXT) vis += 1.0;\n"
    "    else { float f = rayQueryGetIntersectionTEXT(a2, true) / u.k.x; vis += f * f; }\n"      /* a far hit occludes less */
    "  }\n  imageStore(o0, p, vec4(pow(vis / float(N), u.k.y), L, 0.0, 0.0));\n}\n";

static const char k_rt_blur[] =
    "  vec2 c = texelFetch(ta, p, 0).rg;\n  if (c.g <= 0.0) { imageStore(o0, p, vec4(c.r)); return; }\n"      /* the sky, or the game's own value: as it is */
    "  float s = 0.0, ws = 0.0;\n"
    "  for (int y = -2; y <= 2; y++) for (int x = -2; x <= 2; x++) {\n"
    "    vec2 q = texelFetch(ta, clamp(p + ivec2(x, y), ivec2(0), ivec2(u.sz.xy) - 1), 0).rg;\n"
    "    float w = q.g > 0.0 ? exp(-abs(q.g - c.g) / (0.02 * c.g)) * exp(-float(x * x + y * y) / 4.5) : 0.0;\n"
    "    s += q.r * w; ws += w;\n  }\n  imageStore(o0, p, vec4(s / ws));\n}\n";

/* a light's shadow, at the scene's size, before that light's draw: 1 lit, 0 in shadow (2 = "keep the shadow map's answer").
 * lp: the light's place in view space, w: the reach around it that casts nothing (its shadow map's near plane: the lamp's own
 * shade, the torch in Luigi's hand); lm: the light's clip space from view space; sz: w, h, rays, the light's radius. */
static const char k_rt_shadow[] =
    "  float d = textureLod(dep, uv, 0.0).r;\n  int mode = int(u.ab.w);\n"
    "  if (mode == 2 && uv.x < 0.5) { imageStore(o0, p, vec4(2.0)); return; }\n"               /* TEST: the game's own shadow left of the middle */
    "  if (d >= 1.0) { imageStore(o0, p, vec4(1.0)); return; }\n"
    "  float L = u.ab.y / (u.ab.x + d);\n"
    "  vec3 P = vec3((uv.x * 2.0 - 1.0 + u.pr.z) / u.pr.x, (1.0 - uv.y * 2.0 + u.pr.w) / u.pr.y, -1.0) * L;\n"
    "  vec4 c = u.lm * vec4(P, 1.0);\n"
    "  if (c.w <= 0.0 || abs(c.x) > c.w || abs(c.y) > c.w || c.z > c.w) { imageStore(o0, p, vec4(1.0)); return; }\n"      /* outside the light's cone or past its reach: its stage gives no light there */
    "  uint gv = textureLod(gb, uv, 0.0).r;\n  vec2 en = vec2(float(gv >> 22) * (2.0 / 1023.0), float((gv >> 8) & 0x3fffu) * (2.0 / 16383.0)) - 1.0;\n"
    "  float ef = clamp(1.0 - dot(en, en), 0.0, 1.0);\n  vec3 n = normalize(vec3(2.0 * en * sqrt(ef), 2.0 * ef - 1.0));\n"
    "  vec3 o = P + n * (0.004 * L + 0.003), ld = normalize(u.lp.xyz - o);\n"
    "  if (dot(n, ld) <= 0.0) { imageStore(o0, p, vec4(0.0)); return; }\n"                     /* it faces away: its own body is in the way */
    "  vec3 tx = normalize(abs(ld.y) < 0.99 ? cross(ld, vec3(0.0, 1.0, 0.0)) : cross(ld, vec3(1.0, 0.0, 0.0))), ty = cross(ld, tx);\n"
    "  float fr = u.ab.z, r0 = fract(52.9829189 * fract(dot(vec2(p) + 5.588238 * fr, vec2(0.06711056, 0.00583715))));\n"
    "  int N = int(u.sz.z);\n  float vis = 0.0;\n"
    "  for (int s = 0; s < N; s++) {\n"
    "    float a = 6.2831853 * fract(r0 + float(s) * 0.618034), rr = u.sz.w * sqrt((float(s) + fract(r0 * 7.0 + 0.5)) / float(N));\n"
    "    vec3 t2 = u.lp.xyz + (tx * cos(a) + ty * sin(a)) * rr - o;\n    float d2 = length(t2), tm = d2 - u.lp.w;\n"
    "    if (tm <= 0.0) { vis += 1.0; continue; }\n"
    "    rayQueryEXT q;\n    RT_TRACE(q, gl_RayFlagsOpaqueEXT | gl_RayFlagsTerminateOnFirstHitEXT, 0x03u, o, 0.0, t2 / d2, tm);\n"
    "    if (rayQueryGetIntersectionTypeEXT(q, true) == gl_RayQueryCommittedIntersectionNoneEXT) vis += 1.0;\n"
    "    if (s == 1 && N > 2 && (vis == 0.0 || vis == 2.0)) { vis *= 0.5 * float(N); break; }\n"      /* the first two agree: not a shadow's edge, the rest would say the same */
    "  }\n  imageStore(o0, p, vec4(vis / float(N)));\n}\n";

/* The bounce light (one bounce of diffuse light, and more over frames: what it lights is in the next frame's picture).
 * The game has no colour for a surface the camera does not see: the light pre-pass keeps normals and light, each material
 * knows its own colour only while it is drawn. So a ray's hit gives light only where the hit is in the picture: its colour is
 * last frame's finished scene at that place (pm: last frame's clip space from this frame's view space). A hit out of the
 * picture or behind something gives nothing.
 * The result is ADDED to the game's diffuse light image before the materials are drawn: each material multiplies it by its own
 * colour, as it does the lamps' light. k: reach, strength, the most one hit may give, this frame's share over time. */
static const char k_gi_trace[] =
    "  float d = textureLod(dep, uv, 0.0).r;\n  if (d >= 1.0) { imageStore(o0, p, vec4(0.0)); return; }\n"
    "  float L = u.ab.y / (u.ab.x + d);\n"
    "#ifndef RT_NO_DEBUG\n"
    "  if (int(u.ab.w) == 8) {\n"                                                               /* TEST 8: the lamps' light as this file works it out, in place of the game's diffuse light image */
    "    vec3 P8 = vec3((uv.x * 2.0 - 1.0 + u.pr.z) / u.pr.x, (1.0 - uv.y * 2.0 + u.pr.w) / u.pr.y, -1.0) * L;\n"
    "    uint g8 = textureLod(gb, uv, 0.0).r;\n    vec2 e8 = vec2(float(g8 >> 22) * (2.0 / 1023.0), float((g8 >> 8) & 0x3fffu) * (2.0 / 16383.0)) - 1.0;\n"
    "    float f8 = clamp(1.0 - dot(e8, e8), 0.0, 1.0);\n    vec3 n8 = normalize(vec3(2.0 * e8 * sqrt(f8), 2.0 * f8 - 1.0));\n"
    "    imageStore(o0, p, vec4(lamps(P8 + n8 * (0.004 * L + 0.003), n8), L)); return;\n  }\n"
    "  if (int(u.ab.w) == 7) {\n"                                                               /* TEST 7: the colour of what the eye's ray hits (HL_RT_GIDUMP writes it out) */
    "    vec3 e = normalize(vec3((uv.x * 2.0 - 1.0 + u.pr.z) / u.pr.x, (1.0 - uv.y * 2.0 + u.pr.w) / u.pr.y, -1.0));\n"
    "    rayQueryEXT q0;\n    RT_TRACE(q0, gl_RayFlagsOpaqueEXT, 0x01u, vec3(0.0), 0.0, e, 1000.0);\n"
    "    vec3 c0 = vec3(1.0, 0.0, 1.0);\n"
    "    if (rayQueryGetIntersectionTypeEXT(q0, true) != gl_RayQueryCommittedIntersectionNoneEXT) { int hp0 = RT_HIT_PRIM(q0); c0 = albedo(hp0, rayQueryGetIntersectionBarycentricsEXT(q0, true), vb[hp0 * 6].w); }\n"
    "    imageStore(o0, p, vec4(c0, L)); return;\n  }\n"
    "#endif\n"
    "  vec3 P = vec3((uv.x * 2.0 - 1.0 + u.pr.z) / u.pr.x, (1.0 - uv.y * 2.0 + u.pr.w) / u.pr.y, -1.0) * L;\n"
    "  uint gv = textureLod(gb, uv, 0.0).r;\n  vec2 en = vec2(float(gv >> 22) * (2.0 / 1023.0), float((gv >> 8) & 0x3fffu) * (2.0 / 16383.0)) - 1.0;\n"
    "  float ef = clamp(1.0 - dot(en, en), 0.0, 1.0);\n  vec3 n = normalize(vec3(2.0 * en * sqrt(ef), 2.0 * ef - 1.0));\n"
    "  vec3 o = P + n * (0.004 * L + 0.003);\n"
    "  vec3 tx = normalize(abs(n.y) < 0.99 ? cross(n, vec3(0.0, 1.0, 0.0)) : cross(n, vec3(1.0, 0.0, 0.0))), ty = cross(n, tx);\n"
    "  float fr = u.ab.z, r0 = fract(52.9829189 * fract(dot(vec2(p) + 5.588238 * fr, vec2(0.06711056, 0.00583715))));\n"
    "  int N = int(u.sz.z);\n  vec3 sum = vec3(0.0), avg = textureLod(gao, vec2(0.5), 20.0).rgb;\n"
    "  float cap = u.k.z * max(avg.r, max(avg.g, avg.b));\n"                                   /* a hit gives no more than k.z x the picture's average: the torch's lens, found by one ray in a thousand, would be streaks for seconds */
    "  for (int s = 0; s < N; s++) {\n"
    "    float r1 = fract(r0 + float(s) * 0.618034), r2 = (float(s) + fract(r0 * 7.0 + 0.5)) / float(N), ph = 6.2831853 * r1, sr = sqrt(r2);\n"
    "    vec3 rd = tx * cos(ph) * sr + ty * sin(ph) * sr + n * sqrt(1.0 - r2);\n"
    /* a path: at each hit the lamps' light on it (lamps_one(), at most 1 shadow ray) in its own colour (albedo()), then on from there, k.y
       hits deep. A hit the picture shows ends the path with last frame's finished scene there: that holds every later bounce,
       and the baked light and glowing things that no lamp of the list brings. */
    "    vec3 ro = o, thr = vec3(1.0);\n"
    "    for (int bn = 0; bn < int(clamp(u.k.y, 0.0, 8.0)); bn++) {\n"
    "      rayQueryEXT q;\n      RT_TRACE(q, gl_RayFlagsOpaqueEXT | gl_RayFlagsCullBackFacingTrianglesEXT, 0x05u, ro, bn == 0 ? 0.12 : 0.0, rd, u.k.x);\n"
    /* a ray that leaves the set: LM3's rooms are open towards the camera (and often above), with nothing there to send light back. With the
       baked light gone, that open side is taken as the rest of the room: the picture's average light (lhdr.y of it; 0 while the bake stays) */
    "      if (rayQueryGetIntersectionTypeEXT(q, true) == gl_RayQueryCommittedIntersectionNoneEXT) { sum += thr * avg * lhdr.y; break; }\n"
    "      vec3 h = ro + rd * rayQueryGetIntersectionTEXT(q, true);\n      float hz = -h.z;\n"
    "      vec2 hu = vec2((u.pr.x * h.x / hz - u.pr.z) * 0.5 + 0.5, 0.5 - (u.pr.y * h.y / hz - u.pr.w) * 0.5);\n"
    "      if (hz > 0.05 && hu.x > 0.0 && hu.y > 0.0 && hu.x < 1.0 && hu.y < 1.0 && abs(u.ab.y / (u.ab.x + textureLod(dep, hu, 0.0).r) - hz) <= 0.03 * hz + 0.03) {\n"
    "        vec4 c = u.pm * vec4(h, 1.0);\n        vec2 pu = vec2(c.x / c.w * 0.5 + 0.5, 0.5 - c.y / c.w * 0.5);\n"
    "        if (c.w > 0.0 && pu.x > 0.0 && pu.y > 0.0 && pu.x < 1.0 && pu.y < 1.0) sum += thr * min(max(textureLod(gao, pu, 3.0).rgb, vec3(0.0)), vec3(cap));\n"
    "        break;\n      }\n"
    "      if (u.sz.w <= 0.0) break;\n"
    "      int hprim = RT_HIT_PRIM(q), hp = hprim * 6;\n"
    "      vec4 ha = vb[hp];\n      vec3 hn = normalize(mat3(rayQueryGetIntersectionObjectToWorldEXT(q, true)) * cross(vb[hp + 2].xyz - ha.xyz, vb[hp + 4].xyz - ha.xyz));\n"
    "      if (dot(hn, rd) > 0.0) hn = -hn;\n"
    "      thr *= albedo(hprim, rayQueryGetIntersectionBarycentricsEXT(q, true), ha.w);\n"
    "      sum += min(thr * lamps_one(h + hn * 0.01, hn, fract(r1 * 19.3 + float(bn) * 0.71)) * u.sz.w, vec3(cap));\n"
    "      if (bn >= 1) { float p_rr = clamp(max(thr.r, max(thr.g, thr.b)), 0.15, 0.95); if (fract(r0 * 17.0 + float(s) * 0.43 + float(bn) * 0.29) > p_rr) break; thr /= p_rr; }\n"
    "      ro = h + hn * 0.01;\n"
    "      float b1 = fract(r1 * 3.7 + 0.31 * float(bn + 1)), b2 = fract(r2 * 5.3 + 0.17 * float(bn + 1)), bp = 6.2831853 * b1, bs = sqrt(b2);\n"
    "      vec3 bx = normalize(abs(hn.y) < 0.99 ? cross(hn, vec3(0.0, 1.0, 0.0)) : cross(hn, vec3(1.0, 0.0, 0.0))), by = cross(hn, bx);\n"
    "      rd = bx * cos(bp) * bs + by * sin(bp) * bs + hn * sqrt(1.0 - b2);\n"
    "    }\n"
    "  }\n"
    /* The picture's own lights (compacted by k_em into EM SSBO: zero LDS, zero texture fetches): one picked by RIS behind one shadow ray. */
    "  vec3 nee = vec3(0.0);\n"
    "  uint em_n = lhdr.z > 0.0 ? min(em_cnt, 144u) : 0u;\n"
    "  if (em_n > 0u) {\n    float wsum = 0.0, wp = 0.0, ed = 0.0;\n    vec3 ec = vec3(0.0), ev = vec3(0.0);\n"
    "    for (uint i = 0u; i < em_n; i++) {\n"
    "      vec3 v = em[i * 3u + 1u].xyz - o;\n      float d2 = dot(v, v);\n      if (d2 < 0.0025) continue;\n"
    "      float cr_d = dot(n, v);\n      if (cr_d <= 0.0) continue;\n"
    "      float dd = sqrt(d2), invd = 1.0 / dd;\n      v *= invd;\n      float cr = cr_d * invd;\n"
    "      vec4 e = em[i * 3u];\n"
    "      float ce = 0.5 + 0.5 * max(dot(em[i * 3u + 2u].xyz, -v), 0.0);\n"
    "      float g = e.a * cr * ce / max(d2, e.a), w = dot(e.rgb, vec3(0.3, 0.6, 0.1)) * g;\n      wsum += w;\n"
    "      if (fract(r0 * 31.0 + float(i) * 0.6180339) * wsum < w) { wp = w; ec = e.rgb * g; ev = v; ed = dd; }\n    }\n"
    "    if (wp > 0.0) {\n      rayQueryEXT q2;\n      RT_TRACE(q2, gl_RayFlagsOpaqueEXT | gl_RayFlagsTerminateOnFirstHitEXT, 0x03u, o, 0.0, ev, max(ed - 0.2, 0.0));\n"
    "      if (rayQueryGetIntersectionTypeEXT(q2, true) == gl_RayQueryCommittedIntersectionNoneEXT) nee = ec * (wsum / wp) * (lhdr.z / 3.14159265);\n    }\n  }\n"
    "  imageStore(o0, p, vec4(sum / float(N) + nee, L));\n}\n";
/* The picture's own lights, for the pass above: last frame's finished scene in 16 x 9 tiles, compacted directly into EM SSBO. */
static const char k_em[] =
    "  ivec2 t = p;\n"
    "  vec3 avg = textureLod(gao, vec2(0.5), 20.0).rgb, s = vec3(0.0);\n  float cap = u.k.z * max(avg.r, max(avg.g, avg.b)), cnt = 0.0, best = 0.0;\n  vec2 bu = vec2(0.0);\n"
    "  for (int j = 0; j < 15; j++) for (int i = 0; i < 15; i++) {\n"
    "    vec2 q = (vec2(t) + (vec2(i, j) + 0.5) / 15.0) / vec2(16.0, 9.0);\n"
    "    vec3 c = textureLod(gao, q, 2.0).rgb;\n"
    /* k.w (the baked light is off): a surface shows no more than twice the diffuse light on it (the materials' scale; `ta` is last frame's,
       the bounce light in it): what is beyond that, it gives off itself. Else: what is beyond the most a path's hit may give.
       shortcut: a specular glint counts as a glow too (the specular light image is not read here). */
    "    if (u.k.w > 0.5) { vec2 h = 0.25 / vec2(240.0, 135.0);\n"
    "      c -= 0.5 * (textureLod(ta, q + vec2(-h.x, -h.y), 0.0).rgb + textureLod(ta, q + vec2(h.x, -h.y), 0.0).rgb + textureLod(ta, q + vec2(-h.x, h.y), 0.0).rgb + textureLod(ta, q + h, 0.0).rgb); }\n"
    "    else c -= vec3(cap);\n"
    /* no glow gives more than the cap again: LM3 paints its glows (King Boo's eyes and crown, the portrait frames) far brighter than
       the light they are meant to give, for the bloom, and places a lamp of its own for that light: uncapped, they flooded the room */
    "    c = clamp(c, vec3(0.0), vec3(cap));\n    float l = dot(c, vec3(0.3, 0.6, 0.1));\n"
    "    if (l <= 0.0 || textureLod(dep, q, 0.0).r >= 1.0) continue;\n"
    "    s += c; cnt += 1.0;\n    if (l > best) { best = l; bu = q; }\n  }\n"
    "  if (cnt == 0.0) return;\n"
    "  float L = u.ab.y / (u.ab.x + textureLod(dep, bu, 0.0).r);\n"
    "  vec3 P = vec3((bu.x * 2.0 - 1.0 + u.pr.z) / u.pr.x, (1.0 - bu.y * 2.0 + u.pr.w) / u.pr.y, -1.0) * L;\n"
    "  uint gv = textureLod(gb, bu, 0.0).r;\n  vec2 en = vec2(float(gv >> 22) * (2.0 / 1023.0), float((gv >> 8) & 0x3fffu) * (2.0 / 16383.0)) - 1.0;\n"
    "  float ef = clamp(1.0 - dot(en, en), 0.0, 1.0);\n  vec3 ne = normalize(vec3(2.0 * en * sqrt(ef), 2.0 * ef - 1.0));\n"
    "  float area = cnt * (2.0 * L / (u.pr.x * 240.0)) * (2.0 * L / (u.pr.y * 135.0)) / max(dot(ne, -normalize(P)), 0.25);\n"      /* a sample is 1/240 x 1/135 of the picture: that much of the surface there */
    "  uint ei = atomicAdd(em_cnt, 1u);\n  if (ei < 144u) { em[ei * 3u] = vec4(s / cnt, area); em[ei * 3u + 1u] = vec4(P, 1.0); em[ei * 3u + 2u] = vec4(ne, 0.0); }\n}\n";
static const char k_gi_temporal[] =
    /* A value that is not a number must not stay: blended, it never leaves, the linear lookup spreads it a pixel a frame, and once it is in
       the light image the game's own later stages loop on it: the GPU hung for a second and the device was lost. So here it ends. */
    "  vec4 cur = texelFetch(ta, p, 0);\n  if (any(isnan(cur)) || any(isinf(cur))) cur = vec4(0.0);\n  cur.rgb = min(max(cur.rgb, vec3(0.0)), vec3(4096.0));\n"
    "  float L = cur.a;\n  if (L <= 0.0 || u.k.w >= 1.0) { imageStore(o0, p, cur); return; }\n"
    "  vec3 P = vec3((uv.x * 2.0 - 1.0 + u.pr.z) / u.pr.x, (1.0 - uv.y * 2.0 + u.pr.w) / u.pr.y, -1.0) * L;\n"
    "  vec4 c = u.pm * vec4(P, 1.0);\n  vec2 pu = vec2(c.x / c.w * 0.5 + 0.5, 0.5 - c.y / c.w * 0.5);\n"
    "  if (c.w > 0.0 && pu.x > 0.0 && pu.y > 0.0 && pu.x < 1.0 && pu.y < 1.0) {\n"
    "    vec4 h = textureLod(gao, pu, 0.0);\n"
    "    if (!(any(isnan(h)) || any(isinf(h))) && abs(h.a - c.w) < 0.05 * c.w + 0.02) cur.rgb = mix(min(max(h.rgb, vec3(0.0)), vec3(4096.0)), cur.rgb, u.k.w);\n  }\n"      /* the same surface was there (c.w: its distance from last frame's camera) */
    "  imageStore(o0, p, cur);\n}\n";
static const char k_gi_blur[] =
    "  vec4 c = texelFetch(ta, p, 0);\n  if (c.a <= 0.0) { imageStore(o0, p, c); return; }\n"
    "  ivec2 dir = u.k.z > 0.5 ? ivec2(0, 2) : ivec2(2, 0), lim = ivec2(u.sz.xy) - 1;\n"
    "  float inv_d = 1.0 / (0.03 * c.a);\n"
    "  vec3 s = c.rgb;\n  float ws = 1.0;\n"
    "  for (int x = -3; x <= 3; x++) {\n"
    "    if (x == 0) continue;\n"
    "    vec4 q = texelFetch(ta, clamp(p + dir * x, ivec2(0), lim), 0);\n"
    "    float w = q.a > 0.0 ? exp(-abs(q.a - c.a) * inv_d - float(x * x) * 0.125) : 0.0;\n"
    "    s += q.rgb * w; ws += w;\n  }\n  imageStore(o0, p, vec4(s / ws, c.a));\n}\n";
static const char k_gi_comp[] =                    /* at the light image's size: gao the light image, ta the blurred bounce light (half size) */
    "  vec3 lb = textureLod(gao, uv, 0.0).rgb;\n  float d = textureLod(dep, uv, 0.0).r;\n  int mode = int(u.ab.w);\n"
    "  if (d >= 1.0 || (mode == 2 && uv.x < 0.5)) { imageStore(o0, p, vec4(lb, 1.0)); return; }\n"
    "  float L = u.ab.y / (u.ab.x + d);\n"
    "  ivec2 hs = textureSize(ta, 0);\n  vec2 hp = uv * vec2(hs) - 0.5;\n  ivec2 b = ivec2(floor(hp));\n  vec2 f = hp - vec2(b);\n"
    "  vec3 g = vec3(0.0);\n  float ws = 0.0;\n"
    "  for (int j = 0; j < 2; j++) for (int i = 0; i < 2; i++) {\n"                            /* the four half-size pixels around, by how near their surface is */
    "    vec4 q = texelFetch(ta, clamp(b + ivec2(i, j), ivec2(0), hs - 1), 0);\n"
    "    float w = (i == 0 ? 1.0 - f.x : f.x) * (j == 0 ? 1.0 - f.y : f.y) * (q.a > 0.0 ? exp(-abs(q.a - L) / (0.03 * L)) : 0.0) + 1e-5;\n"
    "    g += q.rgb * w; ws += w;\n  }\n  g = max(g / ws, vec3(0.0)) * u.k.y;\n"
    "  vec3 outc = mode == 6 || mode == 8 ? g : lb + g;\n  if (any(isnan(outc)) || any(isinf(outc))) outc = vec3(0.0);\n"      /* (what goes into the game's light image is a number) */
    "  imageStore(o0, p, vec4(min(max(outc, vec3(0.0)), vec3(4096.0)), 1.0));\n}\n";      /* TEST 6: the bounce light alone; 8: the lamps' light as worked out here */

/* Path tracing, the first hit's direct light (at the light image's size): every lamp of the game's list that reaches the
 * pixel, each behind one shadow ray that ends somewhere in the lamp's own size (k.x), so the passes over time give soft
 * shadows. It goes in the place of the game's diffuse light image: the game's own light draws and shadow maps count no more. */
static const char k_pt_direct[] =
    "  float d = textureLod(dep, uv, 0.0).r;\n  if (d >= 1.0) { imageStore(o0, p, vec4(0.0)); return; }\n"
    "  float L = u.ab.y / (u.ab.x + d);\n"
    "  vec3 P = vec3((uv.x * 2.0 - 1.0 + u.pr.z) / u.pr.x, (1.0 - uv.y * 2.0 + u.pr.w) / u.pr.y, -1.0) * L;\n"
    "  uint gv = textureLod(gb, uv, 0.0).r;\n  vec2 en = vec2(float(gv >> 22) * (2.0 / 1023.0), float((gv >> 8) & 0x3fffu) * (2.0 / 16383.0)) - 1.0;\n"
    "  float ef = clamp(1.0 - dot(en, en), 0.0, 1.0);\n  vec3 n = normalize(vec3(2.0 * en * sqrt(ef), 2.0 * ef - 1.0));\n"
    "  float fr = u.ab.z, r0 = fract(52.9829189 * fract(dot(vec2(p) + 5.588238 * fr, vec2(0.06711056, 0.00583715)))), r1 = fract(r0 * 7.0 + 0.5), r2 = fract(r0 * 13.0 + 0.25);\n"
    "  float jz = 2.0 * r1 - 1.0, jr = sqrt(max(1.0 - jz * jz, 0.0)), ja = 6.2831853 * r0;\n"
    "  rt_jit = vec3(jr * cos(ja), jr * sin(ja), jz) * (u.k.x * pow(r2, 0.3333));\n"
    "  imageStore(o0, p, vec4(lamps(P + n * (0.004 * L + 0.003), n), L));\n}\n";

/* Reflections (half size): one ray a pixel along the mirror direction of the eye's ray, spread a little (k.z) so that the
 * passes over time give a glossy picture; what it hits is coloured as a bounce ray's hit is (last frame's scene where the hit
 * is in the picture, else the lamps' light on its own colour). Times the surface's Fresnel share (4 % head on, all of it at a
 * grazing angle), then over time and ADDED to the game's specular light image: each material applies its own specular mask.
 * The spread follows the pixel's own roughness (squared, as the game's light stages use it): a puddle or a polished floor mirrors,
 * rough concrete gives a wide, faint sheen.
 * k: reach, strength, the most one hit may give, this frame's share over time; sz.z the spread, sz.w as the bounce light's. */
static const char k_rf_trace[] =
    "  float d = textureLod(dep, uv, 0.0).r;\n  if (d >= 1.0) { imageStore(o0, p, vec4(0.0)); return; }\n"
    "  float L = u.ab.y / (u.ab.x + d);\n"
    "  vec3 P = vec3((uv.x * 2.0 - 1.0 + u.pr.z) / u.pr.x, (1.0 - uv.y * 2.0 + u.pr.w) / u.pr.y, -1.0) * L;\n"
    "  uint gv = textureLod(gb, uv, 0.0).r;\n  vec2 en = vec2(float(gv >> 22) * (2.0 / 1023.0), float((gv >> 8) & 0x3fffu) * (2.0 / 16383.0)) - 1.0;\n"
    "  float ef = clamp(1.0 - dot(en, en), 0.0, 1.0);\n  vec3 n = normalize(vec3(2.0 * en * sqrt(ef), 2.0 * ef - 1.0));\n"
    "  vec3 e = normalize(P), o = P + n * (0.004 * L + 0.003);\n  float ce = max(dot(-e, n), 0.0);\n"
    "  float fr = u.ab.z, r0 = fract(52.9829189 * fract(dot(vec2(p) + 5.588238 * fr, vec2(0.06711056, 0.00583715)))), ph = 6.2831853 * fract(r0 * 7.0 + 0.5);\n"
    "  float rough = max(float(gv & 0xffu) / 255.0, 0.02);\n"      /* the pre-pass keeps each pixel's roughness in the low byte beside its normal (the game's light stages read it there) */
    "  vec3 rd = reflect(e, n);\n  vec3 tx = normalize(abs(rd.y) < 0.99 ? cross(rd, vec3(0.0, 1.0, 0.0)) : cross(rd, vec3(1.0, 0.0, 0.0))), ty = cross(rd, tx);\n"
    "  rd = normalize(rd + (tx * cos(ph) + ty * sin(ph)) * (u.sz.z * rough * rough * sqrt(r0)));\n"
    "  if (dot(rd, n) <= 0.0) { imageStore(o0, p, vec4(0.0, 0.0, 0.0, L)); return; }\n"
    "  float f5 = 1.0 - ce, fres = 0.04 + 0.96 * f5 * f5 * f5 * f5 * f5;\n"
    "  vec3 avg = textureLod(gao, vec2(0.5), 20.0).rgb, c = vec3(0.0);\n  float cap = u.k.z * max(avg.r, max(avg.g, avg.b));\n"
    "  rayQueryEXT q;\n  RT_TRACE(q, gl_RayFlagsOpaqueEXT | gl_RayFlagsCullBackFacingTrianglesEXT, 0x05u, o, 0.0, rd, u.k.x);\n"
    "  if (rayQueryGetIntersectionTypeEXT(q, true) != gl_RayQueryCommittedIntersectionNoneEXT) {\n"
    "    vec3 h = o + rd * rayQueryGetIntersectionTEXT(q, true);\n    float hz = -h.z;\n"
    "    vec2 hu = vec2((u.pr.x * h.x / hz - u.pr.z) * 0.5 + 0.5, 0.5 - (u.pr.y * h.y / hz - u.pr.w) * 0.5);\n"
    "    bool shown = hz > 0.05 && hu.x > 0.0 && hu.y > 0.0 && hu.x < 1.0 && hu.y < 1.0 && abs(u.ab.y / (u.ab.x + textureLod(dep, hu, 0.0).r) - hz) <= 0.03 * hz + 0.03;\n"
    "    vec4 pc = u.pm * vec4(h, 1.0);\n    vec2 pu = vec2(pc.x / pc.w * 0.5 + 0.5, 0.5 - pc.y / pc.w * 0.5);\n"
    "    if (shown && pc.w > 0.0 && pu.x > 0.0 && pu.y > 0.0 && pu.x < 1.0 && pu.y < 1.0) c = max(textureLod(gao, pu, 1.0).rgb, vec3(0.0));\n"
    "    else if (u.sz.w > 0.0) {\n"
    "      int hprim = RT_HIT_PRIM(q), hp = hprim * 6;\n"
    "      vec4 ha = vb[hp];\n      vec3 hn = normalize(mat3(rayQueryGetIntersectionObjectToWorldEXT(q, true)) * cross(vb[hp + 2].xyz - ha.xyz, vb[hp + 4].xyz - ha.xyz));\n"
    "      if (dot(hn, rd) > 0.0) hn = -hn;\n"
    "      c = lamps_one(h + hn * 0.01, hn, fract(r0 * 19.3 + 0.37)) * albedo(hprim, rayQueryGetIntersectionBarycentricsEXT(q, true), ha.w) * u.sz.w;\n    }\n  }\n"
    "  imageStore(o0, p, vec4(min(c, vec3(cap)) * fres, L));\n}\n";

/* Split captured triangles (vb: 32 bytes/vert) into tight vec3 position buffers (12 bytes/vert):
 * pv holds camera-visible triangles (seen(prim): mask 0x01), pb holds camera-backfacing/cutaway triangles (mask 0x04).
 * Inactive triangles get NaN in vertex 0's X so the BLAS builder drops them in hardware without CPU readback. */
static const char k_rt_split[] =
    "#version 460\nlayout(local_size_x = 64) in;\n"
    "layout(std430, set = 0, binding = 0) readonly buffer VB { vec4 vb[]; };\n"
    "layout(std430, set = 0, binding = 1) writeonly buffer PV { float pv[]; };\n"
    "layout(std430, set = 0, binding = 2) writeonly buffer PB { float pb[]; };\n"
    "layout(push_constant) uniform U { uint base_tri; uint tris; uint cull_tris; uint pad; vec4 cam; } u;\n"
    "void main() {\n  uint tri = gl_GlobalInvocationID.x;\n  if (tri >= u.tris) return;\n"
    "  uint i = (u.base_tri + tri) * 6u, o = tri * 9u;\n"
    "  vec4 va = vb[i];\n  vec3 a = va.xyz, b = vb[i + 2u].xyz, c = vb[i + 4u].xyz;\n"
    "  if (va.w < 0.0) { vec3 t = b; b = c; c = t; }\n"
    "  float nan = uintBitsToFloat(0x7fc00000u);\n"
    "  if (tri >= u.cull_tris || dot(cross(b - a, c - a), a - u.cam.xyz) < 0.0) {\n"
    "    pv[o] = a.x; pv[o + 1u] = a.y; pv[o + 2u] = a.z; pv[o + 3u] = b.x; pv[o + 4u] = b.y; pv[o + 5u] = b.z; pv[o + 6u] = c.x; pv[o + 7u] = c.y; pv[o + 8u] = c.z;\n"
    "    if (tri < u.cull_tris) pb[o] = nan;\n  } else {\n"
    "    pv[o] = nan;\n"
    "    pb[o] = a.x; pb[o + 1u] = a.y; pb[o + 2u] = a.z; pb[o + 3u] = b.x; pb[o + 4u] = b.y; pb[o + 5u] = b.z; pb[o + 6u] = c.x; pb[o + 7u] = c.y; pb[o + 8u] = c.z;\n  }\n}\n";

/* nvn_vk_m4.c, the translation of a light's fragment stage (Stage.rtsh): every shadow-map lookup goes through rt_sh(), which
 * answers with the ray-traced mask at unit 31 where that has an answer. The stage's own lookups stay, as the fallback. */
/* HL_RT_BAKE (1): how much of the game's baked light (light probes, lightmaps) stays under the bounce light. 1: all of it, giving way
 * where the bounce light is the stronger. 0: none, the rays' light alone, with HL_RT_PT_ENV for the set's open side: right in rooms with
 * lamps of their own (the main lobby, the guest hall), far too dark in rooms the bake alone lights (the restaurant's entrance, the film
 * studio), which have no light source a ray could find. So not the default until glowing surfaces are light sources.
 * shortcut: part of the stages' text, so fixed at the start; a constant buffer of our own for the stages when it must switch live. */
static float g_rt_bake = -1.0f; static int g_rt_bake_gen;      /* (HL_RT_CMD bake changes it while the game runs; gen: how often) */
static float rt_bake(void) { if (g_rt_bake < 0.0f) { g_rt_bake = rt_env("HL_RT_BAKE", 1.0f); if (g_rt_bake < 0.0f) g_rt_bake = 0.0f; } return g_rt_bake; }
static int rt_bake_gen(void) { return g_rt_bake_gen; }
static int rt_has(const char *p, size_t n, const char *s) { size_t k = strlen(s); for (; n >= k; p++, n--) if (!memcmp(p, s, k)) return 1; return 0; }      /* memmem, which the UCRT (Windows) lacks */
/* k: the bake this stage is made for (SSrc.rtk) */
static void rt_shadow_text(MxOut *out, unsigned tex_base, int kind, float k) {
    char *m = strstr(out->glsl, "void main() {\n");
    if (!m || out->nsmp >= 64 || (out->tex_units >> 31 & 1)) return;
    FsrStr s = {0};
    if (kind == 2) {
        /* A material's stage. LM3's ambient light is baked: four light probes around the object, blended in the vertex stage
         * into output 12, which the material adds. The probes hold the room's bounced light and its baked lamps, which no
         * light draw brings. So the bounce light (unit 31, half size; black while it is off) takes the probes' place only up
         * to what it brings itself: the larger of the two counts, never both. 2: the materials' scale of the light image. */
        char decl[600];
        if (!strstr(m, "in_attr12[")) return;
        snprintf(decl, sizeof decl, "layout(set = 1, binding = %u) uniform sampler2D rt_mask;\nvec4 rt_a12;\nvoid main() {\n rt_a12 = in_attr12;\n"
                 " { ivec2 rs = textureSize(rt_mask, 0); rt_a12.rgb = max(in_attr12.rgb * (rs.x > 1 ? %.6f : 1.0) - 2.0 * textureLod(rt_mask, gl_FragCoord.xy / vec2(2 * rs), 0.0).rgb, vec3(0.0)); }\n", tex_base + 31, k);
        fsr_put(&s, out->glsl, (size_t)(m - out->glsl)); fsr_put(&s, decl, strlen(decl));
        for (const char *q = m + 14; *q; ) {
            if (!strncmp(q, "in_attr12[", 10)) { fsr_put(&s, "rt_a12[", 7); q += 10; }
            else { fsr_put(&s, q, 1); q++; }
        }
        free(out->glsl); out->glsl = s.p;
        out->smp[out->nsmp].unit = 31; out->smp[out->nsmp].shadow = 0; out->smp[out->nsmp].binding = (uint16_t)(tex_base + 31); snprintf(out->smp[out->nsmp].type, sizeof out->smp[0].type, "sampler2D");
        out->nsmp++;
        return;
    }
    char decl[1024], lm[40] = "Shadow", lm2[40] = "";
    /* A material with a lightmap (0x40 + its unit): static geometry's baked light, the same rule as the probes'. The stage adds
     * lightmap x 4 x its constant 1 beside light image x 2 x the baked mask, so the bounce light is taken off it whole.
     * shortcut: the factor is by eye (the main lobby's brightness against the game's), not from the stage's constants; read constant 1 and the mask when a room is off. */
    if (kind >= 0x40) {
        snprintf(lm, sizeof lm, "mx_t%d_sampler2D", kind - 0x40);
        if (!strstr(m, lm)) return;
        snprintf(decl, sizeof decl, "layout(set = 1, binding = %u) uniform sampler2D rt_mask;\n"
                 "vec4 rt_sh(vec4 v) { ivec2 rs = textureSize(rt_mask, 0); v.rgb = max(v.rgb * (rs.x > 1 ? %.6f : 1.0) - 1.0 * textureLod(rt_mask, gl_FragCoord.xy / vec2(2 * rs), 0.0).rgb, vec3(0.0)); return v; }\n"
                 /* the texture after the lightmap: how much of the lamps' light the bake lets through there (its shadows of its own lights).
                    Without the bake the rays find the shadows: all of it (the stage reads the value as a float's bits) */
                 "uvec4 rt_mk(uvec4 v) { return textureSize(rt_mask, 0).x > 1 ? uvec4(0x3f800000u) : v; }\n", tex_base + 31, k);
        if (k == 0.0f) snprintf(lm2, sizeof lm2, "mx_t%d_usampler2D", kind - 0x40 + 1);
    } else
    snprintf(decl, sizeof decl, "layout(set = 1, binding = %u) uniform sampler2D rt_mask;\n"
             /* four taps between the pixels with a linear sampler: a 3 x 3 tent, which takes the rays' dither out of a shadow's soft edge */
             "float rt_m() { vec2 s = 1.0 / vec2(textureSize(rt_mask, 0)), c = gl_FragCoord.xy * s, h = 0.5 * s;\n"
             "  return 0.25 * (textureLod(rt_mask, c + vec2(-h.x, -h.y), 0.0).r + textureLod(rt_mask, c + vec2(h.x, -h.y), 0.0).r + textureLod(rt_mask, c + vec2(-h.x, h.y), 0.0).r + textureLod(rt_mask, c + h, 0.0).r); }\n"
             "float rt_sh(float s) { float m = rt_m(); return m > 1.5 ? s : m; }\nvec4 rt_sh(vec4 s) { float m = rt_m(); return m > 1.5 ? s : vec4(m); }\n", tex_base + 31);
    fsr_put(&s, out->glsl, (size_t)(m - out->glsl)); fsr_put(&s, decl, strlen(decl));
    for (const char *l = m; *l; ) {
        const char *e = strchr(l, '\n'); e = e ? e + 1 : l + strlen(l);
        const char *q = l;
        while (q < e) {
            const char *close = NULL, *wrap = "rt_sh(";
            if (!strncmp(q, "texture", 7) && (q == l || (!isalnum((unsigned char)q[-1]) && q[-1] != '_'))) {      /* a texture call: to its closing bracket */
                const char *b = q; int depth = 0;
                while (b < e && *b != '(') b++;
                for (; b < e; b++) { if (*b == '(') depth++; else if (*b == ')' && !--depth) { close = b + 1; break; } }
                if (close && lm2[0] && rt_has(q, (size_t)(close - q), lm2)) wrap = "rt_mk(";
                else if (close && !rt_has(q, (size_t)(close - q), lm)) close = NULL;
            }
            if (close) { fsr_put(&s, wrap, 6); fsr_put(&s, q, (size_t)(close - q)); fsr_put(&s, ")", 1); q = close; }
            else { fsr_put(&s, q, 1); q++; }
        }
        l = e;
    }
    free(out->glsl); out->glsl = s.p;
    out->smp[out->nsmp].unit = 31; out->smp[out->nsmp].shadow = 0; out->smp[out->nsmp].binding = (uint16_t)(tex_base + 31); snprintf(out->smp[out->nsmp].type, sizeof out->smp[0].type, "sampler2D");
    out->nsmp++;
}

static int rt_setup(void) {                        /* render thread, once */
    if (D.use_rp || !D.has_vids || !D.has_push) { rt_off("it needs dynamic rendering, VK_EXT_vertex_input_dynamic_state and VK_KHR_push_descriptor"); return 0; }
    if (!D.f12.shaderSampledImageArrayNonUniformIndexing || !D.f2.features.shaderSampledImageArrayDynamicIndexing) { rt_off("the device cannot pick a texture of an array per pixel (the materials' colours)"); return 0; }
    if (!g_rt_as.accelerationStructure || !g_rt_rq.rayQuery || !g_rt_xfb.transformFeedback || !D.f12.bufferDeviceAddress) { rt_off("the device has the extensions but not the features (acceleration structure, ray query, transform feedback, buffer device address)"); return 0; }
    if (!fmt_supported(VK_FORMAT_R16G16_SFLOAT, VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT | VK_FORMAT_FEATURE_BLIT_SRC_BIT)) { rt_off("no RG16F storage images"); return 0; }
#define RTF(v, name) v = (void *)vkGetDeviceProcAddr(V.device, name); if (!v) { rt_off("the driver does not export " name); return 0; }
    RTF(rt_BindXfb, "vkCmdBindTransformFeedbackBuffersEXT") RTF(rt_BeginXfb, "vkCmdBeginTransformFeedbackEXT") RTF(rt_EndXfb, "vkCmdEndTransformFeedbackEXT")
    RTF(rt_CreateAs, "vkCreateAccelerationStructureKHR") RTF(rt_DestroyAs, "vkDestroyAccelerationStructureKHR") RTF(rt_AsSizes, "vkGetAccelerationStructureBuildSizesKHR")
    RTF(rt_BuildAs, "vkCmdBuildAccelerationStructuresKHR") RTF(rt_AsAddr, "vkGetAccelerationStructureDeviceAddressKHR") RTF(rt_BufAddr, "vkGetBufferDeviceAddress") RTF(rt_DispatchBase, "vkCmdDispatchBase") RTF(rt_FillBuf, "vkCmdFillBuffer")
#undef RTF
    {   /* the capture: the vertex stage's constant buffers 1 .. 17 and the inverse projection at 60 */
        VkDescriptorSetLayoutBinding lb[18];
        for (uint32_t n = 0; n < 18; n++) { VkDescriptorSetLayoutBinding b = {n < 17 ? n + 1 : 60u, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT, NULL}; lb[n] = b; }
        VkDescriptorSetLayoutCreateInfo li = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        li.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR; li.bindingCount = 18; li.pBindings = lb;
        VKC(vkCreateDescriptorSetLayout(V.device, &li, NULL, &H.cap_dl));
        VkPushConstantRange pr = {VK_SHADER_STAGE_VERTEX_BIT, 0, 16};
        VkPipelineLayoutCreateInfo pli = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        pli.setLayoutCount = 1; pli.pSetLayouts = &H.cap_dl; pli.pushConstantRangeCount = 1; pli.pPushConstantRanges = &pr;
        VKC(vkCreatePipelineLayout(V.device, &pli, NULL, &H.cap_pl));
    }
    {   static const VkDescriptorType ty[9] = {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
                                               VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER};
        VkDescriptorSetLayoutBinding lb[9];
        for (uint32_t i = 0; i < 9; i++) { VkDescriptorSetLayoutBinding b = {i, ty[i], 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL}; lb[i] = b; }
        VkDescriptorSetLayoutCreateInfo li = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        li.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR; li.bindingCount = 9; li.pBindings = lb;
        VKC(vkCreateDescriptorSetLayout(V.device, &li, NULL, &H.dl));
        VkPushConstantRange pc = {VK_SHADER_STAGE_COMPUTE_BIT, 0, 128};
        VkDescriptorSetLayoutBinding mb = {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, RT_MATS, VK_SHADER_STAGE_COMPUTE_BIT, NULL};      /* set 1: the materials' colour textures */
        VkDescriptorSetLayoutCreateInfo mli = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        mli.bindingCount = 1; mli.pBindings = &mb;
        VKC(vkCreateDescriptorSetLayout(V.device, &mli, NULL, &H.mdl));
        VkDescriptorPoolSize ps = {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, RT_KEEP * RT_MATS};
        VkDescriptorPoolCreateInfo dpi = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        dpi.maxSets = RT_KEEP; dpi.poolSizeCount = 1; dpi.pPoolSizes = &ps;
        VKC(vkCreateDescriptorPool(V.device, &dpi, NULL, &H.mpool));
        VkDescriptorSetLayout ml[RT_KEEP], both[2] = {H.dl, H.mdl};
        for (int i = 0; i < RT_KEEP; i++) ml[i] = H.mdl;
        VkDescriptorSetAllocateInfo dai = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        dai.descriptorPool = H.mpool; dai.descriptorSetCount = RT_KEEP; dai.pSetLayouts = ml;
        VKC(vkAllocateDescriptorSets(V.device, &dai, H.mset));
        VkPipelineLayoutCreateInfo pli = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        pli.setLayoutCount = 2; pli.pSetLayouts = both; pli.pushConstantRangeCount = 1; pli.pPushConstantRanges = &pc;
        VKC(vkCreatePipelineLayout(V.device, &pli, NULL, &H.pl));
    }
    {   /* k_rt_split: vb (0), pos_vis (1), pos_back (2), push constant uint tris */
        VkDescriptorSetLayoutBinding lb[3];
        for (uint32_t i = 0; i < 3; i++) { VkDescriptorSetLayoutBinding b = {i, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL}; lb[i] = b; }
        VkDescriptorSetLayoutCreateInfo li = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        li.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR; li.bindingCount = 3; li.pBindings = lb;
        VKC(vkCreateDescriptorSetLayout(V.device, &li, NULL, &H.split_dl));
        VkPushConstantRange pc = {VK_SHADER_STAGE_COMPUTE_BIT, 0, 32};
        VkPipelineLayoutCreateInfo pli = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        pli.setLayoutCount = 1; pli.pSetLayouts = &H.split_dl; pli.pushConstantRangeCount = 1; pli.pPushConstantRanges = &pc;
        VKC(vkCreatePipelineLayout(V.device, &pli, NULL, &H.split_pl));
    }
    for (int p = 0; p < RT_PIPES; p++) {
        static const char *const body[RT_PIPES] = {k_rt_trace, k_rt_blur, k_rt_shadow, k_gi_trace, k_gi_temporal, k_gi_blur, k_gi_comp, k_rf_trace, k_pt_direct, k_em, k_rt_split};
        static const char *const what[RT_PIPES] = {"ray tracing, trace", "ray tracing, blur", "ray tracing, a light's shadow", "ray tracing, bounce light", "ray tracing, bounce light over time", "ray tracing, bounce light blur", "ray tracing, bounce light into the light image", "ray tracing, reflections", "path tracing, direct light", "ray tracing, the picture's lights", "ray tracing, triangle split"};
        VkShaderModule mod;
        if (p == 10) {
            mod = module_from_glsl(5, body[p], what[p], &g_spv_unused);
        } else {
            FsrStr src = {0};
            const char *mem = p == 2 ? "vec4 lp; mat4 lm;" : p >= 3 ? "vec4 k; mat4 pm;" : "vec4 k;", *fmt = p >= 3 ? "rgba16f" : "rg16f";
            const char *grd = "void main() {\n  ivec2 p = ivec2(gl_GlobalInvocationID.xy);\n  if (p.x >= int(u.sz.x) || p.y >= int(u.sz.y)) return;\n  vec2 uv = (vec2(p) + 0.5) / u.sz.xy;\n";
            int no_dbg = rt_env("HL_RT_DEBUG", 0.0f) == 0.0f;
            for (const char *c = k_rt_head; *c; c++) {
                if (*c == '@') fsr_put(&src, mem, strlen(mem));
                else if (*c == '$') fsr_put(&src, fmt, strlen(fmt));
                else {
                    fsr_put(&src, c, 1);
                    if (no_dbg && *c == '\n' && c > k_rt_head && !strncmp(k_rt_head, "#version 460\n", (size_t)(c - k_rt_head + 1))) {
                        fsr_put(&src, "#define RT_NO_DEBUG 1\n", 22); no_dbg = 0;
                    }
                }
            }
            fsr_put(&src, grd, strlen(grd));
            fsr_put(&src, body[p], strlen(body[p]));
            mod = module_from_glsl(5, src.p, what[p], &g_spv_unused);
            free(src.p);
        }
        if (!mod) { rt_off("a pass did not compile (the line before names it)"); return 0; }
        VkComputePipelineCreateInfo ci = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
        ci.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO; ci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT; ci.stage.module = mod; ci.stage.pName = "main"; ci.layout = p == 10 ? H.split_pl : H.pl;
        if (p == 2) ci.flags = VK_PIPELINE_CREATE_DISPATCH_BASE_BIT;      /* a light's shadow covers the light's part of the picture only */
        VkResult r = vkCreateComputePipelines(V.device, g_pcache, 1, &ci, NULL, &H.pipe[p]);
        vkDestroyShaderModule(V.device, mod, NULL);
        if (r != VK_SUCCESS) { rt_off("vkCreateComputePipelines failed"); return 0; }
    }
    VkSamplerCreateInfo si = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    si.magFilter = si.minFilter = VK_FILTER_NEAREST; si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    VKC(vkCreateSampler(V.device, &si, NULL, &H.smp));
    si.magFilter = si.minFilter = VK_FILTER_LINEAR; si.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR; si.maxLod = 16.0f;
    VKC(vkCreateSampler(V.device, &si, NULL, &H.lin));
    si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_REPEAT;      /* the materials' textures tile */
    VKC(vkCreateSampler(V.device, &si, NULL, &H.rep));
    H.geo.vb = rt_buf(192ull << 20, VK_BUFFER_USAGE_TRANSFORM_FEEDBACK_BUFFER_BIT_EXT | VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT, 0);      /* shortcut: 2 million triangles a frame, more are left out (counted) */
    H.inst = rt_buf(RT_KEEP * RT_INST * sizeof(VkAccelerationStructureInstanceKHR), VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR, 1);
    H.em_buf = rt_buf(16 + 144 * 48, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, 0);
    H.ok = 1;
    printf("nvn_vk_rt: hardware ray tracing (%s, experimental) is set up\n", (rt_mode() & 16) ? "path tracing" : "hybrid");
    return 1;
}

/* the capture pipeline of a vertex stage (render thread): the game's stage with its view-space position as one more output,
 * caught by transform feedback. NULL: none, or not this frame. */
static VkPipeline rt_pipe(VStage *vs, int now) {      /* now: a caster's: its shadow map may be drawn only once, so no waiting for a later frame */
    RtPipe *rp = NULL;
    for (unsigned i = vs->id & 4095, n = 0; n < 4096; i = (i + 1) & 4095, n++) {
        if (g_rtp[i].state && g_rtp[i].id == vs->id) return g_rtp[i].p;
        if (!g_rtp[i].state) { rp = &g_rtp[i]; break; }
    }
    SSrc src;
    if (!rp || (!now && H.pipes_frame >= RT_PIPES_A_FRAME)) return NULL;
    H.pipes_frame++;
    rp->id = vs->id; rp->state = -1; H.bad++;
    if (vs->nsmp || vs->ssbos || vs->images || !ssrc_of(&src, R.prog[0], 0)) return NULL;
    MxIn in; MxOut out;
    memset(&in, 0, sizeof in); memset(&out, 0, sizeof out);
    in.stage = 0; in.code = src.code; in.code_len = src.code_len; in.cdata = src.cdata; in.cdata_size = src.cdata ? src.cdata_size : 0;
    in.int_attrs = vs->key[0]; in.sint_attrs = vs->key[1]; in.int_tex = vs->key[2]; in.sint_tex = vs->key[3];
    in.target = 1; in.ssbo_base = 20; in.image_base = 32; in.wmask_binding = 38; in.loopdebug = vk_loopdebug();      /* as fsr_mv_build */
    if (!mx_translate(&in, &out)) return NULL;
    int loc = 0;
    while (loc < 32 && (out.out_attr >> loc & 1)) loc++;
    char *m = strstr(out.glsl, "void main() {\n");
    VkShaderModule vm = NULL;
    uint64_t vh = 0;
    if (m && loc < 31 && !out.nsmp && !out.ssbos && !out.images) {
        FsrStr s = {0};
        char tail[900];
        int loc2 = loc + 1;
        while (loc2 < 32 && (out.out_attr >> loc2 & 1)) loc2++;
        fsr_put(&s, out.glsl, (size_t)(m - out.glsl)); fsr_put(&s, "void mx_body() {\n", 17); fsr_put(&s, m + 14, strlen(m + 14));
        if (loc2 < 32) snprintf(tail, sizeof tail, "layout(std430, set = 0, binding = 60) readonly buffer RTU { mat4 rt_ip; float rt_cull; float rt_mat; };\n"
                 "layout(location = %d, xfb_buffer = 0, xfb_offset = 0, xfb_stride = 32) out vec4 rt_pos;\n"
                 "layout(location = %d, xfb_buffer = 0, xfb_offset = 16) out vec4 rt_uv;\n"      /* LM3's stages give the first texture coordinates in output 9 */
                 "void main() {\n mx_body();\n vec4 v = rt_ip * gl_Position;\n rt_pos = vec4(v.xyz / v.w, rt_cull);\n rt_uv = vec4(%s, rt_mat, 0.0);\n"
                 " if (!(dot(rt_pos.xyz, rt_pos.xyz) < 1e12)) rt_pos.xyz = vec3(uintBitsToFloat(0x7fc00000u));\n}\n", loc, loc2, (out.out_attr >> 9 & 1) ? "out_attr9.xy" : "0.0, 0.0");
        else tail[0] = 0;      /* not finite: NaN, a triangle the structure leaves out */
        fsr_put(&s, tail, strlen(tail));
        vm = module_from_glsl(0, s.p, "ray tracing, a vertex stage", &vh);
        free(s.p);
    }
    free(out.glsl);
    if (!vm) return NULL;
    VkPipelineShaderStageCreateInfo st = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
    st.stage = VK_SHADER_STAGE_VERTEX_BIT; st.module = vm; st.pName = "main";
    VkPipelineInputAssemblyStateCreateInfo ia = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineRasterizationStateCreateInfo rs = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rs.rasterizerDiscardEnable = VK_TRUE; rs.polygonMode = VK_POLYGON_MODE_FILL; rs.lineWidth = 1.0f;
    VkDynamicState dyn[1] = {VK_DYNAMIC_STATE_VERTEX_INPUT_EXT};
    VkPipelineDynamicStateCreateInfo ds = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    ds.dynamicStateCount = 1; ds.pDynamicStates = dyn;
    VkPipelineRenderingCreateInfo ren = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
    VkGraphicsPipelineCreateInfo gi = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    gi.pNext = &ren; gi.stageCount = 1; gi.pStages = &st; gi.pInputAssemblyState = &ia; gi.pRasterizationState = &rs; gi.pDynamicState = &ds; gi.layout = H.cap_pl;
    VkResult r = cpf_make(1, fnv(vh, "rt", 2), &gi, &rp->p);      /* [Witch Time issue 368] the game's vertex stage: the driver-fault guard */
    vkDestroyShaderModule(V.device, vm, NULL);
    if (r != VK_SUCCESS) { rp->p = NULL; return NULL; }
    rp->state = 1; H.bad--; H.pipes++;
    return rp->p;
}

static RtLight *rt_light_of(Tex *t, int make) {
    int i;
    for (i = 0; i < 64 && g_rtl[i].t; i++) if (g_rtl[i].t == t) return &g_rtl[i];
    if (!make || i == 64) return NULL;
    g_rtl[i].t = t;
    return &g_rtl[i];
}
/* nvn_vk_draw.c draw_prepare: 1 a draw of the pre-pass (depth + R32UI + RGBA8UI, depth written, a fragment stage);
 * 2 a shadow map's draw (D16 alone, depth written), while the shadows are on: a caster; 0 neither */
static int rt_wants(VStage *fs, int other_stages) {
    H.open = 0;                                    /* (a draw prepared twice, or one not noted: nothing to commit) */
    if (!rt_on() || !rt_mode() || !R.depth.tex || R.depth.tex->dead || !((R.ds >> 1) & 1)) return 0;
    int kind = R.ncol == 2 && fs && R.col[0].tex && R.col[0].tex->b.format == 0xb && R.depth.tex->b.width >= 640 ? 1 :
               !R.ncol && R.depth.tex->b.format == 0x32 && (rt_mode() & 18) && R.ubo[0][0].addr && R.ubo[0][0].size >= 64 ? 2 : 0;
    if (kind && other_stages) { H.left_out++; return 0; }
    return kind;
}
static uint64_t rt_fnv(uint64_t h, const void *p, size_t n) {
    const uint8_t *b = (const uint8_t *)p;
    if (n >= 32) {
        uint64_t h0 = h, h1 = h ^ 0x9e3779b97f4a7c15ull, h2 = h ^ 0xbf58476d1ce4e5b9ull, h3 = h ^ 0x94d049bb133111ebull;
        while (n >= 32) {
            uint64_t v0, v1, v2, v3;
            memcpy(&v0, b, 8); memcpy(&v1, b + 8, 8); memcpy(&v2, b + 16, 8); memcpy(&v3, b + 24, 8);
            h0 = (h0 ^ v0) * 0x100000001b3ull; h1 = (h1 ^ v1) * 0x100000001b3ull;
            h2 = (h2 ^ v2) * 0x100000001b3ull; h3 = (h3 ^ v3) * 0x100000001b3ull;
            b += 32; n -= 32;
        }
        h = (h0 ^ (h1 * 0x9e3779b97f4a7c15ull) ^ (h2 * 0xbf58476d1ce4e5b9ull) ^ (h3 * 0x94d049bb133111ebull)) * 0x100000001b3ull;
    }
    while (n >= 8) { uint64_t v; memcpy(&v, b, 8); h ^= v; h *= 0x100000001b3ull; b += 8; n -= 8; }
    while (n--) { h ^= *b++; h *= 0x100000001b3ull; }
    return h;
}
static uint32_t rt_sig_bump(uint64_t sig) {
    RtSig *free_ = NULL;
    for (unsigned i = (unsigned)(sig ^ (sig >> 32)), n = 0; n < 16; i++, n++) {
        RtSig *s = &g_rtsig[i & 4095];
        if (s->sig == sig) {
            if (s->frame == F.frame - 1) { s->frame = F.frame; if (s->streak < 1000) s->streak++; }
            else if (s->frame != F.frame) { s->frame = F.frame; s->streak = 1; }
            return s->streak;
        }
        if (!free_ && (!s->sig || s->frame < F.frame - 16)) free_ = s;
    }
    if (free_) { free_->sig = sig; free_->frame = F.frame; free_->streak = 1; }
    return 1;
}
static int rt_watch_hash(uint64_t addr, uint64_t size, uint64_t *out_hash) {
    if (!addr || !size || size > (4ull << 20)) return 0;
    RtVbCache *e = NULL, *free_ = NULL;
    unsigned h0 = (unsigned)(((addr >> 4) ^ (size * 0x9e3779b1u)) * 2654435761u);
    for (unsigned n = 0; n < 16; n++) {
        RtVbCache *c = &g_rtvb[(h0 + n) & 4095];
        if (c->addr == addr && c->size == size) { e = c; break; }
        if (!free_ && (!c->addr || c->used < F.frame - 120)) free_ = c;
    }
    if (!e) {
        if (!free_) return 0;
        e = free_; memset(e, 0, sizeof *e); e->addr = addr; e->size = size;
    }
    e->used = F.frame;
    if (e->cool > F.frame) return 0;
    uint64_t st = nvn_front_mem_stamp(P(addr), size);
    if (e->valid && st && st == e->stamp) { *out_hash = e->hash; return 1; }
    uint64_t nh = rt_fnv(0xcbf29ce484222325ull, P(addr), size);
    if (e->valid && nh != e->hash) {
        e->hash = nh; e->stamp = st; e->cool = F.frame + 120;
        return 0;
    }
    e->hash = nh; e->stamp = st; e->valid = 1;
    *out_hash = nh;
    return 1;
}
/* draw_prepare, after the game's vertex buffers are bound (as fsr_mv_record): the draw's state as the command buffer has it now */
static void rt_record(int kind, VStage *vs, const BufRef *bufs, uint32_t vnb, const VkVertexInputBindingDescription2EXT *vbd, uint32_t vna, const VkVertexInputAttributeDescription2EXT *vad,
                      const VkBuffer *vb, const VkDeviceSize *vo, VRes **vkept, int from_cb) {
    if (H.ok == 0 && !rt_setup()) return;
    RtList *ls = kind == 1 ? &H.main : &H.cast;
    if (kind == 1) {
        if (H.frame != F.frame) {
            H.frame = F.frame; ls->n = 0; ls->verts = 0; H.pipes_frame = 0; H.depth = R.depth.tex; H.gbuf = R.col[0].tex;
            if (R.cam_seq) H.cam = game_cam_ring[R.cam_seq & 15u];
        }
        if (H.depth != R.depth.tex) return;        /* (shortcut, as the velocity pass: the first depth image of the frame is the scene's) */
    } else {
        RtLight *l = rt_light_of(R.depth.tex, 1);
        if (!l) { H.left_out++; return; }
        H.cast_frame = F.frame;                    /* (rt_draw captured an earlier frame's before this one's first) */
    }
    if (from_cb || vnb > 17 || vna > 16 || g_dsh_topo != (int)VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST) { H.left_out++; return; }
    VkPipeline p = rt_pipe(vs, kind == 2);
    if (!p) { H.left_out++; return; }
    if (ls->n == ls->cap) { ls->cap = ls->cap ? ls->cap * 2 : 256; ls->d = realloc(ls->d, (size_t)ls->cap * sizeof *ls->d); }
    RtDraw *rd = &ls->d[ls->n];
    MvDraw *e = &rd->d;
    e->gen = (uint32_t)R.ring_gen; e->p = p; e->nb = 0;
    const float *cm = H.cam.m;
    int cam_ok = kind == 1 && R.cam_seq && cm[28] == 0.0f && cm[29] == 0.0f && cm[30] < -0.5f && cm[31] == 0.0f;
    uint8_t is_st = (cam_ok && R.ubo[0][0].addr && R.ubo[0][0].size >= 128 && R.ubo[0][0].size <= 8192) ? 1 : 0;
    uint64_t sig = 0xcbf29ce484222325ull;
    if (is_st) {
        const float *q = (const float *)P(R.ubo[0][0].addr);
        if (fabsf(q[3]) > 1e-4f || fabsf(q[7]) > 1e-4f || fabsf(q[11]) > 1e-4f || fabsf(q[15] - 1.0f) > 1e-3f) {
            is_st = 0;
        } else {                                   /* c3[0..15] is transpose(View * Model); recover world-space Model = inv(View) * MV and quantize to 1 mm */
            int32_t mq[12];
            for (int r = 0; r < 3; r++) for (int c = 0; c < 4; c++) {
                float v = cm[48 + r * 4] * q[c * 4] + cm[48 + r * 4 + 1] * q[c * 4 + 1] + cm[48 + r * 4 + 2] * q[c * 4 + 2] + cm[48 + r * 4 + 3] * q[c * 4 + 3];
                if (!(v > -1e5f && v < 1e5f)) { is_st = 0; break; }
                mq[r * 4 + c] = (int32_t)lrintf(v * 1000.0f);
            }
            if (is_st) {
                uint64_t hdr[3] = {vs->id, ((uint64_t)g_dsh.cull << 32) | g_dsh.ff, ((uint64_t)vnb << 32) | vna};
                sig = rt_fnv(sig, hdr, sizeof hdr);
                sig = rt_fnv(sig, mq, sizeof mq);
                if (R.ubo[0][0].size > 128) sig = rt_fnv(sig, (const uint8_t *)q + 128, R.ubo[0][0].size - 128);
                if (vnb) sig = rt_fnv(sig, vbd, vnb * sizeof *vbd);
                if (vna) sig = rt_fnv(sig, vad, vna * sizeof *vad);
                for (uint32_t sm = R.vi_streams & 0xffffu; sm; sm &= sm - 1) {
                    int si = __builtin_ctz(sm);
                    if (!R.vbuf[si].addr || !R.vbuf[si].size) continue;
                    uint64_t sh[2] = {(uint64_t)si, R.vbuf[si].size};
                    sig = rt_fnv(sig, sh, sizeof sh);
                    if (vkept[si]) {
                        uint64_t kh[2] = {R.vbuf[si].addr, (uint64_t)(uintptr_t)vkept[si]->buf};
                        sig = rt_fnv(sig, kh, sizeof kh);
                    } else if (R.vbuf[si].size <= 4096) {
                        sig = rt_fnv(sig, P(R.vbuf[si].addr), R.vbuf[si].size);
                    } else {
                        uint64_t vh;
                        if (rt_watch_hash(R.vbuf[si].addr, R.vbuf[si].size, &vh)) sig = rt_fnv(sig, &vh, 8);
                        else { is_st = 0; break; }
                    }
                }
            }
        }
    }
    for (unsigned n = 1, ib = 0; n < 18; n++) {    /* the vertex stage's buffers lead draw_prepare's list, in this order */
        if (!(vs->cbufs >> n & 1)) continue;
        const BufRef *b = &bufs[ib++];
        if (!b->zero && b->buf != R.ring && b->buf != R.ring_gpu) { H.left_out++; return; }      /* (ring_gpu: the ring's video-memory mirror, HL_VK_RING_DEV) */
        e->b[e->nb].binding = n; e->b[e->nb].buf = b->zero ? R.zero : b->buf; e->b[e->nb].off = b->zero ? 0 : b->off; e->b[e->nb].range = b->zero ? 65536 : b->size; e->nb++;
        if (is_st && n != 3) {                     /* hash every non-c3 constant buffer's contents from cached system RAM */
            uint64_t bn = ((uint64_t)n << 32) | (b->zero ? 0u : (uint32_t)b->size);
            sig = rt_fnv(sig, &bn, 8);
            if (!b->zero) {
                if (n == 2) sig = rt_fnv(sig, R.c2[0], sizeof R.c2[0]);
                else if (n >= 4) {
                    Range ru = R.ubo[0][n - 3];
                    if (!ru.addr || ru.size > 8192) is_st = 0;
                    else sig = rt_fnv(sig, P(ru.addr), ru.size);
                }
            }
        }
    }
    e->vnb = vnb; e->vna = vna;
    memcpy(e->vbd, vbd, vnb * sizeof *vbd); memcpy(e->vad, vad, vna * sizeof *vad); memcpy(e->vb, vb, vnb * sizeof *vb); memcpy(e->vo, vo, vnb * sizeof *vo);
    for (int i = 0; i < 16; i++) if (vkept[i] && vkept[i]->busy < R.serial + 256) vkept[i]->busy = R.serial + 256;      /* a kept buffer dropped before the capture stays until it has run */
    e->cull = g_dsh.cull; e->ff = g_dsh.ff;
    e->pc[0] = (uint32_t)R.alpha_func; memcpy(&e->pc[1], &R.alpha_ref, 4); memcpy(&e->pc[2], &R.point_size, 4);
    if (is_st) sig = rt_fnv(sig, e->pc, 12);
    rd->sig = sig; rd->is_static = is_st;
    if (kind == 2) {                               /* a caster: the world from the light's clip space, the inverse of this draw's own c3 */
        rd->l = rt_light_of(R.depth.tex, 0);
        const float *q = (const float *)P(R.ubo[0][0].addr);
        double lvp[16], inv[16];
        for (int r = 0; r < 4; r++) for (int c = 0; c < 4; c++) lvp[r * 4 + c] = q[c * 4 + r];
        fsr_inv4(lvp, inv);
        for (int r = 0; r < 4; r++) for (int c = 0; c < 4; c++) rd->m[c * 4 + r] = (float)inv[r * 4 + c];
    }
    H.open = kind;
}
/* which mesh a draw draws: its first vertex stream's place in the game's memory and the draw's numbers. The pre-pass and the
 * material pass draw a mesh with the same ones, and only the material pass has the colour texture bound. */
static uint64_t rt_mesh_key(uint32_t count, uint32_t first, int32_t base) {
    for (uint32_t sm = R.vi_streams & 0xffffu; sm; sm &= sm - 1) {
        int i = __builtin_ctz(sm);
        if (R.vbuf[i].addr) return (R.vbuf[i].addr * 0x9e3779b97f4a7c15ull) ^ ((uint64_t)count << 40) ^ ((uint64_t)first << 20) ^ (uint32_t)base;
    }
    return 0;
}
static RtMat *rt_mat_at(uint64_t key, int make) {
    RtMat *free_ = NULL;
    for (unsigned i = (unsigned)(key >> 44), n = 0; n < 16; i++, n++) {
        RtMat *m = &g_rtm[i & 8191];
        if (m->key == key) return m;
        if (!free_ && (!m->key || m->frame < F.frame - 600)) free_ = m;      /* (a mesh not drawn for 600 frames gives its place up) */
    }
    return make ? free_ : NULL;
}
/* the slot of a mesh's colour texture in this frame's set (0: not known: its material draw comes later in its first frame) */
static int rt_mat_slot(uint64_t key) {
    RtMat *m = key ? rt_mat_at(key, 0) : NULL;
    if (!m || m->frame < F.frame - 60 || !m->t || m->t->dead) return 0;      /* shortcut: the texture is taken to live as long as its mesh was drawn with it recently */
    for (int i = 1; i < H.nslot; i++) if (H.slot[i] == m->t) return i;
    if (H.nslot >= RT_MATS) return 0;
    H.slot[H.nslot] = m->t;
    return H.nslot++;
}
/* before the bounce light's passes: this frame's set, every slot a view (mid grey where there is no texture, or it is not ready) */
static void rt_mats_set(void) {
    static VkDescriptorImageInfo ii[RT_MATS];
    H.mats_known = 0;
    int changed = !H.mset_cur;
    for (int i = 0; i < RT_MATS; i++) {
        Tex *t = i && i < H.nslot ? H.slot[i] : NULL;
        VTex *vt = t ? vt_get(t) : NULL;
        ii[i].sampler = H.rep; ii[i].imageView = H.grey.all; ii[i].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
        if (vt && vt->samples == 1 && vt->aspect == VK_IMAGE_ASPECT_COLOR_BIT && vt->layout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) {
            EView e;
            eview_of(t, vt, NULL, &e);
            if (target_dim(e.target) == DIM_2D) { ii[i].imageView = vt_view(vt, &e, DIM_2D, 0); ii[i].imageLayout = vt->layout; H.mats_known++; }
        }
        if (ii[i].imageView != H.mset_v[i] || ii[i].imageLayout != H.mset_l[i]) changed = 1;
    }
    cmd_begin();                                   /* (vt_get may have given the command buffer to the GPU) */
    if (!changed) return;                          /* identical descriptor views: reuse H.mset_cur with zero vkUpdateDescriptorSets */
    H.mset_idx = (H.mset_idx + 1) % RT_KEEP;
    H.mset_cur = H.mset[H.mset_idx];
    for (int i = 0; i < RT_MATS; i++) { H.mset_v[i] = ii[i].imageView; H.mset_l[i] = ii[i].imageLayout; }
    VkWriteDescriptorSet w = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    w.dstSet = H.mset_cur; w.dstBinding = 0; w.descriptorCount = RT_MATS; w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; w.pImageInfo = ii;
    vkUpdateDescriptorSets(V.device, 1, &w, 0, NULL);
}
/* after the game's own draw call: the draw's numbers */
static void rt_commit(int indexed, VkBuffer ib, VkDeviceSize iboff, VkIndexType it, uint32_t count, uint32_t inst, uint32_t first, int32_t base, uint32_t first_inst, VRes *ikept, uint64_t ib_addr) {
    uint64_t key = H.mat_pending || H.open == 1 ? rt_mesh_key(count, first, base) : 0;
    if (H.mat_pending) {                           /* a material draw: its mesh has this colour texture */
        RtMat *m = key ? rt_mat_at(key, 1) : NULL;
        if (m) { m->key = key; m->t = H.mat_pending; m->frame = F.frame; }
        H.mat_pending = NULL;
    }
    if (!H.open) return;
    RtList *ls = H.open == 1 ? &H.main : &H.cast;
    H.open = 0;
    if (!inst) inst = 1;
    count -= count % 3;
    uint64_t nv = (uint64_t)count * inst;
    if (!count || (indexed && ib != R.ring && ib != R.ring_gpu && !ikept)) { H.left_out++; return; }
    if (((uint64_t)ls->verts + nv) * (RT_VF * 4) > (ls == &H.main ? H.geo.vb.size : 256ull << 20)) { H.over++; return; }
    if (ikept && ikept->busy < R.serial + 256) ikept->busy = R.serial + 256;
    RtDraw *rd = &ls->d[ls->n];
    rd->vkey = key;
    if (ls == &H.main && rd->is_static) {
        if (indexed && !ikept) {
            uint64_t ib_bytes = (uint64_t)count << (it == VK_INDEX_TYPE_UINT8_EXT ? 0 : it == VK_INDEX_TYPE_UINT16 ? 1 : 2);
            if (!ib_addr) {
                rd->is_static = 0;
            } else {
                uint64_t di[4] = {ib_bytes, ((uint64_t)indexed << 32) | (uint32_t)it, ((uint64_t)count << 32) | inst, ((uint64_t)first << 32) | (uint32_t)base};
                rd->sig = rt_fnv(rd->sig, di, sizeof di);
                rd->sig = rt_fnv(rd->sig, &first_inst, 4);
                if (ib_bytes <= 4096) rd->sig = rt_fnv(rd->sig, P(ib_addr), ib_bytes);
                else {
                    uint64_t ih;
                    if (rt_watch_hash(ib_addr, ib_bytes, &ih)) rd->sig = rt_fnv(rd->sig, &ih, 8);
                    else rd->is_static = 0;
                }
            }
        } else {
            uint64_t di[5] = {(uint64_t)(uintptr_t)ib, iboff, ((uint64_t)indexed << 32) | (uint32_t)it, ((uint64_t)count << 32) | inst, ((uint64_t)first << 32) | (uint32_t)base};
            rd->sig = rt_fnv(rd->sig, di, sizeof di);
            rd->sig = rt_fnv(rd->sig, &first_inst, 4);
        }
        if (rd->is_static) {
            uint32_t sk = rt_sig_bump(rd->sig);
            if (sk < 24) rd->is_static = 0;
        }
    }
    MvDraw *e = &ls->d[ls->n++].d;
    e->indexed = indexed; e->ib = ib; e->iboff = iboff; e->it = it; e->count = count; e->inst = inst; e->first = first; e->base = base; e->first_inst = first_inst;
    ls->verts += (uint32_t)nv;
}

/* A list's draws once more, into `dst` from vertex `at` on; returns the vertices written.
 * ip: the pre-pass's draws (the inverse projection: view space, with each draw's culling rule); NULL: casters, each with its own
 * matrix (world space, no rule). A draw whose bytes went with a ring wrap: the pre-pass gives up the frame (0: last frame's
 * structure stays), a caster is left out. */
/* filter: 0 all draws, 1 static only, 2 dynamic only. Returns vertices written, or ~0u if a pre-pass draw went stale (ring wrap). */
static uint32_t rt_capture(RtList *ls, VkBuffer dst, uint32_t at, const float *ip, int filter, uint32_t *b_off, uint32_t *b_cnt) {
    uint32_t at0 = at;
    if (ls->n + 1 > H.cap_cap) {
        H.cap_cap = ls->n + 256;
        H.cap_off = realloc(H.cap_off, (size_t)H.cap_cap * sizeof *H.cap_off);
        H.cap_ord = realloc(H.cap_ord, (size_t)H.cap_cap * sizeof *H.cap_ord);
    }
    uint64_t *off = H.cap_off;
    int *ord = H.cap_ord;
    int bn[2] = {0, 0}, sel_n = 0;
    for (int i = 0; i < ls->n; i++) {              /* each draw's block: the matrix, its culling rule (-1, 0 none, 1), its material's slot */
        if (filter == 1 && !ls->d[i].is_static) continue;
        if (filter == 2 && ls->d[i].is_static) continue;
        float u[20];
        const MvDraw *e = &ls->d[i].d;
        int f = e->cull == VK_CULL_MODE_BACK_BIT ? 1 : e->cull == VK_CULL_MODE_FRONT_BIT ? -1 : 0;
        if (e->ff != VK_FRONT_FACE_COUNTER_CLOCKWISE) f = -f;
        if (ip) bn[f != 0 ? 0 : 1]++;
        memcpy(u, ip ? ip : ls->d[i].m, 64); u[16] = ip ? (float)f : 0.0f; u[17] = ip ? (float)rt_mat_slot(ls->d[i].vkey) : 0.0f;
        off[i] = ring_raw(u, sizeof u);
        sel_n++;
    }
    if (ip) {
        for (int i = 0; i < ls->n; i++) {
            if (filter == 1 && !ls->d[i].is_static) continue;
            if (filter == 2 && ls->d[i].is_static) continue;
            if (ls->d[i].d.gen != (uint32_t)R.ring_gen) { H.stale++; cmd_begin(); return ~0u; }      /* (after the uploads: they may wrap the ring) */
        }
        if (!sel_n) { b_off[0] = b_off[1] = at0 / 3; b_cnt[0] = b_cnt[1] = 0; return 0; }
        int bp[2] = {0, bn[0]};
        int bstart[2] = {0, bn[0]};
        for (int i = 0; i < ls->n; i++) {
            if (filter == 1 && !ls->d[i].is_static) continue;
            if (filter == 2 && ls->d[i].is_static) continue;
            const MvDraw *e = &ls->d[i].d;
            int f = e->cull == VK_CULL_MODE_BACK_BIT ? 1 : e->cull == VK_CULL_MODE_FRONT_BIT ? -1 : 0;
            if (e->ff != VK_FRONT_FACE_COUNTER_CLOCKWISE) f = -f;
            int bk = f != 0 ? 0 : 1;
            ord[bp[bk]++] = i;
        }
        for (int bk = 0; bk < 2; bk++) {           /* insertion sort by pipeline within bucket */
            for (int j = bstart[bk] + 1; j < bp[bk]; j++) {
                int idx = ord[j], k = j - 1;
                VkPipeline pk = ls->d[idx].d.p;
                while (k >= bstart[bk] && ls->d[ord[k]].d.p > pk) { ord[k + 1] = ord[k]; k--; }
                ord[k + 1] = idx;
            }
            uint32_t vcnt = 0;
            for (int j = bstart[bk]; j < bp[bk]; j++) vcnt += ls->d[ord[j]].d.count * ls->d[ord[j]].d.inst;
            b_off[bk] = (bk ? b_off[bk - 1] + b_cnt[bk - 1] : at0 / 3);
            b_cnt[bk] = vcnt / 3;
        }
    } else {
        if (!sel_n) return 0;
        for (int i = 0; i < ls->n; i++) ord[i] = i;
    }
    cmd_begin();                                   /* (an upload that wrapped the ring gave the command buffer to the GPU) */
    if (ip) fsr_barrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR, VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_TRANSFORM_FEEDBACK_BIT_EXT, VK_ACCESS_TRANSFORM_FEEDBACK_WRITE_BIT_EXT);
    VkRenderingInfo ri = {VK_STRUCTURE_TYPE_RENDERING_INFO};
    ri.renderArea.extent.width = ri.renderArea.extent.height = 1; ri.layerCount = 1;
    vkCmdBeginRendering(R.cmd, &ri);
    VkPipeline bound = NULL;
    int xfb_active = 0;
    RtLight *xfb_l = NULL;
    rc_flush();
    if (ip && sel_n) {
        VkDeviceSize o = (VkDeviceSize)at * (RT_VF * 4), size = H.geo.vb.size - o;
        rt_BindXfb(R.cmd, 0, 1, &dst, &o, &size);
        rt_BeginXfb(R.cmd, 0, 0, NULL, NULL);
        xfb_active = 1;
    }
    for (int oi = 0; oi < sel_n; oi++) {
        int i = ord[oi];
        const MvDraw *e = &ls->d[i].d;
        VkWriteDescriptorSet wr[20]; VkDescriptorBufferInfo bi[20];
        int k;
        RtLight *l = ip ? NULL : ls->d[i].l;
        if (e->gen != (uint32_t)R.ring_gen) { H.left_out++; continue; }
        if (l) {
            if (l->skip) continue;
            if (l != xfb_l) {
                if (xfb_active) { rt_EndXfb(R.cmd, 0, 0, NULL, NULL); xfb_active = 0; }
                dst = l->geo.vb.buf;
                VkDeviceSize o = (VkDeviceSize)l->verts * (RT_VF * 4), size = l->geo.vb.size - o;
                rt_BindXfb(R.cmd, 0, 1, &dst, &o, &size);
                rt_BeginXfb(R.cmd, 0, 0, NULL, NULL);
                xfb_active = 1; xfb_l = l;
            }
            l->verts += e->count * e->inst;
        }
        for (k = 0; k < e->nb; k++) {
            bi[k].buffer = e->b[k].buf; bi[k].offset = e->b[k].off; bi[k].range = e->b[k].range;
            wr[k] = (VkWriteDescriptorSet){VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, NULL, e->b[k].binding, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, NULL, &bi[k], NULL};
        }
        bi[k].buffer = R.ring; bi[k].offset = off[i]; bi[k].range = 80;
        wr[k] = (VkWriteDescriptorSet){VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, NULL, 60, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, NULL, &bi[k], NULL}; k++;
        if (e->p != bound) { vkCmdBindPipeline(R.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, e->p); bound = e->p; }
        vkCmdSetVertexInputEXT(R.cmd, e->vnb, e->vbd, e->vna, e->vad);
        if (e->vnb) vkCmdBindVertexBuffers(R.cmd, 0, e->vnb, e->vb, e->vo);
        vkCmdPushDescriptorSetKHR(R.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, H.cap_pl, 0, (uint32_t)k, wr);
        vkCmdPushConstants(R.cmd, H.cap_pl, VK_SHADER_STAGE_VERTEX_BIT, 0, 12, e->pc);
        if (e->indexed) vkCmdBindIndexBuffer(R.cmd, e->ib, e->iboff, e->it);
        if (e->indexed) vkCmdDrawIndexed(R.cmd, e->count, e->inst, e->first, e->base, e->first_inst);
        else vkCmdDraw(R.cmd, e->count, e->inst, e->first, e->first_inst);
        at += e->count * e->inst;
    }
    if (xfb_active) { rc_flush(); rt_EndXfb(R.cmd, 0, 0, NULL, NULL); }
    vkCmdEndRendering(R.cmd);
    R.pipe_bound = NULL; dsh_forget(); R.dyn_dirty = R.vi_dirty = R.dyn3_dirty = 1;      /* a pipeline and dynamic state of our own */
    return at - at0;
}

static void rt_as_fill(VkAccelerationStructureBuildGeometryInfoKHR *b, VkAccelerationStructureGeometryKHR *g, int top) {
    int q = (int)rt_env("HL_RT_AS_QUAL", 0.0f);
    memset(b, 0, sizeof *b);
    b->sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR; b->type = top ? VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR : VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
    b->flags = (top || q == 0) ? VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_BUILD_BIT_KHR : q == 2 ? VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR : 0;
    b->mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR; b->geometryCount = 1; b->pGeometries = g;
}
/* room for a structure of sz's size: made (again) when it is too small (the GPU waited for: the old one may be in use) */
static void rt_as_room(RtBuf *buf, VkAccelerationStructureKHR *as, uint64_t *addr, const VkAccelerationStructureBuildSizesInfoKHR *sz, int top) {
    cmd_wait_all(); cmd_begin();
    if (*as) rt_DestroyAs(V.device, *as, NULL);
    rt_buf_free(buf);
    *buf = rt_buf(sz->accelerationStructureSize, VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR, 0);
    VkAccelerationStructureCreateInfoKHR ci = {VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR};
    ci.buffer = buf->buf; ci.size = sz->accelerationStructureSize; ci.type = top ? VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR : VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
    VKC(rt_CreateAs(V.device, &ci, NULL, as));
    VkAccelerationStructureDeviceAddressInfoKHR ai = {VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR}; ai.accelerationStructure = *as;
    *addr = rt_AsAddr(V.device, &ai);
}
static void rt_scratch_room(uint64_t need) {
    if (need <= H.scratch.size) return;
    cmd_wait_all(); cmd_begin();
    rt_buf_free(&H.scratch);
    H.scratch = rt_buf(need + need / 2, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, 0);
}
/* before a build: the capture's writes, k_rt_split's writes, the last build's use of the scratch, earlier rays */
static void rt_build_barrier(void) {
    rc_flush();
    fsr_barrier(VK_PIPELINE_STAGE_TRANSFORM_FEEDBACK_BIT_EXT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR, VK_ACCESS_TRANSFORM_FEEDBACK_WRITE_BIT_EXT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR | VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR,
                VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR | VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR);
}
static void rt_split_dispatch(RtBuf *pvis, RtBuf *pback, uint32_t base_tri, uint32_t tris, uint32_t cull_tris, const float *cam) {
    uint64_t need = (uint64_t)tris * 36;
    if (need > pvis->size) {
        uint64_t sz = need + need / 2;
        if (sz < (4ull << 20)) sz = 4ull << 20;
        cmd_wait_all(); cmd_begin();
        rt_buf_free(pvis); rt_buf_free(pback);
        *pvis = rt_buf(sz, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR, 0);
        *pback = rt_buf(sz, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR, 0);
    }
    fsr_barrier(VK_PIPELINE_STAGE_TRANSFORM_FEEDBACK_BIT_EXT | VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR, VK_ACCESS_TRANSFORM_FEEDBACK_WRITE_BIT_EXT | VK_ACCESS_SHADER_READ_BIT,
                VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
    VkDescriptorBufferInfo bi[3] = {{H.geo.vb.buf, 0, VK_WHOLE_SIZE}, {pvis->buf, 0, VK_WHOLE_SIZE}, {pback->buf, 0, VK_WHOLE_SIZE}};
    VkWriteDescriptorSet wr[3];
    for (uint32_t k = 0; k < 3; k++) wr[k] = (VkWriteDescriptorSet){VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, NULL, k, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, NULL, &bi[k], NULL};
    struct { uint32_t base_tri, tris, cull_tris, pad; float cam[4]; } pc = {base_tri, tris, cull_tris, 0, {cam ? cam[0] : 0.0f, cam ? cam[1] : 0.0f, cam ? cam[2] : 0.0f, 0.0f}};
    vkCmdBindPipeline(R.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, H.pipe[10]);
    vkCmdPushDescriptorSetKHR(R.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, H.split_pl, 0, 3, wr);
    vkCmdPushConstants(R.cmd, H.split_pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, &pc);
    vkCmdDispatch(R.cmd, (tris + 63) / 64, 1, 1);
    dsh_forget();
}
static void rt_blas_queue(VkAccelerationStructureGeometryKHR *ge, VkAccelerationStructureBuildGeometryInfoKHR *b, VkAccelerationStructureBuildRangeInfoKHR *r, const VkAccelerationStructureBuildRangeInfoKHR **pr,
                          RtGeo **g, uint32_t *pn, uint64_t *pscratch, RtGeo *q, uint64_t vaddr, uint32_t stride, uint32_t t, int fast_trace, int dual_size) {
    if (!t) { q->tris = 0; return; }
    uint32_t n = *pn;
    memset(&ge[n], 0, sizeof ge[n]);
    ge[n].sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR; ge[n].geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR; ge[n].flags = VK_GEOMETRY_OPAQUE_BIT_KHR;
    ge[n].geometry.triangles.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR; ge[n].geometry.triangles.vertexFormat = VK_FORMAT_R32G32B32_SFLOAT;
    ge[n].geometry.triangles.vertexData.deviceAddress = vaddr; ge[n].geometry.triangles.vertexStride = stride; ge[n].geometry.triangles.indexType = VK_INDEX_TYPE_NONE_KHR;
    rt_as_fill(&b[n], &ge[n], 0);
    if (fast_trace > 0) b[n].flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
    else if (fast_trace == 0) b[n].flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_BUILD_BIT_KHR;
    if (t > q->room) {
        uint32_t room = t + t / 2;
        VkAccelerationStructureBuildSizesInfoKHR sz = {VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR};
        ge[n].geometry.triangles.maxVertex = room * 3 - 1;
        rt_AsSizes(V.device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &b[n], &room, &sz);
        if (dual_size) {                           /* reserve space for both FAST_BUILD and FAST_TRACE so upgrading never reallocates */
            VkAccelerationStructureBuildGeometryInfoKHR b2 = b[n];
            VkAccelerationStructureBuildSizesInfoKHR sz2 = {VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR};
            b2.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
            rt_AsSizes(V.device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &b2, &room, &sz2);
            if (sz2.accelerationStructureSize > sz.accelerationStructureSize) sz.accelerationStructureSize = sz2.accelerationStructureSize;
            if (sz2.buildScratchSize > sz.buildScratchSize) sz.buildScratchSize = sz2.buildScratchSize;
        }
        rt_as_room(&q->as_buf, &q->as, &q->as_addr, &sz, 0);
        q->room = room; q->scratch = (sz.buildScratchSize + 255) & ~255ull;
    }
    ge[n].geometry.triangles.maxVertex = t * 3 - 1;
    r[n] = (VkAccelerationStructureBuildRangeInfoKHR){t, 0, 0, 0}; pr[n] = &r[n];
    q->tris = t; g[n] = q; *pscratch += q->scratch; *pn = n + 1;
}
/* Build all dirty bottom levels in ONE call: dynamic pre-pass buckets, static cache (only on miss/resplit/FAST_TRACE upgrade), and dirty shadow casters.
 * st_action: 0 static unchanged, 1 static full split + FAST_BUILD, 2 static single-sided resplit + FAST_BUILD, 3 static upgrade to FAST_TRACE (no split). */
static void rt_blas_all(uint32_t dyn_tris, int st_action, const float *cam_pos) {
    static VkAccelerationStructureGeometryKHR ge[RT_INST];
    static VkAccelerationStructureBuildGeometryInfoKHR b[RT_INST];
    static VkAccelerationStructureBuildRangeInfoKHR r[RT_INST];
    static const VkAccelerationStructureBuildRangeInfoKHR *pr[RT_INST];
    RtGeo *g[RT_INST];
    uint32_t n = 0;
    uint64_t scratch = 0;
    if (dyn_tris) {
        rt_split_dispatch(&H.pos_vis, &H.pos_back, H.st.valid ? H.st.verts / 3 : 0, dyn_tris, H.b_cnt[0], NULL);
        rt_blas_queue(ge, b, r, pr, g, &n, &scratch, &H.bvis[0], H.pos_vis.addr, 12, H.b_cnt[0], -1, 0);
        rt_blas_queue(ge, b, r, pr, g, &n, &scratch, &H.bvis[1], H.pos_vis.addr + (uint64_t)H.b_cnt[0] * 36, 12, H.b_cnt[1], -1, 0);
        rt_blas_queue(ge, b, r, pr, g, &n, &scratch, &H.bback, H.pos_back.addr, 12, H.b_cnt[0], -1, 0);
    } else {
        H.bvis[0].tris = H.bvis[1].tris = H.bback.tris = 0;
    }
    if (!H.st.valid) {
        H.st.bvis[0].tris = H.st.bvis[1].tris = H.st.bback.tris = 0;
    } else if (st_action == 1) {
        uint32_t st_tris = H.st.verts / 3;
        rt_split_dispatch(&H.st.pos_vis, &H.st.pos_back, 0, st_tris, H.st.b_cnt[0], cam_pos);
        rt_blas_queue(ge, b, r, pr, g, &n, &scratch, &H.st.bvis[0], H.st.pos_vis.addr, 12, H.st.b_cnt[0], 0, 1);
        rt_blas_queue(ge, b, r, pr, g, &n, &scratch, &H.st.bvis[1], H.st.pos_vis.addr + (uint64_t)H.st.b_cnt[0] * 36, 12, H.st.b_cnt[1], 0, 1);
        rt_blas_queue(ge, b, r, pr, g, &n, &scratch, &H.st.bback, H.st.pos_back.addr, 12, H.st.b_cnt[0], 0, 1);
        memcpy(H.st.split_cam, cam_pos, 12);
    } else if (st_action == 2) {
        if (H.st.b_cnt[0]) {
            rt_split_dispatch(&H.st.pos_vis, &H.st.pos_back, 0, H.st.b_cnt[0], H.st.b_cnt[0], cam_pos);
            rt_blas_queue(ge, b, r, pr, g, &n, &scratch, &H.st.bvis[0], H.st.pos_vis.addr, 12, H.st.b_cnt[0], 0, 1);
            rt_blas_queue(ge, b, r, pr, g, &n, &scratch, &H.st.bback, H.st.pos_back.addr, 12, H.st.b_cnt[0], 0, 1);
        }
        memcpy(H.st.split_cam, cam_pos, 12);
    } else if (st_action == 3) {
        rt_blas_queue(ge, b, r, pr, g, &n, &scratch, &H.st.bvis[0], H.st.pos_vis.addr, 12, H.st.b_cnt[0], 1, 1);
        rt_blas_queue(ge, b, r, pr, g, &n, &scratch, &H.st.bvis[1], H.st.pos_vis.addr + (uint64_t)H.st.b_cnt[0] * 36, 12, H.st.b_cnt[1], 1, 1);
        rt_blas_queue(ge, b, r, pr, g, &n, &scratch, &H.st.bback, H.st.pos_back.addr, 12, H.st.b_cnt[0], 1, 1);
    }
    int cast_upg = 0;
    for (int i = 0; i < 64 && g_rtl[i].t; i++) {
        RtLight *l = &g_rtl[i];
        if (l->dirty) {
            uint32_t t = l->verts / 3;
            l->dirty = 0; l->steady = 0; l->fast_trace = 0;
            if (t) rt_blas_queue(ge, b, r, pr, g, &n, &scratch, &l->geo, l->geo.vb.addr, RT_VF * 4, t, 0, 1);
        } else if (!l->fast_trace && l->geo.as && l->geo.tris && l->alive >= F.frame - 1 && (rt_mode() & 18)) {
            if (++l->steady >= 3 && !cast_upg) {
                l->fast_trace = 1; cast_upg = 1;
                rt_blas_queue(ge, b, r, pr, g, &n, &scratch, &l->geo, l->geo.vb.addr, RT_VF * 4, l->geo.tris, 1, 1);
            }
        }
    }
    if (!n) return;
    rt_scratch_room(scratch + 256);                /* + 256: its address is rounded up (minAccelerationStructureScratchOffsetAlignment is at most that) */
    uint64_t at = (H.scratch.addr + 255) & ~255ull;
    for (uint32_t i = 0; i < n; i++) { b[i].dstAccelerationStructure = g[i]->as; b[i].scratchData.deviceAddress = at; at += g[i]->scratch; }
    rt_build_barrier();
    rt_BuildAs(R.cmd, n, b, pr);
}
/* the top level, built again: up to 3 static world-space buckets (transformed by H.cam.m), up to 3 dynamic view-space buckets, and shadow casters. */
static void rt_tlas(void) {
    VkAccelerationStructureGeometryKHR gi = {VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR};
    VkAccelerationStructureBuildGeometryInfoKHR b;
    uint64_t slot = (uint64_t)(F.frame % RT_KEEP) * RT_INST * sizeof(VkAccelerationStructureInstanceKHR);
    VkAccelerationStructureInstanceKHR *in = (VkAccelerationStructureInstanceKHR *)((uint8_t *)H.inst.map + slot);
    uint32_t n = 0;
    memset(in, 0, RT_INST * sizeof *in);
    static const uint32_t bk_flags[2] = {0, VK_GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT_KHR};
    if (H.st.valid) {
        for (int s = 0; s < 3; s++) {
            int back = s == 2, bk = back ? 0 : s;
            const RtGeo *q = back ? &H.st.bback : &H.st.bvis[bk];
            if (!q->as || !q->tris) continue;
            memcpy(in[n].transform.matrix, H.cam.m, 48);      /* world to view */
            in[n].instanceCustomIndex = H.st.b_off[bk];
            in[n].mask = back ? 4u : 1u;
            in[n].flags = bk_flags[bk];
            in[n].accelerationStructureReference = q->as_addr;
            n++;
        }
    }
    for (int s = 0; s < 3; s++) {
        int back = s == 2, bk = back ? 0 : s;
        const RtGeo *q = back ? &H.bback : &H.bvis[bk];
        if (!q->as || !q->tris) continue;
        in[n].transform.matrix[0][0] = in[n].transform.matrix[1][1] = in[n].transform.matrix[2][2] = 1.0f;
        in[n].instanceCustomIndex = H.b_off[bk];
        in[n].mask = back ? 4u : 1u;
        in[n].flags = bk_flags[bk];
        in[n].accelerationStructureReference = q->as_addr;
        n++;
    }
    H.casters = 0; H.cast_tris = 0;
    for (int i = 0; i < 64 && g_rtl[i].t && n < RT_INST; i++) {
        RtLight *l = &g_rtl[i];
        if (!l->geo.as || !l->geo.tris || l->alive < F.frame - 1 || !(rt_mode() & 18)) continue;
        memcpy(in[n].transform.matrix, H.cam.m, 48);      /* world to view: the first three rows */
        in[n].mask = 2; in[n].flags = VK_GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT_KHR; in[n].accelerationStructureReference = l->geo.as_addr; n++;
        H.casters++; H.cast_tris += l->geo.tris;
    }
    gi.geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR;
    gi.geometry.instances.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR; gi.geometry.instances.data.deviceAddress = H.inst.addr + slot;
    rt_as_fill(&b, &gi, 1);
    if (!H.tlas) {
        uint32_t room = RT_INST;
        VkAccelerationStructureBuildSizesInfoKHR sz = {VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR};
        rt_AsSizes(V.device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &b, &room, &sz);
        uint64_t unused;
        rt_as_room(&H.tlas_buf, &H.tlas, &unused, &sz, 1);
        H.tlas_scratch = sz.buildScratchSize;
    }
    rt_scratch_room(H.tlas_scratch + 256);
    VkAccelerationStructureBuildRangeInfoKHR r = {n, 0, 0, 0};
    const VkAccelerationStructureBuildRangeInfoKHR *pr = &r;
    b.dstAccelerationStructure = H.tlas; b.scratchData.deviceAddress = (H.scratch.addr + 255) & ~255ull;
    rt_build_barrier();
    rt_BuildAs(R.cmd, 1, &b, &pr);
    fsr_barrier(VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR, VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR | VK_ACCESS_SHADER_READ_BIT);
}
/* The noted draws of the shadow maps (H.cast, one frame's), once more: each into its map's own triangles, in world space; the
 * structures are built again with the frame's others (rt_blas_all). Once a frame, from rt_frame; before that when many have
 * come (a map's still part is drawn once, at loading, among many uploads: not kept waiting for a ring wrap), or when the frame
 * ended without a pre-pass. A map drawn in several goes within a frame keeps what the earlier ones gave. A map that is drawn
 * once and then only copied (the game keeps the still part of a light's shadow) keeps its structure. */
static void rt_cast_flush(void) {
    if (!H.cast.n) return;
    for (int i = 0; i < 64 && g_rtl[i].t; i++) { g_rtl[i].pend = 0; g_rtl[i].skip = 0; }
    for (int i = 0; i < H.cast.n; i++) {
        RtLight *l = H.cast.d[i].l;
        if (l->drawn != H.cast_frame) { l->drawn = H.cast_frame; l->verts = 0; }
        l->pend += H.cast.d[i].d.count * H.cast.d[i].d.inst;
    }
    pass_end(); cmd_begin();
    pt_mark(1, 1, 0, 0x11d, 0, 0, 1);              /* HL_VK_PASSTIME: a kind of its own (0x11a the frame's structure, 0x11b the occlusion, 0x11c a light, 0x11d the casters) */
    for (int i = 0; i < 64 && g_rtl[i].t; i++) {
        RtLight *l = &g_rtl[i];
        uint64_t need = ((uint64_t)l->verts + l->pend) * (RT_VF * 4);
        if (!l->pend || need <= l->geo.vb.size) continue;
        if (l->verts) { l->skip = 1; H.over++; continue; }      /* (a later go that does not fit: shortcut, left out until the map is drawn from its start again) */
        cmd_wait_all(); cmd_begin();
        rt_buf_free(&l->geo.vb);
        l->geo.vb = rt_buf(need + need / 2, VK_BUFFER_USAGE_TRANSFORM_FEEDBACK_BUFFER_BIT_EXT | VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR, 0);
    }
    rt_capture(&H.cast, NULL, 0, NULL, 0, NULL, NULL);
    for (int i = 0; i < 64 && g_rtl[i].t; i++) if (g_rtl[i].pend && !g_rtl[i].skip) { g_rtl[i].dirty = 1; g_rtl[i].alive = H.cast_frame; }
    H.cast.n = 0; H.cast.verts = 0;
}

static VkImageView g_rt_ta; static VkSampler g_rt_s1;      /* the bounce light's passes: what binding 2 (ta) reads, and binding 1's sampler; NULL: the occlusion's */
/* one pass (0 trace, 1 blur, 2 a light's shadow, 3 .. 6 the bounce light) into `out` of w x h; kn bytes of constants */
static void rt_dispatch(int p, VkImageView dep, VkImageLayout dl, VkImageView gao, VkImageLayout gl, VkImageView gb, VkImageLayout gbl, VkImageView out, int ow, int oh, const float *k, uint32_t kn, const uint32_t *rect) {      /* rect: groups x, y, across, down (a light's shadow); NULL: all of it */
    VkWriteDescriptorSet w[9];
    VkDescriptorBufferInfo li = {H.lb_n ? R.ring : H.geo.vb.buf, H.lb_n ? H.lb_off : 0, H.lb_n ? 16 + (uint64_t)H.lb_n * RT_LF * 4 : 16};      /* the lights (rt_gi's upload; none: any buffer, its count is not read as lights) */
    VkImageView ta = g_rt_ta ? g_rt_ta : H.img[RT_A].vt ? H.img[RT_A].all : out;      /* (a light's shadow before the first occlusion run: any image of ours) */
    VkDescriptorImageInfo ii[5] = {{H.smp, dep, dl}, {g_rt_s1 ? g_rt_s1 : H.smp, gao, gl}, {H.smp, ta, VK_IMAGE_LAYOUT_GENERAL}, {VK_NULL_HANDLE, out, VK_IMAGE_LAYOUT_GENERAL}, {H.smp, gb, gbl}};
    VkDescriptorBufferInfo bi = {H.geo.vb.buf, 0, VK_WHOLE_SIZE}, ei = {H.em_buf.buf, 0, VK_WHOLE_SIZE};
    VkWriteDescriptorSetAccelerationStructureKHR as = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR};
    as.accelerationStructureCount = 1; as.pAccelerationStructures = &H.tlas;
    memset(w, 0, sizeof w);
    for (uint32_t i = 0; i < 9; i++) {
        w[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET; w[i].dstBinding = i; w[i].descriptorCount = 1;
        w[i].descriptorType = i < 3 || i == 6 ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER : i == 3 ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : i == 4 ? VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        if (i < 4) w[i].pImageInfo = &ii[i]; else if (i == 4) w[i].pNext = &as; else if (i == 5) w[i].pBufferInfo = &bi; else if (i == 6) w[i].pImageInfo = &ii[4]; else if (i == 7) w[i].pBufferInfo = &li; else w[i].pBufferInfo = &ei;
    }
    if (p == 1) { ii[0] = ii[2]; ii[1] = ii[2]; }  /* the blur reads only `ta`: the other bindings still name an image */
    vkCmdBindPipeline(R.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, H.pipe[p]);
    vkCmdPushDescriptorSetKHR(R.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, H.pl, 0, 9, w);
    if (p >= 3 && H.mset_cur) vkCmdBindDescriptorSets(R.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, H.pl, 1, 1, &H.mset_cur, 0, NULL);      /* the bounce light's passes: the materials' colours */
    vkCmdPushConstants(R.cmd, H.pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, kn, k);
    if (rect) { rc_flush(); rt_DispatchBase(R.cmd, rect[0], rect[1], 0, rect[2], rect[3], 1); }
    else vkCmdDispatch(R.cmd, (uint32_t)(ow + 7) / 8, (uint32_t)(oh + 7) / 8, 1);
    fsr_barrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT);
    dsh_forget();      /* RADV keeps one push constant store for compute and draws: the next draw pushes its own again (else, at a resolution scale, its mx_fcs is our k[3], k[4] and the scene reads its light images at the wrong place) */
}

/* a view of a game image for our passes (level 0, the depth aspect of a depth image) */
static VkImageView rt_view(Tex *t, VTex *vt) {
    EView e;
    eview_of(t, vt, NULL, &e); e.lvl0 = 0; e.nlvl = 1; e.dsmode = 0; e.swz[0] = 2; e.swz[1] = 3; e.swz[2] = 4; e.swz[3] = 5;
    return vt_view(vt, &e, DIM_2D, 0);
}
/* once a frame, at the first draw that samples the pre-pass's depth (the pre-pass is over: a light, or the game's occlusion):
 * the noted draws into the buffer, both structures built. H.built says the frame has its structure. */
static void rt_frame(void) {
    H.built = -1;
    if (!R.cam_seq || !H.main.n || !H.main.verts) return;
    H.cam = game_cam_ring[R.cam_seq & 15u];
    const float *m = H.cam.m;                      /* [0..15] view, [16..31] the jittered projection as the vertex stages have it, [48..63] inverse view */
    if (!(m[28] == 0.0f && m[29] == 0.0f && m[30] < -0.5f && m[31] == 0.0f)) return;      /* not a perspective camera */
    double pm[16], inv[16]; float ip[16], w_ip[16];
    for (int i = 0; i < 16; i++) pm[i] = m[16 + i];
    fsr_inv4(pm, inv);
    for (int r = 0; r < 4; r++) for (int c = 0; c < 4; c++) {
        ip[c * 4 + r] = (float)inv[r * 4 + c];      /* view from clip, column major */
        double v = 0;
        for (int k = 0; k < 4; k++) v += (double)m[48 + r * 4 + k] * inv[k * 4 + c];
        w_ip[c * 4 + r] = (float)v;                 /* world from clip, column major */
    }
    float cam_pos[3] = {m[51], m[55], m[59]};
    rt_cast_flush();                               /* the shadow maps' draws of this frame */
    pass_end(); cmd_begin();
    pt_mark(1, 1, 0, 0x11a, 0, 0, 1);      /* HL_VK_PASSTIME: a kind of its own, "format 0x11a" */
    if (!H.none.vt) {                              /* 1 x 1 of 2.0: what a light's stage reads when its light has no ray-traced shadow; 1 x 1 mid grey: a material without a texture */
        fsr_img(&H.none, VK_FORMAT_R16G16_SFLOAT, 1, 1, 1, 1);
        fsr_img(&H.grey, VK_FORMAT_R16G16B16A16_SFLOAT, 1, 1, 1, 1);
        VkClearColorValue cv; cv.float32[0] = cv.float32[1] = 2.0f; cv.float32[2] = cv.float32[3] = 0.0f;
        VkImageSubresourceRange rg = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCmdClearColorImage(R.cmd, H.none.vt->img, VK_IMAGE_LAYOUT_GENERAL, &cv, 1, &rg);
        cv.float32[0] = cv.float32[1] = cv.float32[2] = 0.5f; cv.float32[3] = 1.0f;
        vkCmdClearColorImage(R.cmd, H.grey.vt->img, VK_IMAGE_LAYOUT_GENERAL, &cv, 1, &rg);
        fsr_img(&H.zero, VK_FORMAT_R16G16_SFLOAT, 1, 1, 1, 1);
        cv.float32[0] = cv.float32[1] = 0.0f;
        vkCmdClearColorImage(R.cmd, H.zero.vt->img, VK_IMAGE_LAYOUT_GENERAL, &cv, 1, &rg);
    }
    int use_st = rt_env("HL_RT_STATIC_CACHE", 1.0f) != 0.0f;
    uint64_t st_h1 = 0, st_h2 = 0; int st_n = 0; uint32_t st_v = 0;
    for (int i = 0; use_st && i < H.main.n; i++) {
        RtDraw *rd = &H.main.d[i];
        if (!rd->is_static) continue;
        RtMat *mm = rd->vkey ? rt_mat_at(rd->vkey, 0) : NULL;
        Tex *mt = (mm && mm->frame >= F.frame - 60 && mm->t && !mm->t->dead) ? mm->t : NULL;
        uint64_t x = rd->sig ^ ((uint64_t)(uintptr_t)mt * 0x9e3779b97f4a7c15ull);
        x ^= x >> 33; x *= 0xff51afd7ed558ccdull; x ^= x >> 33;
        st_h1 ^= x; st_h2 += x; st_n++; st_v += rd->d.count * rd->d.inst;
    }
    uint64_t st_hash = st_h1 ^ (st_h2 * 0x9e3779b97f4a7c15ull);
    int st_hit = use_st && H.st.valid && st_n > 0 && st_n == H.st.n && st_v == H.st.verts && st_hash == H.st.hash;
    for (int i = 1; st_hit && i < H.st.nslot; i++) if (!H.st.slot[i] || H.st.slot[i]->dead) st_hit = 0;
    int st_action = 0, st_nslot_next = 1;
    uint32_t st_verts_next = H.st.valid ? H.st.verts : 0;
    if (st_hit) {
        memcpy(H.slot, H.st.slot, (size_t)H.st.nslot * sizeof H.slot[0]);
        H.nslot = H.st.nslot;
        H.st.hits++;
        float dx = cam_pos[0] - H.st.split_cam[0], dy = cam_pos[1] - H.st.split_cam[1], dz = cam_pos[2] - H.st.split_cam[2];
        if (dx * dx + dy * dy + dz * dz > 0.15f * 0.15f) { H.st.steady = 0; H.st.fast_trace = 0; st_action = 2; }
        else { H.st.steady++; if (H.st.steady >= 3 && !H.st.fast_trace) { H.st.fast_trace = 1; H.st.upgrades++; st_action = 3; } }
    } else {
        H.nslot = 1;
        if (use_st && st_n > 0) {
            uint32_t sv = rt_capture(&H.main, H.geo.vb.buf, 0, w_ip, 1, H.st.b_off, H.st.b_cnt);
            if (sv == ~0u) { H.st.valid = 0; return; }
            st_verts_next = sv; st_nslot_next = H.nslot; st_action = 1;
        } else {
            H.st.valid = 0; H.st.verts = 0; H.st.b_cnt[0] = H.st.b_cnt[1] = 0; st_verts_next = 0;
        }
    }
    uint32_t dyn_verts = rt_capture(&H.main, H.geo.vb.buf, st_verts_next, ip, (st_hit || st_action == 1) ? 2 : 0, H.b_off, H.b_cnt);
    if (dyn_verts == ~0u) { if (st_action == 1) H.st.valid = 0; return; }
    if (st_action == 1) {
        H.st.verts = st_verts_next; H.st.n = st_n; H.st.hash = st_hash; H.st.nslot = st_nslot_next;
        memcpy(H.st.slot, H.slot, (size_t)st_nslot_next * sizeof H.slot[0]);
        H.st.valid = 1; H.st.steady = 0; H.st.fast_trace = 0; H.st.misses++;
    }
    uint32_t tot_verts = (H.st.valid ? H.st.verts : 0) + dyn_verts;
    if (!tot_verts && !H.bvis[0].as && !H.bvis[1].as && !H.st.bvis[0].as && !H.st.bvis[1].as) return;
    if (tot_verts) H.built_verts = tot_verts;
    pt_mark(1, 1, 0, 0x11f, 0, 0, 1);
    rt_blas_all(dyn_verts / 3, st_action, cam_pos);
    pt_mark(1, 1, 0, 0x120, 0, 0, 1);
    rt_tlas();
    H.built = F.frame;
}

/* the game's occlusion image takes the traced one, before the first material draw that samples it */
static void rt_run(void) {
    H.ran = F.frame;
    if (H.built != F.frame) return;
    const float *m = H.cam.m;
    uint32_t verts = H.built_verts;
    VTex *vd = vt_get(H.depth), *va = vt_get(H.ao), *vg = H.gbuf && !H.gbuf->dead ? vt_get(H.gbuf) : NULL;
    if (!vd || !va || !vg || !fmt_supported(va->fmt, VK_FORMAT_FEATURE_BLIT_DST_BIT)) return;
    pass_end(); cmd_begin();
    pt_mark(1, 1, 0, 0x11b, 0, 0, 1);
    if (va->w != H.w || va->h != H.h) {
        for (int i = 0; i < RT_N; i++) { if (H.img[i].vt) vt_garbage(H.img[i].vt); fsr_img(&H.img[i], VK_FORMAT_R16G16_SFLOAT, va->w, va->h, 1, 1); }
        H.w = va->w; H.h = va->h;
    }
    float k[16] = {m[16], m[21], m[18], m[22], m[26], m[27], (float)(F.frame % 64), rt_env("HL_RT_DEBUG", 0.0f), (float)H.w, (float)H.h, rt_env("HL_RT_RAYS", 8.0f), 0.0f,
                   rt_env("HL_RT_RADIUS", 1.0f), rt_env("HL_RT_POWER", 1.0f), 0.0f, 0.0f};
    VkImageView dv = rt_view(H.depth, vd), av = rt_view(H.ao, va), gv = rt_view(H.gbuf, vg);
    vt_layout(vd, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL); vt_layout(va, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL); vt_layout(vg, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    fsr_barrier(VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT);      /* last frame's reads of our images (the materials read the bounce light) */
    rt_dispatch(0, dv, vd->layout, av, va->layout, gv, vg->layout, H.img[RT_A].lvl[0], H.w, H.h, k, 64, NULL);
    rt_dispatch(1, dv, vd->layout, av, va->layout, gv, vg->layout, H.img[RT_B].lvl[0], H.w, H.h, k, 64, NULL);
    {   /* TEST ONLY: HL_RT_DUMP=<run>: that run's traced and blurred images (2 x half float a pixel) as rt_<name>_<w>x<h>.bin in HL_SHOT_DIR. One GPU wait. */
        static LONG64 at = -2;
        if (at == -2) at = getenv("HL_RT_DUMP") ? atoll(getenv("HL_RT_DUMP")) : -1;
        if (at >= 0 && H.runs >= at) {
            VMem dm[RT_N]; VkBuffer db[RT_N];
            VkBufferImageCopy c; memset(&c, 0, sizeof c);
            c.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT; c.imageSubresource.layerCount = 1; c.imageExtent.width = (uint32_t)H.w; c.imageExtent.height = (uint32_t)H.h; c.imageExtent.depth = 1;
            for (int i = 0; i < RT_N; i++) { db[i] = vbuf_new((uint64_t)H.w * H.h * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &dm[i]); vkCmdCopyImageToBuffer(R.cmd, H.img[i].vt->img, VK_IMAGE_LAYOUT_GENERAL, db[i], 1, &c); }
            VMem vm; VkBuffer vbh = vbuf_new((uint64_t)verts * (RT_VF * 4) + 16, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &vm);      /* and the triangles, as rt_verts.bin */
            VkBufferCopy bc = {0, 0, (uint64_t)verts * (RT_VF * 4)};
            if (verts) { vkCmdCopyBuffer(R.cmd, H.geo.vb.buf, vbh, 1, &bc); }
            fsr_barrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT);
            cmd_wait_all();
            {   char path[MAX_PATH]; snprintf(path, sizeof path, "%s/rt_verts.bin", getenv("HL_SHOT_DIR") ? getenv("HL_SHOT_DIR") : ".");
                FILE *f = fopen(path, "wb");
                if (f) { fwrite(vm.map, RT_VF * 4, verts, f); fclose(f); }
                vkDestroyBuffer(V.device, vbh, NULL); vmem_free(vm); }
            for (int i = 0; i < RT_N; i++) {
                char path[MAX_PATH]; snprintf(path, sizeof path, "%s/rt_%s_%dx%d.bin", getenv("HL_SHOT_DIR") ? getenv("HL_SHOT_DIR") : ".", i ? "blur" : "trace", H.w, H.h);
                FILE *f = fopen(path, "wb");
                if (f) { fwrite(dm[i].map, 4, (size_t)H.w * H.h, f); fclose(f); }
                vkDestroyBuffer(V.device, db[i], NULL); vmem_free(dm[i]);
            }
            printf("nvn_vk_rt: TEST: run %lld dumped (%dx%d, %u triangles), projection rows:", (long long)H.runs, H.w, H.h, verts / 3);
            for (int i = 16; i < 32; i++) printf(" %.5f", (double)m[i]);
            printf("\n");
            at = -1; cmd_begin();
        }
    }
    vt_layout(va, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkImageBlit b; memset(&b, 0, sizeof b);
    b.srcSubresource.aspectMask = b.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT; b.srcSubresource.layerCount = b.dstSubresource.layerCount = 1;
    b.srcOffsets[1].x = b.dstOffsets[1].x = H.w; b.srcOffsets[1].y = b.dstOffsets[1].y = H.h; b.srcOffsets[1].z = b.dstOffsets[1].z = 1;
    vkCmdBlitImage(R.cmd, H.img[RT_B].vt->img, VK_IMAGE_LAYOUT_GENERAL, va->img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &b, VK_FILTER_NEAREST);
    if (H.runs++ == 0) printf("nvn_vk_rt: first occlusion run: %d draws, %u triangles, occlusion image %dx%d, projection %.3f %.3f, depth terms %.5f %.5f\n", H.main.n, verts / 3, H.w, H.h, (double)m[16], (double)m[21], (double)m[26], (double)m[27]);
}

/* a draw of the light pass: the light, read from its fragment stage's constants (c3). LM3's layouts, found by lining the
 * blocks of a frame's light draws up against the places the shadow maps give, and from the stages' translated text:
 *   a spot (208, 224, 272, 304 or 336 bytes): [4..6] place in view space, [8..10] direction (from the lit point towards the
 *     light's back), [12] / [13] where the light fades in, [14] where the falloff starts, [15] its reach (the stage discards
 *     beyond), [16] [17] [18] the cone's cosines (it discards outside [18]), [20..22] colour x strength. A stage that also
 *     writes the specular light image (two colour targets) has that light's colour next ([24..26]). Then four projection
 *     terms and a mat4 (the light's clip space from view space: the shadow map's, and the projected texture's). A stage with
 *     a texture at unit 3 projects it (a pattern; without it such a light came out five to seven times too bright): the light's colour times that texture at (clip.xy / clip.w) x [19] x (0.5, -0.5) + 0.5.
 *   a point (176 bytes, or 192 with two colour targets): [4..6] place, [8] / [9] fade in, [10] falloff start, [11] reach,
 *     [12..14] colour x strength
 *   a light with a 256 x 1 ramp texture at unit 3 (192 bytes, one colour target; a wall lamp): [4..6] place, [8..10] direction,
 *     [12] / [13] fade in, [14] falloff start, [15] reach, [16..18] colour x strength; its strength is the ramp's red at
 *     1 - the cosine of the angle to the direction ([3] = 1: the same on both sides).
 * The falloff is the spot stage's; the point's and the ramp light's stages were not read through and are taken to share it.
 * A light whose stage looks a shadow map up casts shadows, from that map's near plane on (the lamp's own shade is nearer); the
 * others are the game's fill lights and cast none, here as there.
 * [2] (an integer): bits 4..7 name a group of things the light is for (its stage compares them with the pre-pass's RGBA8UI);
 *   0 in every light of the rooms looked at, so not read.
 * The 2384-byte blocks (23 to 62 a frame, a box each, colours near 0) are not lights this can use yet: counted in nl_skip. */
static void rt_light_note(VStage *fs) {
    const Range *u = &R.ubo[1][0];
    if (H.nl_frame != F.frame) { H.nl_frame = F.frame; H.nl = 0; H.nl_skip = 0; }
    if (!(fs->cbufs >> 3 & 1) || !u->addr || H.nl == RT_LIGHTS) { H.nl_skip++; return; }
    const float *q = (const float *)P(u->addr);
    float *l = H.lamp[H.nl];
    Tex *t3 = NULL, *sm = NULL;
    for (int i = 0; i < fs->nsmp; i++) {
        Tex *t = NULL; View view; SamplerParams sp;
        if (fs->smp[i].unit >= 32 || !(nvn_front_handle(R.tpool, R.spool, R.nvn_tex[1][fs->smp[i].unit], &t, &view, &sp) & 1) || !t || t->dead) continue;
        if (fs->smp[i].shadow && t->b.format == 0x32) sm = t;
        else if (fs->smp[i].unit == 3 && fs->smp[i].dim == DIM_2D) t3 = t;
    }
    int ramp = u->size == 192 && R.ncol == 1 && t3 && t3->b.height == 1, spot = u->size == 208 || u->size == 224 || u->size == 272 || u->size == 304 || u->size == 336;
    memset(l, 0, RT_LF * 4);
    if (ramp) {
        memcpy(l, &q[4], 12); l[3] = q[15]; memcpy(&l[4], &q[8], 12); l[7] = q[14]; memcpy(&l[8], &q[16], 12); l[16] = q[12]; l[17] = q[13];
        int sl = 0;                                /* its ramp, into the passes' textures (rt_mats_set); without a slot left it is a plain point */
        for (int i = 1; i < H.nslot && !sl; i++) if (H.slot[i] == t3) sl = i;
        if (!sl && H.nslot < RT_MATS) { H.slot[H.nslot] = t3; sl = H.nslot++; }
        if (sl) { l[13] = 2.0f; l[18] = (float)sl; l[19] = q[3]; }
    }
    else if (u->size == 176 || u->size == 192) { memcpy(l, &q[4], 12); l[3] = q[11]; l[7] = q[10]; memcpy(&l[8], &q[12], 12); l[16] = q[8]; l[17] = q[9]; }
    else if (spot) {
        memcpy(l, &q[4], 12); l[3] = q[15]; memcpy(&l[4], &q[8], 12); l[7] = q[14]; memcpy(&l[8], &q[20], 12); l[11] = q[18]; l[12] = q[17]; l[13] = 1.0f; l[14] = q[16];
        l[16] = q[12]; l[17] = q[13];
        int mo = R.ncol == 2 ? 32 : 28;
        if (t3 && t3->b.height > 1 && u->size >= (unsigned)(mo + 16) * 4) {      /* the texture it projects (a pattern: any format), into the passes' textures (rt_mats_set) */
            int sl = 0;
            for (int i = 1; i < H.nslot && !sl; i++) if (H.slot[i] == t3) sl = i;
            if (!sl && H.nslot < RT_MATS) { H.slot[H.nslot] = t3; sl = H.nslot++; }
            if (sl) { l[18] = (float)sl; l[19] = q[19]; memcpy(&l[24], &q[mo], 64); }
        }
    } else { H.nl_skip++; return; }
    if (!(l[3] > 0.0f) || !(l[3] < 1e4f)) { H.nl_skip++; return; }
    l[15] = -1.0f;                                 /* no shadow, unless its stage looks a shadow map up whose camera is known: then from that map's near plane */
    RtLight *sl = sm ? rt_light_of(sm, 0) : NULL;
    if (sl) {
        if (!sl->near_ok) {
            double lvp[16], inv[16];
            for (int r = 0; r < 4; r++) for (int c = 0; c < 4; c++) lvp[r * 4 + c] = sl->vp[c * 4 + r];
            fsr_inv4(lvp, inv);
            sl->near_d = 0.3f;
            if (fabs(inv[14]) > 1e-9 && fabs(inv[15]) > 1e-9) { double nr[3] = {inv[3] / inv[15] - inv[2] / inv[14], inv[7] / inv[15] - inv[6] / inv[14], inv[11] / inv[15] - inv[10] / inv[14]}; sl->near_d = (float)sqrt(nr[0] * nr[0] + nr[1] * nr[1] + nr[2] * nr[2]); }
            sl->near_ok = 1;
        }
        l[15] = sl->near_d;
    }
    H.nl++;
}

/* a later draw samples the finished scene (H.scene, the materials' target) into another image: kept at half size for next
 * frame's bounce light, with this frame's view-projection */
/* Lights placed by hand, for rooms whose light the game only baked (no lamp of its own for a ray to find): HL_RT_LIGHTS=<file>,
 * else rt_lights.txt in the working folder. They count only without the baked light (HL_RT_BAKE=0): with it they would light the room twice.
 *   room <name> <x> <y> <z>     the lines after it belong to this room; x y z: where one of the game's own fixed lamps stands there
 *                                (world space, as HL_RT_LAMPLOG=1 prints them): the room is lit only while that lamp is in the frame's
 *                                light list. LM3's floors share their coordinates, the lamp tells them apart. "room <name> none": by place alone.
 *                                Up to four lamps (x y z x y z ...): any of them lights the room (one view of it may not draw the other's).
 *   point <x y z> <r g b> <reach>
 *   spot <x y z> <towards x y z> <half angle, degrees> <r g b> <reach>
 * Colours are in the units of the game's own lamps (HL_RT_LAMPLOG shows theirs). All cast shadows.
 * The light editor (rt_edit, F7) writes the file back.
 * shortcut: 256 rooms of 16 lights; more stay in the file as they are, unread. */
#define RT_ROOMS 256
typedef struct { char name[32]; float anchor[4][3]; int any, na, n; LONG64 seen; float l[16][12]; char *pre; } RtRoom;      /* l: place, colour, reach, kind (0 point, 1 spot), towards, cos of the half angle; pre: the file's lines before it (comments) */
static RtRoom g_rt_room[RT_ROOMS]; static int g_rt_nroom = -1, g_rt_own;
/* The light editor: F7 while the game runs shows the hand-placed lights of the room in view at the top left, and the numpad moves and
 * tunes the chosen one there and then (they show only with HL_RT_BAKE=0, as ever). F7 again writes the file (rt_rooms_save).
 * pcmenu.c reads the keys on the pad's thread, in this order (pcmenu_rt_edit: those held).
 * shortcut: the F2 debug list (lm3/runtime/debug_menu.c) and this share the one panel; the last to draw wins. */
enum { RTE_F7, RTE_FWD, RTE_BACK, RTE_LEFT, RTE_RIGHT, RTE_UP, RTE_DOWN, RTE_BRIGHT, RTE_DIM, RTE_FAR, RTE_NEAR, RTE_NEW, RTE_DEL, RTE_NEXT, RTE_SPOT, RTE_COLOUR, RTE_WIDE, RTE_NARROW };
extern volatile LONG pcmenu_rt_edit;
void pcmenu_debug_list(const char *title, const char *const *rows, int n, int sel, const char *foot);      /* pcmenu.c */
static struct { int on, room, sel, col, dirty; LONG prev; ULONGLONG t, blink; char note[72]; } E = {0, -1};
static char g_rt_path[512], *g_rt_tail;           /* the file; its lines after the last room */
static void rt_str_add(char **s, const char *t) { size_t a = *s ? strlen(*s) : 0, b = strlen(t); char *n = realloc(*s, a + b + 1); if (n) { memcpy(n + a, t, b + 1); *s = n; } }
static void rt_rooms_load(void) {
    const char *path = getenv("HL_RT_LIGHTS");
    snprintf(g_rt_path, sizeof g_rt_path, "%s", path && path[0] ? path : "rt_lights.txt");
    FILE *f = fopen(g_rt_path, "r");
    char line[256], *keep = NULL; int nl = 0, full = 0;
    g_rt_nroom = 0;
    if (!f) { if (path && path[0]) printf("nvn_vk_rt: HL_RT_LIGHTS: %s cannot be read\n", path); return; }
    while (fgets(line, sizeof line, f)) {
        RtRoom *r = g_rt_nroom ? &g_rt_room[g_rt_nroom - 1] : NULL;
        float v[11]; char nm[32];
        if (!full && (sscanf(line, " room %31s %f %f %f", nm, &v[0], &v[1], &v[2]) == 4 || (sscanf(line, " room %31s none", nm) == 1 && strstr(line, "none")))) {
            if (g_rt_nroom == RT_ROOMS) { full = 1; rt_str_add(&keep, line); continue; }      /* (kept as it is, for the editor's save) */
            r = &g_rt_room[g_rt_nroom++]; memset(r, 0, sizeof *r); snprintf(r->name, sizeof r->name, "%s", nm);
            r->any = strstr(line, "none") != NULL; r->seen = -1000;
            for (int at = 0, used; !r->any && r->na < 4 && sscanf(line + at, r->na ? " %f %f %f%n" : " room %*s %f %f %f%n", &v[0], &v[1], &v[2], &used) == 3; at += used) memcpy(r->anchor[r->na++], v, 12);
            r->pre = keep; keep = NULL;
        } else if (!full && r && r->n < 16 && sscanf(line, " point %f %f %f %f %f %f %f", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &v[6]) == 7) {
            float *l = r->l[r->n++]; memset(l, 0, 48); memcpy(l, v, 28); nl++;
        } else if (!full && r && r->n < 16 && sscanf(line, " spot %f %f %f %f %f %f %f %f %f %f %f", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &v[6], &v[7], &v[8], &v[9], &v[10]) == 11) {
            float *l = r->l[r->n++]; memcpy(l, v, 12); memcpy(l + 3, v + 7, 16); l[7] = 1.0f; memcpy(l + 8, v + 3, 12); l[11] = cosf(v[6] * 3.14159265f / 180.0f); nl++;
        } else rt_str_add(&keep, line);
    }
    fclose(f);
    g_rt_tail = keep;
    printf("nvn_vk_rt: %d lights placed by hand in %d rooms (%s); they count %s\n", nl, g_rt_nroom, g_rt_path, rt_bake() == 0.0f ? "now (HL_RT_BAKE=0)" : "only with HL_RT_BAKE=0");
}
/* the editor's save: the rooms as rt_rooms_load reads them, the file's other lines where they were; the file as it was before the
 * first save is kept as <file>.bak */
static int rt_rooms_save(void) {
    static int bak;
    char b[sizeof g_rt_path + 8];
    if (!bak) { FILE *o = fopen(g_rt_path, "r"); snprintf(b, sizeof b, "%s.bak", g_rt_path); if (o) { fclose(o); remove(b); if (rename(g_rt_path, b)) return 0; } bak = 1; }
    FILE *f = fopen(g_rt_path, "w");
    if (!f) return 0;
    for (int k = 0; k < g_rt_nroom; k++) {
        const RtRoom *r = &g_rt_room[k];
        fputs(r->pre ? r->pre : "\n", f);
        fprintf(f, "room %s%s", r->name, r->any ? " none" : "");
        for (int a = 0; a < r->na; a++) fprintf(f, "  %.2f %.2f %.2f", r->anchor[a][0], r->anchor[a][1], r->anchor[a][2]);
        fputs("\n", f);
        for (int i = 0; i < r->n; i++) {
            const float *l = r->l[i];
            if (l[7] > 0.5f) fprintf(f, "spot %.2f %.2f %.2f  %.2f %.2f %.2f  %.0f  %.2f %.2f %.2f  %.1f\n", l[0], l[1], l[2], l[8], l[9], l[10], acosf(l[11]) * 180.0f / 3.14159265f, l[3], l[4], l[5], l[6]);
            else fprintf(f, "point %.2f %.2f %.2f  %.2f %.2f %.2f  %.1f\n", l[0], l[1], l[2], l[3], l[4], l[5], l[6]);
        }
    }
    if (g_rt_tail) fputs(g_rt_tail, f);
    return fclose(f) == 0;
}
/* TEST (HL_RT_LAMPLOG, HL_RT_CMD log): the camera and the game's lamps of this frame, where they stand in the world */
static void rt_lamp_log(void) {
    const float *m = H.cam.m;
    printf("nvn_vk_rt: frame %lld: the camera is at %.2f %.2f %.2f (world), looking along %.2f %.2f %.2f; %d lamps of the game's\n", (long long)F.frame, m[51], m[55], m[59], -m[50], -m[54], -m[58], H.nl_frame == F.frame ? g_rt_own : 0);
    for (int i = 0; H.nl_frame == F.frame && i < g_rt_own; i++) {
        const float *l = H.lamp[i];
        printf("nvn_vk_rt: lamp %d at %.2f %.2f %.2f (world), reach %.1f, colour %.2f %.2f %.2f, %s%s\n", i, m[48] * l[0] + m[49] * l[1] + m[50] * l[2] + m[51], m[52] * l[0] + m[53] * l[1] + m[54] * l[2] + m[55],
               m[56] * l[0] + m[57] * l[1] + m[58] * l[2] + m[59], l[3], l[8], l[9], l[10], l[13] > 1.5f ? "ramp" : l[13] > 0.5f ? "spot" : "point", l[15] >= 0.0f ? ", shadows" : "");
    }
}
/* into this frame's light list (rt_gi, before its upload): the rooms whose lamp is there; m: the frame's camera */
static void rt_rooms_add(const float *m) {
    if (g_rt_nroom < 0) rt_rooms_load();
    if (H.nl_frame != F.frame) { H.nl_frame = F.frame; H.nl = 0; H.nl_skip = 0; }
    int own = H.nl;
    g_rt_own = own;
    if (getenv("HL_RT_LAMPLOG") && H.gi_runs % 600 == 0) rt_lamp_log();
    if (rt_bake() != 0.0f) return;
    for (int k = 0; k < g_rt_nroom; k++) {
        RtRoom *r = &g_rt_room[k];
        for (int i = 0; i < own * r->na && !r->any && r->seen != F.frame; i++) {
            const float *l = H.lamp[i % own], *an = r->anchor[i / own];
            float dx = m[48] * l[0] + m[49] * l[1] + m[50] * l[2] + m[51] - an[0], dy = m[52] * l[0] + m[53] * l[1] + m[54] * l[2] + m[55] - an[1], dz = m[56] * l[0] + m[57] * l[1] + m[58] * l[2] + m[59] - an[2];
            if (dx * dx + dy * dy + dz * dz < 0.25f) r->seen = F.frame;
        }
        if (!r->any && r->seen < F.frame - 30) continue;      /* (its lamp may be culled for a frame) */
        for (int i = 0; i < r->n && H.nl < RT_LIGHTS; i++) {
            const float *a = r->l[i]; float *l = H.lamp[H.nl++];
            memset(l, 0, RT_LF * 4);
            for (int j = 0; j < 3; j++) l[j] = m[j * 4] * a[0] + m[j * 4 + 1] * a[1] + m[j * 4 + 2] * a[2] + m[j * 4 + 3];
            l[3] = a[6]; memcpy(&l[8], &a[3], 12); l[15] = 0.1f; l[7] = 0.0f;
            if (E.on && k == E.room && i == E.sel && GetTickCount64() < E.blink && GetTickCount64() / 125 % 2) for (int j = 8; j < 11; j++) l[j] *= 0.1f;      /* the editor's chosen light blinks for a second */
            if (a[7] > 0.5f) {                     /* a spot: nothing past the half angle, all of it within half of that (lamps()' own cone, by its three cosines) */
                float d[3] = {a[0] - a[8], a[1] - a[9], a[2] - a[10]}, n = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
                if (n > 1e-6f) for (int j = 0; j < 3; j++) l[4 + j] = (m[j * 4] * d[0] + m[j * 4 + 1] * d[1] + m[j * 4 + 2] * d[2]) / n;
                l[11] = a[11]; l[12] = 0.5f * (1.0f + a[11]); l[14] = l[12] - 1.0f; l[13] = 1.0f;
            }
        }
    }
}

/* rt_present, every frame: the light editor (above rt_rooms_load) */
static void rt_edit(void) {
    static const float pal[5][3] = {{1.0f, 0.85f, 0.65f}, {1.0f, 1.0f, 1.0f}, {0.65f, 0.8f, 1.0f}, {0.7f, 1.0f, 0.7f}, {1.0f, 0.6f, 0.3f}};      /* warm, white, cool, green, amber */
    LONG held = pcmenu_rt_edit, hit = held & ~E.prev;
    ULONGLONG now = GetTickCount64();
    float dt = E.t && now - E.t < 100 ? (float)(now - E.t) / 1000.0f : 0.0f;
#define HELD(k) (float)((held >> (k)) & 1)
    E.prev = held; E.t = now;
    if (hit & 1 << RTE_F7) {
        E.note[0] = 0;
        if (!E.on) E.on = 1;
        else if (E.dirty && !rt_rooms_save()) snprintf(E.note, sizeof E.note, "cannot write %.50s", g_rt_path);      /* (stays open: the edits are not lost) */
        else { if (E.dirty) printf("nvn_vk_rt: light editor: saved %s\n", g_rt_path); E.on = E.dirty = 0; pcmenu_debug_list("", NULL, -1, 0, NULL); }
    }
    if (!E.on) return;
    if (g_rt_nroom < 0) rt_rooms_load();
    const float *m = H.cam.m;
    float cp[3] = {m[51], m[55], m[59]}, fw[3] = {-m[50], -m[54], -m[58]}, fh[3] = {fw[0], fw[1], 0.0f}, rh[3] = {m[48], m[52], 0.0f}, bd = 3e38f;      /* the camera: where, its view, both level (z is up) */
    float nh = sqrtf(fh[0] * fh[0] + fh[1] * fh[1]), nr = sqrtf(rh[0] * rh[0] + rh[1] * rh[1]);
    if (nh > 1e-3f) { fh[0] /= nh; fh[1] /= nh; }
    if (nr > 1e-3f) { rh[0] /= nr; rh[1] /= nr; }
    int best = -1;
    for (int k = 0; k < g_rt_nroom; k++) {        /* the room in view: lit now, its lamp the nearest */
        const RtRoom *r = &g_rt_room[k];
        float d = r->any || !r->na ? 1e30f : (r->anchor[0][0] - cp[0]) * (r->anchor[0][0] - cp[0]) + (r->anchor[0][1] - cp[1]) * (r->anchor[0][1] - cp[1]) + (r->anchor[0][2] - cp[2]) * (r->anchor[0][2] - cp[2]);
        if ((r->any || r->seen >= F.frame - 30) && d < bd) { bd = d; best = k; }
    }
    if (best != E.room) { E.room = best; E.sel = 0; E.blink = now + 1000; }
    RtRoom *r = best >= 0 ? &g_rt_room[best] : NULL;
    if ((hit & 1 << RTE_NEW) && !r) {             /* a room for this place, tied to the game's nearest point lamp (not a spot: Luigi's flashlight moves) */
        float an[3], ad = 3e38f, w[3];
        for (int i = 0; H.nl_frame == F.frame && i < g_rt_own; i++) {
            const float *l = H.lamp[i];
            if (l[13] > 0.5f) continue;
            for (int j = 0; j < 3; j++) w[j] = m[48 + j * 4] * l[0] + m[49 + j * 4] * l[1] + m[50 + j * 4] * l[2] + m[51 + j * 4];
            float d = (w[0] - cp[0]) * (w[0] - cp[0]) + (w[1] - cp[1]) * (w[1] - cp[1]) + (w[2] - cp[2]) * (w[2] - cp[2]);
            if (d < ad) { ad = d; memcpy(an, w, 12); }
        }
        if (ad < 3e38f && g_rt_nroom < RT_ROOMS) {
            r = &g_rt_room[g_rt_nroom]; memset(r, 0, sizeof *r); snprintf(r->name, sizeof r->name, "room%d", g_rt_nroom + 1);
            memcpy(r->anchor[0], an, 12); r->na = 1; r->seen = F.frame; E.room = g_rt_nroom++; E.sel = 0;
        } else snprintf(E.note, sizeof E.note, g_rt_nroom == RT_ROOMS ? "256 rooms is the most the file holds" : "no lamp of the game's here to tie a room to");
    }
    if (r && (hit & 1 << RTE_NEW)) {
        if (r->n == 16) snprintf(E.note, sizeof E.note, "16 lights is the most a room holds");
        else {
            float *l = r->l[r->n]; memset(l, 0, sizeof r->l[0]);
            for (int j = 0; j < 3; j++) { l[j] = cp[j] + 3.0f * fw[j]; l[3 + j] = 2.0f * pal[E.col][j]; }
            l[6] = 10.0f; E.sel = r->n++; E.blink = now + 1000; E.dirty = 1;
        }
    }
    if (r && E.sel < r->n && (hit & 1 << RTE_DEL)) {
        memmove(r->l[E.sel], r->l[E.sel + 1], (size_t)(r->n - E.sel - 1) * sizeof r->l[0]);
        if (E.sel >= --r->n && E.sel) E.sel--;
        E.blink = now + 1000; E.dirty = 1;
    }
    if (r && r->n && (hit & 1 << RTE_NEXT)) { E.sel = (E.sel + 1) % r->n; E.blink = now + 1000; }
    float *l = r && E.sel < r->n ? r->l[E.sel] : NULL;
    if (l) {                                      /* held: 1.5 m a second, twice as bright a second, the reach 1.6 times, the cone 30 degrees */
        float g = exp2f(dt * (HELD(RTE_BRIGHT) - HELD(RTE_DIM))), a = acosf(l[11]) + 0.5f * dt * (HELD(RTE_WIDE) - HELD(RTE_NARROW));
        for (int j = 0; j < 3; j++) {
            float mv = 1.5f * dt * ((HELD(RTE_FWD) - HELD(RTE_BACK)) * fh[j] + (HELD(RTE_RIGHT) - HELD(RTE_LEFT)) * rh[j] + (j == 2) * (HELD(RTE_UP) - HELD(RTE_DOWN)));
            l[j] += mv; l[8 + j] += mv; l[3 + j] *= g;      /* (a spot keeps its aim) */
        }
        l[6] = fminf(fmaxf(l[6] * exp2f(0.7f * dt * (HELD(RTE_FAR) - HELD(RTE_NEAR))), 0.5f), 100.0f);
        if (l[7] > 0.5f) l[11] = cosf(fminf(fmaxf(a, 0.09f), 1.55f));
        if (hit & 1 << RTE_SPOT) {                /* a spot aims where the camera looks: pressed twice, it aims again */
            l[7] = l[7] > 0.5f ? 0.0f : 1.0f;
            for (int j = 0; j < 3; j++) l[8 + j] = l[j] + 5.0f * fw[j];
            if (l[11] <= 0.0f) l[11] = 0.5f;
        }
        if (hit & 1 << RTE_COLOUR) { float b = fmaxf(l[3], fmaxf(l[4], l[5])); E.col = (E.col + 1) % 5; for (int j = 0; j < 3; j++) l[3 + j] = b * pal[E.col][j]; }
        if (held & ~(1L << RTE_F7 | 1L << RTE_NEXT)) E.dirty = 1;
    }
#undef HELD
    {   static char row[18][72]; const char *rp[18]; char title[64]; int n = 0;
        for (int i = 0; r && i < r->n; i++, n++) {
            const float *a = r->l[i];
            int c = snprintf(row[n], sizeof row[n], "%d %s  %.1f %.1f %.1f   colour %.2f %.2f %.2f   reach %.0f", i + 1, a[7] > 0.5f ? "spot " : "point", a[0], a[1], a[2], a[3], a[4], a[5], a[6]);
            if (a[7] > 0.5f && c > 0 && c < (int)sizeof row[n]) snprintf(row[n] + c, sizeof row[n] - c, "   cone %.0f", acosf(a[11]) * 180.0f / 3.14159265f);
        }
        if (!r || !r->n) snprintf(row[n++], sizeof row[0], "%s", r ? "Numpad 0 adds a light 3 m ahead of the camera" : "Numpad 0 makes a room here, tied to the game's nearest lamp");
        if (E.note[0]) snprintf(row[n++], sizeof row[0], "%s", E.note);
        for (int i = 0; i < n; i++) rp[i] = row[i];
        if (rt_bake() != 0.0f) snprintf(title, sizeof title, "Light editor: the lights show only with HL_RT_BAKE=0");
        else if (r) snprintf(title, sizeof title, "Light editor: %s", r->name);
        else snprintf(title, sizeof title, "Light editor: no room here");
        pcmenu_debug_list(title, rp, n, r && r->n ? E.sel : -1, "Numpad: 8 2 4 6 move, 9 3 up/down, + - bright, * / reach, 0 new, . delete, 5 next, 7 spot, 1 colour, PgUp PgDn cone, F7 save");
    }
}

static void rt_keep_scene(void) {
    VTex *vs = vt_get(H.scene);
    H.prev_frame = -1;
    if (!vs || !fmt_supported(vs->fmt, VK_FORMAT_FEATURE_BLIT_SRC_BIT)) return;
    pass_end(); cmd_begin();
    pt_mark(1, 1, 0, 0x127, 0, 0, 1);
    int w = vs->w / 2, h = vs->h / 2;
    if (!H.prev.vt || w != H.gw || h != H.gh) {
        if (H.prev.vt) { vt_garbage(H.prev.vt); for (int i = 0; i < 4; i++) vt_garbage(H.gi[i].vt); for (int i = 0; i < 3; i++) vt_garbage(H.rf[i].vt); }
        H.prev_levels = 1; while ((w >> H.prev_levels) || (h >> H.prev_levels)) H.prev_levels++;
        fsr_img(&H.prev, VK_FORMAT_R16G16B16A16_SFLOAT, w, h, H.prev_levels, 1);      /* every level: the rays read the fourth (a small bright thing is spread out: two rays a pixel find it evenly); the last is the picture's average */
        for (int i = 0; i < 4; i++) fsr_img(&H.gi[i], VK_FORMAT_R16G16B16A16_SFLOAT, w, h, 1, 1);
        for (int i = 0; i < 3; i++) fsr_img(&H.rf[i], VK_FORMAT_R16G16B16A16_SFLOAT, w, h, 1, 1);      /* the reflections: traced, two histories */
        H.gw = w; H.gh = h; H.gi_last = -2;
    }
    vt_layout(vs, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    fsr_barrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
    VkImageBlit b; memset(&b, 0, sizeof b);
    b.srcSubresource.aspectMask = b.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT; b.srcSubresource.layerCount = b.dstSubresource.layerCount = 1;
    b.srcOffsets[1].x = vs->w; b.srcOffsets[1].y = vs->h; b.dstOffsets[1].x = w; b.dstOffsets[1].y = h; b.srcOffsets[1].z = b.dstOffsets[1].z = 1;
    vkCmdBlitImage(R.cmd, vs->img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, H.prev.vt->img, VK_IMAGE_LAYOUT_GENERAL, 1, &b, VK_FILTER_LINEAR);
    for (int l = 1; l < H.prev_levels; l++) {
        fsr_barrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT);
        b.srcSubresource.mipLevel = (uint32_t)l - 1; b.dstSubresource.mipLevel = (uint32_t)l;
        b.srcOffsets[1].x = w >> (l - 1) ? w >> (l - 1) : 1; b.srcOffsets[1].y = h >> (l - 1) ? h >> (l - 1) : 1; b.dstOffsets[1].x = w >> l ? w >> l : 1; b.dstOffsets[1].y = h >> l ? h >> l : 1;
        vkCmdBlitImage(R.cmd, H.prev.vt->img, VK_IMAGE_LAYOUT_GENERAL, H.prev.vt->img, VK_IMAGE_LAYOUT_GENERAL, 1, &b, VK_FILTER_LINEAR);
    }
    fsr_barrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
    memcpy(H.pvp, &H.cam.m[32], sizeof H.pvp);
    H.prev_frame = F.frame;
}
/* the bounce light, added to the game's diffuse light image before the first material draw (fs: that draw's stage, which
 * samples the light images at units 0 and 1) */
static void rt_gi(VStage *fs) {
    if (H.built != F.frame || H.prev_frame != F.frame - 1 || !H.prev.vt) return;
    Tex *lt = NULL; View view; SamplerParams sp;
    unsigned un = (unsigned)rt_env("HL_RT_GI_UNIT", 0.0f);
    (void)fs;
    if (un >= 32 || !(nvn_front_handle(R.tpool, R.spool, R.nvn_tex[1][un], &lt, &view, &sp) & 1) || !lt || lt->dead || lt->b.format != 0x3f || lt->b.width != H.depth->b.width) return;
    VTex *vl = vt_get(lt), *vd = vt_get(H.depth), *vg = H.gbuf && !H.gbuf->dead ? vt_get(H.gbuf) : NULL;
    if (!vl || !vd || !vg || vl->w / 2 != H.gw || vl->h / 2 != H.gh || !fmt_supported(vl->fmt, VK_FORMAT_FEATURE_BLIT_DST_BIT)) return;
    const float *m = H.cam.m;
    pass_end(); cmd_begin();
    rt_mats_set();                                 /* this frame's textures: the captured draws' colours and what the lights project */
    rt_rooms_add(m);
    {   float hdr[4] = {H.nl_frame == F.frame ? (float)H.nl : 0.0f, (rt_mode() & 16) ? rt_env("HL_RT_PT_ENV", 0.12f) * (1.0f - (rt_bake() < 1.0f ? rt_bake() : 1.0f)) : 0.0f, rt_env("HL_RT_EMIT", 1.0f), 0};      /* (LM3's glowing textures are painted, not bright enough to light their room: 8 suits the garden suites without the bake, and is far too much where lamps are) */      /* this frame's lights, for the passes */
        static float up[4 + RT_LIGHTS * RT_LF];
        memcpy(up, hdr, 16); memcpy(up + 4, H.lamp, sizeof H.lamp);
        { int only = (int)rt_env("HL_RT_LIGHT_ONLY", -1.0f); if (only >= 0 && only < H.nl) { up[0] = 1.0f; memcpy(up + 4, H.lamp[only], RT_LF * 4); } }      /* TEST: one light of the list alone */
        H.lb_n = RT_LIGHTS; H.lb_off = ring_raw(up, sizeof up);
        cmd_begin(); }
    pt_mark(1, 1, 0, 0x11e, 0, 0, 1);
    if (!H.gic.vt || vl->w != H.cw || vl->h != H.ch) {
        if (H.gic.vt) { vt_garbage(H.gic.vt); vt_garbage(H.rfc.vt); for (int i = 0; i < 3; i++) vt_garbage(H.pt[i].vt); }
        fsr_img(&H.gic, VK_FORMAT_R16G16B16A16_SFLOAT, vl->w, vl->h, 1, 1); H.cw = vl->w; H.ch = vl->h; H.gic_new = 1; H.pt_new = 1;
        fsr_img(&H.rfc, VK_FORMAT_R16G16B16A16_SFLOAT, vl->w, vl->h, 1, 1);      /* the specular light image with the reflections; gic keeps the whole diffuse light until the next frame (k_em reads it) */
        for (int i = 0; i < 3; i++) fsr_img(&H.pt[i], VK_FORMAT_R16G16B16A16_SFLOAT, vl->w, vl->h, 1, 1);      /* the path tracer's direct light: traced, two histories */
    }
    int reset = H.gi_last != F.frame - 1, pt = (rt_mode() & 16) && H.nl_frame == F.frame;      /* path tracing: only with this frame's lamps read */
    if (pt != H.pt_was) { reset = 1; H.pt_was = pt; }
    H.gi_last = F.frame;
    float k[32] = {m[16], m[21], m[18], m[22], m[26], m[27], (float)(F.frame % 64), rt_env("HL_RT_DEBUG", 0.0f), (float)H.gw, (float)H.gh, rt_env("HL_RT_GI_RAYS", 2.0f), rt_env("HL_RT_GI_HIDDEN", 1.0f),
                   pt ? rt_env("HL_RT_PT_DIST", 80.0f) : rt_env("HL_RT_GI_DIST", 8.0f), pt ? rt_env("HL_RT_PT_BOUNCES", 3.0f) : 1.0f, rt_env("HL_RT_GI_CLAMP", 8.0f), reset ? 1.0f : rt_env("HL_RT_GI_BLEND", 0.05f)};
    for (int r = 0; r < 4; r++) for (int c = 0; c < 4; c++) { double v = 0; for (int i = 0; i < 4; i++) v += (double)H.pvp[r * 4 + i] * m[48 + i * 4 + c]; k[16 + c * 4 + r] = (float)v; }      /* last frame's clip from this frame's view, column major */
    VkImageView dv = rt_view(H.depth, vd), gv = rt_view(H.gbuf, vg), lv = rt_view(lt, vl);
    vt_layout(vd, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL); vt_layout(vg, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL); vt_layout(vl, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    fsr_barrier(VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT);      /* last frame's reads of our images (the materials read the bounce light) */
    int cur = 1 + (int)(F.frame & 1), old = 3 - cur;
    g_rt_s1 = H.lin;
    pt_mark(1, 1, 0, 0x121, 0, 0, 1);
    {   float ke[32];                              /* the picture's lights, compacted into H.em_buf (k_em) */
        if (!H.em.vt) fsr_img(&H.em, VK_FORMAT_R16G16B16A16_SFLOAT, 1, 1, 1, 1);
        rc_flush(); rt_FillBuf(R.cmd, H.em_buf.buf, 0, 16, 0);
        fsr_barrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
        memcpy(ke, k, sizeof ke); ke[8] = 16.0f; ke[9] = 9.0f;
        ke[15] = rt_bake() == 0.0f && !reset && !H.gic_new ? 1.0f : 0.0f; H.gic_new = 0;      /* without the bake: what glows is what is brighter than its light explains */
        g_rt_ta = H.gic.all;
        rt_dispatch(9, dv, vd->layout, H.prev.all, VK_IMAGE_LAYOUT_GENERAL, gv, vg->layout, H.em.lvl[0], 16, 9, ke, 128, NULL);
        g_rt_ta = VK_NULL_HANDLE; }
    pt_mark(1, 1, 0, 0x122, 0, 0, 1);
    rt_dispatch(3, dv, vd->layout, H.prev.all, VK_IMAGE_LAYOUT_GENERAL, gv, vg->layout, H.gi[0].lvl[0], H.gw, H.gh, k, 128, NULL);
    {   /* TEST ONLY: HL_RT_GIDUMP=<run>: that run's traced image (4 x half float a pixel) as rt_gi_<w>x<h>.bin in HL_SHOT_DIR; with HL_RT_DEBUG=7 it is the colour the eye's ray finds. One GPU wait. */
        static LONG64 at = -2;
        if (at == -2) at = getenv("HL_RT_GIDUMP") ? atoll(getenv("HL_RT_GIDUMP")) : -1;
        if (at >= 0 && H.gi_runs >= at) {
            VMem dm; VkBuffer db = vbuf_new((uint64_t)H.gw * H.gh * 8, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &dm);
            VkBufferImageCopy c; memset(&c, 0, sizeof c);
            c.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT; c.imageSubresource.layerCount = 1; c.imageExtent.width = (uint32_t)H.gw; c.imageExtent.height = (uint32_t)H.gh; c.imageExtent.depth = 1;
            vkCmdCopyImageToBuffer(R.cmd, H.gi[0].vt->img, VK_IMAGE_LAYOUT_GENERAL, db, 1, &c);
            fsr_barrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT);
            cmd_wait_all();
            char path[MAX_PATH]; snprintf(path, sizeof path, "%s/rt_gi_%dx%d.bin", getenv("HL_SHOT_DIR") ? getenv("HL_SHOT_DIR") : ".", H.gw, H.gh);
            FILE *f = fopen(path, "wb");
            if (f) { fwrite(dm.map, 8, (size_t)H.gw * H.gh, f); fclose(f); }
            vkDestroyBuffer(V.device, db, NULL); vmem_free(dm);
            printf("nvn_vk_rt: TEST: bounce light run %lld dumped (%dx%d); %d colour textures in %d slots, %d ready\n", (long long)H.gi_runs, H.gw, H.gh, H.nslot - 1, RT_MATS, H.mats_known);
            at = -1; cmd_begin();
        }
    }
    pt_mark(1, 1, 0, 0x123, 0, 0, 1);
    g_rt_ta = H.gi[0].all;
    rt_dispatch(4, dv, vd->layout, H.gi[old].all, VK_IMAGE_LAYOUT_GENERAL, gv, vg->layout, H.gi[cur].lvl[0], H.gw, H.gh, k, 128, NULL);
    {   float k14 = k[14];
        g_rt_s1 = VK_NULL_HANDLE; g_rt_ta = H.gi[cur].all; k[14] = 0.0f;
        rt_dispatch(5, dv, vd->layout, dv, vd->layout, gv, vg->layout, H.gi[0].lvl[0], H.gw, H.gh, k, 128, NULL);
        g_rt_ta = H.gi[0].all; k[14] = 1.0f;
        rt_dispatch(5, dv, vd->layout, dv, vd->layout, gv, vg->layout, H.gi[3].lvl[0], H.gw, H.gh, k, 128, NULL);
        k[14] = k14; }
    k[8] = (float)vl->w; k[9] = (float)vl->h; k[13] = rt_env("HL_RT_GI_STRENGTH", 1.0f);
    VkImageView base = lv; VkImageLayout basel = vl->layout;      /* what the bounce light is added to: the game's light image, or the path tracer's direct light */
    if (pt) {
        pt_mark(1, 1, 0, 0x124, 0, 0, 1);
        k[12] = rt_env("HL_RT_PT_SOFT", 0.03f);
        g_rt_ta = VK_NULL_HANDLE;
        rt_dispatch(8, dv, vd->layout, dv, vd->layout, gv, vg->layout, H.pt[0].lvl[0], vl->w, vl->h, k, 128, NULL);
        /* No pass over time for it: with one (pass 4 at full size, reading last frame's result), the GPU hung in that pass and the device
           was lost in about 6 of 10 runs that had to make fresh stages (RADV 26.3, RX 9070 XT; its hang report: a read one page past a
           command buffer's memory); never in a run with its stages ready. The cause was not found. The soft edge of a shadow is one
           ray a frame now, averaged by the game's own TAA. */
        base = H.pt[0].all; basel = VK_IMAGE_LAYOUT_GENERAL; H.pt_runs++;
    }
    pt_mark(1, 1, 0, 0x125, 0, 0, 1);
    g_rt_ta = H.gi[3].all;
    rt_dispatch(6, dv, vd->layout, base, basel, gv, vg->layout, H.gic.lvl[0], vl->w, vl->h, k, 128, NULL);
    g_rt_ta = VK_NULL_HANDLE;
    fsr_barrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT);      /* the materials read the bounce light; the blit below reads the sum */
    {   /* TEST ONLY: HL_RT_LBDUMP=<run>: the game's diffuse light image (packed B10G11R11, 4 bytes a pixel) and what goes in its place (4 x half float) as rt_lb_game / rt_lb_ours_<w>x<h>.bin in HL_SHOT_DIR.
           With HL_RT_DEBUG=8 the second is the lamps' light as worked out here: the two side by side say which light is read wrong. One GPU wait. */
        static LONG64 at = -2;
        if (at == -2) at = getenv("HL_RT_LBDUMP") ? atoll(getenv("HL_RT_LBDUMP")) : -1;
        if (at >= 0 && H.gi_runs >= at && vl->fmt == VK_FORMAT_B10G11R11_UFLOAT_PACK32) {
            VMem dm[2]; VkBuffer db[2];
            VkBufferImageCopy c; memset(&c, 0, sizeof c);
            c.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT; c.imageSubresource.layerCount = 1; c.imageExtent.width = (uint32_t)vl->w; c.imageExtent.height = (uint32_t)vl->h; c.imageExtent.depth = 1;
            db[0] = vbuf_new((uint64_t)vl->w * vl->h * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &dm[0]); db[1] = vbuf_new((uint64_t)vl->w * vl->h * 8, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &dm[1]);
            vt_layout(vl, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
            vkCmdCopyImageToBuffer(R.cmd, vl->img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, db[0], 1, &c);
            vkCmdCopyImageToBuffer(R.cmd, H.gic.vt->img, VK_IMAGE_LAYOUT_GENERAL, db[1], 1, &c);
            fsr_barrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT);
            cmd_wait_all();
            for (int i = 0; i < 2; i++) {
                char path[MAX_PATH]; snprintf(path, sizeof path, "%s/rt_lb_%s_%dx%d.bin", getenv("HL_SHOT_DIR") ? getenv("HL_SHOT_DIR") : ".", i ? "ours" : "game", vl->w, vl->h);
                FILE *f = fopen(path, "wb");
                if (f) { fwrite(dm[i].map, i ? 8 : 4, (size_t)vl->w * vl->h, f); fclose(f); }
                vkDestroyBuffer(V.device, db[i], NULL); vmem_free(dm[i]);
            }
            printf("nvn_vk_rt: TEST: light images of bounce light run %lld dumped (%dx%d), %d lights\n", (long long)H.gi_runs, vl->w, vl->h, H.nl);
            for (int i = 0; i < H.nl; i++) printf("nvn_vk_rt: TEST: light %d: place %.2f %.2f %.2f reach %.2f start %.2f colour %.3f %.3f %.3f cone %.9g %.9g %.9g kind %g shadow from %.2f fade in %.2f %.2f texture slot %g\n", i,
                                                  H.lamp[i][0], H.lamp[i][1], H.lamp[i][2], H.lamp[i][3], H.lamp[i][7], H.lamp[i][8], H.lamp[i][9], H.lamp[i][10], H.lamp[i][14], H.lamp[i][12], H.lamp[i][11], H.lamp[i][13], H.lamp[i][15], H.lamp[i][16], H.lamp[i][17], H.lamp[i][18]);
            for (int i = 0; i < H.nl; i++) if (H.lamp[i][18] > 0.5f) { Tex *t = H.slot[(int)H.lamp[i][18]]; VTex *vt = t && !t->dead ? t->vk : NULL;
                printf("nvn_vk_rt: TEST: light %d projects format 0x%x %dx%d target %d, image %s layout %d samples %d, scale %.3f, matrix", i, t->b.format, t->b.width, t->b.height, t->b.target, vt ? "made" : "NOT MADE", vt ? (int)vt->layout : -1, vt ? vt->samples : 0, H.lamp[i][19]);
                for (int k = 24; k < 40; k++) printf(" %.3f", H.lamp[i][k]); printf("\n"); }
            at = -1; cmd_begin();
        }
    }
    vt_layout(vl, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkImageBlit b; memset(&b, 0, sizeof b);
    b.srcSubresource.aspectMask = b.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT; b.srcSubresource.layerCount = b.dstSubresource.layerCount = 1;
    b.srcOffsets[1].x = b.dstOffsets[1].x = vl->w; b.srcOffsets[1].y = b.dstOffsets[1].y = vl->h; b.srcOffsets[1].z = b.dstOffsets[1].z = 1;
    vkCmdBlitImage(R.cmd, H.gic.vt->img, VK_IMAGE_LAYOUT_GENERAL, vl->img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &b, VK_FILTER_NEAREST);
    {   /* the reflections, into the specular light image (unit 1 of the material draws), with the same lights, colours and last frame's scene.
           shortcut: they run only with the bounce light (its uploads and images); a pass of their own when one is wanted without the other */
        Tex *st = NULL; VTex *vsp;
        if ((rt_mode() & 8) && un == 0 && (nvn_front_handle(R.tpool, R.spool, R.nvn_tex[1][1], &st, &view, &sp) & 1) && st && !st->dead && st != lt && st->b.format == 0x3f && st->b.width == lt->b.width && st->b.height == lt->b.height &&
            (vsp = vt_get(st)) != NULL && vsp->w == vl->w && vsp->h == vl->h && vsp->fmt == vl->fmt) {
            k[8] = (float)H.gw; k[9] = (float)H.gh; k[10] = rt_env("HL_RT_REFL_SPREAD", 1.0f); k[12] = rt_env("HL_RT_REFL_DIST", 30.0f); k[13] = rt_env("HL_RT_REFL_STRENGTH", 2.0f);
            k[15] = reset ? 1.0f : rt_env("HL_RT_REFL_BLEND", 0.15f);
            VkImageView sv = rt_view(st, vsp);
            fsr_barrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);      /* the blit above read the image the sum goes into */
            pt_mark(1, 1, 0, 0x126, 0, 0, 1);
            vt_layout(vsp, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
            g_rt_s1 = H.lin;
            rt_dispatch(7, dv, vd->layout, H.prev.all, VK_IMAGE_LAYOUT_GENERAL, gv, vg->layout, H.rf[0].lvl[0], H.gw, H.gh, k, 128, NULL);
            g_rt_ta = H.rf[0].all;
            rt_dispatch(4, dv, vd->layout, H.rf[old].all, VK_IMAGE_LAYOUT_GENERAL, gv, vg->layout, H.rf[cur].lvl[0], H.gw, H.gh, k, 128, NULL);
            g_rt_s1 = VK_NULL_HANDLE; g_rt_ta = H.rf[cur].all;
            k[7] = k[7] == 6.0f || k[7] == 8.0f ? 0.0f : k[7];      /* (the bounce light's own test views) */
            k[8] = (float)vsp->w; k[9] = (float)vsp->h;
            rt_dispatch(6, dv, vd->layout, sv, vsp->layout, gv, vg->layout, H.rfc.lvl[0], vsp->w, vsp->h, k, 128, NULL);
            g_rt_ta = VK_NULL_HANDLE;
            vt_layout(vsp, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
            vkCmdBlitImage(R.cmd, H.rfc.vt->img, VK_IMAGE_LAYOUT_GENERAL, vsp->img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &b, VK_FILTER_NEAREST);
            fsr_barrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT);
            H.rf_runs++;
        }
    }
    H.lb_n = 0;
    if (H.gi_runs % 600 == 0) printf("nvn_vk_rt: the camera is at %.2f %.2f %.2f (world), looking along %.2f %.2f %.2f\n", m[51], m[55], m[59], -m[50], -m[54], -m[58]);
    if (H.gi_runs++ % 600 == 0) printf("nvn_vk_rt: reflections: %lld runs so far (HL_RT_REFL); path-traced direct light: %lld runs (HL_RT_PT), %d lamps this frame, %d light draws not read\n", (long long)H.rf_runs, (long long)H.pt_runs, H.nl_frame == F.frame ? H.nl : 0, H.nl_skip);
    if (H.gi_runs % 600 == 1) printf("nvn_vk_rt: bounce light run %lld: %dx%d traced, added to the light image at unit %u (%dx%d); lights read this frame %d, light draws not read %d; colour textures %d\n", (long long)H.gi_runs, H.gw, H.gh, un, vl->w, vl->h, H.nl_frame == F.frame ? H.nl : 0, H.nl_skip, H.mats_known);
}

/* before a shadowed light's draw (its stage is the rt_shadow_text one): that light's shadow, traced into H.mask */
/* a shadowed light's draw: its shadow map's light; its casters, and those of the map it is a copy of, stay in the top level */
static RtLight *rt_light_keep(VStage *fs) {
    Tex *sm = NULL;
    for (int i = 0; i < fs->nsmp && !sm; i++) {
        Tex *t = NULL; View view; SamplerParams sp;
        if (fs->smp[i].shadow && fs->smp[i].unit < 32 && (nvn_front_handle(R.tpool, R.spool, R.nvn_tex[1][fs->smp[i].unit], &t, &view, &sp) & 1) && t && !t->dead && t->b.format == 0x32) sm = t;
    }
    RtLight *l = sm ? rt_light_of(sm, 0) : NULL, *sl = l && l->src ? rt_light_of(l->src, 0) : NULL;
    if (l) l->alive = F.frame;
    if (sl) sl->alive = F.frame;
    return l;
}
static void rt_light(VStage *fs) {
    RtLight *l = rt_light_keep(fs);
    VTex *vc = vt_get(R.col[0].tex), *vd = vt_get(H.depth), *vg = H.gbuf && !H.gbuf->dead ? vt_get(H.gbuf) : NULL;
    if (!l || !vc || !vd || !vg) { H.nolight++; return; }
    double lvp[16], inv[16];
    for (int r = 0; r < 4; r++) for (int c = 0; c < 4; c++) lvp[r * 4 + c] = l->vp[c * 4 + r];      /* the game's matrices are for row vectors */
    fsr_inv4(lvp, inv);
    if (fabs(inv[14]) < 1e-9 || fabs(inv[15]) < 1e-9) { H.nolight++; return; }      /* shortcut: a light without a place (orthographic: a sun) keeps its shadow map */
    double eye[3] = {inv[2] / inv[14], inv[6] / inv[14], inv[10] / inv[14]};       /* inverse x (0, 0, 1, 0): the point every ray of the light leaves from */
    double nr[3] = {inv[3] / inv[15] - eye[0], inv[7] / inv[15] - eye[1], inv[11] / inv[15] - eye[2]};      /* the middle of its near plane */
    const float *m = H.cam.m;
    float k[32] = {m[16], m[21], m[18], m[22], m[26], m[27], (float)(F.frame % 64), rt_env("HL_RT_DEBUG", 0.0f), (float)vc->w, (float)vc->h, rt_env("HL_RT_SHADOW_RAYS", 2.0f), rt_env("HL_RT_SHADOW_SOFT", 0.03f)};
    for (int r = 0; r < 3; r++) k[12 + r] = (float)(m[r * 4] * eye[0] + m[r * 4 + 1] * eye[1] + m[r * 4 + 2] * eye[2] + m[r * 4 + 3]);
    k[15] = (float)sqrt(nr[0] * nr[0] + nr[1] * nr[1] + nr[2] * nr[2]);
    for (int r = 0; r < 4; r++) for (int c = 0; c < 4; c++) { double v = 0; for (int i = 0; i < 4; i++) v += lvp[r * 4 + i] * m[48 + i * 4 + c]; k[16 + c * 4 + r] = (float)v; }      /* light clip from view, column major */
    /* the light's part of the picture: the eight corners of its frustum, seen by the camera (one behind the camera: all of it) */
    uint32_t gx = (uint32_t)(vc->w + 7) / 8, gy = (uint32_t)(vc->h + 7) / 8;
    uint32_t rect[4] = {0, 0, gx, gy};
    {   double x0 = 1e9, y0 = 1e9, x1 = -1e9, y1 = -1e9; int all = 0;
        for (int i = 0; i < 8 && !all; i++) {
            double cl[4] = {i & 1 ? 1.0 : -1.0, i & 2 ? 1.0 : -1.0, i & 4 ? 1.0 : 0.0, 1.0}, wd[4], v[3];
            for (int r = 0; r < 4; r++) wd[r] = inv[r * 4] * cl[0] + inv[r * 4 + 1] * cl[1] + inv[r * 4 + 2] * cl[2] + inv[r * 4 + 3];
            if (fabs(wd[3]) < 1e-12) { all = 1; break; }
            for (int r = 0; r < 3; r++) v[r] = (m[r * 4] * wd[0] + m[r * 4 + 1] * wd[1] + m[r * 4 + 2] * wd[2]) / wd[3] + m[r * 4 + 3];
            if (-v[2] < 0.1) { all = 1; break; }
            double sx = ((m[16] * v[0] / -v[2] - m[18]) * 0.5 + 0.5) * vc->w, sy = (0.5 - (m[21] * v[1] / -v[2] - m[22]) * 0.5) * vc->h;
            if (sx < x0) x0 = sx; if (sx > x1) x1 = sx; if (sy < y0) y0 = sy; if (sy > y1) y1 = sy;
        }
        if (!all) {
            if (x0 < 0) x0 = 0; if (y0 < 0) y0 = 0; if (x1 > vc->w) x1 = vc->w; if (y1 > vc->h) y1 = vc->h;
            if (x1 <= x0 || y1 <= y0) { H.lights_frame++; return; }      /* not in the picture: the 1 x 1 answer stands, nothing of it is drawn */
            rect[0] = (uint32_t)x0 / 8; rect[1] = (uint32_t)y0 / 8; rect[2] = ((uint32_t)x1 + 7) / 8 - rect[0]; rect[3] = ((uint32_t)y1 + 7) / 8 - rect[1];
            if (!rect[2]) rect[2] = 1; if (!rect[3]) rect[3] = 1;
        }
    }
    int full_rect = rect[0] == 0 && rect[1] == 0 && rect[2] >= gx && rect[3] >= gy;
    pass_end(); cmd_begin();
    pt_mark(1, 1, 0, 0x11c, 0, 0, 1);
    if (!H.mask.vt || vc->w != H.mw || vc->h != H.mh) { if (H.mask.vt) vt_garbage(H.mask.vt); fsr_img(&H.mask, VK_FORMAT_R16G16_SFLOAT, vc->w, vc->h, 1, 1); H.mw = vc->w; H.mh = vc->h; }
    if (vd->layout != VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL && vd->layout != VK_IMAGE_LAYOUT_GENERAL) vt_layout(vd, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    if (vg->layout != VK_IMAGE_LAYOUT_GENERAL) vt_layout(vg, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    fsr_barrier(VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT);      /* the light before read it */
    if (!full_rect) {
        VkClearColorValue cv; cv.float32[0] = cv.float32[1] = 1.0f; cv.float32[2] = cv.float32[3] = 0.0f;      /* lit, where the rectangle does not reach */
        VkImageSubresourceRange rg = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        fsr_barrier(VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
        vkCmdClearColorImage(R.cmd, H.mask.vt->img, VK_IMAGE_LAYOUT_GENERAL, &cv, 1, &rg);
        fsr_barrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT);
    }
    VkImageView dv = rt_view(H.depth, vd), gv = rt_view(H.gbuf, vg);
    rt_dispatch(2, dv, vd->layout, dv, vd->layout, gv, vg->layout, H.mask.lvl[0], vc->w, vc->h, k, 128, full_rect ? NULL : rect);
    g_rt_mask_view = H.mask.all;
    H.lights_frame++;
}

/* nvn_vk_draw.c draw_prepare, every draw, before its textures (may end the pass):
 *  - a shadow map's draws name the light's camera (c3 of the pass: one view-projection), a copy of a shadow map takes its source's;
 *  - the first draw that samples the pre-pass's depth: the frame's structure (rt_frame);
 *  - a light's draw whose stage looks a shadow map up: the stage is marked (its next translation is rt_shadow_text's), and from
 *    then on each of its draws gets its light's shadow traced first (rt_light);
 *  - the game's occlusion pass names its image; the first draw into the scene that samples it runs rt_run.
 * potential: a draw the GPU may cull (only the bindings are set). */
static void rt_draw(VStage *fs, int potential) {
    g_rt_mask_view = VK_NULL_HANDLE; H.mat_pending = NULL;
    if (!rt_on()) return;
    Tex *c = R.ncol >= 1 ? R.col[0].tex : NULL;
    int shadow_map = !R.ncol && R.depth.tex && R.depth.tex->b.format == 0x32;
    if (H.cast.n && !potential && (H.cast_frame != F.frame || (!shadow_map && H.cast.n >= 64))) rt_cast_flush();      /* an earlier frame's, or many: not kept for rt_frame */
    if (shadow_map) {
        RtLight *l = R.ubo[0][0].addr && R.ubo[0][0].size >= 64 ? rt_light_of(R.depth.tex, 1) : NULL;
        if (l) { const void *srcp = P(R.ubo[0][0].addr); if (memcmp(l->vp, srcp, 64)) { memcpy(l->vp, srcp, 64); l->near_ok = 0; } }
        return;
    }
    if (!fs) return;
    if (R.ncol == 1 && !R.depth.tex && c && c->b.format == 0x32) {
        for (int i = 0; i < fs->nsmp; i++) {
            Tex *t = NULL; View view; SamplerParams sp; RtLight *src;
            if (fs->smp[i].unit < 32 && (nvn_front_handle(R.tpool, R.spool, R.nvn_tex[1][fs->smp[i].unit], &t, &view, &sp) & 1) && t && t != c && t->b.format == 0x32 && (src = rt_light_of(t, 0)) != NULL) {
                RtLight *dst = rt_light_of(c, 1);
                src->alive = F.frame;              /* the still part of a light's shadow: drawn once, copied every frame */
                if (dst) { if (memcmp(dst->vp, src->vp, 64)) { memcpy(dst->vp, src->vp, 64); dst->near_ok = 0; } dst->src = t; }
                break;
            }
        }
        return;
    }
    int kind = H.none.vt && R.prog[1] ? R.prog[1]->st[1].rtsh : 0, patched = kind == 1;
    if (patched) { g_rt_mask_view = H.none.all; g_rt_mask_smp = H.lin; }      /* whatever follows, unit 31 names an image */
    if (kind >= 2) { g_rt_mask_view = H.zero.all; g_rt_mask_smp = H.lin; }    /* a material's stage: the game's ambient light as it is, unless the bounce light ran (below) */
    if (potential || H.frame != F.frame || !H.depth || H.depth->dead) return;
    if (H.tried != F.frame && fsr_reads_vt(fs, H.depth, H.depth->vk)) { H.tried = F.frame; rt_frame(); }
    if (R.ncol == 1 && !R.depth.tex && c->b.format == 0x1 && c->b.width * 2 == H.depth->b.width && H.ao_frame != F.frame) {      /* R8 at half the scene's size, reading the pre-pass's R32UI */
        for (int i = 0; i < fs->nsmp; i++) {
            Tex *t = NULL; View view; SamplerParams sp;
            if (fs->smp[i].unit < 32 && (nvn_front_handle(R.tpool, R.spool, R.nvn_tex[1][fs->smp[i].unit], &t, &view, &sp) & 1) && t && !t->dead && t->b.format == 0xb && t->b.width == H.depth->b.width) { H.ao = c; H.ao_frame = F.frame; break; }
        }
        return;
    }
    if (c && c->b.format == 0x3f && R.depth.tex == H.depth && H.ao_frame != F.frame && (rt_mode() & 4) && R.blend_on && H.gbuf && !H.gbuf->dead && fsr_reads_vt(fs, H.gbuf, H.gbuf->vk)) rt_light_note(fs);      /* a light's draw: before the game's occlusion pass, added to the light images, reading the pre-pass's normals */
    if (c && c->b.format == 0x3f && R.depth.tex == H.depth && H.built == F.frame && (rt_mode() & 18)) {      /* a light: R11G11B10F with the scene's depth */
        int sh = 0;
        for (int i = 0; i < fs->nsmp; i++) sh |= fs->smp[i].shadow;
        if (rt_mode() & 16) { if (sh && H.ao_frame != F.frame && H.gbuf && fsr_reads_vt(fs, H.gbuf, H.gbuf->vk)) rt_light_keep(fs); sh = 0; }      /* path tracing: the lamps' rays want its casters; its own draw is replaced */
        if (sh && patched) { rt_light(fs); return; }
        if (sh && H.none.vt && H.gbuf && fsr_reads_vt(fs, H.gbuf, H.gbuf->vk)) { R.prog[1]->st[1].rtsh = 1;      /* (a light reads the pre-pass's normals; a material with a shadow map of its own does not) */ R.prog[1]->st[1].vk = NULL; H.marked++; return; }
    }
    if (H.ao_frame == F.frame && R.ncol == 1 && c && c->b.format == 0x3f && R.depth.tex == H.depth && (rt_mode() & 4)) {      /* a material draw (after the game's occlusion pass): LM3's colour texture is unit 3 */
        if (!kind && H.none.vt && (fs->in_attr >> 12 & 1)) { R.prog[1]->st[1].rtsh = 2; R.prog[1]->st[1].vk = NULL; H.marked++; }      /* its next translation scales the ambient light (rt_shadow_text) */
        else if (!kind && H.none.vt) for (int i = 0; i < fs->nsmp; i++) {      /* a lightmap: LM3's are BC6H (0x40), 2048 x 2048 */
            Tex *t = NULL; View view; SamplerParams sp;
            if (fs->smp[i].unit < 31 && !fs->smp[i].shadow && fs->smp[i].dim == DIM_2D && (nvn_front_handle(R.tpool, R.spool, R.nvn_tex[1][fs->smp[i].unit], &t, &view, &sp) & 1) && t && !t->dead && t->b.format == 0x40 && t->b.width >= 1024)
                { R.prog[1]->st[1].rtsh = 0x40 + fs->smp[i].unit; R.prog[1]->st[1].vk = NULL; H.marked++; break; }
        }
        for (int i = 0; i < fs->nsmp; i++) {
            Tex *t = NULL; View view; SamplerParams sp;
            if (fs->smp[i].unit != 3 || fs->smp[i].shadow || fs->smp[i].dim != DIM_2D) continue;
            if ((nvn_front_handle(R.tpool, R.spool, R.nvn_tex[1][3], &t, &view, &sp) & 1) && t && !t->dead) {
                int f = t->b.format;               /* a colour: an sRGB format (a normal map or a mask at unit 3 is another kind of material) */
                if (f == 0x37 || f == 0x38 || (f >= 0x45 && f <= 0x48) || f == 0x4e || (f >= 0x87 && f <= 0x94) || f == 0x9b || f == 0x9c) H.mat_pending = t;
            }
            break;
        }
    }
    if (H.ran != F.frame && H.ao_frame == F.frame && R.depth.tex == H.depth && H.ao && !H.ao->dead && H.ao->vk && c && fsr_reads_vt(fs, H.ao, H.ao->vk)) {      /* the first material draw */
        H.ran = F.frame; H.scene = c; H.scene_frame = F.frame;
        if (rt_mode() & 1) rt_run();
        if (rt_mode() & 4) rt_gi(fs);
    }
    /* (A material with neither probes nor a lightmap gets the bounce light like any other. Giving it the lamps' light alone at unit 0, in
       case its vertices hold baked light, lost the GPU device in every run that had to make fresh stages: the cause was not found.) */
    if (kind >= 2 && H.gi_last == F.frame && c == H.scene && (rt_mode() & 4) && !((int)rt_env("HL_RT_DEBUG", 0.0f) == 2)) g_rt_mask_view = H.gi[3].all;      /* the bounce light is in the light image: the ambient light gives way to it (the scene's own draws only: the image is the scene's size) */
    if (H.ran == F.frame && H.scene_frame == F.frame && c == H.scene) return;
    if ((rt_mode() & 4) && H.scene_frame == F.frame && H.prev_frame != F.frame && H.keep_tried != F.frame && c && !c->dead && c->vk && !H.scene->dead && H.scene->vk && c->vk != H.scene->vk &&
        fsr_reads_vt(fs, H.scene, H.scene->vk)) { H.keep_tried = F.frame; rt_keep_scene(); }
}

/* TEST, for lighting rooms by hand from a script: HL_RT_CMD=<file>, read at every frame's end and then emptied, one command a line
 * (answered in the log as "nvn_vk_rt: HL_RT_CMD: <command>"):
 *   bake <v>      HL_RT_BAKE from now on (the materials' stages are made again, once each)
 *   reload        the hand-placed lights read again from their file
 *   shot <path>   the next presented picture saved there (bmp; the panel is not in it; g_rt_shot, nvn_vk_draw.c)
 *   log           the camera and the game's lamps of this frame (rt_lamp_log)
 *   depth <path>  this frame's depth (the pre-pass's, 4 bytes a pixel: 24-bit unorm in the low bits or a float, as path.txt says) and
 *                 its camera (H.cam.m: view, projection, inverse view) in path.txt, so a script finds where a pixel stands. One GPU wait. */
static void rt_depth_dump(const char *path) {
    VTex *vd = H.depth && !H.depth->dead && H.built == F.frame ? vt_get(H.depth) : NULL;
    if (!vd) { printf("nvn_vk_rt: HL_RT_CMD depth: no depth this frame\n"); return; }
    VMem dm; VkBuffer db = vbuf_new((uint64_t)vd->w * vd->h * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &dm);
    VkBufferImageCopy c; memset(&c, 0, sizeof c);
    c.imageSubresource.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT; c.imageSubresource.layerCount = 1; c.imageExtent.width = (uint32_t)vd->w; c.imageExtent.height = (uint32_t)vd->h; c.imageExtent.depth = 1;
    pass_end(); cmd_begin();
    vt_layout(vd, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    vkCmdCopyImageToBuffer(R.cmd, vd->img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, db, 1, &c);
    fsr_barrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT);
    cmd_wait_all();
    char tp[320]; snprintf(tp, sizeof tp, "%s.txt", path);
    FILE *f = fopen(path, "wb"), *t = fopen(tp, "w");
    if (f) { fwrite(dm.map, 4, (size_t)vd->w * vd->h, f); fclose(f); }
    if (t) { fprintf(t, "%d %d %s\n", vd->w, vd->h, vd->fmt == VK_FORMAT_D24_UNORM_S8_UINT ? "d24" : "f32"); for (int i = 0; i < 64; i++) fprintf(t, "%.9g%c", (double)H.cam.m[i], i % 16 == 15 ? '\n' : ' '); fclose(t); }
    vkDestroyBuffer(V.device, db, NULL); vmem_free(dm);
    cmd_begin();
}
static void rt_cmd(void) {
    static const char *path; static int looked;
    if (!looked) { looked = 1; path = getenv("HL_RT_CMD"); }
    FILE *f = path ? fopen(path, "r") : NULL;
    if (!f) return;
    char buf[2048], a[300]; float v;
    size_t n = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    if (!n) return;
    buf[n] = 0;
    if ((f = fopen(path, "w"))) fclose(f);         /* taken */
    for (char *l = buf, *e; *l; l = e) {
        if ((e = strchr(l, '\n'))) *e++ = 0; else e = l + strlen(l);
        if (sscanf(l, "bake %f", &v) == 1) { g_rt_bake = v > 0.0f ? v : 0.0f; g_rt_bake_gen++; }
        else if (!strcmp(l, "reload")) {
            for (int k = 0; k < g_rt_nroom; k++) free(g_rt_room[k].pre);
            free(g_rt_tail); g_rt_tail = NULL; g_rt_nroom = -1; E.room = -1;
            rt_rooms_load();
        } else if (sscanf(l, "shot %299s", a) == 1) snprintf(g_rt_shot, sizeof g_rt_shot, "%s", a);
        else if (!strcmp(l, "log")) rt_lamp_log();
        else if (sscanf(l, "depth %299s", a) == 1) rt_depth_dump(a);
        else if (!*l) continue;
        printf("nvn_vk_rt: HL_RT_CMD: %s\n", l);
    }
    fflush(stdout);
}

static void rt_present(void) {                     /* a frame ends (before fsr_present counts it) */
    H.lights = H.lights_frame; H.lights_frame = 0;
    if (rt_on()) {                                 /* F6: the next of both, occlusion only, shadows only, off */
        static char name[96];
        int key = InterlockedExchange(&pcmenu_rt_key, 0) != 0;
        rt_mode();
        if (key) g_rt_mode = g_rt_mode == 28 ? 15 : g_rt_mode == 15 ? 1 : g_rt_mode == 1 ? 2 : g_rt_mode == 2 ? 4 : g_rt_mode == 4 ? 12 : g_rt_mode == 12 ? 0 : 28;      /* path tracing, the four effects on the game's lighting, occlusion, shadows, bounce light, that + reflections, off */
        else if (name[0]) goto named;
        if (g_rt_mode & 16) snprintf(name, sizeof name, " - ray tracing: path tracing");
        else snprintf(name, sizeof name, " - ray tracing:%s%s%s%s%s", g_rt_mode & 1 ? " occlusion" : "", g_rt_mode & 2 ? " shadows" : "", g_rt_mode & 4 ? " bounce light" : "", (g_rt_mode & 12) == 12 ? " reflections" : "", g_rt_mode & 7 ? "" : " OFF");
        printf("nvn_vk_rt: frame %lld:%s\n", (long long)F.frame, name + 2); fflush(stdout);
        if (key) pcmenu_note(name + 3);            /* issue 189: on screen too, a fullscreen window has no title */
        named: display_title_note = name;
        rt_edit();
        rt_cmd();
    }
    if (rt_on() && H.ok == 1 && F.frame % 600 == 599) {
        printf("nvn_vk_rt: shadows: %d lights traced last frame, %d light stages take the mask, %d light draws without a known light in the window; casters: %d shadow maps' in the top level, %u triangles\n", H.lights, H.marked, H.nolight, H.casters, H.cast_tris); H.nolight = 0;
        printf("nvn_vk_rt: %lld runs in %lld frames; last frame %d draws, %u triangles (static %u [%d draws], dyn %u; cache hits %lld misses %lld upgrades %lld); capture pipelines %d (%d stages cannot be captured); draws left out %lld, over the buffer %lld, frames kept for a ring wrap %lld\n",
               (long long)H.runs, (long long)F.frame + 1, H.main.n, H.main.verts / 3, H.st.valid ? H.st.verts / 3 : 0u, H.st.valid ? H.st.n : 0, H.b_cnt[0] + H.b_cnt[1], (long long)H.st.hits, (long long)H.st.misses, (long long)H.st.upgrades, H.pipes, H.bad, (long long)H.left_out, (long long)H.over, (long long)H.stale);
        H.left_out = H.over = 0;
    }
}
static void rt_shutdown(void) {                    /* the GPU is idle (its images went with g_vtex_all) */
    if (H.ok != 1) return;
    for (int i = 0; i < 4096; i++) if (g_rtp[i].p) vkDestroyPipeline(V.device, g_rtp[i].p, NULL);
    memset(g_rtp, 0, sizeof g_rtp);
    if (H.tlas) rt_DestroyAs(V.device, H.tlas, NULL);
    if (H.geo.as) rt_DestroyAs(V.device, H.geo.as, NULL);
    for (int i = 0; i < 2; i++) { if (H.bvis[i].as) rt_DestroyAs(V.device, H.bvis[i].as, NULL); rt_buf_free(&H.bvis[i].as_buf); }
    if (H.bback.as) rt_DestroyAs(V.device, H.bback.as, NULL); rt_buf_free(&H.bback.as_buf);
    for (int i = 0; i < 2; i++) { if (H.st.bvis[i].as) rt_DestroyAs(V.device, H.st.bvis[i].as, NULL); rt_buf_free(&H.st.bvis[i].as_buf); }
    if (H.st.bback.as) rt_DestroyAs(V.device, H.st.bback.as, NULL); rt_buf_free(&H.st.bback.as_buf);
    for (int i = 0; i < 64; i++) { if (g_rtl[i].geo.as) rt_DestroyAs(V.device, g_rtl[i].geo.as, NULL); rt_buf_free(&g_rtl[i].geo.vb); rt_buf_free(&g_rtl[i].geo.as_buf); }
    memset(g_rtl, 0, sizeof g_rtl);
    rt_buf_free(&H.geo.vb); rt_buf_free(&H.geo.as_buf); rt_buf_free(&H.pos_vis); rt_buf_free(&H.pos_back); rt_buf_free(&H.st.pos_vis); rt_buf_free(&H.st.pos_back); rt_buf_free(&H.em_buf); rt_buf_free(&H.tlas_buf); rt_buf_free(&H.scratch); rt_buf_free(&H.inst);
    for (int p = 0; p < RT_PIPES; p++) vkDestroyPipeline(V.device, H.pipe[p], NULL);
    vkDestroyPipelineLayout(V.device, H.pl, NULL); vkDestroyPipelineLayout(V.device, H.cap_pl, NULL); vkDestroyPipelineLayout(V.device, H.split_pl, NULL);
    vkDestroyDescriptorSetLayout(V.device, H.dl, NULL); vkDestroyDescriptorSetLayout(V.device, H.cap_dl, NULL); vkDestroyDescriptorSetLayout(V.device, H.split_dl, NULL);
    vkDestroySampler(V.device, H.smp, NULL); vkDestroySampler(V.device, H.lin, NULL); vkDestroySampler(V.device, H.rep, NULL);
    vkDestroyDescriptorPool(V.device, H.mpool, NULL); vkDestroyDescriptorSetLayout(V.device, H.mdl, NULL);
    free(H.main.d); free(H.cast.d); free(H.cap_off); free(H.cap_ord);
    memset(&H, 0, sizeof H);
}
