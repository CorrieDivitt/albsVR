/* NATIVE2 (2026-12-22), a prototype: next-door land drawn by our own renderer from a record, outside the game's command lists and tables.
   Part of pica_vk.c (included there: it uses its statics). The game-thread side is albw/native_nb_game.inc. Design: research/evidence/NATIVE1.
   No code taken from elsewhere.

   PWR_ALBW_NATIVE_NB=0 (default: nothing here runs) | 1 (replay) | check (the game draws as before; the record is built beside it and every input of each
   live land draw is compared with what the replay would have used).
   PWR_ALBW_NATIVE_AREA=<archive>|all (default all).  PWR_ALBW_NATIVE_REPEAT=<n> (speed test: each record drawn n times; copy k moved by
   k * PWR_ALBW_NATIVE_SHIFT=x,y,z, default 0,0.02,0).  PWR_ALBW_NATIVE_SEQ=<n>: the draw order of n lists, a line each.

   Record: per land draw, what pica_vk_draw_ made of it (vertex and fragment uniforms, pipeline, state, viewport), with our own copies of its vertex and
   index bytes, textures, shader program and light/fog tables. Per frame only: the camera rows c3-5, c86-89, c90-92 (taken from a draw of the game's in the
   same list: that eye's) and the light directions (kept in world space, turned by that view). Not handled: anything else that changes (weather, fog, time
   of day, material animation), culling (all of a recorded area is drawn). Crossings: a mesh the game draws itself in a list is left out of ours in that list.

   Long sessions: every distinct shader program and light/fog table set is kept once, for the whole session (never moved or freed, so frames in flight can read
   them). Room for 64 programs and 1024 table sets (about 27 MB of our 128 MB); PWR_ALBW_NATIVE_BIG_STORE=0: the old 8 and 256. */
extern int albw_nn_slot(uint32_t va, int *slot, uint32_t *stamp, uint32_t *lo, uint32_t *hi, int *parts, char *name, size_t n);
extern int albw_nn_hide(int slot, uint32_t stamp);
extern int albw_nn_live(int slot, uint32_t stamp);
extern int albw_nn_held(int slot, uint32_t stamp);
extern int albw_nn_guarded(int slot);
extern int albw_nn_counts(int slot, int *out, int max);
extern uint32_t albw_nn_relight(int slot); extern void albw_nn_relit(int slot, uint32_t stamp, int left);   /* LIGHT3 */
extern uint32_t pica_nb_va(void);
extern uint32_t g_dd_listn;   /* pica.c: the command list in hand */
extern int pica_vr_draw_eye(void), pica_overlay_replaying(void);
extern int g_fi_replaying;
extern unsigned albw_neighbour_frame(void);

#define NN_SETS 64
#define NN_BLK 4
#define NN_STEP 256
typedef struct { uint32_t addr, w, h, fmt, levels, size; uint64_t hash; } NnTexSrc;
typedef struct {
    uint32_t key[4];                 /* vertex buffer, index buffer, count, which of the list's draws of these */
    PKey k; VkPipeline p;
    uint8_t vsu[VS_UBO_SIZE], fsu[UBO_SIZE];
    uint32_t lights; float ldir[8][3], sdir[8][3];   /* enabled lights (bits); their direction in world space */
    int tex_on; NnTexSrc tex[3]; VkImageView view[3]; VkSampler samp[3];
    VkViewport vp; VkRect2D sc; float bc[4]; DsState ds; uint8_t blended; uint32_t rows[3];   /* rows: c0..c95 the program reads */
    uint32_t cw, ch, nidx, nvlist, asize, fsu_u;
    VkDeviceSize voff, ioff, poff, loff; uint64_t phash, lhash;
    NbLd ld[12]; uint8_t *vshadow; uint32_t *ishadow;
    uint32_t lmask;                  /* the light tables (and fog table) the draw has enabled: what lhash covers */
    int own;                         /* its draw uploaded light tables of its own (else: what an earlier draw left) */
    uint32_t seen;                   /* the last list the game drew this mesh itself: ours is left out of that list */
    uint32_t tree_vb;                /* TREEFILL: a tree mesh's vertex start, else 0 */
    int bad;                         /* GLITCH3: refused by the guard: never drawn */
    int relit;                       /* LIGHT3: its colours were taken again in this round */
} NnRec;
/* why a land draw the game submitted has no record (the area is not taken over while any has none) */
enum { NN_OK, NN_PIPE, NN_TEX, NN_POS, NN_TABLES, NN_ROOM, NN_CAMERA, NN_SHADER, NN_FORM, NN_BAD, NN_WHYS };
static const char *const nn_why_name[NN_WHYS] = { "", "pipeline not ready", "texture not copied", "positional light", "too many programs or tables", "no room in our buffer",
    "no camera yet in the list", "interpreter shader", "vertex or index form", "refused by the guard" };
#define NN_PEND 64
typedef struct { int slot, parts, frozen, quiet, n, cap; uint32_t stamp; NnRec *r; char name[40];
    struct { uint32_t key[4], nidx; int why; } pend[NN_PEND]; int npend, pover; int relight, relists; uint32_t later; } NnSet;   /* later: the last list that left some of its draws for the next (CROSSCOST) */

static int nn_mode_v = -1, nn_repeat = 1, nn_seq_left;
static float nn_shift[3] = { 0.f, 0.02f, 0.f };
static NnSet nn_set[NN_SETS]; static int nn_nset;
static unsigned nn_gen = 1;          /* bumped whenever the records change: the blocks' fixed part is written again */
static const int nn_cam[10] = { 3, 4, 5, 86, 87, 88, 89, 90, 91, 92 };

static struct {                      /* the list in hand */
    uint32_t list; int donor, stencil_seen, did_a, did_b, block_ok, lands;
    float cam[10][4]; Surf *c, *d; int eye;
    char seq[1024]; int seqn; char last; int run;
} nl;
static uint32_t nn_entry[16]; static int nn_nentry;   /* the vertex shader entries of the recorded draws */
static int nn_own;                                    /* the draw in hand: light tables written since the draw before it */
/* record arrays let go: kept until the next list (the list in hand's uniforms were planned from them) */
static void *nn_old[256]; static int nn_nold;
static void nn_retire(void *p) { if (p && nn_nold < 256) nn_old[nn_nold++] = p; }

/* the programs and light/fog table sets in the store (by content; see the head) */
#define NN_PROGS 64
#define NN_LUTS 1024
static int nn_max_prog = NN_PROGS, nn_max_lut = NN_LUTS, nn_nprog, nn_nlut;

/* statistics */
static struct {
    unsigned long long cmp, bad, unread_rows, unread_words, nodonor, norec, eyes[2], refused, lists;
    unsigned long long bad_cam, bad_row, bad_vsx, bad_fsu, bad_light, bad_tex, bad_geo, bad_state, bad_pipe, bad_prog, bad_lut;
    double light_max;
    uint32_t read_rows[3], chg_rows[3], chg_fsu[UBO_SIZE / 4 / 32 + 1], chg_vsx;
    unsigned long long still, rdraws, rframes, insert_ns, replay_ns, replayed;
    unsigned long long inherited, left_to_game, fail[NN_WHYS];
} nst;

static int nn_mode(void) {
    if (nn_mode_v >= 0) return nn_mode_v;
    const char *e = getenv("PWR_ALBW_NATIVE_NB");
    nn_mode_v = !e || !*e || !strcmp(e, "0") ? 0 : !strcmp(e, "check") ? 2 : 1;
    if ((e = getenv("PWR_ALBW_NATIVE_SEQ"))) nn_seq_left = atoi(e);
    if ((e = getenv("PWR_ALBW_NATIVE_BIG_STORE")) && !strcmp(e, "0")) { nn_max_prog = 8; nn_max_lut = 256; }
    if (nn_mode_v) {
        if ((e = getenv("PWR_ALBW_NATIVE_REPEAT"))) nn_repeat = atoi(e) < 1 ? 1 : atoi(e) > 64 ? 64 : atoi(e);
        if ((e = getenv("PWR_ALBW_NATIVE_SHIFT"))) sscanf(e, "%f,%f,%f", &nn_shift[0], &nn_shift[1], &nn_shift[2]);
        fprintf(stderr, "pica_vk: native: PWR_ALBW_NATIVE_NB=%s, repeat %d, shift %g %g %g a copy, store for %d programs and %d light-table sets\n", nn_mode_v == 2 ? "check" : "1", nn_repeat, nn_shift[0], nn_shift[1], nn_shift[2], nn_max_prog, nn_max_lut);
    }
    return nn_mode_v;
}

/* ---- our own memory: host-visible, the GPU's own where the CPU can write it ---- */
typedef struct { VkBuffer buf; VkDeviceMemory mem; uint8_t *ptr; VkDeviceSize size, used; } NnBuf;
static int nn_buf_make(NnBuf *b, VkDeviceSize size, VkBufferUsageFlags usage) {
    memset(b, 0, sizeof *b);
    VkBufferCreateInfo bi = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = size, .usage = usage };
    if (vkCreateBuffer(dev, &bi, NULL, &b->buf)) return -1;
    VkMemoryRequirements mr; vkGetBufferMemoryRequirements(dev, b->buf, &mr);
    const VkMemoryPropertyFlags hv = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT, hc = VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, dl = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    VkMemoryAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size };
    VkResult r = VK_ERROR_OUT_OF_DEVICE_MEMORY;
    uint32_t t = mem_type(mr.memoryTypeBits, dl | hv | hc);
    if (t != UINT32_MAX) { ai.memoryTypeIndex = t; r = vkAllocateMemory(dev, &ai, NULL, &b->mem); }
    if (r != VK_SUCCESS) { t = mem_type(mr.memoryTypeBits, hv | hc); if (t != UINT32_MAX) { ai.memoryTypeIndex = t; r = vkAllocateMemory(dev, &ai, NULL, &b->mem); } }
    if (r != VK_SUCCESS || vkBindBufferMemory(dev, b->buf, b->mem, 0) || vkMapMemory(dev, b->mem, 0, size, 0, (void **)&b->ptr)) {
        if (r == VK_SUCCESS) vkFreeMemory(dev, b->mem, NULL);
        vkDestroyBuffer(dev, b->buf, NULL); memset(b, 0, sizeof *b); return -1;
    }
    b->size = size; return 0;
}
static NnBuf nn_fix;                 /* geometry, programs, tables of the records (never freed: a prototype) */
static VkDeviceSize nn_put(const void *data, VkDeviceSize n) {
    if (!nn_fix.buf && nn_buf_make(&nn_fix, 128u << 20, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT)) return UINT64_MAX;
    /* the same bytes are kept once (by their content, never their address): an area loaded again adds nothing */
    static struct { uint64_t h; VkDeviceSize n, at; } kept[16384]; static int nkept;
    const uint64_t h = data ? hash_bytes(data, (uint32_t)n) : 0;
    if (data) for (int i = 0; i < nkept; i++) if (kept[i].h == h && kept[i].n == n) return kept[i].at;
    const VkDeviceSize at = (nn_fix.used + 255) & ~(VkDeviceSize)255;
    if (at + n > nn_fix.size) return UINT64_MAX;
    if (data) memcpy(nn_fix.ptr + at, data, (size_t)n);
    if (data && nkept < 16384) { kept[nkept].h = h; kept[nkept].n = n; kept[nkept].at = at; nkept++; }
    nn_fix.used = at + n; return at;
}

