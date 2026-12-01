/* SPDX-License-Identifier: MIT */
#include "vs_seed.h"

#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int read_all(int fd, uint8_t *buf, size_t len)
{
    size_t got = 0;
    while (got < len) {
        ssize_t r = read(fd, buf + got, len - got);
        if (r < 0 && errno == EINTR) {
            continue;
        }
        if (r <= 0) {
            return -1;
        }
        got += (size_t)r;
    }
    return 0;
}

static int write_all(int fd, const uint8_t *buf, size_t len)
{
    size_t done = 0;
    while (done < len) {
        ssize_t w = write(fd, buf + done, len - done);
        if (w < 0 && errno == EINTR) {
            continue;
        }
        if (w <= 0) {
            return -1;
        }
        done += (size_t)w;
    }
    return 0;
}

static int os_random(uint8_t *buf, size_t len)
{
    int fd = open("/dev/urandom", O_RDONLY);
    if (fd < 0) {
        return -1;
    }
    int rc = read_all(fd, buf, len);
    close(fd);
    return rc;
}

int vs_seed_load_or_create(const char *path, uint8_t *seed, size_t len, int *created)
{
    if (created) {
        *created = 0;
    }
    if (!path) {
        return os_random(seed, len);
    }
    int fd = open(path, O_RDONLY);
    if (fd >= 0) {
        int rc = read_all(fd, seed, len);
        close(fd);
        return rc;
    }
    if (errno != ENOENT) {
        return -1;
    }
    if (os_random(seed, len) != 0) {
        return -1;
    }
    fd = open(path, O_WRONLY | O_CREAT | O_EXCL, S_IRUSR | S_IWUSR);
    if (fd < 0) {
        return -1;
    }
    int rc = write_all(fd, seed, len);
    if (rc == 0) {
        rc = fsync(fd);
    }
    close(fd);
    if (rc == 0 && created) {
        *created = 1;
    }
    return rc;
}
