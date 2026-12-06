// Body settings (docs/MODDING.md, "Body shape"): a girl's bust, bottom, thighs, arms, calves and waist, and how much
// her soft parts move. Read from mods/<mod>/body.ini and the launcher's body.ini (in the data folder, beside
// larecomp.ini; read last, so its settings win). The shape changes her costume model's memory when her character is
// built (Character::Create, tools/patches.py CHAR_FILES_*): the game's files and the other girls stay as they are.
//
//   [MOM]                       the girl: her three-letter code (tools/mods/doaxmod.py girls)
//   bust_size = 0.8             how far her breasts stand out, 1 as they are (their width and height change half as much)
//   bust_jiggle = 1.5           how much they move, on top of their size (bigger breasts move more on their own)
//   bust_physics = MAR          how they move: another girl's soft-body settings for the same swimsuit
//   bust_physics_amount = 0.5   part of the way: 0 her own, 1 the other girl's (the default)
//   butt_size, butt_jiggle      the same for her bottom
//   thigh_size, thigh_jiggle    her thighs' thickness, and how much their soft part moves
//   arm_size, calf_size, waist_size   thickness: arms, calves (below the knee), waist
//   bust_weight = 1.5           how heavy her breasts are, 1 as they are: heavier ones hang lower along gravity, every
//                               frame, however she stands or bends (the further out, the more); lighter ones sit higher
//   bust_contact = 1            how firmly a bigger or heavier bust meets the arms and itself: 1 the breasts give way
//                               to her arms and push each other apart; 0 they pass through, as before
//   bust_firmness = 1           how much a breast pressed by an arm keeps its shape rather than squashing (1: 30 % of the
//                               push moves it whole, the rest squashes it, to a fifth of its depth at most)
//   bust_softness = 1           with more breast bones (doaxmod.py bust-rig): how much the extra bones move on their own
//                               (they wobble, lag and spring back); 0 they only follow the game's 18 points
// "bust_physics = none" gives a girl her own physics back over a mod's. The jiggle and physics are served by
// runtime/mods.c (body_physics), as her costumes' _YWRK.ywrk presets.
//
// How: a costume model (it carries the body; eight of the eleven girls wear Kasumi's) skins the body to the skeleton's
// bones, the breasts and bottom to a base bone and soft-body points each side (OPT_Breast_Left_base and
// OPT_ywrk_Left00-17; OPT_Hips_Left_base and OPT_ywrk_hip_Left00-13). A vertex is skinned by its bones' world matrices
// times their inverse bind matrices (BnOfsMtx); multiplying a bone's inverse bind matrix by a scale about a point
// scales what that bone carries, in every pose and with the physics, and a vertex shared with another bone by its
// weight, so edges blend in. Bust and bottom: out from the base along the points' mean direction, across half as much.
// Arms, thighs, calves, waist: across the bone (about the line from its joint to the next), not along it: a bone's
// length is the skeleton's, which the animations move. The colliders the hair meets on the bust and bottom bases follow
// their size. Moving the skin doesn't move the soft-body points, so a bust made bigger would swing no further than
// before: the jiggle follows the size (body_jiggle).
#include "body_shape.h"

#include <ctype.h>
#include <dirent.h>
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#include "../hle.h"
#include "../platform.h"

static const struct { const char *key; float lo, hi; } BODY_KEYS[BODY_NVALUES] = {
    [BODY_BUST_SIZE] = {"bust_size", 0.3f, 2.5f},     [BODY_BUST_JIGGLE] = {"bust_jiggle", 0, 2},
    [BODY_BUTT_SIZE] = {"butt_size", 0.5f, 2.5f},     [BODY_BUTT_JIGGLE] = {"butt_jiggle", 0, 2},
    [BODY_THIGH_SIZE] = {"thigh_size", 0.7f, 2.0f},   [BODY_THIGH_JIGGLE] = {"thigh_jiggle", 0, 2},
    [BODY_ARM_SIZE] = {"arm_size", 0.7f, 2.0f},       [BODY_CALF_SIZE] = {"calf_size", 0.7f, 2.0f},
    [BODY_WAIST_SIZE] = {"waist_size", 0.7f, 1.8f},   [BODY_BUST_WEIGHT] = {"bust_weight", 0.5f, 3},
    [BODY_BUST_CONTACT] = {"bust_contact", 0, 1},    [BODY_BUST_FIRMNESS] = {"bust_firmness", 0, 3},
    [BODY_BUST_SOFTNESS] = {"bust_softness", 0, 2},
};

static BodySettings g_body[16];
static int g_nbody;

// The girls' character ids (CharacterSlot +0x4; 0 is the owner): 2-12, nearly the order of their packages (00,
// 00DLC0002 ... 00DLC0011), but Honoka is 3 and Marie Rose 4 (her package comes first). Checked in game: Kasumi 2,
// Marie Rose 4 (picked on the character select: "character id 4"), Hitomi 8 and Momiji 9.
static const struct { const char *code, *name; uint32_t id; } GIRL_IDS[] = {
    {"KAS", "Kasumi", 2}, {"MAR", "Marie Rose", 4}, {"HON", "Honoka", 3}, {"AYA", "Ayane", 5}, {"NYO", "Nyotengu", 6},
    {"KOK", "Kokoro", 7}, {"HTM", "Hitomi", 8}, {"MOM", "Momiji", 9}, {"HEL", "Helena", 10}, {"MIS", "Misaki", 11},
    {"LEI", "Leifang", 12},
};

const char *body_girl_code(const char *s) {
    for (size_t i = 0; i < sizeof GIRL_IDS / sizeof *GIRL_IDS; i++) {
        const char *n = GIRL_IDS[i].name;
        size_t first = strcspn(n, " ");
        if (!strcasecmp(s, GIRL_IDS[i].code) || !strcasecmp(s, n) || (strlen(s) == first && !strncasecmp(s, n, first)))
            return GIRL_IDS[i].code;
    }
    return NULL;
}

float body_jiggle(const BodySettings *b, int region) {
    static const int jig[BODY_NREGIONS] = {BODY_BUST_JIGGLE, BODY_BUTT_JIGGLE, BODY_THIGH_JIGGLE};
    return region >= 0 && region < BODY_NREGIONS ? b->v[jig[region]] : 1;
}

float body_reach(const BodySettings *b, int region) {
    static const int size[BODY_NREGIONS] = {BODY_BUST_SIZE, BODY_BUTT_SIZE, BODY_THIGH_SIZE};
    return region >= 0 && region < BODY_NREGIONS ? b->v[size[region]] : 1;
}

static const char *girl_code(uint32_t id) {
    for (size_t i = 0; i < sizeof GIRL_IDS / sizeof *GIRL_IDS; i++)
        if (GIRL_IDS[i].id == id) return GIRL_IDS[i].code;
    return NULL;
}

static char *trim(char *s) {
    while (isspace((unsigned char)*s)) s++;
    char *e = s + strlen(s);
    while (e > s && isspace((unsigned char)e[-1])) *--e = 0;
    return s;
}

static void read_ini(const char *mod, const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) return;
    char line[512];
    BodySettings *cur = NULL;
    int n = 0;
    while (fgets(line, sizeof line, f)) {
        char *h = strpbrk(line, "#;");
        if (h) *h = 0;
        char *s = trim(line);
        if (!*s) continue;
        if (*s == '[') {
            char *e = strchr(s, ']');
            if (e) *e = 0;
            s = trim(s + 1);
            for (char *p = s; *p; p++) *p = (char)toupper((unsigned char)*p);
            cur = NULL;
            for (int i = 0; i < g_nbody && !cur; i++)
                if (!strcmp(g_body[i].code, s)) cur = &g_body[i];  // (a later file's settings for her win)
            if (!cur && g_nbody < (int)(sizeof g_body / sizeof *g_body)) {
                cur = &g_body[g_nbody++];
                memset(cur, 0, sizeof *cur);
                snprintf(cur->code, sizeof cur->code, "%s", s);
                for (int k = 0; k < BODY_NVALUES; k++) cur->v[k] = 1;
                cur->physics_amount = 1;
            }
            continue;
        }
        char *eq = strchr(s, '=');
        if (!eq || !cur) continue;
        *eq = 0;
        char *k = trim(s), *v = trim(eq + 1);
        int key = -1;
        for (int i = 0; i < BODY_NVALUES && key < 0; i++)
            if (!strcmp(k, BODY_KEYS[i].key)) key = i;
        if (key >= 0) {
            float x = strtof(v, NULL);
            if (x >= BODY_KEYS[key].lo && x <= BODY_KEYS[key].hi) cur->v[key] = x, n++;
            else LOG("[body] %s: %s: %s %s is out of range (%.1f to %.1f): left as she is\n", mod, cur->code, k, v,
                     BODY_KEYS[key].lo, BODY_KEYS[key].hi);
        } else if (!strcmp(k, "bust_physics")) {
            const char *g = body_girl_code(v);
            if (g) snprintf(cur->physics, sizeof cur->physics, "%s", strcmp(g, cur->code) ? g : ""), n++;
            else if (!*v || !strcasecmp(v, "none")) cur->physics[0] = 0, n++;  // (her own, over a mod's)
            else LOG("[body] %s: %s: bust_physics %s is no girl the game has\n", mod, cur->code, v);
        } else if (!strcmp(k, "bust_physics_amount")) {
            float x = strtof(v, NULL);
            if (x >= 0 && x <= 1) cur->physics_amount = x, n++;
            else LOG("[body] %s: %s: bust_physics_amount %s is out of range (0 to 1)\n", mod, cur->code, v);
        } else LOG("[body] %s: %s: unknown setting %s\n", mod, cur->code, k);
    }
    fclose(f);
    LOG("[body] %s: body.ini, %d settings\n", mod, n);
}

static int by_name(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

static void load_once(void) {
    const char *off = getenv("LARECOMP_NO_MODS");
    if (off && *off && strcmp(off, "0")) return;
    DIR *d = opendir("mods");
    char *names[256];
    int n = 0;
    for (struct dirent *e; d && (e = readdir(d)) && n < 256;)
        if (e->d_name[0] != '.' && e->d_name[0] != '_') names[n++] = strdup(e->d_name);
    if (d) closedir(d);
    qsort(names, (size_t)n, sizeof *names, by_name);  // (as the mods load: by name, the later one wins)
    for (int i = 0; i < n; i++) {
        char p[1100];
        snprintf(p, sizeof p, "mods/%s/body.ini", names[i]);
        read_ini(names[i], p);
        free(names[i]);
    }
    // (the data folder's, from the launcher's Mods tab: over every mod's; LARECOMP_BODY_INI=<file> reads that instead,
    // for test runs)
    const char *own = getenv("LARECOMP_BODY_INI");
    read_ini("the launcher", own && *own ? own : "body.ini");
}

static void load(void) {
    static pthread_once_t once = PTHREAD_ONCE_INIT;  // (the mods' layout and the game both ask)
    pthread_once(&once, load_once);
}

const BodySettings *body_settings(int *n) {
    load();
    *n = g_nbody;
    return g_body;
}

// ---- the costume model (a TMC container: +0x14 chunk count, +0x20 the chunk offsets' table; chunks by their tag)
static uint32_t rd32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }

static const uint8_t *chunk(const uint8_t *m, const char *tag) {
    uint32_t n = rd32(m + 0x14), t = rd32(m + 0x20);
    if (n > 64 || !t) return NULL;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t o = rd32(m + t + 4 * i);
        if (o && !strncmp((const char *)m + o, tag, 8)) return m + o;
    }
    return NULL;
}

static uint8_t *entry(const uint8_t *c, uint32_t i) {  // (a chunk's i-th sub-block)
    uint32_t n = rd32(c + 0x14), t = rd32(c + 0x20);
    if (i >= n || !t) return NULL;
    uint32_t o = rd32(c + t + 4 * i);
    return o ? (uint8_t *)c + o : NULL;
}

static void mat_mul(const float *a, const float *b, float *out) {  // (row vectors: p * a * b)
    float r[16];
    for (int i = 0; i < 4; i++)
        for (int k = 0; k < 4; k++) {
            float s = 0;
            for (int m = 0; m < 4; m++) s += a[i * 4 + m] * b[m * 4 + k];
            r[i * 4 + k] = s;
        }
    memcpy(out, r, sizeof r);
}

static struct { uint64_t at; float m[16]; } g_done[8192];  // (what this changed, as it left it: not twice)
static int g_ndone;
static pthread_mutex_t g_done_lock = PTHREAD_MUTEX_INITIALIZER;

static bool once(void *at, void (*change)(void *, const float *), const float *arg) {  // (64 bytes at `at`)
    uint64_t a = (uint64_t)(uintptr_t)at;
    pthread_mutex_lock(&g_done_lock);
    int seen = -1;
    for (int q = 0; q < g_ndone; q++)
        if (g_done[q].at == a) seen = q;
    bool did = !(seen >= 0 && !memcmp(g_done[seen].m, at, 64));  // (this memory has it already)
    if (did) {
        change(at, arg);
        if (seen < 0) seen = g_ndone < 8192 ? g_ndone++ : (int)(a / 64 % 8192);
        g_done[seen].at = a;
        memcpy(g_done[seen].m, at, 64);
    }
    pthread_mutex_unlock(&g_done_lock);
    return did;
}

static bool already(const void *at) {  // (this memory has what once() put there)
    uint64_t a = (uint64_t)(uintptr_t)at;
    bool r = false;
    pthread_mutex_lock(&g_done_lock);
    for (int q = 0; q < g_ndone && !r; q++) r = g_done[q].at == a && !memcmp(g_done[q].m, at, 64);
    pthread_mutex_unlock(&g_done_lock);
    return r;
}

static void scale_bind(void *b, const float *A) { mat_mul(A, (float *)b, (float *)b); }
static void set_matrix(void *b, const float *M) { memcpy(b, M, 64); }

// ---- the colliders the hair stays out of (the costume's ACSCLS table 1: 0x40-byte records, +0x00 a rotation, +0x10
// an ellipsoid's half sizes, +0x20 its centre in the bone's frame, +0x30 the bone), on the body's bones (hips, chest,
// waist, arms, shoulders, neck, sometimes thighs and the breast bases): they follow the shape, or long hair sinks into a
// bigger bust or thicker arms. Seen in the game's colliders (LARECOMP_BODY_PROBE): many costumes have no breast
// colliders, and the hair rests on the chest's - so a bigger bust pushes the chest's out in front (COL_PUSH).
enum { COL_SOFT, COL_LIMB, COL_ALL, COL_PUSH };  // (bust base: bigger by the size, smaller by the volume; a limb: its
                                                 // two thinner sizes; all three; out along v, the far side staying)