/* our own copy of a texture (all its levels), from the game's memory */
static struct { NnTexSrc s; Img im; } nn_tex[1024]; static int nn_ntex;
static VkImageView nn_tex_own(const NnTexSrc *s) {
    for (int i = 0; i < nn_ntex; i++) {   /* by content: the address is left out */
        const NnTexSrc *t = &nn_tex[i].s;
        if (t->w == s->w && t->h == s->h && t->fmt == s->fmt && t->levels == s->levels && t->size == s->size && t->hash == s->hash) return nn_tex[i].im.view;
    }
    if (nn_ntex == 1024) return VK_NULL_HANDLE;
    VkDeviceSize total = 0;
    for (uint32_t l = 0; l < s->levels; l++) total += (VkDeviceSize)(s->w >> l) * (s->h >> l) * 4;
    VkDeviceSize off = ring_alloc(&upbuf, total, 16);
    if (off == UINT64_MAX) return VK_NULL_HANDLE;
    Img im;
    if (img_create_mip(&im, s->w, s->h, s->levels, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, VK_IMAGE_ASPECT_COLOR_BIT)) return VK_NULL_HANDLE;
    to_general(cb_up, im.img, VK_IMAGE_ASPECT_COLOR_BIT);
    uint32_t maddr = s->addr;
    uint32_t *dec = malloc((size_t)s->w * s->h * 4);
    for (uint32_t l = 0; l < s->levels; l++) {
        const uint32_t lw = s->w >> l, lh = s->h >> l;
        pica_decode_level(maddr, (int)s->fmt, lw, lh, dec);
        memcpy(upbuf.ptr + off, dec, (size_t)lw * lh * 4);
        VkBufferImageCopy cp = { .bufferOffset = off, .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, l, 0, 1 }, .imageExtent = { lw, lh, 1 } };
        vkCmdCopyBufferToImage(cb_up, upbuf.buf, im.img, VK_IMAGE_LAYOUT_GENERAL, 1, &cp);
        off += (VkDeviceSize)lw * lh * 4; maddr += lw * lh * (uint32_t)pica_tex_bpp[s->fmt] / 8;
    }
    free(dec);
    nn_tex[nn_ntex].s = *s; nn_tex[nn_ntex].im = im;
    return nn_tex[nn_ntex++].im.view;
}
/* unit u's texture as the registers have it (the same reading as tex_get_) */
static void nn_tex_src(int u, NnTexSrc *s) {
    static const int dimr[3] = { 0x082, 0x092, 0x09A }, addrr[3] = { 0x085, 0x095, 0x09D }, fmtr[3] = { 0x08E, 0x096, 0x09E }, lodr[3] = { 0x084, 0x094, 0x09C };
    memset(s, 0, sizeof *s);
    s->w = (R(dimr[u]) >> 16) & 0x7ff; s->h = R(dimr[u]) & 0x7ff; s->addr = pa_to_va(R(addrr[u]) << 3); s->fmt = R(fmtr[u]) & 15;
    int levels = (int)(R(lodr[u]) >> 16 & 15) + 1;
    while (levels > 1 && ((s->w >> (levels - 1)) < 8 || (s->h >> (levels - 1)) < 8)) levels--;
    s->levels = (uint32_t)levels;
    if (!s->w || !s->h || !s->addr || s->fmt > 13) { memset(s, 0, sizeof *s); return; }
    for (int l = 0; l < levels; l++) s->size += (s->w >> l) * (s->h >> l) * (uint32_t)pica_tex_bpp[s->fmt] / 8;
    s->hash = hash_mem(s->addr, s->size);
}

/* which float uniforms the program reads for a draw's vertices: run on the CPU (pica_sw.c) */
extern void pica_nn_rows_read(const uint32_t *vi, uint32_t n, uint32_t rows[3]);
#define NN_READS(m, i) ((m)[(i) >> 5] >> ((i) & 31) & 1)

/* PICA float16 (1.5.10, bias 15), rounded */
static uint32_t nn_f16(float f) {
    uint32_t b; memcpy(&b, &f, 4);
    const uint32_t sign = b >> 31;
    b = (b & 0x7fffffffu) + 0x1000u;
    const int e = (int)(b >> 23) - 112;
    if (e <= 0) return sign << 15;
    if (e >= 31) return sign << 15 | 30u << 10 | 0x3ff;
    return sign << 15 | (uint32_t)e << 10 | ((b >> 13) & 0x3ff);
}
static float nn_s11(uint32_t v) { int s = (int)(v & 0x1fff); if (s & 0x1000) s -= 0x2000; return (float)s / 2047.f; }
/* to world space: the view's turn (c3-5) undone */
static void nn_to_world(const float (*cam)[4], const float v[3], float w[3]) { for (int i = 0; i < 3; i++) w[i] = cam[0][i] * v[0] + cam[1][i] * v[1] + cam[2][i] * v[2]; }
static void nn_to_view(const float (*cam)[4], const float w[3], float v[3]) { for (int i = 0; i < 3; i++) v[i] = cam[i][0] * w[0] + cam[i][1] * w[1] + cam[i][2] * w[2]; }
/* the light directions of this view written into a copy of a record's fragment uniforms: the raw registers and what was decoded of them */
static void nn_light_patch(uint8_t *fsu, const NnRec *r, const float (*cam)[4]) {
    float *lf = (float *)(fsu + 104 * 16); uint32_t *reg = (uint32_t *)fsu;   /* reg[i]: register 0x040 + i */
    for (int l = 0; l < 8; l++) {
        if (!(r->lights >> l & 1)) continue;
        const int b = 0x140 + 0x10 * l - 0x040;
        float v[3];
        nn_to_view(cam, r->ldir[l], v);
        reg[b + 4] = nn_f16(v[0]) | nn_f16(v[1]) << 16; reg[b + 5] = (reg[b + 5] & 0xffff0000u) | nn_f16(v[2]);
        for (int i = 0; i < 3; i++) lf[4 * l + i] = pica_f16(i == 0 ? reg[b + 4] : i == 1 ? reg[b + 4] >> 16 : reg[b + 5]);
        if (r->sdir[l][0] != 0.f || r->sdir[l][1] != 0.f || r->sdir[l][2] != 0.f) {
            nn_to_view(cam, r->sdir[l], v);
            const uint32_t x = (uint32_t)(int)lroundf(v[0] * 2047.f) & 0x1fff, y = (uint32_t)(int)lroundf(v[1] * 2047.f) & 0x1fff, z = (uint32_t)(int)lroundf(v[2] * 2047.f) & 0x1fff;
            reg[b + 6] = x | y << 16; reg[b + 7] = z;
            lf[32 + 4 * l + 0] = nn_s11(x); lf[32 + 4 * l + 1] = nn_s11(y); lf[32 + 4 * l + 2] = nn_s11(z);
        }
    }
    pica_light_test_apply(fsu);   /* LIGHTTEST: this frame's mode and view direction, not the record's */
}
/* the light tables the draw in hand has enabled (bit t: light_lut[t]; pica_int.h pica_sc_light's rules), and bit 24: fog on */
static uint32_t nn_lut_mask(void) {
    static const uint8_t ok[9] = { 0x41, 0x48, 0x43, 0x0b, 0x73, 0x79, 0x4b, 0x4b, 0x7b };
    static const uint8_t dis_bit[7] = { 16, 17, 18, 19, 22, 21, 20 };
    uint32_t m = (R(0x0E0) & 7) == 5 ? 1u << 24 : 0;
    if (!(R(0x08F) & 1) || (R(0x1C6) & 1)) return m;
    const uint32_t cfg = R(0x1C3) >> 4 & 15, c1 = R(0x1C4); const int n = (int)(R(0x1C2) & 7) + 1;
    for (int s = 0; s < 7; s++) if (s != 2 && cfg < 9 && (ok[cfg] >> s & 1) && !(c1 >> dis_bit[s] & 1)) m |= 1u << s;
    for (int i = 0; i < n; i++) {
        const uint32_t id = R(0x1D9) >> (4 * i) & 7;
        if (!(c1 >> (8 + id) & 1)) m |= 1u << (8 + id);
        if (!(c1 >> (24 + id) & 1)) m |= 1u << (16 + id);
    }
    return m;
}
static uint64_t nn_lut_hash(uint32_t mask) {
    uint64_t h = mask;
    for (int t = 0; t < 24; t++) if (mask >> t & 1) h = h * 0x100000001B3ull ^ hash_bytes((const uint8_t *)light_lut[t], sizeof light_lut[t]);
    if (mask >> 24 & 1) h = h * 0x100000001B3ull ^ hash_bytes((const uint8_t *)fog_lut, sizeof fog_lut);
    return h;
}
static uint64_t nn_prog_hash(void) {
    static unsigned ver = ~0u; static uint64_t h;
    if (ver != pica_vs_version) { ver = pica_vs_version; h = hash_bytes((const uint8_t *)pica_vs_prog, sizeof pica_vs_prog); }
    return h;
}

static void nn_key(uint32_t key[3]) {
    const uint32_t b200 = (R(0x200) & 0x1fffffffu) << 3;
    key[0] = pa_to_va(b200 + R(0x203)); key[1] = pa_to_va(b200 + (R(0x227) & 0x0fffffffu)); key[2] = R(0x228);
}
/* the set of the slot holding va's land, made when first seen; NULL when va is not a selected area's land */
static NnSet *nn_set_of(uint32_t va) {
    int slot, parts; uint32_t stamp, lo, hi; char name[40];
    if (!va || !albw_nn_slot(va, &slot, &stamp, &lo, &hi, &parts, name, sizeof name)) return NULL;
    NnSet *s = NULL;
    for (int i = 0; i < nn_nset; i++) if (nn_set[i].slot == slot) { s = &nn_set[i]; break; }
    if (!s) { if (nn_nset == NN_SETS) { static int told; if (!told++) fprintf(stderr, "pica_vk: native: more than %d slots: the rest is left to the game\n", NN_SETS); return NULL; } s = &nn_set[nn_nset++]; memset(s, 0, sizeof *s); s->slot = slot; }
    if (s->stamp != stamp) {   /* another copy in the slot: its record starts over */
        for (int i = 0; i < s->n; i++) { free(s->r[i].vshadow); free(s->r[i].ishadow); }
        nn_retire(s->r); s->r = NULL; s->cap = 0; s->npend = s->pover = 0;
        s->stamp = stamp; s->n = 0; s->frozen = 0; s->quiet = 0; s->parts = parts; snprintf(s->name, sizeof s->name, "%s", name); nn_gen++;
    }
    return s;
}
/* in-list occurrence numbers: the same mesh drawn twice in a list is two records */
static struct { uint32_t k[3], n; } nn_occ[4096]; static int nn_nocc;
static uint32_t nn_occurrence(const uint32_t k[3]) {
    for (int i = nn_nocc - 1; i >= 0; i--) if (!memcmp(nn_occ[i].k, k, 12)) return ++nn_occ[i].n;
    if (nn_nocc < 4096) { memcpy(nn_occ[nn_nocc].k, k, 12); nn_occ[nn_nocc].n = 0; nn_nocc++; }
    return 0;
}

