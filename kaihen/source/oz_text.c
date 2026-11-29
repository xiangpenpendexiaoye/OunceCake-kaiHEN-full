#include "oz_text.h"

#include <switch.h>

#include "oz_font_cjk.h"

static bool chinese;
static int language = SetLanguage_ENUS;

void oz_text_init(void)
{
    chinese = false;

    Result rc = smInitialize();
    if (R_FAILED(rc) && R_VALUE(rc) != MAKERESULT(Module_Libnx, LibnxError_AlreadyInitialized))
        return;
    if (R_FAILED(setInitialize()))
        return;

    u64 code = 0;
    SetLanguage detected = SetLanguage_ENUS;
    if (R_SUCCEEDED(setGetSystemLanguage(&code)) &&
        R_SUCCEEDED(setMakeLanguage(code, &detected))) {
        language = (int)detected;
        chinese = detected == SetLanguage_ZHCN || detected == SetLanguage_ZHTW ||
                  detected == SetLanguage_ZHHANS || detected == SetLanguage_ZHHANT;
    }
    setExit();
}

bool oz_text_chinese(void)
{
    return chinese;
}

int oz_text_language(void)
{
    return language;
}

/* Minimal UTF-8 walk, same rules as ui.c: three bytes at most. */
static int next_code_point(const unsigned char *s, uint32_t *cp)
{
    if (s[0] < 0x80) {
        *cp = s[0];
        return 1;
    }
    if ((s[0] & 0xe0) == 0xc0 && (s[1] & 0xc0) == 0x80) {
        *cp = (uint32_t)(s[0] & 0x1f) << 6 | (s[1] & 0x3f);
        return 2;
    }
    if ((s[0] & 0xf0) == 0xe0 && (s[1] & 0xc0) == 0x80 && (s[2] & 0xc0) == 0x80) {
        *cp = (uint32_t)(s[0] & 0x0f) << 12 | (uint32_t)(s[1] & 0x3f) << 6 | (s[2] & 0x3f);
        return 3;
    }
    *cp = '?';
    return 1;
}

/*
 * True when the bitmap font can draw every glyph of a string. Application
 * names come from the console, so they may contain kana or ideographs the
 * UI font never harvested; those names are replaced by an ASCII one rather
 * than shown as a row of question marks.
 */
bool oz_text_covers(const char *text)
{
    while (*text) {
        uint32_t cp;
        text += next_code_point((const unsigned char *)text, &cp);
        if ((cp >= 32 && cp <= 126) || cp == 0x3000)
            continue;
        if (!oz_cjk_rows(cp))
            return false;
    }
    return true;
}

const char *t(const char *en, const char *zh)
{
    return chinese && zh ? zh : en;
}
