/* save_plan.inc: the plan of uniform coin rolls, read from a save file inside roll_plan.dll (a worker thread of the
 * game). It replaces plan_rolls.py --uniform-binary (kept in test/ as the reference), which needed Python and a
 * helper process, and reads the save the same way:
 *   - the file is a zlib stream with a header {1, raw length, compressed length}; in it the state groups
 *     (SerializedSaveStateGroups) are a second such stream, found in the 128 bytes after that name;
 *   - in the group: the gameplay tag table, the object type table, the GUID index and the object records;
 *   - a coin (BP_MoneyCoin_C) whose generic data names exactly one USD, EUR, JPY or GBP denomination;
 *   - a coin roll (BP_MoneyCoinRoll_C) whose composition data lists its member coins (indices of the GUID index).
 * A roll whose coins are all known and of one denomination is a row of the plan:
 *   "CCSR1", u32 rows, then per row: roll GUID (16), u16 coins, u8 tag length, tag, the coins' GUIDs (16 each).
 * Any surprise in the layout gives no plan, and the game restores the rolls as without the mod.
 * Inflate: miniz 3.0.2 (third_party/miniz, MIT). */

#define MINIZ_NO_STDIO
#define MINIZ_NO_TIME
#define MINIZ_NO_ARCHIVE_APIS
#define MINIZ_NO_DEFLATE_APIS
#define MINIZ_NO_ZLIB_COMPATIBLE_NAMES
#ifndef NDEBUG
#define NDEBUG                        /* miniz's asserts off: they would also put this source path into the DLL */
#endif
#pragma warning(push, 0)
#include "third_party/miniz/miniz.c"
#pragma warning(pop)

#define SP_OUTER_MAX (128u * 1024u * 1024u)
#define SP_GROUP_MAX (768u * 1024u * 1024u)
#define SP_FILE_MAX (512u * 1024u * 1024u)
#define SP_PLAN_MAX (8u * 1024u * 1024u)

static const unsigned char SP_GENERIC[] = "/Script/CashCleanerSim.InteractiveObjectData_Generic";       /* with its \0 */
static const unsigned char SP_COMPOSITION[] = "/Script/CashCleanerSim.InteractiveObjectData_Composition";
static const unsigned char SP_COIN[] = "/Game/Core/Objects/BP_MoneyCoin";
static const unsigned char SP_ROLL[] = "/Game/Core/Objects/BP_MoneyCoinRoll";
static const unsigned char SP_COIN_NAME[] = "BP_MoneyCoin_C";
static const unsigned char SP_ROLL_NAME[] = "BP_MoneyCoinRoll_C";
static const unsigned char SP_GROUPS[] = "SerializedSaveStateGroups";
static const unsigned char SP_NONE_MARK[] = {5, 0, 0, 0, 'N', 'o', 'n', 'e', 0, 0, 0, 0, 0};

typedef struct { const unsigned char *d; size_t n; } SpBuf;

static int sp_u32(SpBuf b, size_t at, uint32_t *v)
{
    if (at > b.n || b.n - at < 4) return 0;
    memcpy(v, b.d + at, 4);
    return 1;
}

/* first index of needle in b[from, to), or -1 */
static ptrdiff_t sp_find(SpBuf b, const unsigned char *needle, size_t m, size_t from, size_t to)
{
    size_t i;
    if (to > b.n) to = b.n;
    if (m == 0 || to < m) return -1;
    for (i = from; i + m <= to; i++) {
        const unsigned char *p = memchr(b.d + i, needle[0], to - m + 1 - i);
        if (!p) return -1;
        i = (size_t)(p - b.d);
        if (memcmp(p, needle, m) == 0) return (ptrdiff_t)i;
    }
    return -1;
}

/* last index i in [from, to - m] of needle in b, or -1 (Python bytes.rfind(needle, from, to)) */
static ptrdiff_t sp_rfind(SpBuf b, const unsigned char *needle, size_t m, size_t from, size_t to)
{
    size_t i;
    if (to > b.n) to = b.n;
    if (m == 0 || to < m || to - m < from) return -1;
    for (i = to - m + 1; i-- > from;)
        if (b.d[i] == needle[0] && memcmp(b.d + i, needle, m) == 0) return (ptrdiff_t)i;
    return -1;
}

