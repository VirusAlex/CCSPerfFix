/* Offline test of the coin roll plan (src/save_plan.inc) on a copy of a save:
   test_roll_plan.exe <save> <out plan file>   writes the plan (or nothing) and prints its rows and the time.
   Compare the plan with one from an older plan_rolls.py --uniform-binary (the same format) or another build.
   Build and run: test.cmd */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include "../src/save_plan.inc"

int wmain(int argc, wchar_t **argv)
{
    LARGE_INTEGER f, a, b;
    size_t size = 0;
    char *plan;
    uint32_t rows = 0;
    FILE *out;
    if (argc != 3) {
        fwprintf(stderr, L"usage: test_roll_plan <save> <out plan>\n");
        return 2;
    }
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&a);
    plan = build_plan(argv[1], &size);
    QueryPerformanceCounter(&b);
    if (!plan) {
        wprintf(L"no plan (%.3f s)\n", (double)(b.QuadPart - a.QuadPart) / f.QuadPart);
        return 1;
    }
    memcpy(&rows, plan + 5, 4);
    if (_wfopen_s(&out, argv[2], L"wb") || !out) return 3;
    fwrite(plan, 1, size, out);
    fclose(out);
    wprintf(L"%u rows, %zu bytes (%.3f s)\n", rows, size, (double)(b.QuadPart - a.QuadPart) / f.QuadPart);
    free(plan);
    return 0;
}
