/*
 * core_test.c — the logic tests carried from the GTK build: search-query
 * parsing, recurrence arithmetic, and the database schema.
 *
 * Links against the core objects only (no AppKit).  Still on GLib's g_test
 * harness this phase; the tests written for the fork (the other
 * test programs beside this one) use tests/check.h instead.
 *
 * Run:  make test
 */
#include <glib.h>
#include <glib/gstdio.h>
#include <string.h>
#include "db.h"
#include "search.h"
#include "recur.h"
#include "task_dates.h"
#include "task_paths.h"

/* ---------------------------------------------------------------------------
 * Helpers
 * ------------------------------------------------------------------------- */

/*
 * make_task — a heap-allocated Task with a title and notes, status New.
 *
 * Inputs:
 *   title — the title; NULL reads as ""
 *   notes — the notes; NULL reads as ""
 *
 * Output:
 *   the task; free with task_free().
 */
static Task *
make_task(const gchar *title, const gchar *notes)
{
    Task *t   = g_new0(Task, 1);
    t->title  = g_strdup(title != NULL ? title : "");
    t->notes  = g_strdup(notes != NULL ? notes  : "");
    t->status = TASK_STATUS_NEW;
    return t;
}

/*
 * scratch_dir — a fresh directory for one database test, inside the sandbox
 * (never the system temporary folder: every test keeps its data in dev/).
 *
 * Output:
 *   the directory's path (g_free); the test stops if it cannot be made.
 */
static gchar *
scratch_dir(void)
{
    const gchar *base = g_getenv(TASK_DATA_DIR_ENV);
    g_assert_nonnull(base);
    g_assert_false(task_path_is_live_data(base));

    gchar *dir = g_build_filename(base, "core-XXXXXX", NULL);
    g_assert_nonnull(g_mkdtemp(dir));
    return dir;
}

/* ---------------------------------------------------------------------------
 * Search tests
 * ------------------------------------------------------------------------- */

/*
 * test_search_null_returns_null — a query with no usable term parses to NULL ("no filter").
 */
static void
test_search_null_returns_null(void)
{
    g_assert_null(task_search_parse(NULL));
    g_assert_null(task_search_parse(""));
    g_assert_null(task_search_parse("   "));
    g_assert_null(task_search_parse("-"));          /* bare exclude: no terms */
}

/*
 * test_search_basic_match — a single term matches a title containing it and not another.
 */
static void
test_search_basic_match(void)
{
    TaskSearch *q = task_search_parse("groceries");
    g_assert_nonnull(q);

    Task *yes = make_task("Buy groceries", NULL);
    Task *no  = make_task("Call dentist",  NULL);

    g_assert_true(task_search_matches(q, yes, NULL));
    g_assert_false(task_search_matches(q, no,  NULL));

    task_free(yes);
    task_free(no);
    task_search_free(q);
}

/*
 * test_search_case_insensitive — matching ignores case.
 */
static void
test_search_case_insensitive(void)
{
    TaskSearch *q = task_search_parse("GROCERIES");
    g_assert_nonnull(q);

    Task *t = make_task("Buy groceries", NULL);
    g_assert_true(task_search_matches(q, t, NULL));
    task_free(t);
    task_search_free(q);
}

/*
 * test_search_multi_term_and — several terms must all be present.
 */
static void
test_search_multi_term_and(void)
{
    TaskSearch *q = task_search_parse("buy milk");
    g_assert_nonnull(q);

    Task *both = make_task("Buy milk and bread", NULL);
    Task *one  = make_task("Buy bread",          NULL);

    g_assert_true(task_search_matches(q, both, NULL));
    g_assert_false(task_search_matches(q, one,  NULL));

    task_free(both);
    task_free(one);
    task_search_free(q);
}

/*
 * test_search_exclude — a -term excludes tasks containing it.
 */
static void
test_search_exclude(void)
{
    TaskSearch *q = task_search_parse("buy -milk");
    g_assert_nonnull(q);

    Task *included = make_task("Buy bread",       NULL);
    Task *excluded = make_task("Buy milk and bread", NULL);

    g_assert_true(task_search_matches(q, included, NULL));
    g_assert_false(task_search_matches(q, excluded, NULL));

    task_free(included);
    task_free(excluded);
    task_search_free(q);
}

