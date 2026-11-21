/**
 * @file hid.h
 * @brief HID subsystem interface.
 */

#ifndef HID_H
#define HID_H

/* ========================================================================== */
/* Includes                                                                   */
/* ========================================================================== */
#include <stdint.h>
#include <zephyr/toolchain.h>

/* ========================================================================== */
/* Macros                                                                     */
/* ========================================================================== */

/* Size of a HID keyboard input report */
#define HID_INPUT_REPORT_SIZE_BYTES     (8U)

/* Reserved byte of the input report */
#define HID_RESERVED_BYTE               (0x00U)

/* HID transport identifiers used for compile-time selection */
#define HID_TRANSPORT_BLE               (0U)
#define HID_TRANSPORT_USB               (1U)

/* Default HID transport selected at build time */
#define HID_DEFAULT_TRANSPORT           (HID_TRANSPORT_BLE)

/* ========================================================================== */
/*  Type Definitions                                                          */
/* ========================================================================== */

/**
 * @brief HID keyboard input report sent to the host (8 bytes).
 *        The report layout follows the HID boot keyboard format.
 */
typedef struct __packed
{
    uint8_t modifiers;      // HID modifier bitmask
    uint8_t reserved;       // Reserved report byte, always 0
    uint8_t keycodes[6];    // Up to six simultaneous HID keycodes, 0 = no key
} st_hid_input_report_t;

BUILD_ASSERT(
    HID_INPUT_REPORT_SIZE_BYTES == sizeof(st_hid_input_report_t),
    "st_hid_input_report_t size does not match HID_INPUT_REPORT_SIZE_BYTES"
);

/**
 * @brief Callback for receiving keymap update data.
 *
 * @param p_buf Pointer to the received update data.
 * @param len Size of the received data in bytes.
 */
typedef void (*fp_keymap_update_callback_t)(const void * p_buf, uint16_t len);

/* ========================================================================== */
/* Public Functions                                                           */
/* ========================================================================== */

/**
 * @brief Get the currently active HID transport.
 *
 * @return Active transport, either HID_TRANSPORT_BLE or HID_TRANSPORT_USB.
 */
uint8_t hid_get_current_transport(void);

/**
 * @brief Send a HID input report through the selected transport.
 *
 * @param report HID input report to send.
 * @return 0 on success, otherwise a negative error code.
 *
 * @note A release (empty) report is sent automatically after the requested
 *       report. No separate release report is required.
 */
int hid_send_report(const st_hid_input_report_t report);

/**
 * @brief Register the callback for keymap update data received from the host.
 *
 * @param cb Callback to invoke when keymap update data is received.
 * @return 0 on success, otherwise a negative error code.
 */
int hid_register_keymap_callback(fp_keymap_update_callback_t cb);

/**
 * @brief Set up the selected HID transport and set the HID report descriptor.
 *
 * @return 0 on success, otherwise a negative error code.
 */
int hid_setup(void);

#endif /* HID_H */
