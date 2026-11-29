#include <stdlib.h>
#include <stdio.h>
#include <string.h>

#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <fcntl.h>
#include <unistd.h>
#include <ctype.h>

#include <sys/mman.h>

#include <kernel/io.h>
#include <kernel/fb.h>
#include <hcuapi/fb.h>
#include <kernel/lib/fdt_api.h>
#include <hcge/ge_api.h>
#include <cpu_func.h>

#include <libretro.h>
#include <gateway.h>
#include <helix/helix_logging.h>
#include <helix/helix_images.h>
#include <helix/nocturnal_paths.h>

#include "sf2000_gfx.h"
#include "../phobos/overlays.h"

#define SCREEN_WIDTH  320
#define SCREEN_HEIGHT 240

typedef struct sf2000_gfx_data {
    int fbdev;
    struct fb_fix_screeninfo fix;
    struct fb_var_screeninfo var;
    uint32_t screen_size;
    uint8_t *fb_base;
    uint32_t line_width;
    uint32_t pixel_size;
} sf2000_gfx_data_t;
static sf2000_gfx_data_t sf2000_ctx = {0};
static hcge_context *hcge_ctx = NULL;

extern bool enable_xrgb8888_support;

ScalingMode global_scaling_mode = SCALE_STRETCH;
RotationMode global_rotation_mode;

bool gfx_custom_x_enabled = false;
bool gfx_custom_y_enabled = false;
int gfx_custom_x = 0;
int gfx_custom_y = 0;

bool must_rotate_fb = false;

static FrameInfo scaled_buf = {0};
static size_t scaled_buf_size = 0;
FrameInfo screenshot_buf = {0};
size_t screenshot_buf_size = 0;

static bool ensure_framebuffer(FrameInfo *buf, unsigned width, unsigned height, unsigned pitch, bool rgb32, size_t *capacity) {
    if (!buf || !capacity || width == 0 || height == 0 || pitch == 0) return false;
    size_t needed = pitch * (size_t)height;

    if (!buf->frame || *capacity < needed) {
        free((void *)buf->frame); // TODO: should fix this in argent-cores
        buf->frame = malloc(needed);
        if (!buf->frame) {
            *capacity = 0;
            frontend_log_cb(RETRO_LOG_ERROR, "DISPLAY_DRIVER", "Staging buffer allocation failed (%d bytes)\n", needed);
            return false;
        }
        *capacity = needed;
    }

    buf->full_width = width;
    buf->full_height = height;
    buf->width = width;
    buf->height = height;
    buf->pitch = pitch;
    buf->x = 0;
    buf->y = 0;
    buf->rgb32 = rgb32;
    return true;
}

static void free_extra_buffers(void) {
    if (scaled_buf.frame) free((void *)scaled_buf.frame); // TODO: should fix this in argent-cores
    scaled_buf = (FrameInfo){0};
    scaled_buf_size = 0;

    if (screenshot_buf.frame) free((void *)screenshot_buf.frame); // TODO: should fix this in argent-cores
    screenshot_buf = (FrameInfo){0};
    screenshot_buf_size = 0;
}

