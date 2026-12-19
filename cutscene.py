"""Decode the World and US revisions' cutscene command streams.

Addresses below refer to World. The US locations are 0xa2 bytes later.
The interpreter at 0000:a06f reads one command byte at ES:DI and jumps
through the ten-entry near table at 0000:a081. Two commands carry far code
pointers: command 6 starts a task with an immediate callback and four
parameter words, and command 8 calls a far pointer with SI at the
following parameters. Streams start at 0000:97db (immediate) and at
0000:9d14 (five-byte rows at 0000:9ab2 indexed by the stage word, ended by
0xffff). A task started with the interpreter as its callback receives a
nested stream in its parameters.
"""
from dataclasses import dataclass
from struct import pack, unpack_from

from scene import pointer

INTERPRETER = (0, 0xa06f)
TABLE = 0xa081
PREFIX = bytes.fromhex("c43e9000268a1d32ffd1e381c3")
HANDLERS = (0xa095, 0xa0bb, 0xa0ca, 0xa0d8, 0xa0f5, 0xa10e, 0xa129,
            0xa16d, 0xa17d, 0xa18e)
SIZES = (5, 2, 1, 5, 2, 3, 13, 1, 13, 1)
END = 9


@dataclass(frozen=True)
class Command:
    offset: int
    kind: int
    size: int
    target: tuple | None = None


def layout_shift(data):
    """The US launchers, interpreter and object lists moved together."""
    return 0xa2 if data[0xa111:0xa11e] == PREFIX else 0


def check_interpreter(data):
    shift = layout_shift(data)
    table = unpack_from("<10H", data, TABLE+shift)
    start = INTERPRETER[1]+shift
    dispatch = PREFIX + pack("<H", TABLE+shift) + b"\x2e\xff\x27"
    if table != tuple(ip+shift for ip in HANDLERS) or data[start:start+len(dispatch)] != dispatch:
        raise ValueError("Unexpected cutscene interpreter")


def commands(data, start):
    """Decode one stream up to its end command."""
    p = start
    while True:
        if not 0 <= p < 0x80000:
            raise ValueError(f"Cutscene stream leaves the fixed area at {p:05x}")
        kind = data[p]
        if kind >= len(SIZES):
            raise ValueError(f"Unknown cutscene command {kind} at {p:05x}")
        target = pointer(data, p+1) if kind in (6, 8) else None
        yield Command(p, kind, SIZES[kind], target)
        if kind == END:
            return
        p += SIZES[kind]


def roots(data):
    """Return physical stream starts referenced by the two launch sites."""
    check_interpreter(data)
    # MOV ES:[0x90],imm16 / MOV ES:[0x92],imm16 after the callback store.
    shift = layout_shift(data)
    first, second = 0x97db+shift, 0x9d14+shift
    row = 0x9ab2+shift
    store = bytes.fromhex("26c7060000") + pack("<H", INTERPRETER[1]+shift)
    if (data[first:first+7] != store or data[second:second+7] != store
            or data[first+14:first+19] != bytes.fromhex("26c7069000")
            or data[first+21:first+26] != bytes.fromhex("26c7069200")
            or data[second-30:second-23] != bytes.fromhex("6bdb0581c3") + pack("<H", row)):
        raise ValueError("Unexpected cutscene launch")
    starts = {unpack_from("<H", data, first+19)[0] + 16*unpack_from("<H", data, first+26)[0]}
    while unpack_from("<H", data, row)[0] != 0xffff:
        cs, ip = pointer(data, row)
        starts.add(cs*16 + ip)
        row += 5
    return starts


def streams(data):
    pending = sorted(roots(data))
    interpreter = (0, INTERPRETER[1]+layout_shift(data))
    seen = set()
    while pending:
        start = pending.pop()
        if start in seen:
            continue
        seen.add(start)
        stream = list(commands(data, start))
        yield start, stream
        for command in stream:
            if command.kind == 6 and command.target == interpreter:
                cs, ip = pointer(data, command.offset+5)
                pending.append(cs*16 + ip)


def inventory(data):
    return {c.target for _, stream in streams(data) for c in stream
            if c.target is not None}


if __name__ == "__main__":
    from pathlib import Path
    rom = Path("build/rom").read_bytes()
    for begin, stream in streams(rom):
        kinds = "".join(str(c.kind) for c in stream)
        targets = sorted({f"{c.target[0]:04x}:{c.target[1]:04x}" for c in stream if c.target})
        print(f"{begin:05x} {len(stream)} {kinds} {' '.join(targets)}")
