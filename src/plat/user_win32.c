#include "plat/user.h"

bool fnd_uid_name(uint32_t uid, char *buf, size_t cap) {
    (void)uid;
    (void)buf;
    (void)cap;
    return false;
}

bool fnd_gid_name(uint32_t gid, char *buf, size_t cap) {
    (void)gid;
    (void)buf;
    (void)cap;
    return false;
}

bool fnd_user_uid(const char *name, uint32_t *uid) {
    (void)name;
    (void)uid;
    return false;
}

bool fnd_group_gid(const char *name, uint32_t *gid) {
    (void)name;
    (void)gid;
    return false;
}