static void nn_report(void) {
    static double last;
    const double now = now_ms();
    if (now - last < 2000.0) return;
    last = now;
    int rec = 0, frozen = 0, parts = 0;
    for (int i = 0; i < nn_nset; i++) { rec += nn_set[i].n; frozen += nn_set[i].frozen; parts += nn_set[i].parts; }
    fprintf(stderr, "pica_vk: native: %d areas seen, %d whole, %d records of %d indices, %d textures, %.1f MB of our own; lists %llu, refused draws %llu\n",
            nn_nset, frozen, rec, parts, nn_ntex, (double)nn_fix.used / 1048576.0, nst.lists, nst.refused);
    fprintf(stderr, "pica_vk: native: store: %.2f of 128 MB, %d of %d shader programs, %d of %d light-table sets, %d of 1024 textures\n", (double)nn_fix.used / 1048576.0, nn_nprog, nn_max_prog, nn_nlut, nn_max_lut, nn_ntex);
    {   unsigned long long f = 0; char b[512]; int o = 0; b[0] = 0;
        for (int i = 1; i < NN_WHYS; i++) if (nst.fail[i]) { f += nst.fail[i]; o += snprintf(b + o, sizeof b - (size_t)o, " [%s %llu]", nn_why_name[i], nst.fail[i]); }
        if (f) fprintf(stderr, "pica_vk: native: record failures since the start (draws; tried again each list):%s\n", b); }
    for (int i = 0; i < nn_nset; i++) { const NnSet *s = &nn_set[i];
        if (s->frozen || !albw_nn_live(s->slot, s->stamp)) continue;
        int drawn = 0; for (int j = 0; j < s->n; j++) drawn += (int)s->r[j].nidx;
        fprintf(stderr, "pica_vk: native: not yet ours: %s (slot %d): %d records, %d of %d indices, %d without a record, %d lists unchanged\n", s->name, s->slot, s->n, drawn, s->parts, s->npend, s->quiet); }
    if (nn_mode_v == 2) {
        fprintf(stderr, "pica_vk: native check: %llu draws compared (left %llu, right %llu), %llu with a mismatch [camera rows %llu, other rows %llu, rest of vertex uniforms %llu, fragment %llu, light %llu, texture %llu, geometry %llu, state %llu, pipeline %llu, program %llu, tables %llu]; light direction most %.5f; no donor %llu, no record %llu; differing but not read: %llu rows, %llu words\n",
                nst.cmp, nst.eyes[0], nst.eyes[1], nst.bad, nst.bad_cam, nst.bad_row, nst.bad_vsx, nst.bad_fsu, nst.bad_light, nst.bad_tex, nst.bad_geo, nst.bad_state, nst.bad_pipe, nst.bad_prog, nst.bad_lut,
                nst.light_max, nst.nodonor, nst.norec, nst.unread_rows, nst.unread_words);
        char b[2048]; int o = 0;
        for (int i = 0; i < 96 && o < 800; i++) if (nst.chg_rows[i >> 5] >> (i & 31) & 1) o += snprintf(b + o, sizeof b - (size_t)o, " c%d", i);
        o += snprintf(b + o, sizeof b - (size_t)o, "; fragment words:");
        for (int i = 0; i < UBO_SIZE / 4 && o < 1900; i++) if (nst.chg_fsu[i >> 5] >> (i & 31) & 1) {
            if (i < 416) o += snprintf(b + o, sizeof b - (size_t)o, " reg%03x", 0x040 + i); else o += snprintf(b + o, sizeof b - (size_t)o, " lf%d", i - 416);
        }
        fprintf(stderr, "pica_vk: native check: %llu draws with other light tables than the record's because the game's draw uploaded none of its own (not counted as mismatches)\n", nst.inherited);
        fprintf(stderr, "pica_vk: native check: inputs that changed from the record: rows%s%s\n", b, nst.chg_vsx ? "; rest of the vertex uniforms" : "");
        o = 0; for (int i = 0; i < 96 && o < 1900; i++) if (nst.read_rows[i >> 5] >> (i & 31) & 1) o += snprintf(b + o, sizeof b - (size_t)o, " c%d", i);
        fprintf(stderr, "pica_vk: native check: rows read by the recorded draws:%s\n", b);
    } else if (nst.replayed)
        fprintf(stderr, "pica_vk: native replay: %llu draws in %llu lists (%.0f a list); %.3f us a draw on this thread (set up and record %.3f, into the command buffer %.3f); the game still drew %llu of this land (ours left out of those lists)\n",
                nst.replayed, nst.rframes, (double)nst.replayed / (double)(nst.rframes ? nst.rframes : 1), (double)(nst.insert_ns + nst.replay_ns) / 1e3 / (double)nst.replayed,
                (double)nst.insert_ns / 1e3 / (double)nst.replayed, (double)nst.replay_ns / 1e3 / (double)nst.replayed, nst.still);
    nst.still = 0; nst.rdraws = 0; nst.replayed = nst.rframes = nst.insert_ns = nst.replay_ns = 0;
}

/* ---- the list in hand ---- */
static void nn_seq_flush(void) {
    if (!nl.run) return;
    if (nl.seqn < (int)sizeof nl.seq - 16) nl.seqn += snprintf(nl.seq + nl.seqn, sizeof nl.seq - (size_t)nl.seqn, " %c%d", nl.last, nl.run);
    nl.run = 0;
}
static void nn_seq(char c) {
    if (nn_seq_left <= 0) return;
    if (c != nl.last) { nn_seq_flush(); nl.last = c; }
    nl.run++;
}
/* the model's meshes (by index count) the record has none of */
static void nn_log_missing(const NnSet *s) {
    int c[128]; const int n = albw_nn_counts(s->slot, c, 128);
    char used[1024] = { 0 }; char b[1024]; int o = 0, miss = 0; b[0] = 0;
    for (int i = 0; i < n; i++) {
        int j = 0; while (j < s->n && j < 1024 && (used[j] || (int)s->r[j].nidx != c[i])) j++;
        if (j < s->n && j < 1024) { used[j] = 1; continue; }
        miss++; if (o < 900) o += snprintf(b + o, sizeof b - (size_t)o, " %d", c[i]);
    }
    if (miss) fprintf(stderr, "pica_vk: native: %s (slot %d): %d of the model's %d meshes were never submitted by the game (index counts:%s)\n", s->name, s->slot, miss, n, b);
}
static int nn_interp_on(void);   /* FLASHFIX, below */
/* CROSSCOST (2026-12-24): PWR_ALBW_REC_SPREAD (default on; 0 = off). The copy of the area just left is recorded at every crossing, all in one list (25 to 35 ms of it):
   which uniforms a mesh's program reads was found by running it over all its vertices on this thread. Kept by content now; and while no more than two copies are being
   recorded, a list records for NN_REC_MS at most and leaves the rest to the next (not drawn till then: the game still draws its own of the area just left). PWR_ALBW_REC_COST=1: a line for each list over 2 ms. */
#define NN_REC_MS 3.0
static struct { uint64_t ns, rows, tex, put; int n, left, open; } nn_cost;
static int nn_spread(void) {
    static int v = -1;
    if (v < 0) { const char *e = getenv("PWR_ALBW_REC_SPREAD"); v = !(e && *e == '0'); fprintf(stderr, "pica_vk: native: a crossing's records are spread over lists: %s (PWR_ALBW_REC_SPREAD=0: off)\n", v ? "ON" : "off"); }
    return v;
}
static void nn_cost_list(void) {
    static int log = -1; if (log < 0) { const char *e = getenv("PWR_ALBW_REC_COST"); log = e && *e == '1'; }
    if (log && nn_cost.ns > 2000000) fprintf(stderr, "pica_vk: native: record cost: list %u, frame %u: %d records in %.1f ms (rows read %.1f, textures %.1f, store %.1f), %d left for later, %d copies open\n",
        nl.list, albw_neighbour_frame(), nn_cost.n, nn_cost.ns / 1e6, nn_cost.rows / 1e6, nn_cost.tex / 1e6, nn_cost.put / 1e6, nn_cost.left, nn_cost.open);
    memset(&nn_cost, 0, sizeof nn_cost);
    for (int i = 0; i < nn_nset; i++) nn_cost.open += !nn_set[i].frozen && albw_nn_held(nn_set[i].slot, nn_set[i].stamp);
}
static void nn_relight_list(void);   /* LIGHT3, below */
static void nn_list_start(void) {
    if (nl.list == g_dd_listn) return;
    const uint32_t before = nl.list;   /* CROSSCOST */
    nn_cost_list();
    nl.list = g_dd_listn;
    nn_interp_on();   /* (its log line, once) */
    while (nn_nold) free(nn_old[--nn_nold]);
    if (nn_seq_left > 0 && nl.lands) { nn_seq_flush(); nn_seq_left--; fprintf(stderr, "pica_vk: native seq: eye %d:%s\n", nl.eye, nl.seq); }
    for (int i = 0; i < nn_nset; i++) {
        NnSet *s = &nn_set[i];
        if (s->frozen || !s->n || !nl.lands) continue;
        if (s->later && s->later == before) { s->quiet = 0; continue; }   /* CROSSCOST */
        int drawn = 0; for (int j = 0; j < s->n; j++) drawn += (int)s->r[j].nidx;
        if (albw_nn_guarded(s->slot)) { s->quiet = 0; continue; }   /* (the scene guard holds some of it back: not submitted, not missing) */
        ++s->quiet;
        if (s->npend || s->pover) {
            if (s->quiet == 600) fprintf(stderr, "pica_vk: native: %s (slot %d): NOT taken over: %d submitted draws without a record (first: %u indices, %s)\n", s->name, s->slot, s->npend, s->pend[0].nidx, nn_why_name[s->pend[0].why]);
            continue;
        }
        if (drawn >= s->parts || s->quiet >= 120) {
            s->frozen = 1; nn_gen++;
            int b = 0; for (int j = 0; j < s->n; j++) b += s->r[j].blended;
            fprintf(stderr, "pica_vk: native: %s (slot %d): record whole: %d draws (%d blended), %d of %d indices%s\n", s->name, s->slot, s->n, b, drawn, s->parts, drawn < s->parts ? " (SOME NEVER DRAWN)" : "");
            if (drawn < s->parts) nn_log_missing(s);
            if (nn_mode_v == 1) albw_nn_hide(s->slot, s->stamp);
        }
    }
    nl.donor = nl.stencil_seen = nl.did_a = nl.did_b = nl.block_ok = nl.lands = 0; nl.seqn = 0; nl.run = 0; nl.last = 0; nl.seq[0] = 0;
    nn_nocc = 0;
    nn_relight_list();
    nst.lists++;
    nn_report();
}

