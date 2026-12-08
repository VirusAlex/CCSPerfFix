/*
 * ccs_perf.dll: performance patches for Cash Cleaner Simulator, applied in memory to the running game.
 * The game files are not changed; the patches are gone when the game exits.
 *
 * Loaded by the UE4SS Lua mod CCSPerfFix with package.loadlib(path, "<export>"): Lua calls the exports
 * below as plain C functions (they take the lua_State and return 0 results, the Lua API is not used).
 * The mod writes ccs_perf.ini next to the dll first (options and field offsets read from the game's
 * reflection data); the dll writes what it did to ccs_perf.log there, and the mod copies that to UE4SS.log.
 *
 * The code sites are found by byte patterns (AOB) with wildcards, so a game update that does not change
 * these functions keeps working; if a pattern is not found exactly once, that patch is left out.
 *
 * Patches:
 *   spin          The worker threads AsyncRoutine_ObjectGrouping and AsyncRoutine_ContainerPlacement wait
 *                 for the game thread in a pure busy loop, one CPU core each, always. The stop check of the
 *                 loop goes to a stub that calls Sleep(1) first.
 *   visual_stack  UCompositionObjectComponent::SetInnerStates compares the old and the new list of bills
 *                 with linear searches. Money counters call it on their display stacks for every bill they
 *                 count, with the whole hopper (tens of thousands of bills with big hoppers). A money stack
 *                 is drawn no taller than 300 bills, so a hopper stack (a visual object, AInteractiveObject::bVisual,
 *                 of a class the mod names: BP_MoneyCounterStack_C, 600_C, 900_C) given more than `limit` bills gets the oldest
 *                 and the newest of them (1.0 skipped such calls, and a big hopper's stack kept its old bills).
 *                 Other stacks get their whole list: Marked Counter Four Slots keeps the bills of a bay in its
 *                 stack (1.6-1.8 gave a bay of 1000 bills a window, and the bay lost bills). Real objects are
 *                 never changed.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <tlhelp32.h>
#include <dbghelp.h>                 /* types only: MiniDumpWriteDump is loaded at run time */
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#define EXPORT __declspec(dllexport)
#define GAME_EXE L"CashCleanerSim-Win64-Shipping.exe"
#define VERSION "1.10"

static HMODULE g_self;
static wchar_t g_dir[MAX_PATH];
static BYTE *g_page;             /* stubs and counters, near the game image */
#define STUB_SPIN 0x000
#define STUB_VISUAL 0x100
#define STUB_RHI 0x300
#define CNT_CALLS 0x800
#define CNT_SKIPPED 0x804
#define CNT_SAME 0x808
#define CNT_THROTTLED 0x80C
#define CNT_REBUILT 0x814  /* 0x810: CNT_RHI */
#define CNT_GREW 0x818
#define CNT_WHOLE 0x81C    /* big visual stacks that are no hopper: given their whole list */
#define STUB_SAVABLE 0x1000
#define STUB_SAVABLE_STRIDE 0x400
#define STUB_CONTENT 0x2400
#define STUB_PLACE 0x2800
#define PAGE_SIZE 0x4000

typedef struct {
    const char *name;
    BYTE *site;                  /* patched code, NULL while not found */
    BYTE orig[16];
    BYTE jmp[16];
    int len;
    int on;
} Patch;
static Patch g_spin = {"spin"}, g_visual = {"visual_stack"};

/* ------------------------------------------------------------------ log */

