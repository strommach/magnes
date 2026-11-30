#ifndef MAGNES_H
#define MAGNES_H

#include <stddef.h>
#include <stdint.h>

#define MAG_VERSION_MAJOR 0
#define MAG_VERSION_MINOR 1
#define MAG_VERSION_PATCH 0
#define MAG_VERSION_STRING "0.1.0"

typedef enum mag_status {
    MAG_OK = 0,
    MAG_ERR_NOMEM = 1,
    MAG_ERR_INVALID_ARG = 2,
    MAG_ERR_IO = 3,
    MAG_ERR_EDITCORE = 4,
    MAG_ERR_LUA = 5,
    MAG_ERR_NOT_FOUND = 6,
    MAG_ERR_DIRTY = 7
} mag_status;

const char *mag_version_string(void);
const char *mag_editcore_version_string(void);
const char *mag_rigel_version_string(void);
const char *mag_lua_version_string(void);

/* Verifies that linked libeditcore, iridium, rigel, and LuaJIT operate cleanly. */
mag_status mag_runtime_selftest(void);

#endif /* MAGNES_H */
