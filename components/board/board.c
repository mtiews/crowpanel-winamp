/*
 * Board support for the Elecrow CrowPanel Advanced 5" ESP32-P4 (800x480, V1.0 hardware).
 * Pin mapping and panel timings taken from Elecrow's official ESP-IDF examples.
 */
#include "board.h"
#include "board_priv.h"

#include "driver/i2c_master.h"
#include "esp_check.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_rgb.h"
#include "esp_lcd_touch_gt911.h"
#include "esp_log.h"
#include "esp_lvgl_port.h"

static const char *TAG = "board";

/* ---------- I2C (shared by GT911 touch and STC8 co-processor) ---------- */
#define I2C_PORT            0
#define I2C_PIN_SDA         45
#define I2C_PIN_SCL         46
#define I2C_SPEED_HZ        400000

/* ---------- STC8H1K co-processor (backlight PWM, battery, misc GPIO) ---------- */
#define STC8_I2C_ADDR       0x2F
#define STC8_REG_SET_GPIO   0x18    /* + output number; level 0/1 */
#define STC8_REG_SET_PWM    0x20    /* + channel; channel 0 = LCD backlight, duty 0..100 */
#define STC8_PWM_LCD_BL     0

/* ---------- RGB panel ---------- */
#define LCD_PCLK_HZ         (18 * 1000 * 1000)
#define LCD_HSYNC_PW        4
#define LCD_HBP             8
#define LCD_HFP             8
#define LCD_VSYNC_PW        4
#define LCD_VBP             16
#define LCD_VFP             16

#define LCD_PIN_HSYNC       40
#define LCD_PIN_VSYNC       41
#define LCD_PIN_DE          2
#define LCD_PIN_PCLK        3
/* DATA0..15 = B0..B4, G0..G5, R0..R4 (RGB565) */
static const int s_lcd_data_pins[16] = {
    8, 7, 6, 5, 4,          /* B */
    14, 13, 12, 11, 10, 9,  /* G */
    19, 18, 17, 16, 15,     /* R */
};

/* ---------- GT911 touch ---------- */
#define TOUCH_PIN_RST       36
#define TOUCH_PIN_INT       42

static i2c_master_bus_handle_t s_i2c_bus;
static i2c_master_dev_handle_t s_stc8;
static esp_lcd_panel_handle_t s_panel;
static esp_lcd_touch_handle_t s_touch;

static esp_err_t i2c_bus_init(void)
{
    const i2c_master_bus_config_t cfg = {
        .i2c_port = I2C_PORT,
        .sda_io_num = I2C_PIN_SDA,
        .scl_io_num = I2C_PIN_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    return i2c_new_master_bus(&cfg, &s_i2c_bus);
}

static esp_err_t stc8_init(void)
{
    const i2c_device_config_t cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = STC8_I2C_ADDR,
        .scl_speed_hz = I2C_SPEED_HZ,
    };
    return i2c_master_bus_add_device(s_i2c_bus, &cfg, &s_stc8);
}

esp_err_t board_stc8_set_gpio(board_stc8_out_t out, bool level)
{
    ESP_RETURN_ON_FALSE(s_stc8, ESP_ERR_INVALID_STATE, TAG, "STC8 not initialized");
    const uint8_t buf[2] = { STC8_REG_SET_GPIO + out, level ? 1 : 0 };
    return i2c_master_transmit(s_stc8, buf, sizeof(buf), 100);
}

esp_err_t board_set_backlight(uint8_t percent)
{
    ESP_RETURN_ON_FALSE(s_stc8, ESP_ERR_INVALID_STATE, TAG, "STC8 not initialized");
    if (percent > 100) {
        percent = 100;
    }
    const uint8_t buf[2] = { STC8_REG_SET_PWM + STC8_PWM_LCD_BL, percent };
    return i2c_master_transmit(s_stc8, buf, sizeof(buf), 100);
}

static esp_err_t lcd_init(void)
{
    esp_lcd_rgb_panel_config_t cfg = {
        .clk_src = LCD_CLK_SRC_DEFAULT,
        .data_width = 16,
        .in_color_format = LCD_COLOR_FMT_RGB565,
        .out_color_format = LCD_COLOR_FMT_RGB565,
        .num_fbs = 2,               /* double frame buffer for tear-free direct mode */
        .dma_burst_size = 64,
        .hsync_gpio_num = LCD_PIN_HSYNC,
        .vsync_gpio_num = LCD_PIN_VSYNC,
        .de_gpio_num = LCD_PIN_DE,
        .pclk_gpio_num = LCD_PIN_PCLK,
        .disp_gpio_num = GPIO_NUM_NC,
        .timings = {
            .pclk_hz = LCD_PCLK_HZ,
            .h_res = BOARD_LCD_H_RES,
            .v_res = BOARD_LCD_V_RES,
            .hsync_pulse_width = LCD_HSYNC_PW,
            .hsync_back_porch = LCD_HBP,
            .hsync_front_porch = LCD_HFP,
            .vsync_pulse_width = LCD_VSYNC_PW,
            .vsync_back_porch = LCD_VBP,
            .vsync_front_porch = LCD_VFP,
            .flags = {
                .pclk_active_neg = true,
                .pclk_idle_high = true,
            },
        },
        .flags.fb_in_psram = true,
    };
    for (int i = 0; i < 16; i++) {
        cfg.data_gpio_nums[i] = s_lcd_data_pins[i];
    }

    ESP_RETURN_ON_ERROR(esp_lcd_new_rgb_panel(&cfg, &s_panel), TAG, "RGB panel create failed");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_reset(s_panel), TAG, "panel reset failed");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_init(s_panel), TAG, "panel init failed");
    return ESP_OK;
}

