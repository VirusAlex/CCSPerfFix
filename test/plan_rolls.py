"""Build coin-roll geometry from a read-only Lucid save snapshot."""
import argparse
from collections import Counter
import json
import math
from pathlib import Path
import re
import struct
import sys
from time import perf_counter
import zlib

U32 = struct.Struct("<I")
HEADER = struct.Struct("<III")
GENERIC = b"/Script/CashCleanerSim.InteractiveObjectData_Generic\0"
COMPOSITION = b"/Script/CashCleanerSim.InteractiveObjectData_Composition\0"
COIN = b"/Game/Core/Objects/BP_MoneyCoin\0"
ROLL = b"/Game/Core/Objects/BP_MoneyCoinRoll\0"
DENOMINATION = re.compile(rb"Object\.Property\.Denomination\.(?:USD|EUR|JPY|GBP)\.[A-Za-z0-9]+\0")


class SaveLayoutError(ValueError):
    pass


def read_zlib(payload, offset, maximum):
    version, raw_length, length = HEADER.unpack_from(payload, offset)
    if version != 1 or not 0 < raw_length <= maximum or not 0 < length <= len(payload) - offset - HEADER.size:
        raise SaveLayoutError("Unsupported compressed save header")
    stream = zlib.decompressobj()
    start = offset + HEADER.size
    raw = stream.decompress(memoryview(payload)[start:start + length], raw_length + 1)
    if len(raw) != raw_length or not stream.eof or stream.unused_data or stream.unconsumed_tail:
        raise SaveLayoutError("Invalid compressed save length")
    return raw


def read_string(data, position, end):
    length = U32.unpack_from(data, position)[0]
    position += U32.size
    after = position + length
    if after > end or (length and data[after - 1] != 0):
        raise SaveLayoutError("Unsupported saved name")
    return data[position:after], after


def names_at(data, position, end, limit):
    count = U32.unpack_from(data, position)[0]
    if not 0 < count <= limit:
        raise SaveLayoutError("Invalid name table size")
    position += U32.size
    names = []
    for _ in range(count):
        name, position = read_string(data, position, end)
        names.append(name)
    return names, position


def read_bank(file):
    encoded = file.read_bytes()
    outer = read_zlib(encoded, 0, 128 * 1024**2)
    anchor = outer.find(b"SerializedSaveStateGroups\0")
    if anchor < 0:
        raise SaveLayoutError("Save state groups were absent")
    group = None
    for offset in range(anchor, min(anchor + 128, len(outer) - HEADER.size)):
        if outer[offset + HEADER.size:offset + HEADER.size + 2] not in (b"\x78\x01", b"\x78\x9c", b"\x78\xda"):
            continue
        try:
            group = read_zlib(outer, offset, 768 * 1024**2)
            break
        except (SaveLayoutError, zlib.error):
            continue
    if group is None:
        raise SaveLayoutError("No matching compressed state group")

    first_type = group.find(GENERIC)
    if first_type < 8:
        raise SaveLayoutError("Generic object type was absent")
    types_pos = first_type - 8
    types, index_pos = names_at(group, types_pos, len(group), 512)
    if types[0] != GENERIC or COMPOSITION not in types:
        raise SaveLayoutError("Unsupported object type table")
    marker = b"\x05\0\0\0None\0\0\0\0\0"
    start = max(0, types_pos - 65536)
    tag_pos = group.rfind(marker, start, types_pos)
    tags = None
    while tag_pos >= start:
        try:
            parsed, end = names_at(group, tag_pos + len(marker), types_pos, 4096)
            if end == types_pos:
                tags = parsed
                break
        except SaveLayoutError:
            pass
        tag_pos = group.rfind(marker, start, tag_pos)
    if tags is None:
        raise SaveLayoutError("No matching gameplay tag table")

    id_count = U32.unpack_from(group, index_pos)[0]
    if not 0 < id_count <= 10_000_000:
        raise SaveLayoutError("Invalid saved GUID index size")
    id_start = index_pos + 4
    state_count_pos = id_start + id_count * 20
    if state_count_pos + 4 > len(group):
        raise SaveLayoutError("Incomplete saved GUID index")
    state_count = U32.unpack_from(group, state_count_pos)[0]
    if not 0 < state_count <= 10_000_000:
        raise SaveLayoutError("Invalid state count")
    return group, tags, types.index(COMPOSITION), id_start, id_count, state_count_pos + 4, state_count


