"""Packs the mod for players: dist/CCSPerfFix-<version>.zip with the folder CCSPerfFix to drop into ue4ss/Mods.
Inside: the dll, the Lua scripts, enabled.txt, README.md and the source (source/, ignored by UE4SS).
Usage: python -I package.py   (after build.cmd)
"""
import os
import re
import zipfile

HERE = os.path.dirname(os.path.abspath(__file__))
MOD = os.path.join(HERE, 'mod', 'CCSPerfFix')
version = re.search(r'#define VERSION "([^"]+)"', open(os.path.join(HERE, 'src', 'ccs_perf.c'), encoding='utf-8').read()).group(1)
files = [
    (os.path.join(MOD, 'ccs_perf.dll'), 'CCSPerfFix/ccs_perf.dll'),
    (os.path.join(MOD, 'enabled.txt'), 'CCSPerfFix/enabled.txt'),
    (os.path.join(MOD, 'Scripts', 'main.lua'), 'CCSPerfFix/Scripts/main.lua'),
    (os.path.join(MOD, 'Scripts', 'config.lua'), 'CCSPerfFix/Scripts/config.lua'),
    (os.path.join(MOD, 'Scripts', 'world_restore.lua'), 'CCSPerfFix/Scripts/world_restore.lua'),
    (os.path.join(MOD, 'Scripts', 'roll_plan.lua'), 'CCSPerfFix/Scripts/roll_plan.lua'),
    (os.path.join(MOD, 'Scripts', 'pack_appearance.lua'), 'CCSPerfFix/Scripts/pack_appearance.lua'),
    (os.path.join(MOD, 'Scripts', 'pallet_render.lua'), 'CCSPerfFix/Scripts/pallet_render.lua'),
    (os.path.join(MOD, 'Scripts', 'uv_lighting.lua'), 'CCSPerfFix/Scripts/uv_lighting.lua'),
    (os.path.join(MOD, 'Scripts', 'wet_fx.lua'), 'CCSPerfFix/Scripts/wet_fx.lua'),
    (os.path.join(MOD, 'Scripts', 'census.lua'), 'CCSPerfFix/Scripts/census.lua'),
    (os.path.join(MOD, 'Scripts', 'pack_instancing.lua'), 'CCSPerfFix/Scripts/pack_instancing.lua'),
    (os.path.join(MOD, 'Scripts', 'game_build.lua'), 'CCSPerfFix/Scripts/game_build.lua'),
    (os.path.join(MOD, 'Scripts', 'known_builds.lua'), 'CCSPerfFix/Scripts/known_builds.lua'),
    (os.path.join(MOD, 'RestorePlan', 'roll_plan.dll'), 'CCSPerfFix/RestorePlan/roll_plan.dll'),
    (os.path.join(HERE, 'README.md'), 'CCSPerfFix/README.md'),
    (os.path.join(HERE, 'src', 'ccs_perf.c'), 'CCSPerfFix/source/ccs_perf.c'),
    (os.path.join(HERE, 'src', 'save_scan.inc'), 'CCSPerfFix/source/save_scan.inc'),
    (os.path.join(HERE, 'src', 'roll_plan.c'), 'CCSPerfFix/source/roll_plan.c'),
    (os.path.join(HERE, 'build.cmd'), 'CCSPerfFix/source/build.cmd'),
]
os.makedirs(os.path.join(HERE, 'dist'), exist_ok=True)
out = os.path.join(HERE, 'dist', f'CCSPerfFix-{version}.zip')
if os.path.exists(out):
    raise SystemExit(f'{out} exists already; raise VERSION in src/ccs_perf.c or move the old zip away')
with zipfile.ZipFile(out, 'w', zipfile.ZIP_DEFLATED) as z:
    for src, arc in files:
        z.write(src, arc)
print('wrote', out)
