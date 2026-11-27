/*
 * task_edit — what the task editor's fields MEAN: reading typed dates,
 * times and counts without ever losing a stored value to half-typed text,
 * and turning the editor's schedule controls into the recurrence fields of
 * a Task.
 *
 * The editor saves while the user is still typing (a debounce, not a
 * commit), so every reader here takes the value currently stored and keeps
 * it when the text is partial or invalid: "2026-1" on its way to
 * "2026-10-04" must not clear a due date.  Only an EMPTY date field means
 * "no date".
 *
 * This is the logic of the GTK build's editor_window.c, lifted out of the
 * window so it can be tested; the window itself only moves strings between
 * its controls and these functions.
 *
 * Plain C.  MAIN THREAD ONLY: dates go through task_dates.h, whose
 * timezone cache is main-thread state.
 */

#ifndef TASK_EDIT_H
#define TASK_EDIT_H

#include <stdbool.h>
#include <stdint.h>

#include "db.h"

/* Bytes task_edit_time_format writes: "HH:MM" and its terminator. */
#define TASK_EDIT_TIME_LEN 6

/* The range of the editor's count: "Repeat every N ...". */
#define TASK_EDIT_EVERY_MIN 1
#define TASK_EDIT_EVERY_MAX 999

/* The Scheduling section's time of day while the task is not scheduled
 * (minutes past midnight, 09:00), and the longest session it accepts. */
#define TASK_EDIT_SCHEDULE_TIME_DEFAULT (9 * 60)
#define TASK_EDIT_DURATION_MAX          (24 * 60)

/*
 * task_edit_form_t — the editor's date and schedule controls as they stand,
 * unparsed.  The strings are borrowed for the length of one call.
 */
typedef struct {
    const char *due_text;           /* the Due date field                 */
    const char *due_time_text;      /* the Due time field, "HH:MM"        */
    bool        repeat;             /* the "Repeat this task" switch      */
    int         every;              /* TASK_EDIT_EVERY_MIN..MAX           */
    int         unit;               /* a TaskRecurUnit; out of range
                                     * reads as days                      */
    const char *recur_start_text;   /* the Starting date field            */
    const char *recur_time_text;    /* the Starting time field, "HH:MM"   */
    const char *sched_date_text;    /* the Scheduling date; empty = not
                                     * scheduled                          */
    const char *sched_time_text;    /* its time, "HH:MM"                  */
    const char *sched_duration_text;/* its length, "1.5 hr" / "45 min"    */
} task_edit_form_t;

/*
 * task_edit_date_parse — a date field's text as a local-midnight timestamp.
 * Accepts what task_due_parse accepts: "YYYY-MM-DD", "M/D/YY", "M/D/YYYY".
 *
 * Inputs:
 *   text    — the field's text; NULL reads as empty
 *   current — the value now stored
 *
 * Output:
 *   0 when the text is empty or only spaces (the date is cleared); the
 *   parsed date when it is one; otherwise `current`, so partial or invalid
 *   text changes nothing.
 */
int64_t task_edit_date_parse(const char *text, int64_t current);

/*
 * task_edit_time_parse — a 24-hour "H:MM" / "HH:MM" field as minutes past
 * midnight.  Digits, one colon, digits and nothing else but surrounding
 * spaces: no sign, no seconds, no AM/PM, and an hour must be given.
 *
 * Inputs:
 *   text    — the field's text; NULL reads as empty
 *   current — the value now stored
 *
 * Output:
 *   0..1439 when the text is a time of day; otherwise `current` (empty
 *   text included: a time has no "none").
 */
int task_edit_time_parse(const char *text, int current);

/*
 * task_edit_time_format — minutes past midnight as "HH:MM", the spelling
 * task_edit_time_parse reads back.
 *
 * Inputs:
 *   minutes  — the stored value
 *   fallback — used instead when `minutes` is outside 0..1439 (a
 *              hand-edited database); itself assumed to be in range
 *   out      — receives the text, TASK_EDIT_TIME_LEN bytes
 */
void task_edit_time_format(int minutes, int fallback, char out[TASK_EDIT_TIME_LEN]);

/*
 * task_edit_duration_parse — a session length as minutes.  A number (a
 * decimal point allowed) and an optional unit: none, "h", "hr", "hrs",
 * "hour" or "hours" read as hours; "m", "min", "mins", "minute" or
 * "minutes" as minutes.  "1.5", "1.5 hr" and "90 min" are all 90.
 *
 * Inputs:
 *   text    — the field's text; NULL reads as empty
 *   current — the value now stored, in minutes
 *
 * Output:
 *   1..TASK_EDIT_DURATION_MAX minutes (rounded) when the text is a length;
 *   otherwise `current`, so partial or invalid text changes nothing.
 */
int task_edit_duration_parse(const char *text, int current);

/*
 * task_edit_count_parse — a whole-number field ("every N").
 *
 * Inputs:
 *   text    — the field's text; NULL reads as empty
 *   lo, hi  — the inclusive range allowed
 *   current — the value now in effect
 *
 * Output:
 *   the number when the text is digits only (spaces around them allowed)
 *   and within the range; otherwise `current`.
 */
int task_edit_count_parse(const char *text, int lo, int hi, int current);

/*
 * task_edit_apply — write the form's due date, due time, planner session and
 * recurrence schedule into a task about to be saved.  Each field falls back to the value the task
 * already holds when its text is partial or invalid, with ONE exception
 * carried from the GTK build: a schedule time that cannot be read becomes
 * SHARED_DB_TASK_RECUR_TIME_DEFAULT, not the stored time.
 *
 * The Scheduling section goes the same way: an empty date unschedules the
 * task (scheduled_start 0), a date schedules it at the time given (09:00
 * when the task had none), and a time or length that cannot be read keeps
 * the stored one.
 *
 * The status is held to the recurrence rule (recur.h): a task that
 * repeats is never Done, so a Done status on a task the form makes
 * recurring becomes In Progress — the same reading the checkbox gives an
 * untick, work resumed.  The editor's pop-up offers Complete Iteration in
 * Done's place for such a task, which is an action, not a status.
 *
 * Inputs:
 *   form — the controls as they stand
 *   t    — the task as stored, its status already set from the pop-up; its
 *          due, due_time, scheduled_start, scheduled_duration and recur_*
 *          fields are overwritten, and its status corrected as above
 */
void task_edit_apply(const task_edit_form_t *form, Task *t);

/*
 * task_edit_schedule — the schedule the form describes as a bare Task, for
 * the recurrence helpers of recur.h (task_recur_describe, task_recur_seed).
 * Unlike task_edit_apply there is no stored task behind it: a date that
 * cannot be read is "none", and a time that cannot be read is the default.
 *
 * Inputs:
 *   form — the controls as they stand
 *
 * Output:
 *   a Task with only due, due_time, the recur_* fields and nothing else
 *   set (its strings are NULL: do not task_free it).
 */
Task task_edit_schedule(const task_edit_form_t *form);

/*
 * task_edit_reseed — the schedule was edited: the first occurrence at or
 * after `now`, which is what the editor puts in the due date and time
 * (task_recur_seed; the same function completing an iteration falls back
 * to for a task without a due date, so the two can never seed
 * differently).
 *
 * Inputs:
 *   form — the controls as they stand
 *   now  — the present moment, unix seconds
 *
 * Output:
 *   the occurrence, or 0 when repeat is off.
 */
int64_t task_edit_reseed(const task_edit_form_t *form, int64_t now);


#endif /* TASK_EDIT_H */