typedef struct { int node, how; float s, f, v[3]; } ColReq;

static void push_collider(void *r, const float *v) {  // (v in the bone's frame; the collider's axes taken as the bone's)
    float *f = (float *)r;
    for (int a = 0; a < 3; a++) f[4 + a] += fabsf(v[a]) * 0.5f, f[8 + a] += v[a] * 0.5f;
}

static void scale_collider(void *r, const float *k) {  // (k: three sizes' factors, then the centre's)
    float *f = (float *)r;
    for (int a = 0; a < 3; a++) f[4 + a] *= k[a], f[8 + a] *= k[3];
}

static int collider(uint8_t *m, const ColReq *q) {
    const uint8_t *ac = chunk(m, "ACSCLS");
    if (!ac || rd32(ac + 0x14) < 2) return 0;
    const uint8_t *t = entry(ac, 1);
    if (!t) return 0;
    int n = 0;
    for (uint32_t i = 0, cnt = rd32(t + 0x14); i < cnt && i < 256; i++) {
        uint8_t *r = entry(t, i);
        if (!r || rd32(r + 0x30) != (uint32_t)q->node) continue;
        const float *sz = (const float *)(r + 0x10), *rot = (const float *)r;
        if (q->how == COL_PUSH) {  // (only where its rotation keeps its axes on the bone's: 0 or half turns)
            bool square = true;
            for (int a = 0; a < 3; a++) square &= fabsf(sinf(rot[a])) < 0.15f;
            if (square) n += once(r, push_collider, q->v);
            continue;
        }
        float k[4] = {q->s, q->s, q->s, 1};
        if (q->how == COL_SOFT) {  // (a bigger bust: as far out as it goes; a smaller one: by its volume)
            float v = q->s >= 1 ? q->s : cbrtf(q->s * q->f * q->f);
            k[0] = k[1] = k[2] = v, k[3] = q->s;
        } else if (q->how == COL_LIMB) {  // (the longest size runs along the limb: it stays)
            int along = sz[1] >= sz[0] && sz[1] >= sz[2] ? 1 : sz[0] >= sz[2] ? 0 : 2;
            k[along] = 1;
        }
        n += once(r, scale_collider, k);
    }
    return n;
}

// ---- the shape: a matrix per bone, made from the settings, then put on the bones' inverse bind matrices once. The
// soft-body points move with it (moved[]), so the soft body swings from the new surface.
typedef struct {
    uint8_t *m;
    const uint8_t *nl, *gm, *bo, *hl;
    uint32_t nodes;
    float (*A)[16];  // (per node: what its inverse bind matrix gets)
    bool *set, *moved;
    ColReq col[24];
    int ncol;
    float push[2][3];  // (how much further out the bust and the bottom reach, bind space: the chest's and hips' colliders)
} Shape;

static int node(const Shape *s, const char *name) {
    for (uint32_t i = 0; i < s->nodes; i++) {
        const uint8_t *no = entry(s->nl, i);
        if (no && !strcmp((const char *)no + 0x50, name)) return (int)i;
    }
    return -1;
}

static int mot(const Shape *s, const char *part) {  // a skeleton bone by its name after "MOTnn_" ("LeftArm")
    for (uint32_t i = 0; i < s->nodes; i++) {
        const uint8_t *no = entry(s->nl, i);
        const char *nm = no ? (const char *)no + 0x50 : "";
        if (!strncmp(nm, "MOT", 3) && strchr(nm, '_') && !strcmp(strchr(nm, '_') + 1, part)) return (int)i;
    }
    return -1;
}

static void pos(const Shape *s, int n, float *p) {
    const float *w = (const float *)entry(s->gm, (uint32_t)n);
    p[0] = w[12], p[1] = w[13], p[2] = w[14];
}

// The matrix scaling by M (3x3, rows) about the point c: p' = c + (p - c) M
static void about(const float *M, const float *c, float *A) {
    memset(A, 0, 16 * sizeof *A);
    for (int r = 0; r < 3; r++)
        for (int k = 0; k < 3; k++) A[r * 4 + k] = M[r * 3 + k];
    for (int k = 0; k < 3; k++) {
        float cm = 0;
        for (int r = 0; r < 3; r++) cm += c[r] * M[r * 3 + k];
        A[12 + k] = c[k] - cm;
    }
    A[15] = 1;
}

static void put(Shape *s, int n, const float *A) {  // (node n's matrix gets A after what it has)
    if (n < 0) return;
    if (s->set[n]) mat_mul(s->A[n], A, s->A[n]);
    else memcpy(s->A[n], A, 16 * sizeof *A), s->set[n] = true;
}

static void want_collider(Shape *s, int node, int how, float v, float f) {
    if (node >= 0 && s->ncol < (int)(sizeof s->col / sizeof *s->col)) s->col[s->ncol++] = (ColReq){node, how, v, f};
}

static void points(Shape *s, const char *pts, int *list, int *n, int max) {  // ("OPT_ywrk_hip_Left" + digits)
    size_t pl = strlen(pts);
    *n = 0;
    for (uint32_t i = 0; i < s->nodes && *n < max; i++) {
        const uint8_t *no = entry(s->nl, i);
        const char *nm = no ? (const char *)no + 0x50 : "";
        if (!strncmp(nm, pts, pl) && isdigit((unsigned char)nm[pl])) list[(*n)++] = (int)i;
    }
}

// Bust or bottom: the base bone and its soft-body points, out from the base by `size` along the points' mean
// direction, across half as much: M = f I + (s - f) d d^T. -1: the bones aren't there.
static int soft_part(Shape *s, const char *base_name, const char *pts, float size) {
    int base = node(s, base_name), list[48], n;
    points(s, pts, list, &n, 48);
    if (base < 0 || n < 4) return -1;
    float c[3], d[3] = {0, 0, 0}, p[3];
    pos(s, base, c);
    for (int k = 0; k < n; k++) {
        pos(s, list[k], p);
        for (int a = 0; a < 3; a++) d[a] += (p[a] - c[a]) / (float)n;
    }
    float len = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
    if (len < 1e-4f) return -1;
    float f = 1 - (1 - size) * 0.5f, M[9], A[16];
    for (int r = 0; r < 3; r++)
        for (int k = 0; k < 3; k++) M[r * 3 + k] = (r == k ? f : 0) + (size - f) * d[r] / len * d[k] / len;
    about(M, c, A);
    for (int k = 0; k < n; k++) put(s, list[k], A), s->moved[list[k]] = true;
    char ex[64];  // (a costume rigged with more breast bones, doaxmod.py bust-rig: OPT_bstx_Left03_07 ...)
    snprintf(ex, sizeof ex, "OPT_bstx_%s", pts + strlen("OPT_ywrk_"));
    for (uint32_t i = 0; i < s->nodes; i++) {
        const uint8_t *no = entry(s->nl, i);
        if (no && !strncmp((const char *)no + 0x50, ex, strlen(ex))) put(s, (int)i, A), s->moved[i] = true;
    }
    put(s, base, A);
    want_collider(s, base, COL_SOFT, size, f);
    if (size > 1) {  // (half each side: how much further its furthest point reaches, along its direction)
        int part = strstr(pts, "hip") ? 1 : 0;
        float reach = 0;
        for (int k = 0; k < n; k++) {
            pos(s, list[k], p);
            float r = 0;
            for (int a = 0; a < 3; a++) r += (p[a] - c[a]) * d[a] / len;
            if (r > reach) reach = r;
        }
        for (int a = 0; a < 3; a++) s->push[part][a] += 0.5f * (size - 1) * reach * d[a] / len;
    }
    return 0;
}

// A limb or the waist: the bones (NULL-ended names) thicker by t across the line from the joint `from` to `to`, not
// along it: M = t I + (1 - t) a a^T; and soft-body points under it (pts, or NULL), moved with it. -1: the joints
// aren't there.
static int girth(Shape *s, int from, int to, float t, const char *const *bones, const char *pts) {
    if (from < 0 || to < 0) return -1;
    float c[3], e[3], a[3];
    pos(s, from, c);
    pos(s, to, e);
    for (int k = 0; k < 3; k++) a[k] = e[k] - c[k];
    float len = sqrtf(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]);
    if (len < 1e-4f) return -1;
    float M[9], A[16];
    for (int r = 0; r < 3; r++)
        for (int k = 0; k < 3; k++) M[r * 3 + k] = (r == k ? t : 0) + (1 - t) * a[r] / len * a[k] / len;
    about(M, c, A);
    put(s, from, A);
    for (int i = 0; bones[i]; i++) put(s, node(s, bones[i]), A);
    if (pts) {
        int list[16], n;
        points(s, pts, list, &n, 16);
        for (int k = 0; k < n; k++) put(s, list[k], A), s->moved[list[k]] = true;
    }
    want_collider(s, from, COL_LIMB, t, t);
    return 0;
}

// A soft-body point to where the shape puts it, its skin staying put: its bind world (GlblMtx) and local (HieLay)
// moved by d, its inverse bind matrix A T(-d) B (B: its own; at rest the vertex is v A B^-1 ... = v A, as before)
static void move_point(Shape *s, int n) {
    float *g = (float *)entry(s->gm, (uint32_t)n), *b = (float *)entry(s->bo, (uint32_t)n);
    uint8_t *h = entry(s->hl, (uint32_t)n);
    const float *A = s->A[n];
    float d[3];
    for (int k = 0; k < 3; k++) d[k] = g[12] * A[k] + g[13] * A[4 + k] + g[14] * A[8 + k] + A[12 + k] - g[12 + k];
    int32_t parent;
    memcpy(&parent, h + 0x40, 4);
    const float *pb = parent >= 0 && (uint32_t)parent < s->nodes ? (const float *)entry(s->bo, (uint32_t)parent) : NULL;
    float T[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, -d[0], -d[1], -d[2], 1}, Bn[16];
    mat_mul(T, b, Bn);
    mat_mul(A, Bn, Bn);
    once(b, set_matrix, Bn);
    float *l = (float *)h;
    for (int k = 0; k < 3; k++) {  // (d in the parent's frame: d times its inverse bind's rotation)
        l[12 + k] += pb ? d[0] * pb[k] + d[1] * pb[4 + k] + d[2] * pb[8 + k] : d[k];
        g[12 + k] += d[k];
    }
}

// ---- colliders for the breasts. Many costumes have none (the hair meets only the chest's), and their collider table
// (ACSCLS table 1) has no room: a bigger bust gets a copy of the table with one more collider on each breast base,
// sized from where its soft-body points now are, and the ACSCLS chunk is pointed at the copy. Table 1: a 0x30 header
// (+0x10 its size, +0x14 and +0x18 the count, +0x20 the offsets' place), then a nested one at +0x30 (its own +0x10
// size and counts; at its +0x30 a descriptor of 12 bytes per collider: kind 2 = an ellipsoid, the node, the node
// name's hash), then the records' offsets, then the 0x40-byte records (+0 euler angles, +0x10 half sizes, +0x20 the
// offset in the bone's frame, +0x30 the node, +0x34 the hash). A record's bone is found by its index (+0x30;
// FUN_70005b76d0). Each breast's collider sits on its middle soft-body point, so it swings and hangs with the breast. The copies live in guest memory the runtime keeps above the game's heap (the chunk's offsets are 32
// bits from it, so a copy must be above it).
#define BODY_TABLES 0x7310000000ull
#define BODY_TABLES_SIZE 0x8000000ull
static uint64_t g_tab_next = BODY_TABLES, g_tab_end = BODY_TABLES;
RT_ON_RESET(body_tables_reset) { g_tab_next = g_tab_end = BODY_TABLES; }

static uint8_t *tab_alloc(uint64_t n) {
    n = (n + 63) & ~63ull;
    if (g_tab_next + n > BODY_TABLES + BODY_TABLES_SIZE) return NULL;
    while (g_tab_end < g_tab_next + n) plat_commit(g_tab_end, 0x10000), g_tab_end += 0x10000;
    uint8_t *p = (uint8_t *)(uintptr_t)g_tab_next;
    g_tab_next += n;
    memset(p, 0, n);
    return p;
}

static void wr32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }

