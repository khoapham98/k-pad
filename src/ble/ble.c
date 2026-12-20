/**
 * @file ble.c
 * @brief BLE core implementation.
 */

/* ========================================================================== */
/* Includes                                                                   */
/* ========================================================================== */
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/settings/settings.h>
#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/uuid.h>
#include <zephyr/bluetooth/conn.h>
#include "ble/ble.h"

#define BLE_LOG_LEVEL    LOG_LEVEL_INF
LOG_MODULE_REGISTER(ble, BLE_LOG_LEVEL);

/* ========================================================================== */
/* Private Macros                                                             */
/* ========================================================================== */
#define PRV_BLE_MIN_CONNECTION_INTERVAL         (BT_GAP_MS_TO_CONN_INTERVAL(15))    // 15 ms
#define PRV_BLE_MAX_CONNECTION_INTERVAL         (BT_GAP_MS_TO_CONN_INTERVAL(15))    // 15 ms
#define PRV_BLE_CONNECTION_TIMEOUT              (BT_GAP_MS_TO_CONN_TIMEOUT(1000))   // 1 s
#define PRV_BLE_CONNECTION_LATENCY              (0U)                                // No peripheral latency

/* These adv intervals are set according to Apple's guidelines */
#define PRV_BLE_MIN_FAST_ADVERTISING_INTERVAL   (BT_GAP_MS_TO_ADV_INTERVAL(20))     // 20 ms
#define PRV_BLE_MAX_FAST_ADVERTISING_INTERVAL   (BT_GAP_MS_TO_ADV_INTERVAL(20))     // 20 ms

#define PRV_BLE_MIN_SLOW_ADVERTISING_INTERVAL   (BT_GAP_MS_TO_ADV_INTERVAL(211.25)) // 211.25 ms
#define PRV_BLE_MAX_SLOW_ADVERTISING_INTERVAL   (BT_GAP_MS_TO_ADV_INTERVAL(211.25)) // 211.25 ms

#define PRV_BLE_FAST_ADVERTISING_DURATION_SEC   (30)                                // 30 s

/* Maximum and minimum retry attempts */
#define PRV_BLE_WORK_SUBMIT_MIN_RETRY_COUNT     (1U)
#define PRV_BLE_WORK_SUBMIT_MAX_RETRY_COUNT     (5U)

/* ========================================================================== */
/* Private Function Prototypes                                                */
/* ========================================================================== */
static bool is_work_submit_error(int ret);
static int submit_work_with_retry(struct k_work * p_work, uint8_t retry_count);
static int handle_work_submit_error(int err, struct k_work * p_work, uint8_t retry_count);
static void fast_advertise_timeout_handler(struct k_timer * p_timer);
static void start_fast_advertise_work_handler(struct k_work * p_work);
static void start_slow_advertise_work_handler(struct k_work * p_work);
static void stop_advertise_work_handler(struct k_work * p_work);
static void unpair_work_handler(struct k_work * p_work);
static void request_connection_param(struct bt_conn * p_conn);
static void connected_callback(struct bt_conn * p_conn, uint8_t err);
static void disconnected_callback(struct bt_conn * p_conn, uint8_t reason);
static void le_param_updated_callback(struct bt_conn * p_conn, uint16_t interval,
                                      uint16_t latency, uint16_t timeout);
static void pairing_completed_callback(struct bt_conn * p_conn, bool bonded);
static void pairing_failed_callback(struct bt_conn * p_conn, enum bt_security_err reason);
static void bond_deleted_callback(uint8_t id, const bt_addr_le_t * p_peer);

/* ========================================================================== */
/* Private Variables                                                          */
/* ========================================================================== */

/* Advertising payload: flags, HID service UUID and the complete device name */
static const struct bt_data s_advertising_data[] =
{
    BT_DATA_BYTES(BT_DATA_FLAGS, (BT_LE_AD_GENERAL | BT_LE_AD_NO_BREDR)),
    BT_DATA_BYTES(BT_DATA_UUID16_ALL, BT_UUID_16_ENCODE(BT_UUID_HIDS_VAL)),
    BT_DATA(BT_DATA_NAME_COMPLETE, CONFIG_BT_DEVICE_NAME, sizeof(CONFIG_BT_DEVICE_NAME) - 1)
};

