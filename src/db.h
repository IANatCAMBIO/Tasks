/* ===========================================================================
 * db.h — SQLite storage for Tasks
 *
 * The database is the ONE file Notes and Tasks share.  Its schema, its
 * stamps (application_id + user_version), the refusal of every other
 * file (an old tasks.db included), WAL, the busy timeout and where the file
 * lives all belong to the shared module (shared_db.h); task_db_open is a
 * connection to it, and this module is Tasks' queries over Tasks' tables:
 *
 *   tasks        id, parent_id (NULL = top-level; ONE level of
 *                nesting only — a subtask can never be a parent),
 *                title, notes, due (unix local midnight; 0 = none),
 *                due_time (the time of day that date means, minutes past
 *                local midnight), status (TaskStatus), priority
 *                (sorts first in every view), position, updated_at,
 *                deleted, completed_at,
 *                recur_interval / recur_unit / recur_time / recur_start
 *                (the recurrence schedule; the due date is its next
 *                iteration),
 *                scheduled_start / scheduled_duration (the day planner)
 *   task_completion  id, task_id, completed_at, occurrence — one row per
 *                completed iteration of a recurring task (recur.h)
 *   attachments  id, task_id, path, added_at
 *   sync_state   key, value
 *   tags         id, name (UNIQUE, compared case-insensitively; never
 *                renamed), emoji, favorite_tasks — SHARED with Notes
 *                (its notes carry the same tags; favorite_notes is
 *                Notes' own flag)
 *   task_tags    task_id, tag_id — the tags a task carries.
 *
 * TAGS ARE THE ONLY ORGANISATION; there are no lists.  A task carries any
 * number of tags, none included (it is then listed under All Tasks
 * alone); a tag exists while a live task or a note carries it, which the
 * shared schema's triggers hold for every writer (shared_db.c, LATE_SQL),
 * and they tag a task Notes writes (or revives) "Action Items".  So Tasks shows the tags ITS tasks carry
 * (TASK_TAGS_CARRIED) and offers every tag where one is chosen
 * (TASK_TAGS_ALL): the vocabulary is the two apps' together.
 *
 * NOTHING belonging to a particular INTEGRATION is here.  An integration
 * keeps its per-row state in its own SIDE TABLE keyed by row id: the
 * calendar sync's cal_task table is described in cal_store.h.
 * A task a Notes action item IS has a note_task row naming it (the shared
 * schema); Tasks reads that link (task_db_task_note) and never purges
 * such a task.
 *
 * Deletion is a SOFT flag (`deleted` = tombstone): a tombstoned row is
 * hidden everywhere until it is purged.  What purges one is the
 * completed-task cleanup (cleanup.h, task_db_tasks_purge_done), the only
 * thing in either app that takes rows out of the file.  Every mutation of
 * a task's own fields stamps `updated_at` (unix seconds).
 * =========================================================================== */

#ifndef TASK_DB_H
#define TASK_DB_H

#include <glib.h>
#include <sqlite3.h>

#include "shared_db.h"

/* ---------------------------------------------------------------------------
 * TaskDatabase — one open connection.  A connection must not cross threads:
 * the sync worker opens its own on the same path (task_db_open_existing).  The
 * SQLite handle is shared_db_handle(db->shared), the path
 * shared_db_file(db->shared).
 * ------------------------------------------------------------------------- */
typedef struct {
    shared_db *shared;               /* the connection (owned)              */
    /* The change revisions (shared_db_poll) of the data this connection's
     * app last loaded or wrote: 'tasks' and 'notes'; -1 when unknown.
     * Kept by task_db_outside_change and by every commit of this
     * connection.                                                         */
    int64_t      tasks_rev;
    int64_t      notes_rev;
    /* TASK_DB_CHANGED_* bits of a change another connection committed
     * while this one was committing, still to be reported by
     * task_db_outside_change.                                             */
    guint        outside_pending;
} TaskDatabase;