static int init_fb_device(void) {
	u32 landscape_screen = 1;
	int de = fdt_node_probe_by_path("/hcrtos/de-engine");
	if (de >= 0) fdt_get_property_u_32_index(de, "landscape-screen", 0, &landscape_screen);
    if (landscape_screen == 0) must_rotate_fb = true;
    else must_rotate_fb = false;

    int ret;
    if(hcge_open(&hcge_ctx) != 0) {
        frontend_log_cb(RETRO_LOG_ERROR, "DISPLAY_DRIVER" ,"Init hcge error.\n");
        return -1;
    }
    sf2000_ctx.fbdev = open("/dev/fb0", O_RDWR);

    ioctl(sf2000_ctx.fbdev, FBIOGET_FSCREENINFO, &sf2000_ctx.fix);
    ioctl(sf2000_ctx.fbdev, FBIOGET_VSCREENINFO, &sf2000_ctx.var);

    sf2000_ctx.line_width  = sf2000_ctx.var.xres * sf2000_ctx.var.bits_per_pixel / 8;
    sf2000_ctx.pixel_size = sf2000_ctx.var.bits_per_pixel / 8;
    sf2000_ctx.screen_size = sf2000_ctx.var.xres * sf2000_ctx.var.yres * sf2000_ctx.var.bits_per_pixel / 8;

    // Make sure that the display is on.
    if (ioctl(sf2000_ctx.fbdev, FBIOBLANK, FB_BLANK_UNBLANK) != 0) {
        frontend_log_cb(RETRO_LOG_ERROR, "DISPLAY_DRIVER" ,"FB_BLANK_UNBLANK failed\n");
    }

    frontend_log_cb(RETRO_LOG_DEBUG, "DISPLAY_DRIVER" ,"xres=%d, yres=%d, xres_virtual=%d, yres_virtual=%d\n", (int)sf2000_ctx.var.xres, (int)sf2000_ctx.var.yres, (int)sf2000_ctx.var.xres_virtual, (int)sf2000_ctx.var.yres_virtual);
    frontend_log_cb(RETRO_LOG_DEBUG, "DISPLAY_DRIVER" ,"bits_per_pixel=%d, red.length=%d, green.length=%d, blue.length=%d, transp.length=%d\n", (int)sf2000_ctx.var.bits_per_pixel, (int)sf2000_ctx.var.red.length, (int)sf2000_ctx.var.green.length, (int)sf2000_ctx.var.blue.length, (int)sf2000_ctx.var.transp.length);

    sf2000_ctx.var.yoffset = 0;
    sf2000_ctx.var.xoffset = 0;
	sf2000_ctx.var.xres_virtual = sf2000_ctx.var.xres;
	sf2000_ctx.var.yres_virtual = sf2000_ctx.var.yres;

	// this will sets the framebuffer internal format (and thus fb_base too) to HCFB_FMT_RGB565
	sf2000_ctx.var.bits_per_pixel = 16;
	sf2000_ctx.var.red.length = 5;
	sf2000_ctx.var.green.length = 6;
	sf2000_ctx.var.blue.length = 5;

    //set variable information
    if(ioctl(sf2000_ctx.fbdev, FBIOPUT_VSCREENINFO, &sf2000_ctx.var) == -1) {
        frontend_log_cb(RETRO_LOG_ERROR, "DISPLAY_DRIVER" ,"FBIOPUT_VSCREENINFO failed\n");
        return -1;
    }

    sf2000_ctx.fb_base = (unsigned char *)mmap(NULL, sf2000_ctx.fix.smem_len, PROT_READ | PROT_WRITE, MAP_SHARED, sf2000_ctx.fbdev, 0);
    if (sf2000_ctx.fb_base == MAP_FAILED) {
        frontend_log_cb(RETRO_LOG_ERROR, "DISPLAY_DRIVER" ,"mmap failed\n");
        return -1;
    }
	memset(sf2000_ctx.fb_base, 0x00, sf2000_ctx.fix.smem_len);

    ret = ioctl(sf2000_ctx.fbdev, FBIOPAN_DISPLAY, &sf2000_ctx.var);
    if(ret < 0)
        frontend_log_cb(RETRO_LOG_ERROR, "DISPLAY_DRIVER" ,"FBIOPAN_DISPLAY failed. ret=%d\n", ret);

    ret = ioctl(sf2000_ctx.fbdev, FBIO_WAITFORVSYNC, &ret);
    if (ret < 0)
        frontend_log_cb(RETRO_LOG_ERROR, "DISPLAY_DRIVER" ,"FBIO_WAITFORVSYNC failed. ret=%d\n", ret);

    return 0;
}

static void deinit_fb_device(void) {
    if(sf2000_ctx.fbdev > 0) {
        if(sf2000_ctx.fb_base) {
            munmap(sf2000_ctx.fb_base, sf2000_ctx.screen_size);
            sf2000_ctx.fb_base = NULL;
        }
        close(sf2000_ctx.fbdev);
        sf2000_ctx.fbdev = -1;
    }

    free_extra_buffers();
}

