/* ------------------------------------------------------------------ content_cache
 *
 * UContainerObjectComponent "content adding" (exe 0x418F5C0 in the 2026-08-26 build): for every object id a container
 * receives (on a loaded save: every pack on every pallet, 15 000 on the user's save) the game builds a temporary
 * visual object from the object's stored state (pool GetVisualObjectFromId: a full Blueprint Initialize), reads its
 * class, volume, bounds, one more vector and its gameplay tags into a 0xF0-byte record, appends that to the
 * container's ContentData (and the volume to ContentVolume) and returns the object to the pool. The real visual
 * objects are made afterwards, from ContentData. Packs whose stored states agree make the same record.
 *
 * content_cache keys a stored state (object class; per data struct its type; the gameplay tags of the generic data;
 * the number of inner states and the atomic states of the composition; the saved volume) and keeps the first
 * record the game made for each key. Mode 1 (validate): the game still makes every record, each later one is
 * compared with the kept one and the differences are counted (ccs_perf_stats). Mode 2 (skip): for a key seen
 * before, the kept record is copied (the game's own copy constructor) with the new id into ContentData, and the
 * volume added, without the temporary object. Records that carry instancing visual data (bills, coins) are never
 * kept. Anything unexpected (no stored state, an unusual state) takes the game's own path.
 *
 * Record (0xF0): +0x00 FGuid; +0x10 TSoftClassPtr (weak ptr 8, FSoftObjectPath 0x20); +0x38 float volume;
 * +0x40 FBox (0x38); +0x78 FVector; +0x90 FGameplayTagContainer (GameplayTags, ParentTags); +0xB0 bool;
 * +0xB8 TOptional<FInteractiveObjectVisualData> (value 0x30, bIsSet at +0xE8).
 */

#include <stdlib.h>                       /* _wcstoui64 */

#define CA_FUNC "48 89 5C 24 20 55 56 57 41 54 41 55 41 56 41 57 48 8D AC 24 00 FF FF FF 48 81 EC 00 02 00 00 " \
                "48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 85 E8 00 00 00 4C 8B F9 45 33 F6 48 8D 4D 08 4C 89 75 F8 " \
                "4C 89 75 00 4D 8B E0 4C 8B EA E8 ?? ?? ?? ?? 41 0F 10 04 24 49 8D BF ?? ?? ?? ?? 4C 8B 0F 48 63 47 08"
#define CA_DATA_DISP 0x55                         /* lea rdi, [r15 + ContentData] */
#define CA_GETOBJ_SITE 0xD9                       /* mov rcx, r13; call GetVisualObjectFromId */
#define CA_GETOBJ_CALL "49 8B CD E8 ?? ?? ?? ?? 48 8B D8 48 85 C0"
#define CA_VOLUME_SITE 0x19E                      /* addss xmm0, [r15 + ContentVolume] */
#define CA_VOLUME_ADD "F3 41 0F 58 87 ?? ?? ?? ?? F3 41 0F 11 87"
#define CA_APPEND_SITE 0x2FF                      /* ContentData.Add(record), return the object to the pool */
#define CA_APPEND "48 63 77 08 8D 46 01 89 47 08 3B 47 0C 76 0A 8B D6 48 8B CF E8 ?? ?? ?? ?? 48 69 CE F0 00 00 00 " \
                  "48 8D 55 F8 48 03 0F E8 ?? ?? ?? ?? 33 D2 48 8B CB E8 ?? ?? ?? ?? B3 01"
#define CA_GETOBJ "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 48 89 7C 24 20 41 56 48 83 EC 30 49 8B E9 4D 8B F0 " \
                  "48 8B DA 48 8B F9 E8 ?? ?? ?? ?? BA 10 00 00 00 48 8B CB 48 8D B0 ?? ?? ?? ?? E8 ?? ?? ?? ?? " \
                  "4C 8B C3 8B D0 48 8B CE E8 ?? ?? ?? ?? 83 F8 FF 74 ?? 48 98 48 6B D0 68 33 C0 48 03 16 48 8D 52 10"
#define CA_REC 0xF0
#define CA_ELEM 0x68                              /* TSet element of TPair<FGuid, FInteractiveObjectState> */
#define CA_SLOTS 8192
#define CA_LOG_DIFFS 16