/* ---------------------------------------------------------------------------
 * TaskStatus — a task's progress, and the ONLY completion state stored.
 * The values are the on-disk encoding of tasks.status, defined once for
 * both apps by the shared module (SHARED_DB_TASK_STATUS_*, shared_db.h);
 * New is 0 so a freshly INSERTed row needs no explicit value.
 *
 * DONE is exactly the old boolean `done`: it strikes the title through,
 * hides the row under the completed-visibility toggle, stamps
 * completed_at.  NEW and IN_PROGRESS are both "not done".  A RECURRING
 * task never holds DONE: asking for it completes one iteration instead
 * (task_db_task_set_status, recur.h).
 * ------------------------------------------------------------------------- */
typedef enum {
    TASK_STATUS_NEW         = SHARED_DB_TASK_STATUS_NEW,
    TASK_STATUS_IN_PROGRESS = SHARED_DB_TASK_STATUS_IN_PROGRESS,
    TASK_STATUS_DONE        = SHARED_DB_TASK_STATUS_DONE
} TaskStatus;

/* Number of values, for the editor's dropdown and bounds checks.           */
#define TASK_STATUS_N_VALUES 3

/* task_status_label() — the user-facing name ("New" / "In Progress" /
 * "Done").  Returns a static string; an out-of-range value reads "New"
 * so a hand-edited database can never blank a cell.                        */
const gchar *task_status_label(TaskStatus status);

/* ---------------------------------------------------------------------------
 * task_status_apply_done() — the SINGLE rule mapping a binary done flag
 * onto the tri-state status, shared by every source that only knows
 * "done or not": the task list's checkbox column and the context menu.
 *
 *   done = TRUE   → TASK_STATUS_DONE.
 *   done = FALSE  → TASK_STATUS_IN_PROGRESS when `cur` was DONE (unticking
 *                   an item means work resumed on it, not that it was
 *                   never started), otherwise `cur` UNCHANGED — so a New
 *                   task stays New, and a round trip through a
 *                   done-only system cannot silently promote it.
 * ------------------------------------------------------------------------- */
TaskStatus task_status_apply_done(TaskStatus cur, gboolean done);

/* ---------------------------------------------------------------------------
 * TaskRecurUnit — the unit of a task's repeat interval.  Like TaskStatus
 * these values ARE the on-disk encoding of tasks.recur_unit, so they must
 * not be renumbered; MINUTE is 0 so a row that has never been given a
 * recurrence needs no explicit value (it is inert either way, because
 * recur_interval = 0 is what means "does not recur").
 *
 * They are in ASCENDING duration order, which the editor's unit combo
 * relies on (its active index is the enum value) and which recur.c's
 * period arithmetic reads as a switch.
 * ------------------------------------------------------------------------- */
typedef enum {
    TASK_RECUR_MINUTE = 0,
    TASK_RECUR_HOUR   = 1,
    TASK_RECUR_DAY    = 2,
    TASK_RECUR_WEEK   = 3,
    TASK_RECUR_MONTH  = 4,
    TASK_RECUR_YEAR   = 5
} TaskRecurUnit;

/* Number of values, for the editor's combo and bounds checks.              */
#define TASK_RECUR_N_UNITS 6

/* The column defaults a task starts with — the time of day a recurrence
 * is anchored at, the time a due date means and a planner session's
 * length — are SHARED_DB_TASK_*_DEFAULT (shared_db.h), one definition for
 * both apps and the schema.  The recur time PHASE-LOCKS the minute and
 * hour units ("starting at 09:00, every 3 hours" means 9, 12, 3).         */

/* One task or subtask.  Strings are owned by the struct.
 *
 * There is nothing here belonging to a particular INTEGRATION.  A sync's
 * per-task state — a remote id, an etag, a deep link — lives in that
 * integration's own table keyed by task id, so a task
 * carries only what a task is.                                            */
