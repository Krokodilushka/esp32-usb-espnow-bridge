#include "esp_log.h"
#include <string.h>

// USB CDC (virtual COM port) support
#include "tinyusb.h"
#include "tinyusb_default_config.h"
#include "tinyusb_cdc_acm.h"

// ESP-NOW (low-level wireless communication without full Wi-Fi connection)
#include "esp_now.h"
#include "esp_wifi.h"
#include "esp_event.h"
#include "nvs_flash.h"
#include "esp_mac.h"

// --------------------- Configuration Constants ---------------------
const uint8_t ESP_NOW_PEER_MAC[6] = {0x80, 0xb5, 0x4e, 0xc6, 0xc7, 0xb5}; // Change to your peer's MAC
const uint8_t ESP_NOW_CHANNEL = 0;                                        // Wi-Fi channel

const char *LOG_TAG = "MAIN"; // Logging tag used in ESP_LOGx macros

volatile bool portOpened = false; // Tracks whether the USB CDC port is open (DTR high)

// Determine maximum ESP-NOW payload size based on IDF version
#if ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(4, 4, 0)
#define ESP_NOW_MAX_LEN ESP_NOW_MAX_DATA_LEN_V2
#else
#define ESP_NOW_MAX_LEN ESP_NOW_MAX_DATA_LEN
#endif

// --------------------- Queues for inter-task communication ---------------------
QueueHandle_t usbReceiveQueue;    // Messages: USB → ESP-NOW
QueueHandle_t espNowReceiveQueue; // Messages: ESP-NOW → USB

// Structure for data received from USB to be forwarded via ESP-NOW
typedef struct
{
    uint8_t buffer[CONFIG_TINYUSB_CDC_RX_BUFSIZE];
    size_t bufferLen;
} usb_receive_message_t;

// Structure for data received via ESP-NOW to be forwarded to USB
typedef struct
{
    uint8_t buffer[ESP_NOW_MAX_LEN];
    size_t bufferLen;
} esp_now_receive_message_t;

// ======================================================================
// Callback: data received from USB CDC (from host computer)
// ======================================================================
void tinyusbCdcRxCallback(int itf, cdcacm_event_t *event)
{
    size_t rxSize = 0;
    uint8_t usbRxBuf[CONFIG_TINYUSB_CDC_RX_BUFSIZE];

    esp_err_t ret = tinyusb_cdcacm_read(itf, usbRxBuf, CONFIG_TINYUSB_CDC_RX_BUFSIZE, &rxSize);
    if (ret == ESP_OK)
    {
        if (rxSize > 0)
        {
            usb_receive_message_t message = {.bufferLen = rxSize};
            memcpy(message.buffer, usbRxBuf, rxSize);

            // Forward to the ESP-NOW sending task (non-blocking)
            if (xQueueSend(usbReceiveQueue, &message, 0) != pdTRUE)
            {
                ESP_LOGW(LOG_TAG, "usbReceiveQueue full, dropping %u bytes", rxSize);
            }
        }
    }
    else
    {
        ESP_LOGE(LOG_TAG, "USB read failed: %s", esp_err_to_name(ret));
    }
}

// ======================================================================
// Callback: USB line state changed (mainly DTR — port open/closed)
// ======================================================================
void tinyusbCdcLineStateChangedCallback(int itf, cdcacm_event_t *event)
{
    if (event->line_state_changed_data.dtr)
    {
        ESP_LOGI(LOG_TAG, "USB CDC port opened by host");
        portOpened = true;
    }
    else
    {
        ESP_LOGI(LOG_TAG, "USB CDC port closed by host");
        portOpened = false;
    }
}

// ======================================================================
// Callback: packet received via ESP-NOW
// ======================================================================
void espNowReceiveCallback(const esp_now_recv_info_t *rx_info, const uint8_t *data, int len)
{
    if (len <= 0 || data == NULL)
        return;

    esp_now_receive_message_t message = {.bufferLen = (size_t)len};
    memcpy(message.buffer, data, len);

    // Forward to the USB sending task (non-blocking)
    if (xQueueSend(espNowReceiveQueue, &message, 0) != pdTRUE)
    {
        ESP_LOGW(LOG_TAG, "espNowReceiveQueue full, dropping %d bytes", len);
    }
}

// ======================================================================
// Task: forwards data received from USB → sends via ESP-NOW
// ======================================================================
void usbReceiveTask(void *arg)
{
    ESP_LOGI(LOG_TAG, "USB → ESP-NOW forwarding task started");

    usb_receive_message_t msg;
    while (true)
    {
        if (xQueueReceive(usbReceiveQueue, &msg, portMAX_DELAY) == pdTRUE)
        {
            if (msg.bufferLen > 0)
            {
                if (msg.bufferLen > ESP_NOW_MAX_LEN)
                {
                    ESP_LOGE(LOG_TAG, "Packet too large for ESP-NOW: %u > %u bytes",
                             msg.bufferLen, ESP_NOW_MAX_LEN);
                }
                else
                {
                    ESP_LOGD(LOG_TAG, "Sending %u bytes via ESP-NOW", msg.bufferLen);
                    esp_err_t err = esp_now_send(ESP_NOW_PEER_MAC, msg.buffer, msg.bufferLen);
                    if (err != ESP_OK)
                    {
                        ESP_LOGE(LOG_TAG, "esp_now_send failed: %s", esp_err_to_name(err));
                    }
                }
            }
        }
    }
    // Unreachable
}

