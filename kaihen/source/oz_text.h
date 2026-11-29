#pragma once

#include <stdbool.h>

/*
 * Two-language support for the on-screen UI. Text that the player reads is
 * written as t("english", "中文") at the call site; the Chinese variant is
 * used when the console reports a Chinese system language, English otherwise.
 * Keeping both strings next to each other means a translator sees the pair,
 * and the CJK glyphs used by the binary are harvested from these literals by
 * tools/make_cjk_font.py.
 */
void oz_text_init(void);
bool oz_text_chinese(void);
int oz_text_language(void);
bool oz_text_covers(const char *text);
const char *t(const char *en, const char *zh);
