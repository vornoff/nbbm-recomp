"""Inspect V35 secure-mode code with an external MAME irem_cpu.cpp.

Only the opcode fetches (including prefixes) use the substitution table.
The source is parsed as text, never executed. No key or program is bundled.
"""

import argparse
from dataclasses import dataclass
from pathlib import Path
import re
import struct
import zipfile

from capstone import Cs, CS_ARCH_X86, CS_MODE_16, CS_OP_IMM


@dataclass(frozen=True)
class FinishInterrupt:
    address: int
    size: int = 2
    mnemonic: str = "fint"
    op_str: str = ""
    operands: tuple = ()


def load_table(path):
    source = Path(path).read_text(encoding="utf-8")
    source = re.sub(r"/\*.*?\*/|//[^\n]*", "", source, flags=re.S)
    match = re.search(r"\bleagueman_decryption_table\s*\[256\]\s*=\s*\{([^}]*)\}", source)
    if not match:
        raise ValueError("Missing leagueman table in irem_cpu.cpp")
    fields = [v.strip() for v in match[1].strip().rstrip(",").split(",")]
    if len(fields) != 256 or any(not re.fullmatch(r"xxxx|0x[\da-fA-F]{2}", v) for v in fields):
        raise ValueError("Invalid opcode table")
    return tuple(None if v == "xxxx" else int(v, 16) for v in fields)


# Reviewed substitutions for single opcode fetches missing from the external
# table: physical offset -> (encrypted byte, opcode). 0x1320 (0040:0f20) is a
# one-byte instruction skipped when mode bit 4 is clear. The following code
# stores DX as the start pitch and steps toward AX, so only XCHG AX,DX gives
# the alternate command form a distinct effect among the unused opcodes.
# This is inferred from the program, not measured on a board.
SITE_OPCODES = {0x1320: (0x90, 0x92)}


def decode(md, rom, physical, ip, table):
    """Decode one instruction from a raw interleaved V35 image."""
    if 0xffff0 <= physical <= 0xfffff:
        physical -= 0xe0000
    if not 0 <= physical < len(rom):
        raise ValueError("Outside sound ROM")
    buf = bytearray(rom[physical:physical + min(15, 0x10000 - (ip & 0xffff))])
    for n, value in enumerate(buf):
        opcode = table[value]
        if opcode is None and SITE_OPCODES.get(physical + n, (None,))[0] == value:
            opcode = SITE_OPCODES[physical + n][1]
        if opcode is None:
            raise ValueError("Unknown opcode substitution")
        # The V35 extension selector is fetched as data.
        if n == 0 and opcode == 0x0f and buf[1:2] == bytes([0x92]):
            return FinishInterrupt(ip)
        if opcode in (0x0f, 0x64, 0x65, 0x66, 0x67):
            raise ValueError("Unsupported NEC opcode")
        buf[n] = opcode
        if opcode not in (0x26, 0x2e, 0x36, 0x3e, 0xf0, 0xf2, 0xf3):
            break
    ins = next(md.disasm(bytes(buf), ip, 1), None)
    if ins is None:
        raise ValueError("Invalid or truncated instruction")
    return ins


def dispatch_tables(rom, code):
    """Infer table targets only for a bounded AL index and a known dispatch idiom."""
    dispatch = (
        ("push", "bx"), ("mov", "bl, al"), ("shl", "bl, 1"),
        ("xor", "bh, bh"), ("add", "bx, dx"), ("mov", "dx, word ptr cs:[bx]"),
        ("pop", "bx"), ("jmp", "dx"),
    )
    for (cs, ip), ins in code.items():
        if ins.mnemonic != "and" or not ins.op_str.startswith("al, "):
            continue
        if ins.operands[1].type != CS_OP_IMM:
            continue
        count = ins.operands[1].imm + 1
        if not 1 <= count <= 128:
            continue
        base = code.get((cs, ip + ins.size))
        if not base or base.mnemonic != "mov" or not base.op_str.startswith("dx, "):
            continue
        if base.operands[1].type != CS_OP_IMM:
            continue
        call = code.get((cs, base.address + base.size))
        if not call or call.mnemonic not in ("call", "jmp") or call.operands[0].type != CS_OP_IMM:
            continue
        pc = call.operands[0].imm & 0xffff
        for expected in dispatch:
            op = code.get((cs, pc))
            if not op or (op.mnemonic, op.op_str) != expected:
                break
            pc += op.size
        else:
            start = cs * 16 + base.operands[1].imm
            if start + count * 2 <= len(rom):
                yield (cs, call.address), (cs, call.operands[0].imm & 0xffff), (cs, pc-op.size), base.operands[1].imm, count


def dispatch_targets(rom, code):
    for _, (cs, _), _, base, count in dispatch_tables(rom, code):
        for target in struct.unpack_from(f"<{count}H", rom, cs*16+base):
            yield cs, target


