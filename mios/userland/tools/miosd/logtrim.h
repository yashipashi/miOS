/*
 * logtrim: keep the unified log store (/private/var/db/diagnostics) bounded. On devonn it grew ~3 GB a day (Special/
 * mostly) and once filled the root (installs failed ENOSPC). Hourly, from miosd: when the .tracev3 files of
 * Persist/, Special/, Signpost/ and HighVolume/ add up to more than LOGTRIM_HIGH, the oldest are deleted until the
 * total is under LOGTRIM_LOW. The newest file of each directory is never deleted (logd may be writing it); uuidtext/
 * and timesync/ are left alone (small, needed to read what remains). logd copes with files vanishing under it: that
 * is what its own TTL expiry does.
 *
 * The plan is pure (logtrim_plan: tests/logtrim_test.c); logtrim_run does the I/O.
 */
#ifndef LOGTRIM_H
#define LOGTRIM_H

#include <dirent.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define LOGTRIM_ROOT    "/private/var/db/diagnostics"
#define LOGTRIM_HIGH    (600ull << 20)
#define LOGTRIM_LOW     (400ull << 20)
#define LOGTRIM_MAX     4096

struct logtrim_file {
	char path[256];
	uint64_t size;
	int64_t mtime;
	int dir;                /* which directory, for "never the newest of its directory" */
	int del;
};

static int
logtrim_cmp(const void *a, const void *b)
{
	const struct logtrim_file *x = a, *y = b;
	return x->mtime < y->mtime ? -1 : x->mtime > y->mtime ? 1 : strcmp(x->path, y->path);
}

/* Marks files to delete (del = 1), oldest first; returns the bytes that remain. Sorts f by mtime. */
static uint64_t
logtrim_plan(struct logtrim_file *f, int n, uint64_t high, uint64_t low)
{
	uint64_t total = 0;
	int newest[16];

	for (int d = 0; d < 16; d++) {
		newest[d] = -1;
	}
	qsort(f, (size_t)n, sizeof(*f), logtrim_cmp);
	for (int i = 0; i < n; i++) {
		total += f[i].size;
		f[i].del = 0;
		if (f[i].dir >= 0 && f[i].dir < 16) {
			newest[f[i].dir] = i;   /* sorted: the last seen is the newest */
		}
	}
	if (total <= high) {
		return total;
	}
	for (int i = 0; i < n && total > low; i++) {
		if (f[i].dir >= 0 && f[i].dir < 16 && newest[f[i].dir] == i) {
			continue;
		}
		f[i].del = 1;
		total -= f[i].size;
	}
	return total;
}

/* One pass over the store; a line for miosd's log when anything was deleted, else nothing. */
__attribute__((unused)) static void
logtrim_run(void (*say)(const char *fmt, ...))
{
	static const char *const dirs[] = { "Persist", "Special", "Signpost", "HighVolume" };
	static struct logtrim_file f[LOGTRIM_MAX];
	int n = 0;

	for (int d = 0; d < (int)(sizeof(dirs) / sizeof(dirs[0])); d++) {
		char dp[200];
		snprintf(dp, sizeof(dp), "%s/%s", LOGTRIM_ROOT, dirs[d]);
		DIR *dir = opendir(dp);
		if (dir == NULL) {
			continue;
		}
		struct dirent *e;
		while ((e = readdir(dir)) != NULL && n < LOGTRIM_MAX) {
			size_t len = strlen(e->d_name);
			struct stat st;
			if (len < 9 || strcmp(e->d_name + len - 8, ".tracev3") != 0) {
				continue;
			}
			snprintf(f[n].path, sizeof(f[n].path), "%s/%s", dp, e->d_name);
			if (stat(f[n].path, &st) != 0 || !S_ISREG(st.st_mode)) {
				continue;
			}
			f[n].size = (uint64_t)st.st_size;
			f[n].mtime = st.st_mtimespec.tv_sec;
			f[n].dir = d;
			n++;
		}
		closedir(dir);
	}
	uint64_t before = 0;
	for (int i = 0; i < n; i++) {
		before += f[i].size;
	}
	uint64_t after = logtrim_plan(f, n, LOGTRIM_HIGH, LOGTRIM_LOW);
	int gone = 0;
	for (int i = 0; i < n; i++) {
		if (f[i].del && unlink(f[i].path) == 0) {
			gone++;
		}
	}
	if (gone) {
		say("miosd: log store %llu MB: %d oldest files deleted, %llu MB left\n", before >> 20, gone, after >> 20);
	}
}

#endif /* LOGTRIM_H */
