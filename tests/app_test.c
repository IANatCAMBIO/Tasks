/*
 * app_test.c — the event bus (src/task_app.h), the due-date tint and
 * the 3-Day Forecast (src/task_dates.h, src/core_views.h) and the worker scheduler running under the main-loop
 * service (src/task_worker.h), and completing a repeating task's iteration
 * (src/recur.h).
 */

#include "fixture.h"
#include "core_views.h"
#include "recur.h"
#include "task_config.h"
#include "task_dates.h"
#include "task_view.h"
#include "task_worker.h"

#include <string.h>

/* What the listeners record. */
static int   calls[5];
static guint ids[4];
static char  last_message[64];

/*
 * on_event_0 — a listener that unsubscribes ITSELF and listener 2 while the
 * event is being fired.
 *
 * Inputs:
 *   app  — the context
 *   data — unused
 */
static void
on_event_0(TaskApp *app, gpointer data)
{
    (void)data;
    calls[0]++;
    task_app_unlisten(app, ids[0]);
    task_app_unlisten(app, ids[2]);
}

/*
 * on_event — a plain counting listener.
 *
 * Inputs:
 *   app  — the context (unused)
 *   data — the index of the counter to bump, as a pointer
 */
static void
on_event(TaskApp *app, gpointer data)
{
    (void)app;
    calls[GPOINTER_TO_INT(data)]++;
}

/*
 * on_status — a status listener: keep the message.
 *
 * Inputs:
 *   app     — the context (unused)
 *   message — the message (borrowed)
 *   data    — unused
 */
static void
on_status(TaskApp *app, const gchar *message, gpointer data)
{
    (void)app;
    (void)data;
    snprintf(last_message, sizeof last_message, "%s", message);
}

/*
 * test_events — firing, the fallback, and unsubscribing mid-fire.
 *
 * Inputs:
 *   app — the context
 */
static void
test_events(TaskApp *app)
{
    task_app_notify_changed(app);
    task_app_notify_tasks(app);
    task_app_status(app, "nobody %s", "listening");
    check(1, "events: firing with no listeners is harmless");

    ids[0] = task_app_listen_changed(app, on_event_0, NULL);
    ids[1] = task_app_listen_changed(app, on_event, GINT_TO_POINTER(1));
    ids[2] = task_app_listen_changed(app, on_event, GINT_TO_POINTER(2));
    check(ids[0] != 0 && ids[1] != ids[0] && ids[2] != ids[1], "events: distinct ids");

    /* With no task-pane listener the light event falls back to the full
     * one; listener 0 removes itself and listener 2 as it runs. */
    task_app_notify_tasks(app);
    check(calls[0] == 1 && calls[1] == 1, "events: light event falls back to full");
    check(calls[2] == 0, "events: a listener removed mid-fire is not called");

    task_app_notify_changed(app);
    check(calls[0] == 1 && calls[1] == 2 && calls[2] == 0,
          "events: removed listeners stay removed");

    ids[3] = task_app_listen_tasks(app, on_event, GINT_TO_POINTER(3));
    task_app_notify_tasks(app);
    check(calls[3] == 1 && calls[1] == 2, "events: a task-pane listener takes the light event");

    guint sid = task_app_listen_status(app, on_status, NULL);
    task_app_status(app, "%d tasks", 3);
    check(strcmp(last_message, "3 tasks") == 0, "events: status message is formatted");

    task_app_unlisten(app, sid);
    task_app_unlisten(app, ids[1]);
    task_app_unlisten(app, ids[3]);
    task_app_unlisten(app, 9999);
    task_app_status(app, "unheard");
    check(strcmp(last_message, "3 tasks") == 0, "events: unsubscribed status listener is silent");
    check(task_app_listen_changed(app, NULL, NULL) == 0, "events: a NULL callback is refused");
}

/*
 * test_outside_changes — the watch (task_app_check_outside): another
 * connection's commit fires the full refresh once; the app's own writes,
 * and another connection's transaction that writes nothing (camb.io
 * Database's backup poll and its claim check), do not; the timer finds a change by itself.
 *
 * Inputs:
 *   app — the context
 */
