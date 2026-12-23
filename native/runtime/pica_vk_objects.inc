/* OBJAB (2026-12-23): PWR_ALBW_OBJ_ALL, the renderer's side (the game's side: albw/objects_nb.inc). Part of pica_vk.c (included in pica_vk_native.inc, before
   nn_plan). No code taken from elsewhere.
   A template model's draws are recorded as a copy's land is (nn_record). Every vertex uniform matrix whose translation is the template's place is moved to each
   instance's place: all other inputs are the record's, with the list's camera and light directions as for the land. */
extern int albw_obj_template(uint32_t va, int *kind, uint32_t *serial, float pos[3], char *name, size_t n);
extern void albw_obj_recorded(uint32_t serial, int n);
extern uint32_t albw_obj_gen(void);
extern int albw_obj_instance(int i, int *kind, float r[9], float p[3], int *own, int *area);
extern int albw_obj_group(int kind);
extern const char *albw_obj_group_name(int group);
extern uint64_t pica_vsgen_inst_key(VkDevice dev);   /* pica_vsgen.c */
extern VkShaderModule pica_vsgen_by_key(uint64_t key);
extern int albw_obj_keep_on(void);
extern int albw_obj_seen_log(void);
extern unsigned albw_neighbour_frame(void);

#define NOBJ_KINDS 64
#define NOBJ_RECS 24
#define NOBJ_ROWS 40
/* OBJMORE (2026-12-23; the groups past 0): ikey, ip: the record's instanced shader and pipeline (ip VK_NULL_HANDLE until ready: drawn one by one till then) */
typedef struct { NnRec r; uint8_t rows[NOBJ_ROWS]; int nrows; uint64_t ikey; VkPipeline ip; } NobjRec;   /* rows: the first register of each matrix (3 rows) to move */
typedef struct { uint32_t serial; int n; float pos[3]; NobjRec rec[NOBJ_RECS]; } NobjSet;
static NobjSet *nobj_set[NOBJ_KINDS];
typedef struct { const NobjRec *rec; float r[9], p[3], from[3]; } NobjDraw;
static NobjDraw *nobj_draw; static int nobj_ndraw, nobj_cdraw, nobj_first;
static uint32_t nobj_planned;
static int nobj_inst_on(void);

