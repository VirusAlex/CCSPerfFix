/* Lucid's save restore checks UObject pointer arrays for duplicates, one pointer at a time.
   Search four adjacent pointers at once and return the first match. The arrays and code
   that append or filter them stay in the game. With incremental garbage collection active,
   both registration loops take their original write-barrier path. */
enum { SAVE_RAX = 0, SAVE_RCX = 1, SAVE_RDX = 2, SAVE_RBX = 3, SAVE_RBP = 5, SAVE_RDI = 7, SAVE_R14 = 14 };
typedef struct {
    DWORD site, found, missing;
    BYTE cursor, end, needle, guarded;
    const char *original;
} SaveScanSite;

static const SaveScanSite g_save_sites[] = {
    {0x3f21933, 0x3f21954, 0x3f21960, SAVE_RBX, SAVE_RBP, SAVE_RDI, 1,
        "80 3D 66 BB F6 03 00 74 08 48 8B CF E8 8C F4 27 FD 48 39 3B 74 0B 48 83 C3 08 48 3B DD 75 E1"},
    {0x3f21cb0, 0x3f21d16, 0x3f21d22, SAVE_RDI, SAVE_R14, SAVE_RBX, 1,
        "80 3D E9 B7 F6 03 00 74 08 48 8B CB E8 0F F1 27 FD 48 39 1F 74 50 48 83 C7 08 49 3B FE 75 E1"},
    {0x3f25300, 0x3f25435, 0x3f25312, SAVE_RAX, SAVE_RDX, SAVE_RCX, 0,
        "48 39 08 0F 84 2C 01 00 00 48 83 C0 08 48 3B C2 75 EE B0 01 44 3A F0 75 0A"},
};
#define SAVE_SCAN_COUNT (sizeof g_save_sites / sizeof g_save_sites[0])
static Patch g_save_scan[] = {{"save_register"}, {"save_pending"}, {"save_filter"}};
static int g_save_scan_tried;

static void save_set_branch(BYTE *code, int displacement, const BYTE *target)
{
    LONG distance = (LONG)((ULONG_PTR)target - (ULONG_PTR)(code + displacement + 4));
    memcpy(code + displacement, &distance, sizeof distance);
}

static int save_branch(BYTE *code, int i, BYTE condition, int *displacement)
{
    code[i++] = 0x0F;
    code[i++] = condition;
    *displacement = i;
    return put32(code, i, 0);
}

static int save_compare_barrier(BYTE *code, int i, const BYTE *flag)
{
    i = put(code, i, "80 3D");
    i = put32(code, i, (LONG)((ULONG_PTR)flag - (ULONG_PTR)(code + i + 5)));
    return put(code, i, "00");                 /* cmp byte ptr [rip + flag], 0 */
}

static int save_restore_registers(BYTE *code, int i)
{
    return put(code, i, "C5 FE 6F 04 24 C5 FE 6F 4C 24 20 48 83 C4 40 41 5A");
}

static int save_compare_end(BYTE *code, int i, const SaveScanSite *s)
{
    code[i++] = (BYTE)(0x48 | (s->end >> 3));
    code[i++] = 0x3B;
    code[i++] = (BYTE)(0xC0 | (s->cursor << 3) | (s->end & 7));
    return i;
}

/* The original loops change only the cursor and flags on the fast path. Save r10 and
   both full YMM registers. This stub makes no calls. */
