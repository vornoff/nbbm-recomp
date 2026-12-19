"""Generate private C translation units from a user-supplied M92 archive."""
from types import SimpleNamespace
import hashlib
from contextlib import contextmanager
from tempfile import TemporaryDirectory
import recovery
import os
import sys
import zipfile
from pathlib import Path
from collections import Counter
import capstone as cs
from capstone.x86_const import X86_OP_IMM, X86_OP_REG, X86_OP_MEM

OUT = Path("build")
md = cs.Cs(cs.CS_ARCH_X86, cs.CS_MODE_16)
md.detail = True


@contextmanager
def output_file(name, mode):
    """Expose complete generated files even when another build reads them."""
    with TemporaryDirectory(dir=OUT) as tmp:
        pending = Path(tmp) / name
        with pending.open(mode) as stream:
            yield stream
        pending.replace(OUT / name)


def load(path):
    with zipfile.ZipFile(path) as z:
        def lanes(lo, hi):
            data = bytearray(524288)
            data[::2] = z.read(lo)
            data[1::2] = z.read(hi)
            return data
        code = lanes("a1_-l0-c.ic31", "a1_-h0-c.ic34")
        code += lanes("a1_-l1-.ic32", "a1_-h1-.ic33")
        gfx = b"".join(z.read(f"lh534k0{x}.ic{i}") for i, x in enumerate("cefg", 9))
        gfx += b"".join(z.read(f"lh53839{i+3}.ic{i+42}") for i in range(4))
        if (hashlib.sha256(code).hexdigest() !=
                "b51624848e6380ae948bdbf859b6db30a18ea62adc2a9ed397350f0d971b6ad4" or
                hashlib.sha256(gfx).hexdigest() !=
                "43ce1368e41dbe53229c8afcb27cb4d53d36e7b21d2d3d2d0bd2903a40e85bb2"):
            raise ValueError("Unsupported main program or graphics revision")
        with output_file("gfx", "wb") as stream:
            stream.write(gfx)
        with output_file("rom", "wb") as stream:
            stream.write(code)
        return code


def word(data, p):
    return int.from_bytes(data[p:p+2], "little")


def decode(buf, ip):
    """Reuse the 16-bit ModR/M decoder for NEC bit instructions."""
    j = 0
    while j < len(buf) and buf[j] in (0x26, 0x2e, 0x36, 0x3e):
        j += 1
    if buf[j:j+1] != b"\x0f":
        return next(md.disasm(buf, ip, 1), None)
    decimal = {0x20: "add4s", 0x22: "sub4s", 0x26: "cmp4s"}
    if j == 0 and len(buf) >= 2 and buf[1] in decimal:
        return SimpleNamespace(mnemonic=decimal[buf[1]], address=ip, size=2, operands=())
    if len(buf) < j+3 or not 16 <= buf[j+1] <= 31:
        return None
    op = buf[j+1]
    proxy = buf[:j] + bytes([0x88 | (op & 1)]) + buf[j+2:]
    ins = next(md.disasm(proxy, ip, 1), None)
    if not ins or len(buf) < ins.size + 1 + bool(op & 8):
        return None
    ins.nec = (op, str(buf[ins.size+1]) if op & 8 else "r.cl")
    ins._raw.size += 1 + bool(op & 8)
    return ins


def learned_mode():
    """Transitional builds may add entries recorded by discovery runs."""
    return os.environ.get("M92_LEARNED") == "1"


def discover(data, entry=None, known=None, *, use_entries=None):
    """Translate from ROM data alone unless learned entries are requested."""
    if use_entries is None:
        use_entries = learned_mode()
    if entry is not None:
        return walk(data, [entry], known)

    pending = [(word(data, 0x7fff3), word(data, 0x7fff1))]
    pending.extend(sorted(recovery.roots(data)))
    pending += [(word(data, i+2), word(data, i)) for i in range(0, 1024, 4)]
    if use_entries and (OUT / "entries").exists():
        pending += [tuple(int(x, 16) for x in line.split(":"))
                    for line in (OUT / "entries").read_text().splitlines()]
    code = walk(data, pending, set())
    recovery.expand(data, code, walk, emit)
    return code


