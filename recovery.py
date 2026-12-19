"""Find task pointers and indexed state transitions in fixed V33 program ROM."""
import re
import struct
import scene
import cutscene
import sources
import animation
from capstone import CS_OP_MEM, CS_OP_IMM

# State selectors with bounded SI results. The counts include selector zero.
# The shared damage selectors in segment 2000 index twelve-word rows.
SELECTORS = {(0x3000, 0xbed5): 4, (0x4000, 0xed3c): 12,
             (0x5000, 0x7b41): 12, (0x5000, 0x7796): 9,
             (0x5000, 0x78f6): 8, (0x5000, 0x797d): 8,
             (0x2000, 0x116): 12, (0x2000, 0x188): 12, (0x2000, 0x1cc): 12}

STORE = re.compile(rb"\xc7\x06\x00\x00(..)", re.S)
# Double SI, add the table base, read a CS word, skip the callback store
# for a sentinel. An inline table is also skipped by the other branch.
STATE = re.compile(rb"\xd1\xe6\x8d\xb4(..)\x2e\x8b\x04\x3d\xff\xff\x74(.)\xa3\x00\x00", re.S)


def word(data, p):
    return struct.unpack_from("<H", data, p)[0]


def tables(data):
    for match in STATE.finditer(data):
        p = match.start()
        segment = (p >> 16) << 12
        base = word(data, p+4)
        skip = data[p+13]
        end = p+14+skip
        pos = segment*16+base
        if skip == 3 and p >= 5 and data[p-5] == 0x9a:
            count = SELECTORS.get((word(data,p-2), word(data,p-4)), 0)
        elif (skip == 3 and p >= 9 and data[p-9] == 0x9a
              and data[p-4:p-1] in (b"\x23\xf6\x74", b"\x85\xf6\x74")
              and data[p-1] >= 17):
            count = SELECTORS.get((word(data,p-6), word(data,p-8)), 0)
        elif (pos == p+20 and 8 <= skip <= 70 and skip % 2 == 0
              and end <= len(data) and data[p+17] == 0xe9 and word(data,p+18) == skip-6):
            # A zero guard can skip an embedded pointer to an external row.
            if data[p-4:p] == b"\x23\xf6\x74\x16" and skip == 8:
                continue
            count = (skip-6)//2
        else:
            continue
        if count and base+2*count <= 65536 and pos+2*count <= len(data):
            yield segment, base, struct.unpack_from(f"<{count}H", data, pos)


def interrupt_setters(data):
    """Adjacent MOV SS:[slot],handler / RETF routines in the vector bank."""
    bank = data[:0x10000]
    for slot in (10, 12):
        # The same two IRQ slots are followed by translate.walk. Require
        # a near jump through this word and at least two complete setters.
        address = struct.pack("<H", slot)
        if b"\x36\xff\x26" + address not in bank:
            continue
        store = re.escape(b"\x36\xc7\x06" + address)
        for run in re.finditer(rb"(?:" + store + rb"..\xcb){2,}", bank, re.S):
            for ip in range(run.start(), run.end(), 8):
                if word(bank, ip+5) >= 0x400:
                    yield 0, ip


def roots(data):
    """Scan independently of played routes, without treating whole data banks as code."""
    fixed = data[:0x80000]
    targets = set(interrupt_setters(fixed))
    for match in STORE.finditer(fixed):
        p = match.start()
        offset = word(fixed,p+4)
        if fixed[p+6:p+10] == b"\xc7\x06\x02\x00" and p+12 <= len(fixed):
            segment = word(fixed,p+10)
        elif p >= 65536 and fixed[p-1] not in (0x26, 0x36, 0x2e):
            segment = (p >> 16) << 12
        else:
            continue
        if 0 < offset < 65535 and segment*16+offset < len(fixed):
            targets.add((segment, offset))
    for segment, _, row in tables(fixed):
        targets.update((segment, ip) for ip in row if ip != 0xffff)
    return targets

