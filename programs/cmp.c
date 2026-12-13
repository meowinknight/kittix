// cmp: are two files the same? `cmp a b` prints "same" or the first byte where they differ.
// used to check the compiler: cc builds cc1 from cc.c, cc1 builds cc2, and cc1 and cc2 must match.
#include "kittix.h"

static char a[65536], b[65536];

int main(int argc, char** argv) {
    if (argc < 3) { print("usage: cmp file1 file2\n"); return 2; }
    int na = readfile(argv[1], a, sizeof a - 1), nb = readfile(argv[2], b, sizeof b - 1);
    if (na < 0 || nb < 0) { print("cmp: can't read "); print(na < 0 ? argv[1] : argv[2]); print("\n"); return 2; }
    int i = 0;
    while (i < na && i < nb && a[i] == b[i]) i++;
    if (i == na && i == nb) { print("same ("); print_int(na); print(" bytes)\n"); return 0; }
    print("different at byte "); print_int(i);
    print(" ("); print_int(na); print(" and "); print_int(nb); print(" bytes)\n");
    return 1;
}
