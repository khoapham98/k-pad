/**
 * @file ble.h
 * @brief BLE core interface
 */

#ifndef _BLE_H_
#define _BLE_H_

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

#endif /* _BLE_H_ */