/* ---- record and compare: a land draw, as pica_vk_draw_ made it ---- */
typedef struct {
    const PKey *k; VkPipeline p; const uint8_t *vsu, *fsu; const VkViewport *vp; const VkRect2D *sc; const float *bc; const DsState *ds;
    const NbLd *ld; uint32_t asize, nidx, nvlist; const uint32_t *slots, *fastmap, *vi; const VkDescriptorImageInfo *ii; int own;
} NnDraw;

static uint32_t nn_lights(void) {
    if (!(R(0x08F) & 1) || (R(0x1C6) & 1)) return 0;
    uint32_t m = 0; const int n = (int)(R(0x1C2) & 7) + 1;
    for (int i = 0; i < n; i++) m |= 1u << (R(0x1D9) >> (4 * i) & 7);
    return m;
}

/* GLITCH3 (2026-12-24): PWR_ALBW_LAND_GUARD (default on; 0 = off). A copy's mesh is looked at once, as it is recorded (land, or a template model of objects_nb.inc):
   its indices against its vertex bytes, every float attribute of the vertices used, every uniform row the program reads. A bad one is logged, its bytes saved
   (PWR_ALBW_GUARD_DIR, else PWR_TEST_SHOT_DIR, else the working folder), never drawn, and the game's side asked for the copy again (neighbours.cpp, three times at most).
   Met once in about 36 visits: huge triangles to the picture's middle (research/evidence/GLITCH1, GLITCH3). No code taken from elsewhere. */
extern int albw_nn_bad(int slot, uint32_t stamp);
static int nn_drop;                                   /* the game's draw in hand is a refused mesh's: not drawn either (pica_vk.c) */
static struct { unsigned long long n, bad, ns; } nn_gst;
static int nn_guard_on(void) {
    static int v = -1;
    if (v < 0) { const char *e = getenv("PWR_ALBW_LAND_GUARD"); v = !(e && *e == '0'); fprintf(stderr, "pica_vk: guard: recorded meshes are checked %s (PWR_ALBW_LAND_GUARD=0: off)\n", v ? "ON" : "off"); }
    return v;
}
#define NN_GUARD_POS 5000.f    /* no place in a course is this far out */
#define NN_GUARD_ANY 1e6f
/* 1: bad; what: a line about it; src: where in the game's memory the bad bytes came from (0: not from there) */
static int nn_guard_look(const NnRec *r, char *what, size_t wn, uint32_t *src) {
    const uint32_t *w = (const uint32_t *)(r->vsu + 96 * 16), *fa = (const uint32_t *)(r->vsu + 101 * 16);
    const uint64_t perm = (uint64_t)w[8] | (uint64_t)w[9] << 32;
    static uint32_t used[2048]; uint32_t top = 0;     /* (vertices of a draw: 16-bit indices) */
    *src = 0;
    if (!r->nidx) return 0;
    for (uint32_t i = 0; i < r->nidx; i++) if (r->ishadow[i] > top) top = r->ishadow[i];
    for (uint32_t a = 0; a < 12; a++) {
        const uint32_t t = fa[4 * a + 2];
        if (!(t & 0x100u)) continue;
        const uint32_t size = (t >> 4 & 7) * ((t & 3) == 3 ? 4 : (t & 3) == 2 ? 2 : 1);
        uint64_t end = r->asize;
        for (int l = 0; l < 12; l++) if (r->ld[l].used && fa[4 * a] >= r->ld[l].roff && fa[4 * a] < r->ld[l].roff + r->ld[l].len) end = r->ld[l].roff + r->ld[l].len;
        if (top > 65535 || (uint64_t)fa[4 * a] + (uint64_t)top * fa[4 * a + 1] + size > end) {
            uint32_t i = 0; while (r->ishadow[i] != top) i++;
            snprintf(what, wn, "index %u of %u is vertex %u: attribute %u ends before it", i, r->nidx, top, a);
            return 1;
        }
    }
    memset(used, 0, (top / 32 + 1) * 4);
    for (uint32_t i = 0; i < r->nidx; i++) used[r->ishadow[i] >> 5] |= 1u << (r->ishadow[i] & 31);
    for (uint32_t a = 0; a < 12; a++) {
        const uint32_t t = fa[4 * a + 2], cnt = t >> 4 & 7;
        if ((t & 0x103u) != 0x103u) continue;
        const int pos = (perm >> (4 * a) & 15) == 0;
        const float most = pos ? NN_GUARD_POS : NN_GUARD_ANY;
        uint32_t bad = 0, first = 0, all = 0, nought = 0; float f[4] = { 0, 0, 0, 0 };
        for (uint32_t v = 0; v <= top; v++) {
            if (!(used[v >> 5] >> (v & 31) & 1)) continue;
            float g[4] = { 0, 0, 0, 0 }; memcpy(g, r->vshadow + fa[4 * a] + (size_t)v * fa[4 * a + 1], cnt * 4 > 16 ? 16 : cnt * 4);
            all++; nought += pos && g[0] == 0.f && g[1] == 0.f && g[2] == 0.f;
            if (fabsf(g[0]) < most && fabsf(g[1]) < most && fabsf(g[2]) < most && fabsf(g[3]) < most) continue;   /* (false for NaN) */
            if (!bad++) { first = v; memcpy(f, g, 16); }
        }
        if (nought > 8 && nought > all / 10) { snprintf(what, wn, "positions: %u of %u vertices are 0 0 0", nought, all); return 1; }
        if (!bad) continue;
        for (int l = 0; l < 12; l++) if (r->ld[l].used && fa[4 * a] >= r->ld[l].roff && fa[4 * a] < r->ld[l].roff + r->ld[l].len) *src = r->ld[l].src + (fa[4 * a] - r->ld[l].roff) + first * fa[4 * a + 1];
        snprintf(what, wn, "%s (attribute %u): %u vertices of up to %u, the first %u: %g %g %g %g", pos ? "positions" : "vertex values", a, bad, top + 1, first, f[0], f[1], f[2], f[3]);
        return 1;
    }
    for (int c = 0; c < 96; c++) {
        if (!NN_READS(r->rows, c)) continue;
        float f[4]; memcpy(f, r->vsu + c * 16, 16);
        const float most = c >= 25 && c < 28 ? NN_GUARD_POS : NN_GUARD_ANY;
        const int ok = fabsf(f[0]) < most && fabsf(f[1]) < most && fabsf(f[2]) < most && fabsf(f[3]) < most;
        const int flat = c >= 25 && c < 28 && f[0] == 0.f && f[1] == 0.f && f[2] == 0.f;   /* (the model's own matrix) */
        if (ok && !flat) continue;
        snprintf(what, wn, "matrix row c%d: %g %g %g %g", c, f[0], f[1], f[2], f[3]);
        return 1;
    }
    return 0;
}
/* a text header, then the vertex uniforms, the vertex bytes and the indices as recorded, and the vertex bytes' source as it is now */
static void nn_guard_save(const NnRec *r, const char *name, int slot, int mesh, const char *what) {
    static int n; if (n >= 24) return;
    const char *d = getenv("PWR_ALBW_GUARD_DIR"); if (!d || !*d) d = getenv("PWR_TEST_SHOT_DIR"); if (!d || !*d) d = ".";
    char p[700]; snprintf(p, sizeof p, "%s/guard_%02d_%s_s%d_m%d.bin", d, n++, name, slot, mesh);
    FILE *f = fopen(p, "wb"); if (!f) { fprintf(stderr, "pica_vk: guard: %s could not be written\n", p); return; }
    fprintf(f, "%s slot %d mesh %d frame %u: %s\nuniforms %u, vertices %u, indices %u (4 bytes each), source now %u\n", name, slot, mesh, albw_neighbour_frame(), what, VS_UBO_SIZE, r->asize, r->nidx, r->asize);
    for (int l = 0; l < 12; l++) if (r->ld[l].used) fprintf(f, "loader %d from %08x, %u bytes at %u\n", l, r->ld[l].src, r->ld[l].len, r->ld[l].roff);
    fprintf(f, "DATA\n");
    fwrite(r->vsu, 1, VS_UBO_SIZE, f); fwrite(r->vshadow, 1, r->asize, f); fwrite(r->ishadow, 4, r->nidx, f);
    for (int l = 0; l < 12; l++) if (r->ld[l].used) fwrite(g_mem + r->ld[l].src, 1, r->ld[l].len, f);
    fclose(f);
}
/* 1: the mesh is not to be drawn */
static int nn_guard(const NnRec *r, const NnSet *s, int mesh) {
    if (!nn_guard_on()) return 0;
    const uint64_t t0 = prof_ns();
    char what[256]; uint32_t src;
    const int bad = nn_guard_look(r, what, sizeof what, &src);
    nn_gst.ns += prof_ns() - t0; nn_gst.n++; nn_gst.bad += (unsigned)bad;
    if (nn_gst.n % 1000 == 0) fprintf(stderr, "pica_vk: guard: %llu meshes checked, %llu bad, %.1f us each\n", nn_gst.n, nn_gst.bad, (double)nn_gst.ns / 1e3 / (double)nn_gst.n);
    if (!bad) return 0;
    int same = 1; for (int l = 0; l < 12; l++) if (r->ld[l].used && memcmp(r->vshadow + r->ld[l].roff, g_mem + r->ld[l].src, r->ld[l].len)) same = 0;
    static unsigned told;
    if (told++ < 200) fprintf(stderr, "pica_vk: guard: BAD MESH REFUSED: %s slot %d mesh %d (%u indices, key %08x %08x): %s; from %08x (the game's memory %s now), stamp %u, list %u, frame %u\n",
                              s->name, s->slot, mesh, r->nidx, r->key[0], r->key[1], what, src, same ? "holds the same" : "holds something else", s->stamp, nl.list, albw_neighbour_frame());
    nn_guard_save(r, s->name, s->slot, mesh, what);
    return 1;
}
static uint32_t nn_fill_tree_vb(int slot, const NbLd *ld);   /* TREEFILL */
/* the uniform rows the draw's program reads; by content (vertices, indices, program, all uniforms but the float rows, entry) once found */
static void nn_rows(NnRec *r, const NnDraw *d) {
    static struct { uint64_t h; uint32_t rows[3]; } kept[4096]; static int n, at;
    const uint64_t t0 = prof_ns(); uint64_t h = 0;
    if (nn_spread()) {
#define NN_MIX(v) (h = (h ^ (uint64_t)(v)) * 0x100000001B3ull + 0x9E3779B97F4A7C15ull)
        NN_MIX(nn_prog_hash()); NN_MIX(R(0x2BA) & 0xffff); NN_MIX(d->nvlist); NN_MIX(d->nidx);
        NN_MIX(hash_bytes(d->vsu + 96 * 16, VS_UBO_SIZE - 96 * 16)); NN_MIX(hash_bytes((const uint8_t *)r->ishadow, d->nidx * 4));
        for (int l = 0; l < 12; l++) if (d->ld[l].used) { NN_MIX(l); NN_MIX(d->ld[l].roff); NN_MIX(hash_bytes(r->vshadow + d->ld[l].roff, d->ld[l].len)); }
#undef NN_MIX
        for (int i = 0; i < n; i++) if (kept[i].h == h) { memcpy(r->rows, kept[i].rows, sizeof r->rows); nn_cost.rows += prof_ns() - t0; return; }
    }
    pica_nn_rows_read(d->vi, d->nvlist, r->rows);
    if (nn_spread()) { kept[at].h = h; memcpy(kept[at].rows, r->rows, sizeof r->rows); at = (at + 1) % 4096; if (n < 4096) n++; }
    nn_cost.rows += prof_ns() - t0;
}
static int nn_record_(NnRec *r, const NnSet *s, const uint32_t key[4], const NnDraw *d);
static int nn_record(NnRec *r, const NnSet *s, const uint32_t key[4], const NnDraw *d) {
    const uint64_t t0 = prof_ns(); const int v = nn_record_(r, s, key, d);
    nn_cost.ns += prof_ns() - t0; nn_cost.n++; return v;
}
static int nn_record_(NnRec *r, const NnSet *s, const uint32_t key[4], const NnDraw *d) {
    Pipe *e = pipe_get(d->k, 0, 0);
    if (!e || !atomic_load_explicit(&e->ready, memory_order_acquire) || e->p != d->p) return NN_PIPE;   /* (a generic pipeline for now: a later list) */
    memset(r, 0, sizeof *r);
    r->own = nn_own; r->seen = ~0u;
    memcpy(r->key, key, 16); r->k = *d->k; r->p = d->p;
    memcpy(r->vsu, d->vsu, VS_UBO_SIZE); memcpy(r->fsu, d->fsu, UBO_SIZE);
    r->lights = nn_lights();
    for (int l = 0; l < 8; l++) {
        if (!(r->lights >> l & 1)) continue;
        const uint32_t b = 0x140 + 0x10 * l;
        if (!(R(b + 9) & 1)) { static int told; if (!told++) fprintf(stderr, "pica_vk: native: NOT HANDLED: %s uses a positional light (%d): not recorded\n", s->name, l); return NN_POS; }
        const float v[3] = { pica_f16(R(b + 4)), pica_f16(R(b + 4) >> 16), pica_f16(R(b + 5)) };
        const float sp[3] = { nn_s11(R(b + 6)), nn_s11(R(b + 6) >> 16), nn_s11(R(b + 7)) };
        nn_to_world((const float (*)[4])nl.cam, v, r->ldir[l]); nn_to_world((const float (*)[4])nl.cam, sp, r->sdir[l]);
    }
    r->tex_on = (int)(R(0x080) & 7);
    for (int u = 0; u < 3; u++) {
        r->samp[u] = d->ii[u].sampler; r->view[u] = white.view;
        if (!(r->tex_on >> u & 1)) continue;
        const uint64_t tt = prof_ns();
        nn_tex_src(u, &r->tex[u]);
        if (!r->tex[u].w) continue;
        r->view[u] = nn_tex_own(&r->tex[u]);
        nn_cost.tex += prof_ns() - tt;
        if (!r->view[u]) return NN_TEX;   /* (no room in the upload ring: a later list) */
    }
    r->vp = *d->vp; r->sc = *d->sc; memcpy(r->bc, d->bc, 16); r->ds = *d->ds;
    {   const uint32_t bl = R(0x101);
        r->blended = (uint8_t)(d->k->blend_on && !((bl >> 16 & 15) == 1 && (bl >> 20 & 15) == 0)); }
    r->cw = cur_c->w; r->ch = cur_c->h; r->nidx = d->nidx; r->nvlist = d->nvlist; r->asize = d->asize;
    memcpy(r->ld, d->ld, sizeof r->ld);
    r->tree_vb = nn_fill_tree_vb(s->slot, d->ld);   /* TREEFILL */
    r->vshadow = malloc(d->asize); r->ishadow = malloc((size_t)d->nidx * 4);
    for (int l = 0; l < 12; l++) if (d->ld[l].used) memcpy(r->vshadow + d->ld[l].roff, g_mem + d->ld[l].src, d->ld[l].len);
    for (uint32_t i = 0; i < d->nidx; i++) r->ishadow[i] = d->fastmap[d->slots[i]];
    nn_rows(r, d);
    if (nn_guard(r, s, s->n)) {   /* GLITCH3 (a template model's: not recorded, asked for again) */
        r->bad = 1; r->tree_vb = 0;
        if (s->slot < 0) { free(r->vshadow); free(r->ishadow); nn_drop = 1; albw_nn_bad(-1, 0); return NN_BAD; }
    }
    const uint64_t tp = prof_ns();
    r->voff = nn_put(r->vshadow, d->asize); r->ioff = nn_put(r->ishadow, (VkDeviceSize)d->nidx * 4);
    nn_cost.put += prof_ns() - tp;
    r->phash = nn_prog_hash(); r->lmask = nn_lut_mask(); r->lhash = nn_lut_hash(r->lmask);
    {   static uint64_t ph[NN_PROGS]; static VkDeviceSize po[NN_PROGS]; int i = 0; while (i < nn_nprog && ph[i] != r->phash) i++;
        if (i == nn_nprog) { if (nn_nprog >= nn_max_prog) { free(r->vshadow); free(r->ishadow); return NN_TABLES; } ph[nn_nprog] = r->phash; po[nn_nprog++] = nn_put(pica_vs_prog, sizeof pica_vs_prog); }
        r->poff = po[i]; }
    {   static uint64_t lh[NN_LUTS]; static VkDeviceSize lo[NN_LUTS]; int i = 0; while (i < nn_nlut && lh[i] != r->lhash) i++;   /* (equal in every enabled table: one copy) */
        if (i == nn_nlut) { if (nn_nlut >= nn_max_lut) { free(r->vshadow); free(r->ishadow); return NN_TABLES; }
            lh[nn_nlut] = r->lhash; lo[nn_nlut] = nn_put(NULL, sizeof light_lut + sizeof fog_lut);
            if (lo[nn_nlut] != UINT64_MAX) { memcpy(nn_fix.ptr + lo[nn_nlut], light_lut, sizeof light_lut); memcpy(nn_fix.ptr + lo[nn_nlut] + sizeof light_lut, fog_lut, sizeof fog_lut); }
            nn_nlut++; }
        r->loff = lo[i]; }
    if (r->voff == UINT64_MAX || r->ioff == UINT64_MAX || r->poff == UINT64_MAX || r->loff == UINT64_MAX) { free(r->vshadow); free(r->ishadow); return NN_ROOM; }
    {   const uint32_t en = R(0x2BA) & 0xffff; int i = 0; while (i < nn_nentry && nn_entry[i] != en) i++; if (i == nn_nentry && nn_nentry < 16) nn_entry[nn_nentry++] = en; }
    return NN_OK;
}
/* a submitted draw with no record: kept in the set's list (counted, and the area not taken over while one stands) */
static void nn_pend(NnSet *s, const uint32_t key[4], uint32_t nidx, int why) {
    nst.fail[why]++; nst.refused++;
    for (int i = 0; i < s->npend; i++) if (!memcmp(s->pend[i].key, key, 16)) { s->pend[i].why = why; return; }
    if (s->npend == NN_PEND) { s->pover = 1; return; }
    memcpy(s->pend[s->npend].key, key, 16); s->pend[s->npend].nidx = nidx; s->pend[s->npend].why = why; s->npend++;
}
static void nn_unpend(NnSet *s, const uint32_t key[4]) {
    for (int i = 0; i < s->npend; i++) if (!memcmp(s->pend[i].key, key, 16)) { s->pend[i] = s->pend[--s->npend]; return; }
}

