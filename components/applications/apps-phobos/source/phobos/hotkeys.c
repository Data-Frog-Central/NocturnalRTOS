#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

#include <libretro.h>
#include <file/file_path.h>
#include <file/config_file.h>
#include <helix/nocturnal_paths.h>
#include <helix/helix_logging.h>
#include <helix/helix_images.h>
#include <helix/helix_saves.h>
#include <nocturnal_joypad.h>

#include "../drivers/sf2000_gfx.h"
#include "hotkeys.h"
#include "overlays.h"
#include "phobos.h"

static uint16_t hotkey_exit_mask            = ((1U << RETRO_DEVICE_ID_JOYPAD_SELECT) | (1U << RETRO_DEVICE_ID_JOYPAD_START));
static uint16_t hotkey_shutdown_mask        = ((1U << RETRO_DEVICE_ID_JOYPAD_L) | (1U << RETRO_DEVICE_ID_JOYPAD_R) | (1U << RETRO_DEVICE_ID_JOYPAD_SELECT));
static uint16_t hotkey_screenshot_mask      = ((1U << RETRO_DEVICE_ID_JOYPAD_L) | (1U << RETRO_DEVICE_ID_JOYPAD_R) | (1U << RETRO_DEVICE_ID_JOYPAD_START));
static uint16_t hotkey_save_state_mask      = ((1U << RETRO_DEVICE_ID_JOYPAD_L) | (1U << RETRO_DEVICE_ID_JOYPAD_R) | (1U << RETRO_DEVICE_ID_JOYPAD_X));
static uint16_t hotkey_load_state_mask      = ((1U << RETRO_DEVICE_ID_JOYPAD_L) | (1U << RETRO_DEVICE_ID_JOYPAD_R) | (1U << RETRO_DEVICE_ID_JOYPAD_Y));
static uint16_t hotkey_increase_state_mask  = ((1U << RETRO_DEVICE_ID_JOYPAD_L) | (1U << RETRO_DEVICE_ID_JOYPAD_R) | (1U << RETRO_DEVICE_ID_JOYPAD_RIGHT));
static uint16_t hotkey_decrease_state_mask  = ((1U << RETRO_DEVICE_ID_JOYPAD_L) | (1U << RETRO_DEVICE_ID_JOYPAD_R) | (1U << RETRO_DEVICE_ID_JOYPAD_LEFT));
static uint16_t hotkey_increase_bright_mask = ((1U << RETRO_DEVICE_ID_JOYPAD_L) | (1U << RETRO_DEVICE_ID_JOYPAD_R) | (1U << RETRO_DEVICE_ID_JOYPAD_UP));
static uint16_t hotkey_decrease_bright_mask = ((1U << RETRO_DEVICE_ID_JOYPAD_L) | (1U << RETRO_DEVICE_ID_JOYPAD_R) | (1U << RETRO_DEVICE_ID_JOYPAD_DOWN));

static uint16_t screenshot_counter = 0;

static void hotkey_exit(void) {
	if (sysinfo.library_name && strcmp(sysinfo.library_name, "FrogUI") == 0) safe_shutdown_flag = true;
	else {
		snprintf(core_path, sizeof(core_path), "FrogUI");
    	snprintf(rom_path, sizeof(rom_path), "/media/mmcblk0p2/ROMS/menu/p");
		close_emulator();
	}
}

static void hotkey_shutdown(void) {
    safe_shutdown_flag = true;
}

static void hotkey_screenshot(void) {
    if (!osd_ready(1000)) return;
    bool ret = false;
    char filename[MAXPATH];
    sprintf(filename, "%s/%s_screenshot_%d.bmp", SCREENSHOTS_DIRECTORY, rom_filename, screenshot_counter);
    ret = save_bmp_image(filename, screenshot_buf.frame, screenshot_buf.width, screenshot_buf.height, screenshot_buf.pitch, screenshot_buf.rgb32);
    if (!ret) goto fail;
    set_osd_message(1000, "Screenshot Saved", save_info.slot);
    screenshot_counter++;
    return;
    fail:
        set_osd_message(1000, "Screenshot Failed", save_info.slot);
        return;
}

static void hotkey_save_state(void) {
    if (!osd_ready(1000)) return;
    helix_state_save(&save_info, &screenshot_buf);
    set_osd_message(1000, "Save: %d", save_info.slot);
}

static void hotkey_load_state(void) {
    if (!osd_ready(1000)) return;
    helix_state_load(&save_info, dont_overwrite_saveram);
    set_osd_message(1000, "Load: %d", save_info.slot);
}

static void hotkey_increase_state(void) {
    if (!osd_ready(100)) return;
    if (save_info.slot < 10) save_info.slot += 1;
    else save_info.slot = 0;
    set_osd_message(1000, "Slot: %d", save_info.slot);
}

static void hotkey_decrease_state(void) {
    if (!osd_ready(100)) return;
    if (save_info.slot > 0) save_info.slot -= 1;
    else save_info.slot = 10;
    set_osd_message(1000, "Slot: %d", save_info.slot);
}

static void hotkey_increase_bright(void) {
    if (!osd_ready(100)) return;
    if (brightness_percentage < 100) brightness_percentage += 1;
    else brightness_percentage = 0;
    set_backlight_brightness(brightness_percentage);
    set_osd_message(1000, "Bright: %d", brightness_percentage);
}

static void hotkey_decrease_bright(void) {
    if (!osd_ready(100)) return;
    if (brightness_percentage > 0) brightness_percentage -= 1;
    else brightness_percentage = 100;
    set_backlight_brightness(brightness_percentage);
    set_osd_message(1000, "Bright: %d", brightness_percentage);
}

