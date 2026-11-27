/*
 * edit_test.c — what the editor's fields mean (src/task_edit.h): typed
 * dates, times and counts read without losing a stored value to half-typed
 * text, and the schedule controls turned into a task's recurrence.
 *
 * Dates are compared against task_due_from_ymd, so the tests hold in any
 * timezone.
 */

#include "check.h"
#include "recur.h"
#include "task_dates.h"
#include "task_edit.h"

#include <string.h>

/* A stored value no test text parses to, to show "kept what was stored". */
#define STORED_DATE ((int64_t)86400 * 365 * 40)
#define STORED_TIME 615             /* 10:15 */

/*
 * iso_is — whether a timestamp is the given calendar day.
 *
 * Inputs:
 *   ts   — the timestamp
 *   want — "YYYY-MM-DD"
 *
 * Output:
 *   non-zero when task_due_format_iso spells it that way.
 */
static int
iso_is(int64_t ts, const char *want)
{
    gchar *iso = task_due_format_iso(ts);
    int    ok  = strcmp(iso, want) == 0;

    g_free(iso);
    return ok;
}

/*
 * time_text_is — whether minutes format as the given "HH:MM".
 *
 * Inputs:
 *   minutes  — the stored value
 *   fallback — used when it is out of range
 *   want     — the expected text
 *
 * Output:
 *   non-zero when task_edit_time_format writes it.
 */
static int
time_text_is(int minutes, int fallback, const char *want)
{
    char text[TASK_EDIT_TIME_LEN];

    task_edit_time_format(minutes, fallback, text);
    return strcmp(text, want) == 0;
}

/*
 * test_dates — the date field: empty clears, a date parses, anything else
 * keeps the stored value.
 */
static void
test_dates(void)
{
    int64_t oct4 = task_due_from_ymd(2026, 10, 4);

    check(oct4 != 0 && iso_is(oct4, "2026-10-04"), "date: the fixture day is a real local midnight");

    check(task_edit_date_parse("", STORED_DATE) == 0, "date: empty text clears the date");
    check(task_edit_date_parse("   ", STORED_DATE) == 0, "date: only spaces clears it too");
    check(task_edit_date_parse(" \t ", STORED_DATE) == 0, "date: ... and tabs");
    check(task_edit_date_parse(NULL, STORED_DATE) == 0, "date: NULL reads as empty");

    check(task_edit_date_parse("2026-10-04", STORED_DATE) == oct4, "date: YYYY-MM-DD");
    check(task_edit_date_parse("  2026-10-04  ", STORED_DATE) == oct4, "date: spaces around it");
    check(task_edit_date_parse("2026-10-4", STORED_DATE) == oct4, "date: no leading zero needed");
    check(task_edit_date_parse("10/4/26", STORED_DATE) == oct4, "date: M/D/YY");
    check(task_edit_date_parse("10/4/2026", STORED_DATE) == oct4, "date: M/D/YYYY");
    check(task_edit_date_parse("10/04/2026", STORED_DATE) == oct4, "date: MM/DD/YYYY");
    check(task_edit_date_parse("2026-10-04", 0) == oct4, "date: a first date, nothing stored");

    /* Every prefix a user passes through while typing a date. */
    check(task_edit_date_parse("2", STORED_DATE) == STORED_DATE, "date: partial '2' keeps the stored date");
    check(task_edit_date_parse("2026", STORED_DATE) == STORED_DATE, "date: partial year keeps it");
    check(task_edit_date_parse("2026-", STORED_DATE) == STORED_DATE, "date: partial 'YYYY-' keeps it");
    check(task_edit_date_parse("2026-10", STORED_DATE) == STORED_DATE, "date: partial 'YYYY-MM' keeps it");
    check(task_edit_date_parse("2026-10-", STORED_DATE) == STORED_DATE, "date: partial 'YYYY-MM-' keeps it");
    check(task_edit_date_parse("10/4", STORED_DATE) == STORED_DATE, "date: partial 'M/D' keeps it");
    check(task_edit_date_parse("10/4/", STORED_DATE) == STORED_DATE, "date: partial 'M/D/' keeps it");
    check(iso_is(task_edit_date_parse("2026-10-1", STORED_DATE), "2026-10-01"),
          "date: a complete shorter date on the way to a longer one is read as written");

    check(task_edit_date_parse("tomorrow", STORED_DATE) == STORED_DATE, "date: words keep the stored date");
    check(task_edit_date_parse("2026-13-01", STORED_DATE) == STORED_DATE, "date: month 13 keeps it");
    check(task_edit_date_parse("2026-00-10", STORED_DATE) == STORED_DATE, "date: month 0 keeps it");
    check(task_edit_date_parse("2026-10-00", STORED_DATE) == STORED_DATE, "date: day 0 keeps it");
    check(task_edit_date_parse("2026-10-32", STORED_DATE) == STORED_DATE, "date: day 32 keeps it");
    check(task_edit_date_parse("2026-02-30", STORED_DATE) == STORED_DATE, "date: February 30 keeps it");
    check(task_edit_date_parse("2025-02-29", STORED_DATE) == STORED_DATE,
          "date: February 29 in a common year keeps it");
    check(iso_is(task_edit_date_parse("2028-02-29", STORED_DATE), "2028-02-29"),
          "date: February 29 in a leap year is a date");
    check(task_edit_date_parse("1969-12-31", STORED_DATE) == STORED_DATE, "date: before 1970 keeps it");
    check(task_edit_date_parse("13/1/26", STORED_DATE) == STORED_DATE, "date: M/D with month 13 keeps it");
    check(task_edit_date_parse("abc", 0) == 0, "date: invalid text with nothing stored stays no date");

    /* What the fields show is what they read back. */
    const char *days[] = { "2026-01-01", "2026-03-08", "2026-11-01", "2026-12-31", "2030-06-15" };
    for (size_t i = 0; i < sizeof days / sizeof days[0]; i++) {
        check(iso_is(task_edit_date_parse(days[i], 0), days[i]), "date: ISO text round-trips");
    }
}

