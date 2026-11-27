/* ===========================================================================
 * recur.h — recurring tasks for Tasks
 *
 * A recurring task is an ORDINARY task that carries a schedule (the
 * recur_* columns on the row).  There is no second row type, no template,
 * and no generated series: the same task comes back round.  That is the
 * whole design, and it is what makes recurrence compose with everything
 * else for free — a recurring task has notes, subtasks, attachments, a
 * priority and a place in a list like any other, and Notes sees nothing
 * but the due date and status it ends up with.
 *
 * THE RULE, in one sentence: a recurring task is NEVER DONE — completing
 * it completes ONE ITERATION, which is logged, and its due date moves to
 * the next occurrence.
 *
 * Spelled out:
 *
 *   - `recur_interval` + `recur_unit` say how often ("every 2 weeks").
 *     0 interval means the task does not recur at all, which is every
 *     task until someone says otherwise.
 *   - The task's DUE DATE AND TIME (tasks.due, tasks.due_time) are the
 *     next iteration.  Nothing else records it: the old recur_next stamp
 *     and the roll-forward pass that moved the due date towards it are
 *     gone (schema 206), because the due date IS where the schedule
 *     lands next.  Switching recurrence on, or editing the schedule,
 *     seeds the due date with the first occurrence (task_recur_seed, from
 *     the editor); the user may still move one iteration by editing the
 *     due date directly.
 *   - `recur_start` is the DAY the schedule is anchored on, as a unix
 *     local midnight — the "Monday" half of "every Monday at 9:00 AM".
 *     It is a DATE and never a time: the time of day is `recur_time`, and
 *     the editor shows the two side by side as one phrase ("Starting
 *     <date> at <time>").  0 means unset, and the anchor then falls back
 *     to the task's due date and finally to today.  A start in the FUTURE
 *     is honored as the first occurrence, so "every Monday starting the
 *     7th" first fires on the 7th rather than a week later.
 *   - `recur_time` is the ANCHOR'S TIME OF DAY, in minutes past local
 *     midnight, default 08:00 — the "9:00 AM" half of the sentence whose
 *     other half is `recur_start`.  It reaches every unit, by two routes
 *     that are the same rule seen twice: for the DATED units it is the
 *     time each occurrence lands on (recur_step re-applies it), and for
 *     the MINUTE and HOUR units it phase-locks the stride, so "starting
 *     at 09:00, every 3 hours" means 9, 12, 3 rather than three hours
 *     from whenever the task happened to be saved.
 *
 * COMPLETING AN ITERATION (task_recur_complete) is what every "mark it
 * done" gesture means on a recurring task — the list's checkbox, the
 * context menu's Complete Iteration, the editor's status pop-up, a drop
 * on the board's Done lane, the Reminders panel's button — and it is ONE
 * write (task_db_task_recur_complete): a task_completion row saying when
 * and for which occurrence, completed_at stamped, the status set to In
 * Progress, and the due date moved to the first occurrence AFTER the one
 * just completed that is still ahead of now (task_recur_next_after).
 * Occurrences are SKIPPED, never replayed: a daily task completed after
 * a month away owes one completion and lands on tomorrow, not thirty.  A
 * recurring task is New until its first iteration is completed and In
 * Progress from then on; it can be Done only once its recurrence is
 * switched off (task_edit_apply holds that rule for the editor, and
 * task_db_task_set_status folds Done into a completion for every other
 * writer in this app).
 *
 * Notes and scripts know none of this: Notes strikes a line by writing
 * status Done, as it always has.  The RECONCILE (task_recur_reconcile)
 * is how such a write becomes an iteration: every live recurring task
 * sitting at Done has that iteration completed, stamped with the
 * completed_at the other writer left.  It runs at launch (and whenever
 * the database is re-armed, through the shared scheduler, task_worker.h)
 * and on every full refresh, which is where an outside change arrives
 * (task_app_check_outside) — registered FIRST among the listeners, in
 * start_config before any window exists, so every pane that refreshes
 * after it reads the reconciled row.  It is one query over a handful of
 * rows and runs on the main thread against the app's own connection.
 *
 * THERE ARE NO TIMERS AND NO CONFIG KEYS.  Nothing happens to a recurring
 * task on a schedule: it comes due, and stays due (overdue, after a
 * while) until someone completes the iteration.  The reset lead
 * (recur_lead) and the deadline-armed pass that honored it went with
 * schema 206, and the Settings had nothing for recurrence since
 * 2026-09-08.
 *
 * THE TAG.  Every recurring task carries the tag SHARED_DB_RECUR_TAG_NAME
 * ("Recurring", with its emoji), given and taken away by the shared
 * schema's triggers as recur_interval changes (shared_db.c), so it holds
 * for every writer and needs no code here; the editor only declines to
 * take it off a task that still recurs.
 * =========================================================================== */

