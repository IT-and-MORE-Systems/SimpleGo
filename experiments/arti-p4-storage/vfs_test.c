/* Host control for the same OS_OTHER build and SQLite 3.54.1 amalgamation. */
#include "sqlite3.h"
#include <pthread.h>
#include <stdio.h>
#include <string.h>

#define CHECK(test) do { if (!(test)) { fprintf(stderr, "failed at line %d: %s\n", __LINE__, #test); return 1; } } while (0)

struct attempt {
    sqlite3_mutex *mutex;
    int result;
};

static void *try_mutex(void *arg)
{
    struct attempt *attempt = arg;
    attempt->result = sqlite3_mutex_try(attempt->mutex);
    if (attempt->result == SQLITE_OK) sqlite3_mutex_leave(attempt->mutex);
    return NULL;
}

int main(void)
{
    sqlite3 *db = NULL, *file = NULL;
    sqlite3_stmt *stmt = NULL;
    pthread_t worker;
    CHECK(sqlite3_initialize() == SQLITE_OK);
    CHECK(sqlite3_threadsafe() == 1);
    sqlite3_vfs *vfs = sqlite3_vfs_find(NULL);
    CHECK(vfs && strcmp(vfs->zName, "lab-memory-only") == 0 && !vfs->pNext);
    struct attempt attempt = { sqlite3_mutex_alloc(SQLITE_MUTEX_FAST), -1 };
    CHECK(attempt.mutex != NULL);
    sqlite3_mutex_enter(attempt.mutex);
    CHECK(pthread_create(&worker, NULL, try_mutex, &attempt) == 0);
    CHECK(pthread_join(worker, NULL) == 0 && attempt.result == SQLITE_BUSY);
    sqlite3_mutex_leave(attempt.mutex);
    CHECK(pthread_create(&worker, NULL, try_mutex, &attempt) == 0);
    CHECK(pthread_join(worker, NULL) == 0 && attempt.result == SQLITE_OK);
    sqlite3_mutex_free(attempt.mutex);
    puts("PASS pthread mutex contention and reacquisition");

    CHECK(sqlite3_open(":memory:", &db) == SQLITE_OK);
    CHECK(sqlite3_exec(db, "CREATE TABLE t(x); INSERT INTO t VALUES(1);"
        "BEGIN; UPDATE t SET x=2; ROLLBACK;", NULL, NULL, NULL) == SQLITE_OK);
    CHECK(sqlite3_prepare_v2(db, "SELECT x, length(randomblob(16)), unixepoch('now') FROM t",
        -1, &stmt, NULL) == SQLITE_OK);
    CHECK(sqlite3_step(stmt) == SQLITE_ROW && sqlite3_column_int(stmt, 0) == 1
        && sqlite3_column_int(stmt, 1) == 16 && sqlite3_column_int64(stmt, 2) > 0);
    CHECK(sqlite3_finalize(stmt) == SQLITE_OK);
    puts("PASS private pager, rollback and OS callbacks");

    CHECK(sqlite3_open("forbidden.db", &file) == SQLITE_CANTOPEN);
    CHECK(sqlite3_close(file) == SQLITE_OK);
    CHECK(sqlite3_exec(db, "ATTACH 'forbidden.db' AS disk", NULL, NULL, NULL) == SQLITE_CANTOPEN);
    int access = -1;
    CHECK(vfs->xAccess(vfs, "forbidden.db", SQLITE_ACCESS_EXISTS, &access) == SQLITE_IOERR_ACCESS);
    CHECK(vfs->xDelete(vfs, "forbidden.db", 0) == SQLITE_IOERR_DELETE);
    CHECK(sqlite3_close(db) == SQLITE_OK && sqlite3_shutdown() == SQLITE_OK);
    puts("PASS disk open, attach, access and deletion refused");
    return 0;
}