typedef struct {
    gint64    id;
    gint64    parent_id;             /* 0 = top-level task                  */
    gchar    *title;
    gchar    *notes;
    gint64    due;                   /* unix local midnight; 0 = no date.
                                      * The DATE only — always midnight,
                                      * because Google's due is date-only
                                      * and every day-bucketing view
                                      * (the 3-Day Forecast) compares
                                      * against it                          */
    gint      due_time;              /* the time of day that date means,
                                      * minutes past local midnight,
                                      * default SHARED_DB_TASK_DUE_TIME_DEFAULT      */
    TaskStatus status;             /* New / In Progress / Done — DONE is
                                      * what every "is it complete?" test
                                      * asks for                            */
    gboolean  priority;              /* high priority — local-only (Google
                                      * has no priority); sorts to the top
                                      * of every view                       */
    gint      position;
    gint64    updated_at;
    gint64    created_at;            /* unix; when the task was created.
                                      * 0 = unknown (a task stored before
                                      * schema 202 with no known time)     */
    gboolean  deleted;
    gint64    completed_at;          /* unix; when the task was LAST
                                      * completed, or (a recurring task)
                                      * last completed an iteration.
                                      * 0 = never.  Nothing clears it, so
                                      * it outlives someone reopening the
                                      * task                               */

    /* The recurrence schedule.  See recur.h for the rule these four spell
     * out together with the due date, which is the next iteration.         */
    gint      recur_interval;        /* repeat every N units; 0 = never     */
    TaskRecurUnit recur_unit;        /* the unit of that N                  */
    gint      recur_time;            /* minutes past local midnight; the
                                      * time of day a dated occurrence
                                      * lands on; the minute and hour
                                      * units phase-lock their stride to
                                      * it when recur_start is set        */
    gint64    recur_start;           /* unix LOCAL MIDNIGHT of the day
                                      * the schedule is anchored on — the
                                      * "starting Monday" half of "every
                                      * Monday at 9:00 AM".  The time of
                                      * day is recur_time, never this.
                                      * 0 = unset, and the anchor falls
                                      * back to the due date and then to
                                      * today                            */

    /* Day planner schedule — LOCAL-ONLY (never synced).                     */
    gint64    scheduled_start;       /* unix seconds; 0 = not scheduled       */
    gint      scheduled_duration;    /* working session length in minutes      */
} Task;

/* One file attachment on a task.                                           */
typedef struct {
    gint64    id;
    gint64    task_id;
    gchar    *path;                  /* absolute file path (owned)          */
} TaskAttachment;

/* One completed iteration of a recurring task (recur.h).                   */
typedef struct {
    gint64    id;
    gint64    task_id;
    gint64    completed_at;          /* unix; when it was completed         */
    gint64    occurrence;            /* unix; the due moment it was for
                                      * (task_due_instant), 0 when the
                                      * task had no due date              */
} TaskCompletion;

void task_free(Task *t);

/* ---------------------------------------------------------------------------
 * task_db_open() — open a connection to the shared database at `path`,
 * CREATING a missing file complete, in one step (shared_db_open).  The
 * app itself never creates the database — camb.io Database Manager (camb.io_db_mgr.app)
 * does, and the app opens it with task_db_open_existing — so this is for
 * the tests and the seed tool, which make their sandbox databases with it.
 * Any file that is not a stamped shared database — an empty one, an old
 * tasks.db, a Notes notes.db — is refused untouched, as is one on a
 * network volume or in a cloud-synced folder.  Returns the handle, or NULL
 * with `err` set to the module's own words.
 *
 * A path inside the GTK app's live data directory (task_paths.h) is
 * REFUSED: this app never reads or writes there.
 * ------------------------------------------------------------------------- */
TaskDatabase *task_db_open(const gchar *path, GError **err);

/* ---------------------------------------------------------------------------
 * task_db_open_existing() — task_db_open for the app's every connection:
 * the main one at launch (shared_db_path() says where) and the workers'
 * own.  It never creates a file (shared_db_open_existing): a missing
 * database — never created by camb.io Database Manager, or moved aside during a
 * restore — is reported instead of being silently replaced by an empty
 * one.  Inputs and output as task_db_open.
 * ------------------------------------------------------------------------- */
TaskDatabase *task_db_open_existing(const gchar *path, GError **err);

/* task_db_close() — close the connection and free the handle.  NULL-safe.  */
void task_db_close(TaskDatabase *db);

