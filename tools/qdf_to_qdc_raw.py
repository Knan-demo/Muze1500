#!/usr/bin/env python3
"""Convert a .qdf QuickDisk image to a QDC .raw flux capture.

    python3 tools/qdf_to_qdc_raw.py INPUT.qdf OUTPUT.raw [--verbose]

This is the inverse of tools/qdc_raw_to_qdf.py.  Blocks are
recovered from the QDF track by their sync-byte (16h) runs and
accepted by CRC-16 (polynomial A001h), without assuming the
standard A5h block layout, so non-standard blocks (for example
Lode Runner side B: 01 D5 AA B5 seq headers and 01 D5 AA 96 data
chunks) are carried over intact.  A standard A5h block's declared
length is used when its CRC checks out; anything else (including
the A5h directory block, whose second byte is a block count, not
a type) is located by searching for a CRC-valid end followed by
sync bytes or a zero gap.

The recovered blocks are re-emitted as an MFM flux stream in the
QDC raw format: a 5-byte header (00 00 00 00 05), one byte per
transition interval, and a 4-byte trailer (00 00 00 FF).  Each
block is written as nine sync bytes, the payload, and six
trailing sync bytes.  Relative block spacing from the QDF track
is preserved (the gaps are filled with FFh bytes, whose MFM
encoding is a transition every bit cell, as in the erased gaps
of a real capture; 00h filler would decode as a CRC-valid
all-zero block after each trailing sync run), because custom loaders time against the
header-to-data gap.  The absolute track offset of the first
block in a QDF is a file-format convention, not a physical
position, so the stream instead starts with a lead-in of the
length seen in real captures (about 3,100 byte-times before the
first sync run).  The tail is padded with filler to at least
the byte-time length of a full capture (about 68,000), so a
sparse disk still overwrites the rest of the track when the
raw file is written back.

Intervals are emitted at a nominal 26 units per MFM bit cell
(13 per half-cell), so the only values are 26, 39 and 52 -- the
1 / 1.5 / 2-cell clusters of a real capture, whose modal
interval is 25-26 units depending on disk speed.

Round trip: qdf -> raw -> qdf through qdc_raw_to_qdf.py
reproduces the input byte for byte when the input was produced
by that tool (nine sync bytes per block, zero gaps, spacing
preserved).  For a QDC-produced QDF the blocks and their
relative spacing survive; sync-run lengths and gap contents are
normalised.  Writing the result to a real QD with QDC has not
been verified on hardware.

Only the Python standard library is used.
"""

import argparse
import sys

QDF_HEADER = b"-QD format-"
SYNC = 0x16
SYNC_RUN = 9        # sync bytes written before each payload
TRAILING_SYNC = 6   # sync bytes written after each payload
LEAD_BYTES = 3072   # filler byte-times before the first block
TAIL_BYTES = 512    # filler byte-times after the last block
MIN_STREAM_BYTES = 68000  # pad the tail to a full capture length
HALF_CELL_UNITS = 13  # interval units per half bit-cell (26/cell)
MAX_PAYLOAD = 70000


def crc16(data):
    c = 0
    for x in data:
        c ^= x
        for _ in range(8):
            c = (c >> 1) ^ 0xA001 if c & 1 else c >> 1
    return c


def payload_length(track, start):
    """Length of the CRC-valid payload at track[start:], or None."""
    if start >= len(track) or track[start] in (0x00, SYNC):
        return None
    # Standard block: A5h, type, length lo/hi, body, CRC.  The
    # directory block (A5h, block count, CRC) does not fit this
    # shape; its CRC check fails here and the search below finds
    # its real 4-byte length.
    if track[start] == 0xA5 and start + 4 <= len(track) \
            and track[start + 1] != 0xFF:
        length = 4 + (track[start + 2] | (track[start + 3] << 8)) + 2
        end = start + length
        if end <= len(track) and \
                crc16(track[start:end - 2]) == \
                (track[end - 2] | (track[end - 1] << 8)):
            return length
    # Search for the smallest CRC-valid end followed by sync
    # bytes or a zero gap (or the end of the track).  The CRC is
    # maintained incrementally, so this is linear in the payload.
    c = 0
    limit = min(len(track) - 1, start + MAX_PAYLOAD)
    for k in range(start, limit):
        # c is the CRC of track[start:k]; a payload ending at
        # k + 2 stores it in track[k:k + 2].
        if k - start >= 2 and \
                (track[k] | (track[k + 1] << 8)) == c:
            after = track[k + 2:k + 4]
            if after in (b"\x16\x16", b"\x00\x00") or \
                    k + 2 >= len(track):
                return k - start + 2
        c ^= track[k]
        for _ in range(8):
            c = (c >> 1) ^ 0xA001 if c & 1 else c >> 1
    return None