# Signatures provide candidates only. A candidate is admitted as a unit after
# checking instruction boundaries, direct successors and supported operands.
SIGNATURES = (
    re.compile(rb"[\x26\x36\x2e]?\xc7\x06\x00\x00..", re.S),
    re.compile(rb"[\x9a\xea]..\x00[\x00\x10\x20\x30\x40\x50\x60\x70]", re.S),
    re.compile(rb"\xbe..\xbf\x00[\x00\x10\x20\x30\x40\x50\x60\x70]\x9a", re.S),
    re.compile(rb"\xb8..\xba..\xbe..(?:\xbf.\x00)?\x9a", re.S),
    re.compile(rb"\xb9..\x9a\x74\x27\x00\x00", re.S),
    re.compile(rb"\xbf..\x9a\xe1\x06\x00\x70\xa3", re.S),
    re.compile(rb"\x8b\x36..\xc1\xe6\x02\x8d\xb4", re.S),
    re.compile(rb"\xc7\x06\x74\x00..\xc7\x06\x76\x00", re.S),
    re.compile(rb"\x81\x0e\x0c\x00\x10\x00", re.S),
    # Load a variant-specific animation and tail-dispatch the next state.
    re.compile(rb"\x8b\x36(..)\xd1\xe6\x2e\x8b\xb4..\x83\xfe\xff\x74\x07"
               rb"\x8c\xcf\x9a....\x8b\x36\1", re.S),
    # Single range check followed by a masked four-way dispatch. The
    # alternate prefix has no confirmed caller in the recorded replays.
    re.compile(rb"\x80\x26..\x07\xb1[\x01\x02]\x0f\x11\x06..\x74\x13"
               rb"\x8c\xc8\x8e\xc0\xbe..\x9a....\x73\x05\x80\x0e..."
               rb"\x33\xdb\x8a\x1e..\x80\xe3\x03\xd1\xe3\x2e\xff\xa7..", re.S),
    STATE,
)
REGISTERS = set("ah al ax bh bl bx ch cl cx dh dl dx si di bp sp cs ds es ss ip".split())


def direct_edges(ins, segment):
    m = ins.mnemonic
    if m in ("ljmp", "lcall") and len(ins.operands) == 2:
        yield tuple(o.imm for o in ins.operands)
    elif m.startswith(("j", "loop", "call")) and ins.operands[0].type == CS_OP_IMM:
        yield segment, ins.operands[0].imm & 65535
    if m not in ("jmp", "ljmp", "ret", "retf", "iret", "hlt"):
        yield segment, (ins.address + ins.size) & 65535


def check_block(block, known, occupied, emit):
    used = set()
    for (seg, ip), ins in block.items():
        p = seg*16 + ip
        for byte in range(p, p+ins.size):
            if byte >= len(occupied) or occupied[byte] or byte in used:
                return None
            used.add(byte)
        if any(edge not in block and edge not in known for edge in direct_edges(ins, seg)):
            return None
        try:
            body = emit(ins)
        except (ValueError, KeyError, IndexError):
            return None
        if body == "return 3;" or set(re.findall(r"r\.(\w+)",body)) - REGISTERS:
            return None
    return used


# A prefix is accepted only when its final transfer or task store already
# starts at a decoded boundary. Keep the optional facing toggle in the unit.
PREFIXES = tuple(re.compile(pattern, re.S) for pattern in (
    rb"(?:\x81\x36\x0c\x00\x00\x01)?\xc7\x06\x26\x00..\xc7\x06\x28\x00..(?=\xea)",
    rb"\x8b\x36\xaa\x00\xc6\x06\xb2\x00\xff\xd1\xe6\x2e\x8b\xb4.."
    rb"\x83\xfe\xff\x74\x07\x8c\xcf(?=\x9a)",
    rb"\xb8..\xf7\x06\x0c\x00\x00\x01\x74\x02\xf7\xd8\xa3\x2c\x00"
    rb"\xc7\x06\x32\x00..\xc7\x06\x68\x00..(?=\xc7\x06\x00\x00)",
    rb"\x80\x0e\xa0\x00\x08\xc6\x06\xa4\x00[\x01\x02]\x8b\x2e\x58\x00\xc1\xe5\x04(?=\x9a)",
    rb"\xc7\x06\xb0\x00\xff\xff\xc7\x06\xb8\x00\x00\x00(?=\x9a)",
    rb"\xf7\x06\x0c\x00\x00\x08\x74\x0d\xb8..(?=\x9a)",
    rb"\xa1..\x2b\x06\x26\x00\x8b\x0e..\x2b\x0e\x28\x00(?=\x9a)",
))


