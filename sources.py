"""Enumerate data-driven code pointers of the World revision.

Each function covers one consumer whose destinations come from ROM data
rather than an immediate operand. The byte checks pin the code shape that
the enumeration relies on, so a different revision fails loudly.
"""
from struct import unpack_from

import cutscene
import layers
from scene import pointer


def expect(data, offset, text, what):
    if data[offset:offset+len(text)//2] != bytes.fromhex(text):
        raise ValueError(f"Unexpected {what} at {offset:05x}")


def task_rows(data):
    """Initial tasks: 22-byte rows at 0000:2500 below 0000:261e (0000:2672)."""
    expect(data, 0x2672, "bb0025", "task row base")
    expect(data, 0x26dd, "81fb1e26", "task row limit")
    return {pointer(data, row+2) for row in range(0x2500, 0x261e, 0x16)}


def player_rows(data):
    """0000:457f: three bases at 0000:4570 (index below 3), ten-byte rows
    selected by AL below 4."""
    expect(data, 0x457f, "3c04", "player row bound")
    expect(data, 0x4597, "83fe03", "player base bound")
    found = set()
    for base in unpack_from("<3H", data, 0x4570):
        found.update(pointer(data, base + index*10) for index in range(4))
    return found


def random_rows(data):
    """Far pointer rows indexed by DX, the high word of random*4 from
    0000:42c0, at 2000:3c1b and 6000:05f0."""
    found = set()
    for call, table in ((0x24008, 0x23c1b), (0x60610, 0x605f0)):
        expect(data, call, "b904009ac0420000", "random row index")
        found.update(pointer(data, table + 4*index) for index in range(4))
    return found


def link_rows(data):
    """3000:cd31 and 3000:cd58: rows indexed by object field 0x56. Entry 0
    is skipped and 0xffff marks an empty row. Both tables end where the
    first handler begins at 3000:cd31."""
    expect(data, 0x3cd41, "c1e60281c601cd", "link row base")
    expect(data, 0x3cd88, "c1e60281c6d1cc", "link row base")
    found = set()
    for table in (0x3ccd1, 0x3cd01):
        for row in range(table+4, table+48, 4):
            if unpack_from("<H", data, row)[0] != 0xffff:
                found.add(pointer(data, row))
    return found


def saved_states(data):
    """3000:d7a5 and 3000:d808 read SS:262b. Only immediate pairs store it."""
    found = set()
    for p in (0x3d767, 0x3d778, 0x3d789, 0x3d7c8, 0x3d7d9, 0x3d7ea):
        expect(data, p, "36c7062b26", "saved state")
        expect(data, p+7, "36c7062d26", "saved state")
        found.add((unpack_from("<H", data, p+12)[0], unpack_from("<H", data, p+5)[0]))
    return found


def script_streams(data, code):
    """The command interpreter at 0000:37bb. Command 7 calls a far pointer.
    Streams start from immediate stores to fields 0x3e and 0x40."""
    expect(data, 0x37d0, "2effa7d537", "script dispatch")
    if unpack_from("<9H", data, 0x37d5) != (0x3846, 0x385a, 0x38ae, 0x38fb,
                                             0x37f4, 0x382b, 0x3811, 0x37fe, 0x37e7):
        raise ValueError("Unexpected script handlers")
    sizes = {0: 2, 1: 4, 2: 6, 3: 4, 5: 6, 6: 4, 7: 6}
    starts = []
    for p in range(0, 0x80000-12):
        # MOV [3E],imm16 / MOV [40],imm16
        if (data[p:p+4] == b"\xc7\x06\x3e\x00" and data[p+6:p+10] == b"\xc7\x06\x40\x00"
                and (p >> 16 << 12, p & 0xffff) in code):
            starts.append((unpack_from("<H", data, p+10)[0], unpack_from("<H", data, p+4)[0]))
    found, seen = set(), set()
    while starts:
        cs, ip = starts.pop()
        if (cs, ip) in seen:
            continue
        seen.add((cs, ip))
        while True:
            p = cs*16 + ip
            kind = data[p]
            if kind == 8:
                break
            if kind == 4:
                starts.append((cs, unpack_from("<H", data, p+2)[0]))
                break
            if kind not in sizes:
                raise ValueError(f"Unknown script command {kind} at {p:05x}")
            if kind == 7:
                found.add(pointer(data, p+2))
            ip += sizes[kind]
    return found


def near_rows(data):
    """CS tables copied into callback fields, each indexed below four:
    2000:cc54 ([0x94], and ax,3), 4000:9208 ([0xa8], clamp to 3 and int3
    guard) and 3000:c63a (task callback, byte es:[0x48]; the table ends
    where code starts after four rows)."""
    expect(data, 0x2cc4a, "250300a390008bd8d1e32e8b8713cca39400", "near table")
    expect(data, 0x491f4, "83fb047203bb030083fb047201cc881ea700d1e32e8b87be91a3a800",
           "near table")
    expect(data, 0x3c638, "d1e32e8b875dc43d2dc67407a30000ff2e0000", "near table")
    found = set()
    for segment, base in ((0x2000, 0xcc13), (0x4000, 0x91be), (0x3000, 0xc45d)):
        for row in range(4):
            found.add((segment, unpack_from("<H", data, segment*16 + base + 2*row)[0]))
    return found


def player_overrides(data, code):
    """6000:5ba0 and 6000:5c45 store SI:DI into idle player tasks. Every
    caller loads both registers with immediates just before."""
    expect(data, 0x65ba0, "bd8044", "player override")
    expect(data, 0x65c3f, "be445ebf0060bd8044", "player override")
    found = {(0x6000, 0x5e44)}
    for (cs, ip), ins in code.items():
        if cs != 0x6000 or getattr(ins, "mnemonic", "") != "call" or ins.op_str != "0x5ba0":
            continue
        p = 0x60000 + ip
        if data[p-6] != 0xbe or data[p-3] != 0xbf:
            raise ValueError(f"Computed player override at 6000:{ip:04x}")
        found.add((unpack_from("<H", data, p-2)[0], unpack_from("<H", data, p-5)[0]))
    return found


def inventory(data, code, partial=False):
    found = set()
    for source in (task_rows, player_rows, random_rows, link_rows,
                   saved_states, cutscene.inventory):
        found |= source(data)
    found |= script_streams(data, code)
    found |= player_overrides(data, code)
    found |= near_rows(data)
    found |= layers.inventory(data, code, partial)
    return found


if __name__ == "__main__":
    from pathlib import Path
    import translate
    rom = Path("build/rom").read_bytes()
    graph = translate.discover(rom)
    for name in ("task_rows", "player_rows", "random_rows", "link_rows",
                 "saved_states", "script_streams", "player_overrides", "near_rows"):
        source = globals()[name]
        targets = (source(rom, graph) if name in ("script_streams", "player_overrides")
                   else source(rom))
        print(name, len(targets), sorted(f"{c:04x}:{i:04x}" for c, i in targets - graph.keys()))
    targets = layers.inventory(rom, graph)
    print("layers", len(targets), sorted(f"{c:04x}:{i:04x}" for c, i in targets - graph.keys()))