/* What task_db_outside_change found: bits of its result.                   */
enum {
    TASK_DB_CHANGED_TASKS    = 1 << 0,  /* Tasks' data (SHARED_DB_REV_TASKS) */
    TASK_DB_CHANGED_NOTES    = 1 << 1,  /* Notes' data (SHARED_DB_REV_NOTES) */
    TASK_DB_CHANGED_SETTINGS = 1 << 2   /* neither: what no revision covers,
                                         * the shared settings (the calendar
                                         * settings Notes edits too)        */
};

/* ---------------------------------------------------------------------------
 * task_db_outside_change() — has ANOTHER connection (Notes, a script, this
 * app's own worker threads) changed Tasks' or Notes' data since the last
 * look?  One shared_db_poll: nothing to report unless another connection
 * committed (or a commit of this connection's saw one land, see
 * own_commit in db.c); then each change revision that differs from the one
 * remembered on `db` is reported and remembered.  A commit that moved
 * neither revision (it touched the shared settings) reports
 * TASK_DB_CHANGED_SETTINGS.  This connection's own commits
 * move the remembered revisions with them, so they never count.
 *
 * Inputs:
 *   db — the app's main connection
 *
 * Output:
 *   TASK_DB_CHANGED_* bits, 0 when nothing changed elsewhere.  A poll that
 *   fails answers TASK_DB_CHANGED_TASKS | TASK_DB_CHANGED_NOTES (refresh
 *   to be safe).
 * ------------------------------------------------------------------------- */
guint task_db_outside_change(TaskDatabase *db);

/* Every write below that returns gboolean returns TRUE when its change was
 * committed and FALSE when it was not (logged): above all when another
 * writer held the file past the busy timeout (SHARED_DB_BUSY_TIMEOUT_MS).
 * A caller acting for the user must not let such a failure pass silently:
 * the editor keeps its edit and retries, the list and board toggles say so
 * and show the database's true state.                                     */

/* --------------------------------- tasks --------------------------------- */

Task    *task_db_task_get(TaskDatabase *db, gint64 id);

/* Visible subtasks of one task, ordered by position.                       */
GPtrArray *task_db_subtasks(TaskDatabase *db, gint64 parent_id);

/* ALL visible subtasks, ordered by parent then position —
 * one query for the task pane instead of one per top-level row.  Their
 * `notes` come back EMPTY: the pane and the search read a subtask's title
 * and status only, and the notes are the bulk of a task's bytes.          */
GPtrArray *task_db_subtasks_all_visible(TaskDatabase *db);

/* Every visible top-level task (the "All Tasks" view), high priority
 * first, then by position.                                                 */
GPtrArray *task_db_tasks_all_visible(TaskDatabase *db);

/* Every visible task, of any level, carrying at least one FAVORITE tag
 * (the "All Favorites" view), ordered like task_db_tasks_all_visible.  Done
 * ones are included; the rows layer applies show_completed.               */
GPtrArray *task_db_tasks_favorite(TaskDatabase *db);

/* Visible tasks (any level) with lo <= due < hi, soonest first; open_only
 * leaves the Done ones out (the notification worker's question).           */
GPtrArray *task_db_tasks_due_between(TaskDatabase *db, gint64 lo, gint64 hi,
                                     gboolean open_only);

/* ---------------------------------------------------------------------------
 * task_db_task_create() — create a task with its tags, in one transaction
 * (the caller's when one is open).  A task may carry no tag: Tasks lists
 * it under All Tasks alone.
 *
 *   db        — the connection
 *   parent_id — 0 for a top-level task; else the parent, which must be a
 *               live top-level task (one nesting level — enforced here).
 *               A top-level task goes last in the one top-level order;
 *               a subtask last among its siblings, with every tag its
 *               parent carries
 *   title     — the title ('' allowed)
 *   tag       — the tag's name (task_db_task_tag_add: an existing tag in
 *               any case, else a new one), or NULL / blank for none (a
 *               subtask then carries its parent's tags alone)
 *
 * Returns the new id, or 0 when refused (a bad parent) or a write failed
 * (logged); nothing is written then.
 * ------------------------------------------------------------------------- */
