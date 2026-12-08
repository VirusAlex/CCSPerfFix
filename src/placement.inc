/* ------------------------------------------------------------------ parallel_placement
 *
 * Where a container (a pallet) puts its content is computed by the game's "ContainerPlacement" async routine: one
 * worker thread, one container at a time, at most one started per frame (UInteractiveObjectSubsystem's per-frame
 * queue processor, exe 0x42235A0 in the 2026-08-26 build, reached by a tail jump from the subsystem's Tick). On a
 * loaded save with 66 big pallets that one thread is busy for about 20 s and the containers wait for it.
 *
 * The compute function of the routine (its vtable slot 6) reads only its own input copy and writes a new output:
 * no shared caches, no global random stream (it seeds a local one from the container's id). parallel_placement
 * makes PL_WORKERS more routines of the game's own kind (same vtable, started by the game's start function, so they
 * are engine threads with the engine's per-thread memory caches; plain threads of ours were ten times slower on the
 * engine allocator's lock) and replaces the queue processor: it starts each queued container on a free routine the
 * way the game does (TryStartWith with the game's input builder) and applies finished results on the game thread
 * with the game's own apply function (at most PL_APPLY per frame). A container never has two
 * jobs at once (a newer request waits until the older result is applied, as with the game's single routine). The
 * container's deinitialization (the game's queue cancel function) marks its jobs cancelled: their results are
 * dropped without touching the container. A job started by the game's own routine before this was switched on is
 * still collected the game's way.
 */

#define PL_TICK "40 53 48 83 EC 30 0F 29 74 24 20 48 8B D9 0F 28 F1 E8 ?? ?? ?? ?? 0F 28 CE 48 8B CB E8 ?? ?? ?? ?? " \
                "48 8B 8B ?? ?? ?? ?? 48 85 C9 74 08 0F 28 CE E8 ?? ?? ?? ?? 48 8B CB 0F 28 74 24 20 48 83 C4 30 5B E9"
#define PL_TICK_JMP 0x42                          /* jmp QueueProcessor (tail call) */
#define PL_PROC "40 56 48 81 EC 20 02 00 00 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 84 24 F0 01 00 00 83 B9 ?? ?? ?? ?? 00 " \
                "48 8B F1 75 20 48 8B 81 ?? ?? ?? ?? 48 85 C0"
#define PL_CANCEL "48 8B C4 48 89 48 08 48 83 EC 58 4C 89 70 D0 4C 8B F2 48 63 91 ?? ?? ?? ?? 85 D2 0F 84"
#define PL_START "40 53 48 83 EC 40 48 83 79 08 00 48 8B D9 75 4C 48 8B 01 48 8D 54 24 30 FF 50 38 83 78 08 00 74 05 " \
                 "48 8B 10 EB 07 48 8D 15 ?? ?? ?? ?? C6 44 24 28 00 45 33 C9 45 33 C0 48 C7 44 24 20 FF FF FF FF 48 8B CB E8"
#define PL_UNIT 0x1A8                             /* FContainerPlacementUnit: Container, request (0x1A0) */
#define PL_JOBS 8                                 /* at most; placementWorkers in the ini, default 6 */
#define PL_APPLY 4

typedef struct { void *type; BYTE *mem; } FIS;    /* FInstancedStruct */
typedef struct {
    int state;                                    /* 0 free, 1 computing on its routine */
    int cancelled;
    BYTE *routine;                                /* a routine object of ours (the game's class) */
    BYTE *subsys, *container;
    BYTE id[16];
    DWORD started;
} PlJob;
typedef struct { void *callable; void *closure; } PlFnRef;  /* TFunctionRef<void(FInstancedStruct&)> */

typedef void (*PlProcFn)(BYTE *subsys);
typedef char (*PlTryGetFn)(BYTE *routine, FIS *out, int wait);
typedef void *(*PlStructFn)(void);
typedef void (*PlApplyFn)(BYTE *container, BYTE *transforms, BYTE *debug);
typedef void (*PlResetFn)(FIS *fis);
typedef void (*PlBuildFn)(BYTE *unit, FIS *dst);
typedef void (*PlDtorFn)(BYTE *request);
typedef void (*PlShrinkFn)(TArr *queue);
typedef void (*PlMarkFn)(BYTE *object);
typedef char (*PlTryStartFn)(BYTE *routine, PlFnRef *fill);
typedef void (*PlStartFn)(BYTE *routine);

