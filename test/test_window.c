/* Offline test of visual_window (the window a big visual stack gets) on a modelled counter hopper: the oldest
   bill first (counted from the start), bills thrown in at the end, bills taken out from the end. The stack
   (InnerStates) is updated like SetInnerStates would: it becomes the list it is given. Checked after every step:
     - the stack is the oldest F plus the newest R bills of the hopper (bottom and top as the whole hopper),
       T_MIN..T_MAX bills, or the whole hopper;
     - its number of bills changes whenever its bills change (the stack updates its look only then), grows when
       bills are thrown in (the add animation) and otherwise does not grow (no add animation for nothing);
     - a thrown-in bill is one pure addition, a counted bill one pure removal, a take-out removes the bills taken,
       except where the window is rebuilt, cut back or refilled.
   A second run with stackUpdateMs: counted bills may be left for later, nothing else. Last, a big stack of another
   class than the hopper's (a bay of Marked Counter Four Slots) must get its whole list.
   Build and run: test.cmd */
#include <stdlib.h>
#include "../src/ccs_perf.c"

static BYTE page[0x4000];
static BYTE comp[0x400];
static BYTE stack_object[0x100], stack_class[0x100];   /* the stack actor and its class (UObjectBase fields only) */
#define HOPPER_NAME 0x1234u                             /* FName index of BP_MoneyCounterStack_C in this model */
static BYTE stack_mem[64 * 1024 * 16];
static BYTE before[64 * 1024 * 16];
static BYTE hopper[64 * 1024 * 16];
static int hopper_n, next_id = 1, fails, exact, other, grew_idle, lost_add, throttled_run;

static void guid(BYTE *at, int id) { memset(at, 0, 16); memcpy(at, &id, 4); }
static int id_of(const BYTE *at) { int id; memcpy(&id, at, 4); return id; }
static int contains(const BYTE *list, int n, int id)
{
    int i;
    for (i = 0; i < n; i++) if (id_of(list + i * 16) == id) return 1;
    return 0;
}
static TArr *cur_arr(void) { return (TArr *)(comp + 0x1B0); }

/* kind: 0 start, 1 thrown in (k), 2 counted, 3 taken out (k) */
static void step(const char *what, int kind, int k)
{
    TArr src = {hopper, hopper_n, hopper_n}, out;
    TArr *cur = cur_arr();
    int m = cur->num, adds = 0, removes = 0, i, f, n = hopper_n, skipped = 0;
    memcpy(before, cur->data, (size_t)m * 16);
    if (n > g_limit) {
        if (!visual_window(comp, &src, &out)) skipped = 1;
    } else {
        out = src;
    }
    if (!skipped) {
        memcpy(stack_mem, out.data, (size_t)out.num * 16);   /* SetInnerStates: the stack becomes this list */
        cur->data = stack_mem;
        cur->num = out.num;
    }
    for (i = 0; i < cur->num; i++) if (!contains(before, m, id_of(stack_mem + i * 16))) adds++;
    for (i = 0; i < m; i++) if (!contains(stack_mem, cur->num, id_of(before + i * 16))) removes++;
    /* shape: oldest f + newest (num - f) */
    for (f = 0; f < cur->num && f < n && id_of(stack_mem + f * 16) == id_of(hopper + f * 16); f++) ;
    if (memcmp(stack_mem + (size_t)f * 16, hopper + (size_t)(n - (cur->num - f)) * 16, (size_t)(cur->num - f) * 16) != 0) {
        if (!(throttled_run && kind == 2)) { printf("FAIL %s: not the oldest and the newest bills\n", what); fails++; }
    }
    if (id_of(stack_mem + (cur->num - 1) * 16) != id_of(hopper + (n - 1) * 16) ||
        id_of(stack_mem + (cur->num - 2) * 16) != id_of(hopper + (n - 2) * 16)) {
        printf("FAIL %s: top differs\n", what); fails++;
    }
    if (id_of(stack_mem) != id_of(hopper) && !(throttled_run && skipped && kind == 2)) {
        printf("FAIL %s: bottom differs\n", what); fails++;
    }
    if (n > g_limit && cur->num != n && (cur->num < T_MIN || cur->num > T_MAX + 1)) {
        printf("FAIL %s: %d states\n", what, cur->num); fails++;
    }
    if (kind == 0) return;
    if (skipped) {
        if (kind != 2 || !throttled_run) { printf("FAIL %s: skipped\n", what); fails++; }
        return;
    }
    if (cur->num == m) { printf("FAIL %s: bills changed but not their number\n", what); fails++; }
    if (kind == 1 && cur->num < m) lost_add++;
    if (kind != 1 && cur->num > m) grew_idle++;
    if ((kind == 1 && adds == k && removes == 0) || (kind == 2 && adds == 0 && removes >= 1 &&
        (throttled_run || removes == 1)) || (kind == 3 && adds == 0 && removes == k))
        exact++;
    else
        other++;
}