gint64 task_db_task_create(TaskDatabase *db, gint64 parent_id, const gchar *title,
                           const gchar *tag);

/* ---------------------------------------------------------------------------
 * task_db_task_update() — write the EDITABLE fields in which `after`
 * differs from `before`, and no others: one UPDATE naming only those
 * columns.  `before` is the row as the caller loaded it (the editor keeps
 * it from the moment it showed the task); a field the caller did not
 * change is never written, so a change another app or connection made to
 * it in the meantime survives.  Nothing differing writes nothing.
 *
 * The editable fields: title, notes, due, due_time, status,
 * priority, the recurrence schedule (recur_interval, recur_unit,
 * recur_time, recur_start) and the day-planner
 * session (scheduled_start, scheduled_duration).  updated_at is stamped
 * only when a SYNCED field is among them (title, notes, due, due_time,
 * status), never for the local-only ones (priority, the
 * schedules).  completed_at is stamped when status ENTERS Done (the CASE
 * reads the stored row), and a parent moves from New to In Progress when
 * a subtask enters Done — in the same transaction (the caller's when one
 * is open), so both rows change or neither does.
 *
 * Returns 1 when a change was written, 0 when nothing differed (nothing
 * is written), -1 when the write failed (logged).
 * ------------------------------------------------------------------------- */
gint task_db_task_update(TaskDatabase *db, const Task *before, const Task *after);

/* task_dup() — a deep copy of a task (its strings copied too).  Free with
 * task_free.                                                               */
Task *task_dup(const Task *t);

/* Field setters used by the list-view toggles.  `status` is the
 * successor of a SYNCED field, so EVERY change to it stamps updated_at
 * and dirties the row — including New ↔ In Progress, which neither
 * Google nor Notes can represent.  `priority` is LOCAL-ONLY and never
 * stamps (see the .c banners).  set_status moves a New
 * parent to In Progress when a subtask enters Done, in the same
 * transaction (the caller's when one is open): one busy wait under a held
 * lock, and FALSE with nothing written when either write fails.  Each
 * returns TRUE when written.
 *
 * DONE ON A RECURRING TASK IS NOT A STATUS: set_status answers it by
 * completing the task's current iteration (task_recur_complete, recur.h)
 * — the completion logged, the due date moved on, the status In Progress
 * — so every gesture that means "done" in this app (the checkbox, the
 * menus, the board, the Reminders panel, a subtask's tick) does the right
 * thing without knowing whether the task recurs.  The row is read first
 * to find out; that read joins the same transaction.                      */
gboolean task_db_task_set_status(TaskDatabase *db, gint64 id, TaskStatus status);
gboolean task_db_task_set_priority(TaskDatabase *db, gint64 id, gboolean priority);

/* ---------------------------------------------------------------------------
 * Recurrence (see recur.h for the rule; these are only the SQL).  All
 * called from the main thread.
 *
 * task_db_task_recur_complete() — one iteration of task `id` is complete:
 * log it in task_completion (`completed_at`, and `occurrence`, the due
 * moment it was for — 0 when the task had none), stamp completed_at and
 * updated_at, set the status to In Progress (a recurring task is New only
 * until its first iteration), write the NEXT iteration's `due` and
 * `due_time`, and move a New parent to In Progress — all in ONE
 * transaction, the caller's when one is open.  updated_at IS stamped: due
 * and status are synced fields, and a move Notes cannot see never reaches
 * the note's line.  Returns TRUE when written.
 *
 * task_db_tasks_recurring_done() — every live recurring task whose status
 * is Done, in id order: what another writer (Notes, a script) left for
 * the reconcile to complete.  A few thousand rows scanned on a refresh
 * needs no index of its own.
 *
 * task_db_task_completions() — a task's completed iterations, newest
 * first.  TaskCompletion* elements; free with
 * task_ptr_array_free_completions.  Never NULL.
 * ------------------------------------------------------------------------- */
gboolean task_db_task_recur_complete(TaskDatabase *db, gint64 id, gint64 completed_at,
                                     gint64 occurrence, gint64 due, gint due_time);
