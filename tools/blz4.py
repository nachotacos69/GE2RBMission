#!/usr/bin/env python3
"""GE2 RAGE BURST blz4 container reader/writer (zlib blocks, rotated order)."""
import hashlib
import struct
import zlib

MAGIC = b'blz4'
HEADER_SIZE = 32
BLOCK_SIZE = 0x10000


def is_blz4(data):
    return len(data) >= HEADER_SIZE and data[:4] == MAGIC


def decode(raw, expected=None):
    if not is_blz4(raw):
        raise ValueError('invalid blz4 signature')
    size = struct.unpack_from('<i', raw, 4)[0]
    if size <= 0 or (expected is not None and size != expected):
        raise ValueError(f'invalid blz4 expanded size {size}')
    chunks, pos = [], HEADER_SIZE
    while pos < len(raw):
        if pos + 2 > len(raw):
            raise ValueError('truncated blz4 block length')
        length = struct.unpack_from('<H', raw, pos)[0]
        pos += 2
        if not length or pos + length > len(raw):
            raise ValueError('invalid blz4 block length')
        chunks.append(raw[pos:pos + length])
        pos += length
    if not chunks:
        raise ValueError('blz4 has no chunks')
    out = bytearray()
    for index in range(1, len(chunks) + 1):
        out += zlib.decompress(chunks[index % len(chunks)])
    if len(out) != size:
        raise ValueError(f'blz4 expanded {len(out)} bytes, expected {size}')
    if hashlib.md5(out).digest() != raw[16:32]:
        raise ValueError('blz4 MD5 mismatch')
    return bytes(out)


def encode(data):
    if not data:
        raise ValueError('cannot encode empty blz4 data')
    first = len(data) % BLOCK_SIZE or BLOCK_SIZE
    count = (len(data) - first) // BLOCK_SIZE + 1
    def inflate(part):
        packed = zlib.compress(part, 9)
        if len(packed) > 0xffff:
            raise ValueError('blz4 chunk exceeds 16-bit length')
        return struct.pack('<H', len(packed)) + packed
    chunks = []
    if count == 1:
        chunks.append(inflate(data))
    else:
        start = first + (count - 2) * BLOCK_SIZE
        chunks.append(inflate(data[start:]))
        chunks.append(inflate(data[:first]))
        for index in range(1, count - 1):
            at = first + (index - 1) * BLOCK_SIZE
            chunks.append(inflate(data[at:at + BLOCK_SIZE]))
    return MAGIC + struct.pack('<i', len(data)) + bytes(8) + hashlib.md5(data).digest() + b''.join(chunks)
