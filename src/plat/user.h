#ifndef FND_PLAT_USER_H
#define FND_PLAT_USER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

bool fnd_uid_name(uint32_t uid, char *buf, size_t cap);
bool fnd_gid_name(uint32_t gid, char *buf, size_t cap);
bool fnd_user_uid(const char *name, uint32_t *uid);
bool fnd_group_gid(const char *name, uint32_t *gid);

#endif