static void note(const char *fmt, ...)
{
    char buf[1024];
    SYSTEMTIME t;
    va_list ap;
    int n;
    wchar_t path[MAX_PATH];
    HANDLE h;
    DWORD w;
    GetLocalTime(&t);
    _snprintf_s(buf, sizeof buf - 2, _TRUNCATE, "%02d:%02d:%02d ", t.wHour, t.wMinute, t.wSecond);
    n = (int)strlen(buf);
    va_start(ap, fmt);
    _vsnprintf_s(buf + n, sizeof buf - 2 - n, _TRUNCATE, fmt, ap);
    va_end(ap);
    n = (int)strlen(buf);
    buf[n++] = '\r';
    buf[n++] = '\n';
    _snwprintf_s(path, MAX_PATH, _TRUNCATE, L"%sccs_perf.log", g_dir);
    h = CreateFileW(path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_ALWAYS, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return;
    WriteFile(h, buf, n, &w, NULL);
    CloseHandle(h);
}

static int ini_int(const wchar_t *key, int def)
{
    wchar_t path[MAX_PATH];
    _snwprintf_s(path, MAX_PATH, _TRUNCATE, L"%sccs_perf.ini", g_dir);
    return (int)GetPrivateProfileIntW(L"patch", key, def, path);
}

static ULONGLONG ini_u64(const wchar_t *key);    /* content_cache.inc: a 64-bit value (addresses, FName indices) */

/* ------------------------------------------------------------------ byte patterns */

typedef struct {
    BYTE b[96];
    BYTE m[96];                  /* 1: must match, 0: wildcard */
    int n;
} Pat;

static void pat(Pat *p, const char *s)
{
    p->n = 0;
    while (*s && p->n < (int)sizeof p->b) {
        while (*s == ' ') s++;
        if (!*s) break;
        if (s[0] == '?') {
            p->b[p->n] = 0;
            p->m[p->n++] = 0;
            s += (s[1] == '?') ? 2 : 1;
        } else {
            unsigned v = 0;
            sscanf_s(s, "%2x", &v);
            p->b[p->n] = (BYTE)v;
            p->m[p->n++] = 1;
            s += 2;
        }
    }
}

static int at(const BYTE *a, const Pat *p)
{
    int i;
    for (i = 0; i < p->n; i++)
        if (p->m[i] && a[i] != p->b[i]) return 0;
    return 1;
}

/* every match in [lo, hi) */
static int scan_range(BYTE *lo, BYTE *hi, const Pat *p, BYTE **out, int max, int found)
{
    BYTE first = p->b[0];
    BYTE *a = lo;
    while (a + p->n <= hi) {
        a = (BYTE *)memchr(a, first, (size_t)(hi - p->n + 1 - a));
        if (!a) break;
        if (at(a, p)) {
            if (found < max) out[found] = a;
            found++;
        }
        a++;
    }
    return found;
}

static BYTE *g_base;
static SIZE_T g_size;

/* every match in the readable executable sections of the game image */
static int scan_image(const Pat *p, BYTE **out, int max)
{
    IMAGE_DOS_HEADER *dos = (IMAGE_DOS_HEADER *)g_base;
    IMAGE_NT_HEADERS64 *nt = (IMAGE_NT_HEADERS64 *)(g_base + dos->e_lfanew);
    IMAGE_SECTION_HEADER *sec = IMAGE_FIRST_SECTION(nt);
    int i, found = 0;
    for (i = 0; i < nt->FileHeader.NumberOfSections; i++, sec++) {
        BYTE *lo, *hi;
        if (!(sec->Characteristics & IMAGE_SCN_MEM_EXECUTE)) continue;
        lo = g_base + sec->VirtualAddress;
        hi = lo + sec->Misc.VirtualSize;
        while (lo < hi) {
            MEMORY_BASIC_INFORMATION mi;
            BYTE *end;
            if (!VirtualQuery(lo, &mi, sizeof mi)) break;
            end = (BYTE *)mi.BaseAddress + mi.RegionSize;
            if (end > hi) end = hi;
            if (mi.State == MEM_COMMIT && !(mi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) &&
                (mi.Protect & (PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY | PAGE_READONLY |
                               PAGE_READWRITE | PAGE_WRITECOPY)))
                found = scan_range(lo, end, p, out, max, found);
            lo = end;
        }
    }
    return found;
}

static BYTE *find_in(BYTE *from, int len, const char *pattern)
{
    Pat p;
    BYTE *hit[1];
    pat(&p, pattern);
    return scan_range(from, from + len + p.n, &p, hit, 1, 0) ? hit[0] : NULL;
}

/* ------------------------------------------------------------------ code writing */

static BYTE *alloc_near(void)
{
    ULONG_PTR k, lo = (ULONG_PTR)g_base & ~(ULONG_PTR)0xFFFF;
    ULONG_PTR hi = ((ULONG_PTR)g_base + g_size + 0xFFFF) & ~(ULONG_PTR)0xFFFF;
    for (k = 1; k < 0x7000; k++) {
        void *p;
        if (lo > k * 0x10000) {
            p = VirtualAlloc((void *)(lo - k * 0x10000), PAGE_SIZE, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
            if (p) return (BYTE *)p;
        }
        p = VirtualAlloc((void *)(hi + k * 0x10000), PAGE_SIZE, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
        if (p) return (BYTE *)p;
    }
    return NULL;
}

static int near32(BYTE *from_end, BYTE *to)
{
    LONGLONG d = (LONGLONG)(to - from_end);
    return d >= -0x7FFFFFF0LL && d <= 0x7FFFFFF0LL;
}

/* Write code with every other thread of the game suspended, none of them inside the bytes being replaced.
   Nothing between suspend and resume uses the heap or a lock another thread could hold. */
static int write_code(BYTE *addr, const BYTE *data, int n)
{
    static HANDLE hs[4096];
    DWORD self = GetCurrentThreadId(), pid = GetCurrentProcessId();
    int attempt;
    for (attempt = 0; attempt < 100; attempt++) {
        int nh = 0, inside = 0, ok = 0, i;
        THREADENTRY32 te;
        HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
        if (snap == INVALID_HANDLE_VALUE) return 0;
        te.dwSize = sizeof te;
        for (BOOL more = Thread32First(snap, &te); more; more = Thread32Next(snap, &te)) {
            HANDLE th;
            if (te.th32OwnerProcessID != pid || te.th32ThreadID == self) continue;
            th = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT, FALSE, te.th32ThreadID);
            if (!th) continue;
            if (nh < (int)(sizeof hs / sizeof hs[0]) && SuspendThread(th) != (DWORD)-1)
                hs[nh++] = th;
            else
                CloseHandle(th);
        }
        CloseHandle(snap);
        for (i = 0; i < nh && !inside; i++) {
            CONTEXT ctx;
            ctx.ContextFlags = CONTEXT_CONTROL;
            if (GetThreadContext(hs[i], &ctx) && ctx.Rip > (DWORD64)addr && ctx.Rip < (DWORD64)(addr + n)) inside = 1;
        }
        if (!inside) {
            DWORD old;
            if (VirtualProtect(addr, n, PAGE_EXECUTE_READWRITE, &old)) {
                memcpy(addr, data, n);
                VirtualProtect(addr, n, old, &old);
                FlushInstructionCache(GetCurrentProcess(), addr, n);
                ok = 1;
            }
        }
        for (i = 0; i < nh; i++) {
            ResumeThread(hs[i]);
            CloseHandle(hs[i]);
        }
        if (!inside) return ok;
        Sleep(5);
    }
    return 0;
}

static int put(BYTE *c, int i, const char *hex)
{
    Pat p;
    pat(&p, hex);
    memcpy(c + i, p.b, p.n);
    return i + p.n;
}

static int put64(BYTE *c, int i, ULONG_PTR v)
{
    memcpy(c + i, &v, 8);
    return i + 8;
}

static int put32(BYTE *c, int i, LONG v)
{
    memcpy(c + i, &v, 4);
    return i + 4;
}

static int jmp_abs(BYTE *c, int i, BYTE *target)
{
    i = put(c, i, "FF 25 00 00 00 00");
    return put64(c, i, (ULONG_PTR)target);
}

/* the 5-byte jmp from site to stub, padded with nops to len */
static void make_jmp(Patch *p, BYTE *stub)
{
    int i;
    p->jmp[0] = 0xE9;
    *(LONG *)(p->jmp + 1) = (LONG)(stub - (p->site + 5));
    for (i = 5; i < p->len; i++) p->jmp[i] = 0x90;
}

static int switch_on(Patch *p)
{
    if (!p->site || p->on) return p->on;
    if (!write_code(p->site, p->jmp, p->len)) {
        note("%s: ERROR could not write the jump", p->name);
        return 0;
    }
    p->on = 1;
    return 1;
}

/* ------------------------------------------------------------------ the patches */

#define SPIN_FUNC "40 53 41 57 48 83 EC 38 45 33 FF 48 8B D9 33 C0 F0 44 0F B1 79 14 0F 85 ?? ?? ?? ?? " \
                  "48 89 6C 24 ?? 48 89 74 24 ?? 48 89 7C 24 ?? 4C 89 74 24 ?? 33 C0 F0 44 0F B1 7B 10 75 ??"
#define SPIN_SITE "33 C0 F0 44 0F B1 7B 14 74 ??"   /* xor eax,eax; lock cmpxchg [rbx+14h],r15d; je loop */
#define SPIN_LOOP "33 C0 F0 44 0F B1 7B 10"         /* loop head: xor eax,eax; lock cmpxchg [rbx+10h],r15d */

static void find_spin(void)
{
    Pat p;
    BYTE *f[4], *site, *loop, *c;
    int n, i = 0;
    pat(&p, SPIN_FUNC);
    n = scan_image(&p, f, 4);
    if (n != 1) {
        note("spin: wait loop not found (%d matches), left alone", n);
        return;
    }
    site = find_in(f[0], 0x100, SPIN_SITE);
    if (!site) {
        if (find_in(f[0], 0x100, "E9 ?? ?? ?? ?? 90 90 90 90 90"))
            note("spin: the wait loop is already patched (by ccs_patch.py or another tool?), left alone");
        else
            note("spin: stop check not found, left alone");
        return;
    }
    loop = site + 10 + (signed char)site[9];
    {
        Pat lp;
        pat(&lp, SPIN_LOOP);
        if (!at(loop, &lp)) {
            note("spin: unexpected loop head, left alone");
            return;
        }
    }
    c = g_page + STUB_SPIN;
    i = put(c, i, "B9 01 00 00 00");                                     /* mov ecx, 1 */
    i = put(c, i, "48 B8");                                              /* mov rax, Sleep */
    i = put64(c, i, (ULONG_PTR)GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "Sleep"));
    i = put(c, i, "FF D0");                                              /* call rax */
    i = put(c, i, "33 C0 F0 44 0F B1 7B 14");                            /* the original stop check */
    i = put(c, i, "75 0E");                                              /* jne exit */
    i = jmp_abs(c, i, loop);                                             /* again */
    i = jmp_abs(c, i, site + 10);                                        /* exit: after the loop */
    FlushInstructionCache(GetCurrentProcess(), c, i);
    g_spin.site = site;
    g_spin.len = 10;
    memcpy(g_spin.orig, site, 10);
    if (!near32(site + 5, c)) {
        g_spin.site = NULL;
        note("spin: ERROR no memory near the game image");
        return;
    }
    make_jmp(&g_spin, c);
    note("spin: found at exe+0x%llX", (unsigned long long)(site - g_base));
}

/* UCompositionObjectComponent::SetInnerStates(const TArray<FGuid>&), from its 6th byte on (the first
   instruction is the one replaced by the jump, so a patched function is still recognised) */
#define VIS_HEAD "48 89 5C 24 10"                    /* mov [rsp+10h], rbx */
#define VIS_FUNC "48 89 74 24 18 48 89 7C 24 20 48 89 4C 24 08 55 41 54 41 55 41 56 41 57 48 8B EC " \
                 "48 81 EC ?? ?? ?? ?? 4C 63 7A 08 45 33 C0 48 8B 1A 4C 8B E9"
#define VIS_INNER "4D 8D B5 ?? ?? ?? ??"             /* lea r14, [r13 + InnerStates] */

/* A big visual stack (a money counter's hopper) gets a window of its bills instead of the whole hopper.
   The hopper list starts with the oldest bill (the next to count, at the bottom of the stack) and ends with the
   newest (on top): bills thrown in are added at the end, a bill counted leaves the start, bills taken out of the
   hopper (PickupIncoming, up to a stack of 100) leave the end. A stack draws itself from three of its bills only:
   the first (its bottom material), the last two (its top material and the single bill on top), and from their
   number its height, full at 300. It updates its look only when its volume (the number of bills) changes, and
   plays the "bill added" animation when it grows.
   So the window is the oldest F bills plus the newest R bills of the hopper, F + R between T_MIN and T_MAX:
     - a bill thrown in: one addition at the end, as without the mod (the add animation, the new top);
     - a bill counted: one removal at the start, as without the mod (the new bottom);
     - bills taken out: removed from the end, as without the mod;
     - the window keeps its parts long enough by moving bills between them while it gets shorter (no
       animation), grows back to T_REFILL when a bill is thrown in (that plays the add animation anyway) and is
       cut back while bills are counted when it has grown long. Only after T_REFILL - T_MIN bills counted with
       nothing thrown in it has to grow back on its own, which plays one add animation.
   With stackUpdateMs, bills counted (and nothing else) update a big stack at most that often.
   Bottom, top, height and every add, count and take look as without the mod; SetInnerStates gets a few hundred
   bills instead of the whole hopper. 1.2 gave the oldest 300 bills (the top changed with every bill counted),
   1.4 took the newest bills for the bottom (it worked, but by luck), 1.5 gave the oldest 300-400 only (the top
   changed with every bill counted again). */
#define T_MIN 290                     /* never shorter (height 97% of full) */
#define T_REFILL 450                  /* grown back to this when bills counted made it shorter than T_MIN */
#define T_TRIM 500                    /* cut back to T_AFTER while bills are counted when longer */
#define T_MAX 600                     /* cut back to T_AFTER on any change when longer */
#define T_AFTER 450
#define F_MIN 100                     /* the oldest bills: refilled from the newest part below this */
#define F_BIG 200                     /* to this */
#define R_MIN 150                     /* the newest bills: refilled below this (bills taken out) */
#define R_REBUILD 250                 /* the newest part of a new window */
#define SCAN_FRONT 1024               /* bills counted between two updates */
#define SCAN_BACK 1024                /* bills thrown in or taken out between two updates */
#define WIN_SLOTS 1024

typedef struct { BYTE *data; int num; int max; } TArr;
typedef struct { BYTE *obj; ULONGLONG last; } WinTime;
static WinTime g_wt[WIN_SLOTS];
static BYTE g_win_buf[(T_MAX + 2) * 16];
static int g_inner, g_limit, g_every_ms;
static int g_vis_io;                  /* UCompositionObjectComponent::InteractiveObject */
static DWORD g_vis_names[4];          /* FName comparison indices of the hopper stack classes (only they get a window) */
static int g_vis_nnames;
#define UOBJ_CLASS 0x10               /* UObjectBase::ClassPrivate, checked in find_visual */
#define UOBJ_NAME 0x18                /* UObjectBase::NamePrivate (FName, its ComparisonIndex first), checked too */

#define GEQ(p, q) (memcmp((p), (q), 16) == 0)

/* Is the stack a counter's hopper stack (its class is one of g_vis_names)? Other visual stacks may keep real data
   in their states: Marked Counter Four Slots takes the bills of a bay from the bay's stack. */
static int visual_hopper(const BYTE *comp)
{
    const BYTE *obj = *(const BYTE *const *)(comp + g_vis_io), *cls;
    DWORD name;
    int i;
    if (!obj) return 0;
    cls = *(const BYTE *const *)(obj + UOBJ_CLASS);
    if (!cls) return 0;
    name = *(const DWORD *)(cls + UOBJ_NAME);
    for (i = 0; i < g_vis_nnames; i++)
        if (g_vis_names[i] == name) return 1;
    return 0;
}

static int find_guid(const BYTE *data, int from, int to, const BYTE *guid)   /* from <= i < to */
{
    int i;
    for (i = from; i < to; i++)
        if (GEQ(data + (size_t)i * 16, guid)) return i;
    return -1;
}

static int rfind_guid(const BYTE *data, int from, int to, const BYTE *guid)  /* from >= i >= to */
{
    int i;
    for (i = from; i >= to; i--)
        if (GEQ(data + (size_t)i * 16, guid)) return i;
    return -1;
}

/* Called from the stub for a visual object given more than `limit` bills (game thread). Returns 1 and fills
   *out to run SetInnerStates with *out, 0 to skip the call. */
static int __cdecl visual_window(BYTE *comp, TArr *src, TArr *out)
{
    const BYTE *g = src->data;
    TArr *cur = (TArr *)(comp + g_inner);
    const BYTE *c = cur->data;
    WinTime *wt = &g_wt[((ULONG_PTR)comp >> 4) & (WIN_SLOTS - 1)];
    ULONGLONG now = GetTickCount64();
    int n = src->num, m = cur->num, j = -1, a = -1, t = -1, L = 0, R = 0, y, valid = 0, whole = 0;
    int Fn = 0, Rn = R_REBUILD, T, Fw, Rw, k;
    if (!visual_hopper(comp)) {
        *out = *src;                                  /* the whole list: the original runs as without the mod */
        InterlockedIncrement((volatile LONG *)(g_page + CNT_WHOLE));
        return 1;
    }
    if (c && m >= 2 && m <= 1 << 20 && n >= 2) {
        /* j bills counted: the new oldest bill is the j-th of the stack; then the run of the oldest bills */
        j = find_guid(c, 0, m < SCAN_FRONT ? m : SCAN_FRONT, g);
        if (j >= 0)
            while (j + L < m && L < n && GEQ(c + (size_t)(j + L) * 16, g + (size_t)L * 16)) L++;
        /* a bills thrown in, or t taken out: where the old newest bill is now, or the new newest was */
        if (GEQ(c + (size_t)(m - 1) * 16, g + (size_t)(n - 1) * 16)) {
            a = 0; t = 0;
        } else if ((y = rfind_guid(g, n - 2, n - 1 - SCAN_BACK > 0 ? n - 1 - SCAN_BACK : 0, c + (size_t)(m - 1) * 16)) >= 0) {
            a = n - 1 - y; t = 0;
        } else if ((y = rfind_guid(c, m - 2, m - 1 - SCAN_BACK > 0 ? m - 1 - SCAN_BACK : 0, g + (size_t)(n - 1) * 16)) >= 0) {
            t = m - 1 - y; a = 0;
        }
        if (j >= 0 && t >= 0) {
            /* then the run of the newest bills */
            while (R < m - t - j && R < n - a &&
                   GEQ(c + (size_t)(m - 1 - t - R) * 16, g + (size_t)(n - 1 - a - R) * 16)) R++;
            if (j + L == m - t && L + a == n) {
                valid = whole = 1;                    /* the stack has the whole list */
                Fn = 0;
                Rn = n;
            } else if (j + L + R + t == m && L + R + a <= n) {
                valid = 1;                            /* the oldest L and the newest R + a */
                Fn = L;
                Rn = R + a;
            }
        }
    }
    if (valid && j == 0 && a == 0 && t == 0) {
        InterlockedIncrement((volatile LONG *)(g_page + CNT_SAME));
        return 0;
    }
    if (valid && !whole && a == 0 && t == 0 && g_every_ms && wt->obj == comp && now - wt->last < (ULONGLONG)g_every_ms) {
        InterlockedIncrement((volatile LONG *)(g_page + CNT_THROTTLED));   /* only counted: later */
        return 0;
    }
    if (!valid) InterlockedIncrement((volatile LONG *)(g_page + CNT_REBUILT));
    if (!valid) {
        /* a new window: longer than the stack was if a bill was thrown in, else not longer, if it can be */
        if (a > 0) T = m < T_AFTER ? T_AFTER : (m < T_MAX ? m + 1 : T_AFTER);
        else T = m > T_MIN && m <= T_AFTER ? m - 1 : T_AFTER;
    } else if (a > 0) {
        /* thrown in: the stack grows (its add animation), so it is also the moment to grow it back */
        T = Fn + Rn;
        if (T < T_REFILL) T = T_REFILL;
        if (T > T_MAX) T = m < T_MAX ? T_MAX : T_AFTER;
        if (T <= m && m < T_MAX) T = m + 1;
    } else {
        /* counted or taken out: the stack gets shorter (no animation) */
        T = Fn + Rn;
        if (T > T_MAX || (j > 0 && T > T_TRIM)) T = T_AFTER;
        if (T < T_MIN) T = T_REFILL;           /* only after T_REFILL - T_MIN bills just counted */
    }
    Rw = Rn < R_MIN ? R_MIN : Rn;
    if (Rw > T - F_MIN) Rw = T - F_MIN;
    Fw = T - Rw;
    if (Fw < F_MIN) {
        /* the oldest bills counted down: take a bigger part from the newest at once */
        Fw = T - R_MIN < F_BIG ? T - R_MIN : F_BIG;
        Rw = T - Fw;
    }
    if (Fw + Rw >= n) {
        Fw = n;                                       /* the whole list */
        Rw = 0;
    }
    memcpy(g_win_buf, g, (size_t)Fw * 16);
    memcpy(g_win_buf + (size_t)Fw * 16, g + (size_t)(n - Rw) * 16, (size_t)Rw * 16);
    k = Fw + Rw;
    if (k == m && memcmp(c, g_win_buf, (size_t)k * 16) == 0) {
        InterlockedIncrement((volatile LONG *)(g_page + CNT_SAME));
        return 0;
    }
    if (k == m && k < n && Fw > 1) {
        /* other bills but as many: the stack would not see it (it looks at its volume), so one more or less */
        Fw += a > 0 ? 1 : -1;
        memcpy(g_win_buf, g, (size_t)Fw * 16);
        memcpy(g_win_buf + (size_t)Fw * 16, g + (size_t)(n - Rw) * 16, (size_t)Rw * 16);
        k = Fw + Rw;
    }
    if (valid && a == 0 && k > m) InterlockedIncrement((volatile LONG *)(g_page + CNT_GREW));
    wt->obj = comp;
    wt->last = now;
    out->data = g_win_buf;
    out->num = k;
    out->max = k;
    InterlockedIncrement((volatile LONG *)(g_page + CNT_SKIPPED));
    return 1;
}

static void find_visual(void)
{
    Pat p, head;
    BYTE *f[4], *fn, *lea, *c;
    int n, i = 0, j1, j3, j4, jz, jc, orig, inner, io, bv, mask, limit, every_ms;
    pat(&p, VIS_FUNC);
    pat(&head, VIS_HEAD);
    n = scan_image(&p, f, 4);
    if (n != 1) {
        note("visual_stack: SetInnerStates not found (%d matches), left alone", n);
        return;
    }
    fn = f[0] - 5;
    if (!at(fn, &head)) {
        note("visual_stack: SetInnerStates is already patched (by ccs_patch.py or another tool?), left alone");
        return;
    }
    lea = find_in(fn, 0x400, VIS_INNER);
    if (!lea) {
        note("visual_stack: InnerStates offset not found in the code, left alone");
        return;
    }
    inner = *(LONG *)(lea + 3);
    io = ini_int(L"interactiveObject", -1);
    bv = ini_int(L"bVisualByte", -1);
    mask = ini_int(L"bVisualMask", 0xFF) & 0xFF;
    limit = ini_int(L"limit", 300);
    every_ms = ini_int(L"stackUpdateMs", 0);
    if (every_ms < 0) every_ms = 0;
    if (every_ms > 5000) every_ms = 5000;
    if (ini_int(L"innerStates", inner) != inner) {
        note("visual_stack: InnerStates is at 0x%X in the code but 0x%X in the reflection data, left alone", inner,
             ini_int(L"innerStates", inner));
        return;
    }
    if (io <= 0 || bv <= 0 || !mask) {
        note("visual_stack: field offsets missing (InteractiveObject %d, bVisual %d), left alone", io, bv);
        return;
    }
    for (g_vis_nnames = 0; g_vis_nnames < 4; g_vis_nnames++) {
        wchar_t key[32];
        DWORD v;
        _snwprintf_s(key, 32, _TRUNCATE, L"visualClass%d", g_vis_nnames);
        v = (DWORD)ini_u64(key);
        if (!v) break;
        g_vis_names[g_vis_nnames] = v;
    }
    if (!g_vis_nnames) {
        note("visual_stack: the hopper stack class is not in the ini, left alone");
        return;
    }
    /* the class and the name of a UObject where visual_hopper reads them: checked on a known object. The address
       comes from the ini Scripts/main.lua writes just before ccs_perf_apply; a stale ini (another tool calling the
       export, a session ago) must not be read blindly */
    {
        const BYTE *known = (const BYTE *)(ULONG_PTR)ini_u64(L"layoutObject");
        ULONG_PTR known_class = (ULONG_PTR)ini_u64(L"layoutClass");
        DWORD known_name = (DWORD)ini_u64(L"layoutName");
        MEMORY_BASIC_INFORMATION mbi;
        if (!known || !known_class || !known_name ||
            !VirtualQuery(known, &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT ||
            (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) ||
            (SIZE_T)(known - (const BYTE *)mbi.BaseAddress) + UOBJ_NAME + 4 > mbi.RegionSize ||
            *(const ULONG_PTR *)(known + UOBJ_CLASS) != known_class ||
            *(const DWORD *)(known + UOBJ_NAME) != known_name) {
            note("visual_stack: the class and name of an object are not where expected, left alone");
            return;
        }
    }
    if (limit < 300) limit = 300;                                        /* below that a stack shows all its bills */
    g_vis_io = io;
    g_inner = inner;
    g_limit = limit;
    g_every_ms = every_ms;
    c = g_page + STUB_VISUAL;
#define REL32(target) put32(c, i, (LONG)((target) - (c + i + 4)))
    i = put(c, i, "F0 FF 05"); i = REL32(g_page + CNT_CALLS);           /* lock inc dword [calls] */
    i = put(c, i, "8B 42 08");                                           /* mov eax, [rdx+8]      new Num */
    i = put(c, i, "3D"); i = put32(c, i, limit);                         /* cmp eax, limit */
    j1 = i; i = put(c, i, "0F 8E 00 00 00 00");                          /* jle orig */
    i = put(c, i, "48 8B 81"); i = put32(c, i, io);                      /* mov rax, [rcx+InteractiveObject] */
    i = put(c, i, "48 85 C0");                                           /* test rax, rax */
    j3 = i; i = put(c, i, "0F 84 00 00 00 00");                          /* jz orig */
    i = put(c, i, "F6 80"); i = put32(c, i, bv); c[i++] = (BYTE)mask;    /* test byte [rax+bVisual], mask */
    j4 = i; i = put(c, i, "0F 84 00 00 00 00");                          /* jz orig */
    /* big visual stack: visual_window(component, new list, &header) decides */
    i = put(c, i, "48 83 EC 48");                                        /* sub rsp, 48h  (aligned: shadow, header, saves) */
    i = put(c, i, "48 89 4C 24 30");                                     /* mov [rsp+30h], rcx */
    i = put(c, i, "48 89 54 24 38");                                     /* mov [rsp+38h], rdx */
    i = put(c, i, "4C 8D 44 24 20");                                     /* lea r8, [rsp+20h] */
    i = put(c, i, "48 B8"); i = put64(c, i, (ULONG_PTR)visual_window);   /* mov rax, visual_window */
    i = put(c, i, "FF D0");                                              /* call rax */
    i = put(c, i, "85 C0");                                              /* test eax, eax */
    jz = i; i = put(c, i, "74 00");                                      /* jz done */
    i = put(c, i, "48 8B 4C 24 30");                                     /* mov rcx, [rsp+30h] */
    i = put(c, i, "48 8D 54 24 20");                                     /* lea rdx, [rsp+20h] */
    jc = i; i = put(c, i, "E8 00 00 00 00");                             /* call orig */
    c[jz + 1] = (BYTE)(i - (jz + 2));                                    /* done: */
    i = put(c, i, "48 83 C4 48");                                        /* add rsp, 48h */
    i = put(c, i, "C3");                                                 /* ret */
    orig = i;
    i = put(c, i, VIS_HEAD);                                             /* the replaced instruction */
    i = jmp_abs(c, i, fn + 5);
#undef REL32
    *(LONG *)(c + j1 + 2) = orig - (j1 + 6);
    *(LONG *)(c + j3 + 2) = orig - (j3 + 6);
    *(LONG *)(c + j4 + 2) = orig - (j4 + 6);
    *(LONG *)(c + jc + 1) = orig - (jc + 5);
    FlushInstructionCache(GetCurrentProcess(), c, i);
    if (i > STUB_RHI - STUB_VISUAL) {
        note("visual_stack: ERROR stub too long (%d bytes)", i);
        return;
    }
    if (!near32(fn + 5, c)) {
        note("visual_stack: ERROR no memory near the game image");
        return;
    }
    g_visual.site = fn;
    g_visual.len = 5;
    memcpy(g_visual.orig, fn, 5);
    make_jmp(&g_visual, c);
    note("visual_stack: found at exe+0x%llX (InnerStates 0x%X, InteractiveObject 0x%X, bVisual 0x%X/0x%02X, hopper stacks "
         "of %d class(es) over %d bills: a window of the oldest and the newest, %d-%d%s)", (unsigned long long)(fn - g_base),
         inner, io, bv, mask, g_vis_nnames, limit, T_MIN, T_MAX, every_ms ? ", counted bills at most every stackUpdateMs" : "");
}

/* ------------------------------------------------------------------ rhi_sampler_trap (diagnostic) */

/* The D3D12 RHI builds the sampler descriptor table of a shader stage from the sampler pointers in its state
   cache (context + 0x2C50 + stage * 0x100 + 0x18, one per slot) and reads a 16-bit ID at +0x78 of each. On
   2026-11-17 the game crashed there in the virtual shadow map pass with a sampler pointer of 8 (pixel shader,
   slot 0). The trap checks every sampler pointer before that read: a pointer below 64 KB or not 8-byte aligned
   is logged with stage, slot and the context, a full memory dump is written once (if asked), and the slot is
   treated as empty, which this code already handles (ID 0). */
#define RHI_LOOP "4A 8D 34 20 48 89 55 C4 48 89 55 CC 48 89 55 D4 48 89 55 DC 33 D2 E8 ?? ?? ?? ?? 33 C0 89 7D A0 " \
                 "33 C9 48 89 85 ?? ?? ?? ?? 85 FF 74 ?? 66 90 48 8B 44 CE 18 48 85 C0 74 06 0F B7 50 78 EB 02 33 D2"
#define RHI_SITE 0x2F                                /* mov rax, [rsi+rcx*8+18h]; test rax, rax; je +6 */
#define CNT_RHI 0x810
static Patch g_rhi = {"rhi_sampler_trap"};
static int g_rhi_tried, g_rhi_dump;
static volatile LONG g_rhi_dumping;

typedef BOOL(WINAPI *MiniDumpWriteDump_t)(HANDLE, DWORD, HANDLE, MINIDUMP_TYPE, PMINIDUMP_EXCEPTION_INFORMATION,
                                          PMINIDUMP_USER_STREAM_INFORMATION, PMINIDUMP_CALLBACK_INFORMATION);

static void full_dump(CONTEXT *ctx, BYTE *site)
{
    wchar_t path[MAX_PATH];
    SYSTEMTIME t;
    HANDLE f;
    HMODULE dbg = LoadLibraryW(L"dbghelp.dll");
    MiniDumpWriteDump_t write = dbg ? (MiniDumpWriteDump_t)GetProcAddress(dbg, "MiniDumpWriteDump") : NULL;
    EXCEPTION_RECORD rec;
    EXCEPTION_POINTERS ptrs;
    MINIDUMP_EXCEPTION_INFORMATION info;            /* packed to 4 bytes in dbghelp.h: a plain struct of ours was wrong */
    BOOL ok;
    if (!write) {
        note("rhi_sampler_trap: ERROR dbghelp.dll not available, no dump");
        return;
    }
    GetLocalTime(&t);
    {
        /* rhiSamplerDumpDir: where the dump goes (default: the mod folder); needs room for the whole game memory */
        wchar_t dir[MAX_PATH], ini[MAX_PATH];
        size_t len;
        _snwprintf_s(ini, MAX_PATH, _TRUNCATE, L"%sccs_perf.ini", g_dir);
        GetPrivateProfileStringW(L"patch", L"rhiSamplerDumpDir", g_dir, dir, MAX_PATH, ini);
        len = wcslen(dir);
        if (len && dir[len - 1] != L'\\' && dir[len - 1] != L'/' && len + 1 < MAX_PATH) wcscat_s(dir, MAX_PATH, L"\\");
        _snwprintf_s(path, MAX_PATH, _TRUNCATE, L"%sccs_perf_%04d%02d%02d_%02d%02d%02d.dmp", dir, t.wYear, t.wMonth, t.wDay,
                     t.wHour, t.wMinute, t.wSecond);
    }
    f = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) {
        note("rhi_sampler_trap: ERROR cannot create %ls (%lu)", path, GetLastError());
        return;
    }
    memset(&rec, 0, sizeof rec);
    rec.ExceptionCode = 0xE0CC5001;                  /* ours: "bad sampler pointer caught" */
    rec.ExceptionAddress = site;
    ptrs.ExceptionRecord = &rec;
    ptrs.ContextRecord = ctx;
    info.ThreadId = GetCurrentThreadId();
    info.ExceptionPointers = &ptrs;
    info.ClientPointers = FALSE;
    note("rhi_sampler_trap: writing a full memory dump to %ls (the game stops for a while)", path);
    /* MiniDumpWithFullMemory | WithHandleData | WithUnloadedModules | WithThreadInfo | WithFullMemoryInfo */
    ok = write(GetCurrentProcess(), GetCurrentProcessId(), f,
               (MINIDUMP_TYPE)(MiniDumpWithFullMemory | MiniDumpWithHandleData | MiniDumpWithUnloadedModules |
                               MiniDumpWithThreadInfo | MiniDumpWithFullMemoryInfo), &info, NULL, NULL);
    {
        DWORD err = ok ? 0 : GetLastError();
        CloseHandle(f);
        if (ok) note("rhi_sampler_trap: dump written");
        else note("rhi_sampler_trap: dump FAILED (error 0x%08lX)", err);
    }
}

/* called from the stub on the RHI thread with a bad sampler pointer */
static void __cdecl rhi_bad_sampler(unsigned stage, unsigned slot, ULONG_PTR value, BYTE *context)
{
    CONTEXT ctx;
    LONG n = InterlockedIncrement((volatile LONG *)(g_page + CNT_RHI));
    RtlCaptureContext(&ctx);
    if (n <= 20 || n % 1000 == 0)
        note("rhi_sampler_trap: #%ld bad sampler pointer %p, shader stage %u slot %u, D3D12 context %p (slot at %p); "
             "used as no sampler", n, (void *)value, stage, slot, context, context + 0x2C50 + stage * 0x100 + 0x18 + slot * 8);
    if (g_rhi_dump && InterlockedCompareExchange(&g_rhi_dumping, 1, 0) == 0)
        full_dump(&ctx, g_rhi.site);
}

static void find_rhi(void)
{
    Pat p;
    BYTE *f[4], *site, *c;
    int n, i = 0, jnull, jbad1, jbad2, bad, nul;
    pat(&p, RHI_LOOP);
    n = scan_image(&p, f, 4);
    if (n != 1) {
        note("rhi_sampler_trap: sampler loop not found (%d matches), left alone", n);
        return;
    }
    site = f[0] + RHI_SITE;
    g_rhi_dump = ini_int(L"rhiSamplerDump", 0);
    c = g_page + STUB_RHI;
    i = put(c, i, "48 8B 44 CE 18");                                     /* mov rax, [rsi+rcx*8+18h] */
    i = put(c, i, "48 85 C0");                                           /* test rax, rax */
    jnull = i; i = put(c, i, "74 00");                                   /* jz null */
    /* rhiSamplerTrapTest=1 (only for testing the trap): every sampler counts as bad */
    i = put(c, i, "49 BA"); i = put64(c, i, ini_int(L"rhiSamplerTrapTest", 0) ? ~(ULONG_PTR)0 : 0x10000); /* mov r10, limit */
    i = put(c, i, "49 3B C2");                                           /* cmp rax, r10 */
    jbad1 = i; i = put(c, i, "72 00");                                   /* jb bad */
    i = put(c, i, "A8 07");                                              /* test al, 7 */
    jbad2 = i; i = put(c, i, "75 00");                                   /* jnz bad */
    i = jmp_abs(c, i, site + 10);                                        /* good: movzx edx, word [rax+78h] */
    bad = i;
    i = put(c, i, "51 50");                                              /* push rcx; push rax  (stays aligned) */
    i = put(c, i, "48 83 EC 20");                                        /* sub rsp, 20h */
    i = put(c, i, "4D 8B CD");                                           /* mov r9, r13          context */
    i = put(c, i, "4C 8B C0");                                           /* mov r8, rax          value */
    i = put(c, i, "8B D1");                                              /* mov edx, ecx         slot */
    i = put(c, i, "41 8B CE");                                           /* mov ecx, r14d        stage */
    i = put(c, i, "48 B8"); i = put64(c, i, (ULONG_PTR)rhi_bad_sampler);  /* mov rax, handler */
    i = put(c, i, "FF D0");                                              /* call rax */
    i = put(c, i, "48 83 C4 20");                                        /* add rsp, 20h */
    i = put(c, i, "58 59");                                              /* pop rax; pop rcx */
    nul = i;
    i = jmp_abs(c, i, site + 0x10);                                      /* null: xor edx, edx */
    c[jnull + 1] = (BYTE)(nul - (jnull + 2));
    c[jbad1 + 1] = (BYTE)(bad - (jbad1 + 2));
    c[jbad2 + 1] = (BYTE)(bad - (jbad2 + 2));
    FlushInstructionCache(GetCurrentProcess(), c, i);
    if (!near32(site + 5, c)) {
        note("rhi_sampler_trap: ERROR no memory near the game image");
        return;
    }
    g_rhi.site = site;
    g_rhi.len = 10;
    memcpy(g_rhi.orig, site, 10);
    make_jmp(&g_rhi, c);
    note("rhi_sampler_trap: found at exe+0x%llX", (unsigned long long)(site - g_base));
}

#include "save_scan.inc"

/* ------------------------------------------------------------------ exports */

#include "content_cache.inc"
#include "placement.inc"

static int g_found;

static int init(void)
{
    wchar_t exe[MAX_PATH];
    const wchar_t *name;
    IMAGE_DOS_HEADER *dos;
    if (g_base) return 1;
    GetModuleFileNameW(NULL, exe, MAX_PATH);
    name = wcsrchr(exe, L'\\');
    name = name ? name + 1 : exe;
    if (_wcsicmp(name, GAME_EXE) != 0) {
        note("not Cash Cleaner Simulator (%ls), nothing done", name);
        return 0;
    }
    g_base = (BYTE *)GetModuleHandleW(NULL);
    dos = (IMAGE_DOS_HEADER *)g_base;
    g_size = ((IMAGE_NT_HEADERS64 *)(g_base + dos->e_lfanew))->OptionalHeader.SizeOfImage;
    return 1;
}

/* find the sites (once) and switch on the patches the ini asks for */
EXPORT int ccs_perf_apply(void *L)
{
    (void)L;
    if (!init()) return 0;
    if (!g_found) {
        HMODULE pin;
        g_found = 1;
        /* stay loaded even if Lua closes the library: the patched code jumps into our stubs */
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                           (LPCWSTR)ccs_perf_apply, &pin);
        note("ccs_perf %s, game image at %p", VERSION, g_base);
        g_page = alloc_near();
        if (!g_page) {
            note("ERROR no memory near the game image, nothing done");
            return 0;
        }
        find_spin();
    }
    if (ini_int(L"spin", 1) && g_spin.site && !g_spin.on && switch_on(&g_spin))
        note("spin: on, the AsyncRoutine workers sleep 1 ms between checks");
    if (ini_int(L"visual_stack", 1) && !g_visual.site && g_page) find_visual();
    if (ini_int(L"visual_stack", 1) && g_visual.site && !g_visual.on && switch_on(&g_visual))
        note("visual_stack: on");
    if (ini_int(L"rhiSamplerTrap", 1) && !g_rhi.site && g_page && !g_rhi_tried) {
        g_rhi_tried = 1;
        find_rhi();
    }
    if (ini_int(L"rhiSamplerTrap", 1) && g_rhi.site && !g_rhi.on && switch_on(&g_rhi))
        note("rhi_sampler_trap: on%s", ini_int(L"rhiSamplerDump", 0) ? ", a full memory dump is written at the first catch" : "");
    g_ca_mode = ini_int(L"contentCache", 0);
    if (g_ca_mode > 0 && !g_content.site && g_page && !g_ca_tried) {
        g_ca_tried = 1;
        find_content();
    }
    if (g_ca_mode > 0 && g_content.site && !g_content.on && switch_on(&g_content))
        note("content_cache: on, mode %d (%s)", g_ca_mode, g_ca_mode == 2 ? "kept records are used" : "records compared only");
    if (ini_int(L"parallelPlacement", 0) && !g_place.site && g_page && !g_pl_tried) {
        g_pl_tried = 1;
        find_placement();
    }
    if (ini_int(L"parallelPlacement", 0) && g_place.site && !g_place_cancel.on && switch_on(&g_place_cancel) && switch_on(&g_place))
        note("parallel_placement: on");
    if (ini_int(L"save_scan", 0) && g_page) {
        size_t k;
        if (!g_save_scan_tried) {
            g_save_scan_tried = 1;
            find_save_scans();
        }
        for (k = 0; k < SAVE_SCAN_COUNT; k++) {
            Patch *p = &g_save_scan[k];
            if (p->site && !p->on && switch_on(p)) note("%s: on (AVX2 pointer search)", p->name);
        }
    }
    return 0;
}

