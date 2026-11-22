/**
 * @file hid_ble.c
 * @brief BLE HID transport implementation.
 */

/* ========================================================================== */
/* Includes                                                                   */
/* ========================================================================== */
#include <stdint.h>
#include <errno.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/bluetooth/gatt.h>
#include <zephyr/bluetooth/uuid.h>
#include "hid/hid_ble.h"

LOG_MODULE_REGISTER(hid_ble, LOG_LEVEL_WRN);

/* ========================================================================== */
/* Private Macros                                                             */
/* ========================================================================== */

/* 128-bit UUID of the keymap GATT service */
#define PRV_BT_UUID_KEYMAP_SERVICE \
    BT_UUID_DECLARE_128(BT_UUID_128_ENCODE(\
        0x8f3a0000, 0x7b2c, 0x4d91, 0xa6e4, 0x123456789abc))

/*
 * 128-bit UUID of the write-only characteristic that receives keymap update
 * packets.
 */
#define PRV_BT_UUID_KEYMAP_UPDATE \
    BT_UUID_DECLARE_128(BT_UUID_128_ENCODE(\
        0x8f3a0001, 0x7b2c, 0x4d91, 0xa6e4, 0x123456789abc))

/* ========================================================================== */
/* Private Type Definitions                                                   */
/* ========================================================================== */

/**
 * @brief HID information characteristic flag values.
 */
enum
{
    HID_BLE_INFO_REMOTE_WAKE          = 0x01,   // Device can send a wake signal to the host
    HID_BLE_INFO_NORMALLY_CONNECTABLE = 0x02    // Device advertises when bonded but not connected
};

/**
 * @brief HID report types used by the report reference descriptor.
 */
enum
{
    HID_BLE_REPORT_INPUT   = 0x01,  // Input report
    HID_BLE_REPORT_OUTPUT  = 0x02,  // Output report
    HID_BLE_REPORT_FEATURE = 0x03   // Feature report
};

/**
 * @brief HID control point values.
 */
enum
{
    HID_BLE_CONTROL_POINT_EXIT_SUSPEND = 0x00,  // Host exits the suspend state
    HID_BLE_CONTROL_POINT_SUSPEND      = 0x01   // Host enters the suspend state
};

/**
 * @brief HID information data.
 *
 * Packed to prevent compiler padding and ensure the layout matches
 * the fixed HID specification format.
 */
typedef struct __packed
{
    const uint16_t version;   // Version number of the base USB HID specification
    const uint8_t  code;      // Country code for the HID device
    const uint8_t  flags;     // HID information flags
} st_hid_ble_info_t;

/**
 * @brief HID report reference descriptor data.
 *
 * Packed to prevent compiler padding and ensure the layout matches
 * the fixed HID specification format.
 */
typedef struct __packed
{
    const uint8_t id;         // Report identifier
    const uint8_t type;       // Report type
} st_hid_ble_report_ref_t;

/* ========================================================================== */
/* Private Function Prototypes                                                */
/* ========================================================================== */
static ssize_t read_info(struct bt_conn * p_conn,
                         const struct bt_gatt_attr * p_attr,
                         void * p_buf, uint16_t len,
                         uint16_t offset);
static ssize_t read_report_descriptor(struct bt_conn * p_conn,
                                      const struct bt_gatt_attr * p_attr,
                                      void * p_buf, uint16_t len,
                                      uint16_t offset);
static ssize_t read_input_report(struct bt_conn * p_conn,
                                 const struct bt_gatt_attr * p_attr,
                                 void * p_buf, uint16_t len,
                                 uint16_t offset);
static void input_report_ccc_changed(const struct bt_gatt_attr * p_attr,
                                     uint16_t value);
static ssize_t read_report_ref(struct bt_conn * p_conn,
                               const struct bt_gatt_attr * p_attr,
                               void * p_buf, uint16_t len,
                               uint16_t offset);
static ssize_t write_control_point(struct bt_conn * p_conn,
                                   const struct bt_gatt_attr * p_attr,
                                   const void * p_buf, uint16_t len,
                                   uint16_t offset, uint8_t flags);
static ssize_t ble_keymap_update_write(struct bt_conn * p_conn,
                                       const struct bt_gatt_attr * p_attr,
                                       const void * p_buf, uint16_t len,
                                       uint16_t offset, uint8_t flags);

/* ========================================================================== */
/* Private Variables                                                          */
/* ========================================================================== */

/* HID information */
static st_hid_ble_info_t s_hid_ble_info =
{
    .version = 0x0000U,
    .code    = 0x00U,
    .flags   = (uint8_t) HID_BLE_INFO_NORMALLY_CONNECTABLE  // Enum constant (0x02) fits in uint8_t
};

/* HID report reference */
static st_hid_ble_report_ref_t s_hid_ble_report_ref =
{
    .id   = 0x00U,
    .type = (uint8_t) HID_BLE_REPORT_INPUT  // Enum constant (0x01) fits in uint8_t
};

