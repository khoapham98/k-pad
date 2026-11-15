/**
 * @file keymap.h
 * @brief Provide an interface for retrieving keymap reports.
 */

#ifndef _KEYMAP_H_
#define _KEYMAP_H_

/* ========================================================================== */
/* Includes                                                                   */
/* ========================================================================== */
#include <stdint.h>
#include "hid/hid.h"

/* ========================================================================== */
/* Public Functions                                                           */
/* ========================================================================== */

/**
 * @brief Get the HID report assigned to a key.
 *
 * @param key_id ID of the key whose report is requested.
 * @param timeout_ms Maximum time to wait for the keymap mutex, in milliseconds (0-255 ms).
 * @param p_report Pointer to receive the HID report.
 * @return 0 on success, otherwise a negative error code.
 */
int get_hid_report(uint8_t key_id, uint8_t timeout_ms, st_hid_input_report_t * p_report);

#endif /* _KEYMAP_H_ */
