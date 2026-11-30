#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include <kernel/drivers/lcd_printf.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include <libretro.h>
#include <argent_loader.h>
#include <gateway.h>
#include <nocturnal_joypad.h>
#include <helix/helix_logging.h>
#include <helix/nocturnal_paths.h>
#include <helix/helix_saves.h>

#include "../drivers/sf2000_audio.h"
#include "../drivers/sf2000_gfx.h"
#include "file_functions.h"
#include "loading_screen.h"
#include "hotkeys.h"
#include "overlays.h"
#include "phobos.h"

static retro_audio_buffer_status_callback_t audio_buff_status_cb = NULL;
void (*core_frameskip)(bool flag);

struct retro_system_info sysinfo;
struct retro_game_info gameinfo;
struct retro_system_av_info av_info;
struct retro_game_info_ext game_info_ext;

bool core_supports_rom_in_buffer = false;
bool enable_xrgb8888_support = false;
bool mono_audio_enabled = true;

bool close_emulator_flag = false;
bool safe_shutdown_flag = false;

bool dont_overwrite_saveram = false;
bool per_core_srm = false;
bool auto_savestate = false;

SaveInfo save_info;

char rom_path[MAXPATH];
char core_path[MAXPATH];
char assets_dir[MAXPATH];
char *dir = NULL;
char *rom_filename = NULL;
char *extension = NULL;
void *rom_buffer = NULL;
size_t rom_size;

unsigned short loading_txt_color = RGB565(255,255,255);  // white
unsigned short loading_bg_color = RGB565(0,0,0);   // black

static void frameskip_cb(bool skipping) {
    if (!audio_buff_status_cb)
        return;

	int occupancy = get_audio_occupancy();
    bool underrun_likely = (occupancy < 25);
    audio_buff_status_cb(skipping == true, occupancy, underrun_likely);
}

static void get_emu_framerate(double core_fps, double *emu_frame_rate) {
	// TODO: Allow people to force fps?
    /*switch (g_video_mode) {
        case EMU_VIDEO_PAL:
            *emu_frame_rate = 50.0f;
            break;

        case EMU_VIDEO_NTSC:
            *emu_frame_rate = 60.0f;
            break;

        case EMU_VIDEO_AUTO:
        default:
            *emu_frame_rate = core_fps;
            break;
    }*/

    /* clamp safety */
	*emu_frame_rate = core_fps;
    if (*emu_frame_rate < 10.0f || *emu_frame_rate > 200.0f) {
		int region = retro_get_region();
		if (region == RETRO_REGION_PAL) *emu_frame_rate = 50;
		else *emu_frame_rate = 60;
	}
}

static inline bool should_frameskip(int frames_behind, int occupancy) {
    /* audio-driven priority */
    if (occupancy < 25)
        return true;

    /* time-based fallback */
    if (frames_behind > 0)
        return true;

    return false;
}

