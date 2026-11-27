/* ===========================================================================
 * recur.c — recurring tasks (see recur.h for the rule and the reasoning)
 *
 * Three layers, smallest first: the unit names, the calendar arithmetic
 * (all of it through GDateTime — nothing here adds 86400 to a timestamp
 * and calls it a day), and completing an iteration, with the reconcile
 * that catches up on completions other writers made.
 * =========================================================================== */

#include "recur.h"
#include "task_app.h"
#include "task_dates.h"
#include "task_worker.h"
#include <string.h>
#include <time.h>

/* How many calendar steps one seed or skip may take.  A daily task and 55
 * years of absence; anything past that is a nonsense anchor rather than a
 * schedule, and the seeder re-anchors on today instead of spinning.  The
 * FIXED-length units never come near it — they are fast-forwarded with one
 * division (see recur_skip_past).                                          */
#define RECUR_MAX_STEPS 20000

/* ===========================================================================
 * Unit names.
 * =========================================================================== */

/* Plural unit names, indexed by TaskRecurUnit — so the editor's combo can
 * append them in order and read its active index back as the enum value.  */
static const gchar *recur_units[TASK_RECUR_N_UNITS] = {
    "minutes", "hours", "days", "weeks", "months", "years"
};

/* task_recur_unit_label() — see recur.h.                                   */
const gchar *
task_recur_unit_label(TaskRecurUnit unit)
{
    if (unit < 0 || unit >= TASK_RECUR_N_UNITS)
        return recur_units[TASK_RECUR_MINUTE];
    return recur_units[unit];
}

/* ===========================================================================
 * Calendar arithmetic.
 * =========================================================================== */

/* recur_dated() — does this unit describe a TIME OF DAY?
 *
 * Days and longer land "at 8am on such a day", so recur_time applies to
 * them; minutes and hours are a stride from wherever the schedule started
 * and have no time of day to honor.  The units are in ascending duration
 * order (db.h), which is what makes this one comparison.                   */
static gboolean
recur_dated(TaskRecurUnit unit)
{
    return unit >= TASK_RECUR_DAY;
}

/* task_recur_advance() — see recur.h.                                      */
gint64
task_recur_advance(gint64 from, TaskRecurUnit unit, gint interval,
                   gint at_minute)
{
    if (interval == 0)
        return from;
    GDateTime *dt = task_local_dt(from);
    if (dt == NULL)
        return from;
    GDateTime *out = NULL;
    switch (unit) {
    case TASK_RECUR_MINUTE: out = g_date_time_add_minutes(dt, interval); break;
    case TASK_RECUR_HOUR:   out = g_date_time_add_hours(dt, interval);   break;
    case TASK_RECUR_DAY:    out = g_date_time_add_days(dt, interval);    break;
    case TASK_RECUR_WEEK:   out = g_date_time_add_weeks(dt, interval);   break;
    case TASK_RECUR_MONTH:  out = g_date_time_add_months(dt, interval);  break;
    case TASK_RECUR_YEAR:   out = g_date_time_add_years(dt, interval);   break;
    }
    g_date_time_unref(dt);
    if (out == NULL)
        return from;
    gint64 ts = g_date_time_to_unix(out);
    g_date_time_unref(out);
    /* Re-apply the time of day for the dated units.  g_date_time_add_days
     * already keeps the wall clock across a DST boundary; this is what
     * makes an occurrence land at 8am even when the STARTING point did
     * not (a task whose due time was moved for one iteration, say).       */
    if (at_minute >= 0)
        ts = task_day_at_minute(ts, at_minute);
    return ts;
}

/* recur_step() — one repeat of THIS task's schedule, honoring its time of
 * day where the unit has one.  Every advance in this file goes through
 * here, so "which units get recur_time" is decided in exactly one place.   */
static gint64
recur_step(const Task *t, gint64 from)
{
    return task_recur_advance(from, t->recur_unit, t->recur_interval,
                              recur_dated(t->recur_unit) ? t->recur_time
                                                         : -1);
}

/*
 * recur_period_seconds — how long one repeat of a FIXED-length unit lasts.
 *
 * Inputs:
 *   t — the recurring task
 *
 * Output:
 *   the period in seconds for the minute and hour units; 0 for the dated
 *   units, whose repeats are calendar steps and not a fixed number of
 *   seconds (only GDateTime knows where the 31st of next month is), and
 *   for a task that does not recur.
 */
