#include "entropy.h"

#include "bootloader_random.h"

#include <stdbool.h>

void entropy_enable(void)
{
    static bool on;

    if (!on) {
        bootloader_random_enable();
        on = true;
    }
}