static int breast_colliders(Shape *s) {
    static const uint32_t hash[2] = {2332990091u, 2332990090u};  // (OPT_Breast_Left_base, _Right_base: the game's ids)
    uint8_t *ac = (uint8_t *)chunk(s->m, "ACSCLS");
    if (!ac || rd32(ac + 0x14) < 2 || !rd32(ac + 0x20)) return 0;
    uint8_t *tb = entry(ac, 1);
    if (!tb || rd32(tb + 0x0c) != 0x30 || rd32(tb + 0x50) != 0x30) return 0;
    uint32_t count = rd32(tb + 0x14);
    if (count > 200) return 0;
    uint8_t add[2][0x40];
    memset(add, 0, sizeof add);
    int nadd = 0;
    for (int side = 0; side < 2; side++) {
        char a[64], pts[64];
        snprintf(a, sizeof a, "OPT_Breast_%s_base", side ? "Right" : "Left");
        snprintf(pts, sizeof pts, "OPT_ywrk_%s", side ? "Right" : "Left");
        int base = node(s, a), list[48], n;
        bool has = false;
        for (uint32_t i = 0; i < count && base >= 0; i++)
            has |= entry(tb, i) && rd32(entry(tb, i) + 0x30) == (uint32_t)base;
        points(s, pts, list, &n, 48);
        if (base < 0 || has || n < 4) continue;
        // (on the soft-body point nearest the points' middle, so it moves with the jiggle and the bust weight: centred
        // on that middle, its half sizes the points' spread about it along the point's axes, plus the skin beyond)
        float c[3] = {0, 0, 0}, p[3], best = 1e9f;
        int mid = list[0];
        for (int k = 0; k < n; k++) {
            pos(s, list[k], p);  // (where the shape has moved it)
            for (int ax = 0; ax < 3; ax++) c[ax] += p[ax] / (float)n;
        }
        for (int k = 0; k < n; k++) {
            pos(s, list[k], p);
            float d2 = (p[0] - c[0]) * (p[0] - c[0]) + (p[1] - c[1]) * (p[1] - c[1]) + (p[2] - c[2]) * (p[2] - c[2]);
            if (d2 < best) best = d2, mid = list[k];
        }
        const float *g = (const float *)entry(s->gm, (uint32_t)mid);  // (its bind world: rotation rows, unchanged)
        float half[3] = {0, 0, 0}, row[3][3];
        for (int r = 0; r < 3; r++) {
            float l = sqrtf(g[r * 4] * g[r * 4] + g[r * 4 + 1] * g[r * 4 + 1] + g[r * 4 + 2] * g[r * 4 + 2]);
            for (int ax = 0; ax < 3; ax++) row[r][ax] = l > 1e-6f ? g[r * 4 + ax] / l : 0;
        }
        for (int k = 0; k < n; k++) {
            pos(s, list[k], p);
            for (int r = 0; r < 3; r++) {
                float l = (p[0] - c[0]) * row[r][0] + (p[1] - c[1]) * row[r][1] + (p[2] - c[2]) * row[r][2];
                if (fabsf(l) > half[r]) half[r] = fabsf(l);
            }
        }
        float *r = (float *)add[nadd];
        pos(s, mid, p);
        for (int ax = 0; ax < 3; ax++) {
            r[4 + ax] = half[ax] * 1.1f + 0.015f;  // (the skin: about 1.5 cm beyond the outer points)
            r[8 + ax] = (c[0] - p[0]) * row[ax][0] + (c[1] - p[1]) * row[ax][1] + (c[2] - p[2]) * row[ax][2];
        }
        r[11] = 1;
        wr32(add[nadd] + 0x30, (uint32_t)mid), wr32(add[nadd] + 0x34, hash[side]);  // (the game goes by the index)
        nadd++;
    }
    if (!nadd) return 0;
    uint32_t nc = count + (uint32_t)nadd, nested = (0x30 + 0xc * nc + 15) & ~15u, offs = (4 * nc + 15) & ~15u;
    uint32_t recs = 0x30 + nested + offs, total = recs + 0x40 * nc;
    uint8_t *nt = tab_alloc(total);
    uint64_t rel = nt ? (uint64_t)(uintptr_t)nt - (uint64_t)(uintptr_t)ac : 0;
    if (!nt || (uintptr_t)nt < (uintptr_t)ac || rel > 0xffffffffull) return 0;
    memcpy(nt, tb, 0x30);
    wr32(nt + 0x10, total), wr32(nt + 0x14, nc), wr32(nt + 0x18, nc), wr32(nt + 0x20, 0x30 + nested);
    memcpy(nt + 0x30, tb + 0x30, 0x30);
    wr32(nt + 0x40, nested), wr32(nt + 0x44, nc), wr32(nt + 0x48, nc);
    memcpy(nt + 0x60, tb + 0x60, 0xc * count);
    for (int k = 0; k < nadd; k++) {
        uint8_t *dsc = nt + 0x60 + 0xc * (count + (uint32_t)k);
        wr32(dsc, 2), wr32(dsc + 4, rd32(add[k] + 0x30)), wr32(dsc + 8, rd32(add[k] + 0x34));
    }
    for (uint32_t i = 0; i < nc; i++) {
        wr32(nt + 0x30 + nested + 4 * i, recs + 0x40 * i);
        const uint8_t *src = i < count ? entry(tb, i) : add[i - count];
        if (src) memcpy(nt + recs + 0x40 * i, src, 0x40);
    }
    wr32(ac + rd32(ac + 0x20) + 4, (uint32_t)rel);
    return nadd;
}

// Her shape on the costume model m: the number of matrices changed (0: it had them already), -1: not understood
static int shape(uint8_t *m, const BodySettings *b, char *missing, size_t nmissing) {
    Shape s = {m, chunk(m, "NodeLay"), chunk(m, "GlblMtx"), chunk(m, "BnOfsMtx"), chunk(m, "HieLay"), 0};
    if (!s.nl || !s.gm || !s.bo || !s.hl) return -1;
    s.nodes = rd32(s.nl + 0x14);
    if (s.nodes != rd32(s.gm + 0x14) || s.nodes != rd32(s.bo + 0x14) || s.nodes != rd32(s.hl + 0x14) ||
        s.nodes > 4096)
        return -1;
    s.A = malloc(s.nodes * sizeof *s.A);
    s.set = calloc(s.nodes, sizeof *s.set);
    s.moved = calloc(s.nodes, sizeof *s.moved);
    if (!s.A || !s.set || !s.moved) return free(s.A), free(s.set), free(s.moved), -1;
    missing[0] = 0;
#define MISSING(what) snprintf(missing + strlen(missing), nmissing - strlen(missing), " %s", what)
    for (int side = 0; side < 2; side++) {
        const char *S = side ? "Right" : "Left", *X = side ? "R" : "L";
        char a[64], b2[64], c[64], d[64], e[64];
        if (b->v[BODY_BUST_SIZE] != 1) {
            snprintf(a, sizeof a, "OPT_Breast_%s_base", S), snprintf(b2, sizeof b2, "OPT_ywrk_%s", S);
            if (soft_part(&s, a, b2, b->v[BODY_BUST_SIZE]) < 0) MISSING("bust");
        }
        if (b->v[BODY_BUTT_SIZE] != 1) {
            snprintf(a, sizeof a, "OPT_Hips_%s_base", S), snprintf(b2, sizeof b2, "OPT_ywrk_hip_%s", S);
            if (soft_part(&s, a, b2, b->v[BODY_BUTT_SIZE]) < 0) MISSING("butt");
        }
        if (b->v[BODY_ARM_SIZE] != 1) {  // (upper arm with its twist bones and the elbow's, forearm with the wrist's)
            char arm[32], fore[32], hand[32];
            snprintf(arm, sizeof arm, "%sArm", S), snprintf(fore, sizeof fore, "%sForeArm", S);
            snprintf(hand, sizeof hand, "%sHand", S);
            snprintf(a, sizeof a, "OPT_AS_%s_ArmTwist_A", X), snprintf(b2, sizeof b2, "OPT_AS_%s_ArmTwist_B", X);
            snprintf(c, sizeof c, "OPT_AS_%s_Elbow", X);
            const char *upper[] = {a, b2, c, NULL};
            snprintf(d, sizeof d, "OPT_AS_%s_Wrist_A", X), snprintf(e, sizeof e, "OPT_AS_%s_Wrist_B", X);
            const char *lower[] = {d, e, NULL};
            if (girth(&s, mot(&s, arm), mot(&s, fore), b->v[BODY_ARM_SIZE], upper, NULL) < 0 ||
                girth(&s, mot(&s, fore), mot(&s, hand), b->v[BODY_ARM_SIZE], lower, NULL) < 0)
                MISSING("arms");
        }
        if (b->v[BODY_THIGH_SIZE] != 1) {  // (with its twist bones, the hip's, and the thigh's soft-body points)
            char up[32], leg[32];
            snprintf(up, sizeof up, "%sUpLeg", S), snprintf(leg, sizeof leg, "%sLeg", S);
            snprintf(a, sizeof a, "OPT_AS_%s_UpLeg_A", X), snprintf(b2, sizeof b2, "OPT_AS_%s_UpLeg_B", X);
            snprintf(c, sizeof c, "OPT_AS_%s_Hip", X), snprintf(d, sizeof d, "OPT_ywrk_leg_%s", S);
            const char *bones[] = {a, b2, c, NULL};
            if (girth(&s, mot(&s, up), mot(&s, leg), b->v[BODY_THIGH_SIZE], bones, d) < 0) MISSING("thighs");
        }
        if (b->v[BODY_CALF_SIZE] != 1) {  // (with the knee's bone)
            char leg[32], foot[32];
            snprintf(leg, sizeof leg, "%sLeg", S), snprintf(foot, sizeof foot, "%sFoot", S);
            snprintf(a, sizeof a, "OPT_AS_%s_Knee", X);
            const char *bones[] = {a, NULL};
            if (girth(&s, mot(&s, leg), mot(&s, foot), b->v[BODY_CALF_SIZE], bones, NULL) < 0) MISSING("calves");
        }
    }
    if (b->v[BODY_WAIST_SIZE] != 1) {  // (the waist bone, across the spine's line up to the chest)
        const char *none[] = {NULL};
        int w = mot(&s, "Waist");
        if (girth(&s, w, mot(&s, "Chest"), b->v[BODY_WAIST_SIZE], none, NULL) < 0) MISSING("waist");
        else s.col[s.ncol - 1].how = COL_ALL;
    }
#undef MISSING
    for (int part = 0; part < 2; part++) {  // (the chest's or hips' colliders out in front or behind, in its frame)
        int bone = mot(&s, part ? "Hips" : "Chest");
        const float *w = s.push[part], *B = bone >= 0 ? (const float *)entry(s.bo, (uint32_t)bone) : NULL;
        if (!B || w[0] * w[0] + w[1] * w[1] + w[2] * w[2] < 1e-8f) continue;
        float v[3];
        for (int k = 0; k < 3; k++) v[k] = w[0] * B[k] + w[1] * B[4 + k] + w[2] * B[8 + k];
        want_collider(&s, bone, COL_PUSH, 1, 1);
        memcpy(s.col[s.ncol - 1].v, v, sizeof v);
    }
    // (not twice on the same memory: the game builds a girl again from the files it has loaded)
    int changed = 0, first = -1;
    for (uint32_t i = 0; i < s.nodes && first < 0; i++)
        if (s.set[i]) first = (int)i;
    if (first >= 0 && !already(entry(s.bo, (uint32_t)first))) {
        for (uint32_t i = 0; i < s.nodes; i++)  // (the points first: they need their parents' bind as it was)
            if (s.moved[i]) move_point(&s, (int)i), changed++;
        for (uint32_t i = 0; i < s.nodes; i++)
            if (s.set[i] && !s.moved[i]) changed += once(entry(s.bo, i), scale_bind, s.A[i]);
        for (int q = 0; q < s.ncol; q++) changed += collider(m, &s.col[q]);
        if (b->v[BODY_BUST_SIZE] > 1 || b->v[BODY_BUST_WEIGHT] > 1)  // (after the others: not scaled again)
            changed += breast_colliders(&s);
    }
    free(s.A);
    free(s.set);
    free(s.moved);
    return changed;
}

// ---- bust weight, along gravity, and the breasts' contact with each other: every frame, after the game's soft-body
// update has written the breasts' soft-body points' world matrices (tools/patches.py SOFT_BODY_UPDATE):
//  - weight: each point is pulled down along the world's -y by k (its reach), its reach being how far out it is from
//    its breast's base along the breast's direction now (so the tip most; a breast that faces down, as she bends over,
//    stretches down; one that faces up, as she lies back, settles toward her chest), k = 0.35 (weight - 1);
//  - contact: each point's rest place is its base's matrix now times where it sits from its base in the bind pose;
//    how far a breast has moved toward the other one (sideways, along the line between the two bases) is the mean of
//    its points' moves from rest, the inner ones (nearest the other breast) counting most. When the two together
//    have moved toward each other by more than 5 mm, both are pushed back apart by that much, half each, the inner
//    points most (so the inner sides flatten against each other), times bust_contact. Swaying together (both the same
//    way) moves neither.
// Nothing is taken back: the game writes the points' matrices afresh every frame before its update (taking last
// frame's push back from them fed it into the physics, which ran away). A character is known by her resources record
// (Character +0x8, the one rt_body_files sees); her breasts' bones by the costume model's node numbers (the bone
// matrices' order), noted after her size is put on.
// The arms as drawn: the vertices of her body mesh that follow the arms (ArmMesh, arm_mesh_build), skinned on the CPU
// each frame as the GPU skins them (arm_mesh_skin), for the breasts to meet (arm_contact). See arm_mesh_build.
typedef struct {
    float p[3], nrm[3];  // (its place and normal in the model's space, the bind pose)
    uint8_t slot[4];     // (its bones: slots in ArmMesh.node)
    float wt[4];
} ArmVert;
typedef struct {
    const uint8_t *model;
    int n, nnodes, ncand;
    int node[96];
    ArmVert *v;
    float (*now)[6];  // (this frame: place, normal)
    int *cand;        // (this frame: the ones near the breasts)
    bool live;
} ArmMesh;

#define EXT_MAX 64  // (extra bones a breast: doaxmod.py bust-rig gives up to 53)
#define EXT_NB 12   // (an extra bone's neighbours, at most)
typedef struct {
    uint64_t res;
    int base[2], pts[2][24], npts[2];
    float dir[2][3];        // (the breast's direction from its base, in the base's own frame)
    float local[2][24][3];  // (each point's rest place, in its base's frame)
    float inner[2][24];     // (1: the point nearest the other breast in the bind pose, 0: the furthest)
    float k, contact, firm;
    int arm[2][3];      // (each side's upper arm, forearm and hand joints: MOT08_LeftArm, MOT04_LeftForeArm ...)
    float arm_r[3][2];  // (their radii at each end: upper arm, forearm, hand)
    // (the arms' contact, made smooth: each breast's point pairs that are neighbours in the bind pose, whose middles are
    // tested too; how much a point's push is shared with each other point, by their distance; the pushes as put on
    // last frame)
    uint8_t edge[2][128][2];
    int nedge[2];
    float share[2][24][24];
    float held[2][24][3];
    // (a costume rigged with more breast bones (doaxmod.py bust-rig): each extra bone, OPT_bstx_<side><a>_<b>, and the
    // slots of its two points in pts; how far it sits from the base in the bind pose; its push as put on last frame)
    int num[2][24];
    int ext[2][EXT_MAX][3], next[2];
    float ext_rest[2][EXT_MAX], ext_held[2][EXT_MAX][3];
    // (the extra bones' own physics: each one's neighbours (extra bones sharing a point), its place and speed, where
    // its target was last update; when that was)
    int ext_nb[2][EXT_MAX][EXT_NB], ext_nnb[2][EXT_MAX];
    float ext_x[2][EXT_MAX][3], ext_v[2][EXT_MAX][3], ext_tgt[2][EXT_MAX][3], soft;
    bool ext_live;
    uint64_t ext_time;
    ArmMesh *am;  // (the arms as drawn; NULL: the capsules)
    int pushes, updates, arm_pushes, stage_hits;
    uint64_t mats_now;  // (her bone matrices, as the soft body's update last had them)
    int nodes_total;    // (her costume model's node count)
    float size;  // (bust_size, at least 1)
    float most_push;
} Weight;
static Weight g_weight[32];
static pthread_mutex_t g_weight_lock = PTHREAD_MUTEX_INITIALIZER;

static void arm_mesh_free(Weight *w) {
    if (!w->am) return;
    free(w->am->v), free(w->am->now), free(w->am->cand), free(w->am);
    w->am = NULL;
}