GPtrArray *task_db_tasks_recurring_done(TaskDatabase *db);
GPtrArray *task_db_task_completions(TaskDatabase *db, gint64 task_id);

/* Set or clear a task's day-planner schedule.  Both fields are
 * LOCAL-ONLY and do NOT stamp updated_at.  Pass start_unix = 0 to
 * remove the schedule.                                                    */
gboolean task_db_task_set_scheduled(TaskDatabase *db, gint64 id,
                                gint64 start_unix, gint duration_min);

/* Tasks scheduled within a local day, [lo, hi) in unix seconds (the
 * bounds from task_day_bounds), ordered by scheduled_start.  Returns
 * Task* elements; free with task_ptr_array_free_tasks after use.
 * Never NULL.                                                             */
GPtrArray *task_db_tasks_scheduled_for_day(TaskDatabase *db, gint64 lo, gint64 hi);

/* Tombstone the task and its live subtasks, in one statement
 * (SHARED_DB_SQL_TOMBSTONE_WHERE: already-deleted subtasks keep their own
 * updated_at).                                                             */
gboolean task_db_task_delete(TaskDatabase *db, gint64 id);

/* Tombstone every completed top-level task carrying a tag, and their
 * subtasks, in ONE statement (SHARED_DB_SQL_TOMBSTONE_WHERE).  Returns how
 * many top-level tasks went.                                               */
guint task_db_tasks_delete_done(TaskDatabase *db, gint64 tag_id);

/* A transaction round several writes that belong together (a drop that
 * changes the status of five cards): one journalled write instead of
 * five.  begin returns FALSE when the transaction could not start (the
 * writes then run on their own; nothing is lost but the batching); end
 * COMMITs on ok and ROLLS BACK otherwise, and after a failed COMMIT, so
 * the connection is never left inside a transaction, and returns TRUE
 * only when the work was committed.                                      */
gboolean task_db_transaction_begin(TaskDatabase *db);
gboolean task_db_transaction_end(TaskDatabase *db, gboolean ok);

/* Swap the display position of subtask `id` with its neighbor in the
 * current sorted order (direction = -1 up, +1 down).  No-op at the
 * edges or for top-level tasks.  Position is LOCAL-ONLY for ordering —
 * updated_at is not stamped.                                               */
gboolean task_db_subtask_move(TaskDatabase *db, gint64 id, gint direction);

/* ------------------------------ attachments ------------------------------ */

GPtrArray *task_db_attachments(TaskDatabase *db, gint64 task_id);
gint64     task_db_attachment_add(TaskDatabase *db, gint64 task_id,
                                  const gchar *path);
gboolean   task_db_attachment_remove(TaskDatabase *db, gint64 id);

/* task_id → attachment count for every task, as one query.  Keys/values
 * are packed into the pointers (GINT_TO_POINTER); free with
 * g_hash_table_destroy.                                                    */
GHashTable *task_db_attachment_counts(TaskDatabase *db);

/* --------------------------------- tags ---------------------------------- */

/* One tag.  Strings are owned by the struct.                               */
typedef struct {
    gint64    id;
    gchar    *name;                  /* never renamed                       */
    gchar    *emoji;                 /* display prefix, "" for none         */
    gboolean  favorite;              /* favorite_tasks: in Tasks' Favorites
                                      * bar and view                       */
} TaskTag;

/* Which tags task_db_tags lists.                                           */
typedef enum {
    TASK_TAGS_CARRIED,               /* those a live task carries: what
                                      * Tasks shows (sidebar, Favorites)   */
    TASK_TAGS_ALL                    /* every tag, Notes' too: what Tasks
                                      * offers wherever a tag is chosen
                                      * (completion, Add Tag, Settings)    */
} TaskTagScope;

void task_tag_free(TaskTag *tag);
void task_ptr_array_free_tags(GPtrArray *a);

/* task_tag_label() — what a tag is called wherever it is shown: its emoji,
 * two spaces, its name; the name alone when it has no emoji.  Returns a new
 * string (g_free).                                                         */
gchar *task_tag_label(const TaskTag *tag);