bool frontend_environment_cb(unsigned cmd, void *data) {
	switch (cmd)
	{
		case RETRO_ENVIRONMENT_GET_LOG_INTERFACE:
		{
			struct retro_log_callback *cb = (struct retro_log_callback*)data;
			cb->log = core_log_cb;
			return true;
		}

		case RETRO_ENVIRONMENT_SET_MESSAGE: // TODO: move core osd messages to bottom left
		{
			const struct retro_message *msg = (const struct retro_message*)data;
			if (!msg || !msg->msg) return false;
			uint32_t duration_ms = (msg->frames * 1000U) / 60U;
			set_osd_message(pdMS_TO_TICKS(duration_ms), "%s", msg->msg);
			frontend_log_cb(RETRO_LOG_INFO, "ENVIRON" ,"SET_MESSAGE: %s\n", msg->msg);
			return true;
		}

		case RETRO_ENVIRONMENT_SET_MESSAGE_EXT:
		{
			const struct retro_message_ext *msg = (const struct retro_message_ext *)data;
    		if (!msg || !msg->msg) return false;
			switch (msg->target) {
				case RETRO_MESSAGE_TARGET_LOG:
					frontend_log_cb(RETRO_LOG_INFO, "ENVIRON" ,"SET_MESSAGE: %s\n", msg->msg);
					break;
				case RETRO_MESSAGE_TARGET_ALL:
					frontend_log_cb(RETRO_LOG_INFO, "ENVIRON" ,"SET_MESSAGE: %s\n", msg->msg);
					// Fallthrough
        		case RETRO_MESSAGE_TARGET_OSD:
					switch (msg->type) { // TODO: other types
						case RETRO_MESSAGE_TYPE_NOTIFICATION:
						case RETRO_MESSAGE_TYPE_NOTIFICATION_ALT: // TODO: make visually distinct
							set_osd_message(pdMS_TO_TICKS(msg->duration), "%s", msg->msg);
							break;
						default:
            				break;
					}
					break;
				default:
            		break;
			}
			return true;
		}

		case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
		{
			const char *dir = SYSTEM_DIRECTORY;
			*(const char**)data = dir;
			frontend_log_cb(RETRO_LOG_INFO, "ENVIRON" ,"SYSTEM_DIRECTORY: \"%s\"\n", dir);
			return true;
		}

		case RETRO_ENVIRONMENT_GET_CORE_ASSETS_DIRECTORY:
		{
			if (!assets_dir) return false;
			*(const char**)data = assets_dir;
			frontend_log_cb(RETRO_LOG_INFO, "ENVIRON" ,"ASSETS_DIRECTORY: \"%s\"\n", assets_dir);
			return true;
		}

		case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY:
		{
			const char *dir = SAVE_DIRECTORY;
			*(const char**)data = dir;
			frontend_log_cb(RETRO_LOG_INFO, "ENVIRON" ,"SAVE_DIRECTORY: \"%s\"\n", dir);
			return true;
		}

		case RETRO_ENVIRONMENT_GET_CAN_DUPE:
			*(bool*)data = true;
			frontend_log_cb(RETRO_LOG_INFO, "ENVIRON" ,"GET_CAN_DUPE: true\n");
			return true;

		case RETRO_ENVIRONMENT_GET_VARIABLE:
		{
			struct retro_variable *var = (struct retro_variable*)data;
			bool ret = config_get_var(var);
			frontend_log_cb(RETRO_LOG_INFO, "ENVIRON" ,"GET_VARIABLE: %s=%s\n", var->key, ret ? var->value : "");
			return true;
		}

		case RETRO_ENVIRONMENT_SET_MEMORY_MAPS:
		{
			frontend_log_cb(RETRO_LOG_INFO, "ENVIRON" ,"SET_MEMORY_MAPS\n");
			break;
		}

		case RETRO_ENVIRONMENT_SET_GEOMETRY:
		{
			const struct retro_game_geometry *geom = (const struct retro_game_geometry*)data;
            frontend_log_cb(RETRO_LOG_INFO, "ENVIRON" ,"SET_GEOMETRY: %ux%u, Aspect: %.3f.\n",
				geom->base_width, geom->base_height, geom->aspect_ratio);
			break;
		}

		case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT:
		{
    		enum retro_pixel_format fmt = *(enum retro_pixel_format*)data;

    		switch (fmt)
    		{
        		case RETRO_PIXEL_FORMAT_XRGB8888:
					enable_xrgb8888_support = true;
					frontend_log_cb(RETRO_LOG_INFO, "ENVIRON" ,"PIXEL_FORMAT: XRGB8888\n");
					return true;
        		case RETRO_PIXEL_FORMAT_RGB565:
					enable_xrgb8888_support = false;
					frontend_log_cb(RETRO_LOG_INFO, "ENVIRON" ,"PIXEL_FORMAT: RGB565\n");
            		return true;

        		default:
            		return false; // unsupported
    		}
		}

		case RETRO_ENVIRONMENT_SET_AUDIO_BUFFER_STATUS_CALLBACK:
		{
    		struct retro_audio_buffer_status_callback *buff_status_cb = (struct retro_audio_buffer_status_callback*)data;

    		if (buff_status_cb && buff_status_cb->callback) {
        		audio_buff_status_cb = buff_status_cb->callback;
        		core_frameskip = frameskip_cb;
				frontend_log_cb(RETRO_LOG_INFO, "ENVIRON" ,"support for auto frameskipping enabled\n");
    		} else {
        		audio_buff_status_cb = NULL;
        		core_frameskip = NULL;
				frontend_log_cb(RETRO_LOG_INFO, "ENVIRON" ,"support for auto frameskipping disabled\n");
    		}

    		return true;
		}

		case RETRO_ENVIRONMENT_SHUTDOWN:
        {
			frontend_log_cb(RETRO_LOG_INFO, "ENVIRON" ,"RETRO_ENVIRONMENT_SHUTDOWN\n");
			close_emulator();
            return true;
        }

		case RETRO_ENVIRONMENT_SET_CONTENT_INFO_OVERRIDE:
		{
    		const struct retro_system_content_info_override *overrides = (const struct retro_system_content_info_override *)data;
    		content_info_override_count = 0;

    		for (size_t i = 0; overrides[i].extensions; i++) {
        		if (content_info_override_count >= MAX_CONTENT_INFO_OVERRIDES) {
					frontend_log_cb(RETRO_LOG_WARN, "ENVIRON" ,"SET_CONTENT_INFO_OVERRIDE: too many overrides, truncating at %zu\n", (size_t)MAX_CONTENT_INFO_OVERRIDES);
            		break;
        		}
        		content_info_overrides[content_info_override_count++] = &overrides[i];
    		}

    		return true;
		}

// RETRO_ENVIRONMENT_PRIVATE
		case RETRO_ENVIRONMENT_GET_ROMS_DIRECTORY:
        {
			const char *dir = ROMS_DIRECTORY;
			*(const char**)data = dir;
			frontend_log_cb(RETRO_LOG_INFO, "ENVIRON" ,"ROMS_DIRECTORY: \"%s\"\n", dir);
			return true;
        }

        case RETRO_ENVIRONMENT_GET_CONFIG_DIRECTORY:
        {
			const char *dir = CONFIG_DIRECTORY;
			*(const char**)data = dir;
			frontend_log_cb(RETRO_LOG_INFO, "ENVIRON" ,"CONFIG_DIRECTORY: \"%s\"\n", dir);
			return true;
        }

        case RETRO_ENVIRONMENT_RUN_EMULATOR:
        {	
			const struct retro_private_emulator_paths *paths = (const struct retro_private_emulator_paths*)data;
            snprintf(core_path, sizeof(core_path), "%s", paths->core_path);
            snprintf(rom_path, sizeof(rom_path), "%s", paths->rom_path);
			close_emulator();
            return true;
        }

		case RETRO_ENVIRONMENT_GET_HCGE_ACCEL_FUNCTIONS:
		{
			struct retro_private_accel_functions *accel_functions = (struct retro_private_accel_functions*)data;
			accel_functions->hcge_fb_fill_rect = hcge_fb_fill_rect;
			accel_functions->hcge_accel_blit = hcge_accel_blit;
			accel_functions->hcge_accel_stretch_blit = hcge_accel_stretch_blit;
			return true;
		}

        default:
            // Unknown/unsupported command
            return false;
	}
}

