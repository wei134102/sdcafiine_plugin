#pragma once

#include <coreinit/screen.h>
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

bool TtfOsScreen_Init(void);
void TtfOsScreen_Deinit(void);
void TtfOsScreen_DrawText(OSScreenID screen, int lineIndex, uint32_t rgba, const char *utf8Text);
void TtfOsScreen_Printf(int lineIndex, uint32_t rgba, const char *fmt, ...);

#ifdef __cplusplus
}
#endif
