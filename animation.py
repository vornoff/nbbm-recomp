"""Follow object animation commands in the fixed program image."""
import re
from capstone import CS_OP_MEM
from dataclasses import dataclass
from struct import unpack_from

SETUP = re.compile(rb"\xbe(..)\xbf(..)\x9a\x9f\x39\x00\x00", re.S)
SIZES = (2, 4, 3, 3, 4, 4, 5, 7, 5, 5, 5, 5, 1)


@dataclass(frozen=True)
class Command:
    kind: int
    size: int
    callback: tuple | None


def roots(data, code):
    for match in SETUP.finditer(data[:0x80000]):
        p = match.start()
        seg = p >> 16 << 12
        if any((seg, (p+delta) & 65535) not in code for delta in (0, 3, 6)):
            continue
        ip, cs = unpack_from("<HxH", data, p+1)
        if cs or ip:
            yield cs, ip


    # The object selector uses six-byte rows with an animation in word 1.
    # The second set contains eight rows before the collision data begins.
    for start, count in ((0x2383e, 24), (0x238ce, 8)):
        for p in range(start, start+count*6, 6):
            yield 0x2000, unpack_from("<H", data, p+2)[0]
    for p in range(0x43f14, 0x43f6e, 2):
        yield 0x4000, unpack_from("<H", data, p)[0]
    yield from table_roots(data, code)
    yield from field_roots(data, code)
    yield from part_roots(data, code)


LOAD = re.compile(r"si, word ptr cs:\[(?:bx \+ )?si(?: ([+-]) (0x[0-9a-f]+))?\]$")
PAIR = re.compile(r"(si|di), word ptr cs:\[(?:si|di) ([+-]) (0x[0-9a-f]+)\]$")
LEA = re.compile(r"si, \[si ([+-]) (0x[0-9a-f]+)\]$")


def table_sites(code):
    """Yield (segment, base, stride, far) for CS tables feeding 0000:399f.

    Callers load SI from a near table (DI = CS) or, after LEA and XCHG,
    SI:DI from four-byte rows holding offset and segment."""
    items = sorted(code.items())
    for n, (site, ins) in enumerate(items):
        if getattr(ins, "mnemonic", "") != "lcall" or ins.op_str != "0, 0x399f":
            continue
        window = [x for _, x in items[max(0, n-8):n]]
        text = [(getattr(x, "mnemonic", ""), getattr(x, "op_str", "")) for x in window]
        stride = 2
        for m, o in text:
            if m == "shl" and o in ("si, 1", "si, 2"):
                stride = 1 << int(o[-1])
        base = None
        far = ("xchg", "di, si") in text
        for m, o in text:
            lea = LEA.match(o) if m == "lea" else None
            if lea:
                base = int(lea[2], 16) * (1 if lea[1] == "+" else -1) & 65535
            load = LOAD.match(o) if m == "mov" else None
            if load and load[2] and "bx" not in o:
                base = int(load[2], 16) * (1 if load[1] == "+" else -1) & 65535
        pair = {}
        for m, o in text:
            hit = PAIR.match(o) if m == "mov" else None
            if hit:
                pair[hit[1]] = int(hit[3], 16) * (1 if hit[2] == "+" else -1) & 65535
        if len(pair) == 2 and (pair["di"] - pair["si"]) & 65535 == 2:
            yield site[0], pair["si"], 4, True
        elif base is not None and (far or ("mov", "di, cs") in text):
            yield site[0], base, stride if not far else 4, far


# Object field operand offsets. The interpreter traps on fields >= 0xc0.
FIELDS = {5: 2, 6: 3, 7: 5, 9: 3, 10: 3, 11: 3}


def fields_valid(data, commands):
    return all(unpack_from("<H", data, cs*16+ip+FIELDS[c.kind])[0] < 0xc0
               for (cs, ip), c in commands.items() if c.kind in FIELDS)