typedef unsigned char (*CaAddFn)(BYTE *container, BYTE *pool, const BYTE *guid);
typedef BYTE *(*CaBankFn)(BYTE *pool);
typedef DWORD (*CaHashFn)(const BYTE *data, int len);
typedef int (*CaFindFn)(BYTE *set, DWORD hash, const BYTE *key);
typedef void (*CaGrowFn)(TArr *arr, int old_num);
typedef void (*CaCopyFn)(BYTE *dst, const BYTE *src);

typedef struct { ULONGLONG key; BYTE *rec; } CaSlot;

static Patch g_content = {"content_cache"};
static CaAddFn g_ca_orig;
static CaBankFn g_ca_bank;
static CaHashFn g_ca_hash;
static CaFindFn g_ca_find;
static CaGrowFn g_ca_grow;
static CaCopyFn g_ca_copy;
static int g_ca_mode, g_ca_tried, g_ca_data, g_ca_volume, g_ca_set;
static int g_st_class, g_st_path, g_st_data, g_gen_tags, g_comp_inner, g_comp_atomic, g_vol_value;
static DWORD g_ca_names[4];                       /* FName comparison indices of the classes whose records are reused */
static int g_ca_nnames;
static ULONG_PTR g_ss_generic, g_ss_comp, g_ss_volume, g_ss_modifier;
static int g_mod_map;                             /* FInteractiveObjectData_Modifier::Modifiers (TMap) */
static unsigned c_mod_states, c_mod_packs;
static CaSlot g_ca_slots[CA_SLOTS];
static unsigned g_ca_keys, g_ca_logged;
static unsigned c_calls, c_present, c_nostate, c_nokey, c_hits, c_built, c_kept, c_same, c_diff, c_visual, c_full;
static unsigned c_diff_field[8], c_other_same, c_other_diff;

static ULONGLONG ini_u64(const wchar_t *key)
{
    wchar_t path[MAX_PATH], buf[64];
    _snwprintf_s(path, MAX_PATH, _TRUNCATE, L"%sccs_perf.ini", g_dir);
    GetPrivateProfileStringW(L"patch", key, L"0", buf, 64, path);
    return _wcstoui64(buf, NULL, 10);
}

static ULONGLONG fnv(ULONGLONG h, const void *p, size_t n)
{
    const BYTE *b = (const BYTE *)p;
    while (n--) {
        h ^= *b++;
        h *= 0x100000001B3ULL;
    }
    return h;
}

static BYTE *rel_target(BYTE *call)               /* E8 rel32 */
{
    return call + 5 + *(LONG *)(call + 1);
}

/* entries of a TMap: its TSparseArray's array count minus its free indices */
static int ca_map_count(const BYTE *map)
{
    return *(const int *)(map + 8) - *(const int *)(map + 0x34);
}

/* the stored state has saved modifiers (dirt, wetness, ink, goo, ...) */
static int ca_state_modified(const BYTE *state)
{
    const TArr *data = (const TArr *)(state + g_st_data);
    int i;
    if (!g_ss_modifier || g_mod_map < 0 || !data->data || data->num <= 0 || data->num > 64) return 0;
    for (i = 0; i < data->num; i++) {
        const BYTE *type = *(BYTE *const *)(data->data + (SIZE_T)i * 16);
        const BYTE *mem = *(BYTE *const *)(data->data + (SIZE_T)i * 16 + 8);
        if ((ULONG_PTR)type == g_ss_modifier && mem) return ca_map_count(mem + g_mod_map) > 0;
    }
    return 0;
}

static const BYTE *ca_state(BYTE *set, const BYTE *guid)
{
    int idx = g_ca_find(set, g_ca_hash(guid, 16), guid);
    if (idx < 0 || !*(BYTE **)set) return NULL;
    return *(BYTE **)set + (SIZE_T)idx * CA_ELEM + 0x10;
}

/* the gameplay tags of a stored state's generic data into the hash; 0 when there are none to read */
static int ca_hash_tags(ULONGLONG *h, const BYTE *state)
{
    const TArr *data = (const TArr *)(state + g_st_data);
    int i;
    if (!data->data || data->num <= 0 || data->num > 64) return 0;
    for (i = 0; i < data->num; i++) {
        const BYTE *type = *(BYTE *const *)(data->data + (SIZE_T)i * 16);
        const BYTE *mem = *(BYTE *const *)(data->data + (SIZE_T)i * 16 + 8);
        if ((ULONG_PTR)type == g_ss_generic && mem) {
            const TArr *tags = (const TArr *)(mem + g_gen_tags);
            if (tags->num < 0 || tags->num > 256 || (tags->num && !tags->data)) return 0;
            *h = fnv(*h, &tags->num, 4);
            if (tags->num) *h = fnv(*h, tags->data, (size_t)tags->num * 8);
            return 1;
        }
    }
    return 0;
}