static float half_f(uint16_t h) {
    uint32_t sgn = (uint32_t)(h >> 15) << 31, e = (h >> 10) & 31, m = h & 0x3ff, f;
    if (!e) {
        if (!m) f = sgn;
        else {  // (subnormal)
            e = 113;
            while (!(m & 0x400)) m <<= 1, e--;
            f = sgn | e << 23 | (m & 0x3ff) << 13;
        }
    } else if (e == 31) f = sgn | 0x7f800000u | m << 13;
    else f = sgn | (e + 112) << 23 | m << 13;
    float r;
    memcpy(&r, &f, 4);
    return r;
}

static bool guest_ok(uint64_t a, uint64_t n) { return a >= 0x7000000000ull && a + n <= 0x7320000000ull && a + n > a; }

// The arm mesh: in her costume model's body object (WGT_body..., the one with the most vertices), the vertices whose
// bone weights are 80 % or more on an arm (the upper arm's bone and everything under it: forearm, hand, fingers, twist
// and joint helpers), but none within 3 cm of a breast point in the bind pose (the armpit's skin, beside the breast
// already). Its vertex buffers: the TMCL the game loaded, at the LHeader chunk's +0x38 plus its section 1 offset plus
// VtxLay's offset for the buffer; each object's declarations (MdlGeo object +0x28: +0xc buffer, +0x14 vertex count,
// +0x44 stride, +0x48 element count, elements from +0x58, 8 bytes: +2 offset, +4 type, +6 usage, +7 index; usage 0
// place (3 floats), 3 normal (4 halves), 1 weights and 2 bones (4 halves, 4 bytes; three sets)), its vertices in its
// node's space (GlblMtx), its bone numbers in its palette (its NodeObj). The four strongest bones a vertex has are kept.
static void arm_mesh_build(Weight *w, const uint8_t *m) {
    const uint8_t *nl = chunk(m, "NodeLay"), *gm = chunk(m, "GlblMtx"), *hl = chunk(m, "HieLay");
    const uint8_t *mg = chunk(m, "MdlGeo"), *vl = chunk(m, "VtxLay"), *lh = chunk(m, "LHeader");
    if (!nl || !gm || !hl || !mg || !vl || !lh || w->arm[0][0] < 0 || w->arm[1][0] < 0) return;
    uint32_t nodes = rd32(nl + 0x14);
    if (nodes > 4096) return;
    uint64_t tmcl = *(const uint64_t *)(lh + 0x38);
    uint32_t sec1 = rd32(lh + rd32(lh + 0x20) + 4);
    if (!guest_ok(tmcl, 16)) return;
    int8_t *armside = calloc(nodes, 1);  // (each node: 1 left arm, 2 right, 0 neither)
    for (uint32_t i = 0; i < nodes; i++)
        for (int32_t q = (int32_t)i, hops = 0; q >= 0 && (uint32_t)q < nodes && hops < 64; hops++) {
            if (q == w->arm[0][0]) { armside[i] = 1; break; }
            if (q == w->arm[1][0]) { armside[i] = 2; break; }
            const uint8_t *h = entry(hl, (uint32_t)q);
            int32_t par;
            if (!h) break;
            memcpy(&par, h + 0x40, 4);
            q = par;
        }
    // (the body object: the WGT_body... one with the most vertices, and its palette)
    uint32_t nobj = rd32(mg + 0x14);
    int best = -1, best_n = 0, onode = -1;
    const uint32_t *pal = NULL;
    uint32_t npal = 0;
    for (uint32_t oi = 0; oi < nobj && oi < 64; oi++) {
        const uint8_t *ob = entry(mg, oi);
        if (!ob || strncmp((const char *)ob + 0x60, "WGT_body", 8)) continue;
        const uint8_t *gd = rd32(ob + 0x28) ? ob + rd32(ob + 0x28) : NULL;
        int n = 0;
        for (uint32_t d = 0; gd && d < rd32(gd + 0x14) && d < 16; d++)
            if (entry(gd, d)) n += (int)rd32(entry(gd, d) + 0x14);
        if (n > best_n) best = (int)oi, best_n = n;
    }
    for (uint32_t i = 0; best >= 0 && i < nodes && !pal; i++) {
        const uint8_t *no = entry(nl, i);
        uint32_t size = rd32(no + 0x10), at = 0x50 + ((uint32_t)strlen((const char *)no + 0x50) + 1 + 15) / 16 * 16;
        uint32_t blk = at + 4 <= size ? rd32(no + at) : 0;
        if (blk && blk + 0x60 <= size && rd32(no + blk) == (uint32_t)best)
            onode = (int)i, npal = rd32(no + blk + 4), pal = (const uint32_t *)(no + blk + 0x60);
    }
    if (best < 0 || !pal || npal > 255) { free(armside); return; }
    const float *OW = (const float *)entry(gm, (uint32_t)onode);
    ArmMesh *am = calloc(1, sizeof *am);
    am->model = m;
    int cap = 4096;
    am->v = malloc(sizeof *am->v * (size_t)cap);
    const uint8_t *ob = entry(mg, (uint32_t)best), *gd = ob + rd32(ob + 0x28);
    for (uint32_t d = 0; d < rd32(gd + 0x14) && d < 16; d++) {
        const uint8_t *dc = entry(gd, d);
        if (!dc) continue;
        uint32_t buf = rd32(dc + 0xc), nv = rd32(dc + 0x14), stride = rd32(dc + 0x44), ne = rd32(dc + 0x48);
        int epos = -1, enrm = -1, ewt[3] = {-1, -1, -1}, ejt[3] = {-1, -1, -1};
        int tnrm = 0, twt = 0;
        for (uint32_t e = 0; e < ne && e < 24; e++) {
            const uint8_t *el = dc + 0x58 + 8 * e;
            uint16_t off, type;
            memcpy(&off, el + 2, 2), memcpy(&type, el + 4, 2);
            uint8_t usage = el[6], index = el[7];
            if (usage == 0 && index == 0 && type == 2) epos = off;
            if (usage == 3 && index == 0) enrm = off, tnrm = type;
            if (usage == 1 && index < 3) ewt[index] = off, twt = type;
            if (usage == 2 && index < 3 && type == 5) ejt[index] = off;
        }
        if (epos < 0 || ewt[0] < 0 || ejt[0] < 0 || twt != 11 || (enrm >= 0 && tnrm != 11)) continue;
        uint64_t vb = tmcl + sec1 + rd32(vl + rd32(vl + 0x20) + 4 * buf);
        if (!guest_ok(vb, (uint64_t)nv * stride)) continue;
        for (uint32_t v = 0; v < nv; v++) {
            const uint8_t *vx = (const uint8_t *)(uintptr_t)(vb + (uint64_t)v * stride);
            float bw[12], tot = 0, armw = 0;
            int bn[12], side = 0;
            for (int k = 0; k < 3; k++)
                for (int j = 0; j < 4; j++) {
                    int q = k * 4 + j;
                    uint16_t h;
                    if (ewt[k] < 0 || ejt[k] < 0) { bw[q] = 0, bn[q] = 0; continue; }
                    memcpy(&h, vx + ewt[k] + 2 * j, 2);
                    bw[q] = half_f(h), bn[q] = vx[ejt[k] + j] < npal ? (int)pal[vx[ejt[k] + j]] : -1;
                    if (bw[q] <= 0 || bn[q] < 0 || (uint32_t)bn[q] >= nodes) { bw[q] = 0; continue; }
                    tot += bw[q];
                    if (armside[bn[q]]) armw += bw[q], side = armside[bn[q]];
                }
            if (tot <= 0 || armw < 0.8f * tot) continue;
            float lp[3], P[3], N[3] = {0, 0, 0};
            memcpy(lp, vx + epos, 12);
            for (int ax = 0; ax < 3; ax++) P[ax] = lp[0] * OW[ax] + lp[1] * OW[4 + ax] + lp[2] * OW[8 + ax] + OW[12 + ax];
            bool near = false;  // (beside a breast point already: the armpit)
            for (int sd = 0; sd < 2 && !near; sd++)
                for (int i = 0; i < w->npts[sd] && !near; i++) {
                    const float *g = (const float *)entry(gm, (uint32_t)w->pts[sd][i]);
                    float d2 = 0;
                    for (int ax = 0; ax < 3; ax++) d2 += (P[ax] - g[12 + ax]) * (P[ax] - g[12 + ax]);
                    near = d2 < 0.03f * 0.03f;
                }
            if (near) continue;
            if (enrm >= 0) {
                float ln[3], l = 0;
                for (int ax = 0; ax < 3; ax++) {
                    uint16_t h;
                    memcpy(&h, vx + enrm + 2 * ax, 2);
                    ln[ax] = half_f(h);
                }
                for (int ax = 0; ax < 3; ax++) N[ax] = ln[0] * OW[ax] + ln[1] * OW[4 + ax] + ln[2] * OW[8 + ax], l += N[ax] * N[ax];
                l = sqrtf(l);
                for (int ax = 0; ax < 3; ax++) N[ax] = l > 1e-6f ? N[ax] / l : 0;
            }
            if (am->n >= cap) {
                cap *= 2;
                ArmVert *nv2 = realloc(am->v, sizeof *am->v * (size_t)cap);
                if (!nv2) break;
                am->v = nv2;
            }
            ArmVert *a = &am->v[am->n];
            memset(a, 0, sizeof *a);
            memcpy(a->p, P, 12), memcpy(a->nrm, N, 12);
            for (int t = 0; t < 4; t++) {  // (the four strongest)
                int bi = -1;
                for (int q = 0; q < 12; q++)
                    if (bw[q] > 0 && (bi < 0 || bw[q] > bw[bi])) bi = q;
                if (bi < 0) break;
                int sl = -1;
                for (int z = 0; z < am->nnodes; z++)
                    if (am->node[z] == bn[bi]) sl = z;
                if (sl < 0 && am->nnodes < 96) sl = am->nnodes, am->node[am->nnodes++] = bn[bi];
                if (sl < 0) break;
                a->slot[t] = (uint8_t)sl, a->wt[t] = bw[bi];
                bw[bi] = 0;
            }
            float ws = a->wt[0] + a->wt[1] + a->wt[2] + a->wt[3];
            for (int t = 0; t < 4 && ws > 0; t++) a->wt[t] /= ws;
            (void)side;
            am->n++;
        }
    }
    free(armside);
    if (am->n < 50) {
        LOG("[body] her arms as drawn: only %d vertices found, the capsules instead\n", am->n);
        free(am->v), free(am);
        return;
    }
    am->now = malloc(sizeof *am->now * (size_t)am->n);
    am->cand = malloc(sizeof *am->cand * (size_t)am->n);
    w->am = am;
    LOG("[body] her arms as drawn: %d vertices on %d bones\n", am->n, am->nnodes);
}

// Each frame: the arm vertices where the GPU will draw them (each bone's inverse bind times its matrix now, blended by
// the weights), and the ones near the breasts (within the box round both breasts' points, 6 cm larger) to test.
static void arm_mesh_skin(Weight *w, uint64_t mats) {
    ArmMesh *am = w->am;
    if (!am) return;
    am->live = false;
    const uint8_t *bo = chunk(am->model, "BnOfsMtx");
    if (!bo) return;
    float S[96][16];
    for (int z = 0; z < am->nnodes; z++) {
        const float *Bn = (const float *)entry(bo, (uint32_t)am->node[z]);
        if (!Bn) return;
        mat_mul(Bn, (const float *)(uintptr_t)(mats + (uint64_t)am->node[z] * 0x40), S[z]);
    }
    float lo[3] = {1e9f, 1e9f, 1e9f}, hi[3] = {-1e9f, -1e9f, -1e9f};
    for (int side = 0; side < 2; side++)
        for (int i = 0; i < w->npts[side]; i++) {
            const float *t = (const float *)(uintptr_t)(mats + (uint64_t)w->pts[side][i] * 0x40) + 12;
            for (int ax = 0; ax < 3; ax++) lo[ax] = fminf(lo[ax], t[ax] - 0.06f), hi[ax] = fmaxf(hi[ax], t[ax] + 0.06f);
        }
    am->ncand = 0;
    for (int i = 0; i < am->n; i++) {
        const ArmVert *a = &am->v[i];
        float P[3] = {0, 0, 0}, N[3] = {0, 0, 0}, l = 0;
        for (int t = 0; t < 4 && a->wt[t] > 0; t++) {
            const float *M = S[a->slot[t]];
            for (int ax = 0; ax < 3; ax++) {
                P[ax] += a->wt[t] * (a->p[0] * M[ax] + a->p[1] * M[4 + ax] + a->p[2] * M[8 + ax] + M[12 + ax]);
                N[ax] += a->wt[t] * (a->nrm[0] * M[ax] + a->nrm[1] * M[4 + ax] + a->nrm[2] * M[8 + ax]);
            }
        }
        for (int ax = 0; ax < 3; ax++) l += N[ax] * N[ax];
        l = sqrtf(l);
        float *o = am->now[i];
        for (int ax = 0; ax < 3; ax++) o[ax] = P[ax], o[3 + ax] = l > 1e-6f ? N[ax] / l : 0;
        if (P[0] >= lo[0] && P[0] <= hi[0] && P[1] >= lo[1] && P[1] <= hi[1] && P[2] >= lo[2] && P[2] <= hi[2])
            am->cand[am->ncand++] = i;
    }
    am->live = true;
}

// A breast point against the arms as drawn: its three nearest arm vertices (within 6 cm); their places and normals
// blended (the nearer, the more); behind that surface (inside the arm), pushed out along it by how far. dir: the way
// out of the arm there (for the points near it to wrap round). False when it isn't near an arm.
static bool arm_mesh_query(const ArmMesh *am, const float *p, float *push, float *dir) {
    int nb[3] = {-1, -1, -1};
    float nd[3] = {1e9f, 1e9f, 1e9f};
    for (int c = 0; c < am->ncand; c++) {
        const float *v = am->now[am->cand[c]];
        float d2 = (p[0] - v[0]) * (p[0] - v[0]) + (p[1] - v[1]) * (p[1] - v[1]) + (p[2] - v[2]) * (p[2] - v[2]);
        if (d2 >= nd[2]) continue;
        int k = 2;
        while (k > 0 && d2 < nd[k - 1]) nd[k] = nd[k - 1], nb[k] = nb[k - 1], k--;
        nd[k] = d2, nb[k] = am->cand[c];
    }
    if (nb[0] < 0 || nd[0] > 0.06f * 0.06f) return false;
    float V[3] = {0, 0, 0}, N[3] = {0, 0, 0}, ws = 0, nl = 0;
    for (int k = 0; k < 3 && nb[k] >= 0; k++) {
        const float *v = am->now[nb[k]];
        float wgt = 1 / (sqrtf(nd[k]) + 0.002f);
        for (int ax = 0; ax < 3; ax++) V[ax] += wgt * v[ax], N[ax] += wgt * v[3 + ax];
        ws += wgt;
    }
    for (int ax = 0; ax < 3; ax++) V[ax] /= ws, nl += N[ax] * N[ax];
    nl = sqrtf(nl);
    if (nl < 0.3f * ws) memcpy(N, am->now[nb[0]] + 3, 12), nl = 1;  // (normals that cancel: the nearest's)
    else for (int ax = 0; ax < 3; ax++) N[ax] /= nl;
    if (dir) memcpy(dir, N, 12);
    float depth = (p[0] - V[0]) * N[0] + (p[1] - V[1]) * N[1] + (p[2] - V[2]) * N[2];
    if (depth < 0 && push)
        for (int ax = 0; ax < 3; ax++) push[ax] -= depth * N[ax];
    return true;
}