static Patch g_place = {"parallel_placement"}, g_place_cancel = {"parallel_placement_cancel"};
static int g_pl_tried, g_pl_queue, g_pl_active, g_pl_routine, g_pl_failed;
static int g_ca_io, g_ca_uid;                     /* UContainerObjectComponent::InteractiveObject, AInteractiveObject::UniqueID */
static PlProcFn g_pl_orig;
static PlTryGetFn g_pl_tryget;
static PlStructFn g_pl_outstruct;
static PlApplyFn g_pl_apply;
static PlResetFn g_pl_reset;
static PlBuildFn g_pl_build;
static PlDtorFn g_pl_dtor;
static PlShrinkFn g_pl_shrink;
static PlMarkFn g_pl_mark;
static const BYTE *g_pl_gcflag;
static PlTryStartFn g_pl_trystart;
static PlStartFn g_pl_start;
static void *g_pl_thunk;
static int g_pl_ready, g_pl_workers = 6;
static PlJob g_pl_jobs[PL_JOBS];
static unsigned c_pl_started, c_pl_applied, c_pl_dropped, c_pl_cancelled, c_pl_original, c_pl_peak, c_pl_maxms;
static ULONGLONG c_pl_totalms;

static int pl_valid(const BYTE *o)                /* as the game: not flagged garbage (ObjectFlags bit 30) */
{
    return o && !((*(const DWORD *)(o + 8) >> 30) & 1);
}

/* PL_WORKERS routine objects of the game's ContainerPlacement class (vtable from the subsystem's own routine), each
   started with the game's start function: idle flag 1, stop flag 0, input and output empty, as the game's factory
   makes them. They are never stopped or freed (they idle in the game's wait loop, which the spin patch slows down). */
static int pl_start_workers(BYTE *subsys)
{
    BYTE *routine = *(BYTE **)(subsys + g_pl_routine);
    int k;
    if (!routine || !*(BYTE **)routine) return 0;
    for (k = 0; k < g_pl_workers; k++) {
        BYTE *o = (BYTE *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, 0x40);
        if (!o) return 0;
        *(BYTE **)o = *(BYTE **)routine;                                /* vtable */
        *(LONG *)(o + 0x10) = 1;                                        /* idle */
        g_pl_start(o);
        if (!*(BYTE **)(o + 8)) {
            note("parallel_placement: ERROR a routine thread did not start");
            return 0;
        }
        g_pl_jobs[k].routine = o;
    }
    g_pl_ready = 1;
    note("parallel_placement: %d more placement routines started", g_pl_workers);
    return 1;
}

static void pl_remove_unit(TArr *q, int i)
{
    BYTE *unit = q->data + (SIZE_T)i * PL_UNIT;
    g_pl_dtor(unit + 8);
    if (i + 1 < q->num) memmove(unit, unit + PL_UNIT, (size_t)(q->num - i - 1) * PL_UNIT);
    q->num--;
}