/* 0: the state does not make a key (then the game's own path is taken). For the reused classes (packs) the key also
   holds the tags of the first and the last inner state (the bottom and the top bill: denomination, fake, rare, marks),
   which pick the pack's materials. */
static ULONGLONG ca_key(BYTE *set, const BYTE *state, int inner_bills)
{
    ULONGLONG h = 0xCBF29CE484222325ULL;
    const BYTE *cls = *(BYTE *const *)(state + g_st_class);
    const TArr *data = (const TArr *)(state + g_st_data);
    int i;
    if (!cls || !data->data || data->num <= 0 || data->num > 64) return 0;
    h = fnv(h, &cls, sizeof cls);
    {
        int worn = ca_state_modified(state);                     /* worn packs are not drawn as instances */
        h = fnv(h, &worn, 4);
    }
    for (i = 0; i < data->num; i++) {
        const BYTE *type = *(BYTE *const *)(data->data + (SIZE_T)i * 16);
        const BYTE *mem = *(BYTE *const *)(data->data + (SIZE_T)i * 16 + 8);
        ULONG_PTR t = (ULONG_PTR)type;
        h = fnv(h, &type, sizeof type);
        if (!mem) continue;
        if (t == g_ss_generic) {
            const TArr *tags = (const TArr *)(mem + g_gen_tags);
            if (tags->num < 0 || tags->num > 256 || (tags->num && !tags->data)) return 0;
            h = fnv(h, &tags->num, 4);
            if (tags->num) h = fnv(h, tags->data, (size_t)tags->num * 8);
        } else if (t == g_ss_comp) {
            const TArr *inner = (const TArr *)(mem + g_comp_inner);
            h = fnv(h, &inner->num, 4);
            h = fnv(h, mem + g_comp_atomic, 4);
            if (inner_bills && inner->num > 0) {
                const BYTE *first, *last;
                if (!inner->data) return 0;
                first = ca_state(set, inner->data);
                last = ca_state(set, inner->data + (SIZE_T)(inner->num - 1) * 16);
                if (!first || !last || !ca_hash_tags(&h, first) || !ca_hash_tags(&h, last)) return 0;
            }
        } else if (t == g_ss_volume) {
            h = fnv(h, mem + g_vol_value, 4);
        }
    }
    return h ? h : 1;
}

static CaSlot *ca_slot(ULONGLONG key)
{
    unsigned i = (unsigned)(key ^ (key >> 32)) & (CA_SLOTS - 1), n;
    for (n = 0; n < CA_SLOTS; n++, i = (i + 1) & (CA_SLOTS - 1))
        if (!g_ca_slots[i].key || g_ca_slots[i].key == key) return &g_ca_slots[i];
    return NULL;
}

static int ca_tags_equal(const BYTE *a, const BYTE *b)
{
    int k;
    for (k = 0; k < 2; k++) {
        const TArr *x = (const TArr *)(a + k * 16), *y = (const TArr *)(b + k * 16);
        if (x->num != y->num) return 0;
        if (x->num > 0 && memcmp(x->data, y->data, (size_t)x->num * 8) != 0) return 0;
    }
    return 1;
}

/* is the stored state's class one whose records are reused (its asset name, state + 0x18 FSoftObjectPath)? */
static int ca_allowed(const BYTE *state)
{
    /* objectClass: TSoftClassPtr = weak pointer (8), FSoftObjectPath{PackageName, AssetName, SubPath}: the asset name */
    DWORD name = *(const DWORD *)(state + g_st_path + 0x10);
    int i;
    for (i = 0; i < g_ca_nnames; i++) if (g_ca_names[i] == name) return 1;
    return 0;
}

