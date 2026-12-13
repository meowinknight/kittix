// the smallest program: greets you and shows the words it was started with
#include "kittix.h"

int main(int argc, char** argv) {
    print("hello from a real kittix program!\n");
    if (argc > 1) {
        print("you gave me:");
        for (int i = 1; i < argc; i++) { print(" "); print(argv[i]); }
        print("\n");
    }
    return 0;
}
