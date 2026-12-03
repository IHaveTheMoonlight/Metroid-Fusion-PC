// mf_sprites.h - launcher-side custom Samus sprite pack support.
#pragma once

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

// Opaque RecompLauncherCSprites* for GameInfo.sprites.
const void* mf_sprites_launcher_provider(void);

// Status line for the launcher. Returns nonzero when samus.mfs is installed.
int mf_sprites_pack_status(char* out, size_t cap);

#ifdef __cplusplus
}
#endif
