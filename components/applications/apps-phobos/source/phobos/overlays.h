#ifndef OVERLAYS_H__
#define OVERLAYS_H__

extern bool show_fps_counter;

void update_fps_counter(bool data_present); // Should be called every video_cb call
bool osd_ready(uint32_t display_time); // Check if a hotkey should be used
void set_osd_message(uint32_t display_time, const char *fmt, ...);
void update_osd(void); // Should be called once per frame
void display_osd_message(const void *data, unsigned width, unsigned height, size_t pitch, bool rgb32); // Should be called every video_cb call

#endif // OVERLAYS_H__