def recover_prefixes(data, code, walk, emit, used):
    for pattern in PREFIXES:
        for match in pattern.finditer(data):
            start, end = match.span()
            seg = start >> 16 << 12
            if end >> 16 != start >> 16 or (seg, end & 65535) not in code:
                continue
            if any(used[start:end]):
                continue
            block = walk(data, [(seg, start & 65535)], code)
            span = check_block(block, code, used, emit)
            if span == set(range(start, end)):
                code.update(block)
                used[start:end] = b"\x01" * (end-start)


def recover_leaves(data, code, walk, emit, used):
    """Fill bounded gaps between routines with verified leaf functions."""
    returns = {"ret", "retf"}
    ends = {16*s+a+i.size for (s, a), i in code.items() if i.mnemonic in returns}
    for gap in re.finditer(rb"\x00{12,}", used):
        start, end = gap.span()
        seg = start >> 16 << 12
        if (start not in ends or end-start > 128 or start >> 16 != end >> 16
                or (seg, end & 65535) not in code or data[end-1] not in (0xc3, 0xcb)):
            continue
        body = data[start:end]
        source = data.find(body)
        while source >= 0:
            if (source+len(body) in ends and all(used[source:source+len(body)])
                    and (source >> 16 << 12, source & 65535) in code):
                break
            source = data.find(body, source+1)
        if source < 0:
            # Two distinct far helpers share the surrounding return boundaries.
            # One applies a motion record, the other tests relative facing.
            if not re.fullmatch(
                    rb"\x26\x8b\x44\x04\xf7\x06\x0c\x00\x00\x01\x74\x02\xf7\xd8"
                    rb"\xa3..\x26\x8b\x44\x02\xa3..\x26\x8b\x04\xa3..\xcb"
                    rb"|\x8b\x36..\x8e\x06..\x26\x2b\x36..\x9c\xf7\x06..\x00\x01"
                    rb"\x75\x05\x9d\x7d\x05\xf8\xcb\x9d\x7d\xfb\xf9\xcb", body, re.S):
                continue
        block = walk(data, [(seg, start & 65535)], code)
        if any(i.mnemonic in ("call", "lcall", "jmp", "ljmp", "iret", "hlt")
               or any(edge not in block for edge in direct_edges(i, seg))
               for i in block.values()):
            continue
        if check_block(block, code, used, emit) == set(range(start, end)):
            code.update(block)
            used[start:end] = b"\x01" * (end-start)


def expand(data, code, walk, emit):
    fixed = data[:0x80000]
    used = bytearray(len(fixed))
    for (s, a), ins in code.items():
        p = s*16+a
        used[p:p+ins.size] = b"\x01"*ins.size
    for pattern in SIGNATURES:
        for m in pattern.finditer(fixed):
            p = m.start()
            if used[p]:
                continue
            entry = (p >> 16 << 12, p & 65535)
            block = walk(fixed, [entry], code)
            if not block:
                continue
            if pattern is SIGNATURES[1]:
                dest = (word(fixed,p+3), word(fixed,p+1))
                if dest not in code and len(block)<3:
                    continue
            span = check_block(block, code, used, emit)
            if span:
                code.update(block)
                for byte in span:
                    used[byte] = 1


    while True:
        before = len(code)
        recover_leaves(fixed, code, walk, emit, used)
        recover_prefixes(fixed, code, walk, emit, used)
        supplement(fixed, code, walk, emit, used)
        if len(code) == before:
            break



