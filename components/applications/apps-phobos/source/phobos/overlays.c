#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stddef.h>
#include <string.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include <helix/nocturnal_paths.h>

#include <kernel/drivers/lcd_font.h>
#include "../drivers/sf2000_gfx.h"

static bool show_osd = false;
bool show_fps_counter = false; // Treat the fps counter as an extenion of the osd
static char osd_message[MAXPATH] = "";
static TickType_t osd_message_start_time = 0;
static TickType_t osd_message_display_time = 0;

static void draw_char_direct(uint8_t *fb, int x_pos, int y_pos, char c, uint32_t text_color, int pitch, bool rgb32) {
    unsigned bpp = rgb32 ? 4 : 2;
    int runtime_width = pitch / bpp;

    if (x_pos < 0 || y_pos < 0 || (x_pos + FONT_WIDTH) > runtime_width) return;

    uint8_t b0 = text_color & 0xFF;
    uint8_t b1 = (text_color >> 8) & 0xFF;
    uint8_t b2 = (text_color >> 16) & 0xFF;
    uint8_t b3 = (text_color >> 24) & 0xFF;

    for (int j = 0; j < FONT_HEIGHT; j++) {
        for (int i = 0; i < FONT_WIDTH; i++) {
            unsigned char rem = 1 << ((i + j * FONT_WIDTH) & 7);
            unsigned offset = (i + j * FONT_WIDTH) >> 3;

            if ((lcd_font[FONT_OFFSET((unsigned char)c) + offset] & rem) > 0) {                
                int target_x = x_pos + i;
                int target_y = y_pos + j;

                int byte_index = (target_y * pitch) + (target_x * bpp);

                if (rgb32) {
                    fb[byte_index]     = b0; // Blue
                    fb[byte_index + 1] = b1; // Green
                    fb[byte_index + 2] = b2; // Red
                    fb[byte_index + 3] = b3; // Alpha
                } else {
                    fb[byte_index]     = b0;
                    fb[byte_index + 1] = b1;    
                }
            }
        }
    }
}

void update_fps_counter(bool data_present) {
    if (!show_fps_counter) return;
    static TickType_t prev_ticks = 0;
	static int count_all = 0;
	static int count_not_skipped = 0;

    TickType_t curr_ticks = xTaskGetTickCount();
    ++ count_all;
    if (data_present) ++count_not_skipped;

    if (curr_ticks - prev_ticks >= configTICK_RATE_HZ) {
        if (!show_osd) snprintf(osd_message, sizeof(osd_message), "%2d/%2d", count_not_skipped, count_all);

        prev_ticks = curr_ticks;
        count_all = 0;
        count_not_skipped = 0;
    }
}

bool osd_ready(uint32_t display_time) {
    if (show_osd && (xTaskGetTickCount() - osd_message_start_time) < display_time) return false;
    return true;
}

void set_osd_message(uint32_t display_time, const char *fmt, ...) {
	show_osd = true;

    if (fmt) {
        va_list args;
        va_start(args, fmt);
        vsnprintf(osd_message, sizeof(osd_message), fmt, args);
        va_end(args);
    } else osd_message[0] = '\0';

	osd_message_start_time = xTaskGetTickCount();
    osd_message_display_time = (TickType_t)display_time;
}

void update_osd(void) {
	if (!show_osd) return;
	if (xTaskGetTickCount() - osd_message_start_time > osd_message_display_time) show_osd = false;
}

void display_osd_message(const void *data, unsigned width, unsigned height, size_t pitch, bool rgb32) {
    if (!show_osd && !show_fps_counter) return;

    uint8_t *fb_mutable = (uint8_t *)data;
    int str_len = strlen(osd_message);
    if (str_len == 0) return;
    
    int start_x = width - (str_len * FONT_WIDTH_STRIDE) - 4;
    int start_y = 4;

    unsigned bar_padding_x = 4;
    unsigned bar_padding_y = 4;
    unsigned bar_x = start_x - bar_padding_x;
    unsigned bar_y = start_y - bar_padding_y;
    unsigned bar_w = (str_len * FONT_WIDTH_STRIDE) + (bar_padding_x * 2);
    unsigned bar_h = FONT_HEIGHT + (bar_padding_y * 2);

    uint32_t txt_color = rgb32 ? RGB32(255, 255, 255) : RGB565(255, 255, 255); // White
    uint32_t bg_color = rgb32 ? RGB32(0, 0, 0) : RGB565(0, 0, 0); // Black

    FrameInfo fill_frame = { data, width, height, bar_w, bar_h, pitch, bar_x, bar_y, rgb32 };
    hcge_fb_fill_rect(fill_frame, bg_color);

    for (int i = 0; i < str_len; i++) {
        draw_char_direct(
            fb_mutable, 
            start_x + (i * FONT_WIDTH_STRIDE), 
            start_y, 
            osd_message[i], 
            txt_color, 
            pitch,
            rgb32
        );
    }
}
