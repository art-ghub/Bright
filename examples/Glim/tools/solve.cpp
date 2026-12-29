// Runs the real game code on a Z80 core and searches for keys that finish a room.
// usage: solve image.bin org syms.txt room [seconds] [seed]
#include <algorithm>
#include "z80.h"
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <queue>
#include <random>
#include <string>
#include <unordered_set>
#include <vector>
#include <chrono>
using namespace std;
typedef uint8_t u8;
typedef uint16_t u16;

enum
{
    L = 1,
    R = 2,
    J = 4,
    D = 8,
    W = 16,
    F = 32
};

// The machine: 64K of memory, the keyboard and a frame interrupt.
struct M : z80::z80_cpu<M>
{
    u8 mem[65536];
    long left = 0;
    int keys = 0;
    bool zero = false;
    long total = 0;

    z80::fast_u8 on_read(z80::fast_u16 a)
    {
        return mem[a];
    }

    void on_write(z80::fast_u16 a, z80::fast_u8 n)
    {
        if (a >= 0x4000)
        {
            mem[a] = n;
        }
    }

    void on_tick(unsigned t)
    {
        left -= t;
        total += t;
    }

    z80::fast_u8 on_input(z80::fast_u16 p)
    {
        if (p & 1)
        {
            return 255;
        }
        int r = p >> 8, v = 31;
        // P O
        if (!(r & 0x20))
        {
            if (keys & R)
            {
                v &= ~1;
            }
            if (keys & L)
            {
                v &= ~2;
            }
        }
        // Q
        if (!(r & 0x04))
        {
            if (keys & J)
            {
                v &= ~1;
            }
        }
        // A
        if (!(r & 0x02))
        {
            if (keys & D)
            {
                v &= ~1;
            }
        }
        // M
        if (!(r & 0x80))
        {
            if (keys & W)
            {
                v &= ~4;
            }
        }
        // V
        if (!(r & 0x01))
        {
            if (keys & F)
            {
                v &= ~16;
            }
        }
        if (!(r & 0x10))
        {
            if (zero)
            {
                v &= ~1;
            }
        }
        return v | 0xE0;
    }

    // run until pc is one of the stops; false on timeout
    // Functions that only draw or wait: the search returns from them at once, which makes it about ten times faster.
    bool skip[65536] = {};

    bool until(initializer_list<int> pcs, int frames)
    {
        while (frames > 0)
        {
            while (left > 0)
            {
                on_step();
                int pc = get_pc();
                if (skip[pc])
                {
                    set_pc(mem[get_sp()] | mem[get_sp() + 1] << 8);
                    set_sp(get_sp() + 2);
                    continue;
                }
                for (int s : pcs)
                {
                    if (pc == s)
                    {
                        return true;
                    }
                }
                if (is_halted())
                {
                    total += left;
                    left = 0;
                }
            }
            left += 69888;
            frames--;
            on_handle_active_int();
        }
        return false;
    }
};

map<string, int> S;
static M m;

// Everything needed to continue from a point in the game. Memory is kept as the pages that differ
// from the start of the room, without the picture, which the game never reads back.
struct Regs
{
    z80::fast_u16 bc, de, hl, af, ix, sp, pc, iy, bc2, de2, hl2;
    bool h, i1, i2;
    long left;
};

struct Node
{
    Regs r;
    vector<pair<u8, array<u8, 256>>> pages;
    int parent, act;
    int cell = 0; // the block Glim is in, and whether the gate is open
    float g;
    int steps;
};

static u8 base[65536];

// Save and restore the CPU registers.
Regs getr()
{
    return {m.get_bc(),     m.get_de(),     m.get_hl(),          m.get_af(),   m.get_ix(),   m.get_sp(), m.get_pc(), m.get_iy(),
            m.get_alt_bc(), m.get_alt_de(), m.get_alt_hl(), (bool)m.is_halted(), m.get_iff1(), m.get_iff2(), m.left};
}

