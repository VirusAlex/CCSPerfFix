/* roll_plan.dll: plans of uniform coin rolls for the save being loaded (parallelRollRestore, Scripts/roll_plan.lua).
 *   start_roll_plan(save path)       a worker thread of this DLL reads the save (save_plan.inc); true if started
 *   take_roll_plan()                 the plan when it is ready (a binary string), else nil
 *   match_roll_members(address, ids) whether the GUID array at address holds exactly these member GUIDs
 * Lua loads the functions with package.loadlib; they reach the Lua C API through UE4SS (ue4ss_lua.inc). Without it
 * they return nothing and roll_plan.lua leaves the rolls to the game. The worker has no engine access. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <process.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#include "ue4ss_lua.inc"

static int readable(const void *address, size_t size)
{
    MEMORY_BASIC_INFORMATION info;
    if (!VirtualQuery(address, &info, sizeof(info)) || info.State != MEM_COMMIT ||
        (info.Protect & (PAGE_NOACCESS | PAGE_GUARD)))
        return 0;
    return size <= info.RegionSize - ((uintptr_t)address - (uintptr_t)info.BaseAddress);
}

/* (address of a TArray<FGuid>'s data, the expected GUIDs as a string of 16-byte records) -> true / false */
__declspec(dllexport) int match_roll_members(lua_State *L)
{
    const void *array;
    const char *members;
    size_t size = 0;
    if (!ue4ss_lua_bind() || !ue4ss_lua.isinteger(L, 1)) return 0;
    array = (const void *)(uintptr_t)ue4ss_lua.tointegerx(L, 1, NULL);
    members = ue4ss_lua.tolstring(L, 2, &size);
    if (!array || !members || size < 48 || size > 16384 || size % 16 || !readable(array, size))
        return 0;
    ue4ss_lua.pushboolean(L, memcmp(array, members, size) == 0);
    return 1;
}

/* Read-only save preparation on a worker thread of this DLL (save_plan.inc): the plan is a bounded binary
   string. Lua receives a copy on demand. */
#define PATH_CAPACITY 1024
static SRWLOCK result_lock = SRWLOCK_INIT;
static char *result;
static size_t result_size;
static volatile LONG active_job;
static volatile LONG generation;

struct Request
{
    LONG generation;
    wchar_t save[PATH_CAPACITY];
};

#include "save_plan.inc"

static unsigned __stdcall prepare(void *context)
{
    struct Request *job = context;
    size_t size = 0;
    char *bytes;
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    bytes = build_plan(job->save, &size);
    AcquireSRWLockExclusive(&result_lock);
    if (job->generation == InterlockedCompareExchange(&generation, 0, 0)) {
        result = bytes;
        result_size = size;
        bytes = NULL;
    }
    ReleaseSRWLockExclusive(&result_lock);
    free(bytes);
    free(job);
    InterlockedExchange(&active_job, 0);
    return 0;
}

/* (save path, UTF-8) -> true when a worker started; an older plan not taken yet is dropped */
__declspec(dllexport) int start_roll_plan(lua_State *L)
{
    LONG id;
    size_t path_size = 0;
    const char *path;
    int started = 0;
    struct Request *job = NULL;
    HMODULE this_module = NULL;
    uintptr_t thread;
    if (!ue4ss_lua_bind()) return 0;
    id = InterlockedIncrement(&generation);
    AcquireSRWLockExclusive(&result_lock);
    free(result);
    result = NULL;
    result_size = 0;
    ReleaseSRWLockExclusive(&result_lock);

    path = ue4ss_lua.tolstring(L, 1, &path_size);
    if (!path || !path_size || path_size >= PATH_CAPACITY * 3 || memchr(path, 0, path_size) ||
        InterlockedCompareExchange(&active_job, 1, 0))
        goto done;
    job = calloc(1, sizeof(*job));
    if (!job) goto failed;
    job->generation = id;
    /* the module stays loaded while its worker runs */
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, (int)path_size, job->save, PATH_CAPACITY - 1) ||
        !GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                            (LPCWSTR)start_roll_plan, &this_module))
        goto failed;
    thread = _beginthreadex(NULL, 0, prepare, job, 0, NULL);
    if (!thread) goto failed;
    CloseHandle((HANDLE)thread);
    started = 1;
    goto done;

failed:
    free(job);
    InterlockedExchange(&active_job, 0);
done:
    ue4ss_lua.pushboolean(L, started);
    return 1;
}

/* () -> the plan (once) or nil while it is not ready or there is none */
__declspec(dllexport) int take_roll_plan(lua_State *L)
{
    char *bytes;
    size_t size;
    if (!ue4ss_lua_bind()) return 0;
    AcquireSRWLockExclusive(&result_lock);
    bytes = result;
    size = result_size;
    result = NULL;
    result_size = 0;
    ReleaseSRWLockExclusive(&result_lock);
    if (!bytes) return 0;
    ue4ss_lua.pushlstring(L, bytes, size);
    free(bytes);
    return 1;
}
