#!/usr/bin/env python3
"""Convert a QDC QuickDisk .raw capture to a .qdf image.

    python3 tools/qdc_raw_to_qdf.py INPUT.raw OUTPUT.qdf [--verbose]

The QDC raw format is a flux-transition capture: a 5-byte header
(00 00 00 00 05), one byte per transition interval, and a 4-byte
trailer (00 00 00 FF).  Intervals cluster at 1, 1.5 and 2 MFM bit
cells, so each interval is rounded to 2, 3 or 4 half-cells and the
resulting transition bitmap is searched for the MFM slot pattern of
the QD sync byte (16h) repeated.  Every block on a QD is written
independently -- its phase and byte alignment relative to the
previous block are arbitrary, and the gaps between blocks are
erased/random flux -- so blocks are located by their sync runs and
decoded one at a time, never as one continuous byte stream.

A block is accepted when its payload ends with a valid CRC-16
(polynomial A001h, as used by the QD format itself) followed by a
run of sync bytes.  This recovers non-standard blocks (for example
Lode Runner side B: 01 D5 AA B5 seq headers and 01 D5 AA 96 data
chunks) that a converter assuming the standard A5h block layout
drops: in the Lode Runner B-side capture the seq0 data chunk and
the seq1 header sit behind an unusually long FF gap after the seq0
header, and the QDC raw->qdf conversion lost both, shifting every
level by one chunk.

The output is a standard 81,936-byte .qdf: the 16-byte
"-QD format-" header and an 81,920-byte track of zero gap bytes
with each recovered block written as nine sync bytes plus payload,
at the byte offset implied by its position in the capture (the
first block's sync run at track offset 4826, as in QDC-produced
images).  Relative block spacing -- in particular the
header-to-data gap that custom loaders time against -- is
preserved; gap contents are zeroed, as in QDC-produced images.

Only the Python standard library is used.
"""

import argparse
import collections
import sys

QDF_HEADER = b"-QD format-" + b"\xff" * 5
TRACK_LEN = 81920
FIRST_SYNC_OFFSET = 4826
SYNC = 0x16
SYNC_RUN = 9


def crc16(data):
    c = 0
    for x in data:
        c ^= x
        for _ in range(8):
            c = (c >> 1) ^ 0xA001 if c & 1 else c >> 1
    return c


def transition_bitmap(raw):
    """Flux intervals -> bytearray with 1 at each transition position.

    Positions are in half bit-cells.  The half-cell unit is half the
    modal interval (the 1-cell cluster).  Rounding each interval to
    the nearest half-cell also absorbs the occasional spurious
    transition that splits one interval into two short ones, and
    the long no-transition stretches in erased gaps.
    """
    if len(raw) < 9 or raw[:5] != b"\x00\x00\x00\x00\x05" \
            or raw[-4:] != b"\x00\x00\x00\xff":
        raise ValueError("not a QDC raw capture "
                         "(bad header/trailer)")
    body = raw[5:-4]
    counts = collections.Counter(v for v in body if 15 <= v <= 35)
    if not counts:
        raise ValueError("no flux intervals in capture")
    half_unit = counts.most_common(1)[0][0] / 2.0
    pos = 0
    positions = []
    for v in body:
        if v == 0:
            continue
        pos += round(v / half_unit)
        positions.append(pos)
    bitmap = bytearray(pos + 1)
    for p in positions:
        bitmap[p] = 1
    return bitmap


def mfm_slots(data):
    """MFM slot pattern (clock, data, clock, data, ...) for data.

    A data slot carries a transition for a 1 bit; a clock slot
    carries one only between two consecutive 0 bits.  Bits are
    LSB first, as the Z80 SIO sends them.
    """
    slots = bytearray()
    prev = 0
    for byte in data:
        for j in range(8):
            bit = (byte >> j) & 1
            slots.append(1 if prev == 0 and bit == 0 else 0)
            slots.append(bit)
            prev = bit
    return bytes(slots)


def decode_at(bitmap, start, count):
    """Decode count bytes whose sync-run slot pattern starts at start."""
    out = bytearray(count)
    limit = len(bitmap)
    for i in range(count):
        base = start + i * 16 + 1
        b = 0
        for j in range(8):
            idx = base + j * 2
            if idx < limit and bitmap[idx]:
                b |= 1 << j
        out[i] = b
    return bytes(out)


def sync_clusters(bitmap):
    """Start positions of sync-byte runs (grouped, 16 half-cells apart)."""
    pattern = mfm_slots(bytes([SYNC]) * 6)
    starts = []
    s = bitmap.find(pattern)
    while s >= 0:
        starts.append(s)
        s = bitmap.find(pattern, s + 1)
    clusters = []
    for s in starts:
        if clusters and s - clusters[-1][-1] == 16:
            clusters[-1].append(s)
        else:
            clusters.append([s])
    return [c[0] for c in clusters]


