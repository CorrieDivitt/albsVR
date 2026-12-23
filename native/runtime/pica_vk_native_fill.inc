/* TREEFILL (2026-12-22): PWR_ALBW_TREE_FILL=1. Part of pica_vk.c (included in pica_vk_native.inc, before nn_plan). The game-thread side and the mesh
   are in albw/tree_fill_nb.inc. No code taken from elsewhere.
   The fill mesh is drawn with the state of a recorded tree draw of a copy (its shader, uniforms, texture, light and fog tables, depth), only the
   vertex and index bytes ours and the model's move zero (our points are world places). Drawn while some Hyrule copy is live. */
extern int albw_tf_data(const uint8_t **verts, uint32_t *vbytes, const uint32_t **idx, uint32_t *nidx, uint32_t *stride);
extern int albw_tf_slot(int slot, uint32_t *tree_vb, uint32_t *tree_end);

#define NN_NFILL 4
static NnRec nn_fill_r[NN_NFILL]; static int nn_nfill, nn_fill_slot; static uint32_t nn_fill_stamp;

/* a draw being recorded: is its vertex data a tree mesh that the fill can borrow the state of */
static uint32_t nn_fill_tree_vb(int slot, const NbLd *ld) {
    uint32_t vb, end;
    if (albw_tf_slot(slot, &vb, &end) != 2) return 0;
    for (int l = 0; l < 12; l++) if (ld[l].used && ld[l].src >= (vb & ~3u) && ld[l].src < end) return vb;
    return 0;
}
/* the record t turned into the fill's: 0 when it is not as expected */
static int nn_fill_make(NnRec *f, const NnRec *t) {
    const uint8_t *verts; const uint32_t *idx; uint32_t vbytes, nidx, stride;
    if (!albw_tf_data(&verts, &vbytes, &idx, &nidx, &stride)) return 0;
    *f = *t; f->vshadow = NULL; f->ishadow = NULL; f->seen = ~0u; f->tree_vb = 0;
    for (int a = 0; a < 3; a++) {   /* c25-c27, the model's place: no turn (checked), no move */
        float m[4]; memcpy(m, f->vsu + (25 + a) * 16, 16);
        for (int c = 0; c < 3; c++) if (fabsf(m[c] - (a == c ? 1.f : 0.f)) > 1e-4f) { static int told; if (!told++) fprintf(stderr, "pica_vk: native: tree fill: the tree draw's model matrix is not a plain move (c%d %g %g %g %g): not drawn\n", 25 + a, m[0], m[1], m[2], m[3]); return 0; }
        const float zero = 0.f; memcpy(f->vsu + (25 + a) * 16 + 12, &zero, 4);
    }
    uint32_t *fa = (uint32_t *)(f->vsu + 101 * 16);
    for (int a = 0; a < 12; a++) {
        uint32_t *w = fa + 4 * a;
        if (!(w[2] & 0x100u)) continue;   /* (a fixed attribute) */
        int l = 0; while (l < 12 && !(t->ld[l].used && w[0] >= t->ld[l].roff && w[0] < t->ld[l].roff + t->ld[l].len)) l++;
        if (l == 12 || w[1] != stride) { static int told; if (!told++) fprintf(stderr, "pica_vk: native: tree fill: attribute %d of the tree draw is not as expected (stride %u): not drawn\n", a, w[1]); return 0; }
        w[0] = (t->ld[l].src + (w[0] - t->ld[l].roff) - t->tree_vb) % stride;
    }
    f->voff = nn_put(verts, vbytes); f->ioff = nn_put(idx, (VkDeviceSize)nidx * 4);
    f->asize = vbytes; f->nidx = nidx; f->nvlist = vbytes / stride;
    return f->voff != UINT64_MAX && f->ioff != UINT64_MAX;
}
/* at the end of nn_plan: the fill's draws added to the list's */
static void nn_fill_plan(const uint32_t live[2]) {
    int hyrule = 0;
    for (int i = 0; i < nn_nset; i++) { uint32_t vb, end; if ((live[i >> 5] >> (i & 31) & 1) && albw_tf_slot(nn_set[i].slot, &vb, &end)) hyrule = 1; }
    if (!hyrule) return;
    if (!nn_nfill || !albw_nn_live(nn_fill_slot, nn_fill_stamp)) {   /* (the record it was made from is gone: another; none now: the old one stays, its data is ours) */
        int best = -1, best_own = -1;
        for (int i = 0; i < nn_nset && best_own < 1; i++) {
            if (!(live[i >> 5] >> (i & 31) & 1)) continue;
            for (int j = 0; j < nn_set[i].n; j++) if (nn_set[i].r[j].tree_vb && nn_set[i].r[j].own > best_own) { best = i; best_own = nn_set[i].r[j].own; }
        }
        if (best >= 0) {
            const NnSet *s = &nn_set[best];
            int n = 0;
            for (int j = 0; j < s->n && n < NN_NFILL; j++) if (s->r[j].tree_vb && nn_fill_make(&nn_fill_r[n], &s->r[j])) n++;
            if (n) {
                nn_nfill = n; nn_fill_slot = s->slot; nn_fill_stamp = s->stamp;
                static int told; if (told++ < 40) fprintf(stderr, "pica_vk: native: tree fill: drawn as %d draw(s) of %u indices, state of %s's trees (slot %d, own light tables %d, blended %d)\n", n, nn_fill_r[0].nidx, s->name, s->slot, nn_fill_r[0].own, nn_fill_r[0].blended);
            }
        }
    }
    for (int k = 0; k < nn_nfill; k++) {
        NnRec *r = &nn_fill_r[k];
        if (nn_ndraw == nn_cdraw) { nn_cdraw = nn_cdraw ? nn_cdraw * 2 : 4096; nn_draw_r = realloc(nn_draw_r, (size_t)nn_cdraw * sizeof *nn_draw_r); nn_draw_copy = realloc(nn_draw_copy, (size_t)nn_cdraw * 4); }
        nn_draw_r[nn_ndraw] = r; nn_draw_copy[nn_ndraw++] = 0;
        int f = 0;
        while (f < nn_nfsu && (memcmp(nn_fsu_r[f]->fsu, r->fsu, UBO_SIZE) || nn_fsu_r[f]->lights != r->lights || memcmp(nn_fsu_r[f]->ldir, r->ldir, sizeof r->ldir))) f++;
        if (f == nn_nfsu) { if (nn_nfsu == nn_cfsu) { nn_cfsu = nn_cfsu ? nn_cfsu * 2 : 256; nn_fsu_r = realloc(nn_fsu_r, (size_t)nn_cfsu * sizeof *nn_fsu_r); } nn_fsu_r[nn_nfsu++] = r; }
        r->fsu_u = (uint32_t)f;
    }
}