/* a game draw of the list in hand: 1 when it is the template's */
static int nobj_take(const NnDraw *d, uint32_t va) {
    int kind; uint32_t serial; float pos[3]; char name[40];
    if (!albw_obj_template(va, &kind, &serial, pos, name, sizeof name)) return 0;
    if (albw_obj_seen_log()) { static int told; static uint32_t last; const uint32_t sig = (serial << 16) ^ d->nidx ^ (nl.donor ? 0x8000u : 0u);
        if (sig != last && told++ < 400) { last = sig; fprintf(stderr, "pica_vk: obj all: %s: template draw of %u indices, donor %d, target %ux%u\n", name, d->nidx, nl.donor != 0, cur_c->w, cur_c->h); } }
    if (kind < 0 || kind >= NOBJ_KINDS || cur_c->w != 240 || cur_c->h != 400) return 1;
    if (!nl.donor && !albw_obj_group(kind)) return 1;
    NobjSet *s = nobj_set[kind];
    if (!s) s = nobj_set[kind] = calloc(1, sizeof *s);
    if (s->serial != serial) { s->serial = serial; s->n = 0; memcpy(s->pos, pos, sizeof pos); nn_gen++; }
    uint32_t key[4]; nn_key(key); key[3] = nn_occurrence(key);
    for (int i = 0; i < s->n; i++) if (!memcmp(s->rec[i].r.key, key, 16)) return 1;
    if (s->n == NOBJ_RECS) return 1;
    static NnSet as; as.slot = -1; snprintf(as.name, sizeof as.name, "%s", name);
    NobjRec *o = &s->rec[s->n];
    /* (OBJMORE: a mesh the game submits before the list's first land-like draw (the tiles' stone) is recorded with its own camera rows: it has the list's) */
    float was[10][4];
    const int early = !nl.donor;
    if (early) { memcpy(was, nl.cam, sizeof was); for (int j = 0; j < 10; j++) memcpy(nl.cam[j], &pica_vs_cf[nn_cam[j]], 16); }
    const int why = nn_record(&o->r, &as, key, d);
    if (why && early) memcpy(nl.cam, was, sizeof was);
    if (why) { static int told; if (told++ < 20) fprintf(stderr, "pica_vk: obj all: %s: a draw of %u indices not recorded yet (%s)\n", name, d->nidx, nn_why_name[why]); return 1; }
    free(o->r.vshadow); free(o->r.ishadow); o->r.vshadow = NULL; o->r.ishadow = NULL;   /* (the copies are for the land's check mode only; an object is recorded again when its light changes) */
    o->nrows = 0; o->ikey = 0; o->ip = VK_NULL_HANDLE;
    if (albw_obj_group(kind) && d->k->gpu_vs && nobj_inst_on()) o->ikey = pica_vsgen_inst_key(dev);   /* (the registers are this draw's) */
    for (int c = 0; c + 2 < 96 && o->nrows < NOBJ_ROWS; c++) {
        int ok = 1;
        for (int a = 0; a < 3 && ok; a++) {
            int cam = 0; for (int j = 0; j < 10; j++) cam |= nn_cam[j] == c + a;
            float w; memcpy(&w, o->r.vsu + (c + a) * 16 + 12, 4);
            ok = !cam && NN_READS(o->r.rows, c + a) && fabsf(w - pos[a]) < 16.f;
        }
        if (ok) { o->rows[o->nrows++] = (uint8_t)c; c += 2; }
    }
    if (!o->nrows) {
        static int told; if (told++ < 20) fprintf(stderr, "pica_vk: obj all: %s: a draw of %u indices has no matrix at the template's place: not drawn\n", name, d->nidx);
    } else {
        char b[256]; int at = 0; for (int i = 0; i < o->nrows && at < 200; i++) at += snprintf(b + at, sizeof b - (size_t)at, " c%d", o->rows[i]);
        float cm = 0.f; for (int j = 0; j < 10; j++) if (NN_READS(o->r.rows, nn_cam[j])) for (int a = 0; a < 4; a++) { float x; memcpy(&x, o->r.vsu + nn_cam[j] * 16 + 4 * a, 4); const float e = fabsf(x - nl.cam[j][a]); if (e > cm) cm = e; }
        fprintf(stderr, "pica_vk: obj all: %s: recorded a draw of %u indices (mesh %d): matrices moved at%s; camera registers differ from the land's by at most %g\n", name, d->nidx, s->n + 1, b, cm);
    }
    if (early) memcpy(nl.cam, was, sizeof was);
    s->n++; nn_gen++;
    albw_obj_recorded(serial, s->n);
    return 1;
}
/* H80 (PWR_ALBW_OBJ_KEEP): the instances of an area the game has just taken over: ours until the game draws its own there */
#define NOBJ_OWN 2048
typedef struct { int kind, seen; float p[3]; float r[9]; unsigned last; } NobjOwn;
static NobjOwn nobj_own[NOBJ_OWN]; static int nobj_nown, nobj_own_changed;
/* where the game's draw would have its matrix (register reg), for each instance above and each matrix of its kind's record; sorted by x */
typedef struct { float t[3]; int own; uint8_t reg; } NobjAt;
static NobjAt *nobj_at; static int nobj_nat, nobj_cat; static uint8_t nobj_regs[96]; static int nobj_nregs;
static int nobj_at_cmp(const void *a, const void *b) { const float x = ((const NobjAt *)a)->t[0], y = ((const NobjAt *)b)->t[0]; return x < y ? -1 : x > y ? 1 : 0; }
static void nobj_at_build(void) {
    nobj_nat = 0; nobj_nregs = 0;
    for (int e = 0; e < nobj_nown; e++) {
        const NobjOwn *w = &nobj_own[e];
        const NobjSet *s = nobj_set[w->kind];
        for (int j = 0; s && j < s->n; j++)
            for (int k = 0; k < s->rec[j].nrows; k++) {
                const int c = s->rec[j].rows[k];
                float from[3];
                for (int a = 0; a < 3; a++) { memcpy(&from[a], s->rec[j].r.vsu + (c + a) * 16 + 12, 4); from[a] -= s->pos[a]; }
                if (nobj_nat == nobj_cat) { nobj_cat = nobj_cat ? nobj_cat * 2 : 1024; nobj_at = realloc(nobj_at, (size_t)nobj_cat * sizeof *nobj_at); }
                NobjAt *at = &nobj_at[nobj_nat++];
                for (int a = 0; a < 3; a++) at->t[a] = w->r[3 * a] * from[0] + w->r[3 * a + 1] * from[1] + w->r[3 * a + 2] * from[2] + w->p[a];
                at->own = e; at->reg = (uint8_t)c;
                int i = 0; while (i < nobj_nregs && nobj_regs[i] != c) i++;
                if (i == nobj_nregs && nobj_nregs < 96) nobj_regs[nobj_nregs++] = (uint8_t)c;
            }
    }
    if (nobj_nat) qsort(nobj_at, (size_t)nobj_nat, sizeof *nobj_at, nobj_at_cmp);
}
/* a game draw's vertex constants (the top screen): does one of its matrices stand where a record's would, moved to an instance? */
static void nobj_own_check(const uint8_t *vsu) {
    if (!nobj_nat) return;
    const int log = albw_obj_seen_log();
    for (int r = 0; r < nobj_nregs; r++) {
        const int c = nobj_regs[r];
        float now[3];
        for (int a = 0; a < 3; a++) memcpy(&now[a], vsu + (c + a) * 16 + 12, 4);
        int lo = 0, hi = nobj_nat;
        while (lo < hi) { const int mid = (lo + hi) / 2; if (nobj_at[mid].t[0] <= now[0] - .3f) lo = mid + 1; else hi = mid; }
        for (; lo < nobj_nat && nobj_at[lo].t[0] < now[0] + .3f; lo++) {
            const NobjAt *at = &nobj_at[lo];
            if (at->reg != c || fabsf(now[1] - at->t[1]) >= .3f || fabsf(now[2] - at->t[2]) >= .3f) continue;
            NobjOwn *w = &nobj_own[at->own];
            const unsigned f = albw_neighbour_frame();
            if (log && w->last != f) { w->last = f; fprintf(stderr, "pica_vk: obj keep: the game draws kind %d at %.2f %.2f %.2f (frame %u)\n", w->kind, w->p[0], w->p[1], w->p[2], f); }
            if (!w->seen) { w->seen = 1; if (!albw_obj_group(w->kind)) nobj_own_changed = 1; }   /* (OBJMORE's are only hidden: no new plan) */
        }
    }
}
/* 1 when the places changed since the last plan */
static int nobj_dirty(void) { return albw_obj_gen() != nobj_planned || nobj_own_changed; }