def pointer_targets(data, code):
    """Match immediate writes to indirect call slots and bounded CS tables."""
    slots = set()
    for (seg, _), ins in code.items():
        if ins.mnemonic == "call" and ins.operands[0].type == CS_OP_MEM:
            mem = ins.operands[0].mem
            if not mem.index and not mem.base:
                slots.add((seg, mem.segment, mem.disp))
    # A conditional assignment selects both a mode byte and a near callback.
    # Require both DX loads, the store and an indirect call in the same bank.
    for match in re.finditer(rb"\xb0.\xba(..)\x3a\x26..\x73\x05\xb0.\xba(..)"
                             rb"\xa2..\x89\x16(..)", data, re.S):
        seg = (match.start() >> 16) << 12
        ip = match.start() & 65535
        if ((seg, 0, word(match[3], 0)) in slots
                and all((seg, ip+off) in code for off in (2, 13, 19))):
            yield seg, word(match[1], 0)
            yield seg, word(match[2], 0)
    for (seg, ip), ins in code.items():
        if ins.mnemonic == "mov" and ins.operands[0].type == CS_OP_MEM and ins.operands[1].type == CS_OP_IMM:
            dest, src = ins.operands
            mem = dest.mem
            if (dest.size == 2 and not mem.index and not mem.base and
                    (seg,mem.segment,mem.disp) in slots and 0 < src.imm < 0xffff):
                yield seg, src.imm
        if ins.mnemonic == "mov" and ins.op_str.startswith("ax, word ptr cs:[bx "):
            # The first word names the handler that keeps control. Other
            # entries advance through adjacent handlers in address order.
            base = ins.operands[1].mem.disp & 65535
            p = seg * 16 + ip
            pos = seg * 16 + base
            if (data[p-2:p] == b"\xd1\xe3" and data[p+5:p+6] == b"\x3d"
                    and data[p+8:p+17] == b"\x74\x07\xa3\x00\x00\xff\x2e\x00\x00"
                    and data[pos:pos+2] == data[p+6:p+8]):
                prev = word(data, pos)
                for off in range(base+2, min(base+512,65535), 2):
                    target = word(data, seg*16+off)
                    if not prev < target < prev+1024:
                        break
                    yield seg, target
                    prev = target
        if ins.mnemonic not in ("call","jmp","lcall") or ins.operands[0].type != CS_OP_MEM:
            continue
        mem = ins.operands[0].mem
        if ins.reg_name(mem.segment) != "cs" or not mem.disp:
            continue
        base = mem.disp & 65535
        p = seg * 16 + ip
        stride = 4 if ins.mnemonic == "lcall" else 2
        if (data[p-5:p] == b"\x80\xe3\x03\xd1\xe3" or
                data[p-6:p] == b"\x81\xe3\x03\x00\xd1\xe3"):
            count = 4
        elif (stride == 2 and data[p-16:p-14] == b"\x83\xfb"
              and data[p-13:p-10] == b"\x72\x01\xcc" and data[p-2:p] == b"\xd1\xe3"):
            count = data[p-14]
        elif stride == 4 and data[p-4:p] == b"\x81\xe3\x0c\x00":
            count = 4
        elif base < ip and ip-base < 64 and ins.mnemonic == "jmp":
            # Other tables can be followed by a short setup block.
            count = (ip-base)//stride
        elif ins.mnemonic == "call" and ins.reg_name(mem.base) == "si":
            count = 32
        else:
            continue
        for n in range(count):
            off = seg * 16 + base + n*stride
            if off+stride > len(data):
                break
            target = word(data,off)
            if stride == 2 and not base < target < base+0x2000:
                break
            yield word(data,off+2) if stride == 4 else seg, target


def broadcast_targets(data):
    """Resolve AX passed to a near helper updating an array of child tasks."""
    for match in re.finditer(rb"\xb8(..)\xe8(..)", data, re.S):
        bank = match.start() & ~65535
        helper = bank + ((match.end() + word(match[2], 0)) & 65535)
        # A guarded IP store is followed by an unconditional saved-IP store.
        # The loop advances SI by one word and returns after the last child.
        body = data[helper:helper+48]
        if (body.startswith(b"\xb9") and
                re.search(rb"\x75\x04\x26\xa3\x00\x00\x26\xa3.."
                          rb"\x26\x80\x26...\x46\x46\xe2.\xc3", body, re.S)):
            yield bank >> 4, word(match[1], 0)


