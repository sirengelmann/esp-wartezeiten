#include <stdio.h>
#include <time.h>
#include <stdlib.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"

#include "esp_log.h"
#include "esp_err.h" 
#include "driver/gpio.h"

#include "coaster_types.h"
#include "print_task.h"
#include "sntp_client.h"
#include "wifi_conn.h"

#include "lvgl.h"

#include "EPD_1in54_V2.h"
#include "DEV_Config.h"

typedef struct {
    QueueHandle_t q_coaster;
    QueueHandle_t q_park;
    QueueHandle_t q_time;
    const char *target_ride_name;
    SemaphoreHandle_t done_sem;
    QueueHandle_t q_status_summary;
} print_task_ctx_t;

static print_task_ctx_t s_ctx;



/* ------- LVGL Display ------- */
#define HOR_RES 200
#define VER_RES 200
/* v9-Flush: kopiert 1bpp-Block direkt in 1bpp-Framebuffer */
/* 1) draw_mem: +8 Bytes für Palette */

#define WORK_ROWS 10
#define STRIDE_BYTES  ((HOR_RES + 7) >> 3)

static uint8_t       draw_mem[STRIDE_BYTES * WORK_ROWS + 8];
static lv_draw_buf_t draw_buf;

/* 1-Bit-Framebuffer: 200*200/8 = 5000 Bytes (MSB = linkstes Pixel) */
static uint8_t framebuffer_1bpp[(HOR_RES * VER_RES) >> 3];


#if LV_COLOR_DEPTH != 1
#error "Bitte LV_COLOR_DEPTH in lv_conf.h auf 1 setzen (monochrom, 1 bpp)."
#endif


LV_FONT_DECLARE(roboto_96);//lv_font_montserrat_48);

LV_IMAGE_DECLARE(EP_logo_bw);
LV_IMAGE_DECLARE(voltron_nevera_logo_160);
LV_IMAGE_DECLARE(cloud_96);
LV_IMAGE_DECLARE(lock_96);
LV_IMAGE_DECLARE(snowflake_96);
LV_IMAGE_DECLARE(ticket_96);
LV_IMAGE_DECLARE(wrench_96);



/* 2) Flush: Palette überspringen + memcpy pro Zeile */
static void my_flush(lv_display_t * disp, const lv_area_t * area, uint8_t * px_map)
{
    const int32_t x1 = area->x1;
    const int32_t y1 = area->y1;
    const int32_t w  = area->x2 - area->x1 + 1;
    const int32_t h  = area->y2 - area->y1 + 1;

    const uint32_t src_stride = STRIDE_BYTES;               // so konfiguriert in lv_draw_buf_init
    const uint32_t dst_stride = STRIDE_BYTES;

    px_map += 8;  // *** Palette überspringen ***

    // LVGL garantiert Byte-Ausrichtung (x1 % 8 == 0, w % 8 == 0) -> rein byteweise kopieren
    for (int32_t yy = 0; yy < h; yy++) {
        const uint8_t *src_row = px_map + (size_t)yy * src_stride + (x1 >> 3);
        uint8_t *dst_row = framebuffer_1bpp + (size_t)(y1 + yy) * dst_stride + (x1 >> 3);
        memcpy(dst_row, src_row, (size_t)(w >> 3));
    }

    lv_display_flush_ready(disp);
}



typedef enum {
    SCREEN_OK = 0,
    SCREEN_NO_WIFI,
    SCREEN_SERVER_ERROR,
    SCREEN_NO_TIME,
    SCREEN_UNKNOWN_STATUS,
} screen_error_t;

/* Schrift für die Fehlertexte (siehe sdkconfig.defaults) */
#if LV_FONT_MONTSERRAT_20
#define ERROR_TEXT_FONT (&lv_font_montserrat_20)
#else
#define ERROR_TEXT_FONT LV_FONT_DEFAULT
#endif

/* Icon mit kurzem Text darunter, zwischen den beiden Logos.
   Die Montserrat-Schriften enthalten keine Umlaute. */