// ======================================================================
// Task: forwards data received via ESP-NOW → sends to USB (only if port open)
// ======================================================================
void espNowReceiveTask(void *arg)
{
    ESP_LOGI(LOG_TAG, "ESP-NOW → USB forwarding task started");

    esp_now_receive_message_t msg;
    while (true)
    {
        if (xQueueReceive(espNowReceiveQueue, &msg, portMAX_DELAY) == pdTRUE)
        {
            if (msg.bufferLen > 0 && portOpened)
            {
                // Queue data for transmission over CDC
                tinyusb_cdcacm_write_queue(0, msg.buffer, msg.bufferLen);

                // Try to flush immediately (non-blocking timeout = 0)
                esp_err_t err = tinyusb_cdcacm_write_flush(0, 0);
                if (err != ESP_OK)
                {
                    ESP_LOGE(LOG_TAG, "CDC ACM write flush failed: %s", esp_err_to_name(err));
                }
            }
        }
    }
    // Unreachable
}

// ======================================================================
// Initialize USB stack and CDC ACM (virtual serial port)
// ======================================================================
void usbInit(void)
{
    ESP_LOGI(LOG_TAG, "Initializing TinyUSB CDC ACM...");

    const tinyusb_config_t tusb_cfg = TINYUSB_DEFAULT_CONFIG();
    ESP_ERROR_CHECK(tinyusb_driver_install(&tusb_cfg));

    tinyusb_config_cdcacm_t acm_cfg = {
        .cdc_port = TINYUSB_CDC_ACM_0,
        .callback_rx = tinyusbCdcRxCallback,
        .callback_rx_wanted_char = NULL,
        .callback_line_state_changed = tinyusbCdcLineStateChangedCallback,
        .callback_line_coding_changed = NULL,
    };

    ESP_ERROR_CHECK(tinyusb_cdcacm_init(&acm_cfg));
    ESP_LOGI(LOG_TAG, "USB CDC ACM initialized successfully");
}

// ======================================================================
// Initialize Wi-Fi in station mode (required even for ESP-NOW)
// ======================================================================
void wifiInit(void)
{
    // Initialize NVS (non-volatile storage) – required by Wi-Fi
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND)
    {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ESP_ERROR_CHECK(nvs_flash_init());
    }

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_start());

    ESP_LOGI(LOG_TAG, "Wi-Fi initialized (STA mode)");
}

// ======================================================================
// Initialize ESP-NOW and register the peer device
// ======================================================================
void espNowInit(void)
{
    ESP_ERROR_CHECK(esp_now_init());
    ESP_ERROR_CHECK(esp_now_register_recv_cb(espNowReceiveCallback));

    esp_now_peer_info_t peerInfo = {0};
    memcpy(peerInfo.peer_addr, ESP_NOW_PEER_MAC, 6);
    peerInfo.channel = ESP_NOW_CHANNEL;
    peerInfo.encrypt = false;

    ESP_ERROR_CHECK(esp_now_add_peer(&peerInfo));

    ESP_LOGI(LOG_TAG, "ESP-NOW initialized, peer added: " MACSTR,
             MAC2STR(ESP_NOW_PEER_MAC));
}

// ======================================================================
// Program entry point
// ======================================================================
void app_main(void)
{
    // Create queues for passing data between interrupt callbacks and tasks
    usbReceiveQueue = xQueueCreate(5, sizeof(usb_receive_message_t));
    if (usbReceiveQueue == NULL)
    {
        ESP_LOGE(LOG_TAG, "Failed to create usbReceiveQueue");
        return;
    }

    espNowReceiveQueue = xQueueCreate(5, sizeof(esp_now_receive_message_t));
    if (espNowReceiveQueue == NULL)
    {
        ESP_LOGE(LOG_TAG, "Failed to create espNowReceiveQueue");
        return;
    }

    // Initialize all peripherals / protocols
    usbInit();
    wifiInit();
    espNowInit();

    // Start forwarding tasks
    if (xTaskCreate(usbReceiveTask, "usb→espnow", 4096, NULL, 10, NULL) != pdPASS)
    {
        ESP_LOGE(LOG_TAG, "Failed to create usbReceiveTask");
    }
    if (xTaskCreate(espNowReceiveTask, "espnow→usb", 4096, NULL, 10, NULL) != pdPASS)
    {
        ESP_LOGE(LOG_TAG, "Failed to create espNowReceiveTask");
    }

    ESP_LOGI(LOG_TAG, "USB ↔ ESP-NOW transparent bridge started");
}