/*
 * test_search_notes_field — the notes are searched as well as the title.
 */
static void
test_search_notes_field(void)
{
    TaskSearch *q = task_search_parse("urgent");
    g_assert_nonnull(q);

    Task *in_notes = make_task("Weekly review", "urgent: prepare agenda");
    Task *absent   = make_task("Weekly review", "nothing special");

    g_assert_true(task_search_matches(q, in_notes, NULL));
    g_assert_false(task_search_matches(q, absent,   NULL));

    task_free(in_notes);
    task_free(absent);
    task_search_free(q);
}

/* ---------------------------------------------------------------------------
 * Recurrence arithmetic tests
 * ------------------------------------------------------------------------- */

/*
 * local_midnight — the unix time of a local calendar day's midnight.
 *
 * Inputs:
 *   year, month, day — the day
 *
 * Output:
 *   the timestamp.
 */
static gint64
local_midnight(gint year, gint month, gint day)
{
    GTimeZone *tz = task_local_tz();
    GDateTime *dt = g_date_time_new(tz, year, month, day, 0, 0, 0);
    gint64 ts = g_date_time_to_unix(dt);
    g_date_time_unref(dt);
    return ts;
}

/*
 * test_recur_advance_daily — one day on from a local midnight is the next local midnight.
 */
static void
test_recur_advance_daily(void)
{
    gint64 jan1  = local_midnight(2026, 1, 1);
    gint64 jan2  = local_midnight(2026, 1, 2);
    gint64 result = task_recur_advance(jan1, TASK_RECUR_DAY, 1, 0);
    g_assert_cmpint(result, ==, jan2);
}

/*
 * test_recur_advance_weekly — one week on.
 */
static void
test_recur_advance_weekly(void)
{
    gint64 jan1  = local_midnight(2026, 1,  1);
    gint64 jan8  = local_midnight(2026, 1,  8);
    gint64 result = task_recur_advance(jan1, TASK_RECUR_WEEK, 1, 0);
    g_assert_cmpint(result, ==, jan8);
}

/*
 * test_recur_advance_monthly — one month on keeps the day of the month.
 */
static void
test_recur_advance_monthly(void)
{
    gint64 jan1  = local_midnight(2026, 1, 1);
    gint64 feb1  = local_midnight(2026, 2, 1);
    gint64 result = task_recur_advance(jan1, TASK_RECUR_MONTH, 1, 0);
    g_assert_cmpint(result, ==, feb1);
}

/*
 * test_recur_monthly_clamp — a month step from the 31st clamps to the month's last day,
 * and the clamp is sticky on the next step.
 */
static void
test_recur_monthly_clamp(void)
{
    /* Jan 31 + 1 month → Feb 28 (not the 31st, which doesn't exist).
     * The clamp is STICKY: the next step is Mar 28, not Mar 31.          */
    gint64 jan31  = local_midnight(2026, 1, 31);
    gint64 feb28  = local_midnight(2026, 2, 28);
    gint64 mar28  = local_midnight(2026, 3, 28);

    gint64 step1 = task_recur_advance(jan31, TASK_RECUR_MONTH, 1, 0);
    gint64 step2 = task_recur_advance(step1, TASK_RECUR_MONTH, 1, 0);

    g_assert_cmpint(step1, ==, feb28);
    g_assert_cmpint(step2, ==, mar28);
}

/*
 * test_recur_advance_interval — an interval of 2 weeks advances 14 days.
 */
static void
test_recur_advance_interval(void)
{
    /* every 2 weeks */
    gint64 jan1  = local_midnight(2026, 1,  1);
    gint64 jan15 = local_midnight(2026, 1, 15);
    gint64 result = task_recur_advance(jan1, TASK_RECUR_WEEK, 2, 0);
    g_assert_cmpint(result, ==, jan15);
}