/* 0x103, the blend constant: read only by a blend with a constant factor (10-13); else what an earlier draw left, unused */
static int nn_blend_const(const PKey *k) {
    if (!k->blend_on) return 0;
    for (int sh = 16; sh <= 28; sh += 4) { const uint32_t f = k->blend >> sh & 15; if (f >= 10 && f <= 13) return 1; }
    return 0;
}
static void nn_compare(const NnSet *s, const NnRec *r, const NnDraw *d) {
    static uint8_t vsu[VS_UBO_SIZE], fsu[UBO_SIZE];
    memcpy(vsu, r->vsu, VS_UBO_SIZE);
    for (int i = 0; i < 10; i++) memcpy(vsu + nn_cam[i] * 16, nl.cam[i], 16);
    memcpy(fsu, r->fsu, UBO_SIZE);
    nn_light_patch(fsu, r, (const float (*)[4])nl.cam);
    char why[2048]; int o = 0; why[0] = 0;
#define NN_WHY(cnt, ...) do { nst.cnt++; if (o < 1800) o += snprintf(why + o, sizeof why - (size_t)o, __VA_ARGS__); if (!o) o = 1; } while (0)
    int bad = 0;
    uint32_t rows[3];
    pica_nn_rows_read(d->vi, d->nvlist, rows);
    for (int k = 0; k < 3; k++) { rows[k] |= r->rows[k]; nst.read_rows[k] |= rows[k]; }
    for (int i = 0; i < 96; i++) {
        if (NN_READS(rows, i) && memcmp(d->vsu + i * 16, r->vsu + i * 16, 16)) nst.chg_rows[i >> 5] |= 1u << (i & 31);
        if (!memcmp(d->vsu + i * 16, vsu + i * 16, 16)) continue;
        if (!NN_READS(rows, i)) { nst.unread_rows++; continue; }
        int cam = 0; for (int j = 0; j < 10; j++) cam |= nn_cam[j] == i;
        const float *a = (const float *)(d->vsu + i * 16), *b = (const float *)(vsu + i * 16);
        bad = 1;
        if (cam) NN_WHY(bad_cam, " c%d live %g %g %g %g ours %g %g %g %g;", i, a[0], a[1], a[2], a[3], b[0], b[1], b[2], b[3]);
        else NN_WHY(bad_row, " c%d live %g %g %g %g ours %g %g %g %g;", i, a[0], a[1], a[2], a[3], b[0], b[1], b[2], b[3]);
    }
    if (memcmp(d->vsu + 96 * 16, vsu + 96 * 16, VS_UBO_SIZE - 96 * 16)) { bad = 1; nst.chg_vsx = 1; NN_WHY(bad_vsx, " rest of the vertex uniforms;"); }
    {
        const uint32_t *lv = (const uint32_t *)d->fsu, *rec = (const uint32_t *)r->fsu, *us = (const uint32_t *)fsu;
        int light_word[UBO_SIZE / 4] = { 0 };
        const float *lfl = (const float *)(d->fsu + 104 * 16), *lfu = (const float *)(fsu + 104 * 16);
        for (int l = 0; l < 8; l++) {
            const int b = 0x140 + 0x10 * l - 0x040;
            if (!(r->lights >> l & 1)) {   /* (a light that is off: nothing of it is read) */
                for (int i = 0; i < 16; i++) light_word[b + i] = 2;
                for (int i = 0; i < 4; i++) { light_word[416 + 4 * l + i] = 2; light_word[416 + 32 + 4 * l + i] = 2; light_word[416 + 64 + 4 * l + i] = 2; }
                continue;
            }
            light_word[b + 4] = light_word[b + 5] = light_word[b + 6] = light_word[b + 7] = 1;
            for (int i = 0; i < 3; i++) light_word[416 + 4 * l + i] = light_word[416 + 32 + 4 * l + i] = 1;
            float m = 0.f;
            for (int i = 0; i < 3; i++) { const float a = fabsf(lfl[4 * l + i] - lfu[4 * l + i]), c = fabsf(lfl[32 + 4 * l + i] - lfu[32 + 4 * l + i]); if (a > m) m = a; if (c > m) m = c; }
            if (m > nst.light_max) nst.light_max = m;
            if (m > 0.002f) { bad = 1; NN_WHY(bad_light, " light %d off by %g;", l, m); }
        }
        for (int i = 0; i < UBO_SIZE / 4; i++) {
            if (lv[i] != rec[i] && light_word[i] != 2) nst.chg_fsu[i >> 5] |= 1u << (i & 31);
            if (lv[i] == us[i] || light_word[i] == 1) continue;
            if (i >= 0x1C8 - 0x040 && i <= 0x1CF - 0x040) { nst.unread_words++; continue; }   /* the light tables' upload port: what was last written through it */
            if (i == 0x1C3 - 0x040 && !r->lights && !nn_lights()) { nst.unread_words++; continue; }   /* the lighting setup of an unlit draw */
            if (i == 0x103 - 0x040 && !nn_blend_const(&r->k)) { nst.unread_words++; continue; }
            /* 0x1D0-0x1D2 (the light tables' abs / input / scale): a pipeline with the lighting built in takes them from its constants (pica_int.h pica_sc_light
               keeps only the enabled tables' bits, and the pipelines are compared), never from these words; what differs is what an earlier material left */
            if (i >= 0x1D0 - 0x040 && i <= 0x1D2 - 0x040 && r->k.sc[0] && !(r->k.sc[32] & 0x80000000u)) { nst.unread_words++; continue; }
            if (light_word[i] == 2) { nst.unread_words++; continue; }
            bad = 1; NN_WHY(bad_fsu, " %s%03x live %08x ours %08x;", i < 416 ? "reg " : "lf ", i < 416 ? 0x040 + i : i - 416, lv[i], us[i]);
        }
    }
    if ((int)(R(0x080) & 7) != r->tex_on) { bad = 1; NN_WHY(bad_tex, " texture enables;"); }
    for (int u = 0; u < 3; u++) {
        if (d->ii[u].sampler != r->samp[u]) { bad = 1; NN_WHY(bad_tex, " sampler %d;", u); }
        if (!(r->tex_on >> u & 1)) continue;
        NnTexSrc t; nn_tex_src(u, &t);
        if (memcmp(&t, &r->tex[u], sizeof t)) { bad = 1; NN_WHY(bad_tex, " texture %d %08x %ux%u was %08x %ux%u (bytes %s);", u, t.addr, t.w, t.h, r->tex[u].addr, r->tex[u].w, r->tex[u].h, t.hash == r->tex[u].hash ? "same" : "differ"); }
    }
    {   int g = d->asize != r->asize || d->nidx != r->nidx || d->nvlist != r->nvlist;
        for (int l = 0; l < 12 && !g; l++) g = d->ld[l].used != r->ld[l].used || (r->ld[l].used && (d->ld[l].src != r->ld[l].src || d->ld[l].len != r->ld[l].len || d->ld[l].roff != r->ld[l].roff || memcmp(r->vshadow + r->ld[l].roff, g_mem + r->ld[l].src, r->ld[l].len)));
        for (uint32_t i = 0; i < r->nidx && !g; i++) g = r->ishadow[i] != d->fastmap[d->slots[i]];
        if (g) { bad = 1; NN_WHY(bad_geo, " geometry;"); } }
    if (memcmp(d->vp, &r->vp, sizeof r->vp) || memcmp(d->sc, &r->sc, sizeof r->sc) || (nn_blend_const(&r->k) && memcmp(d->bc, r->bc, 16)) || d->ds->cull != r->ds.cull || d->ds->dt != r->ds.dt || d->ds->dw != r->ds.dw ||
        d->ds->dop != r->ds.dop || d->ds->ste != r->ds.ste || (r->ds.ste && memcmp(d->ds, &r->ds, sizeof r->ds)) || cur_c->w != r->cw || cur_c->h != r->ch) { bad = 1; NN_WHY(bad_state, " state (depth %g..%g was %g..%g);", d->vp->minDepth, d->vp->maxDepth, r->vp.minDepth, r->vp.maxDepth); }
    if (d->p != r->p || memcmp(d->k, &r->k, sizeof r->k)) { bad = 1; NN_WHY(bad_pipe, " pipeline;"); }
    if (nn_prog_hash() != r->phash) { bad = 1; NN_WHY(bad_prog, " shader program;"); }
    if (nn_lut_hash(r->lmask) != r->lhash) {   /* only the tables the draw enables, fog only when on */
        if (!d->own && r->own) nst.inherited++;   /* this draw uploaded none: it shows what another mesh left; the record has its own upload */
        else { bad = 1; NN_WHY(bad_lut, " light/fog tables (enabled %07x, this draw uploaded %d, the record's %d);", r->lmask, d->own, r->own); }
    }
#undef NN_WHY
    nst.cmp++; nst.eyes[pica_vr_draw_eye() & 1]++;
    if (bad) {
        nst.bad++;
        if (nst.bad <= 12) fprintf(stderr, "pica_vk: native check: MISMATCH %s, draw of %u indices (list %u):%s\n", s->name, r->nidx, nl.list, why);
    }
}

