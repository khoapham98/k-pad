/**
 * @file hid_ble.h
 * @brief BLE HID transport interface.
 */

#ifndef HID_BLE_H
#define HID_BLE_H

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
typedef void (*fp_keymap_update_write_callback_t)(const void * p_buf, uint16_t len);

/* ========================================================================== */
/* Public Functions                                                           */
/* ========================================================================== */

/**
 * @brief Send a HID input report to the connected central as a GATT notification.
 *
 * @param p_report Pointer to the HID report data.
 * @param report_size Size of the HID report data in bytes.
 * @return 0 on success, otherwise a negative error code.
 */
int hid_ble_send_report(const void * p_report, const uint16_t report_size);

/**
 * @brief Set the HID report descriptor.
 *
 * @param p_report_desc Pointer to the HID report descriptor data.
 * @param report_desc_size Size of the HID report descriptor data in bytes.
 * @return 0 on success, or -EINVAL if p_report_desc is NULL or size is zero.
 *
 * @note The descriptor data is referenced directly and is not copied.
 */
int hid_ble_set_report_descriptor(const uint8_t * p_report_desc,
                                  const uint16_t report_desc_size);

/**
 * @brief Register the callback for keymap update data received via BLE GATT.
 *
 * @param cb Callback to invoke when keymap update data is received via GATT.
 * @return 0 on success, or -EINVAL if cb is NULL.
 */
int hid_ble_register_keymap_update_callback(fp_keymap_update_write_callback_t cb);

#endif /* HID_BLE_H */