/*
 * test_times — the time field: H:MM in 24 hours, or the stored value.
 */
static void
test_times(void)
{
    check(task_edit_time_parse("08:00", STORED_TIME) == 480, "time: 08:00");
    check(task_edit_time_parse("8:00", STORED_TIME) == 480, "time: one hour digit");
    check(task_edit_time_parse("00:00", STORED_TIME) == 0, "time: midnight");
    check(task_edit_time_parse("23:59", STORED_TIME) == 1439, "time: the last minute");
    check(task_edit_time_parse("14:30", STORED_TIME) == 870, "time: an afternoon time");
    check(task_edit_time_parse("9:5", STORED_TIME) == 545, "time: one minute digit");
    check(task_edit_time_parse(" 9:30 ", STORED_TIME) == 570, "time: spaces around it");
    check(task_edit_time_parse("009:030", STORED_TIME) == 570, "time: leading zeros");

    check(task_edit_time_parse("", STORED_TIME) == STORED_TIME, "time: empty keeps the stored time");
    check(task_edit_time_parse(NULL, STORED_TIME) == STORED_TIME, "time: NULL keeps it");
    check(task_edit_time_parse("9", STORED_TIME) == STORED_TIME, "time: partial '9' keeps it");
    check(task_edit_time_parse("09", STORED_TIME) == STORED_TIME, "time: partial '09' keeps it");
    check(task_edit_time_parse("9:", STORED_TIME) == STORED_TIME, "time: partial '9:' keeps it");
    check(task_edit_time_parse(":30", STORED_TIME) == STORED_TIME, "time: no hour keeps it");
    check(task_edit_time_parse(":", STORED_TIME) == STORED_TIME, "time: a bare colon keeps it");

    check(task_edit_time_parse("24:00", STORED_TIME) == STORED_TIME, "time: hour 24 keeps it");
    check(task_edit_time_parse("12:60", STORED_TIME) == STORED_TIME, "time: minute 60 keeps it");
    check(task_edit_time_parse("-1:00", STORED_TIME) == STORED_TIME, "time: a negative hour keeps it");
    check(task_edit_time_parse("+9:30", STORED_TIME) == STORED_TIME, "time: a sign keeps it");
    check(task_edit_time_parse("9:-5", STORED_TIME) == STORED_TIME, "time: a signed minute keeps it");
    check(task_edit_time_parse("9:30pm", STORED_TIME) == STORED_TIME, "time: AM/PM keeps it");
    check(task_edit_time_parse("9:30:00", STORED_TIME) == STORED_TIME, "time: seconds keep it");
    check(task_edit_time_parse("9 :30", STORED_TIME) == STORED_TIME, "time: a space inside keeps it");
    check(task_edit_time_parse("9.30", STORED_TIME) == STORED_TIME, "time: a dot keeps it");
    check(task_edit_time_parse("ab:cd", STORED_TIME) == STORED_TIME, "time: letters keep it");
    check(task_edit_time_parse("99999999999999999999:00", STORED_TIME) == STORED_TIME,
          "time: an absurd hour keeps it (and does not overflow)");
    check(task_edit_time_parse("9:99999999999999999999", STORED_TIME) == STORED_TIME,
          "time: an absurd minute keeps it");

    check(time_text_is(0, 480, "00:00"), "time format: midnight");
    check(time_text_is(545, 480, "09:05"), "time format: zero padded");
    check(time_text_is(1439, 480, "23:59"), "time format: the last minute");
    check(time_text_is(-1, 480, "08:00"), "time format: a negative value shows the fallback");
    check(time_text_is(1440, 480, "08:00"), "time format: past the day shows the fallback");

    char text[TASK_EDIT_TIME_LEN];
    int  round_trips = 1;
    for (int m = 0; m < 1440; m++) {
        task_edit_time_format(m, 0, text);
        if (task_edit_time_parse(text, -1) != m) round_trips = 0;
    }
    check(round_trips, "time: every minute of the day formats and reads back");
}

