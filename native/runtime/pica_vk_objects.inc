/* OBJAB (2026-12-23): PWR_ALBW_OBJ_ALL, the renderer's side (the game's side: albw/objects_nb.inc). Part of pica_vk.c (included in pica_vk_native.inc, before
   nn_plan). No code taken from elsewhere.
   A template model's draws are recorded as a copy's land is (nn_record). Every vertex uniform matrix whose translation is the template's place is moved to each
   instance's place: all other inputs are the record's, with the list's camera and light directions as for the land. */
extern int albw_obj_template(uint32_t va, int *kind, uint32_t *serial, float pos[3], char *name, size_t n);
extern void albw_obj_recorded(uint32_t serial, int n);
extern uint32_t albw_obj_gen(void);
extern int albw_obj_instance(int i, int *kind, float r[9], float p[3], int *own);
extern int albw_obj_keep_on(void);
extern int albw_obj_seen_log(void);
extern unsigned albw_neighbour_frame(void);

#define NOBJ_KINDS 32
#define NOBJ_RECS 24
#define NOBJ_ROWS 40
typedef struct { NnRec r; uint8_t rows[NOBJ_ROWS]; int nrows; } NobjRec;   /* rows: the first register of each matrix (3 rows) to move */
typedef struct { uint32_t serial; int n; float pos[3]; NobjRec rec[NOBJ_RECS]; } NobjSet;
static NobjSet *nobj_set[NOBJ_KINDS];
typedef struct { const NobjRec *rec; float r[9], p[3], from[3]; } NobjDraw;
static NobjDraw *nobj_draw; static int nobj_ndraw, nobj_cdraw, nobj_first;
static uint32_t nobj_planned;