/* Pointer to the HID report descriptor */
static const uint8_t * sp_report_descriptor;

/* Size of the HID report descriptor in bytes */
static uint16_t s_report_descriptor_size;

/* Callback for handling keymap update write data */
static fp_keymap_update_write_callback_t s_keymap_update_write_callback = NULL;

/* True when the central has enabled notifications for the HID input report */
static bool s_notify_enabled = false;

/* ========================================================================== */
/* Private Functions                                                          */
/* ========================================================================== */

/**
 * @brief Read the HID information characteristic.
 *
 * @param p_conn Connection requesting the attribute.
 * @param p_attr HID information attribute.
 * @param p_buf Buffer to receive the attribute value.
 * @param len Size of the buffer.
 * @param offset Offset to read from.
 * @return Number of bytes read, or a negative error code.
 */
static ssize_t read_info(struct bt_conn * p_conn,
                         const struct bt_gatt_attr * p_attr,
                         void * p_buf, uint16_t len,
                         uint16_t offset)
{
    return bt_gatt_attr_read(p_conn, p_attr, p_buf, len, offset,
                             p_attr->user_data, sizeof(st_hid_ble_info_t));
}

/**
 * @brief Read the HID report map characteristic.
 *
 * @param p_conn Connection requesting the attribute.
 * @param p_attr HID report map attribute.
 * @param p_buf Buffer to receive the attribute value.
 * @param len Size of the buffer.
 * @param offset Offset to read from.
 * @return Number of bytes read, or a negative error code.
 */
static ssize_t read_report_descriptor(struct bt_conn * p_conn,
                                      const struct bt_gatt_attr * p_attr,
                                      void * p_buf, uint16_t len,
                                      uint16_t offset)
{
    return bt_gatt_attr_read(p_conn, p_attr, p_buf, len, offset,
                             sp_report_descriptor, s_report_descriptor_size);
}

/**
 * @brief Read the HID input report characteristic.
 *
 * @param p_conn Connection requesting the attribute.
 * @param p_attr HID input report attribute.
 * @param p_buf Buffer to receive the attribute value.
 * @param len Size of the buffer.
 * @param offset Offset to read from.
 * @return Number of bytes read, or a negative error code.
 */
static ssize_t read_input_report(struct bt_conn * p_conn,
                                 const struct bt_gatt_attr * p_attr,
                                 void * p_buf, uint16_t len,
                                 uint16_t offset)
{
    return bt_gatt_attr_read(p_conn, p_attr, p_buf, len, offset, NULL, 0);
}

/**
 * @brief Update the input report notification state.
 *
 * @param p_attr Client Characteristic Configuration attribute.
 * @param value New configuration value.
 */
static void input_report_ccc_changed(const struct bt_gatt_attr * p_attr,
                                     uint16_t value)
{
    ARG_UNUSED(p_attr);

    s_notify_enabled = (value == BT_GATT_CCC_NOTIFY);

    LOG_DBG("Input report notify %s",
            s_notify_enabled ? "enabled" : "disabled");
}

/**
 * @brief Read the HID report reference descriptor.
 *
 * @param p_conn Connection requesting the attribute.
 * @param p_attr HID report reference attribute.
 * @param p_buf Buffer to receive the attribute value.
 * @param len Size of the buffer.
 * @param offset Offset to read from.
 * @return Number of bytes read, or a negative error code.
 */
static ssize_t read_report_ref(struct bt_conn * p_conn,
                               const struct bt_gatt_attr * p_attr,
                               void * p_buf, uint16_t len,
                               uint16_t offset)
{
    return bt_gatt_attr_read(p_conn, p_attr, p_buf, len, offset,
                             p_attr->user_data, sizeof(st_hid_ble_report_ref_t));
}

/**
 * @brief Handle writes to the HID control point characteristic.
 *
 * @param p_conn Connection writing the attribute.
 * @param p_attr HID control point attribute.
 * @param p_buf Buffer containing the control point value.
 * @param len Length of the value.
 * @param offset Offset to write to.
 * @param flags Write operation flags.
 * @return Number of bytes written.
 */
static ssize_t write_control_point(struct bt_conn * p_conn,
                                   const struct bt_gatt_attr * p_attr,
                                   const void * p_buf, uint16_t len,
                                   uint16_t offset, uint8_t flags)
{
    ARG_UNUSED(p_conn);
    ARG_UNUSED(p_attr);
    ARG_UNUSED(offset);
    ARG_UNUSED(flags);

    if ((NULL == p_buf) || (0U == len))
    {
        return BT_GATT_ERR(BT_ATT_ERR_INVALID_ATTRIBUTE_LEN);
    }

    /* Cast: the control point value is a single byte (0x00 or 0x01) */
    const uint8_t control_point_value = *((const uint8_t *)p_buf);

    switch (control_point_value)
    {
        case HID_BLE_CONTROL_POINT_EXIT_SUSPEND:
            LOG_INF("Exit Suspend");
            break;

        case HID_BLE_CONTROL_POINT_SUSPEND:
            LOG_INF("Suspend");
            break;

        default:
            break;
    }

    return len;
}

