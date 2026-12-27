/**
 * @file main.c
 * @brief Application entry point.
 */

/* ========================================================================== */
/* Includes                                                                   */
/* ========================================================================== */
#include <zephyr/logging/log.h>
#include "dfu/dfu.h"

LOG_MODULE_REGISTER(main, LOG_LEVEL_INF);

/* ========================================================================== */
/* Public Functions                                                           */
/* ========================================================================== */
int main(void)
{
    (void)dfu_init();

    return 0;
}