static void pl_process(BYTE *subsys)
{
    TArr *q = (TArr *)(subsys + g_pl_queue);
    BYTE **active = (BYTE **)(subsys + g_pl_active);
    BYTE *routine = *(BYTE **)(subsys + g_pl_routine);
    int i, applied = 0, removed = 0, busy = 0;
    if (!g_pl_ready && g_pl_failed < 600 && !pl_start_workers(subsys)) g_pl_failed++;
    if (!g_pl_ready) {
        g_pl_orig(subsys);
        return;
    }
    /* a job the game's own routine was given before parallel_placement took over */
    if (*active && pl_valid(*active) && routine) {
        FIS out = {0, 0};
        if (g_pl_tryget(routine, &out, 0)) {
            if (out.type == g_pl_outstruct() && out.mem) g_pl_apply(*active, out.mem, out.mem + 0x50);
            *active = NULL;
            c_pl_original++;
        }
        g_pl_reset(&out);
    }
    /* finished jobs */
    for (i = 0; i < PL_JOBS; i++) {
        PlJob *j = &g_pl_jobs[i];
        FIS out = {0, 0};
        DWORD ms;
        if (!j->routine || !j->state || *(volatile LONG *)(j->routine + 0x10) != 1) continue;
        if (j->subsys == subsys && !j->cancelled && pl_valid(j->container) && applied >= PL_APPLY) continue;  /* next frame */
        ms = GetTickCount() - j->started;
        if (g_pl_tryget(j->routine, &out, 0) && j->subsys == subsys && !j->cancelled && pl_valid(j->container)) {
            BYTE *io = *(BYTE **)(j->container + g_ca_io);
            if (pl_valid(io) && memcmp(io + g_ca_uid, j->id, 16) == 0 && out.type == g_pl_outstruct() && out.mem) {
                g_pl_apply(j->container, out.mem, out.mem + 0x50);
                applied++;
                c_pl_applied++;
                c_pl_totalms += ms;
                if (ms > c_pl_maxms) c_pl_maxms = ms;
            } else {
                c_pl_dropped++;
            }
        } else if (j->cancelled) {
            c_pl_cancelled++;
        } else {
            c_pl_dropped++;
        }
        g_pl_reset(&out);
        j->container = NULL;
        j->subsys = NULL;
        j->state = 0;
    }
    /* start queued containers, in queue order, one job per container */
    for (i = 0; i < q->num;) {
        BYTE *unit = q->data + (SIZE_T)i * PL_UNIT, *c = *(BYTE **)unit, *io;
        PlJob *free_job = NULL;
        PlFnRef fill;
        int k, inflight = 0;
        if (!pl_valid(c)) {
            pl_remove_unit(q, i);
            removed = 1;
            continue;
        }
        for (k = 0; k < PL_JOBS; k++) {
            if (g_pl_jobs[k].state && g_pl_jobs[k].container == c) inflight = 1;
            if (g_pl_jobs[k].routine && !g_pl_jobs[k].state && !free_job && *(volatile LONG *)(g_pl_jobs[k].routine + 0x10) == 1)
                free_job = &g_pl_jobs[k];
        }
        if (inflight || c == *active) {
            i++;
            continue;
        }
        if (!free_job) break;
        if (g_pl_gcflag && *g_pl_gcflag) g_pl_mark(c);
        fill.callable = g_pl_thunk;                                     /* the game's input builder (unit, &input) */
        fill.closure = unit;
        if (!g_pl_trystart(free_job->routine, &fill)) break;
        io = *(BYTE **)(c + g_ca_io);
        free_job->container = c;
        free_job->subsys = subsys;
        free_job->cancelled = 0;
        free_job->started = GetTickCount();
        free_job->state = 1;
        if (pl_valid(io)) memcpy(free_job->id, io + g_ca_uid, 16); else memset(free_job->id, 0, 16);
        pl_remove_unit(q, i);
        removed = 1;
        c_pl_started++;
    }
    if (removed) g_pl_shrink(q);
    for (i = 0; i < PL_JOBS; i++) if (g_pl_jobs[i].state) busy++;
    if ((unsigned)busy > c_pl_peak) c_pl_peak = (unsigned)busy;
}

/* the game cancels a container's placement when the container is deinitialized */
static void pl_cancel(BYTE *subsys, BYTE *container)
{
    int i;
    (void)subsys;
    for (i = 0; i < PL_JOBS; i++)
        if (g_pl_jobs[i].state && g_pl_jobs[i].container == container) g_pl_jobs[i].cancelled = 1;
}

