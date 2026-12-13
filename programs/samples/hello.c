// compile me inside kittix:   cc hello.c   then run   ./hello you there
#include "kittix.h"

int main(int argc, char** argv) {
    int i;
    print("hello from a program compiled inside kittix!\n");
    for (i = 1; i < argc; i++) {
        print("  word ");
        print_int(i);
        print(": ");
        print(argv[i]);
        print("\n");
    }
    return 0;
}
