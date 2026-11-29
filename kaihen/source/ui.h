#pragma once

#include <stdbool.h>
#include <stdint.h>

#define UI_WIDTH 1280
#define UI_HEIGHT 720

typedef enum { UiNone, UiPrevious, UiNext, UiStart, UiBack, UiToggle, UiAbout, UiHelp } UiAction;

void ui_set_font(const uint16_t *font);
void ui_render(uint32_t *pixels, unsigned stride);
UiAction ui_touch(bool down, int x, int y);
void ui_message(const char *message);
void ui_header(const char *status);
void ui_card(uint64_t id, uint32_t version, int selected, int count);
void ui_title(uint64_t id, uint32_t version, const char *name, const char *note,
              int selected, int count);
void ui_scope(const char *note, const bool *enabled, int count);
void ui_scope_select(int row);
int ui_scope_selected(void);
void ui_about(void);
void ui_help(void);
void ui_begin(const char *stage, const char *destination, uint64_t now_ns);
bool ui_progress(uint64_t bytes, unsigned files, const char *filename, uint64_t now_ns);
void ui_finish(int status);