/*
 * recurring_task — a bare task at nine o'clock, for the next-occurrence
 * tests.
 *
 * Inputs:
 *   due      — the local midnight of its due day, 0 for none
 *   unit     — the repeat unit
 *   interval — the repeat count
 *
 * Output:
 *   the task (no strings: do not task_free it).
 */
static Task
recurring_task(gint64 due, TaskRecurUnit unit, gint interval)
{
    Task t = { 0 };

    t.due            = due;
    t.due_time       = 9 * 60;
    t.recur_time     = 9 * 60;
    t.recur_unit     = unit;
    t.recur_interval = interval;
    return t;
}

/*
 * test_recur_next_after_daily — completing a daily task due today moves it
 * to tomorrow at the schedule's time, whether it is completed before or
 * after the due moment.
 */
static void
test_recur_next_after_daily(void)
{
    gint64 jan10 = local_midnight(2026, 1, 10);
    gint64 jan11 = local_midnight(2026, 1, 11);
    Task   t     = recurring_task(jan10, TASK_RECUR_DAY, 1);

    g_assert_cmpint(task_recur_next_after(&t, jan10 + 12 * 3600), ==, jan11 + 9 * 3600);
    g_assert_cmpint(task_recur_next_after(&t, jan10 + 2 * 3600),  ==, jan11 + 9 * 3600);
}

/*
 * test_recur_next_after_skips — a task completed weeks late lands on the
 * first occurrence still ahead, not on the ones it missed.
 */
static void
test_recur_next_after_skips(void)
{
    gint64 jan10 = local_midnight(2026, 1, 10);
    gint64 feb3  = local_midnight(2026, 2, 3);
    gint64 feb4  = local_midnight(2026, 2, 4);
    Task   t     = recurring_task(jan10, TASK_RECUR_DAY, 1);

    g_assert_cmpint(task_recur_next_after(&t, feb3 + 10 * 3600), ==, feb4 + 9 * 3600);
    /* Weekly from Saturday Jan 10: the Saturday after Feb 3 is Feb 7. */
    t = recurring_task(jan10, TASK_RECUR_WEEK, 1);
    g_assert_cmpint(task_recur_next_after(&t, feb3 + 10 * 3600), ==,
                    local_midnight(2026, 2, 7) + 9 * 3600);
}

/*
 * test_recur_next_after_hourly — an hourly stride steps from the due
 * moment itself and skips past now by division.
 */
static void
test_recur_next_after_hourly(void)
{
    gint64 jan10 = local_midnight(2026, 1, 10);
    Task   t     = recurring_task(jan10, TASK_RECUR_HOUR, 3);

    g_assert_cmpint(task_recur_next_after(&t, jan10 + 10 * 3600), ==, jan10 + 12 * 3600);
    g_assert_cmpint(task_recur_next_after(&t, jan10 + 20 * 3600), ==, jan10 + 21 * 3600);
}

/*
 * test_recur_next_after_undated — a task with no due date is seeded as the
 * editor would seed it; one that does not recur has no next occurrence.
 */
static void
test_recur_next_after_undated(void)
{
    gint64 jan10 = local_midnight(2026, 1, 10);
    Task   t     = recurring_task(0, TASK_RECUR_DAY, 1);

    g_assert_cmpint(task_recur_next_after(&t, jan10 + 12 * 3600), ==,
                    task_recur_seed(&t, jan10 + 12 * 3600));
    g_assert_cmpint(task_recur_next_after(&t, jan10 + 12 * 3600), ==,
                    local_midnight(2026, 1, 11) + 9 * 3600);
    t.recur_interval = 0;
    g_assert_cmpint(task_recur_next_after(&t, jan10), ==, 0);
}

/*
 * test_recur_due_of — an occurrence splits into the due day and its minutes.
 */
static void
test_recur_due_of(void)
{
    gint64 jan10    = local_midnight(2026, 1, 10);
    gint64 due      = 0;
    gint   due_time = 0;

    g_assert_true(task_recur_due_of(jan10 + 14 * 3600 + 30 * 60, &due, &due_time));
    g_assert_cmpint(due, ==, jan10);
    g_assert_cmpint(due_time, ==, 14 * 60 + 30);
}

