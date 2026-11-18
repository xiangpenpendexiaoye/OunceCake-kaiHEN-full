#pragma once

#include <stdbool.h>
#include <stdint.h>

void ui_header(const char *status);
void ui_card(uint64_t id, uint32_t version, int selected, int count);
void ui_begin(const char *stage, const char *destination, uint64_t now_ns);
bool ui_progress(uint64_t bytes, unsigned files, const char *filename, uint64_t now_ns);
void ui_finish(int status);
