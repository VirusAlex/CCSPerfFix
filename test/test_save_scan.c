/* Exercises the emitted machine code with duplicates, scalar tails and a protected page
   directly after the array. The simulated scalar branch also verifies the barrier flags. */
#include "../src/ccs_perf.c"

typedef ULONG_PTR (*Scan)(const ULONG_PTR *, const ULONG_PTR *, ULONG_PTR);

static int add_scalar_test(BYTE *code, const SaveScanSite *s, BYTE *found, BYTE *missing)
{
    int i = 0, loop, jump, miss, hit;
    BYTE cursor = s->cursor, needle = s->needle;
    i = put(code, i, "0F 95 05");             /* setne [barrier observation] */
    i = put32(code, i, (LONG)((code + 0x70) - (code + i + 4)));
    loop = i;
    i = save_compare_end(code, i, s);
    i = save_branch(code, i, 0x83, &miss);
    save_set_branch(code, miss, missing);
    i = put(code, i, "48 39");
    code[i++] = (BYTE)((needle << 3) | cursor);
    i = save_branch(code, i, 0x84, &hit);
    save_set_branch(code, hit, found);
    i = put(code, i, "48 83");
    code[i++] = (BYTE)(0xC0 | cursor);
    code[i++] = 8;
    code[i++] = 0xE9;
    jump = i;
    i = put32(code, i, 0);
    save_set_branch(code, jump, code + loop);
    return i;
}

static Scan build_test(BYTE *code, size_t k, BYTE *flag)
{
    const SaveScanSite *s = &g_save_sites[k];
    BYTE *entry = code, *stub = code + 0x100, *found = code + 0x700;
    BYTE *missing = code + 0x800, *scalar = code + 0x900, *failure = code + 0xA00;
    int i = 0, branch, cursor = s->cursor;
    i = put(entry, i, "53 55 57 41 56");      /* nonvolatile registers used by the game */
    if (k == 0) i = put(entry, i, "48 8B D9 48 8B EA 49 8B F8");
    else if (k == 1) i = put(entry, i, "48 8B F9 4C 8B F2 49 8B D8");
    else i = put(entry, i, "48 8B C1 49 8B C8");
    i = put(entry, i, "49 BA");
    i = put64(entry, i, 0x1020304050607080ULL);
    i = put(entry, i, "C4 E2 7D 29 C0 C5 F5 EF C9");    /* ymm0 = all ones; ymm1 = zero */
    jmp_abs(entry, i, stub);
    i = 0;
    /* put the original cursor into rax so the test can check the exact first match */
    i = put(found, i, "48 8B");
    found[i++] = (BYTE)(0xC0 | cursor);
    jmp_abs(found, i, missing);
    i = 0;
    i = put(missing, i, "C5 FD D7 C8 83 F9 FF");         /* vpmovmskb ecx, ymm0 */
    i = save_branch(missing, i, 0x85, &branch);
    save_set_branch(missing, branch, failure);
    i = put(missing, i, "C5 FD D7 C9 85 C9");            /* vpmovmskb ecx, ymm1 */
    i = save_branch(missing, i, 0x85, &branch);
    save_set_branch(missing, branch, failure);
    i = put(missing, i, "49 BB");
    i = put64(missing, i, 0x1020304050607080ULL);
    i = put(missing, i, "4D 3B D3");
    i = save_branch(missing, i, 0x85, &branch);
    save_set_branch(missing, branch, failure);
    put(missing, i, "C5 F8 77 41 5E 5F 5D 5B C3");
    put(failure, 0, "48 83 C8 FF C5 F8 77 41 5E 5F 5D 5B C3");
    add_scalar_test(scalar, s, found, found);
    emit_save_scan(stub, s, s->guarded ? flag : NULL, found, found, scalar);
    FlushInstructionCache(GetCurrentProcess(), code, PAGE_SIZE);
    return (Scan)entry;
}

int main(void)
{
    BYTE *code, *data, *flag;
    DWORD old;
    size_t k;
    unsigned tests = 0;
    if (!IsProcessorFeaturePresent(PF_AVX2_INSTRUCTIONS_AVAILABLE)) {
        puts("AVX2 is unavailable; scan test skipped");
        return 0;
    }
    code = VirtualAlloc(NULL, PAGE_SIZE, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);
    data = VirtualAlloc(NULL, 0x2000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!code || !data || !VirtualProtect(data + 0x1000, 0x1000, PAGE_NOACCESS, &old)) return 1;
    flag = code + 0xf00;
    for (k = 0; k < SAVE_SCAN_COUNT; k++) {
        Scan fn = build_test(code, k, flag);
        int count, gc;
        for (gc = 0; gc <= (int)g_save_sites[k].guarded; gc++) {
            *flag = (BYTE)gc;
            for (count = 0; count <= 67; count++) {
                ULONG_PTR *end = (ULONG_PTR *)(data + 0x1000);
                ULONG_PTR *first = end - count;
                int i;
                for (i = 0; i < count; i++) first[i] = 0x1234500000000ULL | (ULONG_PTR)(i / 2);
                for (i = 0; i <= count; i++) {
                    ULONG_PTR key = i < count ? first[i] : 0x1234600000000ULL;
                    ULONG_PTR expect = (ULONG_PTR)(i < count ? first + (i & ~1) : end);
                    ULONG_PTR actual;
                    code[0x970] = 0xFF;
                    actual = fn(first, end, key);
                    if (actual != expect ||
                            (gc && code[0x970] != 1) ||
                            (!gc && code[0x970] != 0 && code[0x970] != 0xFF)) {
                        printf("FAIL site %zu gc %d n %d query %d expected %p got %p barrier %u\n",
                               k, gc, count, i, (void *)expect, (void *)actual, code[0x970]);
                        return 1;
                    }
                    tests++;
                }
            }
        }
    }
    printf("%u native scan cases passed, including tails, first matches, guards and register preservation\n", tests);
    return 0;
}