/* LIGHT3: the record's colours and light directions, from the draw the game makes of the same mesh now (its light sets are others, or changed) */
static void nn_relight(NnRec *r, const NnDraw *d) {
    const uint32_t lights = nn_lights();
    for (int l = 0; l < 8; l++) if ((lights >> l & 1) && !(R(0x140 + 0x10 * l + 9) & 1)) return;   /* (positional: as when recorded, not taken) */
    memcpy(r->fsu, d->fsu, UBO_SIZE); r->lights = lights;
    memset(r->ldir, 0, sizeof r->ldir); memset(r->sdir, 0, sizeof r->sdir);
    for (int l = 0; l < 8; l++) {
        if (!(lights >> l & 1)) continue;
        const int b = 0x140 + 0x10 * l;
        const float v[3] = { pica_f16(R(b + 4)), pica_f16(R(b + 4) >> 16), pica_f16(R(b + 5)) };
        const float sp[3] = { nn_s11(R(b + 6)), nn_s11(R(b + 6) >> 16), nn_s11(R(b + 7)) };
        nn_to_world((const float (*)[4])nl.cam, v, r->ldir[l]); nn_to_world((const float (*)[4])nl.cam, sp, r->sdir[l]);
    }
    r->relit = 1;
}
/* each list: a round begins when asked for, ends when every record had its draw, or after 60 lists with land of it (what the game does not submit keeps its colours) */
static void nn_relight_list(void) {
    for (int i = 0; i < nn_nset; i++) {
        NnSet *s = &nn_set[i];
        const uint32_t ask = s->slot >= 0 ? albw_nn_relight(s->slot) : 0;
        if (!ask || ask != s->stamp) { s->relight = 0; continue; }
        if (!s->frozen) continue;                                     /* (its first record is still being made: afterwards) */
        if (!s->relight) { s->relight = 1; s->relists = 0; for (int j = 0; j < s->n; j++) s->r[j].relit = 0; continue; }
        int left = 0; for (int j = 0; j < s->n; j++) left += !s->r[j].relit && !s->r[j].bad;
        if (left && ++s->relists < 60) continue;
        fprintf(stderr, "pica_vk: native: %s (slot %d): colours taken again: %d of %d draws, %d lists\n", s->name, s->slot, s->n - left, s->n, s->relists);
        s->relight = 0; nn_gen++; albw_nn_relit(s->slot, ask, left);
    }
}
/* a land draw of a selected area: recorded if new, else (check) compared */
static void nn_land(const NnDraw *d, uint32_t va) {
    if (cur_c->w != 240 || cur_c->h != 400) return;
    NnSet *s = nn_set_of(va);
    if (!s) return;
    nl.lands++; nl.eye = pica_vr_draw_eye();
    uint32_t key[4]; nn_key(key); key[3] = nn_occurrence(key);
    NnRec *r = NULL;
    for (int i = 0; i < s->n; i++) if (!memcmp(s->r[i].key, key, 16)) { r = &s->r[i]; break; }
    if (r) r->seen = nl.list;   /* the game draws this mesh in this list: ours stays out of it */
    if (r && s->relight && !r->relit && nl.donor && !r->bad && d->nidx == r->nidx) nn_relight(r, d);   /* LIGHT3 */
    if (r && r->bad) nn_drop = 1;   /* GLITCH3 */
    if (nn_mode_v == 1 && s->frozen) nst.still++;
    if (!nl.donor) { nst.nodonor++; if (!r && !s->frozen) nn_pend(s, key, d->nidx, NN_CAMERA); return; }
    /* a record made from a draw that uploaded no light tables of its own gives way to the same mesh with its own upload */
    const int better = r && !r->own && d->own && r->lights;
    if (!r || better) {
        if (!r && s->frozen) { nst.norec++; return; }
        if (!r && nn_spread() && nn_cost.open <= 2 && nn_cost.ns > (uint64_t)(NN_REC_MS * 1e6)) { s->later = nl.list; nn_cost.left++; nn_drop = 1; return; }   /* CROSSCOST (not drawn either: the guard has not looked at it; the game still draws the area itself) */
        static NnRec tmp;
        const int why = nn_record(&tmp, s, key, d);
        if (why) { if (!r) nn_pend(s, key, d->nidx, why); return; }
        if (tmp.bad) { nn_drop = 1; albw_nn_bad(s->slot, s->stamp); }   /* GLITCH3 */
        if (r) { free(r->vshadow); free(r->ishadow); tmp.seen = nl.list; *r = tmp; nn_gen++; return; }
        if (s->n == s->cap) {
            const int cap = s->cap ? s->cap * 2 : 64;
            NnRec *nr = malloc((size_t)cap * sizeof *nr);
            if (s->n) memcpy(nr, s->r, (size_t)s->n * sizeof *nr);
            nn_retire(s->r); s->r = nr; s->cap = cap;
        }
        tmp.seen = nl.list; s->r[s->n++] = tmp; s->quiet = 0; nn_unpend(s, key);
        return;
    }
    if (nn_mode_v == 2 && s->frozen) nn_compare(s, r, d);
}
/* a land draw that cannot be recorded or compared (interpreter shader, a vertex form we do not copy) */
static void nn_missed(uint32_t va, uint32_t nidx, int why) {
    if (pica_overlay_replaying() || g_fi_replaying || cur_c->w != 240 || cur_c->h != 400) return;
    nn_list_start();
    NnSet *s = nn_set_of(va);
    if (!s) return;
    nl.lands++;
    uint32_t key[4]; nn_key(key); key[3] = nn_occurrence(key);
    for (int i = 0; i < s->n; i++) if (!memcmp(s->r[i].key, key, 16)) { s->r[i].seen = nl.list; return; }
    if (!s->frozen) nn_pend(s, key, nidx, why); else nst.norec++;
}
/* a game draw that may give this list's camera: of the land's own vertex shader, depth tested and written, into the top target */
static void nn_donor(const DsState *ds) {
    if (nl.donor || !ds->dt || !ds->dw || ds->ste || cur_c->w != 240 || cur_c->h != 400) return;
    const uint32_t en = R(0x2BA) & 0xffff; int i = 0;
    while (i < nn_nentry && nn_entry[i] != en) i++;
    if (nn_nentry && i == nn_nentry) return;
    const V4 c3 = pica_vs_cf[3], c4 = pica_vs_cf[4], c5 = pica_vs_cf[5];
    /* a view matrix: three unit rows at right angles */
    const float n3 = c3.x * c3.x + c3.y * c3.y + c3.z * c3.z, n4 = c4.x * c4.x + c4.y * c4.y + c4.z * c4.z, n5 = c5.x * c5.x + c5.y * c5.y + c5.z * c5.z;
    if (fabsf(n3 - 1.f) > .01f || fabsf(n4 - 1.f) > .01f || fabsf(n5 - 1.f) > .01f || fabsf(c3.x * c4.x + c3.y * c4.y + c3.z * c4.z) > .01f) return;
    for (int j = 0; j < 10; j++) memcpy(nl.cam[j], &pica_vs_cf[nn_cam[j]], 16);
    nl.c = cur_c; nl.d = cur_d; nl.donor = 1;
}