static gint64
recur_period_seconds(const Task *t)
{
    if (t->recur_interval <= 0 || recur_dated(t->recur_unit))
        return 0;
    return (t->recur_unit == TASK_RECUR_HOUR ? 3600 : 60) * (gint64)t->recur_interval;
}

/*
 * recur_skip_past — step an occurrence forward until it is AFTER `limit`.
 *
 * Inputs:
 *   t     — the recurring task (interval > 0)
 *   occ   — an occurrence of its schedule
 *   limit — the moment to get past (now)
 *
 * Output:
 *   the first occurrence of the schedule after `limit` that is at or after
 *   `occ`; `occ` itself when it is already past.  0 when the calendar
 *   cannot advance from `occ` (GDateTime cannot represent the result).
 *
 * Occurrences are SKIPPED, never replayed.  The fixed-length units skip
 * with a single division — a per-minute schedule and a month of absence is
 * otherwise 43200 GDateTime allocations — while the calendar units step.
 */
static gint64
recur_skip_past(const Task *t, gint64 occ, gint64 limit)
{
    gint64 period = recur_period_seconds(t);
    if (period > 0 && occ <= limit)
        occ += ((limit - occ) / period + 1) * period;
    for (gint i = 0; occ <= limit && i < RECUR_MAX_STEPS; i++) {
        gint64 next = recur_step(t, occ);
        if (next <= occ)
            return 0;                /* no forward progress                 */
        occ = next;
    }
    return occ > limit ? occ : 0;
}

/* task_recur_seed() — see recur.h.                                         */
gint64
task_recur_seed(const Task *t, gint64 now_ts)
{
    if (t == NULL || t->recur_interval <= 0)
        return 0;

    /* Minutes and hours have no time of day.  With no explicit start they
     * have no meaningful anchor either, so the next one is simply one
     * stride from now.  A start date PHASE-LOCKS the stride to it instead
     * — "every 3 hours" then means midnight, 3am, 6am rather than
     * "three hours from whenever I happened to save this".               */
    if (!recur_dated(t->recur_unit)) {
        if (t->recur_start <= 0)
            return recur_step(t, now_ts);
        /* task_day_at_minute, the same fold the dated branch below uses: the
         * anchor is the start DATE at the start TIME for every unit, so
         * "starting at 09:00, every 3 hours" phase-locks to 9, 12, 3
         * rather than to midnight.  One rule, no branch.                 */
        gint64 occ = task_day_at_minute(t->recur_start, t->recur_time);
        return occ > now_ts ? occ : recur_skip_past(t, occ, now_ts);
    }

    /* Dated units anchor on the start date when the user set one, and
     * otherwise on the due date they already chose — so "make this
     * weekly" keeps its weekday and "monthly" its day of the month
     * without anybody having to name a start.  The anchor itself counts
     * when it is still ahead of now: a task starting next Tuesday recurs
     * NEXT TUESDAY, not the one after.                                     */
    gint64 anchor = t->recur_start > 0 ? t->recur_start
                                       : (t->due > 0 ? t->due : now_ts);
    gint64 occ    = task_day_at_minute(anchor, t->recur_time);
    if (occ > now_ts)
        return occ;
    occ = recur_skip_past(t, occ, now_ts);

    /* The anchor was absurd (a due date decades back, or a step that
     * cannot advance): start from today instead of reporting a date in
     * the past.  Re-anchored, this cannot take more than one step for any
     * unit day-or-longer.                                                  */
    if (occ <= 0)
        occ = recur_skip_past(t, task_day_at_minute(now_ts, t->recur_time), now_ts);
    return occ;
}

/* task_recur_next_after() — see recur.h.                                   */
gint64
task_recur_next_after(const Task *t, gint64 now_ts)
{
    if (t == NULL || t->recur_interval <= 0)
        return 0;
    if (t->due <= 0)
        return task_recur_seed(t, now_ts);

    /* One repeat on from the iteration being completed, whether that was
     * early or late, and then past now: the iteration completed is the one
     * the task was due at, and the next one owed is the first still ahead. */
    gint64 cur  = task_due_instant(t->due, t->due_time);
    gint64 next = recur_step(t, cur);
    if (next <= cur)
        return 0;
    return recur_skip_past(t, next, now_ts);
}