/* BLE connection event callbacks */
static struct bt_conn_cb s_connection_callback =
{
    .connected        = connected_callback,
    .disconnected     = disconnected_callback,
    .le_param_updated = le_param_updated_callback
};

/* BLE pairing and bonding event callbacks */
static struct bt_conn_auth_info_cb s_auth_callback =
{
    .pairing_complete = pairing_completed_callback,
    .pairing_failed   = pairing_failed_callback,
    .bond_deleted     = bond_deleted_callback
};

/*
 * Work items that control advertising and remove bonds outside of callback
 * context.
 */
static struct k_work s_start_fast_advertise_work;
static struct k_work s_start_slow_advertise_work;
static struct k_work s_stop_advertise_work;
static struct k_work s_unpair_work;

/*
 * Timer that switches from fast to slow advertising when the fast advertising
 * period expires.
 */
static K_TIMER_DEFINE(s_advertise_timeout_timer, fast_advertise_timeout_handler, NULL);

/* ========================================================================== */
/* Private Functions                                                          */
/* ========================================================================== */

/**
 * @brief Check whether a work submission result indicates an error.
 *
 * @param ret Result returned by the work submission function.
 * @return true if submission failed, otherwise false.
 */
static bool is_work_submit_error(int ret)
{
    /*
     * Return values 0, 1 and 2 indicate successful submission outcomes:
     * 0: The work item was already submitted.
     * 1: The work item was successfully queued.
     * 2: The running work item was queued for another execution.
     */
    if ((0 == ret) || (1 == ret) || (2 == ret))
    {
        return false;
    }

    return true;
}

/**
 * @brief Submit a work item, retrying when the workqueue is busy.
 *
 * @param p_work Work item to submit.
 * @param retry_count Maximum number of submission attempts.
 * @return 0 on successful submission, otherwise a negative error code.
 */
static int submit_work_with_retry(struct k_work * p_work, uint8_t retry_count)
{
    int ret = -EAGAIN;

    while (retry_count > (uint8_t)0U)
    {
        ret = k_work_submit(p_work);

        if (false == is_work_submit_error(ret))
        {
            return 0;
        }

        if (-EBUSY != ret)
        {
            return ret;
        }

        retry_count--;
    }

    return ret;
}

/**
 * @brief Handle a work submission error and retry when appropriate.
 *
 * @param err Initial error returned by the work submission function.
 * @param p_work Work item to submit again when retrying.
 * @param retry_count Maximum number of retry attempts.
 * @return 0 on successful submission, otherwise a negative error code.
 */
static int handle_work_submit_error(int err, struct k_work * p_work, uint8_t retry_count)
{
    if (NULL == p_work)
    {
        return -EINVAL;
    }

    if (retry_count < PRV_BLE_WORK_SUBMIT_MIN_RETRY_COUNT)
    {
        retry_count = PRV_BLE_WORK_SUBMIT_MIN_RETRY_COUNT;
    }
    if (retry_count > PRV_BLE_WORK_SUBMIT_MAX_RETRY_COUNT)
    {
        retry_count = PRV_BLE_WORK_SUBMIT_MAX_RETRY_COUNT;
    }

    if (-EBUSY == err)
    {
        /*
         * The workqueue may be temporarily busy or the work item may be
         * cancelling. Retry submission because the condition may change.
         */
        err = submit_work_with_retry(p_work, retry_count);

        if (0 != err)
        {
            LOG_ERR("Failed to submit work after retry %u time(s) (err %d)",
                    retry_count, err);
        }
    }
    else if ((-EINVAL == err) || (-ENODEV == err))
    {
        /*
         * -EINVAL: The queue is NULL and the work item has never been run.
         * -ENODEV: The workqueue has not been started.
         * Retrying without fixing the underlying state is ineffective.
         */
        LOG_ERR("Failed to submit work due to invalid workqueue state (err %d)",
                err);
    }
    else
    {
        /* Handle unexpected error codes */
        LOG_ERR("Unexpected work submission error (err %d)", err);
    }

    return err;
}

/**
 * @brief Handle expiration of the fast advertising timeout.
 *
 * @param p_timer Timer that expired.
 */