static int model_node(const uint8_t *nl, uint32_t nodes, const char *name) {
    for (uint32_t i = 0; i < nodes; i++) {
        const uint8_t *no = entry(nl, i);
        if (no && !strcmp((const char *)no + 0x50, name)) return (int)i;
    }
    return -1;
}

static bool model_rigged(const uint8_t *m) {  // (doaxmod.py bust-rig gave it extra breast bones)
    const uint8_t *nl = m ? chunk(m, "NodeLay") : NULL;
    for (uint32_t i = 0; nl && i < rd32(nl + 0x14) && i < 4096; i++) {
        const uint8_t *no = entry(nl, i);
        if (no && !strncmp((const char *)no + 0x50, "OPT_bstx_", 9)) return true;
    }
    return false;
}

static void weight_register(uint64_t resources, const BodySettings *b) {
    // (a girl with no settings: as she is, all 1; still registered when her costume is rigged (doaxmod.py bust-rig):
    // its extra bones must be filled for the drawing (rt_body_palette) and get their physics, whatever her settings)
    static BodySettings as_is;
    if (!as_is.v[0])
        for (int i = 0; i < BODY_NVALUES; i++) as_is.v[i] = 1;
    if (!b) b = &as_is;
    const uint8_t *model0 = (const uint8_t *)(uintptr_t)*(uint64_t *)(uintptr_t)resources;
    bool rigged = model0 && !strncmp((const char *)model0, "TMC", 4) && model_rigged(model0);
    float k = 0.35f * (b->v[BODY_BUST_WEIGHT] - 1);
    if (k > 0.7f) k = 0.7f;
    if (k < -0.3f) k = -0.3f;
    // (contact: for a bigger or heavier bust; as she is, the game's own breasts don't meet)
    float contact = b->v[BODY_BUST_SIZE] > 1.004f || fabsf(k) >= 0.005f ? b->v[BODY_BUST_CONTACT] : 0;
    pthread_mutex_lock(&g_weight_lock);
    Weight *w = NULL;
    for (int i = 0; i < 32 && !w; i++)
        if (g_weight[i].res == resources) w = &g_weight[i];
    if (fabsf(k) < 0.005f && contact < 0.005f && !rigged) {  // (as she is: forget her)
        if (w) arm_mesh_free(w), memset(w, 0, sizeof *w);
        pthread_mutex_unlock(&g_weight_lock);
        return;
    }
    for (int i = 0; i < 32 && !w; i++)
        if (!g_weight[i].res) w = &g_weight[i];
    if (!w) w = &g_weight[resources / 64 % 32];
    arm_mesh_free(w);
    memset(w, 0, sizeof *w);
    const uint8_t *m = (const uint8_t *)(uintptr_t)*(uint64_t *)(uintptr_t)resources;
    const uint8_t *nl = m ? chunk(m, "NodeLay") : NULL, *gm = m ? chunk(m, "GlblMtx") : NULL;
    uint32_t nodes = nl ? rd32(nl + 0x14) : 0;
    for (int side = 0; side < 2 && gm && nodes <= 4096; side++) {
        char a[64], pts[64];
        snprintf(a, sizeof a, "OPT_Breast_%s_base", side ? "Right" : "Left");
        snprintf(pts, sizeof pts, "OPT_ywrk_%s", side ? "Right" : "Left");
        int base = model_node(nl, nodes, a);
        size_t pl = strlen(pts);
        if (base < 0) continue;
        const float *g = (const float *)entry(gm, (uint32_t)base);
        float d[3] = {0, 0, 0}, row2[3], lo = 1e9f, hi = -1e9f;
        for (int r = 0; r < 3; r++)
            row2[r] = g[r * 4] * g[r * 4] + g[r * 4 + 1] * g[r * 4 + 1] + g[r * 4 + 2] * g[r * 4 + 2];
        int n = 0;
        for (uint32_t i = 0; i < nodes && n < 24; i++) {
            const uint8_t *no = entry(nl, i);
            const char *nm = no ? (const char *)no + 0x50 : "";
            if (strncmp(nm, pts, pl) || !isdigit((unsigned char)nm[pl])) continue;
            const float *p = (const float *)entry(gm, i);
            float o[3];
            for (int ax = 0; ax < 3; ax++) o[ax] = p[12 + ax] - g[12 + ax], d[ax] += o[ax];
            for (int r = 0; r < 3; r++)  // (into the base's frame: its rows are its axes in the bind pose)
                w->local[side][n][r] = row2[r] > 1e-12f ? (o[0] * g[r * 4] + o[1] * g[r * 4 + 1] + o[2] * g[r * 4 + 2]) /
                                                              sqrtf(row2[r])
                                                        : 0;
            w->inner[side][n] = fabsf(p[12]);  // (how far from her middle, x = 0; made 1..0 below)
            lo = fminf(lo, w->inner[side][n]), hi = fmaxf(hi, w->inner[side][n]);
            w->num[side][n] = atoi(nm + pl);
            w->pts[side][n++] = (int)i;
        }
        float len = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
        if (n < 4 || len < 1e-5f) continue;
        for (int i = 0; i < n; i++) w->inner[side][i] = hi - lo > 1e-5f ? (hi - w->inner[side][i]) / (hi - lo) : 1;
        // (neighbours: each point's five nearest, in the bind pose after the size; a push is shared by
        // exp(-d^2 / 2 s^2), s twice the mean distance to a nearest neighbour)
        float nn = 0, dist[24][24];
        for (int i = 0; i < n; i++) {
            float m = 1e9f;
            for (int j = 0; j < n; j++) {
                float d2 = 0;
                for (int r = 0; r < 3; r++)
                    d2 += (w->local[side][i][r] - w->local[side][j][r]) * (w->local[side][i][r] - w->local[side][j][r]);
                dist[i][j] = sqrtf(d2);
                if (j != i) m = fminf(m, dist[i][j]);
            }
            nn += m / (float)n;
        }
        float sg = fmaxf(2.0f * nn, 0.005f);
        w->nedge[side] = 0;
        for (int i = 0; i < n; i++) {
            for (int j = 0; j < n; j++) w->share[side][i][j] = j == i ? 1 : expf(-dist[i][j] * dist[i][j] / (2 * sg * sg));
            for (int pick = 0; pick < 5; pick++) {  // (its five nearest, each pair once)
                int best = -1;
                for (int j = 0; j < n; j++) {
                    if (j == i) continue;
                    int rank = 0;
                    for (int q = 0; q < n; q++) rank += q != i && dist[i][q] < dist[i][j];
                    if (rank == pick) best = j;
                }
                bool dup = best < 0;
                for (int e = 0; e < w->nedge[side] && !dup; e++)
                    dup = (w->edge[side][e][0] == best && w->edge[side][e][1] == i) ||
                          (w->edge[side][e][0] == i && w->edge[side][e][1] == best);
                if (!dup && w->nedge[side] < 128)
                    w->edge[side][w->nedge[side]][0] = (uint8_t)i, w->edge[side][w->nedge[side]++][1] = (uint8_t)best;
            }
        }
        for (int r = 0; r < 3; r++)
            w->dir[side][r] = row2[r] > 1e-12f ? (d[0] * g[r * 4] + d[1] * g[r * 4 + 1] + d[2] * g[r * 4 + 2]) /
                                                     (len * sqrtf(row2[r]))
                                               : 0;
        w->base[side] = base, w->npts[side] = n;
        char ex[64];
        snprintf(ex, sizeof ex, "OPT_bstx_%s", side ? "Right" : "Left");
        size_t el = strlen(ex);
        w->next[side] = 0;
        for (uint32_t i = 0; i < nodes && w->next[side] < EXT_MAX; i++) {
            const uint8_t *no = entry(nl, i);
            const char *nm = no ? (const char *)no + 0x50 : "";
            int a = -1, b2 = -1, sa = -1, sb = -1;
            if (strncmp(nm, ex, el) || sscanf(nm + el, "%d_%d", &a, &b2) != 2) continue;
            for (int k = 0; k < n; k++) sa = w->num[side][k] == a ? k : sa, sb = w->num[side][k] == b2 ? k : sb;
            if (sa < 0 || sb < 0) continue;
            int *e = w->ext[side][w->next[side]];
            e[0] = (int)i, e[1] = sa, e[2] = sb;
            float mid[3], l2 = 0;
            for (int r = 0; r < 3; r++) mid[r] = (w->local[side][sa][r] + w->local[side][sb][r]) * .5f, l2 += mid[r] * mid[r];
            w->ext_rest[side][w->next[side]++] = sqrtf(l2);
        }
        for (int k = 0; k < w->next[side]; k++)  // (neighbours: the extra bones that share a point with it)
            for (int j = 0; j < w->next[side] && w->ext_nnb[side][k] < EXT_NB; j++)
                if (j != k && (w->ext[side][j][1] == w->ext[side][k][1] || w->ext[side][j][1] == w->ext[side][k][2] ||
                               w->ext[side][j][2] == w->ext[side][k][1] || w->ext[side][j][2] == w->ext[side][k][2]))
                    w->ext_nb[side][k][w->ext_nnb[side][k]++] = j;
    }
    static const char *const ARM[2][3] = {{"MOT08_LeftArm", "MOT04_LeftForeArm", "MOT05_LeftHand"},
                                          {"MOT14_RightArm", "MOT10_RightForeArm", "MOT11_RightHand"}};
    for (int a = 0; a < 2; a++)
        for (int j = 0; j < 3; j++) w->arm[a][j] = nl && nodes <= 4096 ? model_node(nl, nodes, ARM[a][j]) : -1;
    // (the arm as drawn, measured on Kasumi's body mesh in the bind pose, KAS_KAS_BI_03_A: the median distance of
    // the vertices skinned to each part from its bone line, from its upper end to its lower: upper arm 4.9 to 3.7 cm,
    // forearm 3.9 to 2.5 cm; the hand flat, about 1.5 cm thick. Another girl's by her upper arm's length (Kasumi's
    // 24 cm), and arm_size. The breast points are on the skin (it reaches -0.3 to +0.3 cm beyond them), so no more
    // is added for the breast)
    float t = b ? b->v[BODY_ARM_SIZE] : 1, len = 0;
    const float *ga = gm && w->arm[0][0] >= 0 ? (const float *)entry(gm, (uint32_t)w->arm[0][0]) : NULL;
    const float *ge = gm && w->arm[0][1] >= 0 ? (const float *)entry(gm, (uint32_t)w->arm[0][1]) : NULL;
    for (int ax = 0; ga && ge && ax < 3; ax++) len += (ge[12 + ax] - ga[12 + ax]) * (ge[12 + ax] - ga[12 + ax]);
    len = sqrtf(len);
    t *= len > 0.1f && len < 0.4f ? len / 0.24f : 1;
    static const float R[3][2] = {{0.049f, 0.037f}, {0.039f, 0.025f}, {0.016f, 0.016f}};
    for (int j = 0; j < 3; j++) w->arm_r[j][0] = R[j][0] * t, w->arm_r[j][1] = R[j][1] * t;
    if (w->npts[0] || w->npts[1]) {
        w->size = fmaxf(1, b->v[BODY_BUST_SIZE]);
        w->soft = b->v[BODY_BUST_SOFTNESS];
        w->nodes_total = (int)nodes;
        w->res = resources, w->k = k, w->contact = contact, w->firm = fminf(0.9f, 0.3f * b->v[BODY_BUST_FIRMNESS]);
        arm_mesh_build(w, m);
        LOG("[body] bust weight %.2f (pull %.2f), contact %.2f: %d + %d soft-body points (+ %d + %d more bones), arms %s\n",
            b->v[BODY_BUST_WEIGHT], k, contact, w->npts[0], w->npts[1], w->next[0], w->next[1],
            w->arm[0][2] >= 0 && w->arm[1][2] >= 0 && w->arm[0][0] >= 0 && w->arm[1][0] >= 0 ? "found" : "not found");
    }
    pthread_mutex_unlock(&g_weight_lock);
}

static Weight *weight_of(uint64_t part) {  // (g_weight_lock held)
    if (!part) return NULL;
    uint64_t ch = *(const uint64_t *)(uintptr_t)(part + 8), res = ch ? *(const uint64_t *)(uintptr_t)(ch + 8) : 0;
    for (int i = 0; i < 32 && res; i++)
        if (g_weight[i].res == res) return &g_weight[i];
    return NULL;
}

static void axes(const float *B, float a[3][3]) {  // (a matrix's rows, made unit)
    for (int r = 0; r < 3; r++) {
        float l = sqrtf(B[r * 4] * B[r * 4] + B[r * 4 + 1] * B[r * 4 + 1] + B[r * 4 + 2] * B[r * 4 + 2]);
        for (int ax = 0; ax < 3; ax++) a[r][ax] = l > 1e-6f ? B[r * 4 + ax] / l : 0;
    }
}

