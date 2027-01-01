/* htid_stats.h -- local unlock statistics for the fingerprint daemons.
 * One line per event: "<unix time> <match|miss|open> <ms>". Counts and timings
 * only: no images, names or passwords. Nothing is sent anywhere.
 * `hack-touchid --stats` reads it (scripts/stats.sh). Failures are ignored, so
 * statistics can never get in the way of an unlock. */
#ifndef HTID_STATS_H
#define HTID_STATS_H

#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define HTID_STATS_PATH "/usr/local/libexec/hack-touchid/stats.log"
#define HTID_STATS_MAX  32768 /* bytes; the older half is dropped past this */

static inline void htid_stats_record(const char *event, long long ms) {
    int fd = open(HTID_STATS_PATH, O_RDWR | O_CREAT | O_APPEND | O_NOFOLLOW, 0644);
    if (fd < 0) return;
    (void)fchmod(fd, 0644);
    struct stat st;
    if (fstat(fd, &st) == 0 && st.st_size > HTID_STATS_MAX) {
        char keep[HTID_STATS_MAX / 2];
        ssize_t n = pread(fd, keep, sizeof(keep), st.st_size - (off_t)sizeof(keep));
        char *nl = n > 0 ? memchr(keep, '\n', (size_t)n) : NULL;
        if (nl && ftruncate(fd, 0) == 0) (void)!write(fd, nl + 1, (size_t)(keep + n - nl - 1));
    }
    char line[64];
    int len = snprintf(line, sizeof(line), "%lld %s %lld\n", (long long)time(NULL), event, ms);
    if (len > 0) (void)!write(fd, line, (size_t)len);
    close(fd);
}

#endif