/*
 * test_counts — the whole-number fields.
 */
static void
test_counts(void)
{
    check(task_edit_count_parse("1", 1, 999, 5) == 1, "count: the low bound");
    check(task_edit_count_parse("999", 1, 999, 5) == 999, "count: the high bound");
    check(task_edit_count_parse(" 42 ", 1, 999, 5) == 42, "count: spaces around it");
    check(task_edit_count_parse("007", 1, 999, 5) == 7, "count: leading zeros");
    check(task_edit_count_parse("0", 0, 999, 5) == 0, "count: zero where zero is allowed");

    check(task_edit_count_parse("0", 1, 999, 5) == 5, "count: below the range keeps the current value");
    check(task_edit_count_parse("1000", 1, 999, 5) == 5, "count: above the range keeps it");
    check(task_edit_count_parse("", 1, 999, 5) == 5, "count: empty keeps it");
    check(task_edit_count_parse(NULL, 1, 999, 5) == 5, "count: NULL keeps it");
    check(task_edit_count_parse("12a", 1, 999, 5) == 5, "count: trailing letters keep it");
    check(task_edit_count_parse("-3", 0, 999, 5) == 5, "count: a sign keeps it");
    check(task_edit_count_parse("1.5", 1, 999, 5) == 5, "count: a fraction keeps it");
    check(task_edit_count_parse("1 2", 1, 999, 5) == 5, "count: a space inside keeps it");
    check(task_edit_count_parse("99999999999999999999", 1, 999, 5) == 5,
          "count: an absurd number keeps it (and does not overflow)");
}

/*
 * test_apply — the form into a task to be saved.
 */
