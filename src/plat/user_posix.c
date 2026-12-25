#include "plat/user.h"
#include <sys/types.h>
#include <pwd.h>
#include <grp.h>
#include <stdio.h>

bool fnd_uid_name(uint32_t uid, char *buf, size_t cap) {
    struct passwd pw, *res = NULL;
    char tmp[16384];
    if (getpwuid_r((uid_t)uid, &pw, tmp, sizeof(tmp), &res) == 0 && res) {
        snprintf(buf, cap, "%s", res->pw_name);
        return true;
    }
    return false;
}

bool fnd_gid_name(uint32_t gid, char *buf, size_t cap) {
    struct group gr, *res = NULL;
    char tmp[16384];
    if (getgrgid_r((gid_t)gid, &gr, tmp, sizeof(tmp), &res) == 0 && res) {
        snprintf(buf, cap, "%s", res->gr_name);
        return true;
    }
    return false;
}

bool fnd_user_uid(const char *name, uint32_t *uid) {
    struct passwd *pw = getpwnam(name);
    if (!pw)
        return false;
    *uid = (uint32_t)pw->pw_uid;
    return true;
}

bool fnd_group_gid(const char *name, uint32_t *gid) {
    struct group *gr = getgrnam(name);
    if (!gr)
        return false;
    *gid = (uint32_t)gr->gr_gid;
    return true;
}