static void draw_error(screen_error_t error)
{
    const char *symbol = LV_SYMBOL_WARNING;
    const char *text = "Fehler";
    switch (error) {
    case SCREEN_NO_WIFI:        symbol = LV_SYMBOL_WIFI;    text = "Kein WLAN";        break;
    case SCREEN_SERVER_ERROR:   symbol = LV_SYMBOL_WARNING; text = "Serverfehler";     break;
    case SCREEN_NO_TIME:        symbol = LV_SYMBOL_REFRESH; text = "Keine Uhrzeit";    break;
    case SCREEN_UNKNOWN_STATUS: symbol = "?";               text = "Status unbekannt"; break;
    default: break;
    }

    lv_obj_t *icon = lv_label_create(lv_screen_active());
    lv_label_set_text(icon, symbol);
    lv_obj_set_style_text_font(icon, &lv_font_montserrat_48, 0);
    lv_obj_align(icon, LV_ALIGN_CENTER, 0, -14);

    if (error == SCREEN_NO_WIFI) {
        /* WLAN-Symbol durchstreichen: weißer Rand, darauf schwarzer Strich */
        static const lv_point_precise_t points[] = {{4, 4}, {52, 46}};
        for (int i = 0; i < 2; i++) {
            lv_obj_t *line = lv_line_create(lv_screen_active());
            lv_line_set_points(line, points, 2);
            lv_obj_set_size(line, 56, 50);
            lv_obj_set_style_line_width(line, i == 0 ? 13 : 5, 0);
            lv_obj_set_style_line_color(line, i == 0 ? lv_color_white() : lv_color_black(), 0);
            lv_obj_align(line, LV_ALIGN_CENTER, 0, -14);
        }
    }

    lv_obj_t *label = lv_label_create(lv_screen_active());
    lv_label_set_text(label, text);
    lv_obj_set_style_text_font(label, ERROR_TEXT_FONT, 0);
    lv_obj_align(label, LV_ALIGN_CENTER, 0, 24);
}

/* Rendert das Bild in den Framebuffer; coaster_data wird nur bei SCREEN_OK gelesen. */
static void render_screen(const coaster_data_t *coaster_data, screen_error_t error)
{
    /* --- LVGL setup (v9, 1 bpp) --- */
    




    lv_init();



    memset(framebuffer_1bpp, 0x00, sizeof(framebuffer_1bpp)); // schwarz


    lv_display_t *disp = lv_display_create(HOR_RES, VER_RES);

    lv_display_set_color_format(disp, LV_COLOR_FORMAT_I1);  // 1bpp


    lv_display_set_flush_cb(disp, my_flush);

    /* v9: lv_draw_buf_init(draw_buf, w, h, cf, stride_bytes, data, data_size)
       Farbformat = native (1bpp), Stride = Bytes/Zeile */
    lv_draw_buf_init(&draw_buf,
                     HOR_RES,                            /* w */
                     WORK_ROWS,                          /* h (Pufferhöhe) */
                     LV_COLOR_FORMAT_NATIVE,             /* 1 bpp durch LV_COLOR_DEPTH==1 */
                     (HOR_RES + 7) >> 3,                 /* stride (Bytes/Zeile) */
                     draw_mem,                           /* data */
                     sizeof(draw_mem));                  /* data_size */

    lv_display_set_draw_buffers(disp, &draw_buf, NULL);


    if (error != SCREEN_OK) {
        draw_error(error);
    } else switch (coaster_data->status) {
	case COASTER_OPENED: {
        lv_obj_t *label = lv_label_create(lv_screen_active());
        char buf[10];
        sprintf(buf, "%d", coaster_data->waitingtime);
        lv_label_set_text(label, buf);
        lv_obj_set_style_text_font(label, &roboto_96, 0);
        lv_obj_center(label);
    } break;
    case COASTER_VIRTUALQUEUE: {
        lv_obj_t *img_lock = lv_image_create(lv_screen_active());
        lv_image_set_src(img_lock, &ticket_96); // v9-API!
        lv_obj_align(img_lock, LV_ALIGN_CENTER, 0, 0);
    } break;
    case COASTER_MAINTENANCE: {
        lv_obj_t *img_lock = lv_image_create(lv_screen_active());
        lv_image_set_src(img_lock, &wrench_96); // v9-API!
        lv_obj_align(img_lock, LV_ALIGN_CENTER, 0, 0);
    } break;
    case COASTER_CLOSED_ICE: {
        lv_obj_t *img_lock = lv_image_create(lv_screen_active());
        lv_image_set_src(img_lock, &snowflake_96); // v9-API!
        lv_obj_align(img_lock, LV_ALIGN_CENTER, 0, 0);
    } break;
    case COASTER_CLOSED_WEATHER: {
        lv_obj_t *img_lock = lv_image_create(lv_screen_active());
        lv_image_set_src(img_lock, &cloud_96); // v9-API!
        lv_obj_align(img_lock, LV_ALIGN_CENTER, 0, 0);
    } break;
    case COASTER_CLOSED: {
        lv_obj_t *img_lock = lv_image_create(lv_screen_active());
        lv_image_set_src(img_lock, &lock_96); // v9-API!
        lv_obj_align(img_lock, LV_ALIGN_CENTER, 0, 0);
    } break;
	default: {
        draw_error(SCREEN_UNKNOWN_STATUS);
    } break;
}


    // EP-Logo unten mittig
    lv_obj_t *img_logo_ep = lv_image_create(lv_screen_active());
    lv_image_set_src(img_logo_ep, &EP_logo_bw);                 // v9-API!
    lv_obj_align(img_logo_ep, LV_ALIGN_BOTTOM_MID, 0, 0);

    // Voltron-Logo oben mittig
    lv_obj_t *img_logo_voltron = lv_image_create(lv_screen_active());
    lv_image_set_src(img_logo_voltron, &voltron_nevera_logo_160); // v9-API!
    lv_obj_align(img_logo_voltron, LV_ALIGN_TOP_MID, 0, 0);


    /* exakt EIN Frame rendern */
    lv_obj_invalidate(lv_screen_active());
    lv_timer_handler();
}

