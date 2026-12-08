// sqltest DIR: what sqlite's WAL mode does on this root (open, WAL, write, checkpoint);
// prints sqlite's extended error code and the failing system errno.
#include <sqlite3.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
static int step(sqlite3 *db, const char *sql)
{
    char *err = NULL;
    int rc = sqlite3_exec(db, sql, NULL, NULL, &err);
    printf("%-60s -> %d ext %d errno %d %s\n", sql, rc, sqlite3_extended_errcode(db), sqlite3_system_errno(db), err ? err : "");
    sqlite3_free(err);
    return rc;
}
int main(int argc, char **argv)
{
    char path[512];
    snprintf(path, sizeof(path), "%s/sqltest.db", argc > 1 ? argv[1] : "/private/var/mobile/Library");
    sqlite3 *db;
    int flags = SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE;
    if (argc > 2) flags |= (int)strtol(argv[2], NULL, 0); // e.g. 0x00300000 file protection class C
    int rc = sqlite3_open_v2(path, &db, flags, NULL);
    printf("open %s -> %d ext %d errno %d\n", path, rc, sqlite3_extended_errcode(db), sqlite3_system_errno(db));
    step(db, "PRAGMA journal_mode=WAL");
    step(db, "CREATE TABLE IF NOT EXISTS t(x)");
    step(db, "INSERT INTO t VALUES(1)");
    step(db, "PRAGMA wal_checkpoint(FULL)");
    step(db, "PRAGMA fullfsync=1");
    step(db, "INSERT INTO t VALUES(2)");
    step(db, "PRAGMA journal_mode=DELETE");
    step(db, "INSERT INTO t VALUES(3)");
    sqlite3_close(db);
    return 0;
}
