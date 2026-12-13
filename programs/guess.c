// guess the number: kittix picks 1..100, you guess, it says higher or lower
#include "kittix.h"

int main(int argc, char** argv) {
    (void)argc; (void)argv;
    int secret = random() % 100 + 1, tries = 0;
    char line[16];
    print("i'm thinking of a number from 1 to 100.\n");
    for (;;) {
        print("your guess: ");
        if (!readline(line, sizeof line)) continue;
        int g = atoi(line);
        tries++;
        if (g < secret) print("higher!\n");
        else if (g > secret) print("lower!\n");
        else break;
    }
    print("yes, ");
    print_int(secret);
    print("! you got it in ");
    print_int(tries);
    print(tries == 1 ? " try.\n" : " tries.\n");
    return 0;
}
