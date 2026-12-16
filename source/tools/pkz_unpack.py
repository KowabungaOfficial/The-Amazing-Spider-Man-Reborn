# Unpacks Beenox Goliath .pkz archives (The Amazing Spider-Man, 2012).
# Header: magic 0xBABEB1B0, sector size, first data offset, max chunk, chunk count, packed size, unpacked size,
# <count> cumulative unpacked chunk ends, then a 32 KB block -> chunk map. Chunk i is a sync-flushed
# zlib stream filling sector i after the header (no final block), so it is read only until its unpacked size is reached.
import struct, zlib, sys
def _chunk(d, pos, sec, want, step):
    z = zlib.decompressobj(); got = bytearray(); k = pos
    while len(got) < want and k < pos + sec:
        got += z.decompress(d[k:k + step]); k += step
    return bytes(got[:want])
def unpack(path):
    d = open(path, 'rb').read()
    magic, sec, start, maxchunk, n, psize, usize = struct.unpack_from('<7I', d, 0)
    assert magic == 0xBABEB1B0, hex(magic)
    ends = struct.unpack_from('<%dI' % n, d, 28)
    out = bytearray(); prev = 0
    for i, e in enumerate(ends):
        want = e - prev; pos = start + i * sec
        try: c = _chunk(d, pos, sec, want, 512)
        except zlib.error: c = _chunk(d, pos, sec, want, 1)
        if len(c) != want: raise ValueError('chunk %d short' % i)
        out += c; prev = e
    return bytes(out)
if __name__ == '__main__':
    o = unpack(sys.argv[1]); open(sys.argv[2], 'wb').write(o); print(len(o))