/* a game draw of the list in hand: 1 when it is the template's */
static int nobj_take(const NnDraw *d, uint32_t va) {
    int kind; uint32_t serial; float pos[3]; char name[40];
    if (!albw_obj_template(va, &kind, &serial, pos, name, sizeof name)) return 0;
    if (kind < 0 || kind >= NOBJ_KINDS || !nl.donor || cur_c->w != 240 || cur_c->h != 400) return 1;
    NobjSet *s = nobj_set[kind];
    if (!s) s = nobj_set[kind] = calloc(1, sizeof *s);
    if (s->serial != serial) { s->serial = serial; s->n = 0; memcpy(s->pos, pos, sizeof pos); nn_gen++; }
    uint32_t key[4]; nn_key(key); key[3] = nn_occurrence(key);
    for (int i = 0; i < s->n; i++) if (!memcmp(s->rec[i].r.key, key, 16)) return 1;
    if (s->n == NOBJ_RECS) return 1;
    static NnSet as; as.slot = -1; snprintf(as.name, sizeof as.name, "%s", name);
    NobjRec *o = &s->rec[s->n];
    const int why = nn_record(&o->r, &as, key, d);
    if (why) { static int told; if (told++ < 20) fprintf(stderr, "pica_vk: obj all: %s: a draw of %u indices not recorded yet (%s)\n", name, d->nidx, nn_why_name[why]); return 1; }
    o->nrows = 0;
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
    s->n++; nn_gen++;
    albw_obj_recorded(serial, s->n);
    return 1;
}
/* H80 (PWR_ALBW_OBJ_KEEP): the instances of an area the game has just taken over: ours until the game draws its own there */
#define NOBJ_OWN 128
typedef struct { int kind, seen; float r[9], p[3]; unsigned last; } NobjOwn;
static NobjOwn nobj_own[NOBJ_OWN]; static int nobj_nown, nobj_own_changed;
/* a game draw's vertex constants (the top screen): does one of its matrices stand where a record's would, moved to that instance? */
static void nobj_own_check(const uint8_t *vsu) {
    if (!nobj_nown) return;
    const int log = albw_obj_seen_log();
    for (int e = 0; e < nobj_nown; e++) {
        NobjOwn *w = &nobj_own[e];
        if ((w->seen && !log) || w->kind < 0 || w->kind >= NOBJ_KINDS || !nobj_set[w->kind]) continue;
        const NobjSet *s = nobj_set[w->kind];
        int hit = 0;
        for (int j = 0; j < s->n && !hit; j++)
            for (int k = 0; k < s->rec[j].nrows && !hit; k++) {
                const int c = s->rec[j].rows[k];
                float from[3], now[3];
                for (int a = 0; a < 3; a++) { memcpy(&from[a], s->rec[j].r.vsu + (c + a) * 16 + 12, 4); memcpy(&now[a], vsu + (c + a) * 16 + 12, 4); from[a] -= s->pos[a]; }
                int ok = 1;
                for (int a = 0; a < 3 && ok; a++) ok = fabsf(now[a] - (w->r[3 * a] * from[0] + w->r[3 * a + 1] * from[1] + w->r[3 * a + 2] * from[2] + w->p[a])) < .3f;
                hit = ok;
            }
        if (!hit) continue;
        const unsigned f = albw_neighbour_frame();
        if (log && w->last != f) { w->last = f; fprintf(stderr, "pica_vk: obj keep: the game draws kind %d at %.2f %.2f %.2f (frame %u)\n", w->kind, w->p[0], w->p[1], w->p[2], f); }
        if (!w->seen) { w->seen = 1; nobj_own_changed = 1; }
    }
}
/* 1 when the places changed since the last plan */
static int nobj_dirty(void) { return albw_obj_gen() != nobj_planned || nobj_own_changed; }
/* at the end of nn_plan: the instances' draws added to the list's, one fragment uniform set a record */
static void nobj_plan(void) {
    nobj_planned = albw_obj_gen();
    nobj_first = nn_ndraw; nobj_ndraw = 0;
    if (!nobj_planned) return;
    static int fsu_of[NOBJ_KINDS][NOBJ_RECS];
    memset(fsu_of, 0xff, sizeof fsu_of);
    int kind, own; float r[9], p[3];
    static NobjOwn was[NOBJ_OWN];
    const int nwas = nobj_nown; memcpy(was, nobj_own, sizeof(NobjOwn) * (size_t)nwas);
    nobj_nown = 0; nobj_own_changed = 0;
    for (int i = 0; albw_obj_instance(i, &kind, r, p, &own); i++) {
        if (kind < 0 || kind >= NOBJ_KINDS || !nobj_set[kind]) continue;
        if (own == 2) continue;
        if (own) {   /* (H80) */
            NobjOwn o = { kind, 0, { 0 }, { 0 }, 0 };
            memcpy(o.r, r, sizeof o.r); memcpy(o.p, p, sizeof o.p);
            for (int e = 0; e < nwas; e++) if (was[e].kind == kind && !memcmp(was[e].p, p, sizeof o.p)) { o.seen = was[e].seen; o.last = was[e].last; }
            if (nobj_nown < NOBJ_OWN) nobj_own[nobj_nown++] = o;
            if (o.seen || !albw_obj_keep_on()) continue;
        }
        NobjSet *s = nobj_set[kind];
        for (int j = 0; j < s->n; j++) {
            NobjRec *o = &s->rec[j];
            if (!o->nrows) continue;
            if (nn_ndraw == nn_cdraw) { nn_cdraw = nn_cdraw ? nn_cdraw * 2 : 4096; nn_draw_r = realloc(nn_draw_r, (size_t)nn_cdraw * sizeof *nn_draw_r); nn_draw_copy = realloc(nn_draw_copy, (size_t)nn_cdraw * 4); }
            if (nobj_ndraw == nobj_cdraw) { nobj_cdraw = nobj_cdraw ? nobj_cdraw * 2 : 256; nobj_draw = realloc(nobj_draw, (size_t)nobj_cdraw * sizeof *nobj_draw); }
            if (fsu_of[kind][j] < 0) {
                int f = 0;
                while (f < nn_nfsu && (memcmp(nn_fsu_r[f]->fsu, o->r.fsu, UBO_SIZE) || nn_fsu_r[f]->lights != o->r.lights || memcmp(nn_fsu_r[f]->ldir, o->r.ldir, sizeof o->r.ldir))) f++;
                if (f == nn_nfsu) { if (nn_nfsu == nn_cfsu) { nn_cfsu = nn_cfsu ? nn_cfsu * 2 : 256; nn_fsu_r = realloc(nn_fsu_r, (size_t)nn_cfsu * sizeof *nn_fsu_r); } nn_fsu_r[nn_nfsu++] = &o->r; }
                fsu_of[kind][j] = f;
            }
            o->r.fsu_u = (uint32_t)fsu_of[kind][j];
            NobjDraw *w = &nobj_draw[nobj_ndraw++];
            w->rec = o; memcpy(w->r, r, sizeof r); memcpy(w->p, p, sizeof p); memcpy(w->from, s->pos, sizeof s->pos);
            nn_draw_r[nn_ndraw] = &o->r; nn_draw_copy[nn_ndraw++] = 0;
        }
    }
    static int told_n = -1;
    if (nobj_ndraw != told_n) { told_n = nobj_ndraw; fprintf(stderr, "pica_vk: obj all: %d draws of objects a list\n", nobj_ndraw); }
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