/**
 * @brief Handle write requests to the keymap update characteristic.
 *
 * @param p_conn Connection writing to the attribute.
 * @param p_attr Keymap update attribute.
 * @param p_buf Buffer containing the keymap update packet.
 * @param len Length of the received data in bytes.
 * @param offset Offset to write from.
 * @param flags Write operation flags.
 * @return Number of bytes written, or a negative error code.
 */
static ssize_t ble_keymap_update_write(struct bt_conn * p_conn,
                                       const struct bt_gatt_attr * p_attr,
                                       const void * p_buf, uint16_t len,
                                       uint16_t offset, uint8_t flags)
{
    ARG_UNUSED(p_conn);
    ARG_UNUSED(p_attr);
    ARG_UNUSED(offset);
    ARG_UNUSED(flags);

    if (NULL != s_keymap_update_write_callback)
    {
        s_keymap_update_write_callback(p_buf, len);
    }
    else
    {
        LOG_WRN("Keymap update write dropped: no callback registered");
    }

    return len;
}

/* HID Service Declaration */
BT_GATT_SERVICE_DEFINE(
    hid_service,

    /* HID service UUID */
    BT_GATT_PRIMARY_SERVICE(BT_UUID_HIDS),

    /* HID Information Characteristic */
    BT_GATT_CHARACTERISTIC(
        BT_UUID_HIDS_INFO,
        BT_GATT_CHRC_READ,
        BT_GATT_PERM_READ,
        read_info,
        NULL,
        &s_hid_ble_info),

    /* HID Report Descriptor Characteristic */
    BT_GATT_CHARACTERISTIC(
        BT_UUID_HIDS_REPORT_MAP,
        BT_GATT_CHRC_READ,
        BT_GATT_PERM_READ,
        read_report_descriptor,
        NULL,
        NULL),

    /* HID Report Characteristic */
    BT_GATT_CHARACTERISTIC(
        BT_UUID_HIDS_REPORT,
        BT_GATT_CHRC_READ | BT_GATT_CHRC_NOTIFY,
        BT_GATT_PERM_READ_ENCRYPT,
        read_input_report,
        NULL,
        NULL),
    BT_GATT_CCC(
        input_report_ccc_changed,
        BT_GATT_PERM_READ_ENCRYPT | BT_GATT_PERM_WRITE_ENCRYPT),
    BT_GATT_DESCRIPTOR(
        BT_UUID_HIDS_REPORT_REF,
        BT_GATT_PERM_READ,
        read_report_ref,
        NULL,
        &s_hid_ble_report_ref),

    /* HID Control Point Characteristic */
    BT_GATT_CHARACTERISTIC(
        BT_UUID_HIDS_CTRL_POINT,
        BT_GATT_CHRC_WRITE_WITHOUT_RESP,
        BT_GATT_PERM_WRITE,
        NULL,
        write_control_point,
        NULL),
);

/* Keymap Service Declaration */
BT_GATT_SERVICE_DEFINE(
    keymap_service,

    /* Keymap service UUID */
    BT_GATT_PRIMARY_SERVICE(PRV_BT_UUID_KEYMAP_SERVICE),

    /* Keymap Update Characteristic */
    BT_GATT_CHARACTERISTIC(
        PRV_BT_UUID_KEYMAP_UPDATE,
        BT_GATT_CHRC_WRITE,
        BT_GATT_PERM_WRITE,
        NULL,
        ble_keymap_update_write,
        NULL),
);

/* ========================================================================== */
/* Public Functions                                                           */
/* ========================================================================== */

int hid_ble_send_report(const void * p_report, const uint16_t report_size)
{
    if ((NULL == p_report) || (0U == report_size))
    {
        return -EINVAL;
    }

    /*
     * attrs[6] is the HID Report characteristic value inside hid_service
     * (attrs[0] is the service declaration).
     */
    return bt_gatt_notify(NULL, &hid_service.attrs[6], p_report, report_size);
}

int hid_ble_set_report_descriptor(const uint8_t * p_report_desc,
                                  const uint16_t report_desc_size)
{
    if ((NULL == p_report_desc) || (0U == report_desc_size))
    {
        return -EINVAL;
    }

    sp_report_descriptor     = p_report_desc;
    s_report_descriptor_size = report_desc_size;

    return 0;
}

int hid_ble_register_keymap_update_callback(fp_keymap_update_write_callback_t cb)
{
    if (NULL == cb)
    {
        return -EINVAL;
    }

    s_keymap_update_write_callback = cb;

    return 0;
}