# Setup calls whose table base is an object field: 2000:b742, 3000:632e,
# 3000:997a and 4000:2050 index [0xa2], 4000:edbc indexes [0xb6]. 3000:4ce6,
# 3000:4d11 and 3000:d594 take the stream itself from [0x90] or [0x92].
FIELD_TABLES = ((0x2000, 0xa2), (0x3000, 0xa2), (0x4000, 0xa2), (0x4000, 0xb6))
FIELD_STREAMS = ((0x3000, 0x90), (0x3000, 0x92))


def field_stores(code, segment, field):
    pattern = re.compile(rf"word ptr \[{field:#x}\], (0x[0-9a-f]+)$")
    for (cs, _), ins in code.items():
        hit = pattern.match(getattr(ins, "op_str", "")) if cs == segment else None
        if hit and ins.mnemonic == "mov":
            yield int(hit[1], 16)


def plausible(data, commands):
    return fields_valid(data, commands) and not any(
        c.callback and (c.callback[0] % 0x1000 or c.callback[0] >= 0x8000
                        or c.callback[1] < 0x400) for c in commands.values())


def field_roots(data, code):
    """Every immediate stored to such a field, read as a table base or a
    stream. The fields are reused by other object types, so this
    over-approximates; rows stop at the first implausible stream."""
    for segment, field in FIELD_TABLES:
        for base in set(field_stores(code, segment, field)):
            for row in range(64):
                ip = unpack_from("<H", data, segment*16 + (base + 2*row & 65535))[0]
                if ip == 0xffff:
                    continue
                try:
                    if not plausible(data, walk(data, [(segment, ip)])):
                        break
                except ValueError:
                    break
                yield segment, ip
    for segment, field in FIELD_STREAMS:
        for ip in set(field_stores(code, segment, field)):
            try:
                if plausible(data, walk(data, [(segment, ip)])):
                    yield segment, ip
            except ValueError:
                pass


# Multi-part objects: (segment, descriptor field, list words, row size,
# stream offset). 4000:cac1 reads rows at descriptor list + [0x9e] (steps
# of 6); 5000:576f reads rows at [0xa8] + [0xa7] (steps of 8), where
# [0xa8] is descriptor word 0x1c or a word indexed by [0xa2].
PART_OBJECTS = ((0x4000, 0x98, 13, 6, 4), (0x5000, 0xac, 15, 8, 6))


def descriptors(data, code, segment, field):
    """Immediates stored to the field, and CS table words loaded into AX
    right before a register store to it."""
    items = sorted(code.items())
    store = re.compile(rf"word ptr \[{field:#x}\], (0x[0-9a-f]+|ax)$")
    used = bytearray(0x80000)
    for (cs, ip), ins in items:
        used[cs*16+ip:cs*16+ip+ins.size] = b"\x01" * ins.size
    for n, ((cs, _), ins) in enumerate(items):
        hit = store.match(getattr(ins, "op_str", "")) if cs == segment else None
        if not hit or ins.mnemonic != "mov":
            continue
        if hit[1] != "ax":
            yield int(hit[1], 16)
            continue
        load = LOAD.match(items[n-1][1].op_str.replace("ax,", "si,", 1))
        if items[n-1][1].mnemonic == "mov" and load and load[2]:
            base = int(load[2], 16) * (1 if load[1] == "+" else -1) & 65535
            for row in range(64):
                q = segment*16 + (base + 2*row & 65535)
                if any(used[q:q+2]):
                    break
                yield unpack_from("<H", data, q)[0]


def part_roots(data, code):
    used = bytearray(0x80000)
    for (cs, ip), ins in code.items():
        used[cs*16+ip:cs*16+ip+ins.size] = b"\x01" * ins.size
    for segment, field, count, size, offset in PART_OBJECTS:
        for desc in set(descriptors(data, code, segment, field)):
            lists = {unpack_from("<H", data, segment*16 + (desc + 2*k & 65535))[0]
                     for k in range(count)}
            if segment == 0x5000:
                lists.add(unpack_from("<H", data, segment*16 + (desc + 0x1c & 65535))[0])
            for base in lists:
                for row in range(64):
                    q = segment*16 + (base + size*row & 65535)
                    if any(used[q:q+size]):
                        break
                    ip = unpack_from("<H", data, q+offset)[0]
                    if ip == 0xffff:
                        continue
                    try:
                        if not plausible(data, walk(data, [(segment, ip)])):
                            break
                    except ValueError:
                        break
                    yield segment, ip