/* ---- replay ---- */
typedef struct { NnBuf b; unsigned gen; int n, nfsu; uint32_t *fsu_rec; } NnBlk;   /* n draws' vertex uniforms, then nfsu fragment uniforms */
static NnBlk nn_blk[NSETS][NN_BLK]; static uint32_t nn_blk_batch[NSETS]; static int nn_blk_used[NSETS];
static NnRec **nn_draw_r; static uint32_t *nn_draw_copy; static int nn_ndraw, nn_cdraw, nn_nfsu; static unsigned nn_plan_gen; static uint32_t nn_plan_live[2] = { 0, 0 };
static NnRec **nn_fsu_r; static int nn_cfsu;
static NnBlk *nn_cur_blk;
#include "pica_vk_native_fill.inc"   /* TREEFILL */
#include "pica_vk_objects.inc"       /* OBJAB */

/* the draws to make: every record of every whole area the game is not in, each nn_repeat times; records sharing fragment uniforms share a copy */
static void nn_plan(void) {
    uint32_t live[2] = { 0, 0 };
    for (int i = 0; i < nn_nset; i++) if (nn_set[i].frozen && albw_nn_live(nn_set[i].slot, nn_set[i].stamp)) live[i >> 5] |= 1u << (i & 31);
    if (nobj_dirty()) nn_gen++;   /* OBJAB */
    if (nn_plan_gen == nn_gen && !memcmp(live, nn_plan_live, sizeof live)) return;
    nn_gen++; nn_plan_gen = nn_gen; memcpy(nn_plan_live, live, sizeof live);
    nn_ndraw = 0; nn_nfsu = 0;
    for (int k = 0; k < nn_repeat; k++)
        for (int i = 0; i < nn_nset; i++) {
            if (!(live[i >> 5] >> (i & 31) & 1)) continue;
            for (int j = 0; j < nn_set[i].n; j++) {
                NnRec *r = &nn_set[i].r[j];
                if (r->bad) continue;   /* GLITCH3 */
                if (nn_ndraw == nn_cdraw) { nn_cdraw = nn_cdraw ? nn_cdraw * 2 : 4096; nn_draw_r = realloc(nn_draw_r, (size_t)nn_cdraw * sizeof *nn_draw_r); nn_draw_copy = realloc(nn_draw_copy, (size_t)nn_cdraw * 4); }
                nn_draw_r[nn_ndraw] = r; nn_draw_copy[nn_ndraw++] = (uint32_t)k;
                if (k) continue;
                int f = 0;
                while (f < nn_nfsu && (memcmp(nn_fsu_r[f]->fsu, r->fsu, UBO_SIZE) || nn_fsu_r[f]->lights != r->lights || memcmp(nn_fsu_r[f]->ldir, r->ldir, sizeof r->ldir))) f++;
                if (f == nn_nfsu) { if (nn_nfsu == nn_cfsu) { nn_cfsu = nn_cfsu ? nn_cfsu * 2 : 256; nn_fsu_r = realloc(nn_fsu_r, (size_t)nn_cfsu * sizeof *nn_fsu_r); } nn_fsu_r[nn_nfsu++] = r; }
                r->fsu_u = (uint32_t)f;
            }
        }
    fprintf(stderr, "pica_vk: native: replaying %d draws a list (%d records x %d), %d fragment uniform sets\n", nn_ndraw, nn_ndraw / nn_repeat, nn_repeat, nn_nfsu);
    nn_fill_plan(live);   /* TREEFILL (nothing unless PWR_ALBW_TREE_FILL=1) */
    nobj_plan();          /* OBJAB (nothing without PWR_ALBW_OBJ_ALL) */
}
/* this list's uniforms: a block of this batch set, the fixed part written when it holds other records, then the view's rows and light directions */
static NnBlk *nn_block(void) {
    if (nn_blk_batch[cur_set] != batch_no) { nn_blk_batch[cur_set] = batch_no; nn_blk_used[cur_set] = 0; }
    if (nn_blk_used[cur_set] >= NN_BLK) { static int told; if (!told++) fprintf(stderr, "pica_vk: native: more than %d lists in a batch: the rest without our land\n", NN_BLK); return NULL; }
    NnBlk *b = &nn_blk[cur_set][nn_blk_used[cur_set]++];
    const VkDeviceSize need = (VkDeviceSize)nn_ndraw * VS_UBO_SIZE + (VkDeviceSize)nn_nfsu * UBO_SIZE + (nobj_nrun ? NOBJ_INST * VS_UBO_SIZE : 0);   /* (OBJMORE: an instanced draw's range may reach past the last) */
    if (b->b.size < need) {
        if (b->b.buf) { vkDestroyBuffer(dev, b->b.buf, NULL); vkFreeMemory(dev, b->b.mem, NULL); }   /* (this set's: not in flight, and not yet used in this batch) */
        if (nn_buf_make(&b->b, need + need / 4, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT)) { fprintf(stderr, "pica_vk: native: no memory for the uniforms\n"); return NULL; }
        b->gen = 0;
    }
    const int full = b->gen != nn_gen;
    for (int i = 0; i < nn_ndraw; i++) {
        uint8_t *at = b->b.ptr + (size_t)i * VS_UBO_SIZE;
        const NnRec *r = nn_draw_r[i];
        if (full) {
            static uint8_t tmp[VS_UBO_SIZE];   /* (made here and written once: the buffer is not read back) */
            memcpy(tmp, r->vsu, VS_UBO_SIZE);
            const float k = (float)nn_draw_copy[i];
            if (k > 0.f) for (int a = 0; a < 3; a++) { float w; memcpy(&w, r->vsu + (25 + a) * 16 + 12, 4); w += k * nn_shift[a]; memcpy(tmp + (25 + a) * 16 + 12, &w, 4); }
            nobj_patch(tmp, i);   /* OBJAB */
            memcpy(at, tmp, VS_UBO_SIZE);
        }
        if (nobj_nrun && i >= nobj_more_first) continue;   /* (OBJMORE: below, those in view only) */
        memcpy(at + 3 * 16, nl.cam[0], 3 * 16); memcpy(at + 86 * 16, nl.cam[3], 7 * 16);
    }
    if (nobj_nrun) {   /* OBJMORE */
        const uint64_t t0 = prof_ns();
        nobj_pipes();
        nobj_cull((const float (*)[4])nl.cam);
        for (int u = 0; u < nobj_nrun; u++)
            for (int k = 0; k < nobj_run[u].n; k++) {
                if (!nobj_vis[nobj_run[u].first + k]) continue;
                uint8_t *at = b->b.ptr + (size_t)(nobj_run[u].head + k) * VS_UBO_SIZE;
                memcpy(at + 3 * 16, nl.cam[0], 3 * 16); memcpy(at + 86 * 16, nl.cam[3], 7 * 16);
            }
        nobj_st.lists++;
        nobj_st.block_ns += prof_ns() - t0;
    }
    for (int f = 0; f < nn_nfsu; f++) {
        static uint8_t fsu[UBO_SIZE];
        memcpy(fsu, nn_fsu_r[f]->fsu, UBO_SIZE);
        nn_light_patch(fsu, nn_fsu_r[f], (const float (*)[4])nl.cam);
        memcpy(b->b.ptr + (size_t)nn_ndraw * VS_UBO_SIZE + (size_t)f * UBO_SIZE, fsu, UBO_SIZE);
    }
    b->gen = nn_gen;
    return b;
}
static void kick(void);
static uint64_t nn_kick_ns;
/* one draw of the record r, its vertex uniforms from the block's draw i on (n instances: by the pipeline ip) */
static void nn_emit_one(const NnBlk *b, const NnRec *r, int i, int n, VkPipeline ip) {
    if (nrec == caprec) { caprec = caprec ? caprec * 2 : 4096; recs = realloc(recs, (size_t)caprec * sizeof *recs); }
    DrawRec *rc = &recs[nrec++];
    memset(rc, 0, sizeof *rc);
    rc->nat = 1; rc->c = nl.c; rc->d = nl.d; rc->p = ip ? ip : r->p; rc->gpu = 1; rc->ib = nn_fix.buf; rc->ioff = r->ioff; rc->nidx = r->nidx; rc->ninst = (uint8_t)n;
    rc->vp = r->vp; rc->sc = r->sc; memcpy(rc->bc, r->bc, 16);
    rc->cull = r->ds.cull; rc->dt = r->ds.dt; rc->dw = r->ds.dw; rc->dop = r->ds.dop; rc->ste = r->ds.ste; rc->sfn = r->ds.sfn; rc->sref = r->ds.sref;
    rc->scmask = r->ds.scmask; rc->swmask = r->ds.swmask; memcpy(rc->sop, r->ds.sop, sizeof rc->sop);
    rc->b[0] = (VkDescriptorBufferInfo){ b->b.buf, (VkDeviceSize)nn_ndraw * VS_UBO_SIZE + (VkDeviceSize)r->fsu_u * UBO_SIZE, UBO_SIZE };
    rc->b[1] = (VkDescriptorBufferInfo){ nn_fix.buf, r->loff, sizeof light_lut + sizeof fog_lut };
    rc->b[2] = (VkDescriptorBufferInfo){ b->b.buf, (VkDeviceSize)i * VS_UBO_SIZE, ip ? NOBJ_INST * VS_UBO_SIZE : VS_UBO_SIZE };
    rc->b[3] = (VkDescriptorBufferInfo){ nn_fix.buf, r->poff, sizeof pica_vs_prog };
    rc->b[4] = (VkDescriptorBufferInfo){ nn_fix.buf, r->voff, r->asize };
    for (int u = 0; u < 3; u++) rc->ii[u] = (VkDescriptorImageInfo){ r->samp[u], r->view[u], VK_IMAGE_LAYOUT_GENERAL };
    g_vk_draws++; g_vk_idx += r->nidx * (uint32_t)(n ? n : 1); g_vk_verts += r->nvlist * (uint32_t)(n ? n : 1); nst.replayed++;
    const uint64_t tk = prof_ns(); kick(); nn_kick_ns += prof_ns() - tk;   /* (not of the insertion's time: kick seals and submits everything so far) */
}
static void nn_emit(int blended) {
    static int nodraw = -1; if (nodraw < 0) nodraw = getenv("PWR_ALBW_NATIVE_NODRAW") != NULL;   /* (a test: the land hidden and not drawn: what it covers) */
    if (nodraw) return;
    const uint64_t t0 = prof_ns(); const uint64_t k0 = nn_kick_ns;
    if (!nl.block_ok) {
        nn_plan();
        if (!nn_ndraw) return;
        nn_cur_blk = nn_block();
        if (!nn_cur_blk) return;
        nl.block_ok = 1; nst.rframes++;
    }
    const NnBlk *b = nn_cur_blk;
    for (int i = 0; i < (nobj_nrun ? nobj_more_first : nn_ndraw); i++) {
        const NnRec *r = nn_draw_r[i];
        if (r->blended != blended) continue;
        if (r->seen == nl.list) { nst.left_to_game++; continue; }
        nn_emit_one(b, r, i, 0, VK_NULL_HANDLE);
    }
    if (nobj_nrun) {   /* OBJMORE: each mesh's instances in view, up to NOBJ_INST neighbouring ones a draw */
        const uint64_t t1 = prof_ns(), k1 = nn_kick_ns;
        for (int u = 0; u < nobj_nrun; u++) {
            const NobjRun *g = &nobj_run[u];
            const NnRec *r = &g->rec->r;
            if (r->blended != blended) continue;
            nobj_st.total[g->group] += (unsigned)g->n;
            for (int k = 0; k < g->n; ) {
                if (!nobj_vis[g->first + k]) { k++; continue; }
                int m = 1;
                if (g->rec->ip) while (m < NOBJ_INST && k + m < g->n && nobj_vis[g->first + k + m]) m++;
                nn_emit_one(b, r, g->head + k, g->rec->ip ? m : 0, g->rec->ip);
                nobj_st.draws[g->group]++; nobj_st.shown[g->group] += (unsigned)m;
                k += m;
            }
        }
        nobj_st.emit_ns += prof_ns() - t1 - (nn_kick_ns - k1);
        nobj_report();
    }
    nst.insert_ns += prof_ns() - t0 - (nn_kick_ns - k0);
}

