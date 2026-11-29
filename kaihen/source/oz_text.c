#include "oz_text.h"

#include <switch.h>

static bool chinese;

void oz_text_init(void)
{
    chinese = false;

    Result rc = smInitialize();
    if (R_FAILED(rc) && R_VALUE(rc) != MAKERESULT(Module_Libnx, LibnxError_AlreadyInitialized))
        return;
    if (R_FAILED(setInitialize()))
        return;

    u64 code = 0;
    SetLanguage language = SetLanguage_ENUS;
    if (R_SUCCEEDED(setGetSystemLanguage(&code)) &&
        R_SUCCEEDED(setMakeLanguage(code, &language))) {
        chinese = language == SetLanguage_ZHCN || language == SetLanguage_ZHTW ||
                  language == SetLanguage_ZHHANS || language == SetLanguage_ZHHANT;
    }
    setExit();
}

bool oz_text_chinese(void)
{
    return chinese;
}

const char *t(const char *en, const char *zh)
{
    return chinese && zh ? zh : en;
}