static int ca_visual_equal(const BYTE *a, const BYTE *b)
{
    const TArr *ma = (const TArr *)(a + 0xC0), *mb = (const TArr *)(b + 0xC0);
    const TArr *ca = (const TArr *)(a + 0xD8), *cb = (const TArr *)(b + 0xD8);
    if (a[0xE8] != b[0xE8]) return 0;
    if (!a[0xE8]) return 1;
    if (memcmp(a + 0xB8, b + 0xB8, 8) || a[0xD0] != b[0xD0]) return 0;
    if (ma->num != mb->num || (ma->num > 0 && memcmp(ma->data, mb->data, (size_t)ma->num * 8))) return 0;
    if (ca->num != cb->num || (ca->num > 0 && memcmp(ca->data, cb->data, (size_t)ca->num * 4))) return 0;
    return 1;
}

/* bit per differing field: class, class path, volume, bounds, vector, tags, instancing flags, visual data */
static int ca_compare(const BYTE *a, const BYTE *b)
{
    int m = 0;
    if (memcmp(a + 0x10, b + 0x10, 8)) m |= 1;
    if (memcmp(a + 0x18, b + 0x18, 16) || *(const int *)(a + 0x30) != *(const int *)(b + 0x30)) m |= 2;
    if (memcmp(a + 0x38, b + 0x38, 4)) m |= 4;
    if (memcmp(a + 0x40, b + 0x40, 0x31)) m |= 8;
    if (memcmp(a + 0x78, b + 0x78, 0x18)) m |= 16;
    if (!ca_tags_equal(a + 0x90, b + 0x90)) m |= 32;
    if (a[0xB0] != b[0xB0] || a[0xE8] != b[0xE8]) m |= 64;
    if (!ca_visual_equal(a, b)) m |= 128;
    return m;
}

static void ca_log_diff(int m, const BYTE *kept, const BYTE *made, const BYTE *state)
{
    const double *bk = (const double *)(kept + 0x40), *bm = (const double *)(made + 0x40);
    const double *vk = (const double *)(kept + 0x78), *vm = (const double *)(made + 0x78);
    const TArr *data = (const TArr *)(state + g_st_data);
    char types[200];
    int i, k = 0;
    types[0] = 0;
    for (i = 0; i < data->num && k < 180; i++) {
        const BYTE *type = *(BYTE *const *)(data->data + (SIZE_T)i * 16);
        const BYTE *mem = *(BYTE *const *)(data->data + (SIZE_T)i * 16 + 8);
        ULONG_PTR t = (ULONG_PTR)type;
        if (t == g_ss_comp && mem)
            k += _snprintf_s(types + k, sizeof types - k, _TRUNCATE, "comp(%d,%d) ", ((const TArr *)(mem + g_comp_inner))->num,
                             *(const int *)(mem + g_comp_atomic));
        else if (t == g_ss_volume && mem)
            k += _snprintf_s(types + k, sizeof types - k, _TRUNCATE, "vol(%g) ", *(const float *)(mem + g_vol_value));
        else if (t == g_ss_generic) k += _snprintf_s(types + k, sizeof types - k, _TRUNCATE, "gen ");
        else k += _snprintf_s(types + k, sizeof types - k, _TRUNCATE, "%p ", (void *)type);
    }
    if (m & 128) {
        const TArr *mk = (const TArr *)(kept + 0xC0), *mm = (const TArr *)(made + 0xC0);
        const TArr *ck = (const TArr *)(kept + 0xD8), *cm = (const TArr *)(made + 0xD8);
        note("content_cache: visual data: mesh %s, materials %d/%d %p %p / %p %p, wpo %d/%d, custom data %d/%d first %g/%g",
             memcmp(kept + 0xB8, made + 0xB8, 8) ? "differs" : "same", mk->num, mm->num,
             mk->num > 0 ? *(void **)mk->data : NULL, mk->num > 1 ? *(void **)(mk->data + 8) : NULL,
             mm->num > 0 ? *(void **)mm->data : NULL, mm->num > 1 ? *(void **)(mm->data + 8) : NULL, kept[0xD0], made[0xD0],
             ck->num, cm->num, ck->num > 0 ? *(float *)ck->data : 0.0, cm->num > 0 ? *(float *)cm->data : 0.0);
    }
    note("content_cache: record differs (0x%02X): kept bounds %.3f %.3f %.3f .. %.3f %.3f %.3f vector %.3f %.3f %.3f; "
         "made bounds %.3f %.3f %.3f .. %.3f %.3f %.3f vector %.3f %.3f %.3f; state %s", m, bk[0], bk[1], bk[2], bk[3], bk[4],
         bk[5], vk[0], vk[1], vk[2], bm[0], bm[1], bm[2], bm[3], bm[4], bm[5], vm[0], vm[1], vm[2], types);
}