static void
test_outside_changes(TaskApp *app)
{
    guint id = task_app_listen_changed(app, on_event, GINT_TO_POINTER(4));
    int   before;

    task_app_check_outside(app);                 /* settle the baseline */
    before = calls[4];
    check(!task_app_check_outside(app) && calls[4] == before,
          "outside: nothing changed, nothing fired");

    task_db_task_create(app->db, 0, "Own write", "probe");
    check(!task_app_check_outside(app) && calls[4] == before,
          "outside: the app's own write is not an outside change");

    TaskDatabase *other = task_db_open(shared_db_file(app->db->shared), NULL);
    task_db_task_create(other, 0, "Written elsewhere", "probe");
    check(task_app_check_outside(app) && calls[4] == before + 1,
          "outside: another connection's commit fires the full refresh");
    check(!task_app_check_outside(app) && calls[4] == before + 1,
          "outside: ... once");

    shared_db_begin(other->shared, NULL);
    shared_db_commit(other->shared, NULL);
    check(!task_app_check_outside(app),
          "outside: a transaction that writes nothing is not a change");

    task_app_watch_start(app);
    check(app->watch_timer != 0, "outside: the watch is armed");
    task_db_task_create(other, 0, "Seen by the timer", "probe");
    for (int i = 0; i < 40 && calls[4] == before + 1; i++) check_spin(0.05);
    check(calls[4] == before + 2, "outside: the watch finds a change by itself");
    task_app_watch_stop(app);
    check(app->watch_timer == 0, "outside: the watch stops");

    task_db_close(other);
    task_app_unlisten(app, id);
}

/*
 * test_urgency — the Due column's tint against today's bounds.
 */
static void
test_urgency(void)
{
    gint64 lo, hi;

    task_day_bounds(0, &lo, &hi);
    check(hi - lo >= 23 * 3600 && hi - lo <= 25 * 3600, "dates: today is about a day long");
    check(task_due_urgency(0) == task_due_none, "urgency: no date, no tint");
    check(task_due_urgency(lo - 1) == task_due_overdue, "urgency: before today is overdue");
    check(task_due_urgency(lo) == task_due_today, "urgency: local midnight is today");
    check(task_due_urgency(hi - 1) == task_due_today, "urgency: the last second of today");
    check(task_due_urgency(hi) == task_due_ahead, "urgency: tomorrow is ahead");
    check(task_due_urgency(task_due_instant(lo, 8 * 60)) == task_due_today,
          "urgency: a due moment today");
}

/*
 * test_forecast_span — the 3-Day Forecast's window: three calendar days,
 * or three business days with the weekend between them kept inside.
 */
static void
test_forecast_span(void)
{
    check(task_forecast_span(1, 3, FALSE) == 3, "forecast: three calendar days");
    check(task_forecast_span(5, 3, FALSE) == 3, "forecast: ... even from a Friday");
    check(task_forecast_span(1, 3, TRUE) == 3, "forecast: Monday's business days are Mon-Wed");
    check(task_forecast_span(3, 3, TRUE) == 3, "forecast: Wednesday's are Wed-Fri");
    check(task_forecast_span(4, 3, TRUE) == 5, "forecast: Thursday's run to Monday");
    check(task_forecast_span(5, 3, TRUE) == 5, "forecast: Friday's run to Tuesday");
    check(task_forecast_span(6, 3, TRUE) == 5, "forecast: Saturday's run to Wednesday");
    check(task_forecast_span(7, 3, TRUE) == 4, "forecast: Sunday's run to Wednesday");
    check(task_forecast_span(1, 0, TRUE) == 1, "forecast: fewer than one day counts one");

    gint64 lo, hi;
    task_day_bounds(2, &lo, &hi);
    check(task_forecast_end(3, FALSE) == hi, "forecast: the calendar window ends after the day after tomorrow");
    check(task_forecast_end(3, TRUE) >= hi, "forecast: the business window ends no sooner");
}

/*
 * due_task — a task with a tag, due at a given local midnight.
 *
 * Inputs:
 *   app   — the context
 *   tag   — the tag
 *   title — the title
 *   due   — local midnight, or 0 for no date
 *
 * Output:
 *   the task's id.
 */
static gint64
due_task(TaskApp *app, const char *tag, const char *title, gint64 due)
{
    gint64 id = task_db_task_create(app->db, 0, title, tag);
    Task  *t  = task_db_task_get(app->db, id);
    Task   after = *t;
    after.due = due;
    task_db_task_update(app->db, t, &after);
    task_free(t);
    return id;
}

