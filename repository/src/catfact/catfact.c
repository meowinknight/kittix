// prints a random line of /usr/share/catfacts/facts.txt (from the catfacts package)
#include "kittix.h"

static char facts[16384];

int main(int argc, char** argv) {
    (void)argc; (void)argv;
    int n = readfile("/usr/share/catfacts/facts.txt", facts, sizeof facts - 1);
    if (n <= 0) { print("catfact: no facts found (sudo pkg install catfacts)\n"); return 1; }
    facts[n] = 0;
    int lines = 0;
    for (int i = 0; i < n; i++) if (facts[i] == '\n') lines++;
    if (!lines) lines = 1;
    int pick = (random() & 0x7FFFFFFF) % lines, at = 0;
    for (int i = 0; i < n && pick; i++) if (facts[i] == '\n') { pick--; at = i + 1; }
    int e = at;
    while (e < n && facts[e] != '\n') e++;
    print("did you know? ");
    write(facts + at, e - at);
    print("\n");
    return 0;
}
