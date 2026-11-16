/**
 * @file hid.c
 * @brief HID subsystem implementation.
 */

/* ========================================================================== */
/* Includes                                                                   */
/* ========================================================================== */
#include <stddef.h>
#include <stdint.h>
#include <errno.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include "ble/ble.h"
#include "hid/hid_ble.h"
#include "hid/hid.h"

LOG_MODULE_REGISTER(hid, LOG_LEVEL_DBG);

/* ========================================================================== */
/* Private Macros                                                             */
/* ========================================================================== */

/* HID transport identifiers used for compile-time selection */
#define PRV_HID_TRANSPORT_BLE       (0U)
#define PRV_HID_TRANSPORT_USB       (1U)

/* Default HID transport selected at build time */
#define PRV_HID_DEFAULT_TRANSPORT   (PRV_HID_TRANSPORT_BLE)

/* ========================================================================== */
/* Private Type Definitions                                                   */
/* ========================================================================== */

/**
 * @brief HID transport API table implemented by each transport backend.
 *
 * The HID subsystem uses this table to communicate with transport
 * backends without depending on their internal implementations.
 */
typedef struct
{
    /**
     * @brief Initialize the HID implementation.
     *
     * @return 0 on success, otherwise a negative error code.
     */
    int (*init)(void);

    /**
     * @brief Set the HID report descriptor.
     *
     * @param p_report_desc Pointer to the HID report descriptor data.
     * @param report_desc_size Size of the HID report descriptor data in bytes.
     * @return 0 on success, otherwise a negative error code.
     *
     * @note The descriptor data is referenced directly and is not copied.
     */
    int (*set_report_descriptor)(const uint8_t * p_report_desc,
                                 const uint16_t report_desc_size);

    /**
     * @brief Send a HID report.
     *
     * @param p_report Pointer to the HID report data.
     * @param report_size Size of the HID report data in bytes.
     * @return 0 on success, otherwise a negative error code.
     */
    int (*send_report)(const void * p_report, const uint16_t report_size);
} st_hid_api_t;

/**
 * @brief HID subsystem state, including the selected transport and its API.
 */
typedef struct
{
    uint8_t              transport;  // Selected HID transport
    const st_hid_api_t * p_api;      // API table of the selected transport
} st_hid_t;

/* ========================================================================== */
/* Private Variables                                                          */
/* ========================================================================== */

/* HID report descriptor data */
static const uint8_t s_hid_report_descriptor[] =
{
    0x05, 0x01,     // Usage Page (Generic Desktop)
    0x09, 0x06,     // Usage (Keyboard)
    0xA1, 0x01,     // Collection (Application)
    0x05, 0x07,     // Usage Page (Keyboard)

    /* Modifier byte (8 bits) */
    0x19, 0xE0,     // Usage Minimum (LeftControl)
    0x29, 0xE7,     // Usage Maximum (Right GUI)
    0x15, 0x00,     // Logical Minimum (0)
    0x25, 0x01,     // Logical Maximum (1)
    0x95, 0x08,     // Report Count (8) -> 8 modifier keys
    0x75, 0x01,     // Report Size (1) -> 1 bit per key
    0x81, 0x02,     // Input (data, var, abs)

    /* Reserved byte (1 padding byte) */
    0x95, 0x01,     // Report Count (1)
    0x75, 0x08,     // Report Size (8)
    0x81, 0x01,     // Input (constant)

    /* Keys array (6 keys) */
    0x19, 0x00,     // Usage Minimum (reserved)
    0x29, 0x65,     // Usage Maximum (Keyboard Application)
    0x15, 0x00,     // Logical Minimum (0 == no key)
    0x25, 0x65,     // Logical Maximum (max key usage ID)
    0x95, 0x06,     // Report Count (6) -> up to 6 keys pressed
    0x75, 0x08,     // Report Size (8) -> 8 bit (1 byte) per key
    0x81, 0x00,     // Input (data, arr)

    /* End collection */
    0xC0
};

/* API table for the BLE HID transport */
static const st_hid_api_t s_hid_ble_api =
{
    .init                  = ble_init,
    .set_report_descriptor = hid_ble_set_report_descriptor,
    .send_report           = hid_ble_send_report
};

/* Active HID transport configuration */
static st_hid_t s_hid =
{
    .transport = PRV_HID_DEFAULT_TRANSPORT,
#if (PRV_HID_DEFAULT_TRANSPORT == PRV_HID_TRANSPORT_BLE)
    .p_api     = &s_hid_ble_api
#elif (PRV_HID_DEFAULT_TRANSPORT == PRV_HID_TRANSPORT_USB)
    .p_api     = &s_hid_usb_api
#else
#error "Unsupported HID transport"
#endif
};

/* ========================================================================== */
/* Public Functions                                                           */
/* ========================================================================== */

int hid_register_keymap_callback(fp_keymap_update_callback_t cb)
{
    int err = hid_ble_register_keymap_update_callback(cb);
    if (err)
    {
        LOG_ERR("Failed to register BLE keymap update callback (err %d)", err);
    }

    return err;
}

int hid_send_report(const st_hid_input_report_t report)
{
    static const st_hid_input_report_t s_release_report = {0};

    if ((NULL == s_hid.p_api) || (NULL == s_hid.p_api->send_report))
    {
        return -ENOTSUP;
    }

    int err = s_hid.p_api->send_report(&report, HID_INPUT_REPORT_SIZE_BYTES);
    if (err)
    {
        return err;
    }

    /* Release the keys with an empty report */
    err = s_hid.p_api->send_report(&s_release_report, HID_INPUT_REPORT_SIZE_BYTES);
    if (err)
    {
        return err;
    }

    return 0;
}

int hid_setup(void)
{
    if ((NULL == s_hid.p_api) ||
        (NULL == s_hid.p_api->init) ||
        (NULL == s_hid.p_api->set_report_descriptor))
    {
        return -ENOTSUP;
    }

    int err = s_hid.p_api->init();
    if (err)
    {
        LOG_ERR("HID transport init failed (err %d)", err);
        return err;
    }

    err = s_hid.p_api->set_report_descriptor(s_hid_report_descriptor,
                                             sizeof(s_hid_report_descriptor));
    if (err)
    {
        LOG_ERR("Set report descriptor failed (err %d)", err);
        return err;
    }

    return 0;
}
