#include "host_status.h"

#include <stdint.h>

extern int32_t ink_drop(int32_t X);

int main(void)
{
    return ink_drop(5) == 66 && ink_drop(12) == 143 ? InkHostSuccess : InkHostValueMismatch;
}