/*
 * forecast_has — whether the 3-Day Forecast view shows a task.
 *
 * Inputs:
 *   app — the context
 *   id  — the task
 *
 * Output:
 *   TRUE when the view's query returns it.
 */
static gboolean
forecast_has(TaskApp *app, gint64 id)
{
    GPtrArray *tasks = task_view_find("forecast")->query(app, NULL);
    gboolean   found = FALSE;
    for (guint i = 0; i < tasks->len && !found; i++) {
        found = ((const Task *)g_ptr_array_index(tasks, i))->id == id;
    }
    task_ptr_array_free_tasks(tasks);
    return found;
}

/*
 * test_forecast_view — the 3-Day Forecast shows everything past due and
 * everything due inside its window, and nothing later or undated; the
 * business-days setting is on by default and widens the window.
 *
 * Inputs:
 *   app — the context
 */
static void
test_forecast_view(TaskApp *app)
{
    task_core_views_init();
    check(task_config_get_bool(TASK_CFG_FORECAST_BUSINESS_DAYS),
          "forecast: business days are counted by default");

    const char *list = "Forecast";
    gint64 lo, hi;
    task_day_bounds(-30, &lo, &hi);
    gint64 overdue = due_task(app, list, "Long overdue", lo);
    task_day_bounds(0, &lo, &hi);
    gint64 today   = due_task(app, list, "Today", lo);
    gint64 undated = due_task(app, list, "Undated", 0);

    gint64 business_end = task_forecast_end(3, TRUE);
    gint64 last_in      = due_task(app, list, "Last business day", business_end - 24 * 3600);
    gint64 after        = due_task(app, list, "After", business_end);

    check(forecast_has(app, overdue) && forecast_has(app, today),
          "forecast: past-due and today's tasks are shown");
    check(forecast_has(app, last_in), "forecast: the window's last day is shown");
    check(!forecast_has(app, after) && !forecast_has(app, undated),
          "forecast: later and undated tasks are not");

    task_config_set_bool(TASK_CFG_FORECAST_BUSINESS_DAYS, FALSE);
    task_day_bounds(2, &lo, &hi);
    gint64 day_after = due_task(app, list, "Day after tomorrow", lo);
    gint64 day_three = due_task(app, list, "Three days out", hi);
    check(forecast_has(app, day_after) && !forecast_has(app, day_three),
          "forecast: calendar days run to the day after tomorrow");
    task_config_set_bool(TASK_CFG_FORECAST_BUSINESS_DAYS, TRUE);
}

/*
 * test_overdue_range — the range the notification worker's startup pass
 * asks for, 1 .. end of today, holds open tasks due today or earlier and
 * not a task with no due date (due 0) nor a Done one.
 *
 * Inputs:
 *   app — the context
 */
static void
test_overdue_range(TaskApp *app)
{
    const char *list = "Overdue";
    gint64 lo, hi;
    task_day_bounds(-3, &lo, &hi);
    gint64 overdue = due_task(app, list, "Overdue open", lo);
    gint64 done    = due_task(app, list, "Overdue done", lo);
    task_day_bounds(0, &lo, &hi);
    gint64 today   = due_task(app, list, "Due today", lo);
    gint64 undated = due_task(app, list, "No due date", 0);
    check(task_db_task_set_status(app->db, done, TASK_STATUS_DONE),
          "overdue range: a task can be marked Done");

    GPtrArray *tasks = task_db_tasks_due_between(app->db, 1, hi, TRUE);
    gboolean has_overdue = FALSE, has_done = FALSE, has_today = FALSE, has_undated = FALSE;
    for (guint i = 0; i < tasks->len; i++) {
        gint64 id = ((const Task *)g_ptr_array_index(tasks, i))->id;
        has_overdue = has_overdue || id == overdue;
        has_done    = has_done    || id == done;
        has_today   = has_today   || id == today;
        has_undated = has_undated || id == undated;
    }
    task_ptr_array_free_tasks(tasks);
    check(has_overdue && has_today, "overdue range: past-due and today's open tasks are in it");
    check(!has_undated, "overdue range: a task with no due date is not");
    check(!has_done, "overdue range: a Done task is not");
}

/*
 * test_recurrence_complete — a repeating task is never Done: asking for Done
 * completes one iteration (logged, the due date moved on, In Progress), a
 * Done left by another writer is completed by the reconcile, the task
 * carries the Recurring tag while it repeats, and switching the repeat off
 * lets it be Done again and takes the tag off.
 *
 * Inputs:
 *   app — the context
 */
