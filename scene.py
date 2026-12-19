"""Decode the World revision's fixed-bank object event streams."""
from dataclasses import dataclass
from struct import unpack_from


@dataclass(frozen=True)
class Event:
    offset: int
    kind: int
    size: int
    target: tuple | None = None


def pointer(data, offset):
    ip, cs = unpack_from("<HH", data, offset)
    return cs, ip


def events(data, start, end):
    """Stop at command 5. Reject truncated operands and malformed spawn sizes."""
    p = start
    if not 0 <= start < end <= len(data):
        raise ValueError("Invalid scene bounds")
    while p < end:
        kind = data[p]
        if kind == 5:
            yield Event(p, kind, 1)
            return
        if kind > 5:
            raise ValueError(f"Unknown scene command at {p:05x}")
        target = None
        if kind in (3, 4):
            record = p + (1 if kind == 3 else 3)
            if record >= end or data[record] not in range(14, 31, 2):
                raise ValueError(f"Invalid spawn record at {p:05x}")
            size = record - p + data[record]
        else:
            size = (13, 2, 3)[kind]
        if p + size > end:
            raise ValueError(f"Truncated scene command at {p:05x}")
        if kind == 1 and data[p+1] >= 4:
            raise ValueError(f"Invalid scene counter at {p:05x}")
        if kind in (0, 3, 4):
            target = pointer(data, p + {0: 1, 3: 5, 4: 7}[kind])
        yield Event(p, kind, size, target)
        p += size
    raise ValueError(f"Unterminated scene at {start:05x}")


def streams(data):
    """Resolve the scene descriptors used by the loader at 0000:676e."""
    starts = set()
    for index in range(13):
        seg, off = pointer(data, 0x5d54+index*4)
        cs, ip = pointer(data, seg*16+off+8)
        if ip != 0xffff:
            starts.add(cs*16+ip)
    # A separate scene change calls the same loader directly.
    if data[0x67cb:0x67cc] != b"\xb8" or data[0x67ce:0x67cf] != b"\xba":
        raise ValueError("Unexpected scene loader")
    starts.add(16*unpack_from("<H", data, 0x67cf)[0]+unpack_from("<H", data, 0x67cc)[0])
    ordered = sorted(starts)
    for start, end in zip(ordered, ordered[1:]+[0x80000]):
        stream = list(events(data, start, end))
        yield start, "loader", stream
        after = stream[-1].offset + 1
        # A contiguous, structurally valid stream can lack a known caller.
        if after < end and end != 0x80000:
            extra = list(events(data, after, end))
            if extra[-1].offset+1 != end:
                raise ValueError(f"Unclassified scene tail at {after:05x}")
            yield after, "adjacent", extra


def inventory(data):
    return {entry.target for _, _, stream in streams(data)
            for entry in stream if entry.target is not None}


if __name__ == "__main__":
    from pathlib import Path
    data = Path("build/rom").read_bytes()
    for _, _, stream in streams(data):
        for event in stream:
            print(f"{event.offset:x} {event.kind} {event.size}")
