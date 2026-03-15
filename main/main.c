#include <stdio.h>
#include <stdbool.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "driver/gpio.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_vendor.h"
#include "esp_lcd_panel_ops.h"
#include "esp_err.h"
#include "esp_log.h"
#include "driver/i2c_master.h"

#include "esp_wifi.h"
#include "esp_event.h"
#include "nvs_flash.h"
#include "esp_netif.h"
#include "esp_http_client.h"

/*
ISR Interrupt Service Routine
Mutex ile Semaphore arasındaki fark biri direkt race condition önlemek için aynı thread içersinde
aç/kapa yapabilirken diğeri aç kapanın dışında kaç tane threadin o kaynağa erişebileceğini belirler.
Mutexte ownership vardır yani aynı thread içinden aç kapa yapılırken semaphore da farklı threadler
işin içine dahil olabilir.
*/

#define PIN_NUM_SDA 21
#define PIN_NUM_SCL 22
#define PIN_START_STOP 4
#define PIN_RESET 5
#define PIN_SAVE 18
#define WIFI_SSID "ENTER YOURS"
#define WIFI_PASSWORD "ENTER YOURS"
#define IP_ADDRESS "ENTER YOURS"
#define PORT_NUMBER ":8080"
#define URL_PATH "/save"

SemaphoreHandle_t data_mutex;
SemaphoreHandle_t wifi_connected_semaphore;
SemaphoreHandle_t http_trigger_semaphore;
esp_lcd_panel_handle_t panel_handle = NULL;

int timer_val = 0;
bool button_state = false;

const uint8_t number_bit_map[10][5] = {
    {0x3E, 0x51, 0x49, 0x45, 0x3E}, {0x00, 0x42, 0x7F, 0x40, 0x00}, {0x42, 0x61, 0x51, 0x49, 0x46}, {0x21, 0x41, 0x45, 0x4B, 0x31}, {0x18, 0x14, 0x12, 0x7F, 0x10}, {0x27, 0x45, 0x45, 0x45, 0x39}, {0x3C, 0x4A, 0x49, 0x49, 0x30}, {0x01, 0x71, 0x09, 0x05, 0x03}, {0x36, 0x49, 0x49, 0x49, 0x36}, {0x06, 0x49, 0x49, 0x29, 0x1E}};

void draw_stopwatch(esp_lcd_panel_handle_t panel, int x, int y, unsigned int totalSecs)
{
    unsigned int hours = totalSecs / 3600;
    unsigned int minutes = totalSecs / 60;
    unsigned int seconds = totalSecs % 60;

    char str[16];
    sprintf(str, "%02d:%02d", minutes, seconds);

    for (int i = 0; str[i] != '\0'; i++)
    {
        int target_x = x + (i * 12);
        if (str[i] == ':')
        {
            uint8_t colon[10] = {0, 0, 0, 0, 0x18, 0x18, 0, 0, 0, 0};
            esp_lcd_panel_draw_bitmap(panel, target_x, y + 2, target_x + 10, y + 6, colon);
            esp_lcd_panel_draw_bitmap(panel, target_x, y + 10, target_x + 10, y + 14, colon);
        }
        else
        {
            int digit = str[i] - '0'; // Mevcut sayıyı bulma
            uint8_t top[10] = {0};
            uint8_t bottom[10] = {0};

            for (int col = 0; col < 5; col++)
            {
                uint8_t orig = number_bit_map[digit][col];
                uint8_t t = 0, b = 0;
                if (orig & 0x01)
                {
                    t |= 0x03;
                }
                if (orig & 0x02)
                {
                    t |= 0x0C;
                }
                if (orig & 0x04)
                {
                    t |= 0x30;
                }
                if (orig & 0x08)
                {
                    t |= 0xC0;
                }
                if (orig & 0x10)
                {
                    b |= 0x03;
                }
                if (orig & 0x20)
                {
                    b |= 0x0C;
                }
                if (orig & 0x40)
                {
                    b |= 0x30;
                }
                if (orig & 0x80)
                {
                    b |= 0xC0;
                }
                top[col * 2] = top[col * 2 + 1] = t;
                bottom[col * 2] = bottom[col * 2 + 1] = b;
            }
            esp_lcd_panel_draw_bitmap(panel, target_x, y, target_x + 10, y + 8, top);
            esp_lcd_panel_draw_bitmap(panel, target_x, y + 8, target_x + 10, y + 16, bottom);
        }
    }
}

