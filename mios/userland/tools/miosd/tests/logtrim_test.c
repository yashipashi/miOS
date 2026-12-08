/* host test of logtrim.h's plan: cc -Wall -Wextra tests/logtrim_test.c -o /tmp/lt && /tmp/lt */
#include "../logtrim.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %d: %s\n", __LINE__, #c); fails++; } } while (0)

int
main(void)
{
	struct logtrim_file f[6];
	/* under the high mark: nothing */
	for (int i = 0; i < 3; i++) {
		snprintf(f[i].path, sizeof(f[i].path), "p%d", i);
		f[i].size = 100;
		f[i].mtime = i;
		f[i].dir = 0;
	}
	CHECK(logtrim_plan(f, 3, 1000, 500) == 300);
	CHECK(!f[0].del && !f[1].del && !f[2].del);
	/* over: oldest first down to the low mark, never the newest of a directory */
	int64_t mt[6] = { 50, 10, 20, 30, 40, 60 };
	int dir[6] = { 1, 0, 0, 1, 0, 1 };
	for (int i = 0; i < 6; i++) {
		snprintf(f[i].path, sizeof(f[i].path), "q%d", i);
		f[i].size = 100;
		f[i].mtime = mt[i];
		f[i].dir = dir[i];
	}
	uint64_t left = logtrim_plan(f, 6, 500, 150);   /* sorted: 10(0) 20(0) 30(1) 40(0,newest) 50(1) 60(1,newest) */
	CHECK(f[0].mtime == 10 && f[0].del && f[1].del && f[2].del);
	CHECK(!f[3].del);                               /* newest of dir 0 */
	CHECK(f[4].del);                                /* 50, dir 1, not its newest */
	CHECK(!f[5].del);                               /* newest of dir 1 */
	CHECK(left == 200);                             /* can't go below the two newest */
	printf("%s\n", fails ? "logtrim: FAILED" : "logtrim: all passed");
	return fails != 0;
}