int16_t frontend_input_state_cb(unsigned port, unsigned device, unsigned index, unsigned id) {
    if (port != 0 || device != RETRO_DEVICE_JOYPAD)
        return 0;

    input_bits_t state;
    joypad_get_buttons(port, &state);

    // Return 1 if the bit corresponding to 'id' is set, 0 otherwise
    return !!(state.data[0] & (1 << id));
}

bool load_game(const char *file_path, uint8_t load_slot) {
	bool is_wqw = false;
	bool is_zip = false;
	char filename_in_archive[MAXPATH];

	is_zip = is_zip_wqw_file(file_path, &is_wqw);
	if (!sysinfo.block_extract && (!sysinfo.need_fullpath || extension_supports_no_fullpath(extension))) core_supports_rom_in_buffer = true;
	else core_supports_rom_in_buffer = false;

    if (core_supports_rom_in_buffer || (is_zip && !sysinfo.need_fullpath && !sysinfo.block_extract)) {
		if (is_zip) {
			if (!extract_zip_file(file_path, &rom_buffer, &rom_size, filename_in_archive, sizeof(filename_in_archive))) return false;
			extract_extension(filename_in_archive, &extension);
			core_supports_rom_in_buffer = false;
			if (!sysinfo.block_extract && (!sysinfo.need_fullpath || extension_supports_no_fullpath(extension))) core_supports_rom_in_buffer = true;
			if (!core_supports_rom_in_buffer) {
				frontend_log_cb(RETRO_LOG_ERROR, "FRONTEND" ,"Core has no zip support!\n");
				return false;
			}
			frontend_log_cb(RETRO_LOG_INFO, "FRONTEND" ,"Game loaded into temp buffer. size=%ld\n", rom_size);
		} else {
			FILE *hfile = fopen(file_path, "rb");
			if (!hfile) {
				frontend_log_cb(RETRO_LOG_INFO, "FRONTEND" ,"Failed opening rom file=%s\n", file_path ? file_path : "(null)");
				core_supports_rom_in_buffer = false;
				goto skip_file_load; // Maybe should detect if the core needs a file
			}

	    	fseeko(hfile, 0, SEEK_END);
	    	rom_size = ftell(hfile);
	    	fseeko(hfile, 0, SEEK_SET);

	    	rom_buffer = malloc(rom_size);

	    	fread(rom_buffer, 1, rom_size, hfile);
			fclose(hfile);
				
			frontend_log_cb(RETRO_LOG_INFO, "FRONTEND" ,"Game loaded into temp buffer. size=%ld\n", rom_size);
		}
    }

	skip_file_load:
		// Game Info
		gameinfo.path = rom_path;
		gameinfo.data = core_supports_rom_in_buffer ? rom_buffer : NULL;
		gameinfo.size = core_supports_rom_in_buffer ? rom_size : 0;
		gameinfo.meta = NULL; // TODO: What's this for?

		// Extended Game Info
		game_info_ext.full_path = rom_path;
		game_info_ext.archive_path = is_zip ? rom_path : NULL;
		game_info_ext.archive_file = is_zip ? filename_in_archive : NULL;
		game_info_ext.dir = dir;
		game_info_ext.name = rom_filename; // Going with method 1 unless we decide to support multiple files in a zip
		game_info_ext.ext = extension;
		game_info_ext.meta = NULL; // TODO: What's this for?
		game_info_ext.data = core_supports_rom_in_buffer ? rom_buffer : NULL;
		game_info_ext.size = core_supports_rom_in_buffer ? rom_size : 0;
		game_info_ext.file_in_archive = is_zip;
		game_info_ext.persistent_data = false; // TODO: Does anything need this?
		
		snprintf(save_info.save_folder, sizeof(save_info.save_folder), "%s", SAVE_DIRECTORY);
		snprintf(save_info.savestate_folder, sizeof(save_info.savestate_folder), "%s", SAVESTATE_DIRECTORY);
    	snprintf(save_info.core_name, sizeof(save_info.core_name), "%s", sysinfo.library_name);
		snprintf(save_info.rom_name, sizeof(save_info.rom_name), "%s", rom_filename);
		save_info.slot = load_slot;

		bool ret = retro_load_game(&gameinfo);
		if (!ret) { 
			frontend_log_cb(RETRO_LOG_ERROR, "FRONTEND" ,"retro_load_game failed\n");
        	return false;
    	}
		frontend_log_cb(RETRO_LOG_INFO, "FRONTEND" ,"retro_load_game ok\n");
		return true;
}