/* Rendert und gibt auf dem E-Paper aus. */
static bool show_screen(const coaster_data_t *coaster_data, screen_error_t error)
{
    render_screen(coaster_data, error);

    /* --- E-Paper-Ausgabe: nimm direkt den 1bpp-Framebuffer --- */
    ESP_ERROR_CHECK(gpio_set_direction(1, GPIO_MODE_OUTPUT));
    ESP_ERROR_CHECK(gpio_set_level(1, 1));
    vTaskDelay(pdMS_TO_TICKS(100));
    if (DEV_Module_Init() != 0) {
        printf("Fehler: Konnte Epaper nicht initialisieren.\n");
        return false;
    }
    EPD_1IN54_V2_Init();
    EPD_1IN54_V2_Clear();
    EPD_1IN54_V2_Display(framebuffer_1bpp);
    return true;
}

/* Gesamtzeit für alle Daten: 20 s Wi-Fi + 15 s SNTP + Reserve */
#define DATA_TIMEOUT_MS 45000

/* Wartet bis zur gemeinsamen Frist auf einen Datenzeiger; NULL bedeutet Fehler beim Sender. */
static bool receive_data(QueueHandle_t q, void *out_ptr, TickType_t t_start)
{
    const TickType_t limit = pdMS_TO_TICKS(DATA_TIMEOUT_MS);
    const TickType_t elapsed = xTaskGetTickCount() - t_start;
    void *data = NULL;
    if (xQueueReceive(q, &data, elapsed < limit ? limit - elapsed : 0) != pdTRUE || !data) return false;
    memcpy(out_ptr, &data, sizeof(data));
    return true;
}

/* Gibt app_main frei und beendet den Task. Ohne Status-Summary gilt der Durchlauf als fehlgeschlagen. */
static void finish(const print_task_ctx_t *ctx)
{
    if (ctx->done_sem) xSemaphoreGive(ctx->done_sem);
    vTaskDelete(NULL);
}