def crc_valid_length(payload):
    """Smallest L >= 4 with CRC(payload[:L-2]) stored at payload[L-2:L]
    and at least four sync bytes following, or None."""
    c = 0
    for i, x in enumerate(payload):
        # c is the CRC of payload[:i]; a block ending at L = i + 2
        # stores it in payload[i:i+2].
        if i >= 2 and payload[i + 2:i + 6] == b"\x16" * 4:
            stored = payload[i] | (payload[i + 1] << 8)
            if stored == c:
                return i + 2
        c ^= x
        for _ in range(8):
            c = (c >> 1) ^ 0xA001 if c & 1 else c >> 1
    return None


def extract_blocks(bitmap):
    """Recover (sync_start, payload) for every CRC-valid block."""
    clusters = sync_clusters(bitmap)
    blocks = []
    for ci, start in enumerate(clusters):
        if blocks and start < blocks[-1][0] + blocks[-1][2] * 16:
            continue  # sync pattern inside the previous block
        # Decode enough to identify the block.  A standard A5h block
        # declares its length; anything else is searched for a
        # CRC-valid end up to the next sync cluster, extending past
        # further clusters (false sync patterns inside a payload)
        # if that fails.
        head = decode_at(bitmap, start, 64)
        sync_len = 0
        while sync_len < len(head) and head[sync_len] == SYNC:
            sync_len += 1
        if sync_len == 0 or sync_len >= len(head):
            continue
        first = head[sync_len:sync_len + 4]
        length = None
        if len(first) == 4 and first[0] == 0xA5 and first[1] != 0xFF:
            length = 4 + (first[2] | (first[3] << 8)) + 2
            data = decode_at(bitmap, start, sync_len + length + 8)
            payload = data[sync_len:sync_len + length]
            if len(payload) < length or \
                    crc16(payload[:-2]) != (payload[-2] | payload[-1] << 8):
                length = None
        if length is None:
            limit = len(bitmap)
            for span in (1, 2, 4, 8, 16, 32):
                nxt = clusters[ci + span] if ci + span < len(clusters) \
                    else limit
                count = min((nxt - start) // 16 + 32, 70000)
                data = decode_at(bitmap, start, count)
                payload = data[sync_len:]
                length = crc_valid_length(payload)
                if length is not None:
                    payload = payload[:length]
                    break
                if nxt >= limit:
                    break
            if length is None:
                continue
        blocks.append((start, payload, sync_len + length))
    if not blocks:
        raise ValueError("no CRC-valid blocks found in capture")
    return blocks


def convert(raw):
    bitmap = transition_bitmap(raw)
    blocks = extract_blocks(bitmap)
    track = bytearray(TRACK_LEN)
    first_start = blocks[0][0]
    prev_end = 0
    placed = []
    for start, payload, _span in blocks:
        offset = FIRST_SYNC_OFFSET + round((start - first_start) / 16)
        if offset < prev_end:
            offset = prev_end
        end = offset + SYNC_RUN + len(payload)
        if end > TRACK_LEN:
            raise ValueError("recovered blocks exceed the QDF track "
                             "(%d > %d bytes)" % (end, TRACK_LEN))
        track[offset:offset + SYNC_RUN] = bytes([SYNC]) * SYNC_RUN
        track[offset + SYNC_RUN:end] = payload
        placed.append((offset, payload))
        prev_end = end
    return QDF_HEADER + bytes(track), placed


def main(argv=None):
    parser = argparse.ArgumentParser(
        description="Convert a QDC QuickDisk .raw flux capture "
                    "to a .qdf image.")
    parser.add_argument("input", help="input .raw file")
    parser.add_argument("output", help="output .qdf file")
    parser.add_argument("-v", "--verbose", action="store_true",
                        help="list the recovered blocks")
    args = parser.parse_args(argv)
    with open(args.input, "rb") as f:
        raw = f.read()
    try:
        qdf, placed = convert(raw)
    except ValueError as e:
        print("error: %s" % e, file=sys.stderr)
        return 1
    with open(args.output, "wb") as f:
        f.write(qdf)
    if args.verbose:
        for offset, payload in placed:
            print("track %5d  %6d bytes  %s" %
                  (offset, len(payload), payload[:8].hex(" ")))
        print("%d blocks, %d bytes written to %s" %
              (len(placed), len(qdf), args.output))
    return 0


if __name__ == "__main__":
    sys.exit(main())
