// Demo3D for Bevel OS: a spinning, lit 3D object over a starfield, drawn in software into the
// app's canvas. Flat-shaded triangles, painter's algorithm, light dithered across a colour ramp
// with a 4x4 ordered pattern so 64 colours look like smooth shading.
// Keys: Space or Enter next object (torus, cube, gem), C next colour ramp, P pause, Esc leaves.
// Mouse: click to change object. On the Fri3d badge: Y (Enter) changes object, X (Esc) leaves.
// Sized for the badge's 296x240 panel. Needs no maths library: sine comes from a small table.
#include "bevel.h"

#define CW 288
#define CH 186
#define MAXV 200
#define MAXT 400
#define NSTARS 70

static const bevel_api_t *os;
static uint8_t *px;
static int pw, ph;

// ---------------------------------------------------------------- maths
#define TAB 1024
static float s_sin[TAB];
static float fsin(float a) { int i = (int)(a * (TAB / 6.2831853f)) & (TAB - 1); return s_sin[i]; }
static float fcos(float a) { return fsin(a + 1.5707963f); }
static void build_sin(void)
{
    // one quarter by Taylor series (accurate to ~1e-6 on [0, pi/2]), the rest by symmetry
    for (int i = 0; i <= TAB / 4; i++) {
        float x = i * (6.2831853f / TAB), x2 = x * x;
        float v = x * (1 - x2 / 6 * (1 - x2 / 20 * (1 - x2 / 42 * (1 - x2 / 72))));
        s_sin[i] = v;
        s_sin[TAB / 2 - i] = v;
        s_sin[(TAB / 2 + i) & (TAB - 1)] = -v;
        s_sin[(TAB - i) & (TAB - 1)] = -v;
    }
}
static float fsqrt(float v)
{
    if (v <= 0) return 0;
    float r = v > 1 ? v : 1;
    for (int i = 0; i < 12; i++) r = 0.5f * (r + v / r);
    return r;
}

// ---------------------------------------------------------------- mesh
typedef struct { float x, y, z; } vec3;
static vec3 mv[MAXV], wv[MAXV];
static int sx[MAXV], sy[MAXV];
static float sz[MAXV];
static uint16_t tri[MAXT][3];
static int nv, nt;

static int add_v(float x, float y, float z) { mv[nv].x = x; mv[nv].y = y; mv[nv].z = z; return nv++; }
static void add_t(int a, int b, int c) { tri[nt][0] = a; tri[nt][1] = b; tri[nt][2] = c; nt++; }
static void add_q(int a, int b, int c, int d) { add_t(a, b, c); add_t(a, c, d); }

// Turn every triangle so its normal (right-hand rule) points away from 'ref', the inside of
// the shape at that triangle: the culling and lighting below rely on outward normals.
static void orient(int torus)
{
    for (int i = 0; i < nt; i++) {
        vec3 a = mv[tri[i][0]], b = mv[tri[i][1]], c = mv[tri[i][2]];
        float ux = b.x - a.x, uy = b.y - a.y, uz = b.z - a.z, vx = c.x - a.x, vy = c.y - a.y, vz = c.z - a.z;
        float nx = uy * vz - uz * vy, ny = uz * vx - ux * vz, nz = ux * vy - uy * vx;
        float cx = (a.x + b.x + c.x) / 3, cy = (a.y + b.y + c.y) / 3, cz = (a.z + b.z + c.z) / 3;
        float rx = 0, rz = 0;
        if (torus) { float l = fsqrt(cx * cx + cz * cz); if (l > 0) { rx = cx / l; rz = cz / l; } }  // tube centre
        if (nx * (cx - rx) + ny * cy + nz * (cz - rz) < 0) { uint16_t t = tri[i][1]; tri[i][1] = tri[i][2]; tri[i][2] = t; }
    }
}

static void make_torus(void)
{
    nv = nt = 0;
    const int U = 20, V = 9;
    const float R = 1.0f, r = 0.42f;
    for (int i = 0; i < U; i++)
        for (int j = 0; j < V; j++) {
            float u = i * 6.2831853f / U, v = j * 6.2831853f / V;
            add_v((R + r * fcos(v)) * fcos(u), r * fsin(v), (R + r * fcos(v)) * fsin(u));
        }
    for (int i = 0; i < U; i++)
        for (int j = 0; j < V; j++) {
            int a = i * V + j, b = ((i + 1) % U) * V + j, c = ((i + 1) % U) * V + (j + 1) % V, d = i * V + (j + 1) % V;
            add_q(a, d, c, b);
        }
    orient(1);
}

static void make_cube(void)
{
    nv = nt = 0;
    for (int i = 0; i < 8; i++) add_v(i & 1 ? 0.62f : -0.62f, i & 2 ? 0.62f : -0.62f, i & 4 ? 0.62f : -0.62f);
    add_q(0, 2, 3, 1); add_q(4, 5, 7, 6); add_q(0, 1, 5, 4);
    add_q(2, 6, 7, 3); add_q(0, 4, 6, 2); add_q(1, 3, 7, 5);
    orient(0);
}