/* task_recur_due_of() — see recur.h.                                       */
gboolean
task_recur_due_of(gint64 ts, gint64 *due, gint *due_time)
{
    GDateTime *dt = task_local_dt(ts);
    if (dt == NULL) {
        *due = 0;
        return FALSE;
    }
    *due = task_due_from_ymd(g_date_time_get_year(dt),
                             g_date_time_get_month(dt),
                             g_date_time_get_day_of_month(dt));
    /* The minutes come off `ts` ITSELF rather than from recur_time, and
     * that is deliberate: for the dated units recur_step has already
     * applied recur_time, so the two agree, while for the minute and hour
     * units — which have no recur_time at all — `ts` is the only thing
     * that knows what o'clock the occurrence is.  One rule, no branch.    */
    *due_time = g_date_time_get_hour(dt) * 60 + g_date_time_get_minute(dt);
    g_date_time_unref(dt);
    return TRUE;
}

/* ===========================================================================
 * The editor's summary line.
 * =========================================================================== */

/* task_recur_phrase() — see recur.h.
 *
 * The WEEKDAY comes off the occurrence rather than out of the schedule,
 * because the schedule does not hold one: "every week" anchored on the 7th
 * IS "every Monday", and the only place that fact lives is the date the
 * seeder produced.  Same reason nothing here names a day of the month —
 * "Every month" plus the Due line below it says it without an ordinal
 * suffix table.                                                            */
gchar *
task_recur_phrase(const Task *t, gint64 next_ts)
{
    if (t == NULL || t->recur_interval <= 0)
        return g_strdup("");

    gint   n    = t->recur_interval;
    gchar *body = NULL;

    switch (t->recur_unit) {
    case TASK_RECUR_MINUTE:
        body = n == 1 ? g_strdup("Every minute")
                      : g_strdup_printf("Every %d minutes", n);
        break;
    case TASK_RECUR_HOUR:
        body = n == 1 ? g_strdup("Every hour")
                      : g_strdup_printf("Every %d hours", n);
        break;
    case TASK_RECUR_DAY:
        body = n == 1 ? g_strdup("Every day")
                      : g_strdup_printf("Every %d days", n);
        break;
    case TASK_RECUR_WEEK: {
        GDateTime *dt  = task_local_dt(next_ts);
        gchar     *day = dt != NULL ? g_date_time_format(dt, "%A") : NULL;
        if (dt != NULL)
            g_date_time_unref(dt);
        if (day == NULL)             /* no weekday to name — say the unit  */
            body = n == 1 ? g_strdup("Every week")
                          : g_strdup_printf("Every %d weeks", n);
        else
            body = n == 1 ? g_strdup_printf("Every %s", day)
                          : g_strdup_printf("Every %d weeks on %s", n, day);
        g_free(day);
        break;
    }
    case TASK_RECUR_MONTH:
        body = n == 1 ? g_strdup("Every month")
                      : g_strdup_printf("Every %d months", n);
        break;
    case TASK_RECUR_YEAR:
        body = n == 1 ? g_strdup("Every year")
                      : g_strdup_printf("Every %d years", n);
        break;
    default:
        body = g_strdup("");
        break;
    }

    /* Only the dated units have a time of day to state — "every 3 hours at
     * 8am" is not a thing anyone can mean, which is the same rule
     * recur_step follows.                                                  */
    if (!recur_dated(t->recur_unit))
        return body;
    gchar *clock = task_clock_format(t->recur_time);
    gchar *out   = g_strdup_printf("%s at %s", body, clock);
    g_free(clock);
    g_free(body);
    return out;
}

/* task_recur_describe() — see recur.h.                                     */
gchar *
task_recur_describe(const Task *t, gint64 now_ts)
{
    if (t == NULL)
        return g_strdup("");
    /* SAY SO rather than going blank.  Interval 0 is the ordinary state
     * of a task nobody has given a schedule, and this line is the only
     * thing on screen that answers "is this task set to repeat?" — an
     * empty label answers nothing.                                        */
    if (t->recur_interval <= 0)
        return g_strdup("Does not repeat.");

    gboolean dated = t->due > 0;
    gint64   next  = dated ? task_due_instant(t->due, t->due_time)
                           : task_recur_seed(t, now_ts);
    if (next <= 0)
        return g_strdup("");

    gchar *phrase = task_recur_phrase(t, next);
    gchar *when   = task_schedule_when(next);   /* "11/30/26 at 9:00 AM" */
    gchar *out    = g_strdup_printf("%s\n%s %s", phrase,
                                    dated ? "Due" : "First due", when);
    g_free(phrase);
    g_free(when);
    return out;
}

