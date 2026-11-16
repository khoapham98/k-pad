/**
 * @file ble.h
 * @brief BLE core interface
 */

#ifndef BLE_H
#define BLE_H

/* ========================================================================== */
/* Includes                                                                   */
/* ========================================================================== */
#include <zephyr/bluetooth/gap.h>

/* ========================================================================== */
/* Public Functions                                                           */
/* ========================================================================== */

/**
 * @brief Initialize Bluetooth and register BLE callbacks.
 *
 * @return 0 on success, or a negative error code on failure.
 */
int ble_init(void);

#endif /* BLE_H */