static void print_task(void *arg)
{
    print_task_ctx_t *ctx = (print_task_ctx_t *)arg;
    if (ctx == NULL) {
        vTaskDelete(NULL);
        return;
    }

    time_t t_current;
    time_t t_open_from;
    time_t t_closed_from;

    const char *ride_name = ctx->target_ride_name ? ctx->target_ride_name : "Unbekannt";

    /* Erst alle Daten holen, dann das Display anfassen. */
    const TickType_t t_start = xTaskGetTickCount();
    coaster_data_t* coaster_data = NULL;
    park_data_t* park_data = NULL;
    time_data_t* time_data = NULL;
    screen_error_t error = SCREEN_OK;
    if (!receive_data(ctx->q_coaster, &coaster_data, t_start) ||
        !receive_data(ctx->q_park, &park_data, t_start)) {
        error = SCREEN_SERVER_ERROR;
    } else if (!receive_data(ctx->q_time, &time_data, t_start)) {
        error = SCREEN_NO_TIME;
    }
    if (error != SCREEN_OK) {
        /* Ohne Verbindung scheitert alles andere auch, also die eigentliche Ursache zeigen. */
        if (!wifi_conn_wait_ip(0)) error = SCREEN_NO_WIFI;
        printf("Fehler: Daten unvollständig, zeige Fehlerbild %d.\n", (int)error);
        (void)show_screen(NULL, error);
        finish(ctx);
        return;
    }

    const char *coaster_name = coaster_data->name ? coaster_data->name : ride_name;
    printf("Wartezeit %s: %d min\n", coaster_name, coaster_data->waitingtime);
    printf("Status Coaster: %s\n", coaster_status_to_string(coaster_data->status));
    free(coaster_data->name);
    coaster_data->name = NULL;

    printf("Park heute geöffnet: %s\n", park_data->opened_today ? "Ja" : "Nein");
    printf("Park öffnet: %s\n", park_data->open_from ? park_data->open_from : "-");
    printf("Park schließt: %s\n", park_data->closed_from ? park_data->closed_from : "-");

    char time_str[64];
    strftime(time_str, sizeof(time_str), "%Y-%m-%d %H:%M:%S %Z", time_data->time_local);
    printf("Aktuelle Zeit: %s\n", time_str);
    t_current = mktime(time_data->time_local);

    struct tm tm_park_open_from = {0};
    struct tm tm_park_closed_from = {0};
    if (park_data->open_from) {
        strptime(park_data->open_from, "%Y-%m-%dT%H:%M:%S", &tm_park_open_from);
        tm_park_open_from.tm_isdst = -1; /* Sommerzeit von mktime() bestimmen lassen */
        t_open_from = mktime(&tm_park_open_from);
    } else {
        t_open_from = t_current;
    }

    if (park_data->closed_from) {
        strptime(park_data->closed_from, "%Y-%m-%dT%H:%M:%S", &tm_park_closed_from);
        tm_park_closed_from.tm_isdst = -1; /* Sommerzeit von mktime() bestimmen lassen */
        t_closed_from = mktime(&tm_park_closed_from);
    } else {
        t_closed_from = t_current;
    }

    double park_open_since_secs = difftime(t_current, t_open_from); // If positive, then park is open
    printf("Park geöffnet seit %f Sekunden\n", park_open_since_secs);

    double park_closed_since_secs = difftime(t_current, t_closed_from); // If positive, then park was open and now is closed
    printf("Park geschlossen seit %f Sekunden\n", park_closed_since_secs);

    if (park_open_since_secs < 0 && park_closed_since_secs < 0)
        printf("Status Park: Noch nicht geöffnet\n");
    else if (park_open_since_secs > 0 && park_closed_since_secs < 0)
        printf("Status Park: Geöffnet\n");
    else if (park_open_since_secs > 0 && park_closed_since_secs > 0)
        printf("Status Park: Wieder geschlossen\n");
    else
        printf("Status Park: Wieder geschlossen, bevor er geöffnet war\n");

    if (!show_screen(coaster_data, SCREEN_OK)) {
        finish(ctx);
        return;
    }

    if (ctx->q_status_summary) {
        status_summary_t summary = {
            .coaster_status = coaster_data->status,
            .park_opened_today = park_data->opened_today,
            .t_current = t_current,
            .t_open_from = t_open_from,
            .t_closed_from = t_closed_from,
        };
        (void)xQueueOverwrite(ctx->q_status_summary, &summary);
    }

    finish(ctx);
}

void start_print_task(QueueHandle_t q_coaster,
                      QueueHandle_t q_park,
                      QueueHandle_t q_time,
                      const char *target_ride_name,
                      SemaphoreHandle_t done_sem,
                      QueueHandle_t q_status_summary)
{
    s_ctx.q_coaster = q_coaster;
    s_ctx.q_park = q_park;
    s_ctx.q_time = q_time;
    s_ctx.target_ride_name = target_ride_name;
    s_ctx.done_sem = done_sem;
    s_ctx.q_status_summary = q_status_summary;

    xTaskCreate(print_task, "print_task", 8192, &s_ctx, 5, NULL);
}