/* ---------------------------------------------------------------------------
 * Database schema tests
 * ------------------------------------------------------------------------- */

/*
 * file_version — a connection's PRAGMA user_version.
 *
 * Inputs:
 *   sq — the connection
 *
 * Output:
 *   the version, or -1 when it cannot be read.
 */
static int
file_version(sqlite3 *sq)
{
    sqlite3_stmt *st = NULL;
    int           v  = -1;
    if (sqlite3_prepare_v2(sq, "PRAGMA user_version", -1, &st, NULL) == SQLITE_OK &&
        sqlite3_step(st) == SQLITE_ROW)
        v = sqlite3_column_int(st, 0);
    sqlite3_finalize(st);
    return v;
}

/*
 * test_db_fresh_schema — a new database file opens (the shared module
 * creates the full schema and stamps it) and closes.
 */
static void
test_db_fresh_schema(void)
{
    GError *err   = NULL;
    gchar  *tmpdir = scratch_dir();

    gchar *path = g_build_filename(tmpdir, "tasks.db", NULL);

    TaskDatabase *db = task_db_open(path, &err);
    g_assert_no_error(err);
    g_assert_nonnull(db);
    g_assert_cmpint(file_version(shared_db_handle(db->shared)), ==, SHARED_DB_SCHEMA_VERSION);

    task_db_close(db);

    g_remove(path);
    g_remove(tmpdir);
    g_free(path);
    g_free(tmpdir);
}

/*
 * test_db_open_existing — task_db_open_existing refuses a missing file,
 * in words that say so, and creates nothing; once task_db_open has made
 * the file it opens it.
 */
static void
test_db_open_existing(void)
{
    GError *err    = NULL;
    gchar  *tmpdir = scratch_dir();
    gchar  *path   = g_build_filename(tmpdir, "existing.db", NULL);

    g_assert_null(task_db_open_existing(path, &err));
    g_assert_nonnull(err);
    g_assert_nonnull(strstr(err->message, "does not exist"));
    g_clear_error(&err);
    g_assert_false(g_file_test(path, G_FILE_TEST_EXISTS));

    task_db_close(task_db_open(path, &err));
    g_assert_no_error(err);
    TaskDatabase *db = task_db_open_existing(path, &err);
    g_assert_no_error(err);
    g_assert_nonnull(db);
    g_assert_cmpint(task_db_task_create(db, 0, "Written", "probe"), >, 0);
    task_db_close(db);

    g_remove(path);
    g_remove(tmpdir);
    g_free(path);
    g_free(tmpdir);
}

/*
 * test_db_other_version_refused — an old Tasks database (schema v14, no
 * application_id) is refused with the shared module's words, and left
 * exactly as it was: not stamped, given no tables, its journal mode
 * unchanged.
 */
static void
test_db_other_version_refused(void)
{
    GError  *err    = NULL;
    gchar   *tmpdir = scratch_dir();
    gchar   *path   = g_build_filename(tmpdir, "old.db", NULL);
    sqlite3 *sq     = NULL;

    g_assert_cmpint(sqlite3_open(path, &sq), ==, SQLITE_OK);
    g_assert_cmpint(sqlite3_exec(sq, "CREATE TABLE tasks (id INTEGER PRIMARY KEY);"
                                     "PRAGMA user_version = 14", NULL, NULL, NULL),
                    ==, SQLITE_OK);
    sqlite3_close(sq);

    TaskDatabase *db = task_db_open(path, &err);
    g_assert_null(db);
    g_assert_nonnull(err);
    g_assert_nonnull(strstr(err->message, "is not a shared database"));
    g_clear_error(&err);

    g_assert_cmpint(sqlite3_open(path, &sq), ==, SQLITE_OK);
    g_assert_cmpint(file_version(sq), ==, 14);
    sqlite3_stmt *st = NULL;
    g_assert_cmpint(sqlite3_prepare_v2(sq, "SELECT count(*) FROM sqlite_master",
                                       -1, &st, NULL), ==, SQLITE_OK);
    g_assert_cmpint(sqlite3_step(st), ==, SQLITE_ROW);
    g_assert_cmpint(sqlite3_column_int(st, 0), ==, 1);
    sqlite3_finalize(st);
    g_assert_cmpint(sqlite3_prepare_v2(sq, "PRAGMA journal_mode", -1, &st, NULL),
                    ==, SQLITE_OK);
    g_assert_cmpint(sqlite3_step(st), ==, SQLITE_ROW);
    g_assert_cmpstr((const char *)sqlite3_column_text(st, 0), ==, "delete");
    sqlite3_finalize(st);
    sqlite3_close(sq);

    g_remove(path);
    g_remove(tmpdir);
    g_free(path);
    g_free(tmpdir);
}