/* ---- OBJMORE: the new kinds, instanced, culled by area ---- */
#define NOBJ_INST 32        /* (pica_vsgen.c PICA_VSGEN_INST) */
#define NOBJ_AREAS 256
#define NOBJ_GROUPS 16
typedef struct { int area, own; } NobjMore;                     /* one instance; own: its entry in nobj_own, -1 none, -2 not to be drawn */
typedef struct { NobjRec *rec; int head, first, n, group; } NobjRun;   /* one mesh of a kind: draws head.. of the list, instances first.. */
static NobjMore *nobj_more; static int nobj_nmore, nobj_cmore; static uint8_t *nobj_vis; static int nobj_cvis;
static NobjRun nobj_run[NOBJ_KINDS * 4]; static int nobj_nrun, nobj_more_first;
static float nobj_box[NOBJ_AREAS][6]; static uint8_t nobj_has[NOBJ_AREAS], nobj_in[NOBJ_AREAS];
static struct { unsigned long long lists, draws[NOBJ_GROUPS], shown[NOBJ_GROUPS], total[NOBJ_GROUPS], block_ns, emit_ns, plan_ns, plans, fulls; } nobj_st;
static int nobj_inst_on(void) {
    static int v = -1;
    if (v < 0) {
        const char *e = getenv("PWR_ALBW_OBJ_MORE_INST"); v = !(e && *e == '0');
        VkPhysicalDeviceProperties dp; vkGetPhysicalDeviceProperties(phys, &dp);
        if (dp.limits.maxUniformBufferRange < NOBJ_INST * VS_UBO_SIZE) v = 0;
        fprintf(stderr, "pica_vk: obj more: instanced draws %s (uniform range %u)\n", v ? "on" : "off: one draw an object", dp.limits.maxUniformBufferRange);
    }
    return v;
}
static int nobj_cull_on(void) { static int v = -1; if (v < 0) { const char *e = getenv("PWR_ALBW_OBJ_MORE_CULL"); v = !(e && *e == '0'); } return v; }
/* this list's view: which areas' boxes are wholly beside it (the camera rows: view c3-5, projection c86-89; the draws' clip scale and offset at c125) */
static void nobj_cull(const float (*cam)[4]) {
    float xf[4] = { 1.f, 1.f, 0.f, 0.f };
    if (nobj_nrun) memcpy(xf, nobj_run[0].rec->r.vsu + 125 * 16, 16);
    for (int a = 0; a < NOBJ_AREAS; a++) {
        if (!nobj_has[a]) continue;
        unsigned out = 31u;
        for (int c = 0; c < 8 && out; c++) {
            const float w[4] = { nobj_box[a][c & 1 ? 3 : 0], nobj_box[a][c & 2 ? 4 : 1], nobj_box[a][c & 4 ? 5 : 2], 1.f };
            float v[4] = { 0, 0, 0, 1.f }, clip[4];
            for (int i = 0; i < 3; i++) v[i] = cam[i][0] * w[0] + cam[i][1] * w[1] + cam[i][2] * w[2] + cam[i][3];
            for (int i = 0; i < 4; i++) clip[i] = cam[3 + i][0] * v[0] + cam[3 + i][1] * v[1] + cam[3 + i][2] * v[2] + cam[3 + i][3] * v[3];
            const float x = clip[0] * xf[0] + clip[3] * xf[2], y = clip[1] * xf[1] + clip[3] * xf[3], q = clip[3];
            unsigned o = 0;
            if (x < -q) o |= 1; if (x > q) o |= 2; if (y < -q) o |= 4; if (y > q) o |= 8; if (q <= 0.f) o |= 16;
            out &= o;
        }
        nobj_in[a] = !out || !nobj_cull_on();
    }
    const int keep = albw_obj_keep_on();
    for (int i = 0; i < nobj_nmore; i++) {
        const NobjMore *m = &nobj_more[i];
        nobj_vis[i] = nobj_in[m->area] && m->own != -2 && !(m->own >= 0 && (nobj_own[m->own].seen || !keep));
    }
}
static void nobj_report(void) {
    static double last;
    const double now = now_ms();
    if (now - last < 2000.0 || !nobj_st.lists) return;
    last = now;
    char b[768]; int o = 0; unsigned long long draws = 0;
    for (int g = 1; g < NOBJ_GROUPS; g++) {
        if (!nobj_st.total[g]) continue;
        draws += nobj_st.draws[g];
        o += snprintf(b + o, sizeof b - (size_t)o, " %s %.1f draws %.0f of %.0f,", albw_obj_group_name(g), (double)nobj_st.draws[g] / (double)nobj_st.lists,
                      (double)nobj_st.shown[g] / (double)nobj_st.lists, (double)nobj_st.total[g] / (double)nobj_st.lists);
        if (o > 700) break;
    }
    fprintf(stderr, "pica_vk: obj more: a list (draws, mesh instances in view of all):%s all %.1f draws; this thread %.1f us a list (cull and camera rows %.1f, draws %.1f); %llu new plans (%.0f us each)\n",
            o ? b : " none", (double)draws / (double)nobj_st.lists, (double)(nobj_st.block_ns + nobj_st.emit_ns) / 1e3 / (double)nobj_st.lists,
            (double)nobj_st.block_ns / 1e3 / (double)nobj_st.lists, (double)nobj_st.emit_ns / 1e3 / (double)nobj_st.lists, nobj_st.plans, nobj_st.plans ? (double)nobj_st.plan_ns / 1e3 / (double)nobj_st.plans : 0.0);
    memset(&nobj_st, 0, sizeof nobj_st);
}