/* put the original code back (the stubs stay, a thread may still be in one) */
EXPORT int ccs_perf_undo(void *L)
{
    Patch *ps[] = {&g_spin, &g_visual, &g_rhi, &g_save_scan[0], &g_save_scan[1], &g_save_scan[2], &g_content, &g_place, &g_place_cancel};
    size_t k;
    (void)L;
    for (k = 0; k < sizeof ps / sizeof ps[0]; k++) {
        Patch *p = ps[k];
        if (!p->on) continue;
        if (write_code(p->site, p->orig, p->len)) {
            p->on = 0;
            note("%s: off, original code back", p->name);
        } else {
            note("%s: ERROR could not restore the original code", p->name);
        }
    }
    return 0;
}

EXPORT int ccs_perf_stats(void *L)
{
    (void)L;
    note("save_scan: %d/%u sites active", g_save_scan[0].on + g_save_scan[1].on + g_save_scan[2].on,
         (unsigned)SAVE_SCAN_COUNT);
#define CNT(off) (g_page ? *(volatile DWORD *)(g_page + (off)) : 0UL)
    note("spin: %s; visual_stack: %s, calls %lu, of them big stacks updated with a window %lu, unchanged %lu, "
         "counted bills left for later %lu, windows rebuilt %lu, grown without a bill thrown in %lu, "
         "big stacks that are no hopper given all their bills %lu",
         g_spin.on ? "on" : (g_spin.site ? "off" : "not found"), g_visual.on ? "on" : (g_visual.site ? "off" : "not set up"),
         CNT(CNT_CALLS), CNT(CNT_SKIPPED), CNT(CNT_SAME), CNT(CNT_THROTTLED), CNT(CNT_REBUILT), CNT(CNT_GREW),
         CNT(CNT_WHOLE));
#undef CNT
    content_stats();
    placement_stats();
    note("rhi_sampler_trap: %s, bad sampler pointers caught %lu", g_rhi.on ? "on" : (g_rhi.site ? "off" : "not set up"),
         g_page ? *(volatile DWORD *)(g_page + CNT_RHI) : 0UL);
    return 0;
}

BOOL WINAPI DllMain(HINSTANCE h, DWORD reason, LPVOID r)
{
    (void)r;
    if (reason == DLL_PROCESS_ATTACH) {
        wchar_t *slash;
        g_self = h;
        DisableThreadLibraryCalls(h);
        GetModuleFileNameW(h, g_dir, MAX_PATH);
        slash = wcsrchr(g_dir, L'\\');
        if (slash) slash[1] = 0;
    }
    return TRUE;
}
