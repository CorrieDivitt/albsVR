// TREEFILL (2026-12-22): what the renderers ask (tree_fill_nb.inc has the data). Part of neighbours.cpp, outside its namespace. No code taken from elsewhere.
// pica_vk_native_fill.inc: the fill mesh, once made
extern "C" int albw_tf_data(const uint8_t** verts, uint32_t* vbytes, const uint32_t** idx, uint32_t* nidx, uint32_t* stride) {
    if (areas_state.load() != 2 || !tf.ready) return 0;
    *verts = tf.verts.data(); *vbytes = static_cast<uint32_t>(tf.verts.size()); *idx = tf.idx.data(); *nidx = static_cast<uint32_t>(tf.idx.size()); *stride = tf.stride;
    return 1;
}
// ... a slot: 0 not Hyrule's (or nothing to fill); 1 Hyrule; 2 and its tree mesh has the copied tree's vertex format, at tree_vb..tree_end
extern "C" int albw_tf_slot(int slot, uint32_t* tree_vb, uint32_t* tree_end) {
    if (slot < 0 || slot >= 64 || areas_state.load() != 2 || !tf.ready) return 0;
    const SlotRec s = ReadSlot(slot);
    if (s.area < 0 || s.area >= static_cast<int>(areas.size()) || areas[s.area].course != 0) return 0;
    *tree_vb = rd32(TreesAddr(slot)); *tree_end = rd32(TreesAddr(slot) + 4);
    return s.area < static_cast<int>(tf.area_ok.size()) && tf.area_ok[s.area] && *tree_vb ? 2 : 1;
}
// pica_sw.c (PWR_ALBW_TREE_SKIP=1): an indexed triangle list of the game's own, idx its vertex numbers, vb/stride its vertex buffer: the triangles of the
// listed trees taken out of idx (only while a next-door copy is loaded); the new count. The game's memory is only read.
extern "C" uint32_t albw_tree_skip(uint32_t* idx, uint32_t n, uint32_t vb, uint32_t stride) {
    if (!TreeSkipOn() || areas_state.load() != 2 || !tf.skip_ready || !vb) return n;
    for (TsMesh& s : tf.skip) {
        if (s.stride != stride || !k_region_state(vb) || !k_region_state(vb + (s.last + 1) * stride - 1)) continue;
        size_t k = 0;
        while (k < s.verts.size() && !std::memcmp(g_mem + vb + s.verts[k] * stride, &s.bytes[k * stride], stride)) k++;
        if (k != s.verts.size()) continue;
        bool land = false;
        for (int i = 0; i < kSlots && !land; i++) land = ReadSlot(i).area >= 0;
        if (!land) return n;
        uint32_t out = 0;
        for (uint32_t t = 0; t + 2 < n; t += 3) {
            const uint32_t a = idx[t], b = idx[t + 1], c = idx[t + 2];
            if (a < s.drop.size() && b < s.drop.size() && c < s.drop.size() && s.drop[a] && s.drop[b] && s.drop[c]) continue;
            idx[out] = a; idx[out + 1] = b; idx[out + 2] = c; out += 3;
        }
        if (out != n - n % 3 && !s.told) { s.told = true; std::fprintf(stderr, "albw: tree skip: %s: %u of %u triangles left out of a draw of %u indices (the mesh has %u; vertex buffer %08x, frame %u)\n", s.what.c_str(), (n - out) / 3, s.triangles, n, s.indices, vb, frame_no); }
        n = out;
    }
    return n;
}