static void make_gem(void)
{
    // a cut stone: a ring of 8 around the girdle, a flat table on top, a point below
    nv = nt = 0;
    const int N = 8;
    for (int i = 0; i < N; i++) { float a = i * 6.2831853f / N; add_v(1.1f * fcos(a), 0.2f, 1.1f * fsin(a)); }
    for (int i = 0; i < N; i++) { float a = (i + 0.5f) * 6.2831853f / N; add_v(0.6f * fcos(a), 0.65f, 0.6f * fsin(a)); }
    int top = add_v(0, 0.65f, 0), bottom = add_v(0, -1.2f, 0);
    for (int i = 0; i < N; i++) {
        int g0 = i, g1 = (i + 1) % N, t0 = N + i, tm = N + (i + N - 1) % N;
        add_t(g0, t0, g1);          // crown facets
        add_t(g0, tm, t0);
        add_t(t0, top, N + (i + 1) % N);   // table
        add_t(g0, g1, bottom);      // pavilion
    }
    orient(0);
}

// ---------------------------------------------------------------- drawing
static const uint8_t s_bayer[4][4] = {{0, 8, 2, 10}, {12, 4, 14, 6}, {3, 11, 1, 9}, {15, 7, 13, 5}};
#define RAMP_N 7
static const uint8_t s_ramps[3][RAMP_N] = {
    {BV_RGB(1, 0, 0), BV_RGB(2, 0, 0), BV_RGB(3, 0, 0), BV_RGB(3, 1, 0), BV_RGB(3, 2, 0), BV_RGB(3, 3, 1), BV_RGB(3, 3, 3)},
    {BV_RGB(0, 0, 1), BV_RGB(0, 0, 2), BV_RGB(0, 1, 3), BV_RGB(0, 2, 3), BV_RGB(1, 3, 3), BV_RGB(2, 3, 3), BV_RGB(3, 3, 3)},
    {BV_RGB(0, 1, 0), BV_RGB(0, 2, 0), BV_RGB(1, 2, 0), BV_RGB(1, 3, 0), BV_RGB(2, 3, 1), BV_RGB(3, 3, 2), BV_RGB(3, 3, 3)},
};
static int ramp;

// fill a triangle with light level 'shade' in 0..(RAMP_N-1)*16 (sixteenths between two colours)
static void fill_tri(int x0, int y0, int x1, int y1, int x2, int y2, int shade)
{
    int t;
    if (y0 > y1) { t = y0; y0 = y1; y1 = t; t = x0; x0 = x1; x1 = t; }
    if (y0 > y2) { t = y0; y0 = y2; y2 = t; t = x0; x0 = x2; x2 = t; }
    if (y1 > y2) { t = y1; y1 = y2; y2 = t; t = x1; x1 = x2; x2 = t; }
    if (y2 == y0) return;
    int lo = shade >> 4, frac = shade & 15;
    uint8_t c0 = s_ramps[ramp][lo], c1 = s_ramps[ramp][lo + 1 < RAMP_N ? lo + 1 : lo];
    for (int y = y0 < 0 ? 0 : y0; y < y2 && y < ph; y++) {
        // long edge x0->x2, short edges x0->x1 then x1->x2 (16.16 interpolation)
        int xa = x0 + (int)((long long)(x2 - x0) * (y - y0) / (y2 - y0));
        int xb = y < y1 ? (y1 == y0 ? x1 : x0 + (int)((long long)(x1 - x0) * (y - y0) / (y1 - y0)))
                        : (y2 == y1 ? x1 : x1 + (int)((long long)(x2 - x1) * (y - y1) / (y2 - y1)));
        if (xa > xb) { t = xa; xa = xb; xb = t; }
        if (xa < 0) xa = 0;
        if (xb > pw) xb = pw;
        uint8_t *row = px + y * pw;
        const uint8_t *bay = s_bayer[y & 3];
        for (int x = xa; x < xb; x++) row[x] = bay[x & 3] < frac ? c1 : c0;
    }
}

// ---------------------------------------------------------------- stars
static struct { float x, y, z; } s_star[NSTARS];
static uint32_t rnd(void) { return os->random(); }
static void star_reset(int i, int far)
{
    s_star[i].x = (int)(rnd() % 2000) / 1000.0f - 1;
    s_star[i].y = (int)(rnd() % 2000) / 1000.0f - 1;
    s_star[i].z = far ? 1.0f : (int)(rnd() % 1000) / 1000.0f + 0.05f;
}

static uint16_t order[MAXT];
static float depth[MAXT];

