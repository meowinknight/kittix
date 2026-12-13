# kittix package format and repository (specification)

this is what `pkg` (`src/pkg.c`) accepts. the source code is the reference; this page says the same in words.

## .kpkg, format 1

a text header, one blank line, then the bytes of every file back to back, in the order the header lists them.

```
KPKG 1
name=hello                  a-z 0-9 - + . _ , 1 to 31 characters
version=1.2                 numbers and dots; parts compare as numbers (1.10 > 1.9)
desc=prints a greeting      one line, up to 200 characters
arch=i686                   i686 (has programs) or any (data only)
maintainer=someone
depends=libfoo bar          optional: packages that must be installed too
optdepends=baz              optional: suggested, never required
file=/usr/bin/hello 1234 <sha-256 of those 1234 bytes, 64 hex digits>
file=/usr/share/hello/readme.txt 80 <sha-256>

<1234 bytes of /usr/bin/hello><80 bytes of readme.txt>
```

rules, all checked before anything is written:

- the first line is exactly `KPKG 1`; unknown keys are ignored
- every `file=` path starts with `/usr/`, has no `..`, `.` or empty parts, and is at most 127 characters
- at most 256 files; the bytes after the header add up to exactly the listed lengths
- every file's sha-256 matches
- `arch` is `i686` or `any`
- every `depends` is installed or can be installed; cycles are refused
- no file belongs to another package, replaces an existing file nobody owns, takes the name of a
  built-in command, or is used as both a file and a folder
- there is enough memory and room in kittix storage

an install writes every file, then the database entry; if anything fails part way, every file goes back
to how it was. nothing reaches the disk until the save at the end.

## the database

`/var/lib/pkg/<name>`: the header lines above, plus `installed=` (seconds since 1970), `origin=`
(`repo` or the file it came from) and `reason=dependency` for packages that were only installed because
another needed them.
downloads are kept in `/var/cache/pkg/` until `pkg clean`.

## the repository

`/etc/pkg.conf` holds `repo=<https address>`. the repository is a folder with:

- `repo.db`: a first line `KREPO 1` and `generated=<seconds since 1970>`, then for each package a
  block of `name=`, `version=`, `desc=`, `arch=`, `depends=`, `file=packages/<name>-<version>.kpkg`,
  `size=` and `sha256=`, then a last line
  `sig=<128 hex digits>`: an ecdsa p-256 signature (raw r and s) of every byte before that line,
  by the kittix repository key. the public key is built into `src/pkg.c`.
- `packages/`: the `.kpkg` files.

`pkg refresh` downloads `repo.db` over https (certificates checked, no redirect to http) and only keeps
it if the signature is valid; otherwise the previous list stays. `pkg install` downloads the package the
list names and refuses it unless its size and sha-256 are exactly the listed ones.

## making packages

- inside kittix: `pkg make <name> <version> <file> [description]` packs one program (to `/usr/bin`) or
  data file (to `/usr/share`) into `<name>-<version>.kpkg`.
- for the repository: a folder `repository/src/<name>/` with `PKGINFO` (`version=`, `desc=`,
  `depends=`, `optdepends=`), `<name>.c` and/or `share/`, and optionally `<name>.desktop`;
  `python build.py --repo` builds and signs them (see README, "publishing packages").