void hcge_accel_blit(FrameInfo src_info, FrameInfo dst_info, RotationMode rotation) {
	if (!src_info.frame || !dst_info.frame)return;
	
    hcge_state *state = &hcge_ctx->state;
    hcge_ctx->blit_direct = false;
	HCGERectangle srect = {src_info.x, src_info.y, src_info.width, src_info.height};

    switch (rotation) {
        case ROTATE_90:
            state->blittingflags = HCGE_DSBLIT_ROTATE90;
            break;

        case ROTATE_180:
            state->blittingflags = HCGE_DSBLIT_ROTATE180;
            break;

        case ROTATE_270:
            state->blittingflags = HCGE_DSBLIT_ROTATE270;
            break;

        case ROTATE_0:
        default:
            state->blittingflags = HCGE_DSBLIT_NOFX;
            if ((dst_info.rgb32 == src_info.rgb32) && (dst_info.pitch == src_info.pitch)) hcge_ctx->blit_direct = true;
            break;
    }

    state->render_options = HCGE_DSRO_NONE;
    state->drawingflags = HCGE_DSDRAW_NOFX;

    state->src_blend = HCGE_DSBF_SRCALPHA;
    state->dst_blend = HCGE_DSBF_ZERO;

    state->destination.config.size.w = dst_info.full_width;
    state->destination.config.size.h = dst_info.full_height;
    state->destination.config.format = dst_info.rgb32 ? HCGE_DSPF_ARGB : HCGE_DSPF_RGB16;
    state->dst.phys = (uint32_t)PHY_ADDR(dst_info.frame);
    state->dst.pitch = dst_info.pitch;

    state->source.config.size.w = src_info.full_width;
    state->source.config.size.h = src_info.full_height;
    state->source.config.format = src_info.rgb32 ? HCGE_DSPF_ARGB : HCGE_DSPF_RGB16;
    state->src.phys = (uint32_t)PHY_ADDR(src_info.frame);
    state->src.pitch = src_info.pitch;

	cache_flush(src_info.frame, src_info.pitch * src_info.full_height);

    state->accel = HCGE_DFXL_BLIT;
    hcge_set_state(hcge_ctx, &hcge_ctx->state, state->accel);
	if (!hcge_blit(hcge_ctx, &srect, dst_info.x, dst_info.y)) {
		static int count = 0;
		if (count == 0)
            frontend_log_cb(RETRO_LOG_ERROR, "DISPLAY_DRIVER" ,"hcge_blit failed\n");
		count = (count + 1) % 60;
	}
    hcge_engine_sync(hcge_ctx);

    cache_invalidate(dst_info.frame, dst_info.pitch * dst_info.full_height);
}

void hcge_accel_stretch_blit(FrameInfo src_info, FrameInfo dst_info) {
	if (!src_info.frame || !dst_info.frame)return;
	
	hcge_state *state = &hcge_ctx->state;
    hcge_ctx->blit_direct = false;
	HCGERectangle srect = {src_info.x, src_info.y, src_info.width, src_info.height};
    HCGERectangle drect = {dst_info.x, dst_info.y, dst_info.width, dst_info.height};

    state->render_options = HCGE_DSRO_NONE;
    state->drawingflags = HCGE_DSDRAW_NOFX;
    state->blittingflags = HCGE_DSBLIT_NOFX;

    state->src_blend = HCGE_DSBF_SRCALPHA;
    state->dst_blend = HCGE_DSBF_ZERO;

    state->destination.config.size.w = dst_info.full_width;
    state->destination.config.size.h = dst_info.full_height;
    state->destination.config.format = dst_info.rgb32 ? HCGE_DSPF_ARGB : HCGE_DSPF_RGB16;
    state->dst.phys = (uint32_t)PHY_ADDR(dst_info.frame);
    state->dst.pitch = dst_info.pitch;

    state->source.config.size.w = src_info.full_width;
    state->source.config.size.h = src_info.full_height;
    state->source.config.format = src_info.rgb32 ? HCGE_DSPF_ARGB : HCGE_DSPF_RGB16;
    state->src.phys = (uint32_t)PHY_ADDR(src_info.frame);
    state->src.pitch = src_info.pitch;

	cache_flush(src_info.frame, src_info.pitch * src_info.full_height);

    state->accel = HCGE_DFXL_STRETCHBLIT;
    hcge_set_state(hcge_ctx, &hcge_ctx->state, state->accel);
	if (!hcge_stretch_blit(hcge_ctx, &srect, &drect)) {
		static int count = 0;
		if (count == 0)
            frontend_log_cb(RETRO_LOG_ERROR, "DISPLAY_DRIVER" ,"hcge_stretch_blit failed\n");
		count = (count + 1) % 60;
	}
    hcge_engine_sync(hcge_ctx);

    cache_invalidate(dst_info.frame, dst_info.pitch * dst_info.full_height);
}

