# inspects and deliberately damages a kittix storage disk image, for the storage tests (tests/README.md).
# only for throwaway images: it refuses anything that isn't a whole-disk kittix storage volume.
#   python tests/kfs_tool.py <image> show
#   python tests/kfs_tool.py <image> corrupt-newest      flip a payload byte in the newest save (crc fails)
#   python tests/kfs_tool.py <image> bad-header-newest   break the newest save's header magic
#   python tests/kfs_tool.py <image> bad-record-newest   a folder name with '/', crc recomputed (crc ok, structure not)
#   python tests/kfs_tool.py <image> corrupt-both        damage both saves
#   python tests/kfs_tool.py <image> torn-older          what a power cut mid-save leaves: the older slot (the one a
#                                                        save writes into) half overwritten, its header unchanged
#   python tests/kfs_tool.py <image> bad-super           an unknown storage version in the superblock
import struct, sys, zlib

B = 4096
path, op = sys.argv[1], sys.argv[2]
f = open(path, "r+b")


def rd(blk, n=1):
    f.seek(blk * B); return f.read(n * B)


def wr(blk, data):
    f.seek(blk * B); f.write(data)


sb = rd(0)
if sb[:8] != b"KITTIXFS":
    sys.exit("not a whole-disk kittix storage image")
ver, slot_blocks = struct.unpack_from("<II", sb, 8)
base = lambda s: 1 + s * slot_blocks
hdr = [struct.unpack_from("<IIII", rd(base(s)), 0) for s in (0, 1)]
valid = [h[0] == 0x544C534B and h[1] > 0 for h in hdr]
newest = max((s for s in (0, 1) if valid[s]), key=lambda s: hdr[s][1], default=None)

if op == "show":
    print(f"version {ver}, slot size {slot_blocks} blocks")
    for s in (0, 1):
        m, g, n, c = hdr[s]
        good = valid[s] and zlib.crc32(rd(base(s) + 1, (n + B - 1) // B)[:n]) & 0xFFFFFFFF == c
        print(f"slot {s}: {'header ok' if valid[s] else 'empty/invalid'}, data {'ok' if good else 'DAMAGED'}, generation {g}, length {n}" + ("  <- newest" if s == newest else ""))
    sys.exit()
if op == "bad-super":
    wr(0, sb[:8] + struct.pack("<I", 99) + sb[12:]); print("superblock version set to 99"); sys.exit()
if newest is None:
    sys.exit("no valid save to damage")


def flip(s):
    m, g, n, c = hdr[s]
    blk = base(s) + 1 + (n // 2) // B
    d = bytearray(rd(blk)); d[(n // 2) % B] ^= 0xFF; wr(blk, bytes(d))
    print(f"slot {s}: flipped a byte in the middle of the payload")


if op == "corrupt-newest":
    flip(newest)
elif op == "torn-older":
    s = 1 - newest
    m, g, n, c = hdr[s]
    half = ((n + B - 1) // B) // 2
    wr(base(s) + 1, bytes(range(256)) * (half * B // 256))
    print(f"slot {s} (older): first {half} blocks overwritten as if a save was cut off")
elif op == "corrupt-both":
    for s in (0, 1):
        if valid[s]: flip(s)
elif op == "bad-header-newest":
    d = bytearray(rd(base(newest))); d[0] ^= 0xFF; wr(base(newest), bytes(d)); print(f"slot {newest}: header magic broken")
elif op == "bad-record-newest":
    m, g, n, c = hdr[newest]
    nblk = (n + B - 1) // B
    pay = bytearray(rd(base(newest) + 1, nblk)[:n])
    i = pay.find(b"\x01\x01\x01\x00etc\x00")          # the /etc folder record: depth 1, folder, system
    if i < 0: sys.exit("no /etc record found")
    pay[i + 5] = ord("/")                              # "e/c": not a valid name
    crc = zlib.crc32(bytes(pay)) & 0xFFFFFFFF
    wr(base(newest) + 1, bytes(pay) + bytes(nblk * B - n))
    h = bytearray(rd(base(newest))); struct.pack_into("<I", h, 12, crc); wr(base(newest), bytes(h))
    print(f"slot {newest}: /etc renamed to e/c, crc recomputed ({crc:08x})")
else:
    sys.exit("unknown operation")
