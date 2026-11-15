/*
 * PROJECT:     TimeOS
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * FILE:        tests/linux-abi/l8_lib.c
 * PURPOSE:     Shared libraries for the dynamic linking test (l8_prog.c).
 *
 * Built twice by run.sh:
 *   -DL8_LIB_A  libl8a.so, a DT_NEEDED library of l8prog (found by RUNPATH)
 *   -DL8_LIB_B  libl8b.so, opened with dlopen
 * Each has a constructor, a thread-local variable and a function.
 */

#ifdef L8_LIB_A
int l8a_constructed;
__thread int l8a_tls = 11;

__attribute__((constructor)) static void l8a_init(void)
{
    l8a_constructed = 1234;
}

int l8a_add(int a, int b)
{
    return a + b + l8a_tls;
}
#endif

#ifdef L8_LIB_B
static int constructed;
__thread long l8b_tls[4] = { 21, 22, 23, 24 };

__attribute__((constructor)) static void l8b_init(void)
{
    constructed = 77;
}

long l8b_value(void)
{
    l8b_tls[1] += 100;
    return constructed + l8b_tls[1];
}
#endif
