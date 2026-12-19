"""Decode the World revision's background command streams.

The loader at 0000:68f4 takes the far pointer at offset 4 of each stage
descriptor (table at 0000:5d54) and hands it to the interpreter at
0000:704d. Commands are words:

  0  layer setup, 24 bytes
  1  store a pointer to the record data in the structure at word 2,
     16 bytes; for 0x258a and 0x258e this installs a per-frame hook that
     0000:6969 and 0000:6977 call through the far pointer at offset 4
  2  call the far pointer at offset 2; the callee returns the next
     record in SI or 0xffff to wait
  3  scrolled layer setup, 30 bytes
  4  call the far pointer at offset 2, 6 bytes
  5  continue at the offset in word 2
  6  end

Command 2 callees are short routines inside the streams. Their possible
continuations are the immediate SI loads other than 0xffff.
"""
from dataclasses import dataclass
from struct import unpack_from

from scene import pointer

SIZES = {0: 0x18, 1: 0x10, 3: 0x1e, 4: 6}
HOOKS = (0x258a, 0x258e)


@dataclass(frozen=True)
class Command:
    offset: int
    kind: int
    target: tuple | None = None


def check_interpreter(data):
    table = unpack_from("<7H", data, 0x7062)
    if table != (0x7070, 0x708d, 0x70a4, 0x70b7, 0x7111, 0x7124, 0x7130):
        raise ValueError("Unexpected background interpreter")
    # LES DI,SS:[2586] / MOV BX,ES:[DI] / CMP BX,7 at 0000:704d.
    if data[0x704d:0x7058] != bytes.fromhex("36c43e8625268b1d83fb07"):
        raise ValueError("Unexpected background interpreter")
    if data[0x6966:0x696c] != bytes.fromhex("8d750426ff1d"):
        raise ValueError("Unexpected background hook call")


def roots(data):
    check_interpreter(data)
    starts = set()
    for index in range(13):
        seg, off = pointer(data, 0x5d54 + index*4)
        starts.add(pointer(data, seg*16 + off + 4))
    return starts


def continuations(code, target, partial=False):
    """Follow a command 2 callee to its far returns and collect SI values.
    With partial set, an untranslated callee yields no continuation yet."""
    found, todo, seen = set(), [target], set()
    while todo:
        site = todo.pop()
        if site in seen:
            continue
        seen.add(site)
        ins = code.get(site)
        if ins is None:
            if partial:
                return set()
            raise ValueError(f"Untranslated background callee {site[0]:04x}:{site[1]:04x}")
        m = getattr(ins, "mnemonic", "")
        if m == "mov" and ins.op_str.startswith("si, 0x"):
            value = int(ins.op_str[4:], 16)
            if value != 0xffff:
                found.add((site[0], value))
        elif m == "mov" and ins.op_str.startswith("si,"):
            raise ValueError(f"Computed background continuation at {site[1]:04x}")
        if m == "retf":
            continue
        if m in ("call", "lcall", "ret", "iret", "jmp", "ljmp") and not m.startswith("j"):
            raise ValueError(f"Unsupported background callee at {site[1]:04x}")
        if m.startswith("j"):
            dest = ins.operands[0].imm & 0xffff
            todo.append((site[0], dest))
            if m == "jmp":
                continue
        todo.append((site[0], (site[1] + ins.size) & 0xffff))
    return found


def streams(data, code, partial=False):
    pending = sorted(roots(data))
    seen = set()
    while pending:
        start = pending.pop()
        if start in seen:
            continue
        seen.add(start)
        cs, ip = start
        stream = []
        while True:
            p = cs*16 + ip
            kind = unpack_from("<H", data, p)[0]
            if kind == 6:
                stream.append(Command(p, kind))
                break
            if kind == 5:
                stream.append(Command(p, kind))
                pending.append((cs, unpack_from("<H", data, p+2)[0]))
                break
            if kind == 2:
                target = pointer(data, p+2)
                stream.append(Command(p, kind, target))
                pending.extend(continuations(code, target, partial))
                break
            if kind not in SIZES:
                raise ValueError(f"Unknown background command {kind} at {p:05x}")
            target = None
            if kind == 4 or (kind == 1 and unpack_from("<H", data, p+2)[0] in HOOKS):
                target = pointer(data, p + (2 if kind == 4 else 4))
            stream.append(Command(p, kind, target))
            ip += SIZES[kind]
        yield start, stream


def inventory(data, code, partial=False):
    return {c.target for _, stream in streams(data, code, partial) for c in stream
            if c.target is not None}


if __name__ == "__main__":
    from pathlib import Path
    import translate
    rom = Path("build/rom").read_bytes()
    graph = translate.discover(rom)
    total = 0
    for (cs, ip), stream in streams(rom, graph):
        total += len(stream)
        kinds = "".join(str(c.kind) for c in stream)
        targets = sorted({f"{c.target[0]:04x}:{c.target[1]:04x}" for c in stream if c.target})
        print(f"{cs:04x}:{ip:04x} {kinds} {' '.join(targets)}")
    targets = inventory(rom, graph)
    print(total, "commands", len(targets), "targets, untranslated:",
          [f"{c:04x}:{i:04x}" for c, i in sorted(targets - graph.keys())])