def table_roots(data, code):
    """Rows run until decoded code, another table base or an invalid stream.
    Over-approximation only adds animations to the translated set."""
    used = bytearray(0x80000)
    for (cs, ip), ins in code.items():
        used[cs*16+ip:cs*16+ip+ins.size] = b"\x01" * ins.size
    sites = set(table_sites(code))
    bases = {(seg, base) for seg, base, _, _ in sites}
    for seg, base, stride, far in sorted(sites):
        for row in range(128):
            offset = (base + row*stride) & 65535
            p = seg*16 + offset
            if row and (seg, offset) in bases or any(used[p:p+stride]):
                break
            ip = unpack_from("<H", data, p)[0]
            if ip == 0xffff:
                continue
            cs = unpack_from("<H", data, p+2)[0] if far else seg
            if cs % 0x1000 or cs >= 0x8000:
                break
            try:
                commands = walk(data, [(cs, ip)])
            except ValueError:
                break
            # Far calls must name an aligned bank below 0x8000 and a
            # routine above the vector table, as all immediate roots do.
            if not plausible(data, commands):
                break
            yield cs, ip


def decode(data, p):
    if not 0 <= p < len(data):
        raise ValueError(f"Outside animation data at {p:x}")
    op = data[p]
    k = op & 15
    if k >= len(SIZES):
        raise ValueError(f"Invalid animation opcode at {p:05x}")
    size = SIZES[k]
    if k == 0:
        size += (0 if op & 16 else 2) + (0 if op & 32 else 2)
    if k == 1 and p+1 < len(data) and not data[p+1] & 8:
        size += 4
    if p+size > len(data):
        raise ValueError(f"Truncated animation at {p:05x}")
    callback = None
    if k == 8:
        ip, cs = unpack_from("<HH", data, p+1)
        callback = cs, ip
    return Command(k, size, callback)


def walk(data, starts):
    pending = [(cs, ip, False) for cs, ip in starts]
    seen = set()
    commands = {}
    while pending:
        cs, ip, held = pending.pop()
        if (cs, ip, held) in seen:
            continue
        seen.add((cs, ip, held))
        p = cs*16+ip
        cmd = commands[cs, ip] = decode(data, p)
        k = cmd.kind
        if k == 12:
            continue
        if k in (3, 4):
            pending.append((cs, unpack_from("<H", data, p + k-2)[0], held))
            if k == 3:
                continue
        if k == 0:
            held = data[p+1] == 0
        if k == 1 and held and data[p+cmd.size:p+cmd.size+1] != b"\x01":
            # The last sprite of a zero-duration frame stays displayed.
            continue
        pending.append((cs, (ip+cmd.size) & 65535, held))
    return commands


def targets(data, code, commands):
    slots = set()
    for (seg, _), ins in code.items():
        if ins.mnemonic == "call" and ins.operands[0].type == CS_OP_MEM:
            mem = ins.operands[0].mem
            if not mem.base and not mem.index and not mem.segment:
                slots.add((seg, mem.disp))
    for (cs, ip), cmd in commands.items():
        if cmd.callback:
            yield cmd.callback
        if cmd.kind == 6:
            value, field = unpack_from("<HH", data, cs*16+ip+1)
            # Field 0 holds the task callback offset in the current segment.
            if ((cs, field) in slots or field == 0) and value not in (0, 0xffff):
                yield cs, value


if __name__ == "__main__":
    import translate
    data = (translate.OUT/"rom").read_bytes()
    code = translate.discover(data, use_entries=False)
    starts = set(roots(data, code))
    commands = walk(data, starts)
    for (cs, ip), cmd in sorted(commands.items()):
        print(f"{cs:x} {ip:x} {cmd.kind} {cmd.size}")