/* Touch statistics for diagnostics */
static volatile uint32_t s_touch_reads, s_touch_presses;

static void touch_count(esp_lcd_touch_handle_t tp, uint16_t *x, uint16_t *y, uint16_t *strength,
                        uint8_t *point_num, uint8_t max_point_num)
{
    s_touch_reads++;
    if (*point_num > 0) {
        s_touch_presses++;
    }
}

void board_touch_stats(uint32_t *reads, uint32_t *presses)
{
    *reads = s_touch_reads;
    *presses = s_touch_presses;
}

static esp_err_t touch_try_addr(uint32_t addr)
{
    esp_lcd_panel_io_handle_t io = NULL;
    esp_lcd_panel_io_i2c_config_t io_cfg = ESP_LCD_TOUCH_IO_I2C_GT911_CONFIG();
    io_cfg.dev_addr = addr;
    io_cfg.scl_speed_hz = I2C_SPEED_HZ;
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_i2c(s_i2c_bus, &io_cfg, &io), TAG, "touch IO create failed");

    esp_lcd_touch_io_gt911_config_t gt911_cfg = { .dev_addr = io_cfg.dev_addr };
    const esp_lcd_touch_config_t tp_cfg = {
        .x_max = BOARD_LCD_H_RES,
        .y_max = BOARD_LCD_V_RES,
        .rst_gpio_num = TOUCH_PIN_RST,
        .int_gpio_num = TOUCH_PIN_INT,
        .driver_data = &gt911_cfg,
        .process_coordinates = touch_count,
    };
    esp_err_t err = esp_lcd_touch_new_i2c_gt911(io, &tp_cfg, &s_touch);
    if (err != ESP_OK) {
        esp_lcd_panel_io_del(io);
    }
    return err;
}

static esp_err_t touch_init(void)
{
    /* GT911 latches 0x5D or 0x14 depending on INT level during reset */
    if (touch_try_addr(ESP_LCD_TOUCH_IO_I2C_GT911_ADDRESS) == ESP_OK) {
        return ESP_OK;
    }
    ESP_LOGW(TAG, "GT911 not at 0x%02X, trying backup address", ESP_LCD_TOUCH_IO_I2C_GT911_ADDRESS);
    return touch_try_addr(ESP_LCD_TOUCH_IO_I2C_GT911_ADDRESS_BACKUP);
}

static esp_err_t lvgl_init(lv_display_t **out_disp)
{
    lvgl_port_cfg_t port_cfg = ESP_LVGL_PORT_INIT_CONFIG();
    port_cfg.task_stack = 8 * 1024;
    port_cfg.timer_period_ms = 5;
    ESP_RETURN_ON_ERROR(lvgl_port_init(&port_cfg), TAG, "LVGL port init failed");

    const lvgl_port_display_cfg_t disp_cfg = {
        .panel_handle = s_panel,
        .buffer_size = BOARD_LCD_H_RES * BOARD_LCD_V_RES,
        .double_buffer = false,
        .hres = BOARD_LCD_H_RES,
        .vres = BOARD_LCD_V_RES,
        .monochrome = false,
        .color_format = LV_COLOR_FORMAT_RGB565,
        .flags = {
            .buff_spiram = true,
            .direct_mode = true,    /* render straight into the panel frame buffers */
        },
    };
    const lvgl_port_display_rgb_cfg_t rgb_cfg = {
        .flags = {
            .avoid_tearing = true,  /* swap between the two panel frame buffers on VSYNC */
        },
    };
    lv_display_t *disp = lvgl_port_add_disp_rgb(&disp_cfg, &rgb_cfg);
    ESP_RETURN_ON_FALSE(disp, ESP_FAIL, TAG, "LVGL display add failed");

    const lvgl_port_touch_cfg_t touch_cfg = {
        .disp = disp,
        .handle = s_touch,
    };
    ESP_RETURN_ON_FALSE(lvgl_port_add_touch(&touch_cfg), ESP_FAIL, TAG, "LVGL touch add failed");

    if (out_disp) {
        *out_disp = disp;
    }
    return ESP_OK;
}

esp_err_t board_init(lv_display_t **out_disp)
{
    ESP_RETURN_ON_ERROR(i2c_bus_init(), TAG, "I2C init failed");
    ESP_RETURN_ON_ERROR(stc8_init(), TAG, "STC8 init failed");
    /* Keep the backlight dark until the first frame is ready */
    board_set_backlight(0);
    /* Amp off until audio is actually played (avoids noise from an idle I2S line) */
    board_stc8_set_gpio(BOARD_STC8_OUT_AMP_SD, true);

    ESP_RETURN_ON_ERROR(lcd_init(), TAG, "LCD init failed");
    ESP_RETURN_ON_ERROR(touch_init(), TAG, "touch init failed");
    ESP_RETURN_ON_ERROR(lvgl_init(out_disp), TAG, "LVGL init failed");

    ESP_LOGI(TAG, "board ready: %dx%d", BOARD_LCD_H_RES, BOARD_LCD_V_RES);
    return ESP_OK;
}