def near_table(data, seg, ins):
    """Recognize CS word tables contiguous with their first handler."""
    mem = ins.operands[0].mem
    if ins.reg_name(mem.segment) != "cs" or not mem.base:
        return []
    base = mem.disp & 65535
    if not base:
        # SHL BX,1 / ADD BX,imm16 / CALL or JMP CS:[BX].
        # Some dispatchers clear BH and double BL instead.
        p = seg * 16 + ins.address
        if (ins.reg_name(mem.base) != "bx" or mem.index or ins.address < 6
                or data[p-6:p-4] not in (b"\xd1\xe3", b"\xd0\xe3")
                or data[p-4:p-2] != b"\x81\xc3"):
            return []
        base = word(data, p-2)
    elif ins.mnemonic != "call" and base != ins.address + ins.size:
        return []
    targets = []
    first = 65536
    for off in range(0, 512, 2):
        end = base + off + 2
        target = word(data, seg * 16 + end - 2)
        first = min(first, target)
        if first < end or target > base + 4096 or seg * 16 + target >= 0x80000:
            return []
        targets.append((seg, target))
        if first == end:
            return targets
    return []


def walk(data, pending, known):
    result = {}
    while pending:
        seg, ip = pending.pop()
        p = seg * 16 + ip
        if (seg, ip) in result or (seg, ip) in known or p >= 0x80000:
            continue
        i = decode(bytes(data[p:p+15]), ip)
        if not i:
            continue
        result[seg, ip] = i
        m = i.mnemonic
        # The task scheduler calls far pointers at offset zero. Track adjacent
        # immediate stores of offset and segment, even across a task switch.
        if m == "mov" and i.operands[0].type == X86_OP_MEM and i.operands[1].type == X86_OP_IMM:
            mem = i.operands[0].mem
            value = i.operands[1].imm
            if not mem.index and not mem.base and i.operands[0].size == 2:
                if mem.disp == 0 and value >= 1024:
                    # A task can replace its callback offset while retaining
                    # the current code segment. A paired store takes precedence.
                    target_segment = None
                    j = decode(bytes(data[p+i.size:p+i.size+15]), ip+i.size)
                    if j and j.mnemonic == "mov" and j.operands[0].type == X86_OP_MEM:
                        dest, src = j.operands
                        if (dest.size == 2 and src.type == X86_OP_IMM and
                                dest.mem.segment == mem.segment and dest.mem.disp == 2
                                and not dest.mem.base and not dest.mem.index):
                            target_segment = src.imm
                    if target_segment is not None:
                        pending.append((target_segment, value))
                    elif not mem.segment and value != 0xffff:
                        pending.append((seg, value))
                if i.reg_name(mem.segment) == "ss" and mem.disp in (10, 12) and value >= 1024:
                    pending.append((0, value))
        # The attract sequence uses a list of near callbacks. A sentinel
        # redirects SI to another list, which can close the cycle.
        if (m == "mov" and i.op_str.startswith("si, ") and i.operands[1].type == X86_OP_IMM
                and data[p+i.size:p+i.size+4] == bytes([0x89, 0x36, 166, 0])):
            cursor = i.operands[1].imm
            visited = set()
            while cursor not in visited and len(visited) < 128:
                visited.add(cursor)
                target = word(data, 16*seg + cursor)
                if target == 65535:
                    cursor = word(data, 16*seg + cursor + 2)
                elif 1024 <= target < 65535:
                    pending.append((seg, target))
                    cursor += 2
                else:
                    break
        if m in ("jmp", "call") and i.operands[0].type == X86_OP_MEM:
            pending.extend(near_table(data, seg, i))
        pending.extend(recovery.direct_edges(i, seg))
    return result


COND = dict(e="zf", ne="!zf", b="cf", ae="!cf", be="cf||zf", a="!cf&&!zf",
            s="sf", ns="!sf", l="sf!=of", ge="sf==of", g="!zf&&sf==of",
            le="zf||sf!=of", o="of", no="!of", p="pf", np="!pf", cxz="!r.cx")


