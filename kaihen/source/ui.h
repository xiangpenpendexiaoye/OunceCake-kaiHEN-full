#pragma once

#include <stdbool.h>
#include <stddef.h>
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
/* The title's icon, a JPEG straight from its control data. NULL clears it. */
void ui_icon(const void *jpeg, size_t size);
/* The verdict line under a title: whether its content can be extracted, as far
 * as this console knows. `warn` paints it as a caveat. */
void ui_facts(const char *verdict, int warn);
/* `tone` colours each row's mark: UI_TONE_MUTED, UI_TONE_WARN or UI_TONE_OK. */
#define UI_TONE_MUTED 0
#define UI_TONE_WARN 1
#define UI_TONE_OK 2
void ui_scope(const char *note, const bool *enabled, int count,
              const char *const *marks, const int *tone);
void ui_scope_select(int row);
int ui_scope_selected(void);
/* Export format screen: 0 = NUP, 1 = TAR, 2 = folder. */
void ui_format(int selected);
void ui_format_select(int row);
int ui_format_selected(void);
/* The ids the export will carry, shown before the dump starts. */
void ui_ids(const char *const *lines, int count);
void ui_about(void);
void ui_help(void);
void ui_begin(const char *stage, const char *destination, uint64_t now_ns);
bool ui_progress(uint64_t bytes, unsigned files, const char *filename, uint64_t now_ns);
void ui_finish(int status);
