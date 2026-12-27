/**
 * @file dfu_ble.c
 * @brief BLE DFU service and request handling.
 */

/* ========================================================================== */
/* Includes                                                                   */
/* ========================================================================== */
#include <stdint.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/bluetooth/gatt.h>
#include <zephyr/bluetooth/uuid.h>
#include "ble/ble.h"
#include "dfu/dfu.h"
#include "dfu/dfu_ble.h"

LOG_MODULE_REGISTER(dfu_ble, LOG_LEVEL_DBG);

/* ========================================================================== */
/* Private Macros                                                             */
/* ========================================================================== */

/* 128-bit UUID of the DFU GATT service */
#define PRV_BT_UUID_DFU_SERVICE \
    BT_UUID_DECLARE_128(BT_UUID_128_ENCODE(\
        0x8f3a0002U, 0x7b2c, 0x4d91, 0xa6e4, 0x123456789abc))

/* 128-bit UUID of the DFU request characteristic */
#define PRV_BT_UUID_DFU_REQUEST \
    BT_UUID_DECLARE_128(BT_UUID_128_ENCODE(\
        0x8f3a0003U, 0x7b2c, 0x4d91, 0xa6e4, 0x123456789abc))

/* ========================================================================== */
/* Private Function Prototypes                                                */
/* ========================================================================== */
static void fast_advertise_timeout_handler(struct k_timer * p_timer);
static ssize_t dfu_request_write_callback(struct bt_conn * p_conn,
                                          const struct bt_gatt_attr * p_attr,
                                          const void * p_buf, uint16_t len,
                                          uint16_t offset, uint8_t flags);

/* ========================================================================== */
/* Private Variables                                                          */
/* ========================================================================== */

/* DFU Service Declaration */
BT_GATT_SERVICE_DEFINE(
    dfu_service,

    /* DFU service UUID */
    BT_GATT_PRIMARY_SERVICE(PRV_BT_UUID_DFU_SERVICE),

    /* DFU Update Characteristic */
    BT_GATT_CHARACTERISTIC(
        PRV_BT_UUID_DFU_REQUEST,
        BT_GATT_CHRC_WRITE | BT_GATT_CHRC_NOTIFY,
        BT_GATT_PERM_WRITE_ENCRYPT,
        NULL,
        dfu_request_write_callback,
        NULL),

    /* Client Characteristic Configuration descriptor */
    BT_GATT_CCC(
        NULL,
        BT_GATT_PERM_READ_ENCRYPT | BT_GATT_PERM_WRITE_ENCRYPT)
);

/* Timer controlling the DFU fast advertising window */
static K_TIMER_DEFINE(s_advertise_timeout_timer, fast_advertise_timeout_handler, NULL);

/* Whether the latest DFU request was accepted */
static bool s_dfu_request_accepted = false;

/* Whether DFU fast advertising has started */
static bool s_advertise_started = false;

/* ========================================================================== */
/* Private Functions                                                          */
/* ========================================================================== */

/**
 * @brief Handle expiration of the DFU fast advertising window.
 *
 * @param p_timer Timer that expired.
 */
static void fast_advertise_timeout_handler(struct k_timer * p_timer)
{
    ARG_UNUSED(p_timer);

    k_timer_stop(&s_advertise_timeout_timer);

    int ret = ble_stop_advertising();
    if (0 != ret)
    {
        LOG_ERR("Failed to queue DFU advertising stop (err %d)", ret);
    }

    s_dfu_request_accepted = false;
    s_advertise_started    = false;

    LOG_INF("DFU advertising window expired");
}

/**
 * @brief Handle writes to the DFU request characteristic.
 *
 * @param p_conn Connection that wrote the characteristic.
 * @param p_attr DFU request characteristic attribute.
 * @param p_buf Buffer containing the request value.
 * @param len Length of the write buffer in bytes.
 * @param offset Offset into the characteristic value.
 * @param flags Flags for the write operation.
 * @return Number of bytes in the write request.
 */
static ssize_t dfu_request_write_callback(struct bt_conn * p_conn,
                                          const struct bt_gatt_attr * p_attr,
                                          const void * p_buf, uint16_t len,
                                          uint16_t offset, uint8_t flags)
{
    ARG_UNUSED(p_attr);
    ARG_UNUSED(flags);

    if ((NULL == p_buf) || (1U != len) || (0U != offset))
    {
        LOG_ERR("Invalid DFU write");
        return len;
    }

    const uint8_t * p_data            = p_buf;
    const uint8_t   dfu_request_value = p_data[0U];

    LOG_DBG("DFU request value = 0x%02x", dfu_request_value);

    if ((dfu_request_value != 1U) || (true == is_dfu_in_progress()))
    {
        s_dfu_request_accepted = false;
        s_advertise_started    = false;

        int ret = ble_stop_advertising();

        if (0 != ret)
        {
            LOG_ERR("Failed to queue advertising stop for rejected DFU request (err %d)", ret);
        }

        k_timer_stop(&s_advertise_timeout_timer);

        LOG_INF("DFU request rejected (value 0x%02x)", dfu_request_value);
    }
    else if (false == s_advertise_started)
    {
        s_dfu_request_accepted = true;

        LOG_INF("DFU request accepted");

        if (true == s_dfu_request_accepted)
        {
            LOG_INF("Requesting fast advertising for DFU (20 s)");
            int ret = ble_start_advertising();

            if (0 == ret)
            {
                s_advertise_started = true;

                k_timer_start(&s_advertise_timeout_timer,
                              K_SECONDS(20),
                              K_NO_WAIT);
            }
            else
            {
                LOG_ERR("Failed to queue DFU advertising start (err %d)", ret);
            }
        }
    }
    else
    {
        /* Advertising is already active for the accepted DFU request */
    }

    int ret = bt_gatt_notify(p_conn, &dfu_service.attrs[2],
                             &s_dfu_request_accepted,
                             sizeof(s_dfu_request_accepted));

    if (0 != ret)
    {
        LOG_ERR("Failed to notify DFU request status (err %d)", ret);
    }

    return len;
}
