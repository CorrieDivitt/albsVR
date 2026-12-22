// PWR_ALBW_VR_HUD_PANES=1 (default off; log only, nothing is drawn differently): which HUD pane (L_Heart_05 ...) each HUD draw belongs to.
// The game's layout drawer (nw::lyt, vtable slots) draws each pane through three functions (USA 0x400C80 TextBox, 0x400AB4, 0x400748; r0 drawer, r1 the command
// buffer's write pointer, r2 the pane, r3 draw info). Each hook walks the parent chain (pane +0x0C) from r2 up to the first pane named L_* (else the first N_*; the first N_ alone was N_State_00 for all ten hearts)
// and records {r1 -> that name}. (the first pane starting with L_ or N_ gave N_State_00 for every heart, so L_ wins over N_)
// to the next record; cleared at the start of a list). pica_vk.c's vrh_decide counts each mapped HUD draw for the current pane (albw_hud_pane_draw).
// Pane layout (pane +0x0C parent, +0x80 name) as albw-pc-recomp runtime/albw/albw_hud_panes.cpp (6cf1b2f, GPL-3.0) has it; the code here is written for this runtime.
// Plan and addresses: research\evidence\HUD4\README.md.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>
#include "cpu.h"
#include "release.h"

extern "C" uint32_t k_region_state(uint32_t addr);

namespace {

struct Rec { int name; uint32_t id; bool hit; };
std::mutex lk;
std::unordered_map<uint32_t, Rec> recs;          // (lk) command address -> record
std::vector<std::string> names;                  // (lk) interned
std::vector<unsigned> name_draws, name_recs;     // (lk) mapped draws / records this second
std::atomic<uint8_t> bits[1 << 16];              // a hit here -> look in the map
uint32_t seq = 0;                                // (lk)
unsigned made = 0, matched = 0, nopane_draws = 0, total_draws = 0, replay_draws = 0, unnamed_recs = 0;   // (lk) this second
int installed = 0, wanted = 0;
std::atomic<double> last_log{0.0};
thread_local int cur = -1;                       // the current pane (name index), -1 none
const char* kNone = "(no L_/N_ ancestor)";

double Now() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
bool Ok(uint32_t a, uint32_t n) { return a >= 0x00100000u && k_region_state(a) && k_region_state(a + n - 1); }
int Intern(const std::string& s) {   // (lk)
    for (size_t i = 0; i < names.size(); i++) if (names[i] == s) return static_cast<int>(i);
    names.push_back(s); name_draws.push_back(0); name_recs.push_back(0);
    return static_cast<int>(names.size()) - 1;
}
std::string PaneName(uint32_t pane) {
    if (!Ok(pane + 0x80, 24)) return "";
    char b[25]; std::memcpy(b, g_mem + pane + 0x80, 24); b[24] = 0;
    for (int i = 0; i < 24 && b[i]; i++) if (static_cast<unsigned char>(b[i]) < 32 || static_cast<unsigned char>(b[i]) > 126) return "";
    return b;
}
void Tick() {
    const double now = Now();
    double l = last_log.load();
    if (now - l < 1.0 || !last_log.compare_exchange_strong(l, now)) return;
    std::lock_guard<std::mutex> g(lk);
    if (l == 0.0) { made = matched = nopane_draws = total_draws = replay_draws = unnamed_recs = 0; std::fill(name_draws.begin(), name_draws.end(), 0u); std::fill(name_recs.begin(), name_recs.end(), 0u); return; }
    std::vector<std::pair<unsigned, int>> v;
    for (size_t i = 0; i < names.size(); i++) if (name_draws[i]) v.push_back({name_draws[i], static_cast<int>(i)});
    std::sort(v.rbegin(), v.rend());
    std::string s, r;
    { std::vector<std::pair<unsigned, int>> w; for (size_t i = 0; i < names.size(); i++) if (name_recs[i]) w.push_back({name_recs[i], static_cast<int>(i)}); std::sort(w.rbegin(), w.rend());
      for (size_t i = 0; i < w.size() && i < 40; i++) r += " " + names[w[i].second] + ":" + std::to_string(w[i].first); }
    for (size_t i = 0; i < v.size() && i < 30; i++) s += " " + names[v[i].second] + ":" + std::to_string(v[i].first);
    std::fprintf(stderr, "hud panes: hooks %d/%d installed, records made %u (%u with no L_/N_ ancestor), matched %u (%.0f%%), mapped HUD draws %u (%u with no pane, %u of them in replays); panes:%s; records by pane:%s\n",
                 installed, wanted, made, unnamed_recs, matched, made ? 100.0 * matched / made : 0.0, total_draws, nopane_draws, replay_draws, s.empty() ? " none" : s.c_str(), r.c_str());
    made = matched = nopane_draws = total_draws = replay_draws = unnamed_recs = 0;
    std::fill(name_draws.begin(), name_draws.end(), 0u); std::fill(name_recs.begin(), name_recs.end(), 0u);
}

void PaneHook(CPU* c) {   // at the entry of a pane's draw function: r1 the command pointer, r2 the pane
    const uint32_t cmd = c->r[1];
    uint32_t pane = c->r[2];
    std::string found, chain, first_n, prev;
    for (int depth = 0; depth < 32 && Ok(pane, 0x90); depth++) {
        const std::string n = PaneName(pane);
        if (chain.size() < 300) chain += (chain.empty() ? "" : " < ") + (n.empty() ? std::string("?") : n);
        if (n.size() > 2 && n[1] == '_' && n[0] == 'L') { found = prev.empty() ? n : n + ">" + prev; break; }   // the first L_ (a layout part: L_Heart_05) up the chain
        if (n.size() > 2 && n[1] == '_' && n[0] == 'N' && first_n.empty()) first_n = n;   // else the first N_
        prev = n; pane = rd32(pane + 0x0C);
    }
    if (found.empty()) found = first_n;
    {
        std::lock_guard<std::mutex> g(lk);
        const int idx = Intern(found.empty() ? kNone : found);
        static std::vector<std::string> told; if (told.size() < 150 && std::find(told.begin(), told.end(), chain) == told.end()) { told.push_back(chain); std::fprintf(stderr, "hud panes: chain (drawn pane first, root last): %s [r1 %08x r2 %08x]\n", chain.c_str(), cmd, c->r[2]); }
        if (found.empty()) unnamed_recs++;
        if (recs.size() > 30000) { recs.clear(); for (auto& b : bits) b.store(0, std::memory_order_relaxed); }
        recs[cmd] = Rec{idx, ++seq, false};
        name_recs[idx]++;
        made++;
    }
    bits[(cmd >> 2) & 0xFFFF].store(1, std::memory_order_relaxed);
    Tick();
}

}  // namespace