/*
 * test_db_create_read_task — a list and a task can be created and the task read back
 * with its fields.
 */
static void
test_db_create_read_task(void)
{
    GError *err    = NULL;
    gchar  *tmpdir = scratch_dir();

    gchar *path = g_build_filename(tmpdir, "tasks.db", NULL);
    TaskDatabase *db = task_db_open(path, &err);
    g_assert_no_error(err);
    g_assert_nonnull(db);

    /* A task may carry no tag: NULL and a blank name both make one. */
    gint64 loose = task_db_task_create(db, 0, "Untagged", NULL);
    g_assert_cmpint(loose, >, 0);
    g_assert_cmpint(task_db_task_create(db, 0, "Untagged", "  "), >, loose);
    GPtrArray *loose_tags = task_db_task_tags(db, loose);
    g_assert_cmpuint(loose_tags->len, ==, 0);
    task_ptr_array_free_tags(loose_tags);
    gint64 task_id = task_db_task_create(db, 0, "Walk the dog", "Test");
    g_assert_cmpint(task_id, >, 0);

    /* Read the task back and check its fields. */
    Task *t = task_db_task_get(db, task_id);
    g_assert_nonnull(t);
    g_assert_cmpstr(t->title, ==, "Walk the dog");
    g_assert_cmpint(t->parent_id, ==, 0);
    g_assert_cmpint(t->status, ==, TASK_STATUS_NEW);
    g_assert_cmpint(t->updated_at, >, 0);   /* stamped on create */
    task_free(t);

    task_db_close(db);
    g_remove(path);
    g_remove(tmpdir);
    g_free(path);
    g_free(tmpdir);
}

/*
 * test_db_create_due_time_default — a new task's due time is
 * SHARED_DB_TASK_DUE_TIME_DEFAULT: Tasks leaves it to the column DEFAULT
 * (as Notes does), and the shared module, the only creator of the schema,
 * writes that DEFAULT from the macro.
 */
static void
test_db_create_due_time_default(void)
{
    GError  *err    = NULL;
    gchar   *tmpdir = scratch_dir();
    gchar   *path   = g_build_filename(tmpdir, "tasks.db", NULL);

    TaskDatabase *db = task_db_open(path, &err);
    g_assert_no_error(err);
    gint64 task_id = task_db_task_create(db, 0, "Task", "L");

    Task *t = task_db_task_get(db, task_id);
    g_assert_nonnull(t);
    g_assert_cmpint(t->due_time, ==, SHARED_DB_TASK_DUE_TIME_DEFAULT);
    task_free(t);

    task_db_close(db);
    g_remove(path);
    g_remove(tmpdir);
    g_free(path);
    g_free(tmpdir);
}

/*
 * test_db_status_stamps_updated_at — a status change stamps updated_at (sleeps one
 * second so the clock moves).
 */
static void
test_db_status_stamps_updated_at(void)
{
    GError *err    = NULL;
    gchar  *tmpdir = scratch_dir();

    gchar *path = g_build_filename(tmpdir, "tasks.db", NULL);
    TaskDatabase *db = task_db_open(path, &err);
    g_assert_no_error(err);

    gint64 task_id = task_db_task_create(db, 0, "Task", "L");

    Task *before = task_db_task_get(db, task_id);
    gint64 at_create = before->updated_at;
    task_free(before);

    /* Sleep 1 second so the clock moves. */
    g_usleep(G_USEC_PER_SEC);

    task_db_task_set_status(db, task_id, TASK_STATUS_DONE);

    Task *after = task_db_task_get(db, task_id);
    g_assert_cmpint(after->updated_at, >, at_create);
    g_assert_cmpint(after->status, ==, TASK_STATUS_DONE);
    task_free(after);

    task_db_close(db);
    g_remove(path);
    g_remove(tmpdir);
    g_free(path);
    g_free(tmpdir);
}