void hcge_fb_fill_rect(FrameInfo fill_frame, uint32_t color) {
    if (!hcge_ctx || !fill_frame.frame || fill_frame.width == 0 || fill_frame.height == 0 || fill_frame.full_width == 0 || fill_frame.full_height == 0) return;

    HCGERectangle rect = {
        .x = fill_frame.x,
        .y = fill_frame.y,
        .w = fill_frame.width,
        .h = fill_frame.height
    };

    hcge_state *state = &hcge_ctx->state;

    state->dst.phys  = (uint32_t)PHY_ADDR(fill_frame.frame);
    state->dst.pitch = fill_frame.pitch;
    state->destination.config.format = fill_frame.rgb32 ? HCGE_DSPF_ARGB : HCGE_DSPF_RGB16;
    state->destination.config.size.w = fill_frame.full_width;
    state->destination.config.size.h = fill_frame.full_height;

    state->accel        = HCGE_DFXL_FILLRECTANGLE;
    state->drawingflags = HCGE_DSDRAW_NOFX;
    hcge_ctx->clip_en        = false;

    HCGEColor hcge_color;
    if (fill_frame.rgb32) {
        hcge_color.a = (color >> 24) & 0xFF;
        hcge_color.r = (color >> 16) & 0xFF;
        hcge_color.g = (color >> 8)  & 0xFF;
        hcge_color.b = color         & 0xFF;
    } else {
        hcge_color.a = 0xFF;
        hcge_color.r = ((color >> 11) & 0x1F) << 3;
        hcge_color.g = ((color >> 5)  & 0x3F) << 2;
        hcge_color.b = (color         & 0x1F) << 3;
    }
    state->color = hcge_color;

    cache_flush(fill_frame.frame, fill_frame.pitch * fill_frame.full_height);

    hcge_set_state(hcge_ctx, &hcge_ctx->state, state->accel);
    hcge_fill_rect(hcge_ctx, &rect);
    hcge_engine_sync(hcge_ctx);

    cache_invalidate(fill_frame.frame, fill_frame.pitch * fill_frame.full_height);
}

void draw_black_screen(void) {
    if (sf2000_ctx.fb_base == NULL) return;
    FrameInfo fill_frame = { sf2000_ctx.fb_base, sf2000_ctx.var.xres, sf2000_ctx.var.yres, sf2000_ctx.var.xres, sf2000_ctx.var.yres, sf2000_ctx.line_width, 0, 0, false };
    hcge_fb_fill_rect(fill_frame, 0x0000);
}

void draw_border(const char *core_path) {
    unsigned width = 0;
    unsigned height = 0;
    unsigned pitch = 0;

    char file_path[MAXPATH];
    snprintf(file_path, sizeof(file_path), "%s/%s/%s.bmp", BORDERS_DIRECTORY, core_path, core_path);

    uint16_t *rgb565_buffer = load_bmp_image(file_path, &width, &height, &pitch);

    if (!rgb565_buffer) {
        draw_black_screen();
        return;
    }

    blit_to_screen((const void*)rgb565_buffer, width, height, pitch, false, SCALE_STRETCH, false);
    free(rgb565_buffer);
}

void calculate_scale(FrameInfo *src_info, FrameInfo *dst_info, ScalingMode mode) {
    if (!src_info || !dst_info || src_info->full_width == 0 || src_info->full_height == 0 || dst_info->full_width == 0 || dst_info->full_height == 0) return;
    // TODO: implement other stretching options to preserve the original image ratio

    ScalingMode local_mode = mode;
    if (mode == SCALE_ASPECT_INT && ((dst_info->full_width < src_info->full_width) || (dst_info->full_height < src_info->full_height))) local_mode = SCALE_ASPECT_FLOAT;

    switch (local_mode) {
        case SCALE_ASPECT_INT: { // ---------- INTEGER SCALING ----------
            int scale_x = dst_info->full_width / src_info->width;
            int scale_y = dst_info->full_height / src_info->height;
            int scale = (scale_x < scale_y) ? scale_x : scale_y;

            if (scale < 1) scale = 1; // no downscaling below 1x

            dst_info->width = src_info->width * scale;
            dst_info->height = src_info->height * scale;
            break;
        }

        case SCALE_ASPECT_FLOAT: { // ---------- FLOAT SCALING ----------
            float src_aspect = (float)src_info->width / (float)src_info->height;
            float screen_aspect = (float)dst_info->full_width / (float)dst_info->full_height;

            float dst_w_f, dst_h_f;
            if (screen_aspect > src_aspect) {
                dst_h_f = (float)dst_info->full_height;
                dst_w_f = src_aspect * dst_h_f;
            } else {
                dst_w_f = (float)dst_info->full_width;
                dst_h_f = dst_w_f / src_aspect;
            }

            dst_info->width = (int)(dst_w_f + 0.5f);
            dst_info->height = (int)(dst_h_f + 0.5f);
            break;
        }

        case SCALE_STRETCH:
        default: // ---------- FULLSCREEN (IGNORE ASPECT) ----------
            dst_info->x = 0;
            dst_info->y = 0;
            dst_info->width = dst_info->full_width;
            dst_info->height = dst_info->full_height;
            return;
    }

    dst_info->x = (!gfx_custom_x_enabled) ? (int)((dst_info->full_width - dst_info->width) / 2) : gfx_custom_x;
    dst_info->y = (!gfx_custom_y_enabled) ? (int)((dst_info->full_height - dst_info->height) / 2) : gfx_custom_y;
}