extern "C" int albw_hud_panes_on(void) {
    static const int v = [] { const char* e = std::getenv("PWR_ALBW_VR_HUD_PANES"); return e && *e == '1' ? 1 : 0; }();
    return v;
}
extern "C" void albw_hud_panes_install(void) {
    if (!albw_hud_panes_on()) return;
    static const uint32_t fns[] = {0x00400C80u, 0x00400AB4u, 0x00400748u};
    for (const uint32_t usa : fns) {
        wanted++;
        const uint32_t f = Rel(usa);
        const int ok = rt_has_code(f) && rt_add_call_hook(f, PaneHook);
        installed += ok;
        std::fprintf(stderr, "hud panes: hook on USA %08X (%08X): %s\n", usa, f, ok ? "installed" : "FAILED (no code there or the 64-hook table is full)");
    }
    std::fprintf(stderr, "hud panes: PWR_ALBW_VR_HUD_PANES=1: log only, nothing is drawn differently\n");
}
extern "C" void albw_hud_pane_reset(void) { cur = -1; }   // pica.c: a list starts
// pica.c: the parser is at command address va
extern "C" void albw_hud_pane_check(uint32_t va) {
    if (!bits[(va >> 2) & 0xFFFF].load(std::memory_order_relaxed)) return;
    std::lock_guard<std::mutex> g(lk);
    const auto it = recs.find(va);
    if (it == recs.end()) return;
    cur = it->second.name;
    if (!it->second.hit) { it->second.hit = true; matched++; }
}
// pica_vk.c: a HUD draw was mapped onto the panel
extern "C" void albw_hud_pane_draw(int replaying) {
    {
        std::lock_guard<std::mutex> g(lk);
        total_draws++;
        if (replaying) replay_draws++;
        if (cur < 0 || cur >= static_cast<int>(names.size()) || names[cur] == kNone) nopane_draws++;
        if (cur >= 0 && cur < static_cast<int>(name_draws.size())) name_draws[cur]++;
    }
    Tick();
}