def emit(i):
    m = i.mnemonic
    ops = i.operands
    end = (i.address + i.size) & 65535
    nxt = f"r.ip={end};"
    reg = lambda x: "r." + i.reg_name(x)

    def ea(o, offset=False):
        x = o.mem
        seg = reg(x.segment) if x.segment else ("r.ss" if i.reg_name(x.base) == "bp" else "r.ds")
        off = "+".join([str(x.disp)] + [reg(a) for a in (x.base, x.index) if a])
        return off if offset else f"addr({seg},{off})"

    def read(o):
        if o.type == X86_OP_REG:
            return reg(o.reg)
        if o.type == X86_OP_IMM:
            return str(o.imm)
        return f"rd({ea(o)},{o.size})"

    def put(v, j=0):
        o = ops[j]
        if o.type == X86_OP_REG:
            return f"{read(o)}={v};"
        return f"wr({ea(o)},{v},{o.size});"

    a, b, c = ([read(o) for o in ops] + [""]*3)[:3]
    n = ops[0].size if ops else 0
    bits = 8*n
    simple = dict(cli="enabled=0;", sti="enabled=1;", cld="df=0;", std="df=1;",
                  lahf="r.ah=flags()&255;", sahf="restore((flags()&0xff00)|(r.ah&0xd5));",
                  clc="cf=0;", stc="cf=1;", cmc="cf^=1;", nop="", cdq="r.dx=-(r.ax>>15);",
                  cwde="r.ax=(int8_t)r.al;", pushf="push(flags());", popf="restore(pop());",
                  pushaw="t=r.sp;push(r.ax);push(r.cx);push(r.dx);push(r.bx);push(t);push(r.bp);push(r.si);push(r.di);",
                  popaw="r.di=pop();r.si=pop();r.bp=pop();pop();r.bx=pop();r.dx=pop();r.cx=pop();r.ax=pop();")
    if m in ("add4s", "sub4s", "cmp4s"):
        return f"decimal_string({int(m != 'add4s')},{int(m != 'cmp4s')});"+nxt
    if m == "fint":
        return "servicing=0;"+nxt
    if hasattr(i, "nec"):
        op, index = i.nec
        mask = f"(1u<<({index}&{bits-1}))"
        action = (op >> 1) & 3
        if not action:
            return f"cf=of=0;zf=!({a}&{mask});"+nxt
        return put(a+("", "&~", "|", "^")[action]+mask)+nxt
    if m in simple:
        s = simple[m]
    elif m == "mov":
        s = put(b)
    elif m == "lea":
        s = put(ea(ops[1], True))
    elif m in ("les", "lds"):
        s = f"t={ea(ops[1])};"+put("rd(t,2)")+f"r.{m[1:]}=rd(t+2,2);"
    elif m == "xchg":
        s = f"t={a};u={b};"+put("t",1)+put("u") if ops[0].type == X86_OP_REG else f"t={a};"+put(b)+put("t",1)
    elif m in ("inc","dec"):
        s = "t=cf;"+put(f"mathop({a},1,0,{int(m=='dec')},{bits})")+"cf=t;"
    elif m in ("add","adc","sub","sbb","cmp","neg"):
        if m == "neg":
            a,b = "0",a
        carry = "cf" if m in ("adc","sbb") else "0"
        v = f"mathop({a},{b},{carry},{int(m not in ('add','adc'))},{bits})"
        s = v+";" if m=="cmp" else put(v)
    elif m in ("and","or","xor","test"):
        op = dict(test="&", xor="^").get(m, "&" if m=="and" else "|")
        v = f"logic(({a}){op}({b}),{bits})"
        s = v+";" if m=="test" else put(v)
    elif m=="aam":
        s = "r.ah=r.al/10;r.al%=10;status(r.ax,16);"
    elif m=="not":
        s = put("~"+a)
    elif m in ("shl","shr","sar","rol","ror","rcl","rcr"):
        s = put(f"shift({a},{b},{bits},{m.upper()})")
    elif m=="imul" and c:
        s = f"t=(int16_t){b}*(int16_t){c};cf=of=(int32_t)t!=(int16_t)t;"+put("t")
    elif m in ("mul","imul","div","idiv"):
        s = f"if(!product({a},{bits},{int(m.startswith('i'))},{int('div' in m)}))return 3;"
    elif m=="push":
        s = f"push({a});"
    elif m=="pop":
        s = put("pop()")
    elif m=="in":
        s = put(f"input({b},{n})")
    elif m=="out":
        s = f"output({a},{b},{ops[1].size});"
    elif m in ("jmp","call"):
        return f"t={a};"+(f"push({end});" if m=="call" else "")+"r.ip=t;"
    elif m in ("ljmp","lcall"):
        ptr = f"t={b};u={a};" if b else f"u={ea(ops[0])};t=rd(u,2);u=rd(u+2,2);"
        return ptr+(f"push(r.cs);push({end});" if m=="lcall" else "")+"r.cs=u;r.ip=t;"
    elif m in ("ret","iret","retf"):
        return "r.ip=pop();"+("r.cs=pop();" if m!="ret" else "")+("restore(pop());" if m=="iret" else "")+(f"r.sp+={a};" if a else "")
    elif m in ("int","int3"):
        return nxt+f"interrupt({a or 3});"
    elif m.startswith("j") and m[1:] in COND:
        return f"r.ip=({COND[m[1:]]})?{a}:{end};"
    elif m.startswith("loop"):
        check = {"loop":"","loope":"&&zf","loopne":"&&!zf"}[m]
        return f"r.ip=(--r.cx{check})?{a}:{end};"
    elif m.split()[-1][:-1] in ("stos","movs","lods","scas","cmps"):
        kind = m.split()[-1][:-1]
        s = f"mathop({a},{b},0,1,{bits});" if kind in ("scas","cmps") else put(b)
        for index in ("di","si"):
            if index in i.op_str:
                s += f"r.{index}+=df?-{n}:{n};"
        if m.startswith("rep"):
            check = ("&&!zf" if m.startswith("repne") else "&&zf") if kind in ("scas","cmps") else ""
            s = "if(r.cx){"+s+f"if(--r.cx{check})return 0;}}"
    else:
        return "return 3;"
    return s+nxt


