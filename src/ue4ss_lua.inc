/* ue4ss_lua.inc: the Lua C API functions of the running UE4SS, for a DLL that Lua loads with package.loadlib.
 *
 * UE4SS links Lua statically and exports no lua_* function. It does export its C++ wrappers
 * (RC::LuaMadeSimple::Lua::is_integer, get_integer, set_bool, get_string, set_string), and each of them is a few
 * instructions that load the lua_State (mov rcx, [rcx]) and call or jump to one Lua function. The wrappers are found
 * by their exported names and their code is checked against the known shapes below (any address, only the call
 * targets differ between builds); the call targets are the Lua functions. Each target must lie in UE4SS's code.
 * When a shape does not match (another UE4SS build compiled them differently), ue4ss_lua_bind() fails and the
 * caller does nothing: no fixed addresses of one UE4SS build are used (1.8 and older roll_plan.dll used them and
 * stopped working when UE4SS was updated). The same file is in NewCurrency (tools/OrderAsync/ue4ss_lua.inc). */

typedef struct lua_State lua_State;
typedef int (*LuaIsInteger)(lua_State *, int);
typedef long long (*LuaToIntegerX)(lua_State *, int, int *);
typedef void (*LuaPushBoolean)(lua_State *, int);
typedef const char *(*LuaToLString)(lua_State *, int, size_t *);
typedef const char *(*LuaPushLString)(lua_State *, const char *, size_t);

static struct {
    LuaIsInteger isinteger;
    LuaToIntegerX tointegerx;
    LuaPushBoolean pushboolean;
    LuaToLString tolstring;
    LuaPushLString pushlstring;
    int state;                          /* 0 not tried, 1 bound, -1 failed */
} ue4ss_lua;

/* code: the known shape, '?' bytes of the rel32 of the call/jmp at `branch`; returns the branch target or NULL */
static const unsigned char *ue4ss_wrapper(HMODULE module, const char *name, const char *shape, size_t branch)
{
    const unsigned char *code = (const unsigned char *)GetProcAddress(module, name), *target;
    const IMAGE_NT_HEADERS64 *nt;
    const IMAGE_SECTION_HEADER *sec;
    const unsigned char *base = (const unsigned char *)module;
    size_t n = strlen(shape) / 3 + 1, i;   /* "48 8b 09 ..." */
    int32_t rel;
    WORD k;
    if (!code) return NULL;
    for (i = 0; i < n; i++) {
        const char *h = shape + i * 3;
        unsigned v;
        if (h[0] == '?') continue;
        if (sscanf_s(h, "%2x", &v) != 1 || code[i] != (unsigned char)v) return NULL;
    }
    if (code[branch] != 0xE8 && code[branch] != 0xE9) return NULL;
    memcpy(&rel, code + branch + 1, 4);
    target = code + branch + 5 + rel;
    /* the target in an executable section of UE4SS.dll */
    nt = (const IMAGE_NT_HEADERS64 *)(base + ((const IMAGE_DOS_HEADER *)base)->e_lfanew);
    sec = IMAGE_FIRST_SECTION(nt);
    for (k = 0; k < nt->FileHeader.NumberOfSections; k++, sec++)
        if ((sec->Characteristics & IMAGE_SCN_MEM_EXECUTE) && target >= base + sec->VirtualAddress &&
            target < base + sec->VirtualAddress + sec->Misc.VirtualSize)
            return target;
    return NULL;
}

static int ue4ss_lua_bind(void)
{
    HMODULE module;
    if (ue4ss_lua.state) return ue4ss_lua.state > 0;
    ue4ss_lua.state = -1;
    module = GetModuleHandleW(L"UE4SS.dll");
    if (!module) return 0;
    /* is_integer: sub rsp,28h; mov rcx,[rcx]; call lua_isinteger; test eax,eax; setne al */
    ue4ss_lua.isinteger = (LuaIsInteger)ue4ss_wrapper(module, "?is_integer@Lua@LuaMadeSimple@RC@@QEBA_NH@Z",
        "48 83 ec 28 48 8b 09 e8 ?? ?? ?? ?? 85 c0 0f 95 c0", 7);
    /* get_integer: saves, mov rsi,rcx; xor r8d,r8d; mov rcx,[rcx]; mov edi,edx; call lua_tointegerx (then removes) */
    ue4ss_lua.tointegerx = (LuaToIntegerX)ue4ss_wrapper(module, "?get_integer@Lua@LuaMadeSimple@RC@@QEBA_JH@Z",
        "48 89 5c 24 08 48 89 74 24 10 57 48 83 ec 20 48 8b f1 45 33 c0 48 8b 09 8b fa e8 ?? ?? ?? ??", 26);
    /* set_bool: mov rcx,[rcx]; movzx edx,dl; jmp lua_pushboolean */
    ue4ss_lua.pushboolean = (LuaPushBoolean)ue4ss_wrapper(module, "?set_bool@Lua@LuaMadeSimple@RC@@QEBAX_N@Z",
        "48 8b 09 0f b6 d2 e9 ?? ?? ?? ??", 6);
    /* get_string: saves, mov ebx,r8d; mov rsi,rdx; mov rdi,rcx; mov edx,ebx; mov rcx,[rcx]; xor r8d,r8d;
       call lua_tolstring */
    ue4ss_lua.tolstring = (LuaToLString)ue4ss_wrapper(module,
        "?get_string@Lua@LuaMadeSimple@RC@@QEBA?AV?$basic_string_view@DU?$char_traits@D@std@@@std@@H@Z",
        "48 89 5c 24 08 48 89 74 24 10 57 48 83 ec 20 41 8b d8 48 8b f2 48 8b f9 8b d3 48 8b 09 45 33 c0 "
        "e8 ?? ?? ?? ??", 32);
    /* set_string: mov rcx,[rcx]; jmp lua_pushlstring */
    ue4ss_lua.pushlstring = (LuaPushLString)ue4ss_wrapper(module, "?set_string@Lua@LuaMadeSimple@RC@@QEBAXPEBD_K@Z",
        "48 8b 09 e9 ?? ?? ?? ??", 3);
    if (!ue4ss_lua.isinteger || !ue4ss_lua.tointegerx || !ue4ss_lua.pushboolean || !ue4ss_lua.tolstring ||
        !ue4ss_lua.pushlstring)
        return 0;
    ue4ss_lua.state = 1;
    return 1;
}