static int emit_save_scan(BYTE *code, const SaveScanSite *s, BYTE *flag, BYTE *found, BYTE *missing, BYTE *scalar)
{
    int i = 0, loop, back, short_range, found_vector, tail, found_scalar = 0, not_found;
    int gc_active = 0, gc_before = 0, gc_after = 0, found_exit;
    BYTE cursor = s->cursor;
    if (flag) {
        i = save_compare_barrier(code, i, flag);
        i = save_branch(code, i, 0x85, &gc_active);
        save_set_branch(code, gc_active, scalar);  /* run the original branch with the original flags */
    }
    i = put(code, i, "41 52 48 83 EC 40 C5 FE 7F 04 24 C5 FE 7F 4C 24 20");
    i = put(code, i, "C4 E1 F9 6E");
    code[i++] = (BYTE)(0xC0 | s->needle);      /* vmovq xmm0, needle */
    i = put(code, i, "C4 E2 7D 59 C0");       /* vpbroadcastq ymm0, xmm0 */
    loop = i;
    code[i++] = (BYTE)(0x4C | (s->end >> 3));
    code[i++] = 0x8B;
    code[i++] = (BYTE)(0xD0 | (s->end & 7));  /* mov r10, end */
    i = put(code, i, "4C 2B");
    code[i++] = (BYTE)(0xD0 | cursor);        /* sub r10, cursor */
    i = put(code, i, "49 83 FA 20");
    i = save_branch(code, i, 0x82, &short_range);
    if (flag) {
        i = save_compare_barrier(code, i, flag);
        i = save_branch(code, i, 0x85, &gc_before);
    }
    i = put(code, i, "C4 E2 7D 29");
    code[i++] = (BYTE)(0x08 | cursor);        /* vpcmpeqq ymm1, ymm0, [cursor] */
    i = put(code, i, "C5 7D 50 D1");          /* vmovmskpd r10d, ymm1 */
    if (flag) {
        i = save_compare_barrier(code, i, flag);
        i = save_branch(code, i, 0x85, &gc_after);
    }
    i = put(code, i, "45 85 D2");             /* test r10d, r10d */
    i = save_branch(code, i, 0x85, &found_vector);
    i = put(code, i, "48 83");
    code[i++] = (BYTE)(0xC0 | cursor);
    code[i++] = 32;
    code[i++] = 0xE9;
    back = i;
    i = put32(code, i, 0);
    save_set_branch(code, back, code + loop);

    tail = i;
    save_set_branch(code, short_range, code + tail);
    i = save_compare_end(code, i, s);
    i = save_branch(code, i, 0x83, &not_found);
    if (flag) {
        save_set_branch(code, gc_before, code + i);
        save_set_branch(code, gc_after, code + i);
        i = save_restore_registers(code, i);
        i = save_compare_barrier(code, i, flag);
        i = jmp_abs(code, i, scalar);
    } else {
        i = put(code, i, "48 39");
        code[i++] = (BYTE)((s->needle << 3) | cursor);
        i = save_branch(code, i, 0x84, &found_scalar);
        i = put(code, i, "48 83");
        code[i++] = (BYTE)(0xC0 | cursor);
        code[i++] = 8;
        code[i++] = 0xE9;
        back = i;
        i = put32(code, i, 0);
        save_set_branch(code, back, code + tail);
    }
    save_set_branch(code, found_vector, code + i);
    i = put(code, i, "45 0F BC D2 4A 8D");    /* bsf r10d, r10d; lea cursor,[cursor+r10*8] */
    code[i++] = (BYTE)(0x04 | (cursor << 3));
    code[i++] = (BYTE)(0xD0 | cursor);
    found_exit = i;
    if (found_scalar) save_set_branch(code, found_scalar, code + found_exit);
    i = save_restore_registers(code, i);
    i = jmp_abs(code, i, found);
    save_set_branch(code, not_found, code + i);
    i = save_restore_registers(code, i);
    return jmp_abs(code, i, missing);
}

static void find_save_scans(void)
{
    const IMAGE_DOS_HEADER *dos = (const IMAGE_DOS_HEADER *)g_base;
    const IMAGE_NT_HEADERS64 *nt = (const IMAGE_NT_HEADERS64 *)(g_base + dos->e_lfanew);
    BYTE *barrier = g_base + 0x7e8d4a0;
    size_t k;
    if (!IsProcessorFeaturePresent(PF_AVX2_INSTRUCTIONS_AVAILABLE)) {
        note("save_scan: AVX2 unavailable");
        return;
    }
    if (nt->FileHeader.TimeDateStamp != 0x0275532f || g_size != 0x89e5000) {
        note("save_scan: unknown game build");
        return;
    }
    for (k = 0; k < SAVE_SCAN_COUNT; k++) {
        const SaveScanSite *s = &g_save_sites[k];
        BYTE *site = g_base + s->site;
        BYTE *code = g_page + STUB_SAVABLE + k * STUB_SAVABLE_STRIDE;
        Pat original;
        pat(&original, s->original);
        if (!at(site, &original) || !near32(site + 5, code) ||
                (s->guarded && (!near32(code, barrier) || !near32(code + STUB_SAVABLE_STRIDE, barrier) ||
                 !near32(code, site + 7) || !near32(code + STUB_SAVABLE_STRIDE, site + 7)))) {
            note("save_scan: original instruction sequence differs or target is out of range at exe+0x%lX",
                 (unsigned long)s->site);
            return;
        }
    }
    for (k = 0; k < SAVE_SCAN_COUNT; k++) {
        Patch *p = &g_save_scan[k];
        const SaveScanSite *s = &g_save_sites[k];
        BYTE *site = g_base + s->site;
        BYTE *code = g_page + STUB_SAVABLE + k * STUB_SAVABLE_STRIDE;
        p->site = site;
        p->len = s->guarded ? 7 : 9;
        memcpy(p->orig, site, (size_t)p->len);
        emit_save_scan(code, s, s->guarded ? barrier : NULL, g_base + s->found, g_base + s->missing, site + p->len);
        make_jmp(p, code);
    }
    FlushInstructionCache(GetCurrentProcess(), g_page + STUB_SAVABLE, SAVE_SCAN_COUNT * STUB_SAVABLE_STRIDE);
}