static void fast_advertise_timeout_handler(struct k_timer * p_timer)
{
    ARG_UNUSED(p_timer);

    k_timer_stop(&s_advertise_timeout_timer);

    int ret = k_work_submit(&s_stop_advertise_work);

    if (true == is_work_submit_error(ret))
    {
        ret = handle_work_submit_error(ret, &s_stop_advertise_work, (uint8_t)3U);

        if (0 != ret)
        {
            LOG_WRN("Failed to switch to slow advertising (err %d)", ret);
            return;
        }
    }

    ret = k_work_submit(&s_start_slow_advertise_work);

    if (true == is_work_submit_error(ret))
    {
        ret = handle_work_submit_error(ret, &s_start_slow_advertise_work, (uint8_t)3U);

        if (0 != ret)
        {
            LOG_WRN("Failed to switch to slow advertising (err %d)", ret);
            return;
        }
    }

    LOG_INF("Switch to slow advertising");
}

/**
 * @brief Start fast BLE advertising.
 *
 * @param p_work Work item that triggered the handler.
 */
static void start_fast_advertise_work_handler(struct k_work * p_work)
{
    ARG_UNUSED(p_work);

    static const struct bt_le_adv_param s_param =
    {
        .interval_min = PRV_BLE_MIN_FAST_ADVERTISING_INTERVAL,
        .interval_max = PRV_BLE_MAX_FAST_ADVERTISING_INTERVAL,
        .options      = BT_LE_ADV_OPT_CONN
    };

    int ret = bt_le_adv_start(&s_param,
                              s_advertising_data,
                              ARRAY_SIZE(s_advertising_data),
                              NULL, 0);

    if (0 != ret)
    {
        LOG_ERR("Failed to start fast advertising (err %d)", ret);
        return;
    }

    k_timer_start(&s_advertise_timeout_timer,
                  K_SECONDS(PRV_BLE_FAST_ADVERTISING_DURATION_SEC),
                  K_NO_WAIT);

    LOG_INF("Fast advertising started");
}

/**
 * @brief Start slow BLE advertising.
 *
 * @param p_work Work item that triggered the handler.
 */
static void start_slow_advertise_work_handler(struct k_work * p_work)
{
    ARG_UNUSED(p_work);

    static const struct bt_le_adv_param s_param =
    {
        .interval_min = PRV_BLE_MIN_SLOW_ADVERTISING_INTERVAL,
        .interval_max = PRV_BLE_MAX_SLOW_ADVERTISING_INTERVAL,
        .options      = BT_LE_ADV_OPT_CONN
    };

    int ret = bt_le_adv_start(&s_param,
                              s_advertising_data,
                              ARRAY_SIZE(s_advertising_data),
                              NULL, 0);

    if (0 != ret)
    {
        LOG_ERR("Failed to start slow advertising (err %d)", ret);
        return;
    }

    LOG_INF("Slow advertising started");
}

/**
 * @brief Stop BLE advertising.
 *
 * @param p_work Work item that triggered the handler.
 */
static void stop_advertise_work_handler(struct k_work * p_work)
{
    ARG_UNUSED(p_work);

    int ret = bt_le_adv_stop();

    if (0 != ret)
    {
        LOG_ERR("Failed to stop advertising (err %d)", ret);
        return;
    }

    LOG_INF("Advertising stopped");
}

/**
 * @brief Remove all Bluetooth bonds asynchronously.
 *
 * Deferred to work context due to an issue with bt_unpair() in callback context:
 * https://github.com/zephyrproject-rtos/zephyr/issues/59788
 *
 * @param p_work Work item associated with this handler.
 */
static void unpair_work_handler(struct k_work * p_work)
{
    ARG_UNUSED(p_work);

    int ret = bt_unpair(BT_ID_DEFAULT, NULL);

    if (0 != ret)
    {
        LOG_ERR("Unpair failed (err %d)", ret);
    }
}

/**
 * @brief Request an update to the BLE connection parameters.
 *
 * The requested parameters are applied only if the update procedure
 * is accepted. The result is reported through the connection parameter
 * update callback.
 *
 * @param p_conn BLE connection object.
 */
static void request_connection_param(struct bt_conn * p_conn)
{
    static const struct bt_le_conn_param s_param =
    {
        .interval_min = PRV_BLE_MIN_CONNECTION_INTERVAL,
        .interval_max = PRV_BLE_MAX_CONNECTION_INTERVAL,
        .latency      = PRV_BLE_CONNECTION_LATENCY,
        .timeout      = PRV_BLE_CONNECTION_TIMEOUT
    };

    int ret = bt_conn_le_param_update(p_conn, &s_param);

    if (0 != ret)
    {
        LOG_ERR("Failed to request new connection parameters (err %d)", ret);
        return;
    }

    LOG_INF("BLE connection parameter update requested");
}

