# adds hand-made broken packages to tests/repo (run by `python build.py --repo`, after it builds the normal ones)
# and signs the index again. every case is a correctly signed index entry whose package is bad in one
# way, so the test shows pkg's own checks catching it, not just the signature. see tests/README.md.
import hashlib, sys
from pathlib import Path
sys.path.insert(0, str(Path(__file__).parent))
import ecdsa_p256

root = Path("tests/repo")
key = int((Path.home() / ".kittix" / "repo-signing-key.txt").read_text().strip(), 16)


def kpkg(name, files, arch="any", lens=None, sums=None):
    head = f"KPKG 1\nname={name}\nversion=1.0\ndesc=test\narch={arch}\nmaintainer=tests\ndepends=\noptdepends=\n"
    for i, (p, b) in enumerate(files):
        n = lens[i] if lens else len(b)
        h = sums[i] if sums else hashlib.sha256(b).hexdigest()
        head += f"file={p} {n} {h}\n"
    return (head + "\n").encode() + b"".join(b for _, b in files)


cases = {   # name: (description, package bytes, size the index claims or None, arch for the index)
    "evil":      ("test: a file path that climbs out of /usr", kpkg("evil", [("/usr/bin/../../etc/passwd", b"x")]), None, "any"),
    "evil2":     ("test: a file outside /usr", kpkg("evil2", [("/etc/evil2", b"x")]), None, "any"),
    "wrongarch": ("test: built for another cpu", kpkg("wrongarch", [("/usr/share/wrongarch/a", b"x")], arch="arm"), None, "arm"),
    "toobig":    ("test: claims a 2 gb file", kpkg("toobig", [("/usr/share/toobig/a", b"x")], lens=[2000000000]), None, "any"),
    "badsum":    ("test: a file whose checksum is wrong", kpkg("badsum", [("/usr/share/badsum/a", b"x")], sums=["00" * 32]), None, "any"),
    "rollback":  ("test: second file can't be written (its folder is the first file)",
                  kpkg("rollback", [("/usr/share/rollback/a", b"first"), ("/usr/share/rollback/a/b", b"second")]), None, "any"),
    "notkpkg":   ("test: not a package at all", b"<html>this is a web page, not a package</html>\n", None, "any"),
    "cut":       ("test: the download is shorter than the index says", kpkg("cut", [("/usr/share/cut/a", b"x" * 1000)]), 1500, "any"),
}

db = (root / "repo.db").read_bytes()
db = db[:db.rindex(b"\nsig=")]                        # the signed part, without the old signature
for name, (desc, data, size, arch) in cases.items():
    fn = f"{name}-1.0.kpkg"
    (root / "packages" / fn).write_bytes(data)
    db += (f"\nname={name}\nversion=1.0\ndesc={desc}\narch={arch}\ndepends=\nfile=packages/{fn}\n"
           f"size={size or len(data)}\nsha256={hashlib.sha256(data).hexdigest()}\n").encode()
sig = ecdsa_p256.sign(key, db)
(root / "repo.db").write_bytes(db + b"\nsig=" + sig.hex().encode() + b"\n")
print(f"tests/repo: {len(cases)} broken packages added, index signed again")