static void throw_in(int k)
{
    int i;
    for (i = 0; i < k; i++) guid(hopper + (size_t)(hopper_n + i) * 16, next_id++);
    hopper_n += k;
    step("throw in", 1, k);
}
static void count_one(void)
{
    memmove(hopper, hopper + 16, (size_t)(hopper_n - 1) * 16);
    hopper_n--;
    step("count", 2, 1);
}
static void take_out(int k)
{
    hopper_n -= k;
    step("take out", 3, k);
}

static void run(int every_ms)
{
    int i, r;
    TArr *cur = cur_arr();
    memset(page, 0, sizeof page);
    memset(g_wt, 0, sizeof g_wt);
    g_every_ms = every_ms;
    throttled_run = every_ms != 0;
    exact = other = grew_idle = lost_add = 0;
    cur->data = stack_mem;
    cur->num = 0;
    hopper_n = 0;
    for (i = 0; i < 10000; i++) guid(hopper + (size_t)i * 16, next_id++);   /* oldest first */
    hopper_n = 10000;
    step("start", 0, 0);
    for (i = 0; i < 600; i++) count_one();
    for (i = 0; i < 350; i++) throw_in(1);
    srand(7);
    for (i = 0; i < 5000; i++) {
        r = rand() % 3;
        if (r == 0) throw_in(1); else count_one();
    }
    for (i = 0; i < 3000; i++) {
        r = rand() % 20;
        if (r < 8) throw_in(1);
        else if (r < 16) count_one();
        else if (r < 17) throw_in(1 + rand() % 100);
        else if (r < 18) take_out(1);
        else if (r < 19) take_out(1 + rand() % 100);
    }
    printf("  mixed play: exact %d, other %d, grew without a bill thrown in %d, thrown in but shrank %d\n",
           exact, other, grew_idle, lost_add);
    exact = other = grew_idle = lost_add = 0;
    for (i = 0; i < 2000; i++) count_one();   /* only counting */
    printf("  2000 bills only counted: exact %d, other %d, grew without a bill thrown in %d\n", exact, other, grew_idle);
    while (hopper_n > 250) count_one();       /* down past the limit to the whole list */
    for (i = 0; i < 700; i++) throw_in(1);    /* and up past it again */
    printf("  hopper %d, stack %d; dll counters: updated %ld, unchanged %ld, left for later %ld, rebuilt %ld, grew %ld\n",
           hopper_n, cur->num, *(LONG *)(page + CNT_SKIPPED), *(LONG *)(page + CNT_SAME),
           *(LONG *)(page + CNT_THROTTLED), *(LONG *)(page + CNT_REBUILT), *(LONG *)(page + CNT_GREW));
}

/* a stack of another class (a bay of Marked Counter Four Slots: its stack holds the bay's bills) keeps every bill */
static void other_class(void)
{
    static BYTE bay[1000 * 16];
    TArr src = {bay, 1000, 1000}, out = {0, 0, 0};
    TArr *cur = cur_arr();
    LONG before_whole = *(LONG *)(page + CNT_WHOLE);
    int i;
    for (i = 0; i < 1000; i++) guid(bay + (size_t)i * 16, next_id++);
    cur->data = stack_mem;
    cur->num = 0;
    *(DWORD *)(stack_class + UOBJ_NAME) = 0xB5;           /* BP_MoneyStack_C */
    if (visual_window(comp, &src, &out) != 1 || out.data != bay || out.num != 1000 || out.max != 1000 ||
        *(LONG *)(page + CNT_WHOLE) != before_whole + 1) {
        printf("FAIL a bay stack of 1000 bills did not get its whole list (%d bills)\n", out.num);
        fails++;
    } else {
        printf("  a bay stack of another class: all 1000 bills\n");
    }
    *(BYTE **)(stack_object + UOBJ_CLASS) = NULL;        /* no class: no window either */
    out.num = 0;
    if (visual_window(comp, &src, &out) != 1 || out.num != 1000) { printf("FAIL an object without a class\n"); fails++; }
    *(BYTE **)(stack_object + UOBJ_CLASS) = stack_class;
    *(DWORD *)(stack_class + UOBJ_NAME) = HOPPER_NAME;
}

int main(void)
{
    g_page = page;
    g_inner = 0x1B0;
    g_limit = 300;
    /* the component's InteractiveObject is the hopper stack, its class named like the one in g_vis_names */
    g_vis_io = 0xA8;
    g_vis_names[0] = HOPPER_NAME;
    g_vis_nnames = 1;
    *(BYTE **)(comp + g_vis_io) = stack_object;
    *(BYTE **)(stack_object + UOBJ_CLASS) = stack_class;
    *(DWORD *)(stack_class + UOBJ_NAME) = HOPPER_NAME;
    printf("every bill:\n");
    run(0);
    printf("counted bills at most every 60 s (all left for later):\n");
    run(60000);
    other_class();
    printf(fails ? "WINDOW TEST FAILED (%d)\n" : "WINDOW TEST PASSED\n", fails);
    return fails != 0;
}