/* a draw's place in the list's order: ours put here when it is due */
static void nn_order(const DsState *ds) {
    if (nn_mode_v != 1 || !nl.donor || cur_c != nl.c || cur_d != nl.d) {
        if (nn_mode_v == 1 && nl.donor && ds->ste) nl.stencil_seen = 1;
        return;
    }
    if (ds->ste) {
        if (nl.did_a && !nl.did_b) { nn_emit(1); nl.did_b = 1; }
        nl.stencil_seen = 1;
        return;
    }
    static int early = -1; if (early < 0) early = getenv("PWR_ALBW_NATIVE_BLEND_EARLY") != NULL;   /* (a test of the order: the blended ones right after the opaque) */
    if (!nl.did_a && (nl.stencil_seen || !ds->dt)) { nn_emit(0); nl.did_a = 1; if (early) { nn_emit(1); nl.did_b = 1; } }
    if (nl.did_a && !nl.did_b && !ds->dt) { nn_emit(1); nl.did_b = 1; }
}

/* FLASHFIX (2026-12-23): PWR_ALBW_NATIVE_INTERP (default on; 0 = h83's way). A draw the interpreter shader makes (its translation or pipeline not ready), or one
   skipped for want of any pipeline, gives the camera and the place in the order like any other; nothing of it is recorded or compared. Without this, a list whose
   draws all wait for new translations (a hit's effect loads another vertex program: every key changes for a list or two) had no camera and none of our land: the
   sky in its place for a picture (research/evidence/FLASH1). */
static int nn_interp_on(void) {
    static int v = -1;
    if (v < 0) { const char *e = getenv("PWR_ALBW_NATIVE_INTERP"); v = !(e && *e == '0'); fprintf(stderr, "pica_vk: native: our land also in lists drawn by the interpreter %s (PWR_ALBW_NATIVE_INTERP=0: off)\n", v ? "ON" : "off"); }
    return v;
}
static void nn_draw_interp(const DsState *ds, const uint8_t *vsu) {
    nn_list_start();
    if (pica_overlay_replaying() || g_fi_replaying) return;
    if (!pica_nb_va()) {   /* (as nn_draw: the land's own draws give no camera) */
        if (nobj_nown && cur_c->w == 240 && cur_c->h == 400) nobj_own_check((const uint8_t *)pica_vs_cf);   /* (as the game has them: DOOR2 moves a door's in vsu) */
        nn_donor(ds);
    }
    nn_order(ds);
}

/* FLASHFIX: the lists that drew the 3D world into an eye and, with our land ready, got none of it: counted, a line at most once a second. The world: NN_WORLD_MIN
   draws that test and write depth (a scene list has hundreds; the game's lists for the fade sheet and the like, after it, have a few and are not counted) */
#define NN_WORLD_MIN 30
static uint32_t nn_world_list = ~0u; static int nn_world_eye, nn_world_n;
static void nn_world_draw(void) {
    if (cur_c->w != 240 || cur_c->h != 400 || pica_overlay_replaying() || g_fi_replaying) return;
    if (nn_world_list != g_dd_listn) { nn_world_list = g_dd_listn; nn_world_n = 0; }
    if (nn_world_n >= NN_WORLD_MIN) return;
    DsState s; draw_ds(&s);
    if (s.dt && s.dw) { nn_world_n++; nn_world_eye = pica_vr_draw_eye(); }
}
static void nn_world_check(void) {
    if (nn_world_list != g_dd_listn || nn_world_n < NN_WORLD_MIN || (nl.list == g_dd_listn && nl.block_ok)) return;
    int held = 0, live = 0;
    for (int i = 0; i < nn_nset; i++) if (nn_set[i].frozen && albw_nn_held(nn_set[i].slot, nn_set[i].stamp)) { held++; live += albw_nn_live(nn_set[i].slot, nn_set[i].stamp) != 0; }
    if (!held) return;   /* (nothing of ours stands: indoors, not taken over yet) */
    static unsigned long long all, told; static double last;
    all++;
    const double now = now_ms();
    if (now - last < 1000.0) return;
    last = now;
    fprintf(stderr, "pica_vk: native: list without our land: eye %c, frame %u, %s (%llu since the last line, %llu in all)\n", nn_world_eye ? 'R' : 'L', albw_neighbour_frame(),
            !live ? "the neighbours not looked after" : nl.list != g_dd_listn ? "no draw of the list reached our renderer" : !nl.donor ? "no draw gave the camera" : "nothing planned or no room",
            all - told, all);
    told = all;
}

/* pica_vk_draw_, every GPU draw, before its own record is appended: records / compares it, takes the camera, and puts our draws in the list's order:
   the opaque ones at the first draw after the shadow volumes (or, without them, the first draw without a depth test), the blended ones before the first
   draw without a depth test after that (the game's 2D) or at the next shadow volumes */
static void nn_draw(NnDraw *d) {
    static unsigned lut_seen;
    nn_own = light_lut_version != lut_seen; lut_seen = light_lut_version; d->own = nn_own;
    nn_list_start();
    if (pica_overlay_replaying() || g_fi_replaying) return;
    const uint32_t va = pica_nb_va();
    if (nn_seq_left > 0 && cur_c->w == 240 && cur_c->h == 400) {
        int slot, parts; uint32_t st, lo, hi; char nm[40];
        const int land = va && albw_nn_slot(va, &slot, &st, &lo, &hi, &parts, nm, sizeof nm);
        const uint32_t bl = R(0x101); const int blended = d->k->blend_on && !((bl >> 16 & 15) == 1 && (bl >> 20 & 15) == 0);
        nn_seq(!d->ds->dt ? (d->ds->ste ? 'T' : 'D') : d->ds->ste ? 'S' : land ? (blended ? 'n' : 'N') : va ? (blended ? 'o' : 'O') : (blended ? 'g' : 'G'));
    }
    if (!va && nobj_nown && cur_c->w == 240 && cur_c->h == 400) nobj_own_check((const uint8_t *)pica_vs_cf);   /* (H80) */
    if (va) { if (!nobj_take(d, va)) nn_land(d, va); }
    else nn_donor(d->ds);
    nn_order(d->ds);
}

/* a command list ends (pica.c): where the list had no draw to put ours before (no closing shadow pass, no 2D after the world), they go here, at its end.
   With all the neighbour land hidden the game's scene list has no closing shadow pass, and the blended draws need this */
void pica_vk_nn_list_end(void) {
    if (nn_mode_v != 1 || pica_overlay_replaying() || g_fi_replaying) return;
    if (nl.donor && nl.list == g_dd_listn) {
        if (!nl.did_a) { nn_emit(0); nl.did_a = 1; }
        if (!nl.did_b) { nn_emit(1); nl.did_b = 1; }
    }
    nn_world_check();
}