def extract_blocks(track):
    """Recover (sync_offset, payload) for every CRC-valid block.

    Every sync run of two or more bytes is a candidate block
    start.  Runs inside a recovered payload are skipped by
    jumping past it; a trailing sync run is followed by a zero
    gap, so the candidate payload after it starts with 00h and
    is rejected.  Two-byte runs are accepted so that compact
    QDFs (two sync bytes around each block, no gaps) also parse.
    """
    blocks = []
    i = 0
    while i < len(track):
        if track[i] != SYNC:
            i += 1
            continue
        j = i
        while j < len(track) and track[j] == SYNC:
            j += 1
        if j - i >= 2:
            length = payload_length(track, j)
            if length is not None:
                blocks.append((i, track[j:j + length]))
                i = j + length
                continue
        i = j
    if not blocks:
        raise ValueError("no CRC-valid blocks found in QDF track")
    return blocks


def mfm_transitions(data):
    """Transition positions (half-cells) for MFM-encoded data.

    Bits are LSB first, as the Z80 SIO sends them.  A data slot
    carries a transition for a 1 bit; a clock slot carries one
    only between two consecutive 0 bits.
    """
    positions = []
    prev = 0
    slot = 0
    for byte in data:
        for j in range(8):
            bit = (byte >> j) & 1
            if prev == 0 and bit == 0:
                positions.append(slot)      # clock slot
            if bit:
                positions.append(slot + 1)  # data slot
            prev = bit
            slot += 2
    return positions


def convert(qdf):
    if len(qdf) < 16 or qdf[:len(QDF_HEADER)] != QDF_HEADER:
        raise ValueError("not a QDF image (bad header)")
    blocks = extract_blocks(qdf[16:])
    stream = bytearray(b"\xff" * LEAD_BYTES)
    placed = []
    for n, (offset, payload) in enumerate(blocks):
        stream += bytes([SYNC]) * SYNC_RUN
        stream += payload
        stream += bytes([SYNC]) * TRAILING_SYNC
        placed.append((offset, payload))
        if n + 1 < len(blocks):
            spacing = blocks[n + 1][0] - offset
            gap = spacing - SYNC_RUN - len(payload) - TRAILING_SYNC
            if gap > 0:
                stream += b"\xff" * gap
            # A negative gap (compact QDF with no room for the
            # sync runs written here) expands the spacing; the
            # blocks themselves are unaffected.
    stream += b"\xff" * TAIL_BYTES
    if len(stream) < MIN_STREAM_BYTES:
        stream += b"\xff" * (MIN_STREAM_BYTES - len(stream))
    # Shift by one bit cell so the first transition is one cell
    # into the capture, as in a real raw file, instead of at
    # interval 0 (which the format cannot express).
    positions = [p + 2 for p in mfm_transitions(stream)]
    intervals = bytearray()
    prev = 0
    for p in positions:
        intervals.append((p - prev) * HALF_CELL_UNITS)
        prev = p
    raw = b"\x00\x00\x00\x00\x05" + bytes(intervals) + \
        b"\x00\x00\x00\xff"
    return raw, placed


def main(argv=None):
    parser = argparse.ArgumentParser(
        description="Convert a .qdf QuickDisk image to a QDC "
                    ".raw flux capture.")
    parser.add_argument("input", help="input .qdf file")
    parser.add_argument("output", help="output .raw file")
    parser.add_argument("-v", "--verbose", action="store_true",
                        help="list the recovered blocks")
    args = parser.parse_args(argv)
    with open(args.input, "rb") as f:
        qdf = f.read()
    try:
        raw, placed = convert(qdf)
    except ValueError as e:
        print("error: %s" % e, file=sys.stderr)
        return 1
    with open(args.output, "wb") as f:
        f.write(raw)
    if args.verbose:
        for offset, payload in placed:
            print("track %5d  %6d bytes  %s" %
                  (offset, len(payload), payload[:8].hex(" ")))
        print("%d blocks, %d bytes written to %s" %
              (len(placed), len(raw), args.output))
    return 0


if __name__ == "__main__":
    sys.exit(main())
