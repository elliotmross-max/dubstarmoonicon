/* Prints the module's chain_params, for tests/check_remote_ui.py. */
#include <stdio.h>
#include "suborg_meta.h"

int main(void)
{
    (void)SUBORG_UI_HIERARCHY;
    fputs(SUBORG_CHAIN_PARAMS, stdout);
    return 0;
}