static void
test_apply(void)
{
    int64_t oct4 = task_due_from_ymd(2026, 10, 4);
    int64_t nov2 = task_due_from_ymd(2026, 11, 2);
    Task    t    = { 0 };
    task_edit_form_t form = {
        .due_text = "2026-10-04", .due_time_text = "14:30",
        .repeat = true, .every = 2, .unit = TASK_RECUR_WEEK,
        .recur_start_text = "2026-11-02", .recur_time_text = "09:00",
    };

    t.status = TASK_STATUS_DONE;
    task_edit_apply(&form, &t);
    check(t.due == oct4 && t.due_time == 870, "apply: the due date and time");
    check(t.recur_interval == 2 && t.recur_unit == TASK_RECUR_WEEK, "apply: every 2 weeks");
    check(t.recur_start == nov2 && t.recur_time == 540, "apply: starting Nov 2 at 09:00");
    check(t.status == TASK_STATUS_IN_PROGRESS,
          "apply: a Done task made repeating is In Progress — a repeat is never Done");
    t.status = TASK_STATUS_NEW;
    task_edit_apply(&form, &t);
    check(t.status == TASK_STATUS_NEW, "apply: a New repeating task stays New");

    /* Half-typed text everywhere: the stored values stand. */
    form.due_text         = "2026-1";
    form.due_time_text    = "14:";
    form.recur_start_text = "11/";
    task_edit_apply(&form, &t);
    check(t.due == oct4 && t.due_time == 870, "apply: partial due text keeps the stored due");
    check(t.recur_start == nov2, "apply: partial start text keeps the stored start");

    /* The one exception: an unreadable schedule time is the default. */
    form.recur_time_text = "9:";
    task_edit_apply(&form, &t);
    check(t.recur_time == SHARED_DB_TASK_RECUR_TIME_DEFAULT,
          "apply: an unreadable schedule time becomes the default time");

    /* Empty date fields clear; an empty time does not. */
    form.due_text         = "";
    form.due_time_text    = "";
    form.recur_start_text = "  ";
    task_edit_apply(&form, &t);
    check(t.due == 0, "apply: an empty due field clears the date");
    check(t.due_time == 870, "apply: an empty due time keeps the stored time");
    check(t.recur_start == 0, "apply: an empty start field clears the anchor");

    /* Repeat off: interval 0 whatever the count says; the rest is kept so
     * that switching back on finds it, and Done is allowed again. */
    form.repeat = false;
    t.status    = TASK_STATUS_DONE;
    task_edit_apply(&form, &t);
    check(t.recur_interval == 0, "apply: repeat off stores interval 0");
    check(t.recur_unit == TASK_RECUR_WEEK, "apply: ... and keeps the unit");
    check(t.status == TASK_STATUS_DONE, "apply: a task that no longer repeats may be Done");

    form.repeat = true;
    form.unit   = TASK_RECUR_N_UNITS;
    task_edit_apply(&form, &t);
    check(t.recur_unit == TASK_RECUR_DAY, "apply: an out-of-range unit reads as days");
}

/*
 * test_session — the Scheduling section: the length typed and shown, a
 * session as the form describes it, and how it reads in a list.
 */