static void find_placement(void)
{
    Pat tick, proc, cancel;
    BYTE *f[4], *t, *p, *cn, *thunk, *c;
    int n, i = 0, w;
    pat(&tick, PL_TICK);
    pat(&proc, PL_PROC);
    pat(&cancel, PL_CANCEL);
    if (scan_image(&tick, f, 4) != 1) {
        note("parallel_placement: the subsystem tick not found, left alone");
        return;
    }
    t = f[0];
    if ((n = scan_image(&proc, f, 4)) != 1) {
        note("parallel_placement: the queue processor not found (%d matches), left alone", n);
        return;
    }
    p = f[0];
    if (t[PL_TICK_JMP] != 0xE9 || rel_target(t + PL_TICK_JMP) != p) {
        note("parallel_placement: the tick does not end with a jump to the queue processor, left alone");
        return;
    }
    if (scan_image(&cancel, f, 4) != 1) {
        note("parallel_placement: the queue cancel function not found, left alone");
        return;
    }
    cn = f[0];
    /* the processor's own instructions: offsets and the game functions it calls */
    if (p[0xAB] != 0xE8 || p[0xD0] != 0xE8 || p[0x10C] != 0xE8 || p[0x129] != 0xE8 || p[0x157] != 0x80 || p[0x158] != 0x3D ||
        p[0x187] != 0xE8 || p[0x1AC] != 0x48 || p[0x1AD] != 0x8D || p[0x1AE] != 0x05 || p[0x1C5] != 0xE8 || p[0x211] != 0xE8) {
        note("parallel_placement: the queue processor differs from the known build, left alone");
        return;
    }
    g_pl_queue = *(LONG *)(p + 0x1D) - 8;          /* cmp dword [rcx + Queue.Num], 0 */
    g_pl_active = *(LONG *)(p + 0x2A);             /* mov rax, [rcx + Active] */
    g_pl_routine = *(LONG *)(p + 0x61);            /* mov r12, [rcx + routine] */
    g_pl_tryget = (PlTryGetFn)rel_target(p + 0xAB);
    g_pl_outstruct = (PlStructFn)rel_target(p + 0xD0);
    g_pl_apply = (PlApplyFn)rel_target(p + 0x10C);
    g_pl_reset = (PlResetFn)rel_target(p + 0x129);
    g_pl_gcflag = p + 0x157 + 7 + *(LONG *)(p + 0x159);
    g_pl_mark = (PlMarkFn)rel_target(p + 0x187);
    thunk = p + 0x1AC + 7 + *(LONG *)(p + 0x1AF);
    if (thunk[0] != 0xE9) {
        note("parallel_placement: the input builder thunk differs, left alone");
        return;
    }
    g_pl_build = (PlBuildFn)rel_target(thunk);
    g_pl_thunk = thunk;
    if (p[0x1B8] != 0xE8) {
        note("parallel_placement: the queue processor differs from the known build, left alone");
        return;
    }
    g_pl_trystart = (PlTryStartFn)rel_target(p + 0x1B8);
    {
        Pat st;
        pat(&st, PL_START);
        if (scan_image(&st, f, 4) != 1) {
            note("parallel_placement: the routine start function not found, left alone");
            return;
        }
        g_pl_start = (PlStartFn)f[0];
    }
    g_pl_dtor = (PlDtorFn)rel_target(p + 0x1C5);
    g_pl_shrink = (PlShrinkFn)rel_target(p + 0x211);
    if (g_pl_queue != 0x2B0 || g_pl_active != 0x2C0 || g_pl_routine != 0x1E8) {
        note("parallel_placement: unexpected subsystem offsets (queue 0x%X, active 0x%X, routine 0x%X), left alone",
             g_pl_queue, g_pl_active, g_pl_routine);
        return;
    }
    g_pl_workers = ini_int(L"placementWorkers", 6);
    if (g_pl_workers < 1) g_pl_workers = 1;
    if (g_pl_workers > PL_JOBS) g_pl_workers = PL_JOBS;
    g_ca_io = ini_int(L"containerObject", -1);
    g_ca_uid = ini_int(L"uniqueId", -1);
    if (g_ca_io <= 0 || g_ca_uid <= 0) {
        note("parallel_placement: container/object field offsets missing in the ini, left alone");
        return;
    }
    g_pl_orig = (PlProcFn)p;
    /* H1: the tick's tail jump goes to pl_process */
    c = g_page + STUB_PLACE;
    i = put(c, i, "48 B8"); i = put64(c, i, (ULONG_PTR)pl_process);
    i = put(c, i, "FF E0");
    /* H2: cancel(subsys, container) first tells pl_cancel, then runs as before */
    w = i;
    i = put(c, i, "51 52 48 83 EC 28");                                 /* push rcx; push rdx; sub rsp, 28h */
    i = put(c, i, "48 B8"); i = put64(c, i, (ULONG_PTR)pl_cancel);
    i = put(c, i, "FF D0");                                              /* call rax */
    i = put(c, i, "48 83 C4 28 5A 59");                                 /* add rsp, 28h; pop rdx; pop rcx */
    i = put(c, i, "48 8B C4 48 89 48 08");                              /* the replaced instructions */
    i = jmp_abs(c, i, cn + 7);
    FlushInstructionCache(GetCurrentProcess(), c, i);
    if (!near32(t + PL_TICK_JMP + 5, c) || !near32(cn + 5, c + w)) {
        note("parallel_placement: ERROR no memory near the game image");
        return;
    }
    g_place.site = t + PL_TICK_JMP;
    g_place.len = 5;
    memcpy(g_place.orig, g_place.site, 5);
    make_jmp(&g_place, c);
    g_place_cancel.site = cn;
    g_place_cancel.len = 7;
    memcpy(g_place_cancel.orig, cn, 7);
    make_jmp(&g_place_cancel, c + w);
    note("parallel_placement: found (tick exe+0x%llX, processor exe+0x%llX, cancel exe+0x%llX), %d workers",
         (unsigned long long)(t - g_base), (unsigned long long)(p - g_base), (unsigned long long)(cn - g_base), g_pl_workers);
    (void)g_pl_build;
}

static void placement_stats(void)
{
    note("parallel_placement: %s; placements computed %u (applied %u, dropped %u, cancelled %u), by the game's routine %u, "
         "at most %u at once, compute %llu ms in all, longest %u ms",
         g_place.on ? "on" : (g_place.site ? "off" : "not set up"), c_pl_started, c_pl_applied, c_pl_dropped,
         c_pl_cancelled, c_pl_original, c_pl_peak, c_pl_totalms, c_pl_maxms);
}