static const hotkey_entry_t hotkeys[] = {
    { &hotkey_exit_mask,            hotkey_exit },
    { &hotkey_shutdown_mask,        hotkey_shutdown },
    { &hotkey_screenshot_mask,      hotkey_screenshot },
    { &hotkey_save_state_mask,      hotkey_save_state },
    { &hotkey_load_state_mask,      hotkey_load_state },
    { &hotkey_increase_state_mask,  hotkey_increase_state },
    { &hotkey_decrease_state_mask,  hotkey_decrease_state },
    { &hotkey_increase_bright_mask, hotkey_increase_bright },
    { &hotkey_decrease_bright_mask, hotkey_decrease_bright },
};

void frontend_check_hotkeys(void) {
	uint16_t state = joypad_btn_state;

    for (size_t i = 0; i < sizeof(hotkeys)/sizeof(hotkeys[0]); ++i) {
		const uint16_t *mask_ptr = hotkeys[i].mask;
		if (mask_ptr != NULL && *mask_ptr != IGNORE_BTN && hotkeys[i].action != NULL && state == *mask_ptr) {
			joypad_btn_state = 0;
            hotkeys[i].action();
			break;
        }
    }
}

static const hotkey_button_map_t HOTKEY_BUTTONS[] = {
    { "B",      (uint16_t)(1U << RETRO_DEVICE_ID_JOYPAD_B) },
    { "Y",      (uint16_t)(1U << RETRO_DEVICE_ID_JOYPAD_Y) },
    { "SELECT", (uint16_t)(1U << RETRO_DEVICE_ID_JOYPAD_SELECT) },
    { "START",  (uint16_t)(1U << RETRO_DEVICE_ID_JOYPAD_START) },
    { "UP",     (uint16_t)(1U << RETRO_DEVICE_ID_JOYPAD_UP) },
    { "DOWN",   (uint16_t)(1U << RETRO_DEVICE_ID_JOYPAD_DOWN) },
    { "LEFT",   (uint16_t)(1U << RETRO_DEVICE_ID_JOYPAD_LEFT) },
    { "RIGHT",  (uint16_t)(1U << RETRO_DEVICE_ID_JOYPAD_RIGHT) },
    { "A",      (uint16_t)(1U << RETRO_DEVICE_ID_JOYPAD_A) },
    { "X",      (uint16_t)(1U << RETRO_DEVICE_ID_JOYPAD_X) },
    { "L",      (uint16_t)(1U << RETRO_DEVICE_ID_JOYPAD_L) },
    { "R",      (uint16_t)(1U << RETRO_DEVICE_ID_JOYPAD_R) },
};

static uint16_t lookup_button_bit(const char *token) {
    for (size_t i = 0; i < sizeof(HOTKEY_BUTTONS) / sizeof(HOTKEY_BUTTONS[0]); i++) {
        if (strcasecmp(token, HOTKEY_BUTTONS[i].name) == 0) {
            return (uint16_t)HOTKEY_BUTTONS[i].bit;
        }
    }
    return 0;
}

static bool parse_hotkey_mask(const char *value, uint16_t *out_mask) {
    if (!value || !out_mask || *value == '\0') return false;
    if (strcasecmp(value, "none") == 0 || strcasecmp(value, "disabled") == 0) {
        *out_mask = IGNORE_BTN;
        return true;
    }

    uint16_t mask = 0;
    const char *start = value;

    while (true) {
        const char *plus = strchr(start, '+');
        size_t len = plus ? (size_t)(plus - start) : strlen(start);
        if (len == 0) return false;

        char name[32];
        if (len >= sizeof(name)) return false;
        memcpy(name, start, len);
        name[len] = '\0';

        uint16_t bit = lookup_button_bit(name);
        if (bit == 0) return false;
        mask |= bit;

        if (!plus) break;
        start = plus + 1;
    }

    *out_mask = mask;
    return true;
}

static void set_hotkeys_helper(config_file_t *config_file, const char* name, uint16_t *out_mask) {
	const struct config_entry_list *e = config_get_entry(config_file, name);
	if (!e || !e->value) return;
	bool ret = parse_hotkey_mask(e->value, out_mask);
	frontend_log_cb(ret ? RETRO_LOG_INFO : RETRO_LOG_WARN, "HOTKEYS", "%s set to %s %s\n", name, e->value ? e->value : "NULL", ret ? "Successfully" : "Failed");
}

void set_hotkeys(config_file_t *config_file) {
	set_hotkeys_helper(config_file, "phobos_hotkey_exit",               &hotkey_exit_mask);
    set_hotkeys_helper(config_file, "phobos_hotkey_shutdown",           &hotkey_shutdown_mask);
    set_hotkeys_helper(config_file, "phobos_hotkey_screenshot",         &hotkey_screenshot_mask);
    set_hotkeys_helper(config_file, "phobos_hotkey_save_state",         &hotkey_save_state_mask);
    set_hotkeys_helper(config_file, "phobos_hotkey_load_state",         &hotkey_load_state_mask);
    set_hotkeys_helper(config_file, "phobos_hotkey_increase_state",     &hotkey_increase_state_mask);
    set_hotkeys_helper(config_file, "phobos_hotkey_decrease_state",     &hotkey_decrease_state_mask);
    set_hotkeys_helper(config_file, "phobos_hotkey_increase_bright",    &hotkey_increase_bright_mask);
    set_hotkeys_helper(config_file, "phobos_hotkey_decrease_bright",    &hotkey_decrease_bright_mask);
}
