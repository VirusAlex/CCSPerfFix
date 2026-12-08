/* Offline check of ue4ss_lua.inc against a UE4SS.dll (after a UE4SS update):
   test_ue4ss_lua.exe <path of UE4SS.dll>
   The DLL is mapped without running its code (DONT_RESOLVE_DLL_REFERENCES); the wrappers are found and checked as in
   the game, and the Lua functions found are printed as offsets in the image. Build and run: test.cmd */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "../src/ue4ss_lua.inc"

int wmain(int argc, wchar_t **argv)
{
    HMODULE m;
    const unsigned char *base;
    if (argc != 2) {
        fwprintf(stderr, L"usage: test_ue4ss_lua <UE4SS.dll>\n");
        return 2;
    }
    m = LoadLibraryExW(argv[1], NULL, DONT_RESOLVE_DLL_REFERENCES);
    if (!m) {
        wprintf(L"cannot map %ls (error %lu)\n", argv[1], GetLastError());
        return 2;
    }
    base = (const unsigned char *)m;
    if (!ue4ss_lua_bind()) {
        wprintf(L"UE4SS LUA BRIDGE NOT FOUND: isinteger %p tointegerx %p pushboolean %p tolstring %p pushlstring %p\n",
                (void *)ue4ss_lua.isinteger, (void *)ue4ss_lua.tointegerx, (void *)ue4ss_lua.pushboolean,
                (void *)ue4ss_lua.tolstring, (void *)ue4ss_lua.pushlstring);
        return 1;
    }
    wprintf(L"UE4SS lua bridge found: isinteger +0x%llx tointegerx +0x%llx pushboolean +0x%llx tolstring +0x%llx "
            L"pushlstring +0x%llx\n",
            (unsigned long long)((const unsigned char *)ue4ss_lua.isinteger - base),
            (unsigned long long)((const unsigned char *)ue4ss_lua.tointegerx - base),
            (unsigned long long)((const unsigned char *)ue4ss_lua.pushboolean - base),
            (unsigned long long)((const unsigned char *)ue4ss_lua.tolstring - base),
            (unsigned long long)((const unsigned char *)ue4ss_lua.pushlstring - base));
    return 0;
}
