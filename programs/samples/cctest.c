// cc's own test: compile and run it (cc cctest.c, ./cctest) to check the compiler. it prints
// "all ok" or the number of every check that went wrong.
#include "kittix.h"

int fails;
int g = 5;
int garr[4] = { 10, 20, 30, 40 };
char gstr[] = "abc";
char* names[] = { "zero", "one", "two" };
int zeroed[100];
enum { RED, GREEN = 5, BLUE };
struct pt { char tag; int x, y; struct pt* next; char name[6]; };
struct pt pts[3];

void check(int n, int ok) { if (!ok) { print("FAIL "); print_int(n); print("\n"); fails++; } }
int add3(int a, int b, int c) { return a * 100 + b * 10 + c; }
int fact(int n) { return n <= 1 ? 1 : n * fact(n - 1); }
void bump(int* p) { *p = *p + 1; }
int later(int x);
int counter() { static int n = 0; static int sq[] = { 0, 1, 4, 9 }; n++; return n * 10 + sq[n]; }

int main() {
    int a = 7, b = 2, i, s;
    char c = 200;
    int arr[5];
    char buf[8];
    int* p;
    char* q;
    check(1, a + b == 9 && a - b == 5 && a * b == 14 && a / b == 3 && a % b == 1);
    check(2, -a / b == -3 && -a % b == -1);
    check(3, (a << 2) == 28 && (a >> 1) == 3 && (-8 >> 1) == -4);
    check(4, (a & 3) == 3 && (a | 8) == 15 && (a ^ 5) == 2 && ~0 == -1);
    check(5, (a < b) == 0 && (a > b) == 1 && (a <= 7) == 1 && (a >= 8) == 0 && (a != b) == 1);
    check(6, (0 && 1) == 0 && (0 || 5) == 1 && !0 == 1 && !3 == 0);
    check(7, (a > 3 ? 11 : 22) == 11 && (a < 3 ? 11 : 22) == 22);
    s = 0; for (i = 0; i < 10; i++) { if (i == 3) continue; if (i == 8) break; s += i; }
    check(8, s == 25);
    s = 0; i = 0; while (i < 5) s += i++;
    check(9, s == 10 && i == 5);
    s = 0; do { s++; } while (s < 3);
    check(10, s == 3);
    for (i = 0; i < 5; i++) arr[i] = i * i;
    check(11, arr[3] == 9 && *(arr + 4) == 16);
    p = arr; p++; p += 2;
    check(12, *p == 9 && p - arr == 3 && p[-1] == 4);
    check(13, c == -56);                               // char is signed
    q = buf; *q++ = 'h'; *q++ = 'i'; *q = 0;
    check(14, strlen(buf) == 2 && buf[1] == 'i');
    check(15, g == 5 && garr[2] == 30 && gstr[1] == 'b' && strcmp(names[2], "two") == 0);
    check(16, zeroed[99] == 0 && sizeof(int) == 4 && sizeof(garr) == 16 && sizeof(char) == 1);
    check(17, add3(1, 2, 3) == 123 && fact(6) == 720 && later(4) == 16);
    bump(&a);
    check(18, a == 8);
    a = 5; a *= 3; a -= 1; a <<= 1; a |= 1; a %= 10;
    check(19, a == 9);
    i = 3; check(20, i++ == 3 && i == 4 && ++i == 5 && i-- == 5 && --i == 3);
    check(21, 0x10 == 16 && 'A' == 65 && '\n' == 10 && "xy"[1] == 'y');
    q = (char*)arr;
    check(22, q[4] == 1);                              // casts change pointer steps
    struct pt* t = &pts[1];
    t->x = 3; t->y = 4; pts[2].x = 9; t->next = &pts[2]; t->name[1] = 'k';
    check(23, sizeof(struct pt) == 24 && pts[1].y == 4 && t->next->x == 9 && pts[1].name[1] == 'k');
    check(24, t - pts == 1 && (t + 1)->x == 9 && (&pts[2] - &pts[0]) == 2);
    check(25, RED == 0 && GREEN == 5 && BLUE == 6 && sizeof zeroed == 400);
    check(26, counter() == 11 && counter() == 24);
    if (fails) { print_int(fails); print(" checks failed\n"); return 1; }
    print("all ok\n");
    return 0;
}

int later(int x) { return x * x; }