static void frame(float t, int fps)
{
    // background and stars
    for (int i = 0; i < pw * ph; i++) px[i] = 0;
    for (int i = 0; i < NSTARS; i++) {
        s_star[i].z -= 0.006f;
        if (s_star[i].z <= 0.05f) star_reset(i, 1);
        int x = pw / 2 + (int)(s_star[i].x / s_star[i].z * pw / 2), y = ph / 2 + (int)(s_star[i].y / s_star[i].z * ph / 2);
        if (x < 0 || y < 0 || x >= pw || y >= ph) { star_reset(i, 1); continue; }
        px[y * pw + x] = s_star[i].z < 0.3f ? BV_RGB(3, 3, 3) : s_star[i].z < 0.6f ? BV_RGB(2, 2, 2) : BV_RGB(1, 1, 2);
    }
    // rotate about Y and X, push away, project
    float ay = t * 0.9f, ax = t * 0.55f;
    float cy = fcos(ay), sy_ = fsin(ay), cx = fcos(ax), sx_ = fsin(ax);
    float scale = ph * 1.15f;
    for (int i = 0; i < nv; i++) {
        float x = mv[i].x * cy + mv[i].z * sy_, z = -mv[i].x * sy_ + mv[i].z * cy;
        float y = mv[i].y * cx - z * sx_;
        z = mv[i].y * sx_ + z * cx;
        wv[i].x = x; wv[i].y = y; wv[i].z = z + 3.4f;
        sz[i] = wv[i].z;
        sx[i] = pw / 2 + (int)(x * scale / wv[i].z);
        sy[i] = ph / 2 - (int)(y * scale / wv[i].z);
    }
    // visible faces, back to front
    int n = 0;
    for (int i = 0; i < nt; i++) {
        int a = tri[i][0], b = tri[i][1], c = tri[i][2];
        long cross = (long)(sx[b] - sx[a]) * (sy[c] - sy[a]) - (long)(sy[b] - sy[a]) * (sx[c] - sx[a]);
        if (cross <= 0) continue;   // y is flipped on screen: outward faces towards us turn clockwise
        order[n] = i;
        depth[n] = sz[a] + sz[b] + sz[c];
        n++;
    }
    for (int i = 1; i < n; i++) {   // insertion sort, far first
        uint16_t o = order[i]; float d = depth[i]; int j = i;
        for (; j > 0 && depth[j - 1] < d; j--) { order[j] = order[j - 1]; depth[j] = depth[j - 1]; }
        order[j] = o; depth[j] = d;
    }
    const float lx = 0.45f, ly = -0.6f, lz = 0.66f;    // direction the light travels: from upper left, behind the viewer
    for (int k = 0; k < n; k++) {
        int i = order[k], a = tri[i][0], b = tri[i][1], c = tri[i][2];
        float ux = wv[b].x - wv[a].x, uy = wv[b].y - wv[a].y, uz = wv[b].z - wv[a].z;
        float vx = wv[c].x - wv[a].x, vy = wv[c].y - wv[a].y, vz = wv[c].z - wv[a].z;
        float nx = uy * vz - uz * vy, ny = uz * vx - ux * vz, nz = ux * vy - uy * vx;
        float len = fsqrt(nx * nx + ny * ny + nz * nz);
        float d = len > 0 ? -(nx * lx + ny * ly + nz * lz) / len : 0;
        if (d < 0) d = 0;
        float l = 0.12f + 0.88f * d;
        int shade = (int)(l * (RAMP_N - 1) * 16);
        if (shade > (RAMP_N - 1) * 16) shade = (RAMP_N - 1) * 16;
        fill_tri(sx[a], sy[a], sx[b], sy[b], sx[c], sy[c], shade);
    }
    char s[24];
    s[0] = 0;
    int v = fps, p = 0;
    char d[6]; int nd = 0;
    do { d[nd++] = '0' + v % 10; v /= 10; } while (v && nd < 5);
    while (nd) s[p++] = d[--nd];
    for (const char *u = " fps"; *u;) s[p++] = *u++;
    s[p] = 0;
    os->text(4, ph - 14, s, BV_FONT_UI, BV_RGB(2, 2, 2));
    os->flush();
}

int app_main(const bevel_api_t *api, const char *arg)
{
    os = api;
    if (os->win_open("Demo3D", CW, CH) != 0) return 1;
    px = os->canvas(&pw, &ph);
    if (!px) return 1;
    build_sin();
    for (int i = 0; i < NSTARS; i++) star_reset(i, 0);
    int shape = 0, paused = 0, frames = 0, fps = 0;
    make_torus();
    uint32_t t0 = os->ticks_ms(), last = t0, fps_t = t0;
    float t = 0;
    for (;;) {
        bv_event_t e;
        while (os->event(&e, 0)) {
            if (e.type == BV_CLOSE) return 0;
            int next = 0;
            if (e.type == BV_MOUSE_DOWN) next = 1;
            if (e.type == BV_KEY_DOWN && !e.repeat) {
                if (e.key == BV_K_ESC) return 0;
                if (e.key == BV_K_SPACE || e.key == BV_K_ENTER) next = 1;
                if (e.key == 0x06) ramp = (ramp + 1) % 3;              // C
                if (e.key == BV_K_P) paused = !paused;
            }
            if (next) {
                shape = (shape + 1) % 3;
                if (shape == 0) make_torus(); else if (shape == 1) make_cube(); else make_gem();
                ramp = shape;
            }
        }
        uint32_t now = os->ticks_ms();
        if (!paused) t += (now - last) / 1000.0f;
        last = now;
        frame(t, fps);
        frames++;
        if (now - fps_t >= 1000) { fps = frames * 1000 / (now - fps_t); frames = 0; fps_t = now; }
        os->sleep_ms(1);   // let the OS breathe
    }
}
