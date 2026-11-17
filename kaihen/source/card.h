#pragma once

#include <switch.h>

Result card_mount_romfs(const char *content_path, FsContentAttributes attributes);
Result card_mount_exefs(u64 program_id, const char *content_path, FsContentAttributes attributes);
void card_unmount_exefs(void);