void setr(const Regs &r)
{
    m.set_bc(r.bc);
    m.set_de(r.de);
    m.set_hl(r.hl);
    m.set_af(r.af);
    m.set_ix(r.ix);
    m.set_sp(r.sp);
    m.set_pc(r.pc);
    m.set_iy(r.iy);
    m.set_alt_bc(r.bc2);
    m.set_alt_de(r.de2);
    m.set_alt_hl(r.hl2);
    m.set_is_halted(r.h);
    m.set_iff1(r.i1);
    m.set_iff2(r.i2);
    m.left = r.left;
}

// Pages that only hold pictures.
bool gfx(int p)
{
    auto within = [&](int from, int size)
    {
        return p * 256 >= from && p * 256 + 255 < from + size;
    };
    return p < 0x5B || within(S["_acol"], 768) || within(S["_clean"], 5632) || within(S["_work"], 5632);
}

void save(Node &n)
{
    n.r = getr();
    for (int p = 0x40; p < 256; p++)
    {
        if (!gfx(p) && memcmp(m.mem + p * 256, base + p * 256, 256))
        {
            array<u8, 256> a;
            memcpy(a.data(), m.mem + p * 256, 256);
            n.pages.push_back({(u8)p, a});
        }
    }
}

void load(const Node &n)
{
    for (int p = 0x40; p < 256; p++)
    {
        if (!gfx(p))
        {
            memcpy(m.mem + p * 256, base + p * 256, 256);
        }
    }
    for (auto &q : n.pages)
    {
        memcpy(m.mem + q.first * 256, q.second.data(), 256);
    }
    setr(n.r);
}

// Read a variable of the game by name.
int v(const char *s)
{
    return m.mem[S[s]];
}

// Has the key been taken? Then the block of the gate shows the open gate, tile 5.
bool is_open()
{
    return m.mem[S["_things"] + v("_gate")] == 5;
}

int v16(const char *s)
{
    return m.mem[S[s]] | m.mem[S[s] + 1] << 8;
}

struct Act
{
    const char *n;
    vector<pair<int, int>> k;
};