static void bust_contact(Weight *w, uint64_t mats) {
    const float *B[2];
    float A[2][3][3], n[3], len = 0;
    for (int side = 0; side < 2; side++) B[side] = (const float *)(uintptr_t)(mats + (uint64_t)w->base[side] * 0x40);
    for (int ax = 0; ax < 3; ax++) n[ax] = B[0][12 + ax] - B[1][12 + ax], len += n[ax] * n[ax];  // (right to left)
    len = sqrtf(len);
    if (len < 1e-4f) return;
    for (int ax = 0; ax < 3; ax++) n[ax] /= len;
    float moved[2], sww[2];
    for (int side = 0; side < 2; side++) {
        axes(B[side], A[side]);
        float s = 0, sw = 0;
        sww[side] = 0;
        for (int i = 0; i < w->npts[side]; i++) {
            const float *t = (const float *)(uintptr_t)(mats + (uint64_t)w->pts[side][i] * 0x40) + 12;
            const float *L = w->local[side][i];
            float l = 0;
            for (int ax = 0; ax < 3; ax++) {
                float rest = B[side][12 + ax] + L[0] * A[side][0][ax] + L[1] * A[side][1][ax] + L[2] * A[side][2][ax];
                l += (t[ax] - rest) * n[ax];
            }
            if (!side) l = -l;  // (toward the other breast: the left one toward -n, the right one toward +n)
            float wi = .25f + .75f * w->inner[side][i], wp = .5f + .5f * w->inner[side][i];
            s += wi * l, sw += wi, sww[side] += wi * wp;
        }
        moved[side] = s / sw, sww[side] /= sw;  // (sww: the push's mean share; the push below moves the mean by c sww)
    }
    float over = moved[0] + moved[1] - 0.005f;
    w->updates++, w->most_push = fmaxf(w->most_push, over + 0.005f);
    if (over <= 0) return;
    for (int side = 0; side < 2; side++) {
        float c = w->contact * over * .5f / sww[side], sgn = side ? -1.f : 1.f;
        for (int i = 0; i < w->npts[side]; i++) {
            float *t = (float *)(uintptr_t)(mats + (uint64_t)w->pts[side][i] * 0x40) + 12;
            float push = c * (.5f + .5f * w->inner[side][i]);
            for (int ax = 0; ax < 3; ax++) t[ax] += sgn * push * n[ax];
        }
    }
    w->pushes++;
}

// The arms: a breast gives way where an arm lies on it, flowing round it. The arm is three tapered capsules a side,
// the size of the arm as drawn: the shoulder joint to the elbow, the elbow to the wrist, and the wrist 8 cm on. So that it looks smooth rather than jagged:
//  - more places are tested than the 18 points: also three along each pair of neighbouring points (each point's five
//    nearest: about 200 places a breast); such a place's push moves both its points, the nearer one fully;
//  - a push is straight out from the arm, by just enough to leave the capsule (the breast wraps round the arm; a
//    first version pushed toward the breast's base instead, which pulled what hangs past the arm back through it and
//    flattened the whole breast);
//  - firmness: part of the push (the pushes' mean, the deeper ones counting more; 30 % times bust_firmness) moves the
//    whole breast; the rest squashes it;
//  - squashing goes as far as a fifth: no point comes nearer its breast's base than 20 % of its distance in the bind
//    pose (a breast can be pressed to about a fifth of its depth, never through her chest); the rest makes a hollow that wraps the arm: the points near a pushed one take a share of it
//    (exp(-d^2 / 2 s^2), s twice the points' spacing; the largest share, not the sum), each straight out from the arm
//    where it is, so the surface curves round the arm's shape rather than dimpling one way;
//  - and eased in time: 65 % of the way to the new push each frame while pressing deeper, 35 % while letting go.
static void arm_push(const float *p, const float *P, const float *Q, const float *B, const float *r, float *out) {
    float u[3], uu = 0, f = 0, v[3], d = 0;
    for (int ax = 0; ax < 3; ax++) u[ax] = Q[ax] - P[ax], uu += u[ax] * u[ax];
    for (int ax = 0; ax < 3; ax++) f += (p[ax] - P[ax]) * u[ax];
    f = uu > 1e-8f ? fminf(1, fmaxf(0, f / uu)) : 0;
    for (int ax = 0; ax < 3; ax++) v[ax] = p[ax] - (P[ax] + f * u[ax]), d += v[ax] * v[ax];
    d = sqrtf(d);
    float lim = r[0] + f * (r[1] - r[0]);  // (tapering from one end to the other)
    if (d >= lim) return;
    if (d < 1e-4f) {  // (on the arm's line: toward the breast's base)
        for (int ax = 0; ax < 3; ax++) v[ax] = B[ax] - p[ax];
        d = sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
        if (d < 1e-5f) return;
        for (int ax = 0; ax < 3; ax++) out[ax] += v[ax] / d * lim;
        return;
    }
    for (int ax = 0; ax < 3; ax++) out[ax] += v[ax] / d * (lim - d);
}

// (the way straight out from the nearest arm capsule at p: where a point near a pressed one moves, so the breast
// curves round the arm)
static bool arm_away(const float *p, const float (*J)[4][3], const bool *arm, float *dir) {
    float best = 1e9f;
    for (int a = 0; a < 2; a++)
        for (int seg = 0; seg < 3 && arm[a]; seg++) {
            const float *P = J[a][seg], *Q = J[a][seg + 1];
            float u[3], uu = 0, f = 0, v[3], d = 0;
            for (int ax = 0; ax < 3; ax++) u[ax] = Q[ax] - P[ax], uu += u[ax] * u[ax];
            for (int ax = 0; ax < 3; ax++) f += (p[ax] - P[ax]) * u[ax];
            f = uu > 1e-8f ? fminf(1, fmaxf(0, f / uu)) : 0;
            for (int ax = 0; ax < 3; ax++) v[ax] = p[ax] - (P[ax] + f * u[ax]), d += v[ax] * v[ax];
            d = sqrtf(d);
            if (d < best && d > 1e-4f) {
                best = d;
                for (int ax = 0; ax < 3; ax++) dir[ax] = v[ax] / d;
            }
        }
    return best < 1e8f;
}

// The extra breast bones (a costume rigged by doaxmod.py bust-rig): each at the middle of its two points as they now are
// (after the weight, the contact and the arms), turned halfway between them; then pressed by the arms on its own, as
// the points are (straight out of the arm, eased, no nearer the base than a fifth of its distance), so the breast takes
// finer shapes than its 18 points could. The game's physics doesn't know them: they follow the points.
static void arm_joints(Weight *w, uint64_t mats, float (*J)[4][3], bool *arm);
static void arm_contact(const Weight *w, const float (*J)[4][3], const bool *arm, const float *B, const float *p,
                        float *push) {
    if (w->am && w->am->live) {
        arm_mesh_query(w->am, p, push, NULL);
        return;
    }
    for (int a = 0; a < 2; a++)
        for (int seg = 0; seg < 3 && arm[a]; seg++) arm_push(p, J[a][seg], J[a][seg + 1], B, w->arm_r[seg], push);
}

// The extra bones' own physics (bust_softness): each is a mass on a spring to its target, the middle of its two points
// as the game's physics, the weight, the contact and the arms left them, damped against the target's own speed (so
// moving with her doesn't drag it), and tied to its neighbours (the extra bones sharing a point), so a jolt spreads
// across the breast as a ripple. Springs at 6 Hz / sqrt(softness) (3 to 12), damping ratio 0.25: it lags a little
// when she moves sharply, wobbles and settles in about half a second. It strays from its target by at most 0.25 x
// softness of the distance between its points (it stays on the surface). Steps of 1/240 s at most, by the real time
// since the last update; a gap over 0.1 s (a cut, a load) or a target moved over 15 cm (put somewhere new) starts it
// again at its target.
static void extras_simulate(Weight *w, uint64_t mats) {
    uint64_t now = plat_now_ns();
    float dt = w->ext_time ? (float)(now - w->ext_time) * 1e-9f : 0;
    w->ext_time = now;
    bool reset = !w->ext_live || dt <= 0 || dt > 0.1f;
    float s = w->soft, f = fminf(12, fmaxf(3, 6 / sqrtf(fmaxf(s, 0.05f)))), om = 6.2831853f * f;
    float kk = om * om, cc = 2 * 0.25f * om, kn = 0.5f * kk;
    int steps = reset ? 0 : (int)ceilf(dt * 240);
    if (steps > 24) steps = 24;
    float h = steps ? dt / (float)steps : 0;
    for (int side = 0; side < 2; side++) {
        int n = w->next[side];
        float tgt[EXT_MAX][3], vt[EXT_MAX][3];
        for (int k = 0; k < n; k++) {
            const int *e = w->ext[side][k];
            const float *A = (const float *)(uintptr_t)(mats + (uint64_t)w->pts[side][e[1]] * 0x40) + 12;
            const float *C = (const float *)(uintptr_t)(mats + (uint64_t)w->pts[side][e[2]] * 0x40) + 12;
            for (int ax = 0; ax < 3; ax++) tgt[k][ax] = (A[ax] + C[ax]) * .5f;
        }
        for (int k = 0; k < n && !reset; k++) {  // (moved more than 15 cm since the last update: put somewhere new)
            float d2 = 0;
            for (int ax = 0; ax < 3; ax++) d2 += (tgt[k][ax] - w->ext_tgt[side][k][ax]) * (tgt[k][ax] - w->ext_tgt[side][k][ax]);
            if (d2 > 0.15f * 0.15f) reset = true, steps = 0;
        }
        for (int k = 0; k < n; k++) {
            for (int ax = 0; ax < 3; ax++) vt[k][ax] = reset ? 0 : (tgt[k][ax] - w->ext_tgt[side][k][ax]) / dt;
            if (reset) memcpy(w->ext_x[side][k], tgt[k], 12), memcpy(w->ext_v[side][k], vt[k], 12);
        }
        for (int st = 0; st < steps; st++) {
            float acc[EXT_MAX][3];
            for (int k = 0; k < n; k++) {
                float o[3], on[3] = {0, 0, 0};
                for (int ax = 0; ax < 3; ax++) o[ax] = w->ext_x[side][k][ax] - tgt[k][ax];
                for (int q = 0; q < w->ext_nnb[side][k]; q++) {  // (its neighbours' strays, on average)
                    int j = w->ext_nb[side][k][q];
                    for (int ax = 0; ax < 3; ax++)
                        on[ax] += (w->ext_x[side][j][ax] - tgt[j][ax]) / (float)w->ext_nnb[side][k];
                }
                for (int ax = 0; ax < 3; ax++)
                    acc[k][ax] = -kk * o[ax] - cc * (w->ext_v[side][k][ax] - vt[k][ax]) +
                                 (w->ext_nnb[side][k] ? kn * (on[ax] - o[ax]) : 0);
            }
            for (int k = 0; k < n; k++)
                for (int ax = 0; ax < 3; ax++) {
                    w->ext_v[side][k][ax] += acc[k][ax] * h;
                    w->ext_x[side][k][ax] += w->ext_v[side][k][ax] * h;
                }
        }
        for (int k = 0; k < n; k++) {  // (on the surface: no further from its target than that)
            const int *e = w->ext[side][k];
            const float *A = (const float *)(uintptr_t)(mats + (uint64_t)w->pts[side][e[1]] * 0x40) + 12;
            const float *C = (const float *)(uintptr_t)(mats + (uint64_t)w->pts[side][e[2]] * 0x40) + 12;
            float d2 = 0, o2 = 0, o[3];
            for (int ax = 0; ax < 3; ax++)
                d2 += (A[ax] - C[ax]) * (A[ax] - C[ax]), o[ax] = w->ext_x[side][k][ax] - tgt[k][ax], o2 += o[ax] * o[ax];
            float lim = 0.25f * fminf(s, 2) * sqrtf(d2), ol = sqrtf(o2);
            if (ol > lim && ol > 1e-6f)
                for (int ax = 0; ax < 3; ax++) {
                    w->ext_x[side][k][ax] = tgt[k][ax] + o[ax] * lim / ol;
                    w->ext_v[side][k][ax] = vt[k][ax];
                }
            memcpy(w->ext_tgt[side][k], tgt[k], 12);
        }
    }
    w->ext_live = true;
}

static int bust_extras(Weight *w, uint64_t mats, float (*was)[3], int *nodes) {
    float J[2][4][3];
    bool arm[2];
    arm_joints(w, mats, J, arm);
    bool sim = w->soft > 0.004f;
    if (sim) extras_simulate(w, mats);
    else w->ext_live = false;
    int n = 0;
    for (int side = 0; side < 2; side++) {
        const float *B = (const float *)(uintptr_t)(mats + (uint64_t)w->base[side] * 0x40) + 12;
        for (int k = 0; k < w->next[side]; k++) {
            const int *e = w->ext[side][k];
            const float *A = (const float *)(uintptr_t)(mats + (uint64_t)w->pts[side][e[1]] * 0x40);
            const float *C = (const float *)(uintptr_t)(mats + (uint64_t)w->pts[side][e[2]] * 0x40);
            float *X = (float *)(uintptr_t)(mats + (uint64_t)e[0] * 0x40);
            for (int r = 0; r < 3; r++) {  // (its axes: halfway between its points', made unit)
                float v[3], l = 0;
                for (int ax = 0; ax < 3; ax++) v[ax] = A[r * 4 + ax] + C[r * 4 + ax], l += v[ax] * v[ax];
                l = sqrtf(l);
                for (int ax = 0; ax < 3; ax++) X[r * 4 + ax] = l > 1e-6f ? v[ax] / l : (r == ax);
                X[r * 4 + 3] = 0;
            }
            float push[3] = {0, 0, 0}, *t = X + 12;
            for (int ax = 0; ax < 3; ax++) t[ax] = (A[12 + ax] + C[12 + ax]) * .5f;
            X[15] = 1;
            if (sim) {  // (its own physics: from where it was, the arms' push straight on it)
                memcpy(t, w->ext_x[side][k], 12);
                arm_contact(w, (const float (*)[4][3])J, arm, B, t, push);
                float q[3], ql = 0, rest = w->ext_rest[side][k], pl = 0;
                for (int ax = 0; ax < 3; ax++) q[ax] = t[ax] + push[ax] - B[ax], ql += q[ax] * q[ax];
                ql = sqrtf(ql);
                if (ql < 0.2f * rest && ql > 1e-5f)
                    for (int ax = 0; ax < 3; ax++) push[ax] += q[ax] / ql * (0.2f * rest - ql);
                for (int ax = 0; ax < 3; ax++) pl += push[ax] * push[ax];
                if (pl > 0) {  // (pressed: moved out, its speed into the arm taken away)
                    pl = sqrtf(pl);
                    float *V = w->ext_v[side][k], vn = 0;
                    for (int ax = 0; ax < 3; ax++) vn += V[ax] * push[ax] / pl;
                    for (int ax = 0; ax < 3; ax++) {
                        t[ax] += push[ax], w->ext_x[side][k][ax] = t[ax];
                        if (vn < 0) V[ax] -= vn * push[ax] / pl;
                    }
                }
                goto placed;
            }
            arm_contact(w, (const float (*)[4][3])J, arm, B, t, push);
            float q[3], ql = 0, rest = w->ext_rest[side][k];
            for (int ax = 0; ax < 3; ax++) q[ax] = t[ax] + push[ax] - B[ax], ql += q[ax] * q[ax];
            ql = sqrtf(ql);
            if (ql < 0.2f * rest && ql > 1e-5f)
                for (int ax = 0; ax < 3; ax++) push[ax] += q[ax] / ql * (0.2f * rest - ql);
            float *H = w->ext_held[side][k], pl = sqrtf(push[0] * push[0] + push[1] * push[1] + push[2] * push[2]);
            float hl = sqrtf(H[0] * H[0] + H[1] * H[1] + H[2] * H[2]), ease = pl > hl ? 0.65f : 0.35f;
            for (int ax = 0; ax < 3; ax++) H[ax] += ease * (push[ax] - H[ax]), t[ax] += H[ax];
        placed:
            if (was && nodes && n < 2 * EXT_MAX) {  // (where the game's points had it: for the stage)
                for (int ax = 0; ax < 3; ax++) was[n][ax] = 0;
                nodes[n++] = e[0];
            }
        }
    }
    return n;
}