/* How many OPEN tasks (live, not Done, of any level) carry each tag, as
 * one query: tag id → count (GINT_TO_POINTER both); a tag carried only by
 * Done tasks is absent (0).  Free with g_hash_table_destroy.               */
GHashTable *task_db_tag_open_counts(TaskDatabase *db);

/* Every live task's tags, as one query: task id → GPtrArray of TaskTag*
 * (alphabetical; the arrays own their tags).  Free with
 * g_hash_table_destroy.                                                    */
GHashTable *task_db_tags_by_task(TaskDatabase *db);

/* The tags of `scope`, alphabetical (case-insensitive).  TaskTag* elements
 * (task_ptr_array_free_tags); never NULL.                                  */
GPtrArray *task_db_tags(TaskDatabase *db, TaskTagScope scope);

/* One tag, or NULL when no tag has that id (it has gone).  Free with
 * task_tag_free.                                                           */
TaskTag   *task_db_tag_get(TaskDatabase *db, gint64 id);

/* The tag of a name (trimmed, compared case-insensitively), or NULL when
 * there is none.  Free with task_tag_free.                                 */
TaskTag   *task_db_tag_find(TaskDatabase *db, const gchar *name);

/* Set a tag's emoji ("" or NULL for none) or its favorite flag.  A tag's
 * name never changes.  Each returns TRUE when written.                     */
gboolean   task_db_tag_set_emoji(TaskDatabase *db, gint64 id, const gchar *emoji);
gboolean   task_db_tag_set_favorite(TaskDatabase *db, gint64 id, gboolean favorite);

/* The tags one task carries, alphabetical (case-insensitive).  TaskTag*
 * elements (task_ptr_array_free_tags); never NULL.                         */
GPtrArray *task_db_task_tags(TaskDatabase *db, gint64 task_id);

/* ---------------------------------------------------------------------------
 * task_db_task_tag_add() — give a live task a tag, by name: the existing
 * tag of that name (compared case-insensitively, so its stored spelling
 * wins), or a new one.  The name is trimmed of surrounding white space.
 * One transaction (the caller's when one is open).  Tags are local-only:
 * updated_at is not stamped.
 *
 *   db      — the connection
 *   task_id — the task; a tombstoned or missing task is refused
 *   name    — the tag's name; empty once trimmed is refused
 *
 * Returns the tag's id (also when the task already carried it), or 0 when
 * refused or the write failed (logged).
 * ------------------------------------------------------------------------- */
gint64     task_db_task_tag_add(TaskDatabase *db, gint64 task_id, const gchar *name);

/* ---------------------------------------------------------------------------
 * task_db_task_tag_remove() — take a tag off a task.  The tag itself is
 * deleted when no other task and no note carries it (the schema's
 * trigger).  A live
 * *
 * Returns 1 when written (also when the task did not carry it), 0 when
 * -1 when the write failed
 * (logged).
 * ------------------------------------------------------------------------- */
gint       task_db_task_tag_remove(TaskDatabase *db, gint64 task_id, gint64 tag_id);

/* Every live task carrying a tag, of any level — a tag's view — ordered like task_db_tasks_all_visible.  Done
 * ones are included; the rows layer applies show_completed.               */
GPtrArray *task_db_tasks_tagged(TaskDatabase *db, gint64 tag_id);

/* -------------------------------- vitals --------------------------------- */

/* Live totals for the About dialog: non-tombstoned tasks, and the tags
 * they carry.
 * Either out-pointer may be NULL; a failed query leaves 0.                 */
void task_db_totals(TaskDatabase *db, gint *n_tasks, gint *n_tags);

/* ------------------------------ reminders -------------------------------- */

/* A reminder the user dismissed (or that was delivered to the Notification
 * Center) stays dismissed until something about it changes.  `key` is the
 * notification worker's: "due:<id>:<due date>:<reminder day>" or
 * "sched:<id>:<start>", so a new due date or start time is a new key, and a
 * due reminder dismissed today is a new key again from 8:00 AM tomorrow.  Kept in sync_state under
 * "reminder:<key>", the value the dismissal time (unix seconds): no schema
 * of its own.                                                              */