def task_targets(data):
    """Recover deferred callbacks and task creation through SI and DI."""
    # A deferred state is copied to the active callback after a timer expires.
    for load in re.finditer(rb"\xa1(.\x00)\xa3\x00\x00", data, re.S):
        segment = (load.start() >> 16) << 12
        start = segment * 16
        store = b"\xc7\x06" + load[1]
        for match in re.finditer(re.escape(store) + b"(..)", data[start:start+65536], re.S):
            target = word(match[1], 0)
            if target not in (0, 0xffff):
                yield segment, target

    # A near call passes SI:DI to a helper that installs both words in a task.
    for m in re.finditer(rb"\xbe..\xbf..\xe8..", data, re.S):
        p = m.start()
        base = p & ~65535
        helper = base + ((p + 9 + word(data, p+7)) & 65535)
        if b"\x89\x76\x00\x89\x7e\x02" in data[helper:helper+48]:
            yield word(data, p+4), word(data, p+1)

    # Two children receive AX. A third receives BX or CX according to a flag.
    for m in re.finditer(rb"\xb8..\xbb..\xb9..\xe8..", data, re.S):
        p = m.start()
        bank = p & ~65535
        helper = bank + ((m.end() + word(data,p+10)) & 65535)
        body = data[helper:helper+49]
        if (body.count(b"\x26\xa3\x00\x00") == 2 and
                re.search(rb"\x8b\xd9\x8e\x06..\x26\x89\x1e\x00\x00\xc3", body, re.S)):
            for offset in (1, 4, 7):
                yield bank >> 4, word(data, p+offset)

    # A four-byte row supplies both words of the callback. Require both
    # branches to skip exactly the same number of inline table bytes.
    pattern = (rb"\xc1\xe6\x02\x8d\xb4..\x2e\x8b\x04\x3d\xff\xff\x74."
               rb"\xa3\x00\x00\x2e\x8b\x44\x02\xa3\x02\x00\xe9..")
    for m in re.finditer(pattern, data, re.S):
        p = m.start()
        size = word(data, m.end()-2)
        if (size % 4 or size+13 != data[p+14] or m.end()+size > len(data)
                or (p & ~65535)+word(data, p+5) != m.end()):
            continue
        for ip, cs in struct.iter_unpack("<HH", data[m.end():m.end()+size]):
            if ip != 0xffff:
                yield cs, ip


def child_callbacks(data):
    """Follow a parent field through the spawn helper into a child's task IP."""
    copy = re.compile(rb"\xa1(..)\x26\xa3\x00\x00\xcb", re.S)
    for match in copy.finditer(data):
        bank = match.start() & ~65535
        field = match[1]
        helper = b"\xb9\x60\x00\x9a\x74\x27\x00\x00\x26\xc7\x06\x00\x00"
        for spawn in re.finditer(re.escape(helper), data[bank:match.start()]):
            pos = bank + spawn.start()
            segment = bank >> 4
            if (data[pos+15:pos+22] != b"\x26\xc7\x06\x02\x00" + struct.pack("<H", segment)
                    or data[pos+22:match.start()].find(b"\xa1"+field+b"\x26\xa3"+field) < 0):
                continue
            store = re.compile(rb"\xc7\x06" + re.escape(field) + rb"(..)", re.S)
            for write in store.finditer(data, bank, match.start()):
                end = write.end()
                if end == pos or data[end:end+5] == b"\x9a" + struct.pack("<HH", pos-bank, segment):
                    yield segment, word(data, end-2)


def object_list_records(data):
    """Read the four [90] initializers and their terminated object lists."""
    shift = cutscene.layout_shift(data)
    roots = []
    for p in range(0xe71f+shift, 0xe743+shift, 9):
        if (data[p:p+4] != b"\xc7\x06\x90\x00" or data[p+6:p+7] != b"\xe9"
                or p+9+word(data, p+7) != 0xe743+shift):
            raise ValueError("Unexpected object list initializer")
        roots.append(word(data, p+4))
    # The collision data loaded into [60] immediately follows the last list.
    p = 0xe74f+shift
    if data[p:p+4] != b"\xc7\x06\x60\x00":
        raise ValueError("Missing object list boundary")
    bounds = sorted(roots) + [word(data, p+4)]
    for start, end in zip(bounds, bounds[1:]):
        # Skip the display pointer. Each row has a far task, a near setup
        # and three coordinates. Only the task offset is read at the end.
        pos = start+2
        while pos+12 <= end and word(data, pos) != 0xffff:
            ip, cs, setup = struct.unpack_from("<HHH", data, pos)
            yield (cs, ip), setup
            pos += 12
        if pos == start+2 or pos+2 != end or word(data, pos) != 0xffff:
            raise ValueError(f"Invalid object list at {start:04x}")