/**
 * @brief Handle a BLE connection event.
 *
 * @param p_conn BLE connection that was established.
 * @param err Connection error code, or zero on success.
 */
static void connected_callback(struct bt_conn * p_conn, uint8_t err)
{
#if (BLE_LOG_LEVEL >= LOG_LEVEL_DBG)
    char addr[BT_ADDR_LE_STR_LEN] = {0};

    int formatted_bytes = bt_addr_le_to_str(bt_conn_get_dst(p_conn), addr, sizeof(addr));

    bool is_addr_str_valid = false;

    if ((formatted_bytes > 0) && (formatted_bytes < BT_ADDR_LE_STR_LEN))
    {
        is_addr_str_valid = true;
    }

#else
    ARG_UNUSED(p_conn);
#endif /* (BLE_LOG_LEVEL >= LOG_LEVEL_DBG) */

    if (0U != err)
    {
#if (BLE_LOG_LEVEL >= LOG_LEVEL_DBG)
        if (true == is_addr_str_valid)
        {
            LOG_ERR("Failed to connect to %s (err %u)", addr, err);
        }
        else
        {
            LOG_ERR("Failed to connect (err %u)", err);
        }
#else
        LOG_ERR("Failed to connect (err %u)", err);
#endif /* (BLE_LOG_LEVEL >= LOG_LEVEL_DBG) */
        return;
    }

    int ret = k_work_submit(&s_stop_advertise_work);

    if (true == is_work_submit_error(ret))
    {
        ret = handle_work_submit_error(ret, &s_stop_advertise_work, (uint8_t)3U);

        if (0 != ret)
        {
            LOG_WRN("Failed to stop advertising (err %d)", ret);
            return;
        }
    }

    k_timer_stop(&s_advertise_timeout_timer);

#if (BLE_LOG_LEVEL >= LOG_LEVEL_DBG)
    if (true == is_addr_str_valid)
    {
        LOG_INF("Connected %s", addr);
    }
    else
    {
        LOG_INF("Connected");
    }
#else
    LOG_INF("Connected");
#endif /* (BLE_LOG_LEVEL >= LOG_LEVEL_DBG) */
}

/**
 * @brief Handle a BLE disconnection event.
 *
 * @param p_conn BLE connection that was disconnected.
 * @param reason Disconnection reason.
 */
static void disconnected_callback(struct bt_conn * p_conn, uint8_t reason)
{
    int ret = k_work_submit(&s_start_fast_advertise_work);

    if (true == is_work_submit_error(ret))
    {
        ret = handle_work_submit_error(ret, &s_start_fast_advertise_work, (uint8_t)3U);

        if (0 != ret)
        {
            LOG_WRN("Failed to start fast advertising (err %d)", ret);
        }
    }

#if (BLE_LOG_LEVEL >= LOG_LEVEL_DBG)
    char addr[BT_ADDR_LE_STR_LEN] = {0};

    int formatted_bytes = bt_addr_le_to_str(bt_conn_get_dst(p_conn), addr, sizeof(addr));

    if ((formatted_bytes > 0) && (formatted_bytes < BT_ADDR_LE_STR_LEN))
    {
        LOG_INF("Disconnected from %s (reason %u)", addr, reason);
    }
    else
    {
        LOG_INF("Disconnected (reason %u)", reason);
    }
#else
    LOG_INF("Disconnected (reason %u)", reason);
#endif /* (BLE_LOG_LEVEL >= LOG_LEVEL_DBG) */
}

/**
 * @brief Handle a BLE connection parameter update event.
 *
 * @param p_conn BLE connection whose parameters changed.
 * @param interval New connection interval.
 * @param latency New peripheral latency.
 * @param timeout New supervision timeout.
 */
