// crash: tries to break kittix, to show the memory protection stopping it.
//   crash          writes over the kernel (at 16 mb)
//   crash ports    turns off interrupts, which only the kernel may do
//   crash zero     divides by zero
#include "kittix.h"

int main(int argc, char** argv) {
    if (argc > 1 && strcmp(argv[1], "ports") == 0) { print("turning off interrupts...\n"); __asm__ volatile("cli"); }
    else if (argc > 1 && strcmp(argv[1], "zero") == 0) { volatile int z = 0; print("dividing by zero...\n"); print_int(10 / z); }
    else { print("writing over the kernel...\n"); *(volatile int*)0x01000000 = 0; }
    print("...it worked?! the protection is broken.\n");
    return 1;
}
