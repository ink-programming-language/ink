#include <stdint.h>
#include <stdio.h>

void ink_test_log(int32_t Value)
{
    printf("%d\n", (int)Value);
    fflush(stdout);
}

int main(void)
{
    ink_test_log(3);
    return 0;
}