static unsigned char ca_add(BYTE *container, BYTE *pool, const BYTE *guid)
{
    TArr *cd = (TArr *)(container + g_ca_data);
    const BYTE *state = NULL;
    BYTE *bank, *set;
    ULONGLONG key;
    CaSlot *slot;
    unsigned char r;
    int i;
    c_calls++;
    for (i = 0; i < cd->num; i++)
        if (GEQ(cd->data + (SIZE_T)i * CA_REC, guid)) {
            c_present++;
            return 0;
        }
    bank = g_ca_bank(pool);
    set = bank ? bank + g_ca_set : NULL;
    if (set) state = ca_state(set, guid);
    if (!state) {
        c_nostate++;
        return g_ca_orig(container, pool, guid);
    }
    if (ca_state_modified(state)) {
        c_mod_states++;
        if (ca_allowed(state)) c_mod_packs++;
    }
    key = ca_key(set, state, ca_allowed(state));
    slot = key ? ca_slot(key) : NULL;
    if (!slot) {
        if (key) c_full++; else c_nokey++;
        return g_ca_orig(container, pool, guid);
    }
    if (slot->rec && g_ca_mode == 2 && ca_allowed(state)) {
        int n = cd->num;
        BYTE *dst;
        *(float *)(container + g_ca_volume) += *(const float *)(slot->rec + 0x38);
        cd->num = n + 1;
        if (cd->num > cd->max) g_ca_grow(cd, n);
        dst = cd->data + (SIZE_T)n * CA_REC;
        g_ca_copy(dst, slot->rec);
        memcpy(dst, guid, 16);
        c_hits++;
        return 1;
    }
    r = g_ca_orig(container, pool, guid);
    c_built++;
    if (r && cd->num > 0) {
        const BYTE *last = cd->data + (SIZE_T)(cd->num - 1) * CA_REC;
        if (!GEQ(last, guid)) return r;
        if (last[0xE8] || last[0xB0]) c_visual++;
        if (!slot->rec) {
            BYTE *keep = (BYTE *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, CA_REC);
            if (keep) {
                g_ca_copy(keep, last);
                slot->rec = keep;
                slot->key = key;
                g_ca_keys++;
                c_kept++;
            }
        } else {
            int m = ca_compare(slot->rec, last), b;
            if (!ca_allowed(state)) {
                if (m) c_other_diff++; else c_other_same++;
            } else if (!m) {
                c_same++;
            } else {
                c_diff++;
                for (b = 0; b < 8; b++) if (m & (1 << b)) c_diff_field[b]++;
                if (g_ca_logged < CA_LOG_DIFFS) {
                    g_ca_logged++;
                    ca_log_diff(m, slot->rec, last, state);
                }
            }
        }
    }
    return r;
}