def indexed_targets(data):
    """Enumerate bounded tables for the verified World and US revisions."""
    # At 4000:855f SI is masked to two bits before selecting the child
    # callback stored at ES:0092. The child later copies it to ES:0000.
    # The clamped BX at 4000:91fc selects four near callbacks. Their SI
    # results index the following five-word state row, including a sentinel.
    # Other rows cover diagnostics, action selection and movement.
    shift = cutscene.layout_shift(data)
    # Only the video table moved in the service bank. Read its address
    # directly from the indexed call and check the distance to the table.
    call = 0x70eb9 if shift else 0x70ebf
    if data[call:call+3] != b"\x2e\xff\x97":
        raise ValueError("Unexpected service video dispatch")
    video = word(data, call+3)
    if 0x70000 + video + 0x38 != call:
        raise ValueError("Unexpected service video table")
    for seg, off, count in ((0x7000, 0x998, 6), (0x7000, video, 3),
                            (0x7000, 0x9b3, 1), (0x4000, 0xc5a9, 8),
                            (0x4000, 0x852c, 4), (0x4000, 0x8f1c, 4),
                            (0x4000, 0x91be, 4),
                            (0x4000, 0x91c6, 5), (0x5000, 0x3bb3, 5),
                            (0x5000, 0x4233, 6)):
        p = seg*16 + off
        if p+2*count <= len(data):
            for target in struct.unpack_from(f"<{count}H", data, p):
                if target != 0xffff:
                    yield seg, target

    # The stage transition at 5000:9abe checks the stage index against
    # five before copying a far pointer into a newly allocated task.
    for p in range(0x59aaa, 0x59abe, 4):
        if p+4 <= len(data) and word(data,p) != 0xffff:
            yield word(data,p+2), word(data,p)

    for task, setup in object_list_records(data):
        yield task
        yield 0, setup

    # A script can change another object's callback through ES.
    for m in re.finditer(rb"\x26\xc7\x06\x00\x00(..)", data, re.S):
        p = m.start()
        if data[p+7:p+12] != b"\x26\xc7\x06\x02\x00":
            yield (p >> 16) << 12, word(data, p+5)

    # Scene script callback formats differ between banks.
    for low, high, pattern in (
            (0x5d00, 0x6900, rb"\x02\x00(..\x00\x00)\x36\xa1"),
            (0x5d00, 0x6900, rb"\x04\x00(..\x00\x00)\x05\x00"),
            (0x9700, 0xb000, rb"\x02\x06(..\x00\x00)"),
            (0x53e00, 0x54300, rb"\x06(..)\x94\x00")):
        for m in re.finditer(pattern, data[low:high], re.S):
            ip = word(m[1], 0)
            yield 0x5000 if low == 0x53e00 else 0, ip


def supplement(data, code, walk, emit, used):
    entries = set(pointer_targets(data, code))
    entries.update(task_targets(data))
    entries.update(broadcast_targets(data))
    if len(data) == 0x80000:
        entries.update(indexed_targets(data))
        entries.update(child_callbacks(data))
        entries.update(scene.inventory(data))
        entries.update(sources.inventory(data, code, partial=True))
        commands = animation.walk(data, animation.roots(data, code))
        entries.update(animation.targets(data, code, commands))
    # Animation commands, task initialization records and spawn scripts.
    for pattern in (rb"\x00\x02\x00\x00(..\x00\x00)",
                    rb"\x08(..\x00[\x00\x10\x20\x30\x40\x50\x60\x70])",
                    rb"\x00\xe0(..\x00\x10).\x00.\x00\x00\x00",
                    rb"[\x8a\x8e]\x25(..\x00\x00)",
                    rb"(?:\x03|\x04..)[\x0e\x10\x12\x14]...(..\x00[\x00\x10\x20\x30\x40\x50\x60\x70])",
                    rb"\x04\x07\x00(..\x00\x00)",
                    rb"(?:\x02\x00|\x04)(..\x00\x00)\xbe",
                    rb"[\x00\x40\x80\xc0][\x40-\x49](..\x00\x00)\x00{12}"):
        for match in re.finditer(pattern, data, re.S):
            pos = match.start(1)
            if not any(used[pos:pos+4]):
                entries.add((word(data, pos+2), word(data, pos)))
    # BP-relative object initialization can also update a callback.
    for match in re.finditer(rb"\xc7\x46\x00(..)(?:\xc7\x46\x02(..)|\xcb)", data, re.S):
        seg = word(data, match.start(2)) if match[2] else (match.start() >> 16) << 12
        entries.add((seg, word(data, match.start(1))))
    for entry in sorted(entries):
        p = entry[0]*16+entry[1]
        if p >= len(used) or used[p]:
            continue
        block = walk(data,[entry],code)
        span = check_block(block, code, used, emit)
        if span:
            code.update(block)
            for byte in span:
                used[byte] = 1