/* TRUE when `key` was dismissed.                                           */
gboolean task_db_reminder_is_dismissed(TaskDatabase *db, const gchar *key);

/* Record `key` as dismissed now.  Returns TRUE when written (logged
 * otherwise).                                                              */
gboolean task_db_reminder_dismiss(TaskDatabase *db, const gchar *key);

/* Forget the dismissals made before `before` (unix seconds): their
 * reminders are long past.                                                 */
void task_db_reminders_prune(TaskDatabase *db, gint64 before);

/* ---------------------------------------------------------------------------
 * task_db_task_purge() — physically remove a task and its subtasks, in one
 * transaction.  REFUSED, deleting nothing, when either is a Notes action
 * item (a note_task row names it): Tasks never purges one of those —
 * deleting such a task is a tombstone (task_db_task_delete), which Notes
 * answers by unmarking the line.  Returns TRUE when the rows were removed.
 * ------------------------------------------------------------------------- */
gboolean task_db_task_purge(TaskDatabase *db, gint64 id);

/* ---------------------------------------------------------------------------
 * task_db_tasks_done_before() — how many live top-level tasks a cleanup
 * pass would take right now: those completed before `cutoff` (unix
 * seconds).  What a Settings confirmation counts before the user agrees to
 * it.  Judged exactly as task_db_tasks_purge_done judges them, so the
 * number it reports is the number that goes.
 * ------------------------------------------------------------------------- */
guint task_db_tasks_done_before(TaskDatabase *db, gint64 cutoff);

/* ---------------------------------------------------------------------------
 * task_db_tasks_purge_done() — THE CLEANUP PASS: take every top-level task
 * completed before `cutoff` (unix seconds), with its subtasks, in ONE
 * transaction.  What the retention setting asks for (cleanup.h holds the
 * policy; this is the write).
 *
 * A task is aged by its completed_at, or by updated_at when nothing
 * stamped the completion.  Whole FAMILIES only — a top-level task with its
 * subtasks, as Clear Completed treats them — and never a family holding a
 * recurring task, which is not finished work but a task between
 * occurrences.
 *
 * Two outcomes, because a Notes action item is not Tasks' row to remove:
 *
 *   - no note line carries any task of the family: the rows are PURGED,
 *     and the schema's cascades take their task_tags and attachments rows
 *     (a tag whose last carrier this was goes too).  The calendar binding
 *     is the exception and outlives the row on purpose (cal_store.h), so
 *     that the sync can still delete the event it made.  Already
 *     tombstoned families are purged here as well, which is what finally
 *     clears the ones below.
 *   - a note line still carries one: the family is TOMBSTONED instead
 *     (task_db_task_delete's rule), the link left for Notes, which unmarks
 *     the line — the note KEEPS the text, with a mark where the '!' was
 *     for how the work ended (a check mark here: every task this pass
 *     takes was completed), and loses only the task the line had become.  The link goes with that, and a later pass purges the
 *     rows.  Purging first would be a data bug: the next save of that note
 *     would see a line naming a task that no longer exists and write it
 *     again as a new one.
 *
 * Output:
 *   how many top-level tasks were purged; *tombstoned (may be NULL)
 *   receives how many were tombstoned for Notes instead.  0 and 0 when
 *   nothing was due or the transaction failed (logged).
 * ------------------------------------------------------------------------- */
guint task_db_tasks_purge_done(TaskDatabase *db, gint64 cutoff, guint *tombstoned);

/* ---------------------------------------------------------------------------
 * task_db_task_note() — the title of the note a task was written in, when
 * it is a Notes action item: a task is Notes-born iff a note_task row
 * references it.  Returns a new string (g_free; "" for an untitled note),
 * or NULL when the task was not born in Notes.
 * ------------------------------------------------------------------------- */
gchar *task_db_task_note(TaskDatabase *db, gint64 task_id);

/* Free helper for the GPtrArrays above.                                    */
void task_ptr_array_free_tasks(GPtrArray *a);
void task_ptr_array_free_attachments(GPtrArray *a);
void task_ptr_array_free_completions(GPtrArray *a);


#endif /* TASK_DB_H */
