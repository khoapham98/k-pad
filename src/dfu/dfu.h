/**
 * @file dfu.h
 * @brief DFU image management interface.
 */

#ifndef DFU_H
#define DFU_H

/* ========================================================================== */
/* Includes                                                                   */
/* ========================================================================== */
#include <stdbool.h>

/* ========================================================================== */
/* Type Definitions                                                           */
/* ========================================================================== */

/**
 * @brief Boot initialization events used to confirm a test DFU image.
 */
typedef enum
{
    DFU_BOOT_EVENT_KBD_THREAD_INITIALIZED    = BIT(0), // KBD thread initialization completed
    DFU_BOOT_EVENT_KEYMAP_THREAD_INITIALIZED = BIT(1)  // Keymap thread initialization completed
} e_dfu_boot_event_t;

/* ========================================================================== */
/* Public Functions                                                           */
/* ========================================================================== */

/**
 * @brief Post a boot initialization event for DFU image confirmation.
 *
 * @param event Boot initialization event to post.
 */
void dfu_boot_event_post(const e_dfu_boot_event_t event);

/**
 * @brief Check whether a DFU operation is currently in progress.
 *
 * @return true if DFU is in progress, otherwise false.
 */
bool is_dfu_in_progress(void);

/**
 * @brief Initialize the DFU image management subsystem.
 *
 * @return 0 when initialization completes.
 */
int dfu_init(void);

#endif /* DFU_H */