def check_dispatchers(rom, code, stops):
    """Check all discovered callers and table destinations for the shared jump."""
    import recovery
    tables = list(dispatch_tables(rom, code))
    incoming = {}
    for site, ins in code.items():
        for dest in recovery.direct_edges(ins, site[0]):
            incoming.setdefault(dest, set()).add(site)
    targets = set(dispatch_targets(rom, code))
    vectors = {(cs, ip) for ip, cs in struct.iter_unpack("<HH", rom[:1024])}
    for entry, jump in {(start, end) for _, start, end, _, _ in tables}:
        if any(reason == "Indirect transfer" and site != jump for site, reason in stops.items()):
            continue
        callers = {site for site, start, end, _, _ in tables if start == entry and end == jump}
        body = {(entry[0], ip) for ip in range(entry[1], jump[1]+1)}
        if any((dest != entry or site not in callers)
               for site, ins in code.items() if site not in body
               for dest in recovery.direct_edges(ins, site[0]) if dest in body):
            continue
        # No known edge may bypass the mask or replace the table base.
        protected = set(body)
        for caller in callers:
            protected.add(caller)
            protected.update(incoming.get(caller, ()))
        if any(len(incoming.get(site, ())) != 1 for site in protected - {entry} if site in code):
            continue
        if targets <= code.keys() and not protected.intersection(targets | vectors):
            stops.pop(jump, None)


def discover(rom, table):
    """Follow direct edges from reset and the interrupt vector table."""
    md = Cs(CS_ARCH_X86, CS_MODE_16)
    md.detail = True
    pending = {(cs, ip) for ip, cs in struct.iter_unpack("<HH", rom[:1024])}
    pending.add((0xffff, 0))
    code, stops = {}, {}
    while True:
        if not pending:
            pending = set(dispatch_targets(rom, code)) - code.keys() - stops.keys()
            if not pending:
                break
        loc = cs, ip = pending.pop()
        if loc in code or loc in stops:
            continue
        try:
            ins = decode(md, rom, (cs * 16 + ip) & 0xfffff, ip, table)
        except ValueError as exc:
            stops[loc] = str(exc)
            continue
        code[loc] = ins
        m = ins.mnemonic
        if m.startswith(("j", "loop")) or m in ("call", "lcall", "ljmp"):
            args = ins.operands
            if all(a.type == CS_OP_IMM for a in args):
                segment = args[0].imm if len(args) == 2 else cs
                pending.add((segment & 0xffff, args[-1].imm & 0xffff))
            else:
                stops[loc] = "Indirect transfer"
        if m not in ("jmp", "ljmp", "ret", "retf", "iret", "hlt"):
            pending.add((cs, (ip + ins.size) & 0xffff))
    check_dispatchers(rom, code, stops)
    return code, stops


def playback_extensions(rom, table, code, stops):
    """Apply the reference driver's unknown-byte NOP only at reviewed fetches."""
    if not stops:
        return {}
    allowed = {(0x40, 0x80): 0xea}
    for site, reason in stops.items():
        cs, ip = site
        if (site not in allowed or reason != "Unknown opcode substitution"
                or rom[cs*16+ip] != allowed[site] or table[allowed[site]] is not None):
            raise ValueError(f"Unreviewed sound stop at {cs:04x}:{ip:04x}")
    # Restrict the added code to the two one-byte placeholders and the
    # independently decoded interrupt return. Keep the strict graph intact.
    md = Cs(CS_ARCH_X86, CS_MODE_16)
    md.detail = True
    extra = {}
    for cs, ip in stops:
        extra[cs, ip] = next(md.disasm(bytes([0x90]), ip, 1))
        if (cs, ip+1) not in code:
            tail = decode(md, rom, cs*16+ip+1, ip+1, table)
            if ip != 0x80 or tail.mnemonic != "iret" or tail.size != 1:
                raise ValueError("Unexpected sound placeholder continuation")
            extra[cs, ip+1] = tail
    return extra


def load_sound(path):
    rom = bytearray(0x20000)
    with zipfile.ZipFile(path) as archive:
        for index, crc in enumerate((0xb26d54fc, 0xb7fae3e6)):
            files = [f for f in archive.infolist() if f.CRC == crc and f.file_size == 65536]
            if len(files) != 1:
                raise ValueError("Missing or ambiguous sound ROM")
            rom[index::2] = archive.read(files[0])
    return bytes(rom)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("archive")
    parser.add_argument("irem_cpu_cpp")
    args = parser.parse_args()
    code, stops = discover(load_sound(args.archive), load_table(args.irem_cpu_cpp))
    print(f"{len(code)} decoded instructions, {len(stops)} unresolved sites")
    for (cs, ip), reason in sorted(stops.items()):
        print(f"{cs:04x}:{ip:04x} {reason}")