/* the zlib stream with its 12-byte header at b + at, of at most maximum bytes; NULL if it is not exactly that */
static unsigned char *sp_inflate(SpBuf b, size_t at, size_t maximum, size_t *out_n)
{
    uint32_t version, raw, length;
    unsigned char *out;
    tinfl_decompressor *t;
    size_t in_n, got;
    tinfl_status status;
    if (!sp_u32(b, at, &version) || !sp_u32(b, at + 4, &raw) || !sp_u32(b, at + 8, &length)) return NULL;
    if (version != 1 || raw == 0 || raw > maximum || length == 0 || length > b.n - at - 12) return NULL;
    out = malloc(raw);
    t = malloc(sizeof(*t));
    if (!out || !t) {
        free(out);
        free(t);
        return NULL;
    }
    tinfl_init(t);
    in_n = length;
    got = raw;
    status = tinfl_decompress(t, b.d + at + 12, &in_n, out, out, &got,
                              TINFL_FLAG_PARSE_ZLIB_HEADER | TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF);
    free(t);
    if (status != TINFL_STATUS_DONE || in_n != length || got != raw) {
        free(out);
        return NULL;
    }
    *out_n = raw;
    return out;
}

/* a saved string: u32 length, then length bytes ending with \0 (or nothing); its bytes with the \0 */
static int sp_string(SpBuf b, size_t at, size_t end, size_t *str, size_t *len, size_t *after)
{
    uint32_t n;
    if (!sp_u32(b, at, &n)) return 0;
    if ((size_t)n > end || at + 4 > end - n) return 0;
    if (n && b.d[at + 4 + n - 1] != 0) return 0;
    *str = at + 4;
    *len = n;
    *after = at + 4 + n;
    return 1;
}

typedef struct { size_t at, len; } SpName;

/* a name table: u32 count (1..limit), then count strings; the names into *names (malloc), the end into *after */
static int sp_names(SpBuf b, size_t at, size_t end, uint32_t limit, SpName **names, uint32_t *count, size_t *after)
{
    uint32_t n, i;
    SpName *list;
    if (!sp_u32(b, at, &n) || n == 0 || n > limit) return 0;
    list = malloc(sizeof(*list) * n);
    if (!list) return 0;
    at += 4;
    for (i = 0; i < n; i++) {
        size_t s, l;
        if (!sp_string(b, at, end, &s, &l, &at)) {
            free(list);
            return 0;
        }
        list[i].at = s;
        list[i].len = l;
    }
    *names = list;
    *count = n;
    *after = at;
    return 1;
}

static int sp_is(SpBuf b, SpName nm, const unsigned char *text, size_t len_with_zero)
{
    return nm.len == len_with_zero && memcmp(b.d + nm.at, text, len_with_zero) == 0;
}