#ifndef TASK_RECUR_H
#define TASK_RECUR_H

#include "db.h"

struct TaskApp;

/* task_recur_unit_label() — the user-facing plural of a unit ("minutes",
 * "hours", …), for the editor's unit combos.  Static string; out-of-range
 * reads "minutes".
 *
 * There are no PRESETS.  "Hourly / Daily / Weekly / Every 2 weeks /
 * Monthly / Custom…" was a combo in front of this until 2026-09-08, and
 * every one of those rows was nothing but a named (interval, unit) pair
 * that the "Every N units" row underneath could say directly.
 * ------------------------------------------------------------------------- */
const gchar *task_recur_unit_label(TaskRecurUnit unit);

/* ---------------------------------------------------------------------------
 * task_recur_advance() — `from` plus one repeat, by the CALENDAR.
 *
 * GDateTime does the arithmetic, so months keep their day-of-month where
 * the target month is long enough (and clamp to its last day where it is
 * not, which is what "monthly" has to mean on the 31st), weeks keep their
 * weekday, and a day step across a DST boundary keeps its wall-clock time
 * rather than sliding an hour.
 *
 * The month clamp is STICKY, and that is accepted rather than overlooked:
 * each step starts from the PREVIOUS occurrence, so a monthly task
 * anchored on the 31st runs Jan 31, Feb 28, Mar 28.  Un-sticking it needs
 * the original day-of-month kept as a separate anchor — a column and a
 * rule for a case nobody has asked for.
 *
 * `at_minute` >= 0 re-applies that time of day after the step (for the
 * day/week/month/year units, whose occurrences are "at 8am on such a
 * day"); pass -1 to keep the clock time the arithmetic produced, which is
 * what the minute and hour units want.
 *
 * A NEGATIVE interval steps BACK by the calendar, by the same rules.  That
 * is what a retention period is ("6 months ago": cleanup.h), and the one
 * calendar step belongs here rather than copied there with the other sign.
 * Recurrence itself never passes one — an interval of 0 is what means "does
 * not recur", and that still returns `from` untouched.
 *
 * Returns the new unix time, or `from` unchanged when interval is 0.
 * ------------------------------------------------------------------------- */
gint64 task_recur_advance(gint64 from, TaskRecurUnit unit, gint interval,
                          gint at_minute);

/* ---------------------------------------------------------------------------
 * task_recur_seed() — the first occurrence AT OR AFTER `now_ts`: what the
 * due date becomes when a schedule is switched on or edited.
 *
 * The anchor is `recur_start` when the user set one, else the task's
 * existing due date (so "make this weekly" keeps the weekday already
 * chosen), else `now_ts`.  Dated units land the anchor on recur_time
 * first; the minute and hour units phase-lock their stride to an explicit
 * start and otherwise simply step from now.
 *
 * An anchor still AHEAD of `now_ts` is itself the answer, which is what
 * makes "starting next Monday" start next Monday; a past anchor is
 * stepped forward until it passes now.
 *
 * Returns 0 when `t` does not recur.  Called by the editor whenever the
 * schedule is edited (task_edit_reseed) and by task_recur_next_after for a
 * task that has no due date yet — one function, so the two can never seed
 * differently.
 * ------------------------------------------------------------------------- */
gint64 task_recur_seed(const Task *t, gint64 now_ts);

/* ---------------------------------------------------------------------------
 * task_recur_next_after() — the occurrence the task is due at once the
 * iteration it is due at now has been completed: one repeat on from its
 * due moment (task_due_instant of due and due_time), then further on until
 * it is AFTER `now_ts`.
 *
 * Skipping is the point: a task completed late — weeks late — lands on the
 * next occurrence still ahead, not on the one it missed.  A task completed
 * EARLY (before its due moment) still moves one repeat on from the due
 * moment: that iteration is the one being completed.  A task with no due
 * date yet is seeded instead (task_recur_seed), so completing a schedule
 * that was never given a date gives it one.
 *
 * Returns 0 when `t` does not recur, or when the calendar cannot advance
 * from its due moment at all (the due date then stays where it is).
 * ------------------------------------------------------------------------- */
gint64 task_recur_next_after(const Task *t, gint64 now_ts);