/* ===========================================================================
 * Completing an iteration.
 * =========================================================================== */

/* task_recur_complete() — see recur.h.                                     */
gboolean
task_recur_complete(TaskDatabase *db, const Task *t, gint64 completed_at)
{
    if (db == NULL || t == NULL || t->recur_interval <= 0)
        return FALSE;

    gint64 occurrence = t->due > 0 ? task_due_instant(t->due, t->due_time) : 0;
    gint64 next       = task_recur_next_after(t, (gint64)time(NULL));
    gint64 due        = t->due;
    gint   due_time   = t->due_time;
    /* A calendar that cannot advance leaves the due date where it is: the
     * iteration is still logged and the task still open, so nothing is
     * lost but the move.                                                  */
    if (next > 0 && !task_recur_due_of(next, &due, &due_time)) {
        due      = t->due;
        due_time = t->due_time;
    }
    return task_db_task_recur_complete(db, t->id, completed_at, occurrence, due, due_time);
}

/* task_recur_reconcile() — see recur.h.                                    */
gint
task_recur_reconcile(struct TaskApp *app)
{
    if (app == NULL || app->db == NULL)
        return 0;

    GPtrArray *tasks   = task_db_tasks_recurring_done(app->db);
    gint64     now_ts  = (gint64)time(NULL);
    gint       changed = 0;

    for (guint i = 0; i < tasks->len; i++) {
        const Task *t = g_ptr_array_index(tasks, i);
        /* As of when the other writer finished it, where it said: Notes
         * stamps completed_at on the way into Done, like this app does.  */
        if (task_recur_complete(app->db, t, t->completed_at > 0 ? t->completed_at : now_ts))
            changed++;
    }
    task_ptr_array_free_tasks(tasks);

    if (changed > 0) {
        task_app_notify_tasks(app);
        task_app_status(app, "Recurrence: %d iteration%s completed elsewhere, "
                        "due date%s moved on", changed, changed == 1 ? "" : "s",
                        changed == 1 ? "" : "s");
    }
    return changed;
}

/* ===========================================================================
 * Registration (task_worker.h, task_app.h).
 * =========================================================================== */

/* The scheduler owns this (and disarms it when the worker is re-armed);
 * with no interval it never holds a timer, and is kept only because the
 * scheduler borrows a pointer from every worker it registers.             */
static guint recur_timer = 0;

/* recur_run() — the scheduler's entry point.  ON THE MAIN THREAD, against
 * the app's own connection: unlike the sync engines the reconcile makes no
 * network call and spawns no process, so `db_path` is not even needed —
 * the handle it would open is already here and already correct.            */
static void
recur_run(TaskApp *app, const gchar *db_path)
{
    (void)db_path;
    task_recur_reconcile(app);
}

/*
 * recur_refreshed — the app's full-refresh listener: an outside change may
 * have left a recurring task at Done.
 *
 * Inputs:
 *   app       — the context
 *   user_data — unused
 */
static void
recur_refreshed(TaskApp *app, gpointer user_data)
{
    (void)user_data;
    task_recur_reconcile(app);
}

static const TaskWorkerDef recur_worker = {
    .id               = "recurrence",
    /* Runs BEFORE the integrations (the calendar sync is 0): a due date
     * the reconcile moves should reach them in the same pass rather than
     * waiting for the next one.                                           */
    .sort             = -20,
    /* NO master switch.  A schedule on a task IS the request to act on
     * it, so a second thing to turn on could only ever leave a repeat set
     * in the editor doing nothing with no hint on the task as to why.     */
    .enabled_key      = NULL,
    /* NO interval either: nothing about a recurring task happens on a
     * clock.  A NULL key with period_min 0 makes the scheduler install no
     * timer, and ALWAYS makes it run the reconcile once at every arming —
     * launch, and a database switch — which is when a completion made
     * while the app was closed has to be caught up on.                    */
    .interval_key     = NULL,
    .period_min       = 0,
    .initial          = TASK_WORKER_INITIAL_ALWAYS,
    /* No `running` flag: the reconcile is synchronous on the main thread,
     * so an arming can never land on one already in flight.               */
    .running          = NULL,
    .timer            = &recur_timer,
    .run              = recur_run,
    .ready            = NULL,
};

/* task_recur_init() — see recur.h.                                         */
void
task_recur_init(struct TaskApp *app)
{
    task_worker_register(&recur_worker);
    task_app_listen_changed(app, recur_refreshed, NULL);
}