static void le_param_updated_callback(struct bt_conn * p_conn, uint16_t interval,
                                      uint16_t latency, uint16_t timeout)
{
    LOG_DBG("Conn params updated: interval=%u, latency=%u, timeout=%u",
            interval, latency, timeout);

    if ((PRV_BLE_CONNECTION_LATENCY != latency) ||
        (PRV_BLE_CONNECTION_TIMEOUT != timeout) ||
        (interval < PRV_BLE_MIN_CONNECTION_INTERVAL) ||
        (interval > PRV_BLE_MAX_CONNECTION_INTERVAL))
    {
        request_connection_param(p_conn);
    }
}

/**
 * @brief Handle completion of BLE pairing.
 *
 * @param p_conn BLE connection on which pairing completed.
 * @param bonded Whether the peer was bonded.
 */
static void pairing_completed_callback(struct bt_conn * p_conn, bool bonded)
{
    ARG_UNUSED(p_conn);

    LOG_INF("Pairing completed (%s)", (bonded) ? "bonded" : "not bonded");
}

/**
 * @brief Handle a BLE pairing failure.
 *
 * @param p_conn BLE connection on which pairing failed.
 * @param reason Security error that caused pairing to fail.
 */
static void pairing_failed_callback(struct bt_conn * p_conn, enum bt_security_err reason)
{
    ARG_UNUSED(p_conn);

    LOG_WRN("Pairing failed (reason %d)", reason);
}

/**
 * @brief Handle deletion of a BLE bond.
 *
 * @param id Bluetooth identity associated with the deleted bond.
 * @param p_peer Address of the peer whose bond was deleted.
 */
static void bond_deleted_callback(uint8_t id, const bt_addr_le_t * p_peer)
{
    ARG_UNUSED(id);

#if (BLE_LOG_LEVEL >= LOG_LEVEL_DBG)
    char addr[BT_ADDR_LE_STR_LEN] = {0};

    int formatted_bytes = bt_addr_le_to_str(p_peer, addr, sizeof(addr));

    if ((formatted_bytes > 0) && (formatted_bytes < BT_ADDR_LE_STR_LEN))
    {
        LOG_WRN("Bond deleted: %s", addr);
    }
    else
    {
        LOG_WRN("Bond deleted");
    }
#else
    ARG_UNUSED(p_peer);
    LOG_WRN("Bond deleted");
#endif /* (BLE_LOG_LEVEL >= LOG_LEVEL_DBG) */
}

/* ========================================================================== */
/* Public Functions                                                           */
/* ========================================================================== */

int ble_unpair(void)
{
    if (false == bt_is_ready())
    {
        LOG_ERR("Bluetooth is not ready");
        return -EAGAIN;
    }

    int ret = k_work_submit(&s_unpair_work);

    if (true == is_work_submit_error(ret))
    {
        ret = handle_work_submit_error(ret, &s_unpair_work, (uint8_t)4U);

        if (0 != ret)
        {
            LOG_WRN("Failed to unpair (err %d)", ret);
        }
    }

    return ret;
}

int ble_init(void)
{
    int ret = bt_enable(NULL);

    if (0 != ret)
    {
        LOG_ERR("Failed to initialize Bluetooth (err %d)", ret);
        return ret;
    }

    if (1 == IS_ENABLED(CONFIG_BT_SETTINGS))
    {
        ret = settings_load_subtree("bt");

        if (0 != ret)
        {
            LOG_ERR("Failed to load Bluetooth settings (err %d)", ret);
        }
    }

    /*
     * Ignore the return value because an already registered callback
     * is an acceptable state. Only the predefined callback instance is used.
     */
    (void)bt_conn_cb_register(&s_connection_callback);

    ret = bt_conn_auth_info_cb_register(&s_auth_callback);

    if (0 != ret)
    {
        LOG_WRN("Failed to register authentication information callbacks (err %d)", ret);
    }

    k_work_init(&s_start_fast_advertise_work, start_fast_advertise_work_handler);
    k_work_init(&s_start_slow_advertise_work, start_slow_advertise_work_handler);
    k_work_init(&s_stop_advertise_work, stop_advertise_work_handler);
    k_work_init(&s_unpair_work, unpair_work_handler);

    ret = k_work_submit(&s_start_fast_advertise_work);

    if (true == is_work_submit_error(ret))
    {
        ret = handle_work_submit_error(ret, &s_start_fast_advertise_work, (uint8_t)5U);

        if (0 != ret)
        {
            LOG_WRN("Failed to start fast advertising (err %d)", ret);
            return ret;
        }
    }

    return 0;
}