int main(int c, char **a)
{
    FILE *f = fopen(a[1], "rb");
    int org = atoi(a[2]);
    (void)!fread(m.mem + org, 1, 65536 - org, f);
    fclose(f);
    f = fopen("rom48.bin", "rb");
    (void)!fread(m.mem, 1, 16384, f);
    fclose(f);
    f = fopen(a[3], "r");
    int ad;
    char nm[200];
    while (fscanf(f, "%x %199s", &ad, nm) == 2)
    {
        S[nm] = ad;
    }
    fclose(f);
    int room = atoi(a[4]);
    double lim = c > 5 ? atof(a[5]) : 60;
    mt19937 rng(c > 6 ? atoi(a[6]) : 1);
    float weight = c > 7 ? atof(a[7]) : 3;
    m.set_pc(S["start"]);
    m.left = 69888;
    int RK = S["_read_keys"], LL = S["_lose_life"], LR = S["_leave_room"];
    m.zero = true;
    if (!m.until({S["_play_room"]}, 400))
    {
        puts("no start");
        return 2;
    }
    m.zero = false;
    m.mem[S["_room"]] = room;
    if (!m.until({RK}, 400))
    {
        puts("room did not begin");
        return 2;
    }
    memcpy(base, m.mem, 65536);
    for (const char *f : {"_draw_cast_mask_work", "_draw_fx_mask_work", "_draw_tile_set_clean", "_wipe_lines",
                          "_copy_lines", "_copy_colours", "_draw_hud", "_sync"})
    {
        if (!S.count(f))
        {
            printf("the game has no %s\n", f);
            return 2;
        }
        m.skip[S[f]] = true;
    }
    // What the search can do: keys to hold and for how many game steps.
    vector<Act> acts = {{"r4", {{R, 4}}},
                        {"l4", {{L, 4}}},
                        {"r1", {{R, 1}}},
                        {"l1", {{L, 1}}},
                        {"j", {{J, 1}, {0, 14}}},
                        {"jr", {{J | R, 15}}},
                        {"jl", {{J | L, 15}}},
                        {"j7r", {{J, 6}, {R, 9}}},
                        {"j7l", {{J, 6}, {L, 9}}},
                        {"w", {{W, 1}, {0, 5}}},
                        {"dw", {{D | W, 1}, {D, 5}}},
                        {"f", {{F, 1}}},
                        {"wait", {{0, 6}}},
                        {"r8", {{R, 8}}},
                        {"l8", {{L, 8}}},
                        {"d", {{D, 8}}}};
    // cost to go: walk the block grid backwards from the goal; stone blocks the way, bricks cost a little
    auto field = [&](int goal, float *o)
    {
        u8 *mp = m.mem + S["_map"];
        u8 *th = m.mem + S["_things"];
        for (int i = 0; i < 256; i++)
        {
            o[i] = 1e9;
        }
        priority_queue<pair<float, int>, vector<pair<float, int>>, greater<pair<float, int>>> pq;
        o[goal] = 0;
        pq.push({0, goal});
        while (!pq.empty())
        {
            auto [g, i] = pq.top();
            pq.pop();
            if (g > o[i])
            {
                continue;
            }
            auto go = [&](int k, float c)
            {
                if ((k & 15) == 0 || k < 16 || k >= 192 || mp[k] == 1 || th[k] == 14)
                {
                    return;
                }
                c += mp[k] > 1 ? 7 : 0;
                if (g + c < o[k])
                {
                    o[k] = g + c;
                    pq.push({g + c, k});
                }
            };
            go(i - 1, 8);
            go(i + 1, 8);
            go(i + 16, 24);
            go(i - 16, 5);
        }
    }; // moving back down the path = Glim climbing
    auto H = [&]() -> float
    {
        int hx = v("_hx"), hy = v("_hy"), gate = v("_gate"), key = -1;
        static float A[256], B[256];
        int at = (((hy + 8) & 0xf0) | (((hx + 16) & 255) >> 4));
        auto fine = [&](int i)
        {
            int x = ((i << 4) & 255) - 8, y = i & 0xf0;
            float dy = hy - y;
            return abs(hx - x) * .3f + max(0.f, dy);
        };
        if (is_open())
        {
            field(gate, A);
            return A[at] + fine(at);
        }
        for (int i = 16; i < 192; i++)
        {
            if ((m.mem[S["_things"] + i] & 127) == 6)
            {
                key = i;
            }
        }
        field(gate, B);
        field(key, A);
        return A[at] + fine(at) + B[key] + 20;
    };
    // Two positions with the same hash count as the same, so only the first is explored.
    auto hash = [&]()
    {
        uint64_t h = 1469598103934665603ull;
        auto ad = [&](int x)
        {
            h = (h ^ x) * 1099511628211ull;
        };
        ad(v("_hx") >> 2);
        ad(v("_hy") >> 2);
        ad(v("_left"));
        ad(is_open());
        ad(v("_jump") > 0);
        ad(v("_count") >> (weight < 0 ? 3 : 5));
        for (int i = 16; i < 192; i++)
        {
            ad(m.mem[S["_map"] + i]);
        }
        return h;
    };
    // Two ways to search. Best-first always continues from the position with the lowest steps so far + weighted
    // cost to go, and is quick in quiet rooms. With a weight below 0 the search goes forward in time instead: from
    // every 4 steps of the game it keeps the best "beam" positions, a few from each block, so it doesn't get stuck
    // in a corner that looks close to the goal but where an enemy always wins.
    typedef pair<float, int> P;
    int beam = weight < 0 ? (int)-weight : 0;
    map<int, vector<P>> layers;
    vector<int> chosen;
    int used = -1;
    vector<Node> N;
    N.reserve(200000);
    unordered_set<uint64_t> seen;
    priority_queue<P, vector<P>, greater<P>> q;
    Node r0;
    save(r0);
    r0.parent = -1;
    r0.act = -1;
    r0.g = 0;
    r0.steps = 0;
    float h0 = H();
    N.push_back(r0);
    if (beam)
    {
        layers[0].push_back({h0, 0});
    }
    else
    {
        q.push({h0 * weight, 0});
    }
    auto t0 = chrono::steady_clock::now();
    float best = h0;
    long mx = 0;
    while (!q.empty() || !layers.empty() || !chosen.empty())
    {
        double el = chrono::duration<double>(chrono::steady_clock::now() - t0).count();
        if (el > lim)
        {
            break;
        }
        int i;
        if (beam)
        {
            if (chosen.empty())
            {
                auto l = move(layers.begin()->second);
                layers.erase(layers.begin());
                sort(l.begin(), l.end());
                map<int, int> per;
                for (auto &p : l)
                {
                    if ((int)chosen.size() < beam && per[N[p.second].cell]++ < max(2, beam / 12))
                    {
                        chosen.push_back(p.second);
                    }
                    else
                    {
                        N[p.second].pages = {}; // never needed again
                    }
                }
                continue;
            }
            i = chosen.back();
            chosen.pop_back();
            if (used >= 0)
            {
                N[used].pages = {};
            }
            used = i;
        }
        else
        {
            i = q.top().second;
            q.pop();
        }
        for (int k = 0; k < (int)acts.size(); k++)
        {
            if (acts[k].n[0] == 'f' && !(
                                           [&]
                                           {
                                               load(N[i]);
                                               return v("_oil") > 0;
                                           }()))
            {
                continue;
            }
            load(N[i]);
            int st = 0;
            int ev = 0;
            for (auto &kk : acts[k].k)
            {
                m.keys = kk.first;
                for (int s = 0; s < kk.second && !ev; s++)
                {
                    long t = m.total;
                    // leave the breakpoint, then run to the next step
                    m.on_step();
                    if (!m.until({RK, LL, LR}, 60))
                    {
                        printf("HANG room %d node %d act %s pc %04x\n", room, i, acts[k].n, (int)m.get_pc());
                        return 3;
                    }
                    st++;
                    mx = max(mx, m.total - t);
                    int pc = m.get_pc();
                    if (pc == LL)
                    {
                        ev = 1;
                    }
                    if (pc == LR)
                    {
                        ev = 2;
                    }
                }
                if (ev)
                {
                    break;
                }
            }
            if (ev == 1)
            {
                continue;
            }
            Node n;
            n.parent = i;
            n.act = k;
            n.steps = N[i].steps + st;
            n.g = N[i].g + st + (acts[k].n[0] == 'w' || acts[k].n[0] == 'd' ? 6 : 0);
            if (ev == 2)
            {
                vector<int> path;
                int s = n.steps;
                path.push_back(k);
                for (int j = i; j > 0; j = N[j].parent)
                {
                    path.push_back(N[j].act);
                }
                printf("OK room %d steps %d time %d nodes %zu %.0fs maxstep %ldT keys", room, s, v16("_time"),
                       N.size(), el, mx);
                for (int j = path.size() - 1; j >= 0; j--)
                {
                    printf(" %s", acts[path[j]].n);
                }
                puts("");
                return 0;
            }
            uint64_t hh = hash();
            if (!seen.insert(hh).second)
            {
                continue;
            }
            float h = H();
            if (h < best)
            {
                best = h;
            }
            save(n);
            N.push_back(n);
            float noise = (rng() % 100) * .01f;
            if (beam)
            {
                N.back().cell = (v("_hy") + 8 >> 4) * 16 + (v("_hx") + 8 >> 4) + 256 * is_open();
                layers[n.steps / 4].push_back({h + noise * 8, (int)N.size() - 1});
            }
            else
            {
                q.push({n.g + h * weight + noise, (int)N.size() - 1});
            }
            if (N.size() > (beam ? 3000000 : 190000))
            {
                puts("too many nodes");
                return 1;
            }
        }
    }
    printf("FAIL room %d nodes %zu best %.0f of %.0f\n", room, N.size(), best, h0);
    return 1;
}