/* Object.Property.Denomination.(USD|EUR|JPY|GBP).<letters and digits>\0 */
static int sp_denomination(SpBuf b, SpName nm)
{
    static const char root[] = "Object.Property.Denomination.";
    const unsigned char *s = b.d + nm.at;
    size_t r = sizeof(root) - 1, i;
    if (nm.len < r + 6 || memcmp(s, root, r) != 0) return 0;
    if (memcmp(s + r, "USD.", 4) && memcmp(s + r, "EUR.", 4) && memcmp(s + r, "JPY.", 4) && memcmp(s + r, "GBP.", 4))
        return 0;
    for (i = r + 4; i < nm.len - 1; i++) {
        unsigned char c = s[i];
        if (!((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'))) return 0;
    }
    return s[nm.len - 1] == 0;
}

/* GUID -> int map (open addressing, grows at half full) */
typedef struct { unsigned char *keys; int32_t *values; size_t cap, count; } SpMap;

static size_t sp_hash(const unsigned char *g)
{
    uint64_t a, c;
    memcpy(&a, g, 8);
    memcpy(&c, g + 8, 8);
    a ^= c * 0x9E3779B97F4A7C15ULL;
    a ^= a >> 29;
    return (size_t)(a * 0xBF58476D1CE4E5B9ULL);
}

static int sp_map_slot(const SpMap *m, const unsigned char *g, size_t *slot)
{
    size_t i = sp_hash(g) & (m->cap - 1);
    for (;;) {
        if (m->values[i] == INT32_MIN) {
            *slot = i;
            return 0;
        }
        if (memcmp(m->keys + i * 16, g, 16) == 0) {
            *slot = i;
            return 1;
        }
        i = (i + 1) & (m->cap - 1);
    }
}

static int sp_map_init(SpMap *m, size_t cap)
{
    size_t i;
    m->cap = cap;
    m->count = 0;
    m->keys = malloc(cap * 16);
    m->values = malloc(cap * sizeof(int32_t));
    if (!m->keys || !m->values) return 0;
    for (i = 0; i < cap; i++) m->values[i] = INT32_MIN;
    return 1;
}

static void sp_map_free(SpMap *m)
{
    free(m->keys);
    free(m->values);
    m->keys = NULL;
    m->values = NULL;
}

static int sp_map_put(SpMap *m, const unsigned char *g, int32_t v)
{
    size_t slot;
    if ((m->count + 1) * 2 > m->cap) {
        SpMap bigger;
        size_t i;
        if (!sp_map_init(&bigger, m->cap * 2)) {
            sp_map_free(&bigger);
            return 0;
        }
        for (i = 0; i < m->cap; i++)
            if (m->values[i] != INT32_MIN) {
                sp_map_slot(&bigger, m->keys + i * 16, &slot);
                memcpy(bigger.keys + slot * 16, m->keys + i * 16, 16);
                bigger.values[slot] = m->values[i];
            }
        bigger.count = m->count;
        sp_map_free(m);
        *m = bigger;
    }
    if (!sp_map_slot(m, g, &slot)) {
        memcpy(m->keys + slot * 16, g, 16);
        m->count++;
    }
    m->values[slot] = v;
    return 1;
}

static int sp_map_get(const SpMap *m, const unsigned char *g, int32_t *v)
{
    size_t slot;
    if (!sp_map_slot(m, g, &slot)) return 0;
    *v = m->values[slot];
    return 1;
}

typedef struct { size_t guid; uint32_t first, count; } SpRoll;   /* offsets into the group; members in a list */

typedef struct {
    unsigned char *file, *outer, *group;
    SpName *tags, *types;
    int32_t *denomination;      /* tag index -> itself if a USD/EUR/JPY/GBP denomination, else -1 */
    SpMap coins, roll_at;
    SpRoll *rolls;
    size_t *members;            /* offsets of member GUIDs in the group */
    size_t nrolls, caprolls, nmembers, capmembers;
} SpWork;

static void sp_free(SpWork *w)
{
    free(w->file);
    free(w->outer);
    free(w->group);
    free(w->tags);
    free(w->types);
    free(w->denomination);
    sp_map_free(&w->coins);
    sp_map_free(&w->roll_at);
    free(w->rolls);
    free(w->members);
}

static int sp_read_file(const wchar_t *path, unsigned char **data, size_t *size)
{
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, NULL);
    LARGE_INTEGER n;
    size_t got = 0;
    if (h == INVALID_HANDLE_VALUE) return 0;
    if (!GetFileSizeEx(h, &n) || n.QuadPart <= 0 || n.QuadPart > SP_FILE_MAX || !(*data = malloc((size_t)n.QuadPart))) {
        CloseHandle(h);
        return 0;
    }
    while (got < (size_t)n.QuadPart) {
        DWORD part;
        DWORD want = (DWORD)min((size_t)n.QuadPart - got, (size_t)1 << 30);
        if (!ReadFile(h, *data + got, want, &part, NULL) || part == 0) break;
        got += part;
    }
    CloseHandle(h);
    if (got != (size_t)n.QuadPart) {
        free(*data);
        *data = NULL;
        return 0;
    }
    *size = got;
    return 1;
}

static int sp_add_member(SpWork *w, size_t at)
{
    if (w->nmembers == w->capmembers) {
        size_t cap = w->capmembers ? w->capmembers * 2 : 4096;
        size_t *more = realloc(w->members, cap * sizeof(*more));
        if (!more) return 0;
        w->members = more;
        w->capmembers = cap;
    }
    w->members[w->nmembers++] = at;
    return 1;
}

/* the plan (malloc) and its size, or NULL */
static char *build_plan(const wchar_t *save, size_t *plan_size)
{
    SpWork w;
    SpBuf file, outer, g;
    size_t outer_n = 0, group_n = 0, types_pos, index_pos, id_start, position, start, i, written = 0;
    ptrdiff_t anchor, first_type, tag_pos;
    uint32_t ntags = 0, ntypes = 0, id_count, state_count, s, composition = UINT32_MAX;
    unsigned char *plan = NULL;
    uint32_t rows = 0, complete = 0;
    int ok = 0;

    memset(&w, 0, sizeof(w));
    *plan_size = 0;
    if (!sp_read_file(save, &w.file, &file.n)) goto done;
    file.d = w.file;
    if (!(w.outer = sp_inflate(file, 0, SP_OUTER_MAX, &outer_n))) goto done;
    free(w.file);
    w.file = NULL;
    outer.d = w.outer;
    outer.n = outer_n;

    /* the state groups: a zlib stream in the 128 bytes after their name */
    anchor = sp_find(outer, SP_GROUPS, sizeof(SP_GROUPS), 0, outer.n);
    if (anchor < 0) goto done;
    for (i = (size_t)anchor; i < (size_t)anchor + 128 && outer.n >= 12 && i < outer.n - 12; i++) {
        const unsigned char *z = outer.d + i + 12;
        if (i + 14 > outer.n || z[0] != 0x78 || (z[1] != 0x01 && z[1] != 0x9c && z[1] != 0xda)) continue;
        if ((w.group = sp_inflate(outer, i, SP_GROUP_MAX, &group_n)) != NULL) break;
    }
    if (!w.group) goto done;
    free(w.outer);
    w.outer = NULL;
    g.d = w.group;
    g.n = group_n;

    /* the object type table (generic data first), then the gameplay tag table just before it */
    first_type = sp_find(g, SP_GENERIC, sizeof(SP_GENERIC), 0, g.n);
    if (first_type < 8) goto done;
    types_pos = (size_t)first_type - 8;
    if (!sp_names(g, types_pos, g.n, 512, &w.types, &ntypes, &index_pos)) goto done;
    if (!sp_is(g, w.types[0], SP_GENERIC, sizeof(SP_GENERIC))) goto done;
    for (s = 0; s < ntypes; s++)
        if (sp_is(g, w.types[s], SP_COMPOSITION, sizeof(SP_COMPOSITION))) {
            composition = s;
            break;
        }
    if (composition == UINT32_MAX) goto done;
    start = types_pos > 65536 ? types_pos - 65536 : 0;
    tag_pos = sp_rfind(g, SP_NONE_MARK, sizeof(SP_NONE_MARK), start, types_pos);
    while (tag_pos >= 0 && (size_t)tag_pos >= start) {
        size_t end;
        if (sp_names(g, (size_t)tag_pos + sizeof(SP_NONE_MARK), types_pos, 4096, &w.tags, &ntags, &end)) {
            if (end == types_pos) break;
            free(w.tags);
            w.tags = NULL;
        }
        tag_pos = sp_rfind(g, SP_NONE_MARK, sizeof(SP_NONE_MARK), start, (size_t)tag_pos);
    }
    if (!w.tags) goto done;
    if (!(w.denomination = malloc(sizeof(int32_t) * ntags))) goto done;
    for (s = 0; s < ntags; s++) w.denomination[s] = sp_denomination(g, w.tags[s]) ? (int32_t)s : -1;

    /* the GUID index (u32 index + GUID per entry), then the object records */
    if (!sp_u32(g, index_pos, &id_count) || id_count == 0 || id_count > 10000000) goto done;
    id_start = index_pos + 4;
    if (!sp_u32(g, id_start + (size_t)id_count * 20, &state_count) || state_count == 0 || state_count > 10000000)
        goto done;
    position = id_start + (size_t)id_count * 20 + 4;
    if (!sp_map_init(&w.coins, 1024) || !sp_map_init(&w.roll_at, 1024)) goto done;

    for (s = 0; s < state_count; s++) {
        uint32_t size, package_length, field_count, f;
        size_t rec, end, cursor, pkg, pkg_len, nm, nm_len, sub, sub_len;
        int coin, roll;
        if (!sp_u32(g, position + 16, &size)) goto done;
        rec = position + 20;
        end = rec + size;
        if (end > g.n || size < 16) goto done;
        if (!sp_u32(g, rec, &package_length)) goto done;
        coin = package_length == sizeof(SP_COIN) && rec + 4 + package_length <= g.n &&
               memcmp(g.d + rec + 4, SP_COIN, sizeof(SP_COIN)) == 0;
        roll = package_length == sizeof(SP_ROLL) && rec + 4 + package_length <= g.n &&
               memcmp(g.d + rec + 4, SP_ROLL, sizeof(SP_ROLL)) == 0;
        if (coin || roll) {
            size_t guid = position;
            if (!sp_string(g, rec, end, &pkg, &pkg_len, &cursor) || !sp_string(g, cursor, end, &nm, &nm_len, &cursor) ||
                !sp_string(g, cursor, end, &sub, &sub_len, &cursor))
                goto done;
            if (sub_len ||
                !(coin ? nm_len == sizeof(SP_COIN_NAME) && memcmp(g.d + nm, SP_COIN_NAME, nm_len) == 0
                       : nm_len == sizeof(SP_ROLL_NAME) && memcmp(g.d + nm, SP_ROLL_NAME, nm_len) == 0)) {
                position = end;
                continue;
            }
            if (!sp_u32(g, cursor, &field_count)) goto done;
            cursor += 4;
            if (field_count > 96) goto done;
            for (f = 0; f < field_count; f++) {
                uint32_t kind, field_size;
                size_t field;
                if (!sp_u32(g, cursor, &kind) || !sp_u32(g, cursor + 4, &field_size)) goto done;
                field = cursor + 8;
                cursor = field + field_size;
                if (cursor > end) goto done;
                if (coin && kind == 0 && field_size >= 12) {
                    /* generic data: custom bytes, 4 more, then the tag indices; one denomination among them */
                    uint32_t custom, count, k, index;
                    size_t count_pos;
                    int32_t found = -1, many = 0;
                    if (!sp_u32(g, field, &custom)) goto done;
                    count_pos = field + custom + 8;
                    if (count_pos + 4 > cursor) continue;
                    sp_u32(g, count_pos, &count);
                    if (count_pos + 4 + (size_t)count * 4 != cursor) continue;
                    for (k = 0; k < count; k++) {
                        sp_u32(g, count_pos + 4 + (size_t)k * 4, &index);
                        if (index < ntags && w.denomination[index] >= 0) {
                            if (found < 0) found = (int32_t)index;
                            else if (found != (int32_t)index) many = 1;
                        }
                    }
                    if (found >= 0 && !many && !sp_map_put(&w.coins, g.d + guid, found)) goto done;
                }
                if (roll && kind == composition && field_size >= 16) {
                    /* composition data: u32 count, then the members' indices in the GUID index */
                    uint32_t count, k, index, check;
                    size_t first = w.nmembers;
                    int whole = 1;
                    if (!sp_u32(g, field, &count)) goto done;
                    if (count == 0 || count > 1024 || 12 + (size_t)count * 4 != field_size) continue;
                    for (k = 0; k < count; k++) {
                        size_t at;
                        sp_u32(g, field + 4 + (size_t)k * 4, &index);
                        if (index >= id_count) { whole = 0; break; }
                        at = id_start + (size_t)index * 20;
                        if (!sp_u32(g, at, &check) || check != index) { whole = 0; break; }
                        if (!sp_add_member(&w, at + 4)) goto done;
                    }
                    if (!whole) {
                        w.nmembers = first;
                        continue;
                    }
                    {
                        int32_t known;
                        size_t r;
                        if (sp_map_get(&w.roll_at, g.d + guid, &known)) {
                            r = (size_t)known;          /* the same roll again: its members replaced, its place kept */
                        } else {
                            if (w.nrolls == w.caprolls) {
                                size_t cap = w.caprolls ? w.caprolls * 2 : 1024;
                                SpRoll *more = realloc(w.rolls, cap * sizeof(*more));
                                if (!more) goto done;
                                w.rolls = more;
                                w.caprolls = cap;
                            }
                            r = w.nrolls++;
                            if (!sp_map_put(&w.roll_at, g.d + guid, (int32_t)r)) goto done;
                        }
                        w.rolls[r].guid = guid;
                        w.rolls[r].first = (uint32_t)first;
                        w.rolls[r].count = count;
                    }
                }
            }
            if (cursor != end) goto done;
        }
        position = end;
    }

    /* the rows: rolls whose coins are all known and of one denomination */
    if (!(plan = malloc(SP_PLAN_MAX))) goto done;
    memcpy(plan, "CCSR1", 5);
    written = 9;
    for (i = 0; i < w.nrolls; i++) {
        const SpRoll *r = &w.rolls[i];
        int32_t tag = -1, t;
        uint32_t k;
        int uniform = 1, known = 1;
        uint16_t n16;
        unsigned char tag_len;
        for (k = 0; k < r->count; k++) {
            if (!sp_map_get(&w.coins, g.d + w.members[r->first + k], &t)) { known = 0; break; }
            if (tag < 0) tag = t;
            else if (t != tag) uniform = 0;
        }
        if (!known) continue;
        complete++;
        if (!uniform) continue;
        if (w.tags[tag].len - 1 > 255) goto done;
        tag_len = (unsigned char)(w.tags[tag].len - 1);
        if (written + 16 + 3 + tag_len + (size_t)r->count * 16 >= SP_PLAN_MAX) goto done;
        memcpy(plan + written, g.d + r->guid, 16);
        n16 = (uint16_t)r->count;
        memcpy(plan + written + 16, &n16, 2);
        plan[written + 18] = tag_len;
        memcpy(plan + written + 19, g.d + w.tags[tag].at, tag_len);
        written += 19 + tag_len;
        for (k = 0; k < r->count; k++) {
            memcpy(plan + written, g.d + w.members[r->first + k], 16);
            written += 16;
        }
        rows++;
    }
    if (!complete || !rows) goto done;
    memcpy(plan + 5, &rows, 4);
    ok = 1;

done:
    sp_free(&w);
    if (!ok) {
        free(plan);
        return NULL;
    }
    *plan_size = written;
    return (char *)plan;
}
