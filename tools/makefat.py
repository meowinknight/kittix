# makefat.py - makes a disk image with one fat32 partition holding a folder's files in /pictures,
# so a vm can see your pictures (run-vm.bat uses it):  python tools/makefat.py pictures pictures.img
# files only (no subfolders); long names kept. nothing is installed or changed outside the image.
import os, struct, sys

src, out = sys.argv[1], sys.argv[2]
files = [f for f in sorted(os.listdir(src)) if os.path.isfile(os.path.join(src, f))]
data = [open(os.path.join(src, f), "rb").read() for f in files]

BPS, SPC, RES, NF, START = 512, 1, 32, 2, 2048          # 512-byte clusters keep the cluster count fat32-sized
need = sum((len(d) + BPS - 1) // BPS for d in data) + 64
clusters = max(70000, need + need // 8)
fsz = (clusters + 2) * 4 // BPS + 1
total = RES + NF * fsz + clusters * SPC                  # sectors in the partition
img = bytearray((START + total) * BPS)

mbr = bytearray(512)
mbr[446:462] = struct.pack("<BBBBBBBBII", 0, 0, 0, 0, 0x0C, 0, 0, 0, START, total)
mbr[510:512] = b"\x55\xaa"
img[0:512] = mbr

bs = bytearray(512)
bs[0:3] = b"\xeb\x58\x90"; bs[3:11] = b"MSWIN4.1"
struct.pack_into("<HBHBHHBHHHII", bs, 11, BPS, SPC, RES, NF, 0, 0, 0xF8, 0, 63, 255, START, total)
struct.pack_into("<IHHIHH", bs, 36, fsz, 0, 0, 2, 1, 6)
bs[64] = 0x80; bs[66] = 0x29; struct.pack_into("<I", bs, 67, 0x4B495458)
bs[71:82] = b"PICTURES   "; bs[82:90] = b"FAT32   "; bs[510:512] = b"\x55\xaa"
p0 = START * BPS
img[p0:p0 + 512] = bs

fat = [0x0FFFFFF8, 0x0FFFFFFF]
def alloc(nbytes):                                       # a chain of clusters: returns the first
    n = max(1, (nbytes + BPS * SPC - 1) // (BPS * SPC)); first = len(fat)
    fat.extend(range(first + 1, first + n)); fat.append(0x0FFFFFFF)
    return first, n
def clus_off(c): return p0 + (RES + NF * fsz + (c - 2) * SPC) * BPS

def short(i, name):                                      # unique 8.3 names: F0001.JPG
    ext = os.path.splitext(name)[1][1:].upper()[:3]
    return ("F%04d" % i).ljust(8).encode() + ext.ljust(3).encode()
def entries(name, sn, attr, clus, size):
    e = b""
    if name.upper().encode() != sn.rstrip(b" ").replace(b" ", b""):   # long name pieces, last first
        chk = 0
        for ch in sn: chk = (((chk & 1) << 7) + (chk >> 1) + ch) & 255
        u = name.encode("utf-16-le") + b"\0\0"
        u += b"\xff" * ((-len(u)) % 26)
        parts = [u[k:k + 26] for k in range(0, len(u), 26)]
        for k in range(len(parts), 0, -1):
            p = parts[k - 1]
            e += bytes([k | (0x40 if k == len(parts) else 0)]) + p[0:10] + bytes([0x0F, 0, chk]) + p[10:22] + b"\0\0" + p[22:26]
    return e + sn + struct.pack("<BBBHHHHHHHI", attr, 0, 0, 0, 0, 0, clus >> 16, 0, 0, clus & 0xFFFF, size)

root, _ = alloc(BPS)                                     # cluster 2
pics, _ = alloc(BPS * 64)
pdir = entries(".", b".          ", 0x10, pics, 0) + entries("..", b"..         ", 0x10, 0, 0)
for i, (f, d) in enumerate(zip(files, data)):
    c, n = alloc(len(d))
    for k in range(n): img[clus_off(c + k):clus_off(c + k) + BPS] = d[k * BPS:(k + 1) * BPS].ljust(BPS, b"\0")
    pdir += entries(f, short(i, f), 0x20, c, len(d))
rdir = entries("pictures", b"PICTURES   ", 0x10, pics, 0)
for k in range(0, len(pdir), BPS): img[clus_off(pics + k // BPS):clus_off(pics + k // BPS) + len(pdir[k:k + BPS])] = pdir[k:k + BPS]
img[clus_off(root):clus_off(root) + len(rdir)] = rdir
assert len(fat) <= clusters + 2 and len(pdir) <= BPS * 64
fb = struct.pack("<%dI" % len(fat), *fat)
for k in range(NF): o = p0 + (RES + k * fsz) * BPS; img[o:o + len(fb)] = fb
open(out, "wb").write(img)
print("%s: %d pictures, %d mb" % (out, len(files), len(img) >> 20))
