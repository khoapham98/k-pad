/**
 * @file ble.h
 * @brief BLE core interface.
 */

#ifndef BLE_H
#define BLE_H

/* ========================================================================== */
/* Public Functions                                                           */
/* ========================================================================== */

/**
 * @brief Queue removal of all stored BLE bonds.
 *
 * @return 0 when the unpair request is queued, or a negative error code.
 */
int ble_unpair(void);

/**
 * @brief Initialize Bluetooth and register BLE callbacks.
 *
 * @return 0 on success, or a negative error code on failure.
 */
int ble_init(void);

#endif /* BLE_H */