def roll_states(file):
    raw, tags, composition, id_start, id_count, position, state_count = read_bank(file)
    denominations = {
        i: name[:-1].decode("ascii") for i, name in enumerate(tags) if DENOMINATION.fullmatch(name)
    }
    coins, rolls = {}, {}
    for _ in range(state_count):
        size = U32.unpack_from(raw, position + 16)[0]
        start = position + 20
        end = start + size
        if end > len(raw) or size < 16:
            raise SaveLayoutError("Incomplete object record")
        package_length = U32.unpack_from(raw, start)[0]
        package = raw[start + 4:start + 4 + package_length]
        if package in (COIN, ROLL):
            guid = raw[position:position + 16]
            package, cursor = read_string(raw, start, end)
            name, cursor = read_string(raw, cursor, end)
            subpath, cursor = read_string(raw, cursor, end)
            expected = b"BP_MoneyCoin_C\0" if package == COIN else b"BP_MoneyCoinRoll_C\0"
            if subpath or name != expected:
                position = end
                continue
            field_count = U32.unpack_from(raw, cursor)[0]
            cursor += 4
            if field_count > 96:
                raise SaveLayoutError("Invalid money object field count")
            for _ in range(field_count):
                kind, field_size = struct.unpack_from("<II", raw, cursor)
                field = cursor + 8
                cursor = field + field_size
                if cursor > end:
                    raise SaveLayoutError("Incomplete money object field")
                if package == COIN and kind == 0 and field_size >= 12:
                    custom_length = U32.unpack_from(raw, field)[0]
                    count_pos = field + custom_length + 8
                    if count_pos + 4 > cursor:
                        continue
                    count = U32.unpack_from(raw, count_pos)[0]
                    if count_pos + 4 + count * 4 != cursor:
                        continue
                    ids = struct.unpack_from(f"<{count}I", raw, count_pos + 4)
                    matches = {denominations[index] for index in ids if index in denominations}
                    if len(matches) == 1:
                        coins[guid] = matches.pop()
                if package == ROLL and kind == composition and field_size >= 16:
                    count = U32.unpack_from(raw, field)[0]
                    if not 0 < count <= 1024 or 12 + count * 4 != field_size:
                        continue
                    refs = struct.unpack_from(f"<{count}I", raw, field + 4)
                    member_ids = []
                    for index in refs:
                        if index >= id_count:
                            break
                        at = id_start + index * 20
                        if U32.unpack_from(raw, at)[0] != index:
                            break
                        member_ids.append(raw[at + 4:at + 20])
                    else:
                        rolls[guid] = member_ids
            if cursor != end:
                raise SaveLayoutError("Money object fields did not fill the record")
        position = end
    return coins, rolls


def plan_rolls(coins, rolls, geometry=None):
    for guid, member_ids in rolls.items():
        tags = [coins.get(member) for member in member_ids]
        if None in tags:
            continue
        distinct = set(tags)
        currencies = {tag.split(".")[-2] for tag in distinct}
        material = tags[0] if len(distinct) == 1 else None
        if material is None and len(currencies) == 1:
            material = tags[0].rsplit(".", 1)[0]
        size = None
        if geometry is not None and all(tag in geometry for tag in distinct):
            coin_sizes = [geometry[tag] for tag in tags]
            if all(len(dims) == 3 and all(math.isfinite(v) and v > 0 for v in dims) for dims in coin_sizes):
                diameter = max(max(x, y) for x, y, _ in coin_sizes) * 2
                height = sum(z * 2 for _, _, z in coin_sizes)
                size = (diameter + 1, diameter + 1, height + 2)
        yield {
            "roll": guid.hex(), "coins": [member.hex() for member in member_ids],
            "denominations": tags, "material": material, "size": size,
        }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("save", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--geometry", type=Path, help="Read-only coin mesh extents keyed by denomination tag")
    parser.add_argument("--uniform-binary", action="store_true")
    args = parser.parse_args()
    start = perf_counter()
    geometry = json.loads(args.geometry.read_text(encoding="utf8")) if args.geometry else None
    coins, rolls = roll_states(args.save)
    recipes = list(plan_rolls(coins, rolls, geometry))
    if not recipes:
        raise SaveLayoutError("No complete coin roll recipes")
    if args.uniform_binary:
        uniform = [r for r in recipes if len(set(r["denominations"])) == 1]
        data = bytearray(b"CCSR1" + U32.pack(len(uniform)))
        for roll in uniform:
            tag = roll["material"].encode("ascii")
            data.extend(bytes.fromhex(roll["roll"]))
            data.extend(struct.pack("<HB", len(roll["coins"]), len(tag)))
            data.extend(tag)
            data.extend(bytes.fromhex("".join(roll["coins"])))
        if str(args.output) == "-":
            sys.stdout.buffer.write(data)
            return
        with args.output.open("xb") as output:
            output.write(data)
    else:
        with args.output.open("x", encoding="utf8") as output:
            json.dump(recipes, output, separators=(",", ":"))
            output.write("\n")
    counts = Counter("uniform" if len(set(recipe["denominations"])) == 1 else "mixed" for recipe in recipes)
    print(f"{len(coins)} coins, {len(rolls)} rolls, {len(recipes)} complete ({dict(counts)}) in {perf_counter()-start:.3f}s")


if __name__ == "__main__":
    main()
