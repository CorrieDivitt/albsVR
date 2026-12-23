// OBJAB: what the renderer asks of objects_nb.inc (../pica_vk_objects.inc). Part of neighbours.cpp, outside its namespace. No code taken from elsewhere.

// va in the template model's memory: its kind, the template's serial number and where the model stands
extern "C" int albw_obj_template(uint32_t va, int* kind, uint32_t* serial, float pos[3], char* name, size_t n) {
    if (va < kNobjBase || va >= kNobjBase + kNobjSize) return 0;
    std::lock_guard<std::mutex> g(nobj_lock);
    if (va < nobj_tmpl.lo || va >= nobj_tmpl.hi || nobj_tmpl.kind < 0) return 0;
    *kind = nobj_tmpl.kind; *serial = nobj_tmpl.serial;
    std::memcpy(pos, nobj_tmpl.pos, sizeof nobj_tmpl.pos);
    std::snprintf(name, n, "%s", kNobjKinds[nobj_tmpl.kind].name);
    return 1;
}
// ... the renderer's records of it so far
extern "C" void albw_obj_recorded(uint32_t serial, int n) {
    std::lock_guard<std::mutex> g(nobj_lock);
    if (serial == nobj_tmpl.serial) nobj_tmpl.got = n;
}
// the places to draw: a number that changes when they do (0 while the neighbours are not being looked after)
extern "C" uint32_t albw_obj_gen(void) { return frame_no - nn_ran.load() <= 5 ? nobj_gen.load() : 0u; }
// ... instance i: its kind, turn (rows), place, and whether the game has its area now (H80); 0 past the last
extern "C" int albw_obj_keep_on(void) { return ObjKeepOn(); }
extern "C" int albw_obj_seen_log(void) { return ObjSeenLog(); }
extern "C" int albw_obj_group(int kind) { return kind >= 0 && kind < kNobjN ? kNobjKinds[kind].group : 0; }   // (OBJMORE: 0 = h82's kinds)
extern "C" const char* albw_obj_group_name(int group) { return group >= 0 && group < kGrpN ? kGrpName[group] : "?"; }
extern "C" int albw_obj_instance(int i, int* kind, float r[9], float p[3], int* own, int* area) {
    std::lock_guard<std::mutex> g(nobj_lock);
    if (i < 0 || i >= static_cast<int>(nobj_inst.size())) return 0;
    *kind = nobj_inst[i].kind;
    *own = nobj_inst[i].own;
    *area = nobj_inst[i].area;
    std::memcpy(r, nobj_inst[i].r, sizeof nobj_inst[i].r);
    std::memcpy(p, nobj_inst[i].p, sizeof nobj_inst[i].p);
    return 1;
}
