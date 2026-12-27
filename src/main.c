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
/* Private Macros                                                             */
/* ========================================================================== */
#define PRV_KPAD_FW_VERSION_MAJOR        (1U)
#define PRV_KPAD_FW_VERSION_MINOR        (0U)
#define PRV_KPAD_FW_VERSION_PATCH        (0U)

/* ========================================================================== */
/* Public Functions                                                           */
/* ========================================================================== */
int main(void)
{
    LOG_INF("K-Pad firmware v%u.%u.%u",
            PRV_KPAD_FW_VERSION_MAJOR,
            PRV_KPAD_FW_VERSION_MINOR,
            PRV_KPAD_FW_VERSION_PATCH);

    LOG_INF("Build date: %s, time: %s", __DATE__, __TIME__);

    (void)dfu_init();

    return 0;
}