def emit_dispatch(code, f, name, bad, conditional=()):
    """Bound switch sizes even with an unoptimized compiler."""
    segments = {}
    for (seg, ip), ins in sorted(code.items()):
        pages = segments.setdefault(seg, {})
        pages.setdefault(ip >> 8, []).append((ip, ins))
    print(f"static int {name}(void){{unsigned t,u; (void)t; (void)u;", file=f)
    print("switch(r.cs){", file=f)
    for seg, pages in segments.items():
        print(f"case {seg}: switch(r.ip>>8){{", file=f)
        for page, sites in pages.items():
            print(f"case {page}: switch(r.ip&255){{", file=f)
            for ip, ins in sites:
                body = emit(ins)
                if body == "return 3;":
                    bad[ins.mnemonic] += 1
                if (seg, ip) in conditional:
                    print("#ifdef V35_COMPAT", file=f)
                print(f"case {ip & 255}: {body} return 0;", file=f)
                if (seg, ip) in conditional:
                    print("#endif", file=f)
            print("default:return 2;}", file=f)
        print("default:return 2;}", file=f)
    print("default:return 2;}}", file=f)


def generate(code, name="main", conditional=()):
    bad = Counter()
    with output_file(f"{name}.c", "w") as f:
        if name == "sound":
            print("#define V35", file=f)
        print('#include "cpu.h"', file=f)
        emit_dispatch(code, f, "dispatch", bad, conditional)
    print(f"{len(code)} decoded, {sum(bad.values())} unsupported",dict(bad))


if __name__ == "__main__":
    OUT.mkdir(mode=0o700, exist_ok=True)
    if len(sys.argv) == 3:
        import sound
        rom = sound.load_sound(sys.argv[1])
        table = sound.load_table(sys.argv[2])
        code, stops = sound.discover(rom, table)
        extra = sound.playback_extensions(rom, table, code, stops)
        with output_file("sound.rom", "wb") as stream:
            stream.write(rom)
        print("Sound discovery stops:", stops)
        print("Conditional playback entries:", len(extra))
        generate(code | extra, "sound", extra)
    else:
        generate(discover(load(sys.argv[1])))