void blit_to_screen(const void *frame, unsigned width, unsigned height, unsigned pitch, bool rgb32, ScalingMode scale_mode, bool show_osd) {
    if (show_osd) update_fps_counter(frame != NULL);
    if (!frame || width == 0 || height == 0 || pitch == 0 || !sf2000_ctx.fb_base) return;

    unsigned fb_w = sf2000_ctx.var.xres;
    unsigned fb_h = sf2000_ctx.var.yres;
    size_t fb_pitch = sf2000_ctx.line_width;
    bool fb_rgb32 = false;
    RotationMode final_rot = ROTATE_0;
    if (must_rotate_fb) final_rot = ROTATE_270;

    // Fast path: 1:1 native resolution, no scaling, OSD, or FPS
    if (!show_osd && (width == fb_w && height == fb_h)) {
        FrameInfo src_info = { frame, width, height, width, height, pitch, 0, 0, rgb32 };
        FrameInfo dst_info = { sf2000_ctx.fb_base, fb_w, fb_h, fb_w, fb_h, fb_pitch, 0, 0, fb_rgb32 };
        hcge_accel_blit(src_info, dst_info, final_rot);
        return;
    }

    // Logical canvas before final rotation (swap w/h if rotated at the end)
    unsigned canvas_w = must_rotate_fb ? fb_h : fb_w;
    unsigned canvas_h = must_rotate_fb ? fb_w : fb_h;

    FrameInfo scale_src = { frame, width, height, width, height, pitch, 0, 0, rgb32 };
    FrameInfo scale_dst = { NULL, canvas_w, canvas_h, canvas_w, canvas_h, 0, 0, 0, rgb32 };
    calculate_scale(&scale_src, &scale_dst, scale_mode);
    // TODO: handle this on demand ?
    if (ensure_framebuffer(&screenshot_buf, width, height, pitch, rgb32, &screenshot_buf_size)) hcge_accel_blit(scale_src, screenshot_buf, ROTATE_0);

    unsigned sw = (scale_dst.width > 0) ? (unsigned)scale_dst.width : 1;
    unsigned sh = (scale_dst.height > 0) ? (unsigned)scale_dst.height : 1;
    size_t src_px_bytes = rgb32 ? sizeof(uint32_t) : sizeof(uint16_t);
    size_t s_pitch = (size_t)sw * src_px_bytes;

    if (!ensure_framebuffer(&scaled_buf, sw, sh, s_pitch, rgb32, &scaled_buf_size)) return;

    FrameInfo stage_src = { frame, width, height, width, height, pitch, 0, 0, rgb32 };
    FrameInfo stage_dst = { scaled_buf.frame, sw, sh, sw, sh, scaled_buf.pitch, 0, 0, rgb32 };
    hcge_accel_stretch_blit(stage_src, stage_dst);
    if (show_osd) display_osd_message(stage_dst.frame, stage_dst.width, stage_dst.height, stage_dst.pitch, stage_dst.rgb32); 

    FrameInfo out_src = { scaled_buf.frame, sw, sh, sw, sh, scaled_buf.pitch, 0, 0, rgb32 };
    FrameInfo out_dst = { sf2000_ctx.fb_base, fb_w, fb_h, sw, sh, (unsigned)fb_pitch, scale_dst.x, scale_dst.y, fb_rgb32 };

    if (must_rotate_fb) {
        // After 270-degree rotation, (sw x sh) becomes (sh x sw) on the framebuffer
        out_dst.width = sh;
        out_dst.height = sw;

        // Map top-left (scale_dst.x, scale_dst.y) on (canvas_w x canvas_h) into 270-rotated coords
        out_dst.x = scale_dst.y;
        out_dst.y = (int)canvas_w - (scale_dst.x + (int)sw);        
    }
    hcge_accel_blit(out_src, out_dst, final_rot);
}

void frontend_video_cb(const void *data, unsigned width, unsigned height, size_t pitch) {
    blit_to_screen(data, width, height, pitch, enable_xrgb8888_support, global_scaling_mode, true); // TODO: Make showing osd a setting?
}

void frontend_video_init(void) {
	init_fb_device();
}

void frontend_video_deinit(void) {
	deinit_fb_device();
}
