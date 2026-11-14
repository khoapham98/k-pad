/**
 * @file hid_ble.h
 * @brief BLE HID transport interface
 */

#ifndef _HID_BLE_H_
#define _HID_BLE_H_

/* ========================================================================== */
/* Includes                                                                   */
/* ========================================================================== */
#include <stdint.h>

/* ========================================================================== */
/* Type Definitions                                                           */
/* ========================================================================== */

/**
 * @brief Callback for handling keymap update data received from a transport.
 *
 * @param p_buf Buffer containing the keymap update packet.
 * @param len Length of the received data.
 */
typedef void (* fp_keymap_update_write_callback_t)(const void * p_buf, uint16_t len);

/* ========================================================================== */
/* Public Functions                                                           */
/* ========================================================================== */

/**
 * @brief Send a HID input report to the central as a notification.
 *
 * @param p_report Pointer to the HID report data.
 * @param report_size Size of the HID report data in bytes.
 */
void hid_ble_send_report(const void * p_report, uint16_t report_size);

/**
 * @brief Set the HID report descriptor.
 *
 * @param p_data Pointer to the HID report descriptor data.
 * @param size Size of the HID report descriptor data in bytes.
 *
 * @return 0 on success, otherwise a negative error code.
 */
int hid_ble_set_report_descriptor(const uint8_t * p_data, uint16_t size);

/**
 * @brief Register the callback for HID keymap update writes.
 *
 * @param cb Callback to invoke when keymap update data is received.
 */
void hid_ble_keymap_update_register(fp_keymap_update_write_callback_t cb);

#endif /* _HID_BLE_H_ */