static void
test_session(void)
{
    check(task_edit_duration_parse("1.5", 60) == 90, "length: a bare number is hours");
    check(task_edit_duration_parse("1.5 hr", 60) == 90, "length: hr");
    check(task_edit_duration_parse("2H", 60) == 120, "length: unit case does not matter");
    check(task_edit_duration_parse("45 min", 60) == 45, "length: minutes");
    check(task_edit_duration_parse(" 90m ", 60) == 90, "length: m, spaces around it");
    check(task_edit_duration_parse(".5", 60) == 30, "length: a leading point");
    check(task_edit_duration_parse("24", 60) == TASK_EDIT_DURATION_MAX, "length: the longest session");
    check(task_edit_duration_parse("25", 60) == 60, "length: beyond a day keeps the current value");
    check(task_edit_duration_parse("0", 60) == 60, "length: zero keeps it");
    check(task_edit_duration_parse("", 60) == 60, "length: empty keeps it");
    check(task_edit_duration_parse(NULL, 60) == 60, "length: NULL keeps it");
    check(task_edit_duration_parse("-1", 60) == 60, "length: a sign keeps it");
    check(task_edit_duration_parse("1.", 45) == 60, "length: a half-typed 1. reads as 1 hour");
    check(task_edit_duration_parse("2 days", 60) == 60, "length: an unknown unit keeps it");

    const struct { int minutes; const char *text; const char *shows; const char *reads; } shown[] = {
        { 30, "30 min", "length: 30 min is shown as 30 min", "length: 30 min reads back" },
        { 59, "59 min", "length: 59 min is shown as 59 min", "length: 59 min reads back" },
        { 60, "1 hr", "length: 60 min is shown as 1 hr", "length: 1 hr reads back" },
        { 75, "1.25 hr", "length: 75 min is shown as 1.25 hr", "length: 1.25 hr reads back" },
        { 90, "1.5 hr", "length: 90 min is shown as 1.5 hr", "length: 1.5 hr reads back" },
        { 120, "2 hr", "length: 120 min is shown as 2 hr", "length: 2 hr reads back" },
        { 1440, "24 hr", "length: 1440 min is shown as 24 hr", "length: 24 hr reads back" },
    };
    for (size_t i = 0; i < sizeof shown / sizeof shown[0]; i++) {
        gchar *text = task_duration_format(shown[i].minutes);
        check(strcmp(text, shown[i].text) == 0, shown[i].shows);
        check(task_edit_duration_parse(text, 1) == shown[i].minutes, shown[i].reads);
        g_free(text);
    }

    int64_t oct23 = task_due_from_ymd(2026, 10, 23);
    int64_t nine  = task_day_at_minute(oct23, 9 * 60 + 30);
    gchar  *when  = task_schedule_format(nine, 90);
    check(strcmp(when, "1.5 hr @ 9:30AM, 10/23/26") == 0, "schedule text: length, then the start as time, date");
    g_free(when);
    when = task_schedule_format(task_day_at_minute(oct23, 0), 45);
    check(strcmp(when, "45 min @ 12:00AM, 10/23/26") == 0, "schedule text: midnight is 12 AM");
    g_free(when);
    when = task_schedule_format(task_day_at_minute(oct23, 12 * 60 + 5), 60);
    check(strcmp(when, "1 hr @ 12:05PM, 10/23/26") == 0, "schedule text: noon is 12 PM");
    g_free(when);
    when = task_schedule_format(0, 60);
    check(strcmp(when, "") == 0, "schedule text: not scheduled is empty");
    g_free(when);
    when = task_schedule_when(task_day_at_minute(oct23, 17 * 60));
    check(strcmp(when, "10/23/26 at 5:00 PM") == 0, "schedule when: date at time, with a space before PM");
    g_free(when);
    when = task_schedule_when(0);
    check(strcmp(when, "") == 0, "schedule when: not scheduled is empty");
    g_free(when);
    check(task_minutes_of_day(nine) == 570, "minutes of day: 9:30 is 570");

    /* The form into a session. */
    Task             t    = { .scheduled_duration = 60 };
    task_edit_form_t form = {
        .due_text = "", .due_time_text = "", .recur_start_text = "", .recur_time_text = "",
        .sched_date_text = "2026-10-23", .sched_time_text = "09:30",
        .sched_duration_text = "1.5 hr",
    };

    task_edit_apply(&form, &t);
    check(t.scheduled_start == nine && t.scheduled_duration == 90,
          "session: a date, a time and a length schedule the task");

    form.sched_time_text = "9:";
    form.sched_duration_text = "1.";
    form.sched_date_text = "2026-1";
    task_edit_apply(&form, &t);
    check(t.scheduled_start == nine && t.scheduled_duration == 60,
          "session: partial date and time keep the stored ones; 1. is an hour");

    form.sched_time_text = "16:45";
    form.sched_date_text = "2026-10-24";
    task_edit_apply(&form, &t);
    check(t.scheduled_start == task_day_at_minute(task_due_from_ymd(2026, 10, 24), 16 * 60 + 45),
          "session: moved to another day and time");

    form.sched_date_text = "";
    task_edit_apply(&form, &t);
    check(t.scheduled_start == 0, "session: an empty date unschedules the task");
    check(t.scheduled_duration == 60, "session: ... and keeps the length");

    form.sched_date_text = "2026-10-25";
    form.sched_time_text = "";
    task_edit_apply(&form, &t);
    check(t.scheduled_start == task_day_at_minute(task_due_from_ymd(2026, 10, 25),
                                                  TASK_EDIT_SCHEDULE_TIME_DEFAULT),
          "session: a date alone schedules at the default time");
}

/*
 * test_schedule — the bare schedule and its next occurrence, against fixed
 * moments so the answers do not depend on today.
 */