static void wifi_event_handler(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START)
    {
        esp_wifi_connect();
    }
    else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED)
    {
        ESP_LOGI("WIFI", "Connection lost.");
        esp_wifi_connect();
    }
    else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP)
    {
        ip_event_got_ip_t *event = (ip_event_got_ip_t *)data;
        ESP_LOGI("WIFI", "IP: " IPSTR, IP2STR(&event->ip_info.ip));
        xSemaphoreGive(wifi_connected_semaphore);
    }
}

void wifi_init()
{
    // WIFI ayarlarının saklanması için kalıcı hafıza.
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND)
    {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);

    // Network interface'ini ayarlıyor.
    esp_netif_init();
    esp_event_loop_create_default();
    esp_netif_create_default_wifi_sta();

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    esp_wifi_init(&cfg);

    // Event dediğimiz şey aslında belli bir olay olduğun istenen fonksiyonu çağıran asenkron bir yapı.
    esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID, &wifi_event_handler, NULL, NULL);
    esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP, &wifi_event_handler, NULL, NULL);

    // Birden fazla WIFI modu var. Hangisini istediğimizi seçiyoruz.
    esp_wifi_set_mode(WIFI_MODE_STA);
    wifi_config_t wifi_config = {.sta = {.ssid = WIFI_SSID, .password = WIFI_PASSWORD}};
    esp_wifi_set_config(WIFI_IF_STA, &wifi_config);

    esp_wifi_start();
}

void http_post_task(void *pvParameters)
{
    xSemaphoreTake(wifi_connected_semaphore, portMAX_DELAY);
    while (1)
    {
        // Butona basıldığında semaphore_give yapıyoruz böylece burası çalışıyor.
        if (xSemaphoreTake(http_trigger_semaphore, portMAX_DELAY))
        {
            int val_to_send;
            xSemaphoreTake(data_mutex, portMAX_DELAY);
            val_to_send = timer_val;
            timer_val = 0;
            button_state = false;
            xSemaphoreGive(data_mutex);

            char save_url[60];
            sprintf(save_url, "http://%s%s%s", IP_ADDRESS, PORT_NUMBER, URL_PATH);

            esp_http_client_config_t config = {
                .url = save_url,
                .method = HTTP_METHOD_POST,
                .timeout_ms = 5000,
            };

            esp_http_client_handle_t client = esp_http_client_init(&config);
            char post_data[32];
            sprintf(post_data, "{\"seconds\": %d}", val_to_send);

            esp_http_client_set_header(client, "Content-Type", "application/json");
            esp_http_client_set_post_field(client, post_data, strlen(post_data));

            esp_err_t err = esp_http_client_perform(client);
            if (err == ESP_OK)
            {
                ESP_LOGI("HTTP", "Data sent: %d seconds.", val_to_send);
            }
            else
            {
                ESP_LOGE("HTTP", "Error occured: %s", esp_err_to_name(err));
            }
            esp_http_client_cleanup(client);
        }
    }
}

void timer_task(void *pvParameters)
{
    while (1)
    {
        if (button_state)
        {
            vTaskDelay(pdMS_TO_TICKS(1000));
            if (button_state)
            {
                xSemaphoreTake(data_mutex, portMAX_DELAY);
                timer_val += 1;
                xSemaphoreGive(data_mutex);
            }
        }
        else
        {
            vTaskDelay(pdMS_TO_TICKS(50));
        }
    }
}