static void arm_joints(Weight *w, uint64_t mats, float (*J)[4][3], bool *arm) {
    for (int a = 0; a < 2; a++) {
        arm[a] = false;
        if (w->arm[a][0] < 0 || w->arm[a][1] < 0 || w->arm[a][2] < 0) continue;
        for (int j = 0; j < 3; j++)
            memcpy(J[a][j], (const float *)(uintptr_t)(mats + (uint64_t)w->arm[a][j] * 0x40) + 12, 12);
        float h[3], hl = 0;
        for (int ax = 0; ax < 3; ax++) h[ax] = J[a][2][ax] - J[a][1][ax], hl += h[ax] * h[ax];
        hl = sqrtf(hl);
        if (hl < 1e-4f) continue;
        for (int ax = 0; ax < 3; ax++) J[a][3][ax] = J[a][2][ax] + h[ax] / hl * 0.08f;
        arm[a] = true;
    }
}

static int bust_arms(Weight *w, uint64_t mats) {
    float J[2][4][3];
    bool arm[2] = {false, false};
    for (int a = 0; a < 2; a++) {
        if (w->arm[a][0] < 0 || w->arm[a][1] < 0 || w->arm[a][2] < 0) continue;
        for (int j = 0; j < 3; j++)
            memcpy(J[a][j], (const float *)(uintptr_t)(mats + (uint64_t)w->arm[a][j] * 0x40) + 12, 12);
        float h[3], hl = 0;
        for (int ax = 0; ax < 3; ax++) h[ax] = J[a][2][ax] - J[a][1][ax], hl += h[ax] * h[ax];
        hl = sqrtf(hl);
        if (hl < 1e-4f) continue;
        for (int ax = 0; ax < 3; ax++) J[a][3][ax] = J[a][2][ax] + h[ax] / hl * 0.08f;
        arm[a] = true;
    }
    int pushed = 0;
    for (int side = 0; side < 2; side++) {
        int n = w->npts[side];
        if (!n) continue;
        const float *B = (const float *)(uintptr_t)(mats + (uint64_t)w->base[side] * 0x40) + 12;
        float *t[24], d[24][3], dl[24], deepest = 0;
        for (int i = 0; i < n; i++) t[i] = (float *)(uintptr_t)(mats + (uint64_t)w->pts[side][i] * 0x40) + 12;
        memset(d, 0, sizeof d), memset(dl, 0, sizeof dl);
        // (the points, then three places along each neighbouring pair: a quarter, half and three quarters of the way)
        float R[3] = {0, 0, 0}, rw = 0;
        for (int k = 0; k < n + 3 * w->nedge[side]; k++) {
            int e = (k - n) / 3, i = k < n ? k : w->edge[side][e][0], j = k < n ? k : w->edge[side][e][1];
            float f = k < n ? 0 : 0.25f * (float)((k - n) % 3 + 1), p[3], push[3] = {0, 0, 0};
            for (int ax = 0; ax < 3; ax++) p[ax] = t[i][ax] + f * (t[j][ax] - t[i][ax]);
            arm_contact(w, (const float (*)[4][3])J, arm, B, p, push);
            float l = sqrtf(push[0] * push[0] + push[1] * push[1] + push[2] * push[2]);
            if (l <= 0) continue;
            pushed++;
            for (int ax = 0; ax < 3; ax++) R[ax] += l * push[ax];  // (the whole breast's push: the deeper, the more)
            rw += l;
            for (int q2 = 0; q2 < 2; q2++) {  // (each of its two points, by how near it is: the deepest push it gets)
                int q = q2 ? j : i;
                float g = fminf(1, 2 * (q2 ? f : 1 - f)), lq = l * g;
                if (lq > dl[q]) dl[q] = lq, d[q][0] = push[0] * g, d[q][1] = push[1] * g, d[q][2] = push[2] * g;
            }
            deepest = fmaxf(deepest, l);
        }
        // (firm: half the push moves the whole breast, keeping its shape; the rest makes the hollow, each point taking
        // its own or the largest share of a neighbour's, 0.85 exp(-d^2 / 2 s^2))
        for (int ax = 0; ax < 3 && rw > 0; ax++) R[ax] = w->firm * R[ax] / rw;
        float r[24][3], rl[24];
        for (int i = 0; i < n; i++) {
            rl[i] = 0;
            for (int ax = 0; ax < 3; ax++) r[i][ax] = dl[i] > 0 ? d[i][ax] - R[ax] : 0, rl[i] += r[i][ax] * r[i][ax];
            rl[i] = sqrtf(rl[i]);
        }
        for (int i = 0; i < n; i++) {
            float D[3] = {r[i][0], r[i][1], r[i][2]}, l = rl[i];
            float away[3];
            bool has_away = deepest > 0 && (w->am && w->am->live ? arm_mesh_query(w->am, t[i], NULL, away)
                                                                 : arm_away(t[i], J, arm, away));
            for (int j = 0; j < n && deepest > 0; j++) {  // (its own push, or a neighbour's share if that's more)
                float sh = w->share[side][i][j];
                if (j == i || rl[j] * sh <= l) continue;
                l = rl[j] * sh;  // (that much, straight out from the arm where this point is: round the arm)
                for (int ax = 0; ax < 3; ax++) D[ax] = has_away ? away[ax] * l : r[j][ax] * sh;
            }
            for (int ax = 0; ax < 3; ax++) D[ax] += R[ax];
            // (no nearer the base than a fifth of its distance in the bind pose)
            float rest = sqrtf(w->local[side][i][0] * w->local[side][i][0] + w->local[side][i][1] * w->local[side][i][1] +
                               w->local[side][i][2] * w->local[side][i][2]),
                  q[3], ql = 0;
            for (int ax = 0; ax < 3; ax++) q[ax] = t[i][ax] + D[ax] - B[ax], ql += q[ax] * q[ax];
            ql = sqrtf(ql);
            if (ql < 0.2f * rest && ql > 1e-5f)
                for (int ax = 0; ax < 3; ax++) D[ax] += q[ax] / ql * (0.2f * rest - ql);
            l = sqrtf(D[0] * D[0] + D[1] * D[1] + D[2] * D[2]);
            float *H = w->held[side][i], hl = sqrtf(H[0] * H[0] + H[1] * H[1] + H[2] * H[2]);
            float ease = l > hl ? 0.65f : 0.35f;
            for (int ax = 0; ax < 3; ax++) H[ax] += ease * (D[ax] - H[ax]), t[i][ax] += H[ax];
        }
    }
    return pushed;
}

// The stage (floor, tables, loungers, walls): the game's soft body keeps the points out of it itself; what is done here
// after it (the weight's pull, the breasts' and the arms' pushes) mustn't put them back in. So each point that moved
// here more than 2 mm is tested along the segment from where the game left it to where it is now against the stage's
// collision, every shape of it (the collision layer Stage::CastSegment and Stage::GetGroundHeight use, the current
// stage's +0x30 vector at the index in 0x7000c21a90; FUN_7000379250 with filter 0; the camera's filter, 0x7000d6b900,
// leaves the floor out); on a hit it stops 1 cm (times the bust size) short of the surface, along its normal. The calls
// run on the guest stack below the caller's.
#define STAGE_GET_CURRENT 0x7000380320ull
#define STAGE_LAYER_INDEX 0x7000c21a90ull
#define STAGE_CAST 0x7000379250ull  // (layer, start, end, hit, normal, filter): the nearest hit's shape, or 0

static uint64_t stage_layer(Cpu *c) {  // (c saved by the caller)
    guest_call(c, STAGE_GET_CURRENT);
    uint64_t st = c->x[0], idx = *(const uint64_t *)(uintptr_t)STAGE_LAYER_INDEX;
    if (!st) return 0;
    uint64_t v0 = *(const uint64_t *)(uintptr_t)(st + 0x30), v1 = *(const uint64_t *)(uintptr_t)(st + 0x38);
    if (idx >= (v1 - v0) / 8) return 0;
    return *(const uint64_t *)(uintptr_t)(v0 + idx * 8);
}

static bool stage_cast(Cpu *c, uint64_t layer, uint64_t sp, const float *from, const float *to, uint64_t filter,
                       float *hit, float *normal) {
    float *buf = (float *)(uintptr_t)sp;  // (start, end, hit, normal: 16 bytes each)
    memcpy(buf, from, 12), buf[3] = 0;
    memcpy(buf + 4, to, 12), buf[7] = 0;
    memset(buf + 8, 0, 32);
    c->x[0] = layer, c->x[1] = sp, c->x[2] = sp + 16, c->x[3] = sp + 32, c->x[4] = sp + 48, c->x[5] = filter;
    c->sp = sp - 0x100;
    guest_call(c, STAGE_CAST);
    if (!c->x[0]) return false;
    memcpy(hit, buf + 8, 12), memcpy(normal, buf + 12, 12);
    return true;
}

static int bust_stage(Cpu *c, Weight *w, uint64_t mats, const int *nodes, float (*was)[3], int count) {
    static Cpu saved;  // (g_weight_lock held)
    if (!c) return 0;
    memcpy(&saved, c, sizeof saved);
    uint64_t sp = (saved.sp - 0x100) & ~15ull, layer = 0;
    bool looked = false;
    int hits = 0;
    for (int k = 0; k < count; k++) {
        float *t = (float *)(uintptr_t)(mats + (uint64_t)nodes[k] * 0x40) + 12, d2 = 0;
        for (int ax = 0; ax < 3; ax++) d2 += (t[ax] - was[k][ax]) * (t[ax] - was[k][ax]);
        if (d2 < 0.002f * 0.002f) continue;
        if (!looked) layer = stage_layer(c), looked = true;
        if (!layer) break;
        float h[3], n[3];
        bool hit = stage_cast(c, layer, sp, was[k], t, 0, h, n);
        memcpy(c, &saved, sizeof saved);
        if (!hit) continue;
        float nl = sqrtf(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]), gap = 0.01f * w->size;
        for (int ax = 0; ax < 3; ax++) t[ax] = h[ax] + (nl > 1e-4f ? n[ax] / nl * gap : 0);
        hits++;
    }
    memcpy(c, &saved, sizeof saved);
    return hits;
}

void rt_body_soft_post(Cpu *c, uint64_t part, uint64_t mats) {
    pthread_mutex_lock(&g_weight_lock);
    Weight *w = weight_of(part);
    if (w) w->mats_now = mats;
    if (w && mats) {
        float was[48 + 2 * EXT_MAX][3];  // (where the game left the points: for the stage)
        int nodes[48 + 2 * EXT_MAX], count = 0;
        for (int side = 0; side < 2; side++)
            for (int i = 0; i < w->npts[side]; i++) {
                memcpy(was[count], (const float *)(uintptr_t)(mats + (uint64_t)w->pts[side][i] * 0x40) + 12, 12);
                nodes[count++] = w->pts[side][i];
            }
        for (int side = 0; side < 2; side++)  // (the extra bones: between where the game left their points)
            for (int k = 0; k < w->next[side] && count < 48 + 2 * EXT_MAX; k++) {
                const int *e = w->ext[side][k];
                const float *A = (const float *)(uintptr_t)(mats + (uint64_t)w->pts[side][e[1]] * 0x40) + 12;
                const float *C = (const float *)(uintptr_t)(mats + (uint64_t)w->pts[side][e[2]] * 0x40) + 12;
                for (int ax = 0; ax < 3; ax++) was[count][ax] = (A[ax] + C[ax]) * .5f;
                nodes[count++] = e[0];
            }
        for (int side = 0; side < 2 && w->k; side++) {
            if (!w->npts[side]) continue;
            const float *B = (const float *)(uintptr_t)(mats + (uint64_t)w->base[side] * 0x40);
            float D[3], len = 0;
            for (int ax = 0; ax < 3; ax++)  // (the breast's direction now: its base's axes as they are)
                D[ax] = w->dir[side][0] * B[ax] + w->dir[side][1] * B[4 + ax] + w->dir[side][2] * B[8 + ax];
            for (int ax = 0; ax < 3; ax++) len += D[ax] * D[ax];
            len = sqrtf(len);
            if (len < 1e-5f) continue;
            for (int i = 0; i < w->npts[side]; i++) {
                float *t = (float *)(uintptr_t)(mats + (uint64_t)w->pts[side][i] * 0x40) + 12, r = 0;
                for (int ax = 0; ax < 3; ax++) r += (t[ax] - B[12 + ax]) * D[ax] / len;
                float pull = r > 0 ? w->k * r : 0;
                t[1] -= pull;
            }
        }
        if (w->contact > 0 && w->npts[0] && w->npts[1]) bust_contact(w, mats);
        if (w->contact > 0) arm_mesh_skin(w, mats);
        if (w->contact > 0) w->arm_pushes += bust_arms(w, mats) > 0;
        if (w->next[0] || w->next[1]) bust_extras(w, mats, NULL, NULL);
        w->stage_hits += bust_stage(c, w, mats, nodes, was, count) > 0;
        for (int side = 0; side < 2; side++)  // (each extra bone's offset from its points' middle, for rt_body_palette)
            for (int k = 0; k < w->next[side]; k++) {
                const int *e = w->ext[side][k];
                const float *A = (const float *)(uintptr_t)(mats + (uint64_t)w->pts[side][e[1]] * 0x40) + 12;
                const float *C = (const float *)(uintptr_t)(mats + (uint64_t)w->pts[side][e[2]] * 0x40) + 12;
                const float *X = (const float *)(uintptr_t)(mats + (uint64_t)e[0] * 0x40) + 12;
                for (int ax = 0; ax < 3; ax++) w->ext_held[side][k][ax] = X[ax] - (A[ax] + C[ax]) * .5f;
                if (w->ext_live) memcpy(w->ext_x[side][k], X, 12);
            }
        static int told;
        if (w->updates && w->updates % 300 == 0 && told < 6) {  // (now and then, to see it working)
            told++;
            LOG("[body] bust contact: they moved toward each other up to %.1f cm; pushed apart in %d of %d updates; arms "
                "pressed in on them in %d; kept out of the stage in %d\n",
                w->most_push * 100, w->pushes, w->updates, w->arm_pushes, w->stage_hits);
        }
    }
    pthread_mutex_unlock(&g_weight_lock);
}

