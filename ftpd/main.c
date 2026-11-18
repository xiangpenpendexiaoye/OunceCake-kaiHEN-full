#include "ftp.h"
#include "console.h"

#include <stdarg.h>
#include <stdio.h>
#include <unistd.h>

#ifdef __SWITCH__
#include <switch.h>
#else
#include <signal.h>
static volatile sig_atomic_t running = 1;
static void stop(int signal_number) { (void)signal_number; running = 0; }
#endif

void console_init(void)
{
#ifdef __SWITCH__
    consoleInit(NULL);
#endif
    puts("OunceCake SD FTP - standalone, no SDL\n"
         "Read-only SD card. No uploads, deletion, or NAND access.\n"
         "Anonymous FTP on port 1337. Use only on your trusted LAN.\n"
         "B stops the server; the console stays awake while serving.\n");
}

void console_print(const char *format, ...)
{
    va_list args;
    va_start(args, format);
    vprintf(format, args);
    va_end(args);
}

void console_set_status(const char *format, ...)
{
    va_list args;
    va_start(args, format);
    vprintf(format, args);
    va_end(args);
    fflush(stdout);
}

void debug_print(const char *format, ...)
{
    va_list args;
    va_start(args, format);
    vfprintf(stderr, format, args);
    va_end(args);
}

void console_render(void)
{
#ifdef __SWITCH__
    consoleUpdate(NULL);
#else
    fflush(stdout);
#endif
}

int main(void)
{
    console_init();
#ifdef __SWITCH__
    padConfigureInput(1, HidNpadStyleSet_NpadStandard);
    PadState pad;
    padInitializeDefault(&pad);
    Result rc = fsdevGetDeviceFileSystem("sdmc") ? 0 : fsdevMountSdmc();
    if (R_FAILED(rc)) {
        printf("Could not mount SD: %08x\n", rc);
        goto failed;
    }
    if (chdir("sdmc:/") != 0) {
        perror("Could not select SD root");
        goto failed;
    }
    rc = nifmInitialize(NifmServiceType_User);
    if (R_FAILED(rc)) {
        printf("Could not initialize network manager: %08x\n", rc);
        goto failed;
    }
    if (ftp_init() != 0) {
        nifmExit();
        goto failed;
    }
    appletSetAutoSleepDisabled(true);
    uint64_t last_draw = 0;
    while (appletMainLoop()) {
        if (ftp_loop() != LOOP_CONTINUE)
            break;
        padUpdate(&pad);
        if (padGetButtonsDown(&pad) & HidNpadButton_B)
            break;
        uint64_t now = armTicksToNs(armGetSystemTick());
        if (now - last_draw >= 33333333) {
            console_render();
            last_draw = now;
        }
        svcSleepThread(1000000);
    }
    ftp_exit();
    nifmExit();
    appletSetAutoSleepDisabled(false);
    consoleExit(NULL);
    return 0;

failed:
    puts("Press B to return to hbmenu. No reboot needed.");
    while (appletMainLoop()) {
        padUpdate(&pad);
        if (padGetButtonsDown(&pad) & HidNpadButton_B)
            break;
        console_render();
    }
    consoleExit(NULL);
    return 1;
#else
    signal(SIGINT, stop);
    signal(SIGTERM, stop);
    signal(SIGPIPE, SIG_IGN);
    if (ftp_init() != 0)
        return 1;
    puts("HOST FTP READY");
    fflush(stdout);
    while (running && ftp_loop() == LOOP_CONTINUE)
        usleep(1000);
    ftp_exit();
    return 0;
#endif
}