void button_control_task(void *pvParameters)
{
    gpio_config_t io_conf = {
        .pin_bit_mask = (1ULL << PIN_START_STOP) |
                        (1ULL << PIN_RESET) |
                        (1ULL << PIN_SAVE),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .intr_type = GPIO_INTR_NEGEDGE};

    gpio_config(&io_conf);

    bool last_start_stop = 0, last_save = 0;

    while (1)
    {
        bool curr_start_stop = !gpio_get_level(PIN_START_STOP);
        bool curr_save = !gpio_get_level(PIN_SAVE);

        if (last_start_stop == 0 && curr_start_stop == 1)
        {
            xSemaphoreTake(data_mutex, portMAX_DELAY);
            button_state = !button_state;
            vTaskDelay(pdMS_TO_TICKS(200));
            xSemaphoreGive(data_mutex);
        }
        last_start_stop = curr_start_stop;

        if (last_save == 0 && curr_save == 1)
        {
            xSemaphoreGive(http_trigger_semaphore);
            vTaskDelay(pdMS_TO_TICKS(200));
        }
        last_save = curr_save;

        if (!gpio_get_level(PIN_RESET) == 1)
        {
            xSemaphoreTake(data_mutex, portMAX_DELAY);
            timer_val = 0;
            xSemaphoreGive(data_mutex);
        }

        vTaskDelay(pdMS_TO_TICKS(20));
    }
}

void oled_task(void *pvParameters)
{
    i2c_master_bus_handle_t bus;
    i2c_master_bus_config_t b_cfg = {.clk_source = I2C_CLK_SRC_DEFAULT, .i2c_port = 0, .sda_io_num = PIN_NUM_SDA, .scl_io_num = PIN_NUM_SCL, .flags.enable_internal_pullup = true};
    i2c_new_master_bus(&b_cfg, &bus);

    esp_lcd_panel_io_handle_t io;
    esp_lcd_panel_io_i2c_config_t io_cfg = {.dev_addr = 0x3C, .scl_speed_hz = 400000, .control_phase_bytes = 1, .lcd_cmd_bits = 8, .lcd_param_bits = 8, .dc_bit_offset = 6};
    esp_lcd_new_panel_io_i2c(bus, &io_cfg, &io);

    esp_lcd_panel_dev_config_t p_cfg = {.bits_per_pixel = 1, .reset_gpio_num = -1};
    esp_lcd_new_panel_ssd1306(io, &p_cfg, &panel_handle);
    esp_lcd_panel_reset(panel_handle);
    esp_lcd_panel_init(panel_handle);
    esp_lcd_panel_disp_on_off(panel_handle, true);

    int last = -1, cur = 0;
    uint8_t buf[1024] = {0};
    esp_lcd_panel_draw_bitmap(panel_handle, 0, 0, 128, 64, buf);

    while (1)
    {
        xSemaphoreTake(data_mutex, portMAX_DELAY);
        cur = timer_val;
        xSemaphoreGive(data_mutex);
        if (cur != last)
        {
            draw_stopwatch(panel_handle, 34, 24, cur);
            last = cur;
        }
        vTaskDelay(pdMS_TO_TICKS(100));
    }
}

void app_main()
{
    data_mutex = xSemaphoreCreateMutex();
    wifi_connected_semaphore = xSemaphoreCreateBinary();
    http_trigger_semaphore = xSemaphoreCreateBinary();

    wifi_init();

    xTaskCreate(timer_task, "timer", 4096, NULL, 5, NULL);
    xTaskCreate(button_control_task, "buttons", 4096, NULL, 5, NULL);
    xTaskCreate(oled_task, "oled", 4096, NULL, 5, NULL);
    xTaskCreate(http_post_task, "http", 8192, NULL, 5, NULL);
}