// SPDX-License-Identifier: GPL-2.0-only
/*
 * fs/path.c
 * Jose A. Perez de Azpillaga <azpijr@gmail.com>, 2026
 * resolving a name into a path.
 */

#include <velvet/path.h>

/*
 * the answer is built where it is wanted, a name at a time, and a ..
 * takes it back to the slash before the last name in it, so nothing but
 * the room in `out` limits how long a path or how many names deep it
 * is. one name is held to PATH_NAME_MAX, as long as one the filesystems
 * below keep. it held every name in a slot of 64 bytes, of 32 slots:
 * a name of 64 bytes, which ext4 and fat both keep, could be listed by
 * readdir and never opened, and a path 33 names deep not at all
 */
bool path_resolve(const char *cwd, const char *path, char *out, size_t size)
{
    if (path == NULL || out == NULL || size < 2) {
        return false;
    }

    /*
     * a name beginning with a slash says where it is from, so the
     * working directory has nothing to do with it
     */
    const char *sources[2] = { NULL, path };
    if (path[0] != '/') {
        sources[0] = (cwd != NULL && cwd[0] != '\0') ? cwd : "/";
    }

    /* always absolute, never with a trailing slash unless that is all */
    size_t sz_at = 1;
    out[0] = '/';
    for (int i_which = 0; i_which < 2; i_which++) {
        const char *p = sources[i_which];
        while (p != NULL && *p != '\0') {
            while (*p == '/') {
                p++;           /* one slash or five, it is the same slash */
            }
            size_t sz_len = 0;
            while (p[sz_len] != '\0' && p[sz_len] != '/') {
                sz_len++;
            }
            const char *str_name = p;
            p += sz_len;

            if (sz_len == 0 || (sz_len == 1 && str_name[0] == '.')) {
                continue;               /* here, which is where it is */
            }
            if (sz_len == 2 && str_name[0] == '.' && str_name[1] == '.') {
                /* back one, and from the root, back one is the root */
                while (sz_at > 1 && out[sz_at - 1] != '/') {
                    sz_at--;
                }
                sz_at -= (sz_at > 1) ? 1 : 0;
                continue;
            }
            size_t sz_slash = (sz_at > 1) ? 1 : 0;
            if (sz_len > PATH_NAME_MAX || sz_at + sz_slash + sz_len >= size) {
                return false;
            }
            if (sz_slash != 0) {
                out[sz_at++] = '/';
            }
            for (size_t sz_k = 0; sz_k < sz_len; sz_k++) {
                out[sz_at++] = str_name[sz_k];
            }
        }
    }
    out[sz_at] = '\0';
    return true;
}

bool path_split(const char *path, char *dir, size_t dir_size,
                char *name, size_t name_size)
{
    if (path == NULL || path[0] != '/') {
        return false;
    }

    /* the last slash is the seam. */
    size_t len = 0;
    size_t cut = 0;
    for (size_t i = 0; path[i] != '\0'; i++) {
        if (path[i] == '/') {
            cut = i;
        }
        len = i + 1;
    }

    if (name != NULL) {
        size_t n = len - cut - 1;
        if (n + 1 > name_size) {
            return false;
        }
        for (size_t i = 0; i < n; i++) {
            name[i] = path[cut + 1 + i];
        }
        name[n] = '\0';
    }

    if (dir != NULL) {
        /* the root is its own parent, and is spelled "/" rather than "" */
        size_t n = (cut == 0) ? 1 : cut;
        if (n + 1 > dir_size) {
            return false;
        }
        for (size_t i = 0; i < n; i++) {
            dir[i] = path[i];
        }
        dir[n] = '\0';
        if (cut == 0) {
            dir[0] = '/';
            dir[1] = '\0';
        }
    }
    return true;
}

bool path_is_root(const char *path)
{
    if (path == NULL) {
        return false;
    }
    for (size_t i = 0; path[i] != '\0'; i++) {
        if (path[i] != '/') {
            return false;
        }
    }
    return path[0] == '/';
}