/* room for one more draw of the list, its uniforms rec's */
static void nobj_add_draw(NobjRec *o, const float r[9], const float p[3], const float from[3]) {
    if (nn_ndraw == nn_cdraw) { nn_cdraw = nn_cdraw ? nn_cdraw * 2 : 4096; nn_draw_r = realloc(nn_draw_r, (size_t)nn_cdraw * sizeof *nn_draw_r); nn_draw_copy = realloc(nn_draw_copy, (size_t)nn_cdraw * 4); }
    if (nobj_ndraw == nobj_cdraw) { nobj_cdraw = nobj_cdraw ? nobj_cdraw * 2 : 256; nobj_draw = realloc(nobj_draw, (size_t)nobj_cdraw * sizeof *nobj_draw); }
    NobjDraw *w = &nobj_draw[nobj_ndraw++];
    w->rec = o; memcpy(w->r, r, 9 * sizeof *r); memcpy(w->p, p, 3 * sizeof *p); memcpy(w->from, from, 3 * sizeof *from);
    nn_draw_r[nn_ndraw] = &o->r; nn_draw_copy[nn_ndraw++] = 0;
}
static void nobj_fsu(NobjRec *o, int *slot) {
    if (*slot < 0) {
        int f = 0;
        while (f < nn_nfsu && (memcmp(nn_fsu_r[f]->fsu, o->r.fsu, UBO_SIZE) || nn_fsu_r[f]->lights != o->r.lights || memcmp(nn_fsu_r[f]->ldir, o->r.ldir, sizeof o->r.ldir))) f++;
        if (f == nn_nfsu) { if (nn_nfsu == nn_cfsu) { nn_cfsu = nn_cfsu ? nn_cfsu * 2 : 256; nn_fsu_r = realloc(nn_fsu_r, (size_t)nn_cfsu * sizeof *nn_fsu_r); } nn_fsu_r[nn_nfsu++] = &o->r; }
        *slot = f;
    }
    o->r.fsu_u = (uint32_t)*slot;
}
/* at the end of nn_plan: the instances' draws added to the list's, one fragment uniform set a record */
static void nobj_plan(void) {
    const uint64_t t0 = prof_ns();
    nobj_planned = albw_obj_gen();
    nobj_first = nn_ndraw; nobj_ndraw = 0; nobj_nrun = 0; nobj_nmore = 0; nobj_more_first = nn_ndraw;
    memset(nobj_has, 0, sizeof nobj_has);
    if (!nobj_planned) { nobj_nown = 0; nobj_nat = 0; return; }
    static int fsu_of[NOBJ_KINDS][NOBJ_RECS];
    memset(fsu_of, 0xff, sizeof fsu_of);
    static NobjOwn was[NOBJ_OWN];
    const int nwas = nobj_nown; memcpy(was, nobj_own, sizeof(NobjOwn) * (size_t)nwas);
    nobj_nown = 0; nobj_own_changed = 0;
    /* the instances, taken once */
    typedef struct { int kind, own, area; float r[9], p[3]; } In;
    static In *in; static int cin;
    int nin = 0;
    for (;;) {
        if (nin == cin) { cin = cin ? cin * 2 : 512; in = realloc(in, (size_t)cin * sizeof *in); }
        In *x = &in[nin];
        if (!albw_obj_instance(nin, &x->kind, x->r, x->p, &x->own, &x->area)) break;
        nin++;
    }
    /* h82's kinds: as before */
    static int *own_of; static int cown;
    if (nin > cown) { cown = nin * 2; own_of = realloc(own_of, (size_t)cown * sizeof *own_of); }
    for (int i = 0; i < nin; i++) {
        const In *x = &in[i];
        own_of[i] = x->own == 2 ? -2 : -1;
        if (x->kind < 0 || x->kind >= NOBJ_KINDS || !nobj_set[x->kind] || x->own != 1) continue;
        NobjOwn o = { x->kind, 0, { 0 }, { 0 }, 0 };   /* (H80) */
        memcpy(o.r, x->r, sizeof o.r); memcpy(o.p, x->p, sizeof o.p);
        for (int e = 0; e < nwas; e++) if (was[e].kind == x->kind && !memcmp(was[e].p, x->p, sizeof o.p)) { o.seen = was[e].seen; o.last = was[e].last; }
        if (nobj_nown < NOBJ_OWN) { own_of[i] = nobj_nown; nobj_own[nobj_nown++] = o; }
    }
    nobj_at_build();
    for (int i = 0; i < nin; i++) {
        const In *x = &in[i];
        const int kind = x->kind;
        if (kind < 0 || kind >= NOBJ_KINDS || !nobj_set[kind] || albw_obj_group(kind) || x->own == 2) continue;
        if (x->own && ((own_of[i] >= 0 && nobj_own[own_of[i]].seen) || !albw_obj_keep_on())) continue;
        NobjSet *s = nobj_set[kind];
        for (int j = 0; j < s->n; j++) {
            NobjRec *o = &s->rec[j];
            if (!o->nrows) continue;
            nobj_fsu(o, &fsu_of[kind][j]);
            nobj_add_draw(o, x->r, x->p, s->pos);
        }
    }
    nobj_more_first = nn_ndraw;
    /* OBJMORE's kinds: all of a mesh's instances next to one another, in the order of their areas (as given) */
    for (int kind = 0; kind < NOBJ_KINDS; kind++) {
        if (!nobj_set[kind] || !albw_obj_group(kind)) continue;
        NobjSet *s = nobj_set[kind];
        const int first = nobj_nmore;
        for (int i = 0; i < nin; i++) {
            const In *x = &in[i];
            if (x->kind != kind || x->area < 0 || x->area >= NOBJ_AREAS) continue;
            if (nobj_nmore == nobj_cmore) { nobj_cmore = nobj_cmore ? nobj_cmore * 2 : 1024; nobj_more = realloc(nobj_more, (size_t)nobj_cmore * sizeof *nobj_more); }
            nobj_more[nobj_nmore].area = x->area; nobj_more[nobj_nmore++].own = own_of[i];
            float *b = nobj_box[x->area];
            const float lo[3] = { x->p[0] - 6.f, x->p[1] - 2.f, x->p[2] - 6.f }, hi[3] = { x->p[0] + 6.f, x->p[1] + 10.f, x->p[2] + 6.f };
            for (int a = 0; a < 3; a++) {
                if (!nobj_has[x->area] || lo[a] < b[a]) b[a] = lo[a];
                if (!nobj_has[x->area] || hi[a] > b[3 + a]) b[3 + a] = hi[a];
            }
            nobj_has[x->area] = 1;
        }
        if (nobj_nmore == first) continue;
        for (int j = 0; j < s->n && nobj_nrun < NOBJ_KINDS * 4; j++) {
            NobjRec *o = &s->rec[j];
            if (!o->nrows) continue;
            nobj_fsu(o, &fsu_of[kind][j]);
            NobjRun *u = &nobj_run[nobj_nrun++];
            u->rec = o; u->head = nn_ndraw; u->first = first; u->n = nobj_nmore - first; u->group = albw_obj_group(kind) & (NOBJ_GROUPS - 1);
            for (int i = 0; i < nin; i++) if (in[i].kind == kind && in[i].area >= 0 && in[i].area < NOBJ_AREAS) nobj_add_draw(o, in[i].r, in[i].p, s->pos);
        }
    }
    if (nobj_nmore > nobj_cvis) { nobj_cvis = nobj_nmore * 2; nobj_vis = realloc(nobj_vis, (size_t)nobj_cvis); }
    static int told_n = -1;
    if (nobj_more_first - nobj_first != told_n) { told_n = nobj_more_first - nobj_first; fprintf(stderr, "pica_vk: obj all: %d draws of objects a list\n", told_n); }
    static int told_m = -1, told_r = -1;
    if (nobj_nmore != told_m || nobj_nrun != told_r) { told_m = nobj_nmore; told_r = nobj_nrun; fprintf(stderr, "pica_vk: obj more: %d objects of %d meshes, %d mesh instances\n", nobj_nmore, nobj_nrun, nn_ndraw - nobj_more_first); }
    nobj_st.plan_ns += prof_ns() - t0; nobj_st.plans++;
}
/* the runs' instanced pipelines, once their shaders and pipelines are built */
static void nobj_pipes(void) {
    if (!nobj_inst_on()) return;
    for (int i = 0; i < nobj_nrun; i++) {
        NobjRec *o = nobj_run[i].rec;
        if (o->ip || !o->ikey) continue;
        VkShaderModule m = pica_vsgen_by_key(o->ikey);
        if (!m) continue;
        PKey k = o->r.k; k.vs = (uint64_t)(uintptr_t)m;
        Pipe *e = pipe_get(&k, 0, 0);
        if (e && atomic_load_explicit(&e->ready, memory_order_acquire)) o->ip = e->p;
    }
}
/* draw i's vertex uniforms (a copy of its record's): each matrix [A|t] made [R A | R (t - template) + place] */
static void nobj_patch(uint8_t *vsu, int i) {
    if (i < nobj_first || i - nobj_first >= nobj_ndraw) return;
    const NobjDraw *w = &nobj_draw[i - nobj_first];
    for (int k = 0; k < w->rec->nrows; k++) {
        float m[3][4], n[3][4];
        memcpy(m, vsu + w->rec->rows[k] * 16, sizeof m);
        for (int a = 0; a < 3; a++) m[a][3] -= w->from[a];
        for (int a = 0; a < 3; a++) {
            for (int c = 0; c < 4; c++) n[a][c] = w->r[3 * a] * m[0][c] + w->r[3 * a + 1] * m[1][c] + w->r[3 * a + 2] * m[2][c];
            n[a][3] += w->p[a];
        }
        memcpy(vsu + w->rec->rows[k] * 16, n, sizeof n);
    }
}