static void
test_recurrence_complete(TaskApp *app)
{
    gint64 id    = task_db_task_create(app->db, 0, "Daily", "Repeats");
    gint64 today = 0, hi = 0;
    task_day_bounds(0, &today, &hi);

    Task *t     = task_db_task_get(app->db, id);
    Task  after = *t;
    after.due            = today;
    after.due_time       = 9 * 60;
    after.recur_interval = 1;
    after.recur_unit     = TASK_RECUR_DAY;
    after.recur_time     = 9 * 60;
    task_db_task_update(app->db, t, &after);
    task_free(t);

    TaskTag *tag = task_db_tag_find(app->db, SHARED_DB_RECUR_TAG_NAME);
    check(tag != NULL && strcmp(tag->emoji, SHARED_DB_RECUR_TAG_EMOJI) == 0,
          "recurrence: a repeating task brings the Recurring tag, with its emoji");
    task_tag_free(tag);
    GPtrArray *tags = task_db_task_tags(app->db, id);
    check(tags->len == 2, "recurrence: the task carries its own tag and Recurring");
    task_ptr_array_free_tags(tags);

    check(task_db_task_set_status(app->db, id, TASK_STATUS_DONE),
          "recurrence: Done on a repeating task is written");
    t = task_db_task_get(app->db, id);
    check(t->status == TASK_STATUS_IN_PROGRESS,
          "recurrence: ... as In Progress, never Done");
    check(t->due > today, "recurrence: ... with the due date moved to the next iteration");
    check(t->due_time == 9 * 60, "recurrence: ... at the schedule's time");
    check(t->completed_at > 0, "recurrence: ... stamping the completion");
    GPtrArray *log = task_db_task_completions(app->db, id);
    check(log->len == 1 &&
          ((const TaskCompletion *)g_ptr_array_index(log, 0))->occurrence == today + 9 * 3600,
          "recurrence: one completed iteration is logged, for the due moment it was for");
    task_ptr_array_free_completions(log);
    gint64 due_after_one = t->due;
    task_free(t);

    /* Another writer (Notes) strikes the line: status Done, completed_at
     * stamped.  The reconcile completes that iteration as of that stamp. */
    gchar *sql = g_strdup_printf("UPDATE tasks SET status = %d, completed_at = 4242 WHERE id = %lld",
                                 (int)TASK_STATUS_DONE, (long long)id);
    sqlite3_exec(shared_db_handle(app->db->shared), sql, NULL, NULL, NULL);
    g_free(sql);
    check(task_recur_reconcile(app) == 1, "reconcile: one task left Done by another writer");
    t = task_db_task_get(app->db, id);
    check(t->status == TASK_STATUS_IN_PROGRESS && t->due > due_after_one,
          "reconcile: it is In Progress again, a further iteration on");
    log = task_db_task_completions(app->db, id);
    check(log->len == 2 &&
          ((const TaskCompletion *)g_ptr_array_index(log, 0))->completed_at == 4242,
          "reconcile: the iteration is logged as of the other writer's stamp, newest first");
    task_ptr_array_free_completions(log);
    check(task_recur_reconcile(app) == 0, "reconcile: nothing left to do is silent");

    /* The repeat switched off: an ordinary task again. */
    after = *t;
    after.recur_interval = 0;
    task_db_task_update(app->db, t, &after);
    task_free(t);
    tags = task_db_task_tags(app->db, id);
    check(tags->len == 1, "recurrence: switching the repeat off takes the Recurring tag off");
    task_ptr_array_free_tags(tags);
    check(task_db_tag_find(app->db, SHARED_DB_RECUR_TAG_NAME) == NULL,
          "recurrence: ... and the tag goes with its last carrier");
    task_db_task_set_status(app->db, id, TASK_STATUS_DONE);
    t = task_db_task_get(app->db, id);
    check(t->status == TASK_STATUS_DONE, "recurrence: a task that no longer repeats can be Done");
    task_free(t);
}

/*
 * main — run the context, date and scheduler tests.
 *
 * Output:
 *   0 when every check passed.
 */
int
main(void)
{
    TaskApp *app = fixture_open();

    test_events(app);
    test_outside_changes(app);
    test_urgency();
    test_forecast_span();
    test_forecast_view(app);
    test_overdue_range(app);
    test_recurrence_complete(app);
    fixture_close(app);
    return check_result();
}