/* ---------------------------------------------------------------------------
 * task_recur_due_of() — split an occurrence into the two columns a due
 * date is: tasks.due (the local midnight of its day) and tasks.due_time
 * (its minutes past that midnight).  tasks.due is DATE-ONLY (db.h), which
 * is why one moment goes to two columns rather than one timestamp.
 *
 * Inputs:
 *   ts       — the occurrence, as a unix time
 *
 * Outputs:
 *   *due      — the local midnight of its day; 0 when `ts` cannot be read
 *   *due_time — its minutes past local midnight; left alone when it cannot
 *   returns     TRUE when both were written.
 * ------------------------------------------------------------------------- */
gboolean task_recur_due_of(gint64 ts, gint64 *due, gint *due_time);

/* ---------------------------------------------------------------------------
 * task_recur_phrase() — the schedule in words: "Every Monday at 9:00 AM",
 * "Every 2 weeks on Thursday", "Every 3 hours".
 *
 * `next_ts` is an occurrence of the schedule, and is what names the
 * weekday — the weekday is a property of where the schedule LANDS, not of
 * the (interval, unit) pair, so it cannot be derived from `t` alone.  Pass
 * the same occurrence the summary is about.
 *
 * Returns a new string (g_free it); "" when `t` does not recur.  Plain
 * text, NOT markup.
 * ------------------------------------------------------------------------- */
gchar *task_recur_phrase(const Task *t, gint64 next_ts);

/* ---------------------------------------------------------------------------
 * task_recur_describe() — the editor's summary of `t`'s schedule: the
 * phrase above, a newline, then the iteration it is due at (the moment as
 * task_schedule_when spells it).  E.g.
 *
 *   Every Monday at 9:00 AM
 *   Due 9/7/26 at 9:00 AM
 *
 * The second line reads "First due …" for a task that has no due date
 * yet, naming the occurrence the schedule will give it (task_recur_seed):
 * the sentence cannot promise a date the save would not produce, since
 * both come from the same function.  `now_ts` is passed in rather than
 * read here so the caller can describe a schedule it has not saved yet.
 *
 * A task that does NOT recur reads "Does not repeat." rather than coming
 * back empty — the honest answer to the question this function is asked,
 * and a blank string answers nothing.  "" only for a NULL task, or a
 * schedule that yields no occurrence at all.
 *
 * Returns a new string (g_free it).  Plain text, NOT markup — the caller
 * escapes if it needs to.
 * ------------------------------------------------------------------------- */
gchar *task_recur_describe(const Task *t, gint64 now_ts);

/* ---------------------------------------------------------------------------
 * task_recur_complete() — complete the iteration `t` is due at, as of
 * `completed_at` (unix seconds; the moment of the gesture, or the stamp an
 * outside writer left when the reconcile is catching up on it).
 *
 * One write, task_db_task_recur_complete: the completion logged (for the
 * due moment `t` carries, 0 when it has none), completed_at stamped, the
 * status set to In Progress, and the due date moved to
 * task_recur_next_after(t, now) — or left where it is when the calendar
 * cannot advance.  `t` is the row as the caller loaded it and is not
 * modified; read it again for the result.
 *
 * Returns TRUE when written; FALSE (logged) when the write failed, or when
 * `t` does not recur — completing an iteration of a task that has none is
 * a caller's mistake, not a status change.
 * ------------------------------------------------------------------------- */
gboolean task_recur_complete(TaskDatabase *db, const Task *t, gint64 completed_at);

/* ---------------------------------------------------------------------------
 * task_recur_reconcile() — complete the iteration of every live recurring
 * task that another writer (Notes striking its line, a script) left at
 * Done, each as of the completed_at that writer stamped (now, when it
 * stamped none).
 *
 * Main thread.  Returns how many tasks were completed, and fires
 * task_app_notify_tasks() plus a status message when that is nonzero (a
 * completion moves a due date and a status, so the task pane and every
 * open editor need to see it).  Zero is silent: this runs on every full
 * refresh and has nothing to say most times.
 * ------------------------------------------------------------------------- */
gint task_recur_reconcile(struct TaskApp *app);

/* ---------------------------------------------------------------------------
 * task_recur_init() — register the reconcile: with the shared scheduler
 * (task_worker.h), so it runs once whenever the database is armed (launch,
 * and a database switch), and as the FIRST listener of the app's full
 * refresh, so an outside change is reconciled before any pane reads it.
 * Call once at startup, before the first window or thread exists, like the
 * other registrants in start_config.
 * ------------------------------------------------------------------------- */
void task_recur_init(struct TaskApp *app);

#endif /* TASK_RECUR_H */