/*
 * main — register the cases with the g_test harness and run them.
 *
 * Inputs:
 *   argc, argv — passed to g_test_init (its options, e.g. -p to pick a case)
 *
 * Output:
 *   0 when every case passed.
 */
/*
 * test_db_reminder_dismissal — a dismissed reminder stays dismissed, only
 * that key does, it survives a reopen, and pruning forgets it.
 */
static void
test_db_reminder_dismissal(void)
{
    GError *err    = NULL;
    gchar  *tmpdir = scratch_dir();
    gchar  *path   = g_build_filename(tmpdir, "tasks.db", NULL);
    TaskDatabase *db = task_db_open(path, &err);
    g_assert_no_error(err);

    g_assert_false(task_db_reminder_is_dismissed(db, "due:7:2026-10-18"));
    g_assert_true(task_db_reminder_dismiss(db, "due:7:2026-10-18"));
    g_assert_true(task_db_reminder_is_dismissed(db, "due:7:2026-10-18"));
    g_assert_false(task_db_reminder_is_dismissed(db, "due:7:2026-10-19"));   /* a new due date */
    task_db_close(db);

    db = task_db_open(path, &err);
    g_assert_no_error(err);
    g_assert_true(task_db_reminder_is_dismissed(db, "due:7:2026-10-18"));
    task_db_reminders_prune(db, (gint64)time(NULL) + 10);
    g_assert_false(task_db_reminder_is_dismissed(db, "due:7:2026-10-18"));
    task_db_close(db);

    g_remove(path);
    g_remove(tmpdir);
    g_free(path);
    g_free(tmpdir);
}

int
main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);

    /* Search */
    g_test_add_func("/search/null_returns_null",    test_search_null_returns_null);
    g_test_add_func("/search/basic_match",          test_search_basic_match);
    g_test_add_func("/search/case_insensitive",     test_search_case_insensitive);
    g_test_add_func("/search/multi_term_and",       test_search_multi_term_and);
    g_test_add_func("/search/exclude",              test_search_exclude);
    g_test_add_func("/search/notes_field",          test_search_notes_field);

    /* Recurrence */
    g_test_add_func("/recur/advance_daily",         test_recur_advance_daily);
    g_test_add_func("/recur/advance_weekly",        test_recur_advance_weekly);
    g_test_add_func("/recur/advance_monthly",       test_recur_advance_monthly);
    g_test_add_func("/recur/monthly_clamp",         test_recur_monthly_clamp);
    g_test_add_func("/recur/advance_interval",      test_recur_advance_interval);
    g_test_add_func("/recur/next_after_daily",      test_recur_next_after_daily);
    g_test_add_func("/recur/next_after_skips",      test_recur_next_after_skips);
    g_test_add_func("/recur/next_after_hourly",     test_recur_next_after_hourly);
    g_test_add_func("/recur/next_after_undated",    test_recur_next_after_undated);
    g_test_add_func("/recur/due_of",                test_recur_due_of);

    /* Database */
    g_test_add_func("/db/fresh_schema",             test_db_fresh_schema);
    g_test_add_func("/db/open_existing",            test_db_open_existing);
    g_test_add_func("/db/other_version_refused", test_db_other_version_refused);
    g_test_add_func("/db/create_read_task",         test_db_create_read_task);
    g_test_add_func("/db/create_due_time_default",  test_db_create_due_time_default);
    g_test_add_func("/db/status_stamps_updated_at", test_db_status_stamps_updated_at);
    g_test_add_func("/db/reminder_dismissal",       test_db_reminder_dismissal);

    return g_test_run();
}