static void find_content(void)
{
    Pat p, call, vol, app, get;
    BYTE *f[4], *fn, *getobj, *c;
    int n, i = 0, data, volume;
    pat(&p, CA_FUNC);
    pat(&call, CA_GETOBJ_CALL);
    pat(&vol, CA_VOLUME_ADD);
    pat(&app, CA_APPEND);
    pat(&get, CA_GETOBJ);
    n = scan_image(&p, f, 4);
    if (n != 1) {
        note("content_cache: the content adding function not found (%d matches), left alone", n);
        return;
    }
    fn = f[0];
    if (!at(fn + CA_GETOBJ_SITE, &call) || !at(fn + CA_VOLUME_SITE, &vol) || !at(fn + CA_APPEND_SITE, &app)) {
        note("content_cache: the content adding function differs from the known build, left alone");
        return;
    }
    getobj = rel_target(fn + CA_GETOBJ_SITE + 3);
    if (!at(getobj, &get)) {
        note("content_cache: GetVisualObjectFromId differs from the known build, left alone");
        return;
    }
    data = *(LONG *)(fn + CA_DATA_DISP);
    volume = *(LONG *)(fn + CA_VOLUME_SITE + 5);
    if (ini_int(L"contentData", data) != data || ini_int(L"contentVolume", volume) != volume) {
        note("content_cache: ContentData/ContentVolume at 0x%X/0x%X in the code, 0x%X/0x%X in the reflection data, left alone",
             data, volume, ini_int(L"contentData", data), ini_int(L"contentVolume", volume));
        return;
    }
    g_st_class = ini_int(L"stateClass", -1);
    g_st_data = ini_int(L"stateData", -1);
    g_st_path = ini_int(L"stateObjectClass", -1);
    g_gen_tags = ini_int(L"genericTags", -1);
    g_comp_inner = ini_int(L"compositionInner", -1);
    g_comp_atomic = ini_int(L"compositionAtomic", -1);
    g_vol_value = ini_int(L"volumeValue", -1);
    g_ss_generic = (ULONG_PTR)ini_u64(L"structGeneric");
    g_ss_comp = (ULONG_PTR)ini_u64(L"structComposition");
    g_ss_volume = (ULONG_PTR)ini_u64(L"structVolume");
    g_ss_modifier = (ULONG_PTR)ini_u64(L"structModifier");
    g_mod_map = ini_int(L"modifierMap", -1);
    for (g_ca_nnames = 0; g_ca_nnames < 4; g_ca_nnames++) {
        wchar_t key[32];
        DWORD v;
        _snwprintf_s(key, 32, _TRUNCATE, L"contentClass%d", g_ca_nnames);
        v = (DWORD)ini_u64(key);
        if (!v) break;
        g_ca_names[g_ca_nnames] = v;
    }
    if (g_st_class < 0 || g_st_path < 0 || g_st_data < 0 || g_gen_tags < 0 || g_comp_inner < 0 || g_comp_atomic < 0 || g_vol_value < 0 ||
        !g_ss_generic || !g_ss_comp || !g_ss_volume) {
        note("content_cache: state field offsets missing in the ini, left alone");
        return;
    }
    g_ca_data = data;
    g_ca_volume = volume;
    g_ca_set = *(LONG *)(getobj + 0x36);
    g_ca_bank = (CaBankFn)rel_target(getobj + 0x26);
    g_ca_hash = (CaHashFn)rel_target(getobj + 0x3A);
    g_ca_find = (CaFindFn)rel_target(getobj + 0x47);
    g_ca_grow = (CaGrowFn)rel_target(fn + CA_APPEND_SITE + 0x14);
    g_ca_copy = (CaCopyFn)rel_target(fn + CA_APPEND_SITE + 0x27);
    /* stub: jump to ca_add; trampoline: the replaced instruction, then the rest of the function */
    c = g_page + STUB_CONTENT;
    i = put(c, i, "48 B8"); i = put64(c, i, (ULONG_PTR)ca_add);         /* mov rax, ca_add */
    i = put(c, i, "FF E0");                                              /* jmp rax */
    g_ca_orig = (CaAddFn)(c + i);
    i = put(c, i, "48 89 5C 24 20");                                     /* mov [rsp+20h], rbx */
    i = jmp_abs(c, i, fn + 5);
    FlushInstructionCache(GetCurrentProcess(), c, i);
    if (!near32(fn + 5, c)) {
        note("content_cache: ERROR no memory near the game image");
        return;
    }
    g_content.site = fn;
    g_content.len = 5;
    memcpy(g_content.orig, fn, 5);
    make_jmp(&g_content, c);
    note("content_cache: found at exe+0x%llX (ContentData 0x%X, ContentVolume 0x%X, bank states at +0x%X)",
         (unsigned long long)(fn - g_base), data, volume, g_ca_set);
}

static void content_stats(void)
{
    note("content_cache: %s, mode %d; adds %u (already there %u, no stored state %u, no key %u, table full %u), "
         "records copied %u, made by the game %u (instanced %u), kinds kept %u; reusable classes (%d): same %u, differ %u "
         "(class %u, path %u, volume %u, bounds %u, vector %u, tags %u, flags %u, visual %u); other classes: same %u, "
         "differ %u; states with saved modifiers %u (packs %u)",
         g_content.on ? "on" : (g_content.site ? "off" : "not set up"), g_ca_mode, c_calls, c_present, c_nostate, c_nokey,
         c_full, c_hits, c_built, c_visual, g_ca_keys, g_ca_nnames, c_same, c_diff, c_diff_field[0], c_diff_field[1],
         c_diff_field[2], c_diff_field[3], c_diff_field[4], c_diff_field[5], c_diff_field[6], c_diff_field[7], c_other_same,
         c_other_diff, c_mod_states, c_mod_packs);
}
