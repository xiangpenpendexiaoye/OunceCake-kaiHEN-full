#include "oz_text.h"

#include <switch.h>

/*
 * The probe writes UTF-8 straight to probe.log instead of drawing it on the
 * graphical UI, so it has no font to check. Keep the text interface small:
 * title names are used as-is and the language lookup still works for NACP
 * name selection.
 */

static bool chinese;
static int language = SetLanguage_ENUS;

void oz_text_init(void)
{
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

bool oz_text_chinese(void) { return chinese; }

int oz_text_language(void) { return language; }

/* No glyph check: log text is not rendered through the bitmap font. */
bool oz_text_covers(const char *text) { (void)text; return true; }

const char *t(const char *en, const char *zh) { return chinese && zh ? zh : en; }