static void
test_schedule(void)
{
    int64_t jan1  = task_due_from_ymd(2026, 1, 1);
    int64_t jan5  = task_due_from_ymd(2026, 1, 5);
    int64_t jan10 = task_due_from_ymd(2026, 1, 10);
    int64_t jan11 = task_due_from_ymd(2026, 1, 11);
    int64_t noon  = 12 * 3600;
    task_edit_form_t form = {
        .due_text = "bogus", .due_time_text = "08:00",
        .repeat = true, .every = 1, .unit = TASK_RECUR_DAY,
        .recur_start_text = "2026-01-01", .recur_time_text = "09:00",
    };

    Task t = task_edit_schedule(&form);
    check(t.due == 0, "schedule: an unreadable due date is no date");
    check(t.due_time == 8 * 60, "schedule: the due time as typed");
    check(t.recur_interval == 1 && t.recur_unit == TASK_RECUR_DAY && t.recur_start == jan1 &&
          t.recur_time == 540, "schedule: the controls as recur fields");
    check(t.title == NULL && t.notes == NULL && t.id == 0, "schedule: nothing else is set");

    /* A past start steps forward to the first occurrence after now. */
    check(task_edit_reseed(&form, jan10 + noon) == jan11 + 9 * 3600,
          "reseed: daily from a past start lands on tomorrow's time");
    check(task_edit_reseed(&form, jan10 + 3600) == jan10 + 9 * 3600,
          "reseed: ... or today's, when that is still ahead");

    /* A start still ahead IS the first occurrence. */
    form.recur_start_text = "2026-01-05";
    form.unit             = TASK_RECUR_WEEK;
    check(task_edit_reseed(&form, jan1 + noon) == jan5 + 9 * 3600,
          "reseed: a future start is the first occurrence");

    /* No start: the due date is the anchor. */
    form.recur_start_text = "";
    form.due_text         = "2026-01-05";
    check(task_edit_reseed(&form, jan1 + noon) == jan5 + 9 * 3600,
          "reseed: with no start the due date anchors the schedule");

    /* Neither: today at the schedule's time, or the next one. */
    form.due_text = "";
    form.unit     = TASK_RECUR_DAY;
    check(task_edit_reseed(&form, jan10 + noon) == jan11 + 9 * 3600,
          "reseed: with no anchor at all it starts from now");

    /* Hours with no start simply step from now. */
    form.unit  = TASK_RECUR_HOUR;
    form.every = 3;
    check(task_edit_reseed(&form, jan10 + noon) == jan10 + noon + 3 * 3600,
          "reseed: every 3 hours with no start is 3 hours from now");

    /* Hours WITH a start lock to its time of day: 9, 12, 15, ... */
    form.recur_start_text = "2026-01-01";
    check(task_edit_reseed(&form, jan10 + noon + 60) == jan10 + 15 * 3600,
          "reseed: every 3 hours from 09:00 keeps to 9, 12, 3");

    /* A half-typed schedule time reads as the 08:00 default. */
    form.unit            = TASK_RECUR_DAY;
    form.every           = 1;
    form.recur_time_text = "1";
    check(task_edit_reseed(&form, jan10 + noon) == jan11 + 8 * 3600,
          "reseed: an unreadable time anchors on the default 08:00");

    form.repeat = false;
    check(task_edit_reseed(&form, jan10 + noon) == 0, "reseed: repeat off has no next occurrence");

    /* The summary the editor shows is built from the same schedule: with
     * no due date it names the occurrence the schedule will give the task;
     * with one, that due moment. */
    form.repeat          = true;
    form.recur_time_text = "09:00";
    t = task_edit_schedule(&form);
    gchar *summary = task_recur_describe(&t, jan10 + noon);
    check(strstr(summary, "09:00") != NULL && strstr(summary, "First due 1/11/26") != NULL,
          "schedule: the summary names the time and the first occurrence");
    g_free(summary);
    form.due_text      = "2026-01-20";
    form.due_time_text = "09:00";
    t = task_edit_schedule(&form);
    summary = task_recur_describe(&t, jan10 + noon);
    check(strstr(summary, "Due 1/20/26 at 9:00 AM") != NULL,
          "schedule: with a due date the summary names it as the next iteration");
    g_free(summary);
    t.recur_interval = 0;
    summary = task_recur_describe(&t, jan10 + noon);
    check(strcmp(summary, "Does not repeat.") == 0, "schedule: no repeat says so");
    g_free(summary);
}

/*
 * main — run the editor-field tests.
 *
 * Output:
 *   0 when every check passed.
 */
int
main(void)
{
    test_dates();
    test_times();
    test_counts();
    test_apply();
    test_session();
    test_schedule();
    return check_result();
}