static inline int64_t get_time_us(void) {
    return (int64_t)uxPortTimerHrTickGet();
}

bool run_emulator(const char *game_path, const char *core_path, uint8_t load_slot, bool load_savestate) {
	extract_path_components(game_path, &dir, &rom_filename, &extension);
	bool ret = false;

	audio_buff_status_cb = NULL;
	core_frameskip = NULL;

    frontend_log_cb(RETRO_LOG_DEBUG, "FRONTEND" ,"loading core\n");

	char core_file_path[MAXPATH];
	snprintf(core_file_path, sizeof(core_file_path), "%s/%s.mars", CORES_DIRECTORY, core_path);
	ret = load_core(core_file_path);
	if (!ret) goto cleanup_fail;
	
	// Pass frontend functions to core
	retro_set_video_refresh(frontend_video_cb);
	retro_set_audio_sample_batch(frontend_audio_batch_cb);
	retro_set_audio_sample_batch(mono_audio_enabled ? frontend_mono_audio_batch_cb : frontend_audio_batch_cb);
	retro_set_input_poll(frontend_input_poll_cb);
	retro_set_input_state(frontend_input_state_cb);
	retro_set_environment(frontend_environment_cb);

	// Begin retro init
	frontend_log_cb(RETRO_LOG_INFO, "FRONTEND" ,"Retro Init\n");
	retro_get_system_info(&sysinfo);
	snprintf(assets_dir, sizeof(assets_dir), "%s/%s", ASSETS_DIRECTORY, sysinfo.library_name);
	core_config_load();
	rom_config_load();
	retro_init();

	char state_line[32] = "";
	if (load_savestate) snprintf(state_line, sizeof(state_line), "State:%03d\n", load_slot);

	frontend_log_cb(RETRO_LOG_INFO, "FRONTEND" ,"%s, (%s%s), %s, %s, %s%s%s, %s\n",
		sysinfo.library_name ? sysinfo.library_name : "(null)",
    	core_path ? core_path : "null",
		core_path ? ".mars" : "",
		sysinfo.library_version ? sysinfo.library_version : "(null)",
    	dir ? dir : "(null)",
    	rom_filename ? rom_filename : "(null)",
		extension ? "." : "",
    	extension ? extension : "",
    	state_line[0] ? state_line : "No State"
	);
	
	show_loading_screen(
		false,
		true,
    	loading_txt_color,
    	loading_bg_color,
    	"%s\n(%s%s)\n%s\n%s\n%s%s%s\n%s\n",
		sysinfo.library_name ? sysinfo.library_name : "(null)",
		core_path ? core_path : "null",
		core_path ? ".mars" : "",
		sysinfo.library_version ? sysinfo.library_version : "(null)",
    	dir ? dir : "(null)",
    	rom_filename ? rom_filename : "(null)",
		extension ? "." : "",
    	extension ? extension : "",
    	state_line
	);

	ret = load_game(game_path, load_slot);
	finish_loading();
	if (!ret) goto cleanup_retro;
	helix_load_srm(&save_info, per_core_srm);
	if (load_savestate) helix_state_load(&save_info, dont_overwrite_saveram);

	retro_get_system_av_info(&av_info);
    audio_init(temp_audio_device, av_info.timing.sample_rate);
	joypad_init(temp_joypad_device);
	
	if (core_supports_rom_in_buffer) {
		free(rom_buffer);
		rom_buffer = NULL;
	}

    double emu_frame_rate = 0;
	get_emu_framerate(av_info.timing.fps, &emu_frame_rate);
	double frame_time_us = 1000000.0 / emu_frame_rate;
    int64_t frame_time_us_int = (int64_t)(frame_time_us + 0.5);
	int64_t next_frame_us = get_time_us();
    frontend_log_cb(RETRO_LOG_DEBUG, "FRONTEND", "frame_time_us=%f frame_time_us_int=%lld emu_frame_rate=%f\n", frame_time_us, (long long)frame_time_us_int, emu_frame_rate);
	
	draw_border(core_path); // Draw the border right before the main loop
    while (1) {
		update_osd();
		frontend_check_hotkeys();
        if (close_emulator_flag || safe_shutdown_flag) {
            if (close_emulator_flag) close_emulator_flag = false;
            break;
        }

        int64_t now_us = get_time_us();
        
        // If we've fallen behind by more than 1 full frame, auto-resync cleanly
        if (now_us > next_frame_us + frame_time_us_int) next_frame_us = now_us;

        int64_t lag_us = now_us - next_frame_us;

        if (core_frameskip) {
            int frames_behind = (int)(lag_us / frame_time_us_int);
            if (frames_behind < 0) frames_behind = 0;
            if (frames_behind > 5) frames_behind = 5; // clamp lag

            int steps = 1 + frames_behind;
            int occupancy = get_audio_occupancy();
            core_frameskip(should_frameskip(frames_behind, occupancy));

            for (int i = 0; i < steps; i++) retro_run();
        } else retro_run();

        next_frame_us += frame_time_us_int;
        now_us = get_time_us();
        int64_t sleep_us = next_frame_us - now_us;

        if (sleep_us > 2000) usleep(sleep_us - 1000); // If we have more than 2ms to spare, yield CPU (won't 100% the cpu?)
        while (get_time_us() < next_frame_us) {} // Spin-wait for the remaining sub-millisecond precision
    }

	frontend_log_cb(RETRO_LOG_INFO, "FRONTEND" ,"Retro Deinit\n");

	cleanup:
		helix_save_srm(&save_info, per_core_srm);
		if (load_savestate) helix_state_save(&save_info, &screenshot_buf);
    	retro_unload_game();
		audio_deinit();

	cleanup_retro:
		retro_deinit();
    	//unload_core(); // TODO: add core deinit
    	if (rom_buffer) { free(rom_buffer); rom_buffer = NULL; }

	cleanup_fail:
		if (!ret) {
			show_loading_screen(false, true, loading_txt_color, loading_bg_color, "Loading ROM Failed\nCheck logs for more info\n");
			finish_loading();
		}
    	return ret;
}

void close_emulator(void) {
	close_emulator_flag = true;
}