void rt_body_files(uint32_t id, uint64_t resources) {
    load();
    const char *code = girl_code(id);
    static uint32_t logged;
    if (!resources || !code) return;
    if (id < 32 && !(logged >> id & 1) && g_nbody) {
        logged |= 1u << id, LOG("[body] %s: character id %u\n", code, id);
        const char *probe = getenv("LARECOMP_BODY_PROBE");
        for (int i = 0; probe && atoi(probe) && i < 0xd8 / 8; i++) {  // (debugging: what each of her files is)
            const uint8_t *f = (const uint8_t *)(uintptr_t)((const uint64_t *)(uintptr_t)resources)[i];
            if (f) LOG("[body probe] %s file %#x (+%#x): %.8s\n", code, i, i * 8, (const char *)f);
        }
    }
    const BodySettings *b = NULL;
    for (int i = 0; i < g_nbody; i++)
        if (!strcmp(g_body[i].code, code)) b = &g_body[i];
    static const int shaped[] = {BODY_BUST_SIZE, BODY_BUTT_SIZE, BODY_THIGH_SIZE, BODY_ARM_SIZE, BODY_CALF_SIZE,
                                 BODY_WAIST_SIZE};
    bool any = false;
    for (size_t k = 0; b && k < sizeof shaped / sizeof *shaped; k++) any |= b->v[shaped[k]] != 1;
    if (!any) {
        weight_register(resources, b);
        return;
    }
    uint8_t *model = (uint8_t *)(uintptr_t)*(uint64_t *)(uintptr_t)resources;  // (the costume model: resources +0x0)
    if (!model || strncmp((const char *)model, "TMC", 4)) return;
    char missing[96];
    int n = shape(model, b, missing, sizeof missing);
    weight_register(resources, b);  // (after the size: the points' rest places are where it puts them)
    static int told;
    if (told++ < 16) {
        char what[256] = "";
        for (size_t k = 0; k < sizeof shaped / sizeof *shaped; k++)
            if (b->v[shaped[k]] != 1)
                snprintf(what + strlen(what), sizeof what - strlen(what), "%s%s %.2f", *what ? ", " : "",
                         BODY_KEYS[shaped[k]].key, b->v[shaped[k]]);
        LOG("[body] %s: %s: %s%s%s\n", code, what,
            n < 0 ? "her costume model isn't understood, left as it is" : n ? "her bones changed" : "already changed",
            *missing ? "; not found:" : "", missing);
    }
}

// ---- LARECOMP_BODY_PROBE=1 (debugging): every 20 s, the accessory physics' colliders as the game has them
// (*0x7000a8c900: the manager; its collider list at +0xc0: count, capacity, items; each 0x7f0 bytes, its kind at
// +0x7e0), the first 0x80 bytes of each as floats, to see what a body setting reached
void rt_body_probe(void) {
    static int on = -1, n;
    static uint64_t next;
    if (on < 0) on = getenv("LARECOMP_BODY_PROBE") && atoi(getenv("LARECOMP_BODY_PROBE"));
    if (!on || n >= 8 || plat_now_ns() < next) return;
    next = plat_now_ns() + 20000000000ull, n++;
    uint64_t mgr = *(volatile uint64_t *)(uintptr_t)0x7000a8c900ull;
    if (!mgr) return;
    uint64_t count = *(uint64_t *)(uintptr_t)(mgr + 0xc0), items = *(uint64_t *)(uintptr_t)(mgr + 0xd0);
    LOG("[body probe] %llu colliders\n", (unsigned long long)count);
    for (uint64_t i = 0; i < count && i < 64 && items; i++) {
        const uint8_t *c = (const uint8_t *)(uintptr_t)*(uint64_t *)(uintptr_t)(items + 8 * i);
        if (!c) continue;
        char line[1024];
        int k = snprintf(line, sizeof line, "[body probe] %2llu kind %llu:", (unsigned long long)i,
                         (unsigned long long)*(const uint64_t *)(c + 0x7e0));
        for (int f = 0; f < 32 && k > 0 && k < (int)sizeof line - 16; f++) {
            float x;
            memcpy(&x, c + 4 * f, 4);
            k += snprintf(line + k, sizeof line - k, " %.3f", x);
        }
        LOG("%s\n", line);
    }
}

// ---- the extra breast bones reach the drawing. Each frame the renderer copies a character's bone matrices into a
// "matrix set" (an array per drawn model, in the renderer's own space: here a translation) and builds each mesh
// object's skinning palette from it (FUN_70002a4bf0: the set is its third argument's third word). It copies only the
// bones the game's own skeleton had, so the extra bones' slots are left zero and their vertices were drawn pulled to
// the origin. Before a palette is built, this fills them from the set's own slots of their two points: halfway between
// them, turned halfway, plus the push the arms gave the bone (bust_extras, ext_held), turned into the set's space by
// the conversion taken at the breast's base (T = inverse(mats[base]) * set[base]: its rotation only). Built from the
// set, the extra bones are always where the points are drawn: at 60 fps the renderer copies the bones at another
// moment than the soft body's update leaves them (a point's slot 5 cm off), and extra bones taken from the live
// matrices then flickered between two places. Which points: from the model itself (rig_model), so every drawing of a
// rigged costume is filled, whoever wears it and wherever (the character select screen builds its girls another way);
// a girl with a record of her own (any girl wearing a rigged costume has one) adds her extra bones' offsets.
static bool inverse_affine(const float *m, float *o) {  // (row vectors; the last column 0 0 0 1)
    float a = m[0], b = m[1], c = m[2], d = m[4], e = m[5], f = m[6], g = m[8], h = m[9], i = m[10];
    float det = a * (e * i - f * h) - b * (d * i - f * g) + c * (d * h - e * g);
    if (fabsf(det) < 1e-12f) return false;
    float r = 1 / det;
    o[0] = (e * i - f * h) * r, o[1] = (c * h - b * i) * r, o[2] = (b * f - c * e) * r, o[3] = 0;
    o[4] = (f * g - d * i) * r, o[5] = (a * i - c * g) * r, o[6] = (c * d - a * f) * r, o[7] = 0;
    o[8] = (d * h - e * g) * r, o[9] = (b * g - a * h) * r, o[10] = (a * e - b * d) * r, o[11] = 0;
    for (int k = 0; k < 3; k++) o[12 + k] = -(m[12] * o[k] + m[13] * o[4 + k] + m[14] * o[8 + k]);
    o[15] = 1;
    return true;
}

// A rigged costume model's extra bones and the two points each sits between (from their names, OPT_bstx_<side><a>_<b>
// and OPT_ywrk_<side><a>, by number), found from its BnOfsMtx chunk: the model's root is the TMC header before it
// whose chunk table holds the chunk's offset. Kept for the last 16 models; checked again on each use.
typedef struct {
    const uint8_t *bo, *m;
    int n, ext[128], a[128], b[128];
} RigModel;
static RigModel g_rig[16];
static int g_rig_next;

static const RigModel *rig_model(const uint8_t *bo) {
    if (!bo || !guest_ok((uint64_t)(uintptr_t)bo, 16) || strncmp((const char *)bo, "BnOfsMtx", 8)) return NULL;
    for (int i = 0; i < 16; i++) {
        RigModel *r = &g_rig[i];
        if (r->bo == bo && !strncmp((const char *)r->m, "TMC", 4) &&
            (!r->n || !strncmp((const char *)entry(chunk(r->m, "NodeLay"), (uint32_t)r->ext[0]) + 0x50, "OPT_bstx_", 9)))
            return r->n ? r : NULL;
    }
    const uint8_t *m = NULL;
    for (uint64_t off = 16; off < 0x200000 && !m; off += 16) {
        const uint8_t *r = bo - off;
        if (!guest_ok((uint64_t)(uintptr_t)r, 0x40)) break;
        if (memcmp(r, "TMC\0", 4)) continue;
        uint32_t n = rd32(r + 0x14), t = rd32(r + 0x20);
        for (uint32_t i = 0; t && n <= 64 && i < n && !m; i++)
            if (rd32(r + t + 4 * i) == off) m = r;
    }
    RigModel *r = &g_rig[g_rig_next++ % 16];
    memset(r, 0, sizeof *r);
    r->bo = bo, r->m = m;
    const uint8_t *nl = m ? chunk(m, "NodeLay") : NULL;
    uint32_t nodes = nl ? rd32(nl + 0x14) : 0;
    for (uint32_t i = 0; i < nodes && i < 4096 && r->n < 128; i++) {
        const char *nm = (const char *)entry(nl, i) + 0x50;
        int sd = !strncmp(nm, "OPT_bstx_Right", 14) ? 1 : !strncmp(nm, "OPT_bstx_Left", 13) ? 0 : -1, na, nb;
        if (sd < 0 || sscanf(nm + (sd ? 14 : 13), "%d_%d", &na, &nb) != 2) continue;
        const char *pre = sd ? "OPT_ywrk_Right" : "OPT_ywrk_Left";
        size_t pl = strlen(pre);
        int ia = -1, ib = -1;
        for (uint32_t j = 0; j < nodes; j++) {
            const char *pn = (const char *)entry(nl, j) + 0x50;
            if (strncmp(pn, pre, pl) || !isdigit((unsigned char)pn[pl])) continue;
            int num = atoi(pn + pl);
            if (num == na) ia = (int)j;
            if (num == nb) ib = (int)j;
        }
        if (ia >= 0 && ib >= 0) r->ext[r->n] = (int)i, r->a[r->n] = ia, r->b[r->n] = ib, r->n++;
    }
    return r->n ? r : NULL;
}

// args: the palette builder's second argument ({its NodeObj block, its matrices' record (+0x48: the model's BnOfsMtx),
// the matrix set}).
void rt_body_palette(uint64_t args) {
    if (!args) return;
    uint64_t mrec = *(const uint64_t *)(uintptr_t)(args + 8), set = *(const uint64_t *)(uintptr_t)(args + 0x10);
    if (!set || !mrec) return;
    uint64_t arr = *(const uint64_t *)(uintptr_t)(set + 8);
    uint32_t count = *(const uint32_t *)(uintptr_t)(set + 0x10), base = *(const uint32_t *)(uintptr_t)(set + 0x14);
    if (!arr || !count) return;
    pthread_mutex_lock(&g_weight_lock);
    const RigModel *rm = rig_model((const uint8_t *)(uintptr_t)*(const uint64_t *)(uintptr_t)(mrec + 0x48));
    if (!rm) {
        pthread_mutex_unlock(&g_weight_lock);
        return;
    }
    Weight *best = NULL;  // (her record, if she has one: the extra bones' offsets from their points' middle)
    float best_err = 1e9f, bestT[16];
    for (int k = 0; k < 32; k++) {
        Weight *w = &g_weight[k];
        if (!w->res || !w->mats_now || !(w->next[0] || w->next[1]) || *(const uint64_t *)(uintptr_t)w->res != (uint64_t)(uintptr_t)rm->m)
            continue;
        int bn = w->base[0], pn = w->pts[0][0];
        if ((uint32_t)bn < base || (uint32_t)pn < base) continue;
        const float *M = (const float *)(uintptr_t)(w->mats_now + (uint64_t)bn * 0x40);
        const float *S = (const float *)(uintptr_t)(arr + (uint64_t)(bn - (int)base) * 0x40);
        float Mi[16], T[16], P[16];
        if (S[15] == 0 || !inverse_affine(M, Mi)) continue;  // (not filled)
        mat_mul(Mi, S, T);
        mat_mul((const float *)(uintptr_t)(w->mats_now + (uint64_t)pn * 0x40), T, P);
        const float *Q = (const float *)(uintptr_t)(arr + (uint64_t)(pn - (int)base) * 0x40);
        float err = 0;
        for (int ax = 0; ax < 3; ax++) err += (P[12 + ax] - Q[12 + ax]) * (P[12 + ax] - Q[12 + ax]);
        if (err < best_err) best_err = err, best = w, memcpy(bestT, T, sizeof T);
    }
    for (int e = 0; e < rm->n; e++) {
        int xn = rm->ext[e], pa = rm->a[e], pb = rm->b[e];
        if ((uint32_t)xn < base || (uint32_t)xn >= base + count || (uint32_t)pa < base || (uint32_t)pb < base ||
            (uint32_t)pa >= base + count || (uint32_t)pb >= base + count)
            continue;
        const float *A = (const float *)(uintptr_t)(arr + (uint64_t)(pa - (int)base) * 0x40);
        const float *C = (const float *)(uintptr_t)(arr + (uint64_t)(pb - (int)base) * 0x40);
        float *X = (float *)(uintptr_t)(arr + (uint64_t)(xn - (int)base) * 0x40);
        for (int r = 0; r < 3; r++) {  // (its axes: halfway between its points', made unit)
            float v[3], l = 0;
            for (int ax = 0; ax < 3; ax++) v[ax] = A[r * 4 + ax] + C[r * 4 + ax], l += v[ax] * v[ax];
            l = sqrtf(l);
            for (int ax = 0; ax < 3; ax++) X[r * 4 + ax] = l > 1e-6f ? v[ax] / l : (r == ax);
            X[r * 4 + 3] = 0;
        }
        float H[3] = {0, 0, 0};
        for (int side = 0; best && side < 2; side++)
            for (int k = 0; k < best->next[side]; k++)
                if (best->ext[side][k][0] == xn) memcpy(H, best->ext_held[side][k], 12);
        for (int ax = 0; ax < 3; ax++)  // (the midpoint, and the push turned into the set's space)
            X[12 + ax] = (A[12 + ax] + C[12 + ax]) * .5f +
                         (best ? H[0] * bestT[ax] + H[1] * bestT[4 + ax] + H[2] * bestT[8 + ax] : 0);
        X[15] = 1;
    }
    pthread_mutex_unlock(&g_weight_lock);
